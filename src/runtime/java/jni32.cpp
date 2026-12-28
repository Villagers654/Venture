#include "java/jni32.h"
#include "java/internal.h"
#include "core/guest_storage.h"
#include "core/address_space.h"
#include "core/memory_pressure.h"
#include <array>
#include <map>
#include <limits>

namespace venture::java::jni32 {
namespace {
struct Reference {
  jobject value;
  jobjectRefType kind;
  ~Reference() {
    // Locals are owned by the corresponding host JNI frame (or detach).
    // JVM weak globals, not C++ weak_ptrs, determine Java reachability.
    if (kind == JNILocalRefType) return;
    if (auto* env = env_no_attach()) {
      if (kind == JNIWeakGlobalRefType)
        env->DeleteWeakGlobalRef(value);
      else
        env->DeleteGlobalRef(value);
    }
  }
};
struct Method {
  jmethodID value;
  jclass owner = nullptr;
};
struct Field {
  jfieldID value;
  jclass owner = nullptr;
};
Token32Registry& registry() {
  static auto* r = new Token32Registry;
  return *r;
}
struct Copy {
  GuestStorage memory;
  jobject owner = nullptr;  // global, keeps array/string alive until release
  unsigned family = 0;
  jsize length = 0;
  std::uint64_t pages = 0;
  ~Copy() {
    if (owner) {
      if (auto* env = env_no_attach()) env->DeleteGlobalRef(owner);
    }
  }
};
struct Locals {
  std::vector<std::unique_ptr<Token32Registry::Scope>> scopes;
  std::vector<std::size_t> native_floors;
  // Only the owner can retire local references. Cache the full token,
  // including generation, and invalidate locals before any frame goes away.
  // Globals and weak globals always resolve and pin through the registry.
  struct Local {
    std::uint32_t token = 0;
    jobject value = nullptr;
  };
  std::array<Local, 32> recent{};
  Local& slot(std::uint32_t token) { return recent[token % recent.size()]; }
  void pop() {
    recent = {};
    scopes.pop_back();
  }
  std::vector<std::shared_ptr<Reference>> pins;
  PinScope* active = nullptr;
  // Only a fully released copy with no Java owner may be cached. This
  // optional page belongs to the releasing thread and dies on detach.
  std::unique_ptr<Copy> spare;
};
struct Copies {
  std::mutex mutex;
  std::map<GuestAddr, std::unique_ptr<Copy>> values;
  // One mapping per size from 8 through 64 KiB, at most 540 KiB total.
  // Active buffers never count as spares, even across detach or JNI_COMMIT.
  static constexpr unsigned max_pages = 16;
  std::array<std::unique_ptr<Copy>, max_pages - 1> shared;
};
Copies& copies() {
  // JNI array/string element pointers remain valid until Release*, including
  // across native returns and releases by another attached thread.
  static auto* state = [] {
    auto result = std::make_unique<Copies>();
    memory_pressure::on_pressure("ARM32 JNI buffers", [](auto) { return trim_copies(); });
    return result.release();
  }();
  return *state;
}
Locals& local_state() {
  auto& state = thread_state().a32_state;
  if (!state) state = std::make_shared<Locals>();
  return *static_cast<Locals*>(state.get());
}
std::unique_ptr<Copy> acquire_copy(std::uint64_t bytes) {
  const auto size = std::max<std::uint64_t>(1, bytes);
  const auto pages = (size + kGuestPageSize - 1) / kGuestPageSize;
  std::unique_ptr<Copy> copy;
  if (pages == 1) {
    copy = std::move(local_state().spare);
  } else if (pages <= Copies::max_pages) {
    auto& state = copies();
    std::lock_guard lock(state.mutex);
    copy = std::move(state.shared[pages - 2]);
  }
  if (copy) {
    const auto address = copy->memory.address();
    const auto capacity = pages * kGuestPageSize;
    if (AddressSpace::get().is_guest_accessible(address, capacity, true)) {
      // The JNI region copy overwrites the payload, including an explicit
      // string terminator below. Clear the unused tail as on a fresh mapping.
      if (bytes < capacity) std::memset(g2h(address + bytes), 0, capacity - bytes);
      return copy;
    }
    copy.reset();
  }
  copy = std::make_unique<Copy>();
  copy->memory.resize(size);
  copy->pages = pages;
  return copy;
}
std::mutex ids_mutex;
std::map<jmethodID, std::uint32_t> methods;
std::map<jfieldID, std::uint32_t> fields;
Reference& resolve(std::uint32_t token, std::shared_ptr<Reference>& pin) {
  pin = registry().resolve(Token32<Reference>{token});
  if (!pin) throw std::invalid_argument("stale, foreign-thread or invalid JNI reference token");
  return *pin;
}
template <class Id, class Record>
std::uint32_t id_token(Id value, std::map<Id, std::uint32_t>& ids) {
  if (!value) return 0;
  // IDs and their tokens are permanent. As with id_value below, keep
  // method and field entries separate even when the raw ID bits coincide.
  struct Entry {
    Id id = nullptr;
    std::uint32_t token = 0;
  };
  static thread_local std::array<Entry, 32> cache{};
  auto& slot = cache[(reinterpret_cast<std::uintptr_t>(value) >> 3) % cache.size()];
  if (slot.id == value) return slot.token;
  std::lock_guard lock(ids_mutex);
  auto it = ids.find(value);
  if (it == ids.end()) {
    auto token = registry().insert(std::make_shared<Record>(Record{value})).value;
    it = ids.emplace(value, token).first;
  }
  slot = {value, it->second};
  return slot.token;
}
template <class Record>
auto id_value(std::uint32_t value) {
  // Method and field tokens are permanent in this registry. Keep the
  // caches type-specific and populate only after a successful resolution.
  struct CachedId {
    std::uint32_t token = 0;
    decltype(Record::value) id = nullptr;
  };
  static thread_local std::array<CachedId, 32> cache{};
  auto& slot = cache[value % cache.size()];
  if (value && slot.token == value) return slot.id;
  auto ptr = registry().resolve(Token32<Record>{value});
  if (!ptr) throw std::invalid_argument("invalid JNI ID token");
  slot = {value, ptr->value};
  return ptr->value;
}
void write_copy_flag(GuestAddr out) {
  if (out) {
    jboolean yes = JNI_TRUE;
    hle::a32::write_bytes(out, &yes, 1);
  }
}
// JNI Functions, array elements: mode 0 copies and frees, COMMIT copies and
// retains, ABORT frees without copying. Region APIs avoid holding a JVM pin
// while arbitrary guest code runs (also for GetPrimitiveArrayCritical).
constexpr unsigned widths[] = {1, 1, 2, 2, 4, 8, 4, 8};
void array_region(JNIEnv* e, unsigned family, jobject a, jsize n, void* p, bool put) {
#define REGION(N, C, T)                                                           \
  case N:                                                                         \
    if (put)                                                                      \
      e->Set##C##ArrayRegion(static_cast<T##Array>(a), 0, n, static_cast<T*>(p)); \
    else                                                                          \
      e->Get##C##ArrayRegion(static_cast<T##Array>(a), 0, n, static_cast<T*>(p)); \
    break
  switch (family) {
    REGION(0, Boolean, jboolean);
    REGION(1, Byte, jbyte);
    REGION(2, Char, jchar);
    REGION(3, Short, jshort);
    REGION(4, Int, jint);
    REGION(5, Long, jlong);
    REGION(6, Float, jfloat);
    REGION(7, Double, jdouble);
    default:
      throw std::invalid_argument("invalid primitive array kind");
  }
#undef REGION
}
unsigned array_family(JNIEnv* e, jobject a) {
  constexpr const char* names[] = {"[Z", "[B", "[C", "[S", "[I", "[J", "[F", "[D"};
  for (unsigned i = 0; i < 8; ++i) {
    auto cls = e->FindClass(names[i]);
    if (!cls) throw std::runtime_error("cannot resolve primitive array class");
    bool match = e->IsInstanceOf(a, cls);
    e->DeleteLocalRef(cls);
    if (match) return i;
  }
  throw std::invalid_argument("expected primitive array");
}
}  // namespace
std::uint64_t trim_copies() {
  auto& state = copies();
  decltype(state.shared) discarded;
  {
    std::lock_guard lock(state.mutex);
    discarded.swap(state.shared);
  }
  std::uint64_t bytes = 0;
  for (auto& copy : discarded) {
    if (copy) bytes += copy->pages * kGuestPageSize;
  }
  return bytes;
}
void push_scope() { local_state().scopes.push_back(std::make_unique<Token32Registry::Scope>(registry())); }
PinScope::PinScope() {
  auto& locals = local_state();
  previous_ = locals.active;
  start_ = locals.pins.size();
  locals.active = this;
}
PinScope::~PinScope() {
  const auto& state = thread_state().a32_state;
  auto* locals = static_cast<Locals*>(state.get());
  if (!locals || locals->active != this) return;
  locals->active = previous_;
  if (locals->pins.size() != start_) {
    // Keep the attachment alive across global-reference cleanup. Calls
    // using only local references never need a shared ownership operation.
    auto keep_alive = state;
    locals->pins.resize(start_);
  }
}
void pop_scope() {
  auto& locals = local_state();
  auto floor = locals.native_floors.empty() ? 1 : locals.native_floors.back();
  if (locals.scopes.size() <= floor) throw std::invalid_argument("JNI PopLocalFrame without PushLocalFrame");
  locals.pop();
}
NativeScope::NativeScope() : depth_(local_state().scopes.size()) {
  push_scope();
  local_state().native_floors.push_back(depth_ + 1);
  state_ = thread_state().a32_state;
}
NativeScope::~NativeScope() { pop(nullptr); }
jobject NativeScope::pop(jobject result) {
  if (!active_) return result;
  active_ = false;
  auto state = state_.lock();
  if (!state) return result;
  auto& locals = *static_cast<Locals*>(state.get());
  // Guest-pushed frames left open by a native return must also be unwound.
  while (locals.scopes.size() > depth_ + 1) {
    result = env_no_attach()->PopLocalFrame(result);
    locals.pop();
  }
  if (locals.scopes.size() > depth_) locals.pop();
  locals.native_floors.pop_back();
  return result;
}
void clear_thread() { thread_state().a32_state.reset(); }
std::uint32_t reference(jobject value, jobjectRefType kind) {
  auto& locals = local_state();
  if (!value) return 0;
  if (kind == JNILocalRefType && locals.scopes.empty()) push_scope();
  auto ref = std::make_shared<Reference>();
  ref->value = value;
  ref->kind = kind;
  const auto token = registry()
      .insert(std::move(ref), kind == JNILocalRefType ? TokenLifetime::local : TokenLifetime::global,
              kind == JNILocalRefType ? locals.scopes.back().get() : nullptr)
      .value;
  if (kind == JNILocalRefType) locals.slot(token) = {token, value};
  return token;
}
jobject object(std::uint32_t token) {
  if (!token) return nullptr;
  auto& locals = local_state();
  auto& slot = locals.slot(token);
  if (slot.token == token) return slot.value;
  std::shared_ptr<Reference> pin;
  const auto& ref = resolve(token, pin);
  const auto value = ref.value;
  if (ref.kind == JNILocalRefType) slot = {token, value};
  else if (locals.active) locals.pins.push_back(std::move(pin));
  return value;
}
void delete_reference(std::uint32_t token, jobjectRefType kind) {
  if (!token) return;
  if (kind == JNILocalRefType) {
    auto& slot = local_state().slot(token);
    if (slot.token == token) {
      auto value = slot.value;
      slot = {};
      if (!registry().erase(Token32<Reference>{token})) throw std::invalid_argument("stale JNI local reference");
      env_no_attach()->DeleteLocalRef(value);
      return;
    }
  }
  std::shared_ptr<Reference> pin;
  auto& ref = resolve(token, pin);
  if (ref.kind != kind) throw std::invalid_argument("JNI reference deletion kind mismatch");
  if (kind == JNILocalRefType) env_no_attach()->DeleteLocalRef(ref.value);
  registry().erase(Token32<Reference>{token});
}
std::uint32_t method(jmethodID value) { return id_token<jmethodID, Method>(value, methods); }
jmethodID method(std::uint32_t value) { return id_value<Method>(value); }
std::uint32_t field(jfieldID value) { return id_token<jfieldID, Field>(value, fields); }
jfieldID field(std::uint32_t value) { return id_value<Field>(value); }
void retain_id_owner(JNIEnv* env, std::uint32_t token, bool is_method, jclass cls) {
  if (!token || !cls) return;
  // JNI IDs remain valid while their declaring class is live. Keep a class
  // global with our stable token so a later host ID reuse cannot alias it.
  // A successful class pin lasts as long as its token. Do not cache
  // failed NewGlobalRef calls or a token passed with the wrong kind.
  static thread_local std::array<std::uint32_t, 32> method_owners{}, field_owners{};
  auto& owners = is_method ? method_owners : field_owners;
  auto& cached = owners[token % owners.size()];
  if (cached == token) return;
  auto owner = static_cast<jclass>(env->NewGlobalRef(cls));
  if (!owner) return;
  bool keep = false;
  {
    std::lock_guard lock(ids_mutex);
    const auto retain = [&](const auto& id) {
      if (!id) return;
      if (!id->owner) {
        id->owner = owner;
        keep = true;
      }
      cached = token;
    };
    if (is_method)
      retain(registry().resolve(Token32<Method>{token}));
    else
      retain(registry().resolve(Token32<Field>{token}));
  }
  if (!keep) env->DeleteGlobalRef(owner);
}

void special(AdapterSlot slot, JNIEnv* env, hle::CallContext& c) {
  using enum AdapterSlot;
  if (slot == PushLocalFrame) {
    auto& locals = local_state();
    // An attached thread can push a frame before creating its first reference.
    if (locals.scopes.empty()) push_scope();
    auto status = env->PushLocalFrame(static_cast<jint>(c.x(1)));
    if (status == JNI_OK) {
      try {
        push_scope();
      } catch (...) {
        env->PopLocalFrame(nullptr);
        throw;
      }
    }
    c.return_x(static_cast<std::uint32_t>(status));
    return;
  }
  if (slot == PopLocalFrame) {
    auto& locals = local_state();
    auto floor = locals.native_floors.empty() ? 1 : locals.native_floors.back();
    if (locals.scopes.size() <= floor)
      throw std::invalid_argument("JNI PopLocalFrame without PushLocalFrame");
    auto result = env->PopLocalFrame(object(c.x(1)));
    pop_scope();
    c.return_x(reference(result));
    return;
  }
  if (slot == NewGlobalRef || slot == NewLocalRef || slot == NewWeakGlobalRef) {
    auto obj = object(c.x(1));
    auto kind = slot == NewGlobalRef       ? JNIGlobalRefType
                : slot == NewWeakGlobalRef ? JNIWeakGlobalRefType
                                          : JNILocalRefType;
    auto ref = kind == JNIGlobalRefType       ? env->NewGlobalRef(obj)
               : kind == JNIWeakGlobalRefType ? env->NewWeakGlobalRef(obj)
                                              : env->NewLocalRef(obj);
    c.return_x(reference(ref, kind));
    return;
  }
  if (slot == DeleteGlobalRef || slot == DeleteLocalRef || slot == DeleteWeakGlobalRef) {
    delete_reference(c.x(1), slot == DeleteGlobalRef       ? JNIGlobalRefType
                             : slot == DeleteWeakGlobalRef ? JNIWeakGlobalRefType
                                                           : JNILocalRefType);
    return;
  }
  if (slot == GetObjectRefType) {
    auto ref = registry().resolve(Token32<Reference>{static_cast<std::uint32_t>(c.x(1))});
    c.return_x(ref ? ref->kind : JNIInvalidRefType);
    return;
  }
  const bool utf = slot == GetStringUTFChars,
             chars = slot == GetStringChars || slot == GetStringCritical;
  const bool critical = slot == GetPrimitiveArrayCritical;
  const bool elements = slot >= GetBooleanArrayElements && slot <= GetDoubleArrayElements;
  if (utf || chars || critical || elements) {
    auto obj = object(c.x(1));
    std::unique_ptr<Copy> copy;
    if (utf || chars) {
      auto str = static_cast<jstring>(obj);
      auto length = utf ? env->GetStringUTFLength(str) : env->GetStringLength(str);
      if (env->ExceptionCheck()) {
        c.return_x(0);
        return;
      }
      copy = acquire_copy((std::uint64_t(length) + 1) * (utf ? 1 : 2));
      copy->family = utf ? 8 : 9;
      copy->length = length;
      if (utf)
        env->GetStringUTFRegion(str, 0, env->GetStringLength(str), g2h<char>(copy->memory.address()));
      else
        env->GetStringRegion(str, 0, copy->length, g2h<jchar>(copy->memory.address()));
      std::memset(g2h(copy->memory.address() + std::uint64_t(copy->length) * (utf ? 1 : 2)), 0, utf ? 1 : 2);
    } else {
      // The eight primitive families are consecutive in both JNI ranges.
      const auto family = critical ? array_family(env, obj)
                                   : static_cast<unsigned>(slot) - static_cast<unsigned>(GetBooleanArrayElements);
      auto length = env->GetArrayLength(static_cast<jarray>(obj));
      if (env->ExceptionCheck()) {
        c.return_x(0);
        return;
      }
      copy = acquire_copy(std::uint64_t(length) * widths[family]);
      copy->family = family;
      copy->length = length;
      array_region(env, family, obj, copy->length, g2h(copy->memory.address()), false);
    }
    if (env->ExceptionCheck()) {
      c.return_x(0);
      return;
    }
    copy->owner = env->NewGlobalRef(obj);
    if (!copy->owner) {
      c.return_x(0);
      return;
    }
    auto address = copy->memory.address();
    write_copy_flag(c.x(2));
    {
      auto& state = copies();
      std::lock_guard lock(state.mutex);
      state.values.emplace(address, std::move(copy));
    }
    c.return_x(address);
    return;
  }
  const bool release_elements = slot >= ReleaseBooleanArrayElements && slot <= ReleaseDoubleArrayElements;
  if (release_elements || slot == ReleasePrimitiveArrayCritical || slot == ReleaseStringChars ||
      slot == ReleaseStringUTFChars || slot == ReleaseStringCritical) {
    // JNI permits Release* with a pending exception. Our copied-array path
    // uses region APIs internally, so preserve the pending exception while
    // running those host JNI operations.
    auto pending = env->ExceptionOccurred();
    if (pending) env->ExceptionClear();
    struct RestoreException {
      JNIEnv* env;
      jthrowable pending;
      ~RestoreException() {
        if (pending) {
          env->ExceptionClear();
          env->Throw(pending);
          env->DeleteLocalRef(pending);
        }
      }
    } restore{env, pending};
    // ART's ReleaseStringUTFChars ignores jstring and deletes only the copy
    // (android-12.1.0_r1 runtime/jni/jni_internal.cc). In particular, never
    // resolve a guest local reference here: it may already have been deleted.
    const bool release_utf = slot == ReleaseStringUTFChars;
    if (release_utf && !c.x(2)) return;  // delete[] nullptr is a no-op
    auto& state = copies();
    std::unique_lock lock(state.mutex);
    auto it = state.values.find(c.x(2));
    if (it == state.values.end())
      throw std::invalid_argument("unknown JNI release buffer");
    if (!release_utf && !env->IsSameObject(object(c.x(1)), it->second->owner))
      throw std::invalid_argument("JNI release buffer/owner mismatch");
    auto& copy = *it->second;
    if (copy.family >= 8) {
      if ((copy.family == 8) != release_utf || release_elements || slot == ReleasePrimitiveArrayCritical)
        throw std::invalid_argument("JNI release family mismatch");
    } else {
      if (slot != ReleasePrimitiveArrayCritical &&
          static_cast<unsigned>(slot) != static_cast<unsigned>(ReleaseBooleanArrayElements) + copy.family)
        throw std::invalid_argument("JNI release family mismatch");
      auto mode = static_cast<jint>(c.x(3));
      if (mode != 0 && mode != JNI_COMMIT && mode != JNI_ABORT)
        throw std::invalid_argument("invalid JNI array release mode");
      if (mode != JNI_ABORT)
        array_region(env, copy.family, copy.owner, copy.length, g2h(copy.memory.address()), true);
      if (mode == JNI_COMMIT) return;
    }
    auto released = std::move(it->second);
    state.values.erase(it);
    const auto owner = released->owner;
    released->owner = nullptr;
    if (released->pages <= Copies::max_pages && memory_pressure::level() < memory_pressure::Level::tight) {
      auto& spare = released->pages == 1 ? local_state().spare : state.shared[released->pages - 2];
      if (!spare) spare = std::move(released);
    }
    lock.unlock();
    env->DeleteGlobalRef(owner);
    return;
  }
  if (slot == GetDirectBufferAddress) {
    auto obj = object(c.x(1));
    auto* ptr = env->GetDirectBufferAddress(obj);
    if (ptr && (h2g(ptr) > UINT32_MAX ||
                !AddressSpace::get().is_guest_accessible(
                    h2g(ptr), std::max<jlong>(1, env->GetDirectBufferCapacity(obj)), true))) {
      throw_java(env, "java/lang/UnsupportedOperationException",
                 "direct buffer storage is outside the A32 guest arena");
      ptr = nullptr;
    }
    c.return_x(h2g(ptr));
    return;
  }
  if (slot == NewDirectByteBuffer) {
    hle::a32::ArgCursor32 args(c.cpu());
    args.word();
    auto address = args.word();
    auto size = static_cast<jlong>(args.pair());
    if (size < 0 || (size && !AddressSpace::get().is_guest_accessible(address, size, true)))
      throw std::invalid_argument("direct buffer storage is not guest-accessible");
    c.return_x(reference(env->NewDirectByteBuffer(g2h(address), size)));
    return;
  }
  throw std::logic_error("unhandled ARM32 JNI adapter");
}

hle::a32::CallBuilder32 native_arguments(const Descriptor& d, const HostArguments& host, HostAbi abi,
                                         GuestAddr env, bool critical) {
  hle::a32::CallBuilder32 out;
  if (!critical) out.pointer(env).value(reference(g2h<_jobject>(host.gp[1])));
  unsigned gp = 2, simd = 0, position = 2, stack = 0;
  for (auto type : d.parameters) {
    bool fp = type == Type::Float || type == Type::Double;
    std::uint64_t bits;
    if (abi == HostAbi::Win64) {
      bits = position < 4 ? (fp ? host.fp[position] : host.gp[position]) : host.stack[position - 4];
      ++position;
    } else if (fp)
      bits = simd < 8 ? host.fp[simd++] : host.stack[stack++];
    else
      bits = gp < host_gp_registers(abi) ? host.gp[gp++] : host.stack[stack++];
    using K = hle::a32::Kind;
    K kind = K::U32;
    switch (type) {
      case Type::Object:
        bits = reference(g2h<_jobject>(bits));
        break;
      case Type::Boolean:
        kind = K::U8;
        break;
      case Type::Byte:
        kind = K::I8;
        break;
      case Type::Char:
        kind = K::U16;
        break;
      case Type::Short:
        kind = K::I16;
        break;
      case Type::Int:
        kind = K::I32;
        break;
      case Type::Long:
        kind = K::I64;
        break;
      case Type::Float:
        kind = K::F32;
        bits &= UINT32_MAX;
        break;
      case Type::Double:
        kind = K::F64;
        break;
      default:
        throw std::invalid_argument("void JNI native parameter");
    }
    out.add({kind}, bits);
  }
  return out;
}
}  // namespace venture::java::jni32
