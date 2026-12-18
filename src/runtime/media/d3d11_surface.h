// D3D11VA decoder arrays are not shareable. Let the video processor crop,
// scale and convert the selected slice in one pass. Only the resulting
// single-plane RGBA is shared. Importing native NV12/P010 directly can give
// Vulkan a different chroma layout, even on drivers advertising support.
#pragma once
#include "gfx/d3d11_images.h"
#include "media/d3d11_completion.h"
#include "media/surface_pool.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <dxgi1_2.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <libavutil/hwcontext_d3d11va.h>

namespace venture::media {
class D3D11Processor {
 protected:
  template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
  Ptr<ID3D11Device5> device;
  Ptr<ID3D11VideoDevice> video;
  Ptr<ID3D11VideoContext1> processor_context;
  Ptr<ID3D11VideoProcessorEnumerator> formats;
  Ptr<ID3D11VideoProcessor> processor;
  D3D11Completion completion;
  int input_width = 0, input_height = 0, width = 0, height = 0;
  ID3D11Device* input_device = nullptr;

  static DXGI_COLOR_SPACE_TYPE color_space(const AVFrame& f) {
    const bool full = f.color_range == AVCOL_RANGE_JPEG;
    if (f.colorspace == AVCOL_SPC_BT709)
      return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    if (f.colorspace == AVCOL_SPC_BT2020_NCL || f.colorspace == AVCOL_SPC_BT2020_CL)
      return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020;
    return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
  }

 public:
  bool matches(const AVHWFramesContext& frames, int w, int h) const {
    return input_device == static_cast<AVD3D11VADeviceContext*>(frames.device_ctx->hwctx)->device &&
           input_width == frames.width && input_height == frames.height && width == w && height == h;
  }
 protected:
  bool adapter_desc(DXGI_ADAPTER_DESC& desc) const {
    Ptr<IDXGIDevice> dxgi;
    Ptr<IDXGIAdapter> adapter;
    return SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
           SUCCEEDED(adapter->GetDesc(&desc));
  }
  bool configure(const AVHWFramesContext& frames, int w, int h, DXGI_FORMAT output, const std::uint8_t* luid) {
    auto* hw = static_cast<AVD3D11VADeviceContext*>(frames.device_ctx->hwctx);
    input_device = hw->device;
    if (FAILED(input_device->QueryInterface(IID_PPV_ARGS(&device))) || FAILED(device.As(&video)) ||
        FAILED(hw->device_context->QueryInterface(IID_PPV_ARGS(&processor_context))))
      return false;
    if (luid) {
      DXGI_ADAPTER_DESC desc{};
      if (!adapter_desc(desc) || std::memcmp(&desc.AdapterLuid, luid, sizeof(LUID)) ||
          !completion.create(hw->device, hw->device_context)) return false;
    }
    input_width = frames.width;
    input_height = frames.height;
    width = w;
    height = h;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = content.OutputFrameRate = {60, 1};
    content.InputWidth = UINT(input_width);
    content.InputHeight = UINT(input_height);
    content.OutputWidth = UINT(width);
    content.OutputHeight = UINT(height);
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    UINT flags = 0;
    return SUCCEEDED(video->CreateVideoProcessorEnumerator(&content, &formats)) &&
           SUCCEEDED(formats->CheckVideoProcessorFormat(output, &flags)) &&
           (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) &&
           SUCCEEDED(video->CreateVideoProcessor(formats.Get(), 0, &processor));
  }

  bool blit(const AVHWFramesContext& frames, const AVFrame& f, ID3D11VideoProcessorOutputView* output,
            DXGI_COLOR_SPACE_TYPE source, DXGI_COLOR_SPACE_TYPE destination) {
    auto* hw = static_cast<AVD3D11VADeviceContext*>(frames.device_ctx->hwctx);
    Ptr<ID3D11VideoProcessorInputView> input;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC in{};
    in.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    in.Texture2D.ArraySlice = UINT(reinterpret_cast<std::uintptr_t>(f.data[1]));
    if (FAILED(video->CreateVideoProcessorInputView(reinterpret_cast<ID3D11Texture2D*>(f.data[0]),
                                                    formats.Get(), &in, &input))) return false;
    RECT crop{LONG(f.crop_left), LONG(f.crop_top), LONG(f.width - f.crop_right), LONG(f.height - f.crop_bottom)};
    RECT dst{0, 0, width, height};
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input.Get();
    auto* vp = processor.Get();
    auto* vc = processor_context.Get();
    hw->lock(hw->lock_ctx);
    vc->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vc->VideoProcessorSetStreamAutoProcessingMode(vp, 0, FALSE);
    vc->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &crop);
    vc->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst);
    vc->VideoProcessorSetStreamColorSpace1(vp, 0, source);
    vc->VideoProcessorSetOutputColorSpace1(vp, destination);
    bool submitted = SUCCEEDED(vc->VideoProcessorBlt(vp, output, 0, 1, &stream)) &&
                     (!completion || completion.signal());
    hw->unlock(hw->lock_ctx);
    // The mapped path reads on the same immediate context. An exported
    // texture needs the blit to retire before another API can import it.
    return submitted && (!completion || completion.wait());
  }
};

class D3D11Nv12 : public D3D11Processor {
  Ptr<ID3D11Texture2D> texture;
  Ptr<ID3D11VideoProcessorOutputView> view;
  // This is YUV -> YUV with no matrix, gamut or transfer change. Use
  // matching coefficients on both sides. Some drivers reject a BT.2020
  // pair even for simple P010 truncation. Keep RGB presentation separate.
  static constexpr auto output = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
  AVPixelFormat format = AV_PIX_FMT_NONE;
  DXGI_COLOR_SPACE_TYPE source = output;
  bool full = false;
 public:
  bool matches(const AVHWFramesContext& frames, const AVFrame& f) const {
    return format == frames.sw_format && full == (f.color_range == AVCOL_RANGE_JPEG) &&
           D3D11Processor::matches(frames, f.width, f.height);
  }
  bool create(const AVHWFramesContext& frames, const AVFrame& f) {
    if (!configure(frames, f.width, f.height, DXGI_FORMAT_NV12, nullptr)) return false;
    format = frames.sw_format;
    full = f.color_range == AVCOL_RANGE_JPEG;
    if (full) {
      // Intel's full-to-studio YUV blit filters chroma even at 1:1.
      // Keep the fast P010 truncation but normalize in nv12::convert,
      // which preserves each sample. NV12 needs no blit in that case.
      DXGI_ADAPTER_DESC desc{};
      if (adapter_desc(desc) && desc.VendorId == 0x8086) {
        if (format == AV_PIX_FMT_NV12) return false;
      } else {
        source = DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709;
      }
    }
    Ptr<ID3D11VideoProcessorEnumerator1> capabilities;
    BOOL supported = FALSE;
    const auto from = format == AV_PIX_FMT_P010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    if (FAILED(formats.As(&capabilities)) ||
        FAILED(capabilities->CheckVideoProcessorFormatConversion(from, source, DXGI_FORMAT_NV12,
                                                                 output, &supported)) || !supported) return false;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = UINT(width);
    d.Height = UINT(height);
    d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.Format = DXGI_FORMAT_NV12;
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out{};
    out.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    return SUCCEEDED(device->CreateTexture2D(&d, nullptr, &texture)) &&
           SUCCEEDED(video->CreateVideoProcessorOutputView(texture.Get(), formats.Get(), &out, &view));
  }
  bool normalized() const { return source != output; }
  ID3D11Texture2D* convert(const AVHWFramesContext& frames, const AVFrame& f) {
    return blit(frames, f, view.Get(), source, output) ? texture.Get() : nullptr;
  }
};

class D3D11Surface : public D3D11Processor {
  struct Slot {
    Ptr<ID3D11Texture2D> texture;
    Ptr<ID3D11VideoProcessorOutputView> view;
    gfx::SharedImage shared;
    HANDLE nt = nullptr;
    ~Slot() { if (nt) CloseHandle(nt); }
  };
  SurfacePool<Slot> slots;
  bool nt_handles = false, sampled = false;
  gfx::HostGpu gpu;
 public:
  bool create(const AVHWFramesContext& frames, int w, int h, const gfx::HostGpu& host) {
    gpu = host;
    // Prefer a directly sampleable import. Keep the GPU copy path
    // available on drivers that can import a transfer source only.
    const bool kmt = gpu.d3d11_kmt_sampled.fits(UINT(w), UINT(h));
    sampled = kmt || gpu.d3d11_nt_sampled.fits(UINT(w), UINT(h));
    nt_handles = sampled ? !kmt : !gpu.d3d11_kmt.fits(UINT(w), UINT(h));
    if (!sampled && nt_handles && !gpu.d3d11_nt.fits(UINT(w), UINT(h))) return false;
    return configure(frames, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, gpu.luid.data());
  }

  bool convert(const AVHWFramesContext& frames, const AVFrame& f, std::shared_ptr<const gfx::SharedImage>* image,
               bool* busy) {
    // A published slot stays immutable until the consumer's fence has
    // retired and it has released its reference. KMT handles are borrowed.
    auto slot = slots.acquire([&]() -> std::shared_ptr<Slot> {
      auto s = std::make_shared<Slot>();
      D3D11_TEXTURE2D_DESC d{};
      d.Width = UINT(width);
      d.Height = UINT(height);
      d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
      d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | (nt_handles ? D3D11_RESOURCE_MISC_SHARED_NTHANDLE : 0);
      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out{};
      out.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
      Ptr<IDXGIResource1> resource;
      HANDLE handle = nullptr;
      if (FAILED(device->CreateTexture2D(&d, nullptr, &s->texture)) ||
          FAILED(video->CreateVideoProcessorOutputView(s->texture.Get(), formats.Get(), &out, &s->view)) ||
          FAILED(s->texture.As(&resource))) return {};
      if (nt_handles) {
        if (FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                nullptr, &s->nt))) return {};
        handle = s->nt;
      } else if (FAILED(resource->GetSharedHandle(&handle))) return {};
      auto& shared = s->shared;
      shared.id = gfx::next_shared_image_id.fetch_add(1);
      shared.width = d.Width;
      shared.height = d.Height;
      shared.format = VK_FORMAT_R8G8B8A8_UNORM;
      shared.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
      if (sampled) shared.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
      shared.handle_type = nt_handles ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT
                                     : VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT;
      shared.handle = reinterpret_cast<std::intptr_t>(handle);
      shared.device_uuid = gpu.device_uuid;
      shared.driver_uuid = gpu.driver_uuid;
      return s;
    }, busy);
    if (!slot || !blit(frames, f, slot->view.Get(), color_space(f), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)) return false;
    *image = std::shared_ptr<const gfx::SharedImage>(slot, &slot->shared);
    return true;
  }
};
}  // namespace venture::media
