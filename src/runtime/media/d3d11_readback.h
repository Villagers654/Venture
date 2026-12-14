#pragma once

#include "media/ffmpeg_api.h"
#include <libavutil/hwcontext_d3d11va.h>

namespace venture::media {
// One staging texture per outstanding MediaCodec buffer. An aliasing shared_ptr
// keeps the mapping alive until the consumer releases its buffer. Only the
// decoder worker reuses slots, under FFmpeg's immediate-context lock.
class D3D11Readback {
  struct Lock {
    AVD3D11VADeviceContext* device;
    explicit Lock(AVD3D11VADeviceContext* d):device(d){device->lock(device->lock_ctx);}
    ~Lock(){device->unlock(device->lock_ctx);}
  };
  std::shared_ptr<Library> library;
  AVBufferRef* owner;
  AVD3D11VADeviceContext* device;
  ID3D11Texture2D* staging=nullptr;
  bool mapped=false;
 public:
  D3D11Readback(const std::shared_ptr<Library>& lib,AVHWFramesContext* frames)
      :library(lib),owner(lib->impl->av_buffer_ref(frames->device_ref)),
       device(static_cast<AVD3D11VADeviceContext*>(frames->device_ctx->hwctx)) {
    if(!owner)return;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=frames->width;desc.Height=frames->height;
    desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_NV12;
    desc.Usage=D3D11_USAGE_STAGING;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    device->device->CreateTexture2D(&desc,nullptr,&staging);
  }
  D3D11Readback(const D3D11Readback&)=delete;
  ~D3D11Readback(){
    if(mapped){Lock lock(device);device->device_context->Unmap(staging,0);}
    if(staging)staging->Release();
    library->impl->av_buffer_unref(&owner);
  }
  bool matches(AVHWFramesContext* frames) const {
    if(!staging || device!=frames->device_ctx->hwctx)return false;
    D3D11_TEXTURE2D_DESC desc;
    staging->GetDesc(&desc);
    return desc.Width==UINT(frames->width) && desc.Height==UINT(frames->height);
  }
  const std::byte* download(const AVFrame* frame) {
    if(!staging)return nullptr;
    Lock lock(device);
    auto* context=device->device_context;
    if(mapped){context->Unmap(staging,0);mapped=false;}
    auto* source=reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
    auto slice=UINT(reinterpret_cast<std::uintptr_t>(frame->data[1]));
    context->CopySubresourceRegion(staging,0,0,0,0,source,slice,nullptr);
    D3D11_MAPPED_SUBRESOURCE view{};
    if(FAILED(context->Map(staging,0,D3D11_MAP_READ,0,&view)))return nullptr;
    mapped=true;
    if(view.RowPitch!=UINT(frame->width))return nullptr;
    return static_cast<const std::byte*>(view.pData);
  }
};
} // namespace venture::media
