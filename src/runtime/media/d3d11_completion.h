#pragma once
#include <d3d11_4.h>
#include <wrl/client.h>

namespace venture::media {
// One producer, at most one operation outstanding. Signal while holding
// FFmpeg's immediate-context lock, then wait *outside* that lock. A blocking
// Map while holding it can spin a CPU core and prevent the video engine
// from receiving work from the decoder's other threads.
class D3D11Completion {
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context;
  Microsoft::WRL::ComPtr<ID3D11Fence> fence;
  UINT64 value = 0;
  HANDLE event = nullptr;

 public:
  D3D11Completion() = default;
  D3D11Completion(const D3D11Completion&) = delete;
  ~D3D11Completion() { if (event) CloseHandle(event); }

  bool create(ID3D11Device* device, ID3D11DeviceContext* immediate) {
    Microsoft::WRL::ComPtr<ID3D11Device5> modern;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&modern))) ||
        FAILED(immediate->QueryInterface(IID_PPV_ARGS(&context))) ||
        FAILED(modern->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
    event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return event != nullptr;
  }
  explicit operator bool() const { return event != nullptr; }
  bool signal() {
    if (FAILED(context->Signal(fence.Get(), ++value))) return false;
    context->Flush();
    return true;
  }
  bool wait() {
    auto completed = fence->GetCompletedValue();
    if (completed < value) {
      if (FAILED(fence->SetEventOnCompletion(value, event)) ||
          WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) return false;
      completed = fence->GetCompletedValue();
    }
    return completed >= value && completed != UINT64_MAX;
  }
};
}  // namespace venture::media
