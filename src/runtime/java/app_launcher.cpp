#include "java/app_launcher.h"

#include <jni.h>

#include <algorithm>
#include <array>
#include <exception>
#include <string>
#include <utility>
#include <vector>

#include "android/package_assets.h"
#include "common/layoutlib_component.h"
#include "common/log.h"
#include "common/paths.h"
#include "core/process.h"
#include "core/thread.h"
#include "java/jvm.h"

namespace venture::java {
namespace {
std::string path_utf8(const std::filesystem::path& path) { return paths::utf8(path); }
// Throwable.toString() ("java.lang.X: message") on one line, bounded; empty
// when it cannot be read.
std::string throwable_text(JNIEnv* env, jthrowable throwable) {
  if (!throwable) return {};
  std::string text;
  auto cls = env->FindClass("java/lang/Object");
  auto to_string = cls ? env->GetMethodID(cls, "toString", "()Ljava/lang/String;") : nullptr;
  auto value = to_string ? static_cast<jstring>(env->CallObjectMethod(throwable, to_string)) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); value = nullptr; }
  if (value) {
    if (const char* chars = env->GetStringUTFChars(value, nullptr)) {
      text = chars;
      env->ReleaseStringUTFChars(value, chars);
    }
    env->DeleteLocalRef(value);
  }
  if (cls) env->DeleteLocalRef(cls);
  env->DeleteLocalRef(throwable);
  std::ranges::replace(text, '\n', ' ');
  std::ranges::replace(text, '\r', ' ');
  if (text.size() > 400) text = text.substr(0, 400) + "...";
  return text;
}
std::string java_string(JNIEnv* env, jobject value) {
  std::string text;
  if (!value) return text;
  if (const char* chars = env->GetStringUTFChars(static_cast<jstring>(value), nullptr)) {
    text = chars;
    env->ReleaseStringUTFChars(static_cast<jstring>(value), chars);
  }
  env->DeleteLocalRef(value);
  return text;
}
// Each throwable of the cause chain as its class name and message.
std::vector<std::pair<std::string, std::string>> throwable_chain(JNIEnv* env, jthrowable throwable) {
  std::vector<std::pair<std::string, std::string>> chain;
  auto throwable_class = env->FindClass("java/lang/Throwable");
  auto class_class = env->FindClass("java/lang/Class");
  auto get_message = throwable_class ? env->GetMethodID(throwable_class, "getMessage", "()Ljava/lang/String;") : nullptr;
  auto get_cause = throwable_class ? env->GetMethodID(throwable_class, "getCause", "()Ljava/lang/Throwable;") : nullptr;
  auto get_name = class_class ? env->GetMethodID(class_class, "getName", "()Ljava/lang/String;") : nullptr;
  if (get_message && get_cause && get_name) {
    jobject current = throwable ? env->NewLocalRef(throwable) : nullptr;
    for (int depth = 0; current && depth < 8 && !env->ExceptionCheck(); ++depth) {
      auto cls = env->GetObjectClass(current);
      auto kind = java_string(env, env->CallObjectMethod(cls, get_name));
      env->DeleteLocalRef(cls);
      auto message = env->ExceptionCheck() ? std::string{} : java_string(env, env->CallObjectMethod(current, get_message));
      if (env->ExceptionCheck()) break;
      chain.emplace_back(std::move(kind), std::move(message));
      auto cause = env->CallObjectMethod(current, get_cause);
      if (cause && env->IsSameObject(cause, current)) {
        env->DeleteLocalRef(cause);
        cause = nullptr;
      }
      env->DeleteLocalRef(current);
      current = cause;
    }
    if (current) env->DeleteLocalRef(current);
  }
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (throwable_class) env->DeleteLocalRef(throwable_class);
  if (class_class) env->DeleteLocalRef(class_class);
  return chain;
}
// A game whose main thread died on Android API only the 2D class path has
// (its classes extend a widget Venture's framework lacks, say) runs with AOSP's
// views from its next launch on; the launcher reads the line this logs.
void note_needs_android_2d(const std::vector<std::pair<std::string, std::string>>& chain) {
  if (chain.empty() || process_config().launches_2d) return;
  const auto index = layoutlib_component::read_index(paths::executable().parent_path() / "android-2d-index.txt");
  if (!index) return;
  for (const auto& [kind, message] : chain)
    if (const auto api = layoutlib_component::missing_2d_api(*index, kind, message); !api.empty()) {
      layoutlib_component::mark_needs_2d(paths::data_dir(), process_config().package);
      log::error("launch", "Needs Android 2D support: the game uses {}, which only Android 2D support has", api);
      return;
    }
}
}  // namespace

bool run_app_main(const std::string& converted_jar, std::string* error) {
  auto fail = [&](const std::string& message) {
    if (error) *error = message;
    log::error("java", "{}", message);
    return false;
  };
  try {
    if (!host_vm())
      return fail("JVM must be started before Java application launch");
    GuestThread::adopt_current();
    auto* env = host_env();
    if (!env) return fail("Cannot attach Android main thread to JVM");
    const auto& config = process_config();
    if (!android::PackageAssets::get().open_apk(path_utf8(config.apk)))
      return fail("Cannot open application APK");
    if (!android::PackageAssets::get().prepare_unity_extraction(config.guest_cache_path("external-data/files")))
      return fail("Cannot complete packaged engine data extraction");
    if (env->PushLocalFrame(32) != JNI_OK)
      return fail("Cannot allocate launch JNI frame");
    const std::array<std::string, 8> args{
        config.package,
        path_utf8(config.apk),
        path_utf8(config.data_dir),
        path_utf8(config.guest_cache_dir),
        path_utf8(config.obb_dir),
        path_utf8(config.native_lib_dir),
        std::to_string(config.sdk_level),
        converted_jar,
    };
    auto string_class = env->FindClass("java/lang/String");
    auto array = string_class
                     ? env->NewObjectArray(static_cast<jsize>(args.size()),
                                           string_class, nullptr)
                     : nullptr;
    if (array)
      for (std::size_t i = 0; i < args.size() && !env->ExceptionCheck(); ++i) {
        // UTF-8 paths can contain supplementary characters: use the JDK UTF-8
        // decoder rather than passing ordinary UTF-8 to JNI's modified UTF-8
        // API.
        auto bytes = env->NewByteArray(static_cast<jsize>(args[i].size()));
        if (!bytes) break;
        env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(args[i].size()),
                                reinterpret_cast<const jbyte*>(args[i].data()));
        auto ctor =
            env->GetMethodID(string_class, "<init>", "([BLjava/lang/String;)V");
        auto encoding = env->NewStringUTF("UTF-8");
        auto value = ctor && encoding
                         ? env->NewObject(string_class, ctor, bytes, encoding)
                         : nullptr;
        if (value)
          env->SetObjectArrayElement(array, static_cast<jsize>(i), value);
        env->DeleteLocalRef(bytes);
        env->DeleteLocalRef(encoding);
        env->DeleteLocalRef(value);
      }
    if (!env->ExceptionCheck() && array) {
      auto runtime = env->FindClass("com/venture/runtime/RuntimeEnvironment");
      auto configure = runtime ? env->GetStaticMethodID(runtime, "configure", "([Ljava/lang/String;)V") : nullptr;
      if (configure) env->CallStaticVoidMethod(runtime, configure, array);
      if (!env->ExceptionCheck()) {
        auto get = env->GetStaticMethodID(runtime, "get", "()Lcom/venture/runtime/RuntimeEnvironment;");
        auto instance = get ? env->CallStaticObjectMethod(runtime, get) : nullptr;
        if (!env->ExceptionCheck() && instance) {
          auto loader_field = env->GetFieldID(runtime, "loader", "Ljava/lang/ClassLoader;");
          auto loader = loader_field ? env->GetObjectField(instance, loader_field) : nullptr;
          if (loader) set_app_class_loader(loader);
        }
      }
      if (!env->ExceptionCheck()) {
        auto main = env->FindClass("com/venture/runtime/AppMain");
        auto method = main ? env->GetStaticMethodID(main, "run", "()V") : nullptr;
        if (method) env->CallStaticVoidMethod(main, method);
      }
    }
    bool failed = env->ExceptionCheck();
    std::string uncaught, other_thread;
    if (failed) {
      auto throwable = env->ExceptionOccurred();
      env->ExceptionDescribe();
      env->ExceptionClear();
      note_needs_android_2d(throwable_chain(env, throwable));
      uncaught = throwable_text(env, throwable);
    }
    if (!failed) {
      auto main = env->FindClass("com/venture/runtime/AppMain");
      auto status = main ? env->GetStaticMethodID(main, "exitStatus", "()I") : nullptr;
      failed = !status || env->CallStaticIntMethod(main, status) != 0;
      if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); failed = true; }
      // An uncaught exception on another game thread ends the app as on Android:
      // name it rather than pointing at a trace of the main thread.
      auto fatal = failed && main ? env->GetStaticMethodID(main, "fatalText", "()Ljava/lang/String;") : nullptr;
      if (fatal) {
        auto text = static_cast<jstring>(env->CallStaticObjectMethod(main, fatal));
        if (env->ExceptionCheck()) env->ExceptionClear();
        else if (text) {
          if (const char* chars = env->GetStringUTFChars(text, nullptr)) {
            other_thread = chars;
            env->ReleaseStringUTFChars(text, chars);
          }
          env->DeleteLocalRef(text);
        }
      }
    }
    env->PopLocalFrame(nullptr);
    if (!failed) return true;
    if (!uncaught.empty()) return fail("The game's Android main thread stopped on an uncaught " + uncaught);
    if (!other_thread.empty()) return fail("The game stopped on an uncaught exception on its " + other_thread);
    return fail("Java application launch failed; see Java exception trace");
  } catch (const std::exception& exception) {
    return fail(exception.what());
  }
}
}  // namespace venture::java
