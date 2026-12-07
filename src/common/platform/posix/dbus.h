#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace venture::dbus {
// D-Bus through libsystemd's sd-bus, loaded at run time. One connection per
// bus serves the process; it is reopened after a failure, so a restarted bus
// or service is picked up. Every call fails (nullopt/false) without
// libsystemd or a reachable bus.
enum class Bus { system, session };
std::optional<std::uint32_t> u32_property(Bus bus, const char* destination, const char* path, const char* interface,
                                          const char* member);
std::optional<std::int32_t> i32_property(Bus bus, const char* destination, const char* path, const char* interface,
                                         const char* member);
// A method taking (uint64, int32) and returning nothing of interest, such as
// RealtimeKit's MakeThreadHighPriority(thread, nice).
bool call_ti(Bus bus, const char* destination, const char* path, const char* interface, const char* member,
             std::uint64_t t, std::int32_t i);

// XDG desktop portals on the session bus, which sandboxed and unsandboxed
// processes share.
// NetworkMonitor.GetConnectivity: 1 local only, 2 limited, 3 captive portal, 4 full.
std::optional<std::uint32_t> portal_connectivity();
// OpenURI.OpenURI, OpenURI.OpenFile (a file or directory descriptor, which the
// portal duplicates) and OpenURI.OpenDirectory (the folder holding the file).
// True once a portal accepted the request.
bool portal_open_uri(const std::string& uri);
bool portal_open_file(int fd);
// OpenURI.OpenURI on its own connection, reporting what the portal did: the
// call's error, or its request and, from a background thread, the request's
// Response (0 opened, 1 cancelled, 2 failed) or none within 3 minutes.
bool portal_open_uri_traced(const std::string& uri, std::function<void(const std::string&)> report);
bool portal_open_directory(int fd);
// Realtime.MakeThreadHighPriorityWithPID and its MinNiceLevel property.
std::optional<std::int32_t> portal_min_nice();
bool portal_thread_high_priority(std::uint64_t pid, std::uint64_t tid, std::int32_t nice);
}  // namespace venture::dbus
