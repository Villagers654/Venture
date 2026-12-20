#include "java/support_files.h"
#include "common/paths.h"
#include "common/layoutlib_component.h"

namespace venture::java {
// Conversion links the APK against this exact ordered class path. Preparation
// and launch must agree or launching a prepared 2D app links it again.
bool SupportFiles::use_layoutlib(bool launches_2d) const {
  std::error_code ec;
  return launches_2d && !layoutlib.empty() && std::filesystem::is_regular_file(framework_2d, ec) &&
         std::filesystem::is_regular_file(layoutlib, ec);
}

std::vector<std::string> SupportFiles::framework_jars(bool with_layoutlib) const {
  if (with_layoutlib) return {paths::utf8(framework_2d), paths::utf8(layoutlib), paths::utf8(bridge)};
  return {paths::utf8(framework), paths::utf8(bridge)};
}

SupportFiles support_files() {
  const auto bin = paths::executable().parent_path();
  auto home = bin / "java/jdk";
  // The build always stages the converter and its JDK beside the runtime.
#ifdef _WIN32
  const char* java = "java/jdk/bin/java.exe";
  const char* agent = "java/agent/venture-jvmti-agent.dll";
#else
  const char* java = "java/jdk/bin/java";
  const char* agent = "java/agent/venture-jvmti-agent.so";
#endif
  return {home, bin / "venture-framework.jar",
          bin / "venture-java-bridge.jar",
          bin / "java/android-32.hierarchy.tsv", bin / "java/dex/classes", bin / java, bin / agent,
          bin / "venture-framework-2d.jar", layoutlib_component::find(bin, paths::data_dir())};
}
}  // namespace venture::java
