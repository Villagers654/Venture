// The desktop mirror's window process (xr/desktop_mirror.h) and the channel
// between it and the game's process: small messages, each one whole or none,
// with OS handles attached to some. The game's process starts the window
// process as `venture-runtime --desktop-mirror <channel>`; the window process
// exits when the channel closes (the game's process ended or let it go).
#pragma once
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venture::xr {
enum class MirrorMessageType : std::uint32_t {
  // Game -> window.
  config = 1,  // MirrorConfig, then the window title (UTF-8)
  images,      // MirrorImages, one memory handle per image
  frame,       // MirrorFrame: an image holds a new frame
  typing,      // std::uint32_t: the system keyboard is open
  // Window -> game.
  size = 64,  // MirrorSize: the window's swapchain, after every change
  visible,    // std::uint32_t: shown (1) or minimized, hidden or occluded (0)
  freed,      // MirrorFrame: the window process is done with an image
  key,        // std::int32_t: an Android key code to type
  text,       // UTF-8 to type
  closed,     // the user closed the window
  log,        // std::uint32_t level (0 info, 1 warning), then UTF-8 text
};
struct MirrorConfig {
  std::uint32_t fullscreen = 0;
  std::uint8_t device_uuid[16]{};  // the game's GPU (VkPhysicalDeviceIDProperties)
};
struct MirrorSize {
  std::uint32_t width = 0, height = 0;
  std::uint32_t refresh_millihertz = 0;  // 0 when unknown
};
// Exported images of one size (gfx/shared_image.h's conventions: 2D, one mip
// and layer, optimal tiling, exclusive, dedicated allocations), released to
// VK_QUEUE_FAMILY_EXTERNAL in VK_IMAGE_LAYOUT_GENERAL before each frame
// message. A new generation replaces the last once the window process freed
// every image of it.
struct MirrorImages {
  std::uint32_t generation = 0, count = 0;
  std::uint32_t width = 0, height = 0, format = 0, usage = 0, handle_type = 0;
  std::uint32_t memory_type[4]{};
  std::uint64_t allocation_size[4]{};
  std::uint8_t device_uuid[16]{};
};
struct MirrorFrame {
  std::uint32_t generation = 0, index = 0;
};

struct MirrorMessage {
  MirrorMessageType type{};
  std::vector<std::uint8_t> data;
  // Windows: handles valid in this process, owned by the receiver. POSIX: file
  // descriptors, owned by the receiver.
  std::vector<std::intptr_t> handles;
  template <class T> bool read(T& out) const {
    if (data.size() < sizeof(T)) return false;
    std::memcpy(&out, data.data(), sizeof(T));
    return true;
  }
};

class MirrorChannel {
 public:
  // Game side: starts the window process. Null with `error` set on failure.
  static std::unique_ptr<MirrorChannel> start(std::string& error);
  // Window side: the channel named on the command line.
  static std::unique_ptr<MirrorChannel> attach(std::string_view name);
  virtual ~MirrorChannel() = default;
  // Sends `handles` (this process's, still owned by the caller) with the
  // message. False once the channel is closed.
  virtual bool send(MirrorMessageType type, std::span<const std::uint8_t> data,
                    std::span<const std::intptr_t> handles = {}) = 0;
  template <class T> bool send(MirrorMessageType type, const T& value, std::span<const std::intptr_t> handles = {}) {
    return send(type, std::span(reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)), handles);
  }
  bool send_text(MirrorMessageType type, std::string_view text) {
    return send(type, std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
  }
  // Never blocks: 1 with a message, 0 with none waiting, -1 once the other
  // end closed.
  virtual int receive(MirrorMessage& out) = 0;
  // Waits for a message: 1 with one, -1 once the other end closed. One thread
  // at a time, and never alongside receive().
  virtual int receive_blocking(MirrorMessage& out) = 0;
  // Game side: closes the channel, which ends the window process, and ends
  // it outright if it has not ended within half a second. Pending and later
  // receive_blocking calls then return -1.
  virtual void shutdown() {}
  // Game side: the window process's exit code once it ended.
  virtual std::optional<int> exit_code() { return std::nullopt; }
};
// Closes a handle received in a message and not taken.
void close_mirror_handle(std::intptr_t handle);

// `venture-runtime --desktop-mirror <channel>`: the window process's main.
int run_mirror_window(std::string_view channel);
}  // namespace venture::xr
