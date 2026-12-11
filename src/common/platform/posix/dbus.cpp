#include "common/platform/posix/dbus.h"

#include <dlfcn.h>

#include <vector>

#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>

namespace venture::dbus {
namespace {
// Declarations follow <systemd/sd-bus.h>; buses and messages stay opaque.
struct Error {
  const char* name = nullptr;
  const char* message = nullptr;
  int need_free = 0;
};
struct Library {
  int (*open_system)(void**);
  int (*open_user)(void**);
  int (*get_property_trivial)(void*, const char*, const char*, const char*, const char*, Error*, char, void*);
  int (*call_method)(void*, const char*, const char*, const char*, const char*, Error*, void**, const char*, ...);
  int (*message_read)(void*, const char*, ...);
  void* (*message_unref)(void*);
  void (*error_free)(Error*);
  void* (*flush_close_unref)(void*);
  // For waiting on a portal request's Response signal (portal_open_uri_traced).
  int (*add_match)(void*, void**, const char*, int (*)(void*, void*, Error*), void*);
  int (*process)(void*, void**);
  int (*wait)(void*, std::uint64_t);
  const char* (*message_get_path)(void*);
  bool loaded = false;
  bool signals = false;
  Library() {
    void* library = dlopen("libsystemd.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!library) return;
    bool ok = true;
    auto bind = [&](auto& function, const char* name) {
      function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
      ok = ok && function;
    };
    bind(open_system, "sd_bus_open_system");
    bind(open_user, "sd_bus_open_user");
    bind(get_property_trivial, "sd_bus_get_property_trivial");
    bind(call_method, "sd_bus_call_method");
    bind(message_read, "sd_bus_message_read");
    bind(message_unref, "sd_bus_message_unref");
    bind(error_free, "sd_bus_error_free");
    bind(flush_close_unref, "sd_bus_flush_close_unref");
    loaded = ok;
    bind(add_match, "sd_bus_add_match");
    bind(process, "sd_bus_process");
    bind(wait, "sd_bus_wait");
    bind(message_get_path, "sd_bus_message_get_path");
    signals = ok;
  }
};
const Library& library() {
  static const auto* const value = new Library;  // used until exit
  return *value;
}
struct Connection {
  Bus kind;
  std::mutex mutex;  // an sd_bus connection is not thread-safe
  void* bus = nullptr;
  explicit Connection(Bus k) : kind(k) {}
  // Runs `f(bus, error)` on a connected bus; a transport failure drops the
  // connection so the next call reconnects.
  template <class F> int run(F&& f) {
    const auto& l = library();
    if (!l.loaded) return -1;
    std::lock_guard lock(mutex);
    if (!bus && (kind == Bus::system ? l.open_system(&bus) : l.open_user(&bus)) < 0) {
      bus = nullptr;
      return -1;
    }
    Error error;
    const int r = f(bus, &error);
    const bool remote = error.name != nullptr;  // the peer replied with an error; the bus is fine
    l.error_free(&error);
    if (r < 0 && !remote) {
      l.flush_close_unref(bus);
      bus = nullptr;
    }
    return r;
  }
};
Connection& connection(Bus bus) {
  static auto* const system = new Connection(Bus::system);  // used until exit
  static auto* const session = new Connection(Bus::session);
  return bus == Bus::system ? *system : *session;
}
template <class T>
std::optional<T> property(Bus bus, const char* destination, const char* path, const char* interface,
                          const char* member, char type) {
  T value{};
  const int r = connection(bus).run([&](void* b, Error* error) {
    return library().get_property_trivial(b, destination, path, interface, member, error, type, &value);
  });
  if (r < 0) return std::nullopt;
  return value;
}
// Calls a method and discards its reply.
template <class... Args>
bool call(Bus bus, const char* destination, const char* path, const char* interface, const char* member,
          const char* signature, Args... args) {
  return connection(bus).run([&](void* b, Error* error) {
    return library().call_method(b, destination, path, interface, member, error, nullptr, signature, args...);
  }) >= 0;
}
constexpr const char* portal = "org.freedesktop.portal.Desktop";
constexpr const char* portal_path = "/org/freedesktop/portal/desktop";
}  // namespace

std::optional<std::uint32_t> u32_property(Bus bus, const char* destination, const char* path, const char* interface,
                                          const char* member) {
  return property<std::uint32_t>(bus, destination, path, interface, member, 'u');
}
std::optional<std::int32_t> i32_property(Bus bus, const char* destination, const char* path, const char* interface,
                                         const char* member) {
  return property<std::int32_t>(bus, destination, path, interface, member, 'i');
}
bool call_ti(Bus bus, const char* destination, const char* path, const char* interface, const char* member,
             std::uint64_t t, std::int32_t i) {
  return call(bus, destination, path, interface, member, "ti", t, i);
}
std::optional<std::uint32_t> portal_connectivity() {
  std::uint32_t value = 0;
  const int r = connection(Bus::session).run([&](void* b, Error* error) {
    void* reply = nullptr;
    int result = library().call_method(b, portal, portal_path, "org.freedesktop.portal.NetworkMonitor",
                                       "GetConnectivity", error, &reply, "");
    if (result >= 0) result = library().message_read(reply, "u", &value);
    if (reply) library().message_unref(reply);
    return result;
  });
  if (r < 0) return std::nullopt;
  return value;
}
bool portal_open_uri(const std::string& uri) {
  // Parent window "" (none) and no options.
  return call(Bus::session, portal, portal_path, "org.freedesktop.portal.OpenURI", "OpenURI", "ssa{sv}", "",
              uri.c_str(), 0u);
}
namespace {
// A portal request's outcome: the Response signal on the request's object.
struct Response {
  std::string request;  // the handle OpenURI returned; empty until then
  std::vector<std::pair<std::string, std::uint32_t>> seen;  // signals before the handle was known
  std::optional<std::uint32_t> code;
};
int on_response(void* message, void* user, Error*) {
  auto& r = *static_cast<Response*>(user);
  const char* path = library().message_get_path(message);
  std::uint32_t code = 0;
  if (!path || library().message_read(message, "u", &code) < 0) return 0;
  if (r.request.empty()) r.seen.emplace_back(path, code);
  else if (r.request == path) r.code = code;
  return 0;
}
}  // namespace
bool portal_open_uri_traced(const std::string& uri, std::function<void(const std::string&)> report) {
  const auto& l = library();
  if (!l.loaded || !l.signals) {
    report(l.loaded ? "libsystemd lacks the signal functions; untraced" : "no libsystemd");
    return portal_open_uri(uri);
  }
  void* bus = nullptr;
  if (l.open_user(&bus) < 0) {
    report("the session bus could not be reached");
    return false;
  }
  auto response = std::make_unique<Response>();
  if (l.add_match(bus, nullptr,
                  "type='signal',sender='org.freedesktop.portal.Desktop',"
                  "interface='org.freedesktop.portal.Request',member='Response'",
                  on_response, response.get()) < 0)
    report("could not watch for the portal's Response");
  Error error;
  void* reply = nullptr;
  const auto start = std::chrono::steady_clock::now();
  int r = l.call_method(bus, portal, portal_path, "org.freedesktop.portal.OpenURI", "OpenURI", &error, &reply,
                        "ssa{sv}", "", uri.c_str(), 0u);
  const char* handle = nullptr;
  if (r >= 0 && reply) r = l.message_read(reply, "o", &handle);
  if (r < 0) {
    report(std::string("OpenURI refused: ") + (error.name ? error.name : "transport error") + " " +
           (error.message ? error.message : std::to_string(r)));
    l.error_free(&error);
    if (reply) l.message_unref(reply);
    l.flush_close_unref(bus);
    return false;
  }
  response->request = handle ? handle : "";
  if (reply) l.message_unref(reply);
  l.error_free(&error);
  for (auto& [path, code] : response->seen)
    if (path == response->request) response->code = code;
  report("OpenURI accepted, request " + response->request);
  // The portal answers once the handler started, a chooser closed or it gave up.
  std::thread([bus, response = std::move(response), report = std::move(report), start] {
    const auto& l = library();
    const auto deadline = start + std::chrono::minutes(3);
    while (!response->code && std::chrono::steady_clock::now() < deadline) {
      int n;
      while ((n = l.process(bus, nullptr)) > 0 && !response->code) {}
      if (n < 0) break;
      if (response->code) break;
      l.wait(bus, 1'000'000);
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    if (response->code)
      report("portal Response " + std::to_string(*response->code) +
             (*response->code == 0 ? " (opened)" : *response->code == 1 ? " (cancelled by the user)" : " (failed)") +
             " after " + std::to_string(ms.count()) + " ms");
    else
      report("no portal Response within " + std::to_string(ms.count()) + " ms");
    l.flush_close_unref(bus);
  }).detach();
  return true;
}
bool portal_open_file(int fd) {
  return call(Bus::session, portal, portal_path, "org.freedesktop.portal.OpenURI", "OpenFile", "sha{sv}", "", fd, 0u);
}
bool portal_open_directory(int fd) {
  return call(Bus::session, portal, portal_path, "org.freedesktop.portal.OpenURI", "OpenDirectory", "sha{sv}", "", fd,
              0u);
}
std::optional<std::int32_t> portal_min_nice() {
  return i32_property(Bus::session, portal, portal_path, "org.freedesktop.portal.Realtime", "MinNiceLevel");
}
bool portal_thread_high_priority(std::uint64_t pid, std::uint64_t tid, std::int32_t nice) {
  return call(Bus::session, portal, portal_path, "org.freedesktop.portal.Realtime", "MakeThreadHighPriorityWithPID",
              "tti", pid, tid, nice);
}
}  // namespace venture::dbus
