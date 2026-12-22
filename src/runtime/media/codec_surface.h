#pragma once

#include "android/native_window.h"
#include "media/media.h"
#include <chrono>

namespace venture::media {
inline int publish_video_frame(android::NativeWindow* window, VideoFrame& frame, std::int64_t timestamp_ns) {
  constexpr auto video = android::SurfaceProducer::video;
  if (frame.image)
    return android::publish_window_image(window, std::move(frame.image), frame.width, frame.height, timestamp_ns, video);
  return android::publish_window_rgba(window, std::move(frame.rgba), frame.width, frame.height, timestamp_ns, video);
}

// MediaCodec's Java and NDK entry points share one producer. For an
// intermediate SurfaceTexture each notification represents an input to the
// next processing stage. Overwriting an unacquired input can leave that
// stage (and its audio clock) permanently waiting for a frame.
inline std::pair<Codec::Sink,Codec::Extent> codec_surface(std::shared_ptr<android::NativeWindow> window) {
  return {[window](VideoFrame& f) {
    if(f.cancelled.stop_requested())return 0;
    const auto time=f.surface_timestamp_ns();
    if(f.render_timestamp_ns && !f.ordered) {
      // A player polling at the display refresh rate can race the next
      // scheduled release by a fraction of a millisecond. Let it acquire
      // the previous picture before replacing it. Never build a backlog
      // if the consumer is paused or the presenter is already late.
      using namespace std::chrono;
      const auto now=steady_clock::now();
      const auto due=steady_clock::time_point(nanoseconds(time));
      constexpr auto grace=milliseconds(2);
      if(due<=now && due>now-grace) {
        std::unique_lock lock(window->lock);
        const auto serial=window->texture_serial;
        if(serial && window->frame && window->frame->serial==serial+1 &&
           window->frame->timestamp_ns<time) {
          window->texture_latched.wait_until(lock,f.cancelled,due+grace,[&] {
            return window->texture_serial!=serial || !window->frame;
          });
          if(f.cancelled.stop_requested())return 0;
        }
      }
    }
    int result = publish_video_frame(window.get(), f, time);
    if(!result && f.ordered) {
      std::unique_lock lock(window->lock);
      // Only the presenter waits. Bound the wait in case an application
      // pauses its GL thread before removing the listener.
      window->texture_latched.wait_for(lock,f.cancelled,std::chrono::milliseconds(500),[&] {
        return !window->texture_listening || !window->frame || window->texture_serial==window->frame->serial;
      });
    }
    return result;
  },[window] {
    return Codec::Target(android::window_consumer_extent(window.get()),android::window_shared_image_consumer(window.get()));
  }};
}
}  // namespace venture::media
