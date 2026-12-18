#pragma once

#include "media/ffmpeg_api.h"
#include "media/d3d11_completion.h"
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
  D3D11_TEXTURE2D_DESC desc{};
  D3D11Completion completion;
  bool mapped=false;
 public:
  D3D11Readback(const std::shared_ptr<Library>& lib,AVHWFramesContext* frames,const AVFrame& picture,bool high)
      :library(lib),owner(lib->impl->av_buffer_ref(frames->device_ref)),
       device(static_cast<AVD3D11VADeviceContext*>(frames->device_ctx->hwctx)) {
    if(!owner)return;
    // Video decoders pad their arrays (e.g. 1080 to 1088 or 1152). Crop
    // during the GPU copy so that Y and UV are adjacent for ByteBuffers.
    desc.Width=nv12_extent(picture.width);desc.Height=nv12_extent(picture.height);
    desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=high?DXGI_FORMAT_P010:DXGI_FORMAT_NV12;
    desc.Usage=D3D11_USAGE_STAGING;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    device->device->CreateTexture2D(&desc,nullptr,&staging);
    if(staging)completion.create(device->device,device->device_context);
  }
  D3D11Readback(const D3D11Readback&)=delete;
  ~D3D11Readback(){
    if(mapped){Lock lock(device);device->device_context->Unmap(staging,0);}
    if(staging)staging->Release();
    library->impl->av_buffer_unref(&owner);
  }
  bool matches(AVHWFramesContext* frames,const AVFrame& picture,bool high) const {
    return device==frames->device_ctx->hwctx && desc.Width==UINT(nv12_extent(picture.width)) &&
           desc.Height==UINT(nv12_extent(picture.height)) &&
           (desc.Format==DXGI_FORMAT_P010)==high;
  }
  // The caller's non-owning plane view is valid until this slot is reused.
  bool download(const AVFrame& frame,AVFrame& planes,ID3D11Texture2D* converted) {
    if(!staging)return false;
    auto* context=device->device_context;
    auto* source=converted?converted:reinterpret_cast<ID3D11Texture2D*>(frame.data[0]);
    auto slice=converted?0:UINT(reinterpret_cast<std::uintptr_t>(frame.data[1]));
    const D3D11_BOX box{0,0,0,desc.Width,desc.Height,1};
    bool signaled=false;
    {
      Lock lock(device);
      if(mapped){context->Unmap(staging,0);mapped=false;}
      context->CopySubresourceRegion(staging,0,0,0,0,source,slice,&box);
      signaled=completion && completion.signal();
    }
    // On older devices Map provides the synchronization itself.
    if(signaled && !completion.wait())return false;
    Lock lock(device);
    D3D11_MAPPED_SUBRESOURCE view{};
    if(FAILED(context->Map(staging,0,D3D11_MAP_READ,0,&view)))return false;
    mapped=true;
    const bool high=desc.Format==DXGI_FORMAT_P010;
    if(!view.pData || view.RowPitch<desc.Width*(high?2:1) || view.RowPitch>INT_MAX)return false;
    planes.format=high?AV_PIX_FMT_P010:AV_PIX_FMT_NV12;
    planes.width=frame.width;planes.height=frame.height;
    planes.crop_top=frame.crop_top;planes.crop_bottom=frame.crop_bottom;
    planes.crop_left=frame.crop_left;planes.crop_right=frame.crop_right;
    planes.colorspace=frame.colorspace;planes.color_range=frame.color_range;
    planes.flags=frame.flags;
    planes.chroma_location=frame.chroma_location;
    planes.color_primaries=frame.color_primaries;planes.color_trc=frame.color_trc;
    planes.best_effort_timestamp=frame.best_effort_timestamp;
    planes.data[0]=static_cast<std::uint8_t*>(view.pData);
    planes.data[1]=planes.data[0]+std::size_t(view.RowPitch)*desc.Height;
    planes.linesize[0]=planes.linesize[1]=int(view.RowPitch);
    return true;
  }
};
} // namespace venture::media
