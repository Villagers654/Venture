// Copy a mapped NVDEC picture to sampleable Vulkan planes on the same GPU.
// FFmpeg 8.1's CUDA -> Vulkan transfer can free its AVVkFrame internals on
// import failure, then free them again at pool teardown. Own the interop
// resources here so an unsupported export is safe to abandon.
#pragma once

#include "common/log.h"
#include "gfx/shared_image_export.h"
#include "media/ffmpeg_api.h"
#include <array>
#include <memory>
#ifdef VENTURE_NVDEC
extern "C" {
#include <ffnvcodec/dynlink_loader.h>
#include <libavutil/hwcontext_cuda.h>
}
#endif

namespace venture::media::vulkan_video {

class NvdecUpload {
  std::array<gfx::SharedImageTarget<>, 3> planes;
  AVPixelFormat format = AV_PIX_FMT_NONE;
  AVBufferRef* device = nullptr;
#ifdef VENTURE_NVDEC
  Library::Impl* api = nullptr;
  CudaFunctions* cu = nullptr;
  AVCUDADeviceContext* hw = nullptr;
  struct Mapping {
    CUexternalMemory memory = nullptr;
    CUmipmappedArray mipmap = nullptr;
    CUarray array = nullptr;
    std::size_t row_bytes = 0;
  };
  std::array<Mapping, 3> mappings{};
  struct Current {
    CudaFunctions* driver;
    explicit Current(NvdecUpload& owner) : driver(owner.cu) {
      if (driver->cuCtxPushCurrent(owner.hw->cuda_ctx) != CUDA_SUCCESS) driver = nullptr;
    }
    ~Current() {
      CUcontext popped{};
      if (driver) driver->cuCtxPopCurrent(&popped);
    }
  };
  bool check(CUresult status, const char* what) {
    if (status == CUDA_SUCCESS) return true;
    const char* reason = nullptr;
    cu->cuGetErrorName(status, &reason);
    log::warn("media", "NVDEC {} failed ({})", what, reason ? reason : "unknown driver error");
    return false;
  }
  bool map(int i, int channels, int depth) {
    auto& shared = planes[i].shared;
    auto& mapping = mappings[i];
    CUDA_EXTERNAL_MEMORY_HANDLE_DESC memory{};
    memory.size = shared.allocation_size;
    memory.flags = 1; // CUDA_EXTERNAL_MEMORY_DEDICATED, matching SharedImageTarget
#ifdef _WIN32
    memory.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
    memory.handle.win32.handle = reinterpret_cast<HANDLE>(shared.handle);
#else
    memory.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
    memory.handle.fd = int(shared.handle);
#endif
    if (!check(cu->cuImportExternalMemory(&mapping.memory, &memory), "import Vulkan memory")) return false;
#ifdef _WIN32
    CloseHandle(memory.handle.win32.handle);
#endif
    // CUDA takes ownership of a successfully imported fd, but not an NT handle.
    shared.handle = -1;
    CUDA_EXTERNAL_MEMORY_MIPMAPPED_ARRAY_DESC array{};
    array.numLevels = 1;
    array.arrayDesc.Width = shared.width;
    array.arrayDesc.Height = shared.height;
    array.arrayDesc.Format = depth > 8 ? CU_AD_FORMAT_UNSIGNED_INT16 : CU_AD_FORMAT_UNSIGNED_INT8;
    array.arrayDesc.NumChannels = channels;
    mapping.row_bytes = shared.width * channels * (depth > 8 ? 2 : 1);
    return check(cu->cuExternalMemoryGetMappedMipmappedArray(&mapping.mipmap, mapping.memory, &array), "map plane") &&
           check(cu->cuMipmappedArrayGetLevel(&mapping.array, mapping.mipmap, 0), "get plane");
  }
#endif
 public:
  VkImage image(int i) const { return planes[i].image; }
  bool matches(const AVHWFramesContext& source, const AVFrame& f) const {
    return device && device->data == source.device_ref->data && format == source.sw_format &&
           int(planes[0].shared.width) == f.width && int(planes[0].shared.height) == f.height;
  }
#ifdef VENTURE_NVDEC
  ~NvdecUpload() {
    if (hw) {
      Current current(*this);
      if (current.driver) {
        for (auto& mapping : mappings) {
          if (mapping.mipmap) cu->cuMipmappedArrayDestroy(mapping.mipmap);
          if (mapping.memory) cu->cuDestroyExternalMemory(mapping.memory);
        }
      }
    }
    cuda_free_functions(&cu);
    if (device) api->av_buffer_unref(&device);
  }
  bool create(Library::Impl& library, const std::shared_ptr<gfx::SharedImageDevice>& dest,
              const AVHWFramesContext& source, const AVFrame& f, int depth, bool planar, bool half_height) {
    if (!dest->exportable || cuda_load_functions(&cu, nullptr) < 0 || !cu->cuImportExternalMemory ||
        !cu->cuDestroyExternalMemory || !cu->cuExternalMemoryGetMappedMipmappedArray ||
        !cu->cuMipmappedArrayGetLevel || !cu->cuMipmappedArrayDestroy) return false;
    api = &library;
    device = api->av_buffer_ref(source.device_ref);
    if (!device) return false;
    format = source.sw_format;
    hw = static_cast<AVCUDADeviceContext*>(source.device_ctx->hwctx);
    Current current(*this);
    if (!current.driver) return false;
    // NVDEC exports planar 4:4:4, or interleaved 4:2:0 / 4:2:2 chroma.
    for (int i = 0; i < (planar ? 3 : 2); ++i) {
      const bool uv = i && !planar;
      const auto single = depth > 8 ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
      const auto pair = depth > 8 ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8_UNORM;
      planes[i].context = dest;
      if (!planes[i].allocate(uv ? (f.width + 1) / 2 : f.width,
                              uv && half_height ? (f.height + 1) / 2 : f.height,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, true, uv ? pair : single) ||
          !map(i, uv ? 2 : 1, depth)) return false;
    }
    return true;
  }
  bool copy(const AVFrame& f, int count) {
    Current current(*this);
    if (!current.driver) return false;
    bool ok = true;
    for (int i = 0; i < count; ++i) {
      CUDA_MEMCPY2D transfer{};
      transfer.srcMemoryType = CU_MEMORYTYPE_DEVICE;
      transfer.srcDevice = reinterpret_cast<CUdeviceptr>(f.data[i]);
      transfer.srcPitch = f.linesize[i];
      transfer.dstMemoryType = CU_MEMORYTYPE_ARRAY;
      transfer.dstArray = mappings[i].array;
      transfer.WidthInBytes = mappings[i].row_bytes;
      transfer.Height = planes[i].shared.height;
      if (!f.data[i] || f.linesize[i] < 1 || transfer.WidthInBytes > transfer.srcPitch ||
          !check(cu->cuMemcpy2DAsync(&transfer, hw->stream), "copy plane")) {
        ok = false;
        break;
      }
    }
    // Finish even a partial transfer before the source picture is unmapped.
    return check(cu->cuStreamSynchronize(hw->stream), "finish copy") && ok;
  }
#else
  bool create(Library::Impl&, const std::shared_ptr<gfx::SharedImageDevice>&, const AVHWFramesContext&,
              const AVFrame&, int, bool, bool) { return false; }
  bool copy(const AVFrame&, int) { return false; }
#endif
};

}  // namespace venture::media::vulkan_video
