#include "media/media.h"
#include "platform/cpu_affinity.h"
#include "platform/process_info.h"
#include "platform/timed_wait.h"
#include "core/error.h"
#include "audio/audio.h"
#include "common/log.h"
#include "common/paths.h"
#include "common/environment.h"
#include "av_telemetry.h"
#include <format>
#include "hle/libc/vfs.h"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <climits>
#include <cstring>
#include <limits>
#include <mutex>
#include <future>
#include <condition_variable>
#include <deque>
#include <optional>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "media/ffmpeg_api.h"
#include "media/nv12.h"
#ifdef _WIN32
#include "media/d3d11_readback.h"
#include "media/d3d11_surface.h"
#include <initguid.h>
#include <dxva.h>
#endif
#include "media/vulkan_video.h"
#include "gfx/shared_image.h"

namespace venture::media {
namespace {
constexpr std::size_t max_packet = 4*1024*1024;
constexpr std::size_t max_video_packet = 16*1024*1024;
constexpr unsigned max_streams = 128;  // remuxes can contain dozens of subtitle/audio tracks
constexpr std::int64_t max_duration_us = 86400LL*1000000;
// Keep demuxed metadata and the MediaCodec name lookup in agreement.
constexpr struct { AVCodecID id; std::string_view mime; } formats[] = {
    {AV_CODEC_ID_H264,"video/avc"}, {AV_CODEC_ID_HEVC,"video/hevc"},
    {AV_CODEC_ID_VP8,"video/x-vnd.on2.vp8"}, {AV_CODEC_ID_VP9,"video/x-vnd.on2.vp9"},
    {AV_CODEC_ID_AV1,"video/av01"}, {AV_CODEC_ID_MPEG1VIDEO,"video/mpeg"},
    {AV_CODEC_ID_MPEG2VIDEO,"video/mpeg2"}, {AV_CODEC_ID_MPEG4,"video/mp4v-es"},
    {AV_CODEC_ID_H263,"video/3gpp"}, {AV_CODEC_ID_MJPEG,"video/mjpeg"},
    {AV_CODEC_ID_VC1,"video/wvc1"}, {AV_CODEC_ID_WMV3,"video/x-ms-wmv"},
    {AV_CODEC_ID_THEORA,"video/x-theora"},
    {AV_CODEC_ID_WMV1,"video/x-ms-wmv1"}, {AV_CODEC_ID_WMV2,"video/x-ms-wmv2"},
    {AV_CODEC_ID_MSMPEG4V3,"video/divx3"}, {AV_CODEC_ID_FLV1,"video/x-flv"},
    {AV_CODEC_ID_VP6,"video/x-vnd.on2.vp6"}, {AV_CODEC_ID_VP6F,"video/x-vnd.on2.vp6f"},
    {AV_CODEC_ID_PRORES,"video/prores"}, {AV_CODEC_ID_DNXHD,"video/dnxhd"},
    {AV_CODEC_ID_DVVIDEO,"video/dv"}, {AV_CODEC_ID_FFV1,"video/ffv1"},
    {AV_CODEC_ID_HUFFYUV,"video/huffyuv"},
    {AV_CODEC_ID_AAC,"audio/mp4a-latm"}, {AV_CODEC_ID_AAC_LATM,"audio/latm"},
    {AV_CODEC_ID_MP3,"audio/mpeg"}, {AV_CODEC_ID_MP2,"audio/mpeg-L2"},
    {AV_CODEC_ID_MP1,"audio/mpeg-L1"}, {AV_CODEC_ID_WMAV2,"audio/x-ms-wma"},
    {AV_CODEC_ID_WMAV1,"audio/x-ms-wma1"},
    {AV_CODEC_ID_OPUS,"audio/opus"}, {AV_CODEC_ID_VORBIS,"audio/vorbis"},
    {AV_CODEC_ID_AC3,"audio/ac3"}, {AV_CODEC_ID_EAC3,"audio/eac3"},
    {AV_CODEC_ID_FLAC,"audio/flac"}, {AV_CODEC_ID_ALAC,"audio/alac"},
    {AV_CODEC_ID_DTS,"audio/vnd.dts"}, {AV_CODEC_ID_TRUEHD,"audio/true-hd"},
    {AV_CODEC_ID_PCM_S16LE,"audio/raw"},
};
// The Android raw decoder expects signed little-endian PCM16. Keep the
// demuxer's storage format private so PCM in MOV, AVI and Matroska has
// exactly the same sample representation as a WAVE source.
struct PackedPcm {
  int bytes = 0;
  bool big_endian = false, floating = false;
};
PackedPcm packed_pcm(AVCodecID id) {
  switch(id) {
    case AV_CODEC_ID_PCM_U8: case AV_CODEC_ID_PCM_S8: return {1};
    case AV_CODEC_ID_PCM_S16LE: return {2};
    case AV_CODEC_ID_PCM_S16BE: return {2,true};
    case AV_CODEC_ID_PCM_S24LE: return {3};
    case AV_CODEC_ID_PCM_S24BE: return {3,true};
    case AV_CODEC_ID_PCM_S32LE: return {4};
    case AV_CODEC_ID_PCM_S32BE: return {4,true};
    case AV_CODEC_ID_PCM_F32LE: return {4,false,true};
    case AV_CODEC_ID_PCM_F32BE: return {4,true,true};
    case AV_CODEC_ID_PCM_F64LE: return {8,false,true};
    case AV_CODEC_ID_PCM_F64BE: return {8,true,true};
    default: return {};
  }
}
std::size_t packet_limit(const Track& track) {
  // A single high-bitrate UHD keyframe can be larger than the normal
  // MediaCodec input slot. Keep the packet queue bounded at every size.
  return track.mime.starts_with("video/") && std::int64_t(track.width)*track.height>=3840LL*2160
           ? max_video_packet : max_packet;
}
constexpr AVRational microseconds{1,1000000};
bool extended_yuv(AVCodecID codec, int format) {
  if(codec!=AV_CODEC_ID_H264 && codec!=AV_CODEC_ID_HEVC)return false;
  switch(format) {
    case AV_PIX_FMT_YUV420P10:return codec==AV_CODEC_ID_H264;
    case AV_PIX_FMT_YUV422P:case AV_PIX_FMT_YUV422P10:return true;
    case AV_PIX_FMT_YUV420P12:case AV_PIX_FMT_YUV422P12:
    case AV_PIX_FMT_YUV444P:case AV_PIX_FMT_YUV444P10:case AV_PIX_FMT_YUV444P12:return codec==AV_CODEC_ID_HEVC;
    default:return false;
  }
}
bool hardware_video_allowed() {
  if(venture::environment::getenv("VENTURE_MEDIA_SOFTWARE_VIDEO")){log::info("media","Hardware video disabled by software diagnostic");return false;}
  // D3D11 does not honor Vulkan ICD overrides, and a decode queue is a real
  // GPU engine. Software/suite/CPU policy admission must therefore opt out
  // before any hardware device is created.
  if(auto background=venture::environment::getenv("VENTURE_GPU_POLICY_BACKGROUND");background && *background){log::info("media","Hardware video disabled for background admission {}",background);return false;}
  auto admitted=venture::environment::getenv("VENTURE_GPU_POLICY_ADMITTED");
  auto allowed=!admitted || std::string_view(admitted).find("hardware")!=std::string_view::npos;
  if(!allowed)log::info("media","Hardware video disabled for admission {}",admitted);
  return allowed;
}
#ifdef _WIN32
using Module = HMODULE;
Module load(const std::filesystem::path& p) { return LoadLibraryW(p.c_str()); }
void unload(Module m) { if(m) FreeLibrary(m); }
void* symbol(Module m,const char* n) { return reinterpret_cast<void*>(GetProcAddress(m,n)); }
#else
using Module = void*;
Module load(const std::filesystem::path& p) { return dlopen(p.c_str(),RTLD_NOW|RTLD_LOCAL); }
void unload(Module m) { if(m) dlclose(m); }
void* symbol(Module m,const char* n) { return dlsym(m,n); }
#endif
}
AVCodecID codec_id(std::string_view mime) {
  for(const auto& format:formats)if(format.mime==mime)return format.id;
  return AV_CODEC_ID_NONE;
}
void configure_video_context(AVCodecContext& codec,const Track& t,bool shared_consumer) {
  // MediaCodec accepts a MediaFormat and compressed packets separately.
  // Supply the same container defaults that avcodec_parameters_to_context
  // would, so an untagged bitstream still uses the file's matrix and range.
  // The decoder can override them with explicit sequence metadata.
  switch(t.color_standard) {
    case 1:codec.colorspace=AVCOL_SPC_BT709;break;
    case 2:codec.colorspace=AVCOL_SPC_BT470BG;break;
    case 4:codec.colorspace=AVCOL_SPC_SMPTE170M;break;
    case 6:codec.colorspace=AVCOL_SPC_BT2020_NCL;break;
  }
  switch(t.color_transfer) {
    case 1:codec.color_trc=AVCOL_TRC_LINEAR;break;
    case 3:codec.color_trc=AVCOL_TRC_BT709;break;
    case 6:codec.color_trc=AVCOL_TRC_SMPTE2084;break;
    case 7:codec.color_trc=AVCOL_TRC_ARIB_STD_B67;break;
  }
  if(t.color_range==1)codec.color_range=AVCOL_RANGE_JPEG;
  if(t.color_range==2)codec.color_range=AVCOL_RANGE_MPEG;

  // A stream may contain one slice per picture. Slice-only threading then
  // serializes even very large pictures; bounded frame threading works for
  // those streams without depending on a hardware decoder.
  const bool large_avc=t.mime=="video/avc" && (t.width>4096 || t.height>4096);
  // 8K60 AVC can exceed the hardware's coded extent. Leave two logical
  // processors for presentation and audio on larger machines.
  const auto pixels=std::uint64_t(t.width)*t.height;
  const int cpus=int(platform::usable_cpu_count());
  codec.thread_type=FF_THREAD_FRAME|FF_THREAD_SLICE;
  codec.thread_count=large_avc?std::clamp(cpus-2,4,16):pixels>4096ULL*2160?8:4;
  if(codec.hw_device_ctx) {
    const auto engine=reinterpret_cast<const AVHWDeviceContext*>(codec.hw_device_ctx->data)->type;
    if(engine==AV_HWDEVICE_TYPE_CUDA || engine==AV_HWDEVICE_TYPE_VAAPI) {
      // libavcodec submits pictures to a single hardware decoder. Keep its
      // surface pool independent of the software frame-thread count.
      codec.thread_type=FF_THREAD_SLICE;
      codec.thread_count=1;
    } else if(engine==AV_HWDEVICE_TYPE_VULKAN) {
      // FFmpeg's Vulkan contexts share one video session. Frame threads
      // compete on it and can even lose the device on large pictures.
      codec.thread_type=FF_THREAD_SLICE;
    } else if(t.mime=="video/avc") {
      // D3D11VA submits frames asynchronously. Additional frame threads
      // hold decoder surfaces and delay first output by a frame each.
      // Two frame threads already saturate 8K AVC Surface delivery.
      // Each additional NV12 picture there costs another 48 MiB.
      codec.thread_count=std::min(codec.thread_count,shared_consumer?(large_avc?2:4):8);
    }
    return;
  }
  codec.thread_count=std::min(codec.thread_count,cpus);
  // Decoding 8K Main10 in software can retain almost 2 GiB in reference
  // pictures, frame-thread workspaces and the converted picture. Prefer
  // parallel work within a frame when the process can't afford that queue.
  platform::MemoryHeadroom memory;
  if(pixels>=3840ULL*2160 && platform::memory_headroom(memory) && memory.available<pixels*80) {
    if(t.mime=="video/av01")codec.flags|=AV_CODEC_FLAG_LOW_DELAY; // dav1d max_frame_delay=1
    else if(t.mime=="video/hevc")codec.thread_type=FF_THREAD_SLICE; // includes wavefront parallelism
    else codec.thread_count=std::min(codec.thread_count,2);
  }
}
Library::Impl::~Impl() {
#ifdef _WIN32
  if (video_device) av_buffer_unref(&video_device);
#endif
  for(auto i=modules.rbegin();i!=modules.rend();++i) unload(static_cast<Module>(*i));
}
Library::Library(const std::filesystem::path& dir):impl(std::make_unique<Impl>()) {
  if(!dir.is_absolute()) return;
#ifdef _WIN32
  // Dependencies first: avcodec imports swresample (the Opus decoder resamples with it).
  const char* names[] = {"avutil-60.dll","swresample-6.dll","avcodec-62.dll","avformat-62.dll","swscale-9.dll"};
#else
  const char* names[] = {"libavutil.so.60","libswresample.so.6","libavcodec.so.62","libavformat.so.62","libswscale.so.9"};
#endif
  for(auto name:names) {
    auto module=load(dir/name);
    if(!module) { log::warn("media","LGPL audio libraries unavailable; unsupported media"); return; }
    impl->modules.push_back(module);
  }
#define RESOLVE(n) \
  for(auto module:impl->modules) if(auto p=symbol(static_cast<Module>(module),#n)) {impl->n=reinterpret_cast<decltype(impl->n)>(p);break;} \
  if(!impl->n) {log::warn("media","Audio backend missing required export {}",#n);return;}
  MEDIA_FUNCTIONS(RESOLVE)
  MEDIA_HASH_FUNCTIONS(RESOLVE)
#undef RESOLVE
  if((impl->avutil_version()>>16)!=60 || (impl->avcodec_version()>>16)!=62 ||
     (impl->avformat_version()>>16)!=62) {
    log::warn("media","Audio backend ABI unsupported"); return;
  }
  // No guest paths/metadata are emitted by FFmpeg's arbitrary-data diagnostics.
  impl->av_log_set_level(venture::environment::getenv("VENTURE_MEDIA_FFMPEG_LOG")?AV_LOG_WARNING:AV_LOG_QUIET);
  impl->av_max_alloc(128*1024*1024);
  impl->ready=true;
}
Library::~Library()=default;
bool Library::available() const {return impl->ready;}
std::shared_ptr<Library> Library::get() {
  static auto value=std::make_shared<Library>(paths::executable().parent_path());
  return value;
}
Input file_input(std::shared_ptr<hle::libc::File> file,std::int64_t off,std::int64_t len) {
  hle::libc::Stat stat;
  if(!file || off<0 || len<0 || file->stat(&stat) || stat.size<off) return {};
  len=std::min(len,stat.size-off);
  return {len,[file=std::move(file),off,len](void* out,std::uint64_t size,std::int64_t pos) {
    if(pos<0 || pos>len) return std::int64_t(-1);
    return file->pread(out,std::min<std::uint64_t>(size,len-pos),off+pos);
  }};
}
Input fd_input(int fd,std::int64_t off,std::int64_t len) {
  return file_input(hle::libc::FdTable::get().file(fd),off,len);
}
Input path_input(std::string_view path) {
  if(path.starts_with("file://")) path.remove_prefix(7);
  if(path.find("://")!=path.npos) return {};
  std::string name(path);
  auto fd=hle::libc::fd_open(name.c_str(),0);
  if(fd<0) return {};
  auto input=fd_input(static_cast<int>(fd),0,INT64_MAX);
  hle::libc::FdTable::get().close(static_cast<int>(fd));
  return input;
}
Input callback_input(std::int64_t length, Input::ReadAt read, bool share_tracks) {
  if(!read || length==0 || length<-1)return {};
  // Reading one packet at a time from an SMB source can cost a network
  // round trip per packet. Keep the first probe small, then amortize
  // sequential reads. Run every callback on the calling thread (NDK
  // callbacks may require guest TLS) and never spool the entire movie.
  struct Block {
    std::int64_t offset=0;
    std::size_t valid=0;
    std::vector<std::byte> data;
  };
  struct Cache {
    std::mutex mutex;
    std::vector<Block> blocks;
    std::size_t next=0;
  };
  auto cache=std::make_shared<Cache>();
  cache->blocks.resize(share_tracks?16:2);
  return {length,[cache,length,read=std::move(read)](void* dst,std::uint64_t size,std::int64_t pos)->std::int64_t {
    if(pos<0)return -1;
    std::lock_guard lock(cache->mutex);
    const auto end=length<0?INT64_MAX:length;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::uint64_t done=0;
    while(done<size && pos<end) {
      auto& blocks=cache->blocks;
      auto found=std::find_if(blocks.begin(),blocks.end(),[&](const Block& b) {
        return pos>=b.offset && std::uint64_t(pos-b.offset)<b.valid;
      });
      if(found==blocks.end()) {
        found=blocks.begin()+cache->next;
        cache->next=(cache->next+1)%blocks.size();
        found->offset=pos;found->valid=0;
        const auto want=std::min<std::int64_t>(end-pos,pos<65536?65536-pos:512*1024);
        found->data.resize(std::size_t(want));
        auto& valid=found->valid;
        while(valid<found->data.size() && valid<size-done) {
          if(std::chrono::steady_clock::now()>deadline)return -1;
          const auto left=found->data.size()-valid;
          auto n=read(found->data.data()+valid,left,pos+std::int64_t(valid));
          if(n<0 || std::uint64_t(n)>left)return -1;
          if(!n) {
            if(!valid)return std::int64_t(done);
            break;
          }
          valid+=std::size_t(n);
        }
      }
      const auto skip=std::size_t(pos-found->offset);
      const auto n=std::min<std::uint64_t>(size-done,found->valid-skip);
      std::memcpy(static_cast<std::byte*>(dst)+done,found->data.data()+skip,n);
      done+=n;pos+=std::int64_t(n);
    }
    return std::int64_t(done);
  },true};
}
// A RIFF/WAVE source, read as Android's WAVExtractor reads it: one
// "audio/raw" track of 16-bit PCM whatever the stored sample format.
struct Wav {
  std::int64_t data=0,frames=0,frame=0;
  int format=0,bits=0,channels=0,rate=0;
  std::uint32_t channel_mask=0;
  int frame_bytes() const {return channels*bits/8;}
};
struct Extractor::Impl {
  std::shared_ptr<Library> library;
  Input input;
  std::optional<Wav> wav;
  AVFormatContext* format=nullptr;
  AVIOContext* io=nullptr;
  AVPacket* packet=nullptr;
  std::int64_t position=0,origin_us=0;
  std::vector<Track> tracks;
  std::vector<int> track_for_stream;
  std::vector<std::int64_t> packet_ticks;
  std::vector<bool> selected;
  Sample current;
  bool pending=false;
  std::vector<std::uint8_t> wav_input;
  bool read_next();
  std::string hash;
  int failure=0;
  std::atomic<bool> cancelled{false};
  std::chrono::steady_clock::time_point deadline;
  explicit Impl(std::shared_ptr<Library> l):library(std::move(l)) {}
  auto& api() {return *library->impl;}
  void close() {
    if(packet) api().av_packet_free(&packet);
    if(format) api().avformat_close_input(&format);
    if(io) {api().av_free(io->buffer);io->buffer=nullptr;api().avio_context_free(&io);}
    tracks.clear();track_for_stream.clear();packet_ticks.clear();selected.clear();current={};pending=false;hash.clear();failure=0;wav.reset();origin_us=0;
  }
  int probe_header(const AVInputFormat** format_hint=nullptr);
  bool advance_wav();
  ~Impl() {close();}
  static int interrupted(void* p) {
    auto& s=*static_cast<Impl*>(p);
    return s.cancelled || std::chrono::steady_clock::now()>s.deadline;
  }
  static int read(void* p,std::uint8_t* buffer,int n) {
    auto& s=*static_cast<Impl*>(p);
    if(interrupted(p)) return AVERROR_EXIT;
    auto got=s.input.read_at(buffer,std::max(n,0),s.position);
    if(got<0 || got>n) return AVERROR(EIO);
    if(!got) return AVERROR_EOF;
    s.position+=got; return static_cast<int>(got);
  }
  static std::int64_t seek_io(void* p,std::int64_t off,int whence) {
    auto& s=*static_cast<Impl*>(p);
    if(whence&AVSEEK_SIZE) return s.input.length<0?AVERROR(ENOSYS):s.input.length;
    whence &= ~AVSEEK_FORCE;
    std::int64_t base=whence==SEEK_SET?0:whence==SEEK_CUR?s.position:whence==SEEK_END?s.input.length:-1;
    if(base<0 || (off>0 && base>INT64_MAX-off) || (off<0 && off<-base)) return AVERROR(EINVAL);
    auto next=base+off;
    if(next<0 || (s.input.length>=0 && next>s.input.length)) return AVERROR(EINVAL);
    return s.position=next;
  }
  void begin() { deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5); }
};
namespace {
std::uint32_t le16(const std::uint8_t* p) {return p[0]|(p[1]<<8);}
std::uint32_t le32(const std::uint8_t* p) {return p[0]|(p[1]<<8)|(p[2]<<16)|(std::uint32_t(p[3])<<24);}
template <typename T> std::int16_t pcm_float(T v) {
  if(!std::isfinite(v))return 0;
  return static_cast<std::int16_t>(std::lrint(std::clamp(v*T(32768),T(-32768),T(32767))));
}
// Android's 16-bit PCM from a WAVE sample: unsigned 8-bit, signed 16/24/32-bit
// or 32-bit IEEE float, little endian.
std::int16_t wav_sample(const std::uint8_t* p,int format,int bits) {
  if(format==3) {
    float v;std::memcpy(&v,p,4);
    return pcm_float(v);
  }
  switch(bits) {
    case 8:return static_cast<std::int16_t>((int(p[0])-128)*256);
    case 16:return static_cast<std::int16_t>(le16(p));
    case 24:return static_cast<std::int16_t>(le16(p+1));
    default:return static_cast<std::int16_t>(le16(p+2));
  }
}
bool unpack_pcm(AVCodecID id,const AVPacket& packet,int channels,std::vector<std::byte>& out) {
  const auto format=packed_pcm(id);
  if(!format.bytes || channels<1 || channels>8 || packet.size%(format.bytes*channels))return false;
  const auto count=std::size_t(packet.size)/format.bytes;
  if(count>max_packet/2)return false;
  out.resize(count*2);
  const auto* src=packet.data;
  if(id==AV_CODEC_ID_PCM_S16LE) {
    if(count)std::memcpy(out.data(),src,out.size());
    return true;
  }
  for(std::size_t i=0;i<count;++i,src+=format.bytes) {
    std::int16_t value;
    if(format.bytes==1)value=std::int16_t((int(*src)-(id==AV_CODEC_ID_PCM_U8?128:0))*256);
    else if(format.floating) {
      std::uint8_t le[8];
      if(format.big_endian)std::reverse_copy(src,src+format.bytes,le);
      auto* p=format.big_endian?le:src;
      if(format.bytes==4)value=wav_sample(p,3,32);
      else {double v;std::memcpy(&v,p,8);value=pcm_float(v);}
    } else if(format.big_endian)value=std::int16_t(src[0]*256+src[1]);
    else value=std::int16_t(le16(src+format.bytes-2));
    std::memcpy(out.data()+i*2,&value,2);
  }
  return true;
}
}
// 1 for a supported RIFF/WAVE source, 0 for another container, negative for
// a WAVE source Android's WAVExtractor would not play as audio/raw either:
// PCM (format 1) of 8, 16, 24 or 32 bits, IEEE float (3) of 32 bits, or
// WAVE_FORMAT_EXTENSIBLE with one of those subformats, 1 to 8 channels.
int Extractor::Impl::probe_header(const AVInputFormat** format_hint) {
  std::array<std::uint8_t,40> head{};
  if((input.length>=0 && input.length<12) || input.read_at(head.data(),12,0)!=12)return 0;
  // Custom AVIO has no filename. The raw DTS probe needs more than three
  // core frames, which loses short DTS-HD clips. Reuse the header read to
  // recognize the core sync word. FFmpeg still validates the bitstream.
  if(format_hint && (!std::memcmp(head.data(),"\x7f\xfe\x80\x01",4) ||
                     !std::memcmp(head.data(),"\xfe\x7f\x01\x80",4)))
    *format_hint=api().av_find_input_format("dts");
  if(std::memcmp(head.data(),"RIFF",4) || std::memcmp(head.data()+8,"WAVE",4))return 0;
  Wav w;bool format=false;
  std::int64_t offset=12;
  for(int chunks=0;chunks<4096 && (input.length<0 || offset<=input.length-8);++chunks) {
    if(input.read_at(head.data(),8,offset)!=8)break;
    const std::int64_t size=le32(head.data()+4),body=offset+8;
    if(!std::memcmp(head.data(),"fmt ",4)) {
      if(size<16)break;
      auto n=std::min<std::int64_t>(size,40);
      if(input.read_at(head.data(),n,body)!=n)break;
      w.format=static_cast<int>(le16(head.data()));w.channels=static_cast<int>(le16(head.data()+2));
      w.rate=static_cast<int>(std::min<std::uint32_t>(le32(head.data()+4),INT_MAX));w.bits=static_cast<int>(le16(head.data()+14));
      w.channel_mask=w.format==0xfffe && n>=26?le32(head.data()+20):0;
      if(w.format==0xfffe)w.format=n>=26?static_cast<int>(le16(head.data()+24)):0;
      format=true;
    } else if(!std::memcmp(head.data(),"data",4)) {
      if(!format)break;
      const bool pcm=w.format==1 && (w.bits==8 || w.bits==16 || w.bits==24 || w.bits==32);
      const bool flt=w.format==3 && w.bits==32;
      if((!pcm && !flt) || w.channels<1 || w.channels>8 || w.rate<=0 || w.rate>384000) {
        log::warn("media","WAV source unsupported: format {:#x}, {} bits, {} channels, {} Hz",w.format,w.bits,w.channels,w.rate);
        return -1;
      }
      // A streamed WAVE file may leave the data size unset (0 or ~0): read to its end.
      const auto available=input.length<0?std::int64_t(UINT32_MAX):input.length-body;
      const auto bytes=size==0 || size>available?available:size;
      w.data=body;w.frames=bytes/w.frame_bytes();
      Track track;track.mime="audio/raw";track.rate=w.rate;track.channels=w.channels;track.channel_mask=w.channel_mask;
      if(input.length>=0 || bytes!=UINT32_MAX)track.duration_us=w.frames*1000000/w.rate;
      log::info("media","WAV track 0: audio/raw ({}-bit {}), {} Hz, {} channels, {} us",
        w.bits,w.format==3?"float":"PCM",w.rate,w.channels,track.duration_us);
      tracks.push_back(std::move(track));selected.assign(1,false);wav=w;
      return 1;
    }
    offset=body+size+(size&1);
  }
  log::warn("media","WAV source invalid");
  return -1;
}
bool Extractor::Impl::advance_wav() {
  auto& w=*wav;
  if(!selected[0] || w.frame>=w.frames)return false;
  // Android's WAVSource reads up to 32 KiB of PCM per sample.
  const auto frame_bytes=w.frame_bytes();
  const auto count=std::min<std::int64_t>(w.frames-w.frame,std::max(1,32768/(w.channels*2)));
  const auto size=static_cast<std::size_t>(count*frame_bytes);
  const bool direct=w.bits==16 && w.format==1;
  if(direct)current.bytes.resize(size);
  else wav_input.resize(size);
  void* data=direct?static_cast<void*>(current.bytes.data()):wav_input.data();
  auto got=input.read_at(data,size,w.data+w.frame*frame_bytes);
  if(got<0 || got>static_cast<std::int64_t>(size)){current.bytes.clear();failure=unsupported;return false;}
  const auto frames=got/frame_bytes;
  const auto samples=static_cast<std::size_t>(frames*w.channels);
  current.bytes.resize(samples*2);
  if(!frames)return false;
  if(!direct)for(std::size_t i=0;i<samples;++i) {
    auto v=wav_sample(wav_input.data()+i*(w.bits/8),w.format,w.bits);
    std::memcpy(current.bytes.data()+i*2,&v,2);
  }
  current.track=0;current.flags=1;current.time_us=w.frame*1000000/w.rate;
  w.frame+=frames;
  return true;
}
Extractor::Extractor(std::shared_ptr<Library> l):impl(std::make_unique<Impl>(std::move(l))) {}
Extractor::~Extractor()=default;
int Extractor::open(Input input) {return open(std::move(input),{});}
int Extractor::open(Input input,std::string_view same_source_hash) {
  auto& s=*impl;
  s.close();s.cancelled=false;s.position=0;
  if(!input.read_at || (input.length<=0 && !(input.streamed && input.length==-1)))return unsupported;
  s.input=std::move(input);s.begin();
  // WAVE needs no FFmpeg component: Android's WAVExtractor is native too.
  if(!s.library->available()) {
    auto wav=s.probe_header();
    if(wav<=0)s.close();
    return wav>0?0:unsupported;
  }
  auto& a=s.api();
  // Keep capture-filter identities stable. Ordinary playback should not
  // read hundreds of MiB for a log identifier, nor seek a network source
  // to the end before the demuxer has even read its header. MediaPlayer's
  // second extractor opens the same immutable input and reuses its ID.
  if(!same_source_hash.empty())s.hash=same_source_hash;
  else {
    const bool capture=venture::environment::getenv("VENTURE_AUDIO_CAPTURE_SOURCE_SHA256")!=nullptr;
    const std::int64_t sample=capture?4LL*1024*1024:65536;
    const std::int64_t whole_limit=capture?512LL*1024*1024:2*sample;
    const bool sampled=s.input.length>whole_limit || s.input.streamed;
    auto sha=a.av_sha_alloc();if(!sha)return unsupported;
    a.av_sha_init(sha,256);
    if(sampled) {
      std::array<std::uint8_t,8> size{};
      for(int i=0;i<8;++i) size[i]=static_cast<std::uint8_t>(static_cast<std::uint64_t>(s.input.length)>>(8*i));
      a.av_sha_update(sha,size.data(),size.size());
    }
    std::array<std::uint8_t,65536> bytes{};
    auto hash_range=[&](std::int64_t offset,std::int64_t end) {
      while(offset<end) {
        if(Impl::interrupted(&s)) return false;
        auto count=std::min<std::int64_t>(bytes.size(),end-offset);
        auto got=s.input.read_at(bytes.data(),count,offset);
        if(got==0 && s.input.length<0) {
          s.input.length=offset;
          return offset>0;
        }
        if(got<=0 || got>count) return false;
        a.av_sha_update(sha,bytes.data(),static_cast<std::size_t>(got));offset+=got;
      }
      return true;
    };
    const bool tail=sampled && s.input.length>=0 && (capture || !s.input.streamed);
    const auto prefix=s.input.length<0?sample:sampled?std::min(sample,s.input.length):s.input.length;
    if(!hash_range(0,prefix) ||
       (tail && !hash_range(std::max<std::int64_t>(0,s.input.length-sample),s.input.length))) {
      a.av_free(sha);return unsupported;
    }
    std::array<std::uint8_t,32> digest{};a.av_sha_final(sha,digest.data());a.av_free(sha);
    const char* hex="0123456789abcdef";
    for(auto byte:digest){s.hash+=hex[byte>>4];s.hash+=hex[byte&15];}
    log::info("media","{} source SHA-256 {}: {} bytes",sampled?"Sampled":"Bounded",s.hash,s.input.length);
  }
  s.begin();
  const AVInputFormat* hint=nullptr;
  if(auto wav=s.probe_header(&hint)) {
    if(wav<0){s.close();return unsupported;}
    return 0;
  }
  auto buffer=static_cast<std::uint8_t*>(a.av_malloc(32768));
  if(!buffer) return unsupported;
  s.io=a.avio_alloc_context(buffer,32768,0,&s,Impl::read,nullptr,Impl::seek_io);
  if(!s.io) {a.av_free(buffer);return unsupported;}
  s.format=a.avformat_alloc_context();
  if(!s.format) {s.close();return unsupported;}
  s.format->pb=s.io;s.format->flags|=AVFMT_FLAG_CUSTOM_IO;
  s.format->interrupt_callback={Impl::interrupted,&s};
  s.format->probesize=1024*1024;s.format->max_analyze_duration=1000000;
  s.format->max_streams=max_streams;s.format->max_index_size=4*1024*1024;s.format->max_probe_packets=64;
  if(a.avformat_open_input(&s.format,nullptr,hint,nullptr)<0 ||
     a.avformat_find_stream_info(s.format,nullptr)<0 || s.format->nb_streams>max_streams) {
    s.close();log::warn("media","Media source unsupported or invalid");return unsupported;
  }
  // A transport stream can start hours into a broadcast. Keep every track
  // on the same movie clock and translate seeks back to the container clock.
  s.origin_us=std::max<std::int64_t>(0,s.format->start_time);
  if(s.origin_us>INT64_MAX-max_duration_us){s.close();return unsupported;}
  s.track_for_stream.resize(s.format->nb_streams,-1);
  for(unsigned i=0;i<s.format->nb_streams;++i) {
    auto st=s.format->streams[i];auto p=st->codecpar;
    // A cover JPEG isn't a video track, and a bundled font isn't codec
    // configuration. Both can be much larger than the codec header limit.
    if((st->disposition&AV_DISPOSITION_ATTACHED_PIC) || p->codec_type==AVMEDIA_TYPE_ATTACHMENT)continue;
    Track track;
    track.mime="application/octet-stream";
    for(const auto& format:formats)if(format.id==p->codec_id){track.mime=format.mime;break;}
    if(packed_pcm(p->codec_id).bytes)track.mime="audio/raw";
    track.rate=p->sample_rate;track.channels=p->ch_layout.nb_channels;
    if(p->ch_layout.order==AV_CHANNEL_ORDER_NATIVE && p->ch_layout.u.mask<=UINT32_MAX)
      track.channel_mask=std::uint32_t(p->ch_layout.u.mask);
    if(p->block_align>0 && p->block_align<=int(max_packet))track.block_align=p->block_align;
    if(p->bits_per_coded_sample>0 && p->bits_per_coded_sample<=64)track.coded_bits=p->bits_per_coded_sample;
    if(p->width<0 || p->height<0 || p->width>16384 || p->height>16384){s.close();return unsupported;}
    track.width=p->width;track.height=p->height;
    if (p->bit_rate > 0 && p->bit_rate <= INT_MAX) track.bit_rate = int(p->bit_rate);
    if(track.mime=="audio/raw" && track.channels>0 && track.channels<=8 && track.rate>0 && track.rate<=384000) {
      track.block_align=track.channels*2;track.coded_bits=16;
      track.bit_rate=track.rate*track.channels*16;
    }
    if (p->codec_type == AVMEDIA_TYPE_VIDEO) {
      track.extended_yuv=extended_yuv(p->codec_id,p->format);
      const bool elementary = (s.format->iformat->flags & AVFMT_NOTIMESTAMPS) &&
          (p->codec_id == AV_CODEC_ID_H264 || p->codec_id == AV_CODEC_ID_HEVC ||
           p->codec_id == AV_CODEC_ID_MPEG1VIDEO || p->codec_id == AV_CODEC_ID_MPEG2VIDEO);
      // AVI and Matroska's Video for Windows mappings carry a clock in
      // decode order. Feeding those ticks back as presentation timestamps
      // makes each reference picture arrive behind its B-frames.
      const std::string_view container=s.format->iformat->name;
      track.packet_clock=elementary || container=="avi" ||
          (container.starts_with("matroska") && (p->codec_id==AV_CODEC_ID_VC1 || p->codec_id==AV_CODEC_ID_WMV3));
      // The raw demuxer defaults to 25 Hz even when the bitstream
      // declares its own cadence.
      const auto rate = elementary && p->framerate.num > 0 ? p->framerate : st->avg_frame_rate;
      if (rate.num > 0 && rate.den > 0 && rate.num <= 1000LL * rate.den)
        track.frame_rate_milli = int((1000LL * rate.num + rate.den / 2) / rate.den);
      track.frame_count = std::max<std::int64_t>(0, st->nb_frames);
      for (int n = 0; n < p->nb_coded_side_data; ++n) {
        const auto& side = p->coded_side_data[n];
        std::int32_t matrix[9];
        if (side.type != AV_PKT_DATA_DISPLAYMATRIX || side.size < sizeof(matrix)) continue;
        std::memcpy(matrix, side.data, sizeof(matrix));
        const auto degrees = -a.av_display_rotation_get(matrix);
        if (std::isfinite(degrees)) track.rotation = (int(std::lround(degrees)) + 360) % 360;
      }
      // Android MediaFormat.COLOR_* constants. Leave unknowns unspecified.
      switch (p->color_space) {
        case AVCOL_SPC_BT709: track.color_standard = 1; break;
        case AVCOL_SPC_BT470BG: track.color_standard = 2; break;
        case AVCOL_SPC_SMPTE170M: track.color_standard = 4; break;
        case AVCOL_SPC_BT2020_NCL: case AVCOL_SPC_BT2020_CL: track.color_standard = 6; break;
        default: break;
      }
      switch (p->color_trc) {
        case AVCOL_TRC_LINEAR: track.color_transfer = 1; break;
        case AVCOL_TRC_BT709: case AVCOL_TRC_SMPTE170M: case AVCOL_TRC_BT2020_10:
        case AVCOL_TRC_BT2020_12: track.color_transfer = 3; break;
        case AVCOL_TRC_SMPTE2084: track.color_transfer = 6; break;
        case AVCOL_TRC_ARIB_STD_B67: track.color_transfer = 7; break;
        default: break;
      }
      if (p->color_range == AVCOL_RANGE_JPEG) track.color_range = 1;
      if (p->color_range == AVCOL_RANGE_MPEG) track.color_range = 2;
    }
    track.duration_us=st->duration==AV_NOPTS_VALUE?
      (s.format->duration==AV_NOPTS_VALUE?0:s.format->duration):a.av_rescale_q(st->duration,st->time_base,microseconds);
    if(track.duration_us<0 || track.duration_us>max_duration_us){s.close();return unsupported;}
    if(track.mime!="application/octet-stream") {
      if(p->extradata_size<0 || p->extradata_size>65536) {s.close();return unsupported;}
      if(p->extradata_size) track.config.assign(reinterpret_cast<std::byte*>(p->extradata),reinterpret_cast<std::byte*>(p->extradata)+p->extradata_size);
    }
    s.track_for_stream[i]=int(s.tracks.size());
    log::info("media","Media track {}: {} ({}), {} Hz, {} channels, {}x{}, {} us",
      s.tracks.size(),track.mime,a.avcodec_get_name(p->codec_id),track.rate,track.channels,track.width,track.height,track.duration_us);
    s.tracks.push_back(std::move(track));
  }
  if(s.tracks.empty()){s.close();return unsupported;}
  s.packet_ticks.resize(s.tracks.size());
  s.selected.resize(s.tracks.size());s.packet=a.av_packet_alloc();
  if(!s.packet) {s.close();return unsupported;}
  return 0;
}
const std::vector<Track>& Extractor::tracks() const {return impl->tracks;}
int Extractor::select(int index,bool enabled) {
  if(index<0 || static_cast<std::size_t>(index)>=impl->tracks.size()) return invalid;
  impl->selected[index]=enabled;
  // Selection calls arrive one track at a time. Reading ahead to the
  // first audio sample here could discard the entire first video GOP
  // before the client gets to select it.
  if(impl->current.track<0 || !impl->selected[impl->current.track])impl->pending=true;
  return 0;
}
bool Extractor::advance() {
  // Even if the caller never inspected it, advancing skips the current
  // sample. Seek, in contrast, positions directly at its target.
  if(impl->pending && !impl->read_next())return false;
  return impl->read_next();
}
bool Extractor::Impl::read_next() {
  auto& s=*this;
  pending=false;
  auto bytes=std::move(current.bytes);
  bytes.clear();
  current={};
  current.bytes=std::move(bytes);
  if(s.wav)return s.advance_wav();
  if(!s.format || std::none_of(s.selected.begin(),s.selected.end(),[](bool b){return b;})) return false;
  s.begin();auto& a=s.api();
  while(!s.cancelled) {
    a.av_packet_unref(s.packet);
    auto status=a.av_read_frame(s.format,s.packet);
    if(status<0){s.failure=status==AVERROR_EOF?0:unsupported;return false;}
    auto p=s.packet;
    // Late-discovered streams were never selected. Don't treat a packet
    // from one as end of file for every other track.
    if(p->stream_index<0 || static_cast<std::size_t>(p->stream_index)>=s.track_for_stream.size())continue;
    const int track=s.track_for_stream[p->stream_index];
    if(track<0 || !s.selected[track])continue;
    if(p->size<0 || static_cast<std::size_t>(p->size)>packet_limit(s.tracks[track])) {
      s.failure=unsupported;
      return false;
    }
    if(s.tracks[track].mime=="audio/raw") {
      const auto id=s.format->streams[p->stream_index]->codecpar->codec_id;
      if(!unpack_pcm(id,*p,s.tracks[track].channels,s.current.bytes)){s.failure=unsupported;return false;}
    } else if(p->size)s.current.bytes.assign(reinterpret_cast<std::byte*>(p->data),reinterpret_cast<std::byte*>(p->data)+p->size);
    s.current.track=track;s.current.flags=(p->flags&AV_PKT_FLAG_KEY)?1:0;
    std::size_t skip_size=0;
    if(auto data=a.av_packet_get_side_data(p,AV_PKT_DATA_SKIP_SAMPLES,&skip_size);data && skip_size==10) {
      std::memcpy(s.current.skip_samples.data(),data,10);s.current.has_skip_samples=true;
    }
    if(a.av_packet_get_side_data(p,AV_PKT_DATA_ENCRYPTION_INFO,nullptr))s.current.flags|=2;
    auto pts=p->pts==AV_NOPTS_VALUE?p->dts:p->pts;
    auto base=s.format->streams[p->stream_index]->time_base;
    if(s.tracks[track].packet_clock && p->dts!=AV_NOPTS_VALUE)pts=p->dts;
    if(s.tracks[track].packet_clock && (s.format->iformat->flags & AVFMT_NOTIMESTAMPS)) {
      // Accumulate in the stream time base. Rounding each frame to
      // microseconds separately drifts over the course of a movie.
      auto& ticks=s.packet_ticks[track];
      pts=ticks;
      auto duration=p->duration;
      if(duration<=0) {
        auto rate=s.tracks[track].frame_rate_milli;
        duration=a.av_rescale_q(1,{1000,rate>0?rate:25000},base);
      }
      if(duration<=0 || ticks>INT64_MAX-duration){s.current={};s.failure=unsupported;return false;}
      ticks+=duration;
    }
    const auto absolute=pts==AV_NOPTS_VALUE?s.origin_us:a.av_rescale_q(pts,base,microseconds);
    if(absolute<s.origin_us-60LL*1000000 || absolute>s.origin_us+max_duration_us) {
      s.current={};s.failure=unsupported;return false;
    }
    s.current.time_us=absolute-s.origin_us;
    return true;
  }
  return false;
}
const Sample& Extractor::sample() const {
  if(impl->pending)impl->read_next();
  return impl->current;
}
int Extractor::seek(std::int64_t time,int mode) {
  auto& s=*impl;
  if(s.wav && time>=0 && mode>=0 && mode<=2) {
    // Every PCM frame is a sync point, as in Android's WAVSource.
    s.wav->frame=std::min(s.wav->frames,time/1000000*s.wav->rate+time%1000000*s.wav->rate/1000000);
    return s.read_next()?0:unsupported;
  }
  if(!s.format || time<0 || time>max_duration_us || mode<0 || mode>2) return invalid;
  av::emit("media_extractor_seek",std::format("\"source_sha256\":\"{}\",\"time_us\":{},\"mode\":{}",s.hash,time,mode));
  s.begin();
  // A TS seek uses decode timestamps. At a rewind the first keyframe can
  // have a DTS earlier than the movie's first PTS (reordered pictures).
  const auto target=time?time+s.origin_us:0;
  if(s.api().av_seek_frame(s.format,-1,target,mode==1?0:AVSEEK_FLAG_BACKWARD)<0) return unsupported;
  for(std::size_t i=0;i<s.track_for_stream.size();++i) {
    int track=s.track_for_stream[i];
    if(track>=0 && s.tracks[track].packet_clock)
      s.packet_ticks[track]=s.api().av_rescale_q(time,microseconds,s.format->streams[i]->time_base);
  }
  return s.read_next()?0:unsupported;
}
void Extractor::cancel() {impl->cancelled=true;}
int Extractor::error() const {return impl->failure;}
const std::string& Extractor::source_hash() const {return impl->hash;}
struct Decoder::Impl {
  std::shared_ptr<Library> library;
  // Converting a retained picture uses its own AVFrame and only the
  // conversion resources. Let the decoder submit the next compressed
  // packet concurrently, but never replace those resources mid-conversion.
  std::mutex conversion_mutex;
  AVCodecContext* codec=nullptr;AVFrame* frame=nullptr;AVFrame* downloaded=nullptr;AVFrame* converted=nullptr;
  // Only the first packet can be replayed without losing reference frames.
  struct Retry { Track track; bool surface; DecodePolicy policy; };
  std::optional<Retry> retry;
  bool packet_clock=false;
  std::deque<std::int64_t> packet_times;
  bool shared_consumer=false;
  bool video_backend_logged=false;
  std::int64_t conversion_us=0;
  SwsContext* scale=nullptr;
  std::unique_ptr<vulkan_video::Converter> gpu;
#ifdef _WIN32
  std::shared_ptr<D3D11Readback> readbacks[4];
  std::unique_ptr<D3D11Nv12> nv12_processor;
  bool no_nv12_processor=false;
#endif
  std::string_view backend="software";
  // "audio/raw" (Android's raw decoder): 16-bit PCM input passes through.
  bool raw=false,raw_eos=false;int raw_rate=0,raw_channels=0;
  std::uint32_t raw_mask=0;
  std::deque<Pcm> raw_frames;
  explicit Impl(std::shared_ptr<Library> l):library(std::move(l)){}
  auto& api(){return *library->impl;}
  ~Impl(){if(codec)api().avcodec_free_context(&codec);if(frame)api().av_frame_free(&frame);if(downloaded)api().av_frame_free(&downloaded);
    if(converted)api().av_frame_free(&converted);if(scale)api().sws_freeContext(scale);}
  int receive_video();
  int convert(AVFrame* f,VideoFrame* out,int output_width,int output_height,bool nv12,bool shared_image=false,
              std::shared_ptr<const std::byte>* borrowed=nullptr);
};
bool video_mime(std::string_view mime) {return mime.starts_with("video/") && codec_id(mime)!=AV_CODEC_ID_NONE;}
namespace {
bool offers(const Library::Impl& api, const AVCodec* codec, AVHWDeviceType type) {
  for (int index = 0; auto config = api.avcodec_get_hw_config(codec, index); ++index)
    if (config->device_type == type && (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) return true;
  return false;
}
bool allow_vaapi(std::string_view preference) {
#ifdef VENTURE_VAAPI
  return preference.empty() || preference == "vaapi";
#else
  (void)preference;
  return false;
#endif
}
bool allow_nvdec(std::string_view preference, AVCodecID codec) {
  if (!preference.empty()) return preference == "cuda";
#ifdef _WIN32
  // Avoid a second graphics device just for a capability probe when
  // D3D11VA can already service the standard profiles on this host.
  return codec == AV_CODEC_ID_H264 || codec == AV_CODEC_ID_HEVC;
#else
  // The NVDEC MJPEG path can stall on individual images even when
  // native software decoding readily keeps up.
  return codec != AV_CODEC_ID_MJPEG;
#endif
}
#ifdef _WIN32
AVBufferRef* d3d11_device(Library::Impl& api, int adapter) {
  std::lock_guard lock(api.video_mutex);
  if (api.video_device) {
    auto* context = reinterpret_cast<AVHWDeviceContext*>(api.video_device->data);
    auto* device = static_cast<AVD3D11VADeviceContext*>(context->hwctx)->device;
    // MediaCodecList can query the default adapter before OpenXR selects
    // a GPU. Retain that device if it is in fact the display adapter.
    if (api.video_adapter < 0 && adapter >= 0) {
      Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
      Microsoft::WRL::ComPtr<IDXGIAdapter> current;
      DXGI_ADAPTER_DESC desc{};
      auto host = gfx::host_gpu();
      if (host && host->dxgi_adapter == adapter && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
          SUCCEEDED(dxgi->GetAdapter(&current)) && SUCCEEDED(current->GetDesc(&desc)) &&
          !std::memcmp(&desc.AdapterLuid, host->luid.data(), sizeof(LUID)))
        api.video_adapter = adapter;
    }
    if (adapter != api.video_adapter || FAILED(device->GetDeviceRemovedReason()))
      api.av_buffer_unref(&api.video_device);
  }
  if (!api.video_device) {
    auto name = std::to_string(adapter);
    if (api.av_hwdevice_ctx_create(&api.video_device, AV_HWDEVICE_TYPE_D3D11VA,
                                  adapter >= 0 ? name.c_str() : nullptr, nullptr, 0) < 0) return nullptr;
    api.video_adapter = adapter;
  }
  return api.av_buffer_ref(api.video_device);
}
// Check the adapter, not just the list of accelerators compiled into FFmpeg.
// A different profile, resolution, bit depth or chroma layout can still need
// software fallback when FFmpeg reads the actual stream header.
bool d3d11_supports(AVBufferRef* ref, AVCodecID codec, int width=0, int height=0) {
  auto* context = reinterpret_cast<AVHWDeviceContext*>(ref->data);
  auto* video = static_cast<AVD3D11VADeviceContext*>(context->hwctx)->video_device;
  if (!video) return false;
  auto supports = [&](const GUID& profile) {
    BOOL supported = FALSE;
    if (FAILED(video->CheckVideoDecoderFormat(&profile, DXGI_FORMAT_NV12, &supported)) || !supported) return false;
    if (!width || !height) return true;
    D3D11_VIDEO_DECODER_DESC desc{profile, UINT(width), UINT(height), DXGI_FORMAT_NV12};
    UINT count = 0;
    return SUCCEEDED(video->GetVideoDecoderConfigCount(&desc, &count)) && count != 0;
  };
  switch (codec) {
    case AV_CODEC_ID_H264: return supports(DXVA_ModeH264_E) || supports(DXVA_ModeH264_F);
    case AV_CODEC_ID_HEVC: return supports(DXVA_ModeHEVC_VLD_Main);
    case AV_CODEC_ID_VP9: return supports(DXVA_ModeVP9_VLD_Profile0);
    case AV_CODEC_ID_VP8: return supports(DXVA_ModeVP8_VLD);
    case AV_CODEC_ID_AV1: return supports(DXVA_ModeAV1_VLD_Profile0);
    case AV_CODEC_ID_MPEG2VIDEO: return supports(DXVA_ModeMPEG2_C) || supports(DXVA_ModeMPEG2and1_VLD);
    case AV_CODEC_ID_WMV3:
    case AV_CODEC_ID_VC1: return supports(DXVA_ModeVC1_D) || supports(DXVA_ModeVC1_D2010);
    default: return false;
  }
}
#endif
}
bool hardware_decoder(std::string_view mime) {
  if (!video_mime(mime) || !hardware_video_allowed()) return false;
#ifdef VENTURE_LEGACY_FFMPEG_AV1
  if (mime == "video/av01") return false;
#endif
  const char* driver = venture::environment::getenv("VENTURE_MEDIA_VIDEO_DECODER");
  const std::string_view preference = driver ? driver : "";
  auto lib = Library::get();
  if (preference == "software" || !lib->available()) return false;
  auto& api = *lib->impl;
  auto id = codec_id(mime);
  auto* codec = id == AV_CODEC_ID_AV1 ? api.avcodec_find_decoder_by_name("av1") : api.avcodec_find_decoder(id);
  if (!codec) return false;
#ifdef _WIN32
  if (preference != "vulkan" && preference != "cuda" && preference != "vaapi" && offers(api, codec, AV_HWDEVICE_TYPE_D3D11VA)) {
    auto host = vulkan_video::presentation_gpu(*lib, false);
    if (auto device = d3d11_device(api, host ? host->dxgi_adapter : -1)) {
      bool supported = d3d11_supports(device, id);
      api.av_buffer_unref(&device);
      if (supported) return true;
    }
  }
#endif
  if (preference != "d3d11va" && preference != "cuda" && preference != "vaapi" && offers(api, codec, AV_HWDEVICE_TYPE_VULKAN)) {
    if (auto device = vulkan_video::device_reference(*lib)) {
      bool supported = vulkan_video::supports_decode(device, mime, 1920, 1080);
      api.av_buffer_unref(&device);
      if (supported) return true;
    }
  }
  if (allow_nvdec(preference, id) && offers(api, codec, AV_HWDEVICE_TYPE_CUDA)) {
    if (auto device = vulkan_video::cuda_reference(*lib)) {
      const bool supported = vulkan_video::supports_nvdec(device, mime);
      api.av_buffer_unref(&device);
      if (supported) return true;
    }
  }
  if (allow_vaapi(preference) && offers(api, codec, AV_HWDEVICE_TYPE_VAAPI)) {
    if (auto device = vulkan_video::vaapi_reference(*lib, mime)) {
      api.av_buffer_unref(&device);
      return true;
    }
  }
  return false;
}
bool audio_mime(std::string_view mime) {
  return mime=="audio/raw" || (mime.starts_with("audio/") && codec_id(mime)!=AV_CODEC_ID_NONE);
}
Decoder::Decoder(std::shared_ptr<Library> l):impl(std::make_unique<Impl>(std::move(l))){}
Decoder::~Decoder()=default;
int Decoder::configure(const Track& t,bool surface,bool shared_images) {
  std::lock_guard lock(impl->conversion_mutex);
  return open(t,surface,shared_images,DecodePolicy::automatic);
}
int Decoder::configure_preview(const Track& t) {
  std::lock_guard lock(impl->conversion_mutex);
  return open(t,false,false,DecodePolicy::preview);
}
int Decoder::open(const Track& t,bool surface,bool shared_images,DecodePolicy policy) {
  auto& s=*impl;
  s.retry.reset();
  s.packet_clock=t.packet_clock && video_mime(t.mime);
  s.packet_times.clear();
#ifdef VENTURE_LEGACY_FFMPEG_AV1
  if(t.mime=="video/av01")policy=DecodePolicy::software;
#endif
  const bool allow_hardware=policy!=DecodePolicy::software;
  auto fallback=DecodePolicy::software;
#ifdef _WIN32
  for(auto& slot:s.readbacks)slot.reset();
  s.nv12_processor.reset();s.no_nv12_processor=false;
#endif
  const bool video=video_mime(t.mime);
  s.raw=false;s.raw_eos=false;s.raw_frames.clear();
  if(t.mime=="audio/raw") {
    if(t.channels<1 || t.channels>8 || t.rate<8000 || t.rate>192000)return unsupported;
    if(s.codec)s.api().avcodec_free_context(&s.codec);
    s.raw=true;s.raw_rate=t.rate;s.raw_channels=t.channels;s.raw_mask=t.channel_mask;
    return 0;
  }
  if(!s.library->available() || codec_id(t.mime)==AV_CODEC_ID_NONE || t.config.size()>65536) return unsupported;
  if(video ? (t.width<=0 || t.height<=0 || t.width>8192 || t.height>8192) :
     (t.channels<1 || t.channels>8 || t.rate<8000 || t.rate>192000))return unsupported;
  auto& a=s.api();if(s.codec)a.avcodec_free_context(&s.codec);
  // FFmpeg's native AV1 decoder only drives a hardware session. Select
  // it explicitly, since avcodec_find_decoder may prefer dav1d even with
  // a hardware device. Use dav1d when there is no usable video engine.
  const bool av1=codec_id(t.mime)==AV_CODEC_ID_AV1;
  auto codec=av1?a.avcodec_find_decoder_by_name(allow_hardware?"av1":"libdav1d"):
                 a.avcodec_find_decoder(codec_id(t.mime));
  if(!codec || !(s.codec=a.avcodec_alloc_context3(codec))) return unsupported;
  if(!video) {
    s.codec->sample_rate=t.rate;s.codec->ch_layout.nb_channels=t.channels;
    // Surround streams carry their own layout; the decoder reports it per frame.
    if(t.channels<=2){s.codec->ch_layout.order=AV_CHANNEL_ORDER_NATIVE;s.codec->ch_layout.u.mask=t.channels==1?AV_CH_LAYOUT_MONO:AV_CH_LAYOUT_STEREO;}
    else s.codec->ch_layout.order=AV_CHANNEL_ORDER_UNSPEC;
  }
  s.codec->max_pixels=8192LL*8192;
  s.codec->pkt_timebase=microseconds;
  s.codec->width=t.width;s.codec->height=t.height;
  if(t.bit_rate>0)s.codec->bit_rate=t.bit_rate;
  if(t.block_align>0 && t.block_align<=int(max_packet))s.codec->block_align=t.block_align;
  if(t.coded_bits>0 && t.coded_bits<=64)s.codec->bits_per_coded_sample=t.coded_bits;
  s.codec->thread_count=1;
  s.codec->thread_type=FF_THREAD_SLICE;
  s.video_backend_logged=false;s.conversion_us=0;
  s.backend="software";s.gpu.reset();
  // A software decoder can still hand its YUV planes to the GPU for
  // scaling and color conversion when the video engine can't decode them.
  const auto pixels=std::int64_t(t.width)*t.height;
  s.shared_consumer=surface && shared_images;
  // A software decode with the normal Surface path exercises devices whose
  // video engines lack this codec/profile. The policy gates above still apply.
  const char* driver=venture::environment::getenv("VENTURE_MEDIA_VIDEO_DECODER");
  const std::string_view preference=driver?driver:"";
  // At small sizes setup and upload can take more CPU time than decoding
  // and converting locally. AVC, HEVC and VP9 can stay on the GPU even at
  // SD resolutions. A cropped 720p picture shouldn't miss the fast path.
  const bool sd_engine=t.mime=="video/avc" || t.mime=="video/hevc" || t.mime=="video/x-vnd.on2.vp9";
  const bool use_gpu=pixels>=1024LL*576 || av1 || (surface && sd_engine && pixels>=640LL*360);
  const bool gpu_allowed=video && (use_gpu || !preference.empty()) && hardware_video_allowed();
  if(allow_hardware && gpu_allowed && preference!="software") {
    const auto host=vulkan_video::presentation_gpu(*s.library,s.shared_consumer);
    const bool nvdec=policy!=DecodePolicy::d3d11 && allow_nvdec(preference,codec->id) &&
                     offers(a,codec,AV_HWDEVICE_TYPE_CUDA);
    const bool vaapi=allow_vaapi(preference) && offers(a,codec,AV_HWDEVICE_TYPE_VAAPI);
    const bool extended=t.extended_yuv && preference.empty() &&
                        (codec->id==AV_CODEC_ID_H264 || codec->id==AV_CODEC_ID_HEVC);
#ifdef _WIN32
    // Creating another Vulkan device can stall an active NVIDIA graphics
    // queue. Give thumbnails the same device order as the movie so opening
    // it reuses that device. Keep Vulkan's lower CPU cost at UHD and above.
    const bool nvidia=host && host->vendor_id==0x10de && host->vulkan_adapter_count>0;
    const bool interactive=s.shared_consumer || (nvidia && policy==DecodePolicy::preview);
    const bool short_setup=interactive && nvidia && preference.empty() &&
        host->dxgi_adapter>=0 && pixels<3840LL*1600 &&
        (host->d3d11_kmt_sampled.fits(t.width,t.height) || host->d3d11_nt_sampled.fits(t.width,t.height));
#else
    const bool interactive=s.shared_consumer;
    constexpr bool short_setup=false;
#endif
    auto try_vulkan=[&] {
      if((policy!=DecodePolicy::automatic && policy!=DecodePolicy::preview) || s.codec->hw_device_ctx ||
         preference=="d3d11va" || preference=="cuda" || preference=="vaapi" ||
         !offers(a,codec,AV_HWDEVICE_TYPE_VULKAN))return;
      if(auto device=vulkan_video::device_reference(*s.library)) {
        // A Vulkan device forces slice-only decoding below, even if FFmpeg
        // subsequently rejects the stream and falls back to software.
        if(!vulkan_video::supports_decode(device,t.mime,t.width,t.height)) {
          log::info("media","Vulkan {} decode unavailable for {}x{}",t.mime,t.width,t.height);
          a.av_buffer_unref(&device);
          return;
        }
        s.codec->hw_device_ctx=device;
        if(nvdec || vaapi)fallback=DecodePolicy::nvdec_or_vaapi;
#ifdef _WIN32
        // Extent alone cannot predict support for the actual bitstream.
        // D3D11VA can handle some streams Vulkan rejects (e.g. MBAFF).
        if(preference.empty() && offers(a,codec,AV_HWDEVICE_TYPE_D3D11VA))fallback=DecodePolicy::d3d11;
#endif
        log::info("media","Vulkan video decoder considered for {} {}x{}",t.mime,t.width,t.height);
      }
    };
    auto try_d3d11=[&] {
#ifdef _WIN32
      if(s.codec->hw_device_ctx || preference=="vulkan" || preference=="cuda" || preference=="vaapi" || policy==DecodePolicy::nvdec_or_vaapi ||
         !offers(a,codec,AV_HWDEVICE_TYPE_D3D11VA))return;
      const int adapter=host?host->dxgi_adapter:-1;
      s.codec->hw_device_ctx=d3d11_device(a,adapter);
      // Many adapters expose AVC decoding but stop at 4096. Let the
      // software decoder use its own thread budget on larger streams.
      if(s.codec->hw_device_ctx && (short_setup || (t.mime=="video/avc" && (t.width>4096 || t.height>4096))) &&
         !d3d11_supports(s.codec->hw_device_ctx,codec->id,t.width,t.height))
        a.av_buffer_unref(&s.codec->hw_device_ctx);
      if(!s.codec->hw_device_ctx)
        log::info("media","D3D11VA device unavailable; retaining software video decoder");
      else log::info("media","D3D11VA device available for {} (adapter {})",t.mime,adapter);
#endif
    };
    bool tried_nvdec=false;
    auto try_nvdec=[&](bool prefer) {
      if(!nvdec || tried_nvdec || s.codec->hw_device_ctx)return;
      tried_nvdec=true;
      auto device=vulkan_video::cuda_reference(*s.library,prefer);
      if(!device)return;
      if(t.mime=="video/avc" && (t.width>4096 || t.height>4096) &&
         !vulkan_video::supports_nvdec(device,t.mime,t.width,t.height)) {
        a.av_buffer_unref(&device);
        return;
      }
      s.codec->hw_device_ctx=device;
      if(prefer)fallback=DecodePolicy::d3d11;
      log::info("media","NVDEC considered for {} {}x{}",t.mime,t.width,t.height);
    };
#ifdef _WIN32
    // At UHD sizes the NVDEC -> Vulkan NV12 packer saves a separate
    // VideoProcessor pass and staging copy for each ByteBuffer. Leave
    // small clips and shared Surfaces on the lower startup cost path.
    if(!surface && !extended && preference.empty() && policy==DecodePolicy::automatic &&
       pixels>=3840LL*1600 && (t.mime=="video/avc" || t.mime=="video/hevc"))
      try_nvdec(true);
#endif
    // Avoid hundreds of ms of setup for a known unsuitable Vulkan device.
    // NVIDIA D3D11VA also accepts AVC beyond its Vulkan Video extent.
    const bool prefer_d3d11=host && (short_setup || host->vendor_id==0x8086 ||
        vulkan_video::blocked_driver(host->vendor_id,host->device_id,host->driver_version,t.mime) ||
        (host->vendor_id==0x10de && t.mime=="video/avc" && (t.width>4096 || t.height>4096)));
    if(!extended) {
      // Vulkan packs AV1 directly into mapped NV12. D3D11 needs an
      // additional processing and staging pass for Main 10.
      if((interactive || (av1 && !surface)) && !prefer_d3d11){try_vulkan();try_d3d11();}
      else{try_d3d11();try_vulkan();}
    }
    try_nvdec(false);
    if(!s.codec->hw_device_ctx && vaapi) {
      s.codec->hw_device_ctx=vulkan_video::vaapi_reference(*s.library,t.mime);
      if(s.codec->hw_device_ctx)
        log::info("media","VA-API considered for {} {}x{}",t.mime,t.width,t.height);
    }
    if(s.codec->hw_device_ctx && surface)s.codec->extra_hw_frames=extra_surface_frames;
  }
  if(av1 && allow_hardware && !s.codec->hw_device_ctx)return open(t,surface,shared_images,DecodePolicy::software);
  if(gpu_allowed && (surface || (s.codec->hw_device_ctx &&
     reinterpret_cast<AVHWDeviceContext*>(s.codec->hw_device_ctx->data)->type!=AV_HWDEVICE_TYPE_D3D11VA))) {
    s.gpu=std::make_unique<vulkan_video::Converter>(s.library);
    // The application can attach a GPU consumer after prepare() or switch
    // from a placeholder with setOutputSurface(). Allocate lazily in that
    // case. For a known consumer, finish discovery before the clock starts.
    if(s.shared_consumer && !s.codec->hw_device_ctx) {
      if(auto device=vulkan_video::device_reference(*s.library)) {
        if(pixels>=3840LL*1600 && (codec->id==AV_CODEC_ID_H264 || codec->id==AV_CODEC_ID_HEVC) &&
           (codec->capabilities & AV_CODEC_CAP_DR1))
          s.gpu->enable_upload_buffers(s.codec,device);
        a.av_buffer_unref(&device);
      }
    }
  }
  if(video)configure_video_context(*s.codec,t,s.shared_consumer);
  if(!t.config.empty()) {
    s.codec->extradata=static_cast<std::uint8_t*>(a.av_malloc(t.config.size()+AV_INPUT_BUFFER_PADDING_SIZE));
    if(!s.codec->extradata)return unsupported;
    std::memset(s.codec->extradata,0,t.config.size()+AV_INPUT_BUFFER_PADDING_SIZE);
    std::memcpy(s.codec->extradata,t.config.data(),t.config.size());s.codec->extradata_size=static_cast<int>(t.config.size());
  }
  const bool hardware=video && s.codec->hw_device_ctx;
  if(a.avcodec_open2(s.codec,codec,nullptr)<0)
    return hardware?open(t,surface,shared_images,fallback):unsupported;
  if(video && s.codec->hw_device_ctx)s.retry.emplace(Impl::Retry{t,surface,fallback});
  if(!s.frame)s.frame=a.av_frame_alloc();
  return s.frame?0:unsupported;
}
namespace {
// The mixer accepts mono and stereo. Apply the same downmix to raw WAVE
// samples and decoded compressed audio. Preserve the individual channels
// until decoding so extractors still return the original stream layout.
struct StereoMix {
  std::array<float,8> left{},right{};
};
StereoMix stereo_mix(int channels,std::uint64_t mask) {
  StereoMix mix;
  if(channels<=2) {
    mix.left[0]=1;mix.right[channels-1]=1;
    return mix;
  }
  if(!mask || std::popcount(mask)!=channels) {
    constexpr std::uint64_t defaults[]{0,AV_CH_LAYOUT_MONO,AV_CH_LAYOUT_STEREO,AV_CH_LAYOUT_SURROUND,
      AV_CH_LAYOUT_QUAD,AV_CH_LAYOUT_5POINT0,AV_CH_LAYOUT_5POINT1,AV_CH_LAYOUT_6POINT1,AV_CH_LAYOUT_7POINT1};
    mask=defaults[channels];
  }
  // ITU-R BS.775 centre and surround gains. Drop LFE and scale both sides
  // equally to keep the peak of a correlated signal within full scale.
  constexpr float half=0.70710678f;
  float sum_left=0,sum_right=0;
  for(int c=0;c<channels;++c) {
    const auto bit=mask&(~mask+1);mask&=mask-1;
    if(bit&(AV_CH_FRONT_LEFT|AV_CH_FRONT_LEFT_OF_CENTER|AV_CH_WIDE_LEFT)) mix.left[c]=1;
    else if(bit&(AV_CH_FRONT_RIGHT|AV_CH_FRONT_RIGHT_OF_CENTER|AV_CH_WIDE_RIGHT)) mix.right[c]=1;
    else if(bit&(AV_CH_FRONT_CENTER|AV_CH_BACK_CENTER|AV_CH_TOP_CENTER|AV_CH_TOP_FRONT_CENTER|AV_CH_TOP_BACK_CENTER))
      mix.left[c]=mix.right[c]=half;
    else if(bit&(AV_CH_BACK_LEFT|AV_CH_SIDE_LEFT|AV_CH_TOP_FRONT_LEFT|AV_CH_TOP_BACK_LEFT)) mix.left[c]=half;
    else if(bit&(AV_CH_BACK_RIGHT|AV_CH_SIDE_RIGHT|AV_CH_TOP_FRONT_RIGHT|AV_CH_TOP_BACK_RIGHT)) mix.right[c]=half;
    sum_left+=mix.left[c];sum_right+=mix.right[c];
  }
  const float scale=1.0f/std::max({1.0f,sum_left,sum_right});
  for(int c=0;c<channels;++c){mix.left[c]*=scale;mix.right[c]*=scale;}
  return mix;
}
}
int Decoder::send(const Sample* sample) {
  auto& s=*impl;
  if(s.raw) {
    if(!sample){s.raw_eos=true;return 0;}
    if(sample->bytes.size()>max_packet)return invalid;
    if(sample->flags&2)return unsupported;
    Pcm pcm;pcm.rate=s.raw_rate;pcm.channels=std::min(s.raw_channels,2);pcm.time_us=sample->time_us;
    const auto frames=sample->bytes.size()/(2*s.raw_channels);  // a partial last frame is dropped
    pcm.samples.resize(frames*pcm.channels);
    auto value=[&](std::size_t i) {
      std::int16_t v;std::memcpy(&v,sample->bytes.data()+i*2,2);return v/32768.0f;
    };
    if(s.raw_channels<=2) {
      for(std::size_t i=0;i<pcm.samples.size();++i)pcm.samples[i]=value(i);
    } else {
      const auto [left,right]=stereo_mix(s.raw_channels,s.raw_mask);
      for(std::size_t i=0;i<frames;++i)for(int c=0;c<s.raw_channels;++c) {
        const auto v=value(i*s.raw_channels+c);
        pcm.samples[i*2]+=left[c]*v;
        pcm.samples[i*2+1]+=right[c]*v;
      }
    }
    if(frames)s.raw_frames.push_back(std::move(pcm));
    return 0;
  }
  if(!s.codec)return bad_state;auto& a=s.api();
  if(!sample) return a.avcodec_send_packet(s.codec,nullptr);
  if(sample->bytes.size()>(s.codec->codec_type==AVMEDIA_TYPE_VIDEO?max_video_packet:max_packet))return invalid;
  if(sample->flags&2)return unsupported;
  auto p=a.av_packet_alloc();if(!p)return unsupported;
  int result=a.av_new_packet(p,static_cast<int>(sample->bytes.size()));
  if(result>=0) {
    std::memcpy(p->data,sample->bytes.data(),sample->bytes.size());p->pts=sample->time_us;
    p->dts=s.codec->codec_type==AVMEDIA_TYPE_VIDEO?AV_NOPTS_VALUE:p->pts;
    if(sample->has_skip_samples) {
      auto data=a.av_packet_new_side_data(p,AV_PKT_DATA_SKIP_SAMPLES,10);
      if(!data){a.av_packet_free(&p);return unsupported;}
      std::memcpy(data,sample->skip_samples.data(),10);
    }
    result=a.avcodec_send_packet(s.codec,p);
    while(s.retry && result!=AVERROR(EAGAIN)) {
      // FFmpeg may silently select a CPU pixel format if a profile isn't
      // offered. Don't leave that decoder in slice-only mode.
      const bool cpu_format=s.codec->thread_type==FF_THREAD_SLICE &&
        s.codec->pix_fmt!=AV_PIX_FMT_NONE && s.codec->pix_fmt!=AV_PIX_FMT_VULKAN &&
        s.codec->pix_fmt!=AV_PIX_FMT_CUDA && s.codec->pix_fmt!=AV_PIX_FMT_VAAPI &&
        s.codec->pix_fmt!=AV_PIX_FMT_D3D11;
      if((result>=0 && !cpu_format) || result==AVERROR_EOF){s.retry.reset();break;}
      auto retry=std::move(*s.retry);
      // Our pinned FFmpeg's DXVA decoder offers NV12 or P010 surfaces.
      // Opening another device for 4:2:2, 4:4:4 or 12-bit software output
      // only delays the first frame. Interlaced 4:2:0 can still use DXVA.
      const auto fmt=s.codec->pix_fmt;
      if(cpu_format && retry.policy==DecodePolicy::d3d11 &&
         fmt!=AV_PIX_FMT_YUV420P && fmt!=AV_PIX_FMT_YUVJ420P &&
         fmt!=AV_PIX_FMT_NV12 && fmt!=AV_PIX_FMT_P010 &&
         !(fmt==AV_PIX_FMT_YUV420P10 && retry.track.mime!="video/avc"))
        retry.policy=extended_yuv(s.codec->codec_id,fmt)?DecodePolicy::nvdec_or_vaapi:DecodePolicy::software;
      log::info("media","Hardware decode unavailable for first {} packet status={} format={}; retrying {}",
                retry.track.mime,result,int(s.codec->pix_fmt),retry.policy==DecodePolicy::d3d11?"D3D11VA":
                retry.policy==DecodePolicy::nvdec_or_vaapi?"NVDEC or VA-API":"software");
      std::lock_guard lock(s.conversion_mutex);
      result=open(retry.track,retry.surface,s.shared_consumer,retry.policy);
      if(result!=0)break;
      result=a.avcodec_send_packet(s.codec,p);
    }
  }
  a.av_packet_free(&p);
  if(result==0 && s.packet_clock) {
    // Each access unit advances the packet clock once. Assign ticks
    // in display order *after* B-frame reordering. Limit outstanding
    // ticks even if a damaged stream produces no pictures.
    if(s.packet_times.size()==64)s.packet_times.pop_front();
    s.packet_times.push_back(sample->time_us);
  }
  return result;
}
int Decoder::receive(Pcm* out) {
  auto& s=*impl;
  if(s.raw) {
    if(!out)return bad_state;
    if(s.raw_frames.empty())return s.raw_eos?-1:0;
    *out=std::move(s.raw_frames.front());s.raw_frames.pop_front();return 1;
  }
  if(!s.codec || !out)return bad_state;
  auto& a=s.api();auto f=s.frame;a.av_frame_unref(f);
  auto result=a.avcodec_receive_frame(s.codec,f);
  if(result==AVERROR(EAGAIN))return 0;if(result==AVERROR_EOF)return -1;if(result<0)return unsupported;
  const int channels=f->ch_layout.nb_channels;
  if(channels<1 || channels>8 || f->nb_samples<0 || f->nb_samples>8192 || f->sample_rate<8000 || f->sample_rate>192000)return unsupported;
  auto format=static_cast<AVSampleFormat>(f->format);
  bool planar=a.av_sample_fmt_is_planar(format);int bytes=a.av_get_bytes_per_sample(format);
  if(bytes<=0)return unsupported;
  const int out_channels=std::min(channels,2);
  const auto [left,right]=stereo_mix(channels,f->ch_layout.order==AV_CHANNEL_ORDER_NATIVE?f->ch_layout.u.mask:0);
  out->rate=f->sample_rate;out->channels=out_channels;out->time_us=f->pts==AV_NOPTS_VALUE?0:f->pts;
  out->samples.assign(static_cast<std::size_t>(f->nb_samples)*out_channels,0.0f);
  for(int i=0;i<f->nb_samples;++i)for(int c=0;c<channels;++c) {
    auto p=f->extended_data[planar?c:0]+(planar?i:i*channels+c)*bytes;float value;
    if(format==AV_SAMPLE_FMT_FLTP || format==AV_SAMPLE_FMT_FLT)std::memcpy(&value,p,4);
    else if(format==AV_SAMPLE_FMT_S16P || format==AV_SAMPLE_FMT_S16){std::int16_t v;std::memcpy(&v,p,2);value=v/32768.0f;}
    else if(format==AV_SAMPLE_FMT_S32P || format==AV_SAMPLE_FMT_S32){std::int32_t v;std::memcpy(&v,p,4);value=static_cast<float>(v/2147483648.0);}
    else return unsupported;
    // AAC float decoding can legitimately overshoot full scale. Preserve the
    // decoder's PCM; the existing mixer clips only its final device output.
    if(!std::isfinite(value))value=0.0f;
    auto* frame=&out->samples[static_cast<std::size_t>(i)*out_channels];
    if(out_channels==1)frame[0]+=value;
    else{frame[0]+=left[c]*value;frame[1]+=right[c]*value;}
  }
  return 1;
}
void Decoder::flush() {
  std::lock_guard lock(impl->conversion_mutex);
  impl->packet_times.clear();
  if(impl->raw){impl->raw_frames.clear();impl->raw_eos=false;}
  if(impl->codec)impl->api().avcodec_flush_buffers(impl->codec);
}
std::int64_t Decoder::video_conversion_us() const{return impl->conversion_us;}
namespace {
// Conversion threads for one picture: short, bursty work beside a running
// game. Half the logical processors, at most eight, bound its share.
int conversion_threads() {
  static const int count=std::clamp(int(platform::usable_cpu_count()/2),1,8);
  return count;
}
}
int Decoder::Impl::receive_video() {
  auto& a=api();auto f=frame;a.av_frame_unref(f);
  auto result=a.avcodec_receive_frame(codec,f);
  if(result==AVERROR(EAGAIN))return 0;if(result==AVERROR_EOF)return -1;if(result<0)return unsupported;
  if(!packet_times.empty()) {
    f->best_effort_timestamp=packet_times.front();
    packet_times.pop_front();
  }
  backend=f->format==AV_PIX_FMT_VULKAN?"Vulkan":f->format==AV_PIX_FMT_D3D11?"D3D11VA":
          f->format==AV_PIX_FMT_CUDA?"NVDEC":f->format==AV_PIX_FMT_VAAPI?"VAAPI":"software";
  if(!video_backend_logged) {
    // Keep the negotiated backend in debug reports even when playback starts
    // in the portion of a long runtime log omitted from the report.
    log::info("facts","Video decode backend={} {}x{} hardware_device={} codec={} threads={} frame_threading={}",
              backend,f->width,f->height,codec->hw_device_ctx!=nullptr,codec->codec->name,
              codec->thread_count,(codec->active_thread_type&FF_THREAD_FRAME)!=0);
    video_backend_logged=true;
  }
  return 1;
}
int Decoder::Impl::convert(AVFrame* f,VideoFrame* out,int output_width,int output_height,bool nv12,bool shared_image,
                           [[maybe_unused]] std::shared_ptr<const std::byte>* borrowed) {
  auto& a=api();
  auto conversion_begin=std::chrono::steady_clock::now();
  out->image.reset();
  out->render_timestamp_ns.reset();
  out->ordered=false;
  // MJPEG can still return FFmpeg's legacy full-range aliases. Vulkan's
  // upload formats use the same byte layout with an explicit color range.
  switch(f->format) {
    case AV_PIX_FMT_YUVJ420P:f->format=AV_PIX_FMT_YUV420P;f->color_range=AVCOL_RANGE_JPEG;break;
    case AV_PIX_FMT_YUVJ422P:f->format=AV_PIX_FMT_YUV422P;f->color_range=AVCOL_RANGE_JPEG;break;
    case AV_PIX_FMT_YUVJ444P:f->format=AV_PIX_FMT_YUV444P;f->color_range=AVCOL_RANGE_JPEG;break;
  }
  auto convert_on_gpu=[&] {
    if(!gpu || nv12 || (f->format!=AV_PIX_FMT_VULKAN && f->format!=AV_PIX_FMT_CUDA && f->format!=AV_PIX_FMT_VAAPI && !shared_image))return false;
    // Convert on the GPU at the consumer's size: into a shared image for a
    // consumer on the host device, else into a readback of the final pixels.
    const int visible_width=f->width-int(f->crop_left+f->crop_right),visible_height=f->height-int(f->crop_top+f->crop_bottom);
    const int width=output_width>1 && output_width<=8192?output_width:visible_width;
    const int height=output_height>1 && output_height<=8192?output_height:visible_height;
    if(gpu->convert(f,width,height,shared_image?&out->image:nullptr,shared_image?nullptr:&out->rgba)) {
      if(shared_image)out->rgba.clear();
      out->width=width;out->height=height;
      out->time_us=f->best_effort_timestamp==AV_NOPTS_VALUE?0:f->best_effort_timestamp;
      conversion_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-conversion_begin).count();
      return true;
    }
    return false;
  };
  if(convert_on_gpu())return 1;
  if(nv12 && gpu && (f->format==AV_PIX_FMT_VULKAN || f->format==AV_PIX_FMT_CUDA || f->format==AV_PIX_FMT_VAAPI) && !output_width && !output_height) {
    std::shared_ptr<const std::byte> packed;
    if(gpu->pack_nv12(f,packed)) {
      out->width=f->width;out->height=f->height;
      out->time_us=f->best_effort_timestamp==AV_NOPTS_VALUE?0:f->best_effort_timestamp;
      if(borrowed)*borrowed=std::move(packed);
      else {
        out->rgba.resize(std::size_t(f->width)*f->height*3/2);
        std::memcpy(out->rgba.data(),packed.get(),out->rgba.size());
      }
      conversion_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-conversion_begin).count();
      return 1;
    }
  }
#ifdef _WIN32
  AVFrame planes{};
  if(f->format==AV_PIX_FMT_D3D11 && f->hw_frames_ctx && f->data[0] &&
     f->width>0 && f->width<=8192 && f->height>0 && f->height<=8192) {
    auto* frames=reinterpret_cast<AVHWFramesContext*>(f->hw_frames_ctx->data);
    if((frames->sw_format==AV_PIX_FMT_NV12 || frames->sw_format==AV_PIX_FMT_P010) &&
       nv12_extent(f->width)<=frames->width && nv12_extent(f->height)<=frames->height) {
      // A P010 readback costs twice the bandwidth of Android's NV12 output
      // before the CPU has even unpacked it. Quantize on the video engine
      // when supported. A full-range source also needs normalization
      // to the limited range of the Android ByteBuffer output.
      ID3D11Texture2D* packed=nullptr;
      if(nv12 && (frames->sw_format==AV_PIX_FMT_P010 || f->color_range==AVCOL_RANGE_JPEG) && !no_nv12_processor &&
         !((f->width|f->height)&1) && !f->crop_top && !f->crop_bottom && !f->crop_left && !f->crop_right) {
        if(!nv12_processor || !nv12_processor->matches(*frames,*f)) {
          nv12_processor=std::make_unique<D3D11Nv12>();
          if(!nv12_processor->create(*frames,*f))nv12_processor.reset();
        }
        if(nv12_processor)packed=nv12_processor->convert(*frames,*f);
        if(!packed){nv12_processor.reset();no_nv12_processor=true;}
      }
      const bool high=frames->sw_format==AV_PIX_FMT_P010 && !packed;
      for(auto& slot:readbacks) {
        if(slot && slot.use_count()!=1)continue;
        const bool create=!slot || !slot->matches(frames,*f,high);
        if(create)slot=std::make_shared<D3D11Readback>(library,frames,*f,high);
        if(!slot->download(*f,planes,packed))break;
        if(packed && nv12_processor->normalized())planes.color_range=AVCOL_RANGE_MPEG;
        f=&planes;
        // A tightly packed mapping already has Android's byte layout.
        // Keep it mapped until the last reference to this output is gone.
        if(borrowed && f->format==AV_PIX_FMT_NV12 && f->color_range!=AVCOL_RANGE_JPEG &&
           f->linesize[0]==f->width && !(f->height%2) && !f->crop_top && !f->crop_bottom &&
           !f->crop_left && !f->crop_right) {
          if(create && &slot==readbacks)log::info("facts","D3D11VA mapped NV12 output {}x{}",f->width,f->height);
          *borrowed={slot,reinterpret_cast<const std::byte*>(f->data[0])};
          out->width=f->width;out->height=f->height;
          out->time_us=f->best_effort_timestamp==AV_NOPTS_VALUE?0:f->best_effort_timestamp;
          conversion_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-conversion_begin).count();
          return 1;
        }
        if(convert_on_gpu())return 1;
        break;
      }
    }
  }
#endif
  if(f->hw_frames_ctx) {
    if(!downloaded)downloaded=a.av_frame_alloc();if(!downloaded)return unsupported;
    a.av_frame_unref(downloaded);
    if(a.av_hwframe_transfer_data(downloaded,f,0)<0 || a.av_frame_copy_props(downloaded,f)<0)return unsupported;
    const bool vaapi=f->format==AV_PIX_FMT_VAAPI;
    f=downloaded;
    // The VA driver can expose a usable CPU image but no importable DRM
    // modifier. Keep Surface scaling and conversion on the graphics GPU.
    if(vaapi && shared_image && convert_on_gpu())return 1;
  }
  if(a.av_frame_apply_cropping(f,AV_FRAME_CROP_UNALIGNED)<0 || f->width<=0 || f->height<=0 ||
     f->width>8192 || f->height>8192)return unsupported;
  auto width=output_width>1 && output_width<=8192?output_width:f->width;
  auto height=output_height>1 && output_height<=8192?output_height:f->height;
  if(nv12 && width==f->width && height==f->height && nv12::convert(*f,out->rgba)) {
    out->width=width;out->height=height;
    out->time_us=f->best_effort_timestamp==AV_NOPTS_VALUE?0:f->best_effort_timestamp;
    conversion_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-conversion_begin).count();
    return 1;
  }
  // Frame-based swscale converts slices on its own threads. The signaling
  // keeps the earlier contract: BT.709 and BT.2020 as tagged, otherwise
  // BT.601; limited range unless tagged full; no gamut or transfer change.
  const auto threads=nv12?1:conversion_threads();
  if(scale && scale->threads!=threads){a.sws_freeContext(scale);scale=nullptr;}
  if(!scale) {
    scale=a.sws_alloc_context();if(!scale)return unsupported;
    scale->flags=SWS_BILINEAR;scale->threads=threads;
  }
  if(!converted)converted=a.av_frame_alloc();if(!converted)return unsupported;
  a.av_frame_unref(converted);
  if(f->colorspace!=AVCOL_SPC_BT709 && f->colorspace!=AVCOL_SPC_BT2020_NCL)f->colorspace=AVCOL_SPC_BT470BG;
  if(f->color_range!=AVCOL_RANGE_JPEG)f->color_range=AVCOL_RANGE_MPEG;
  auto* d=converted;
  d->format=nv12?AV_PIX_FMT_NV12:AV_PIX_FMT_RGBA;d->width=width;d->height=height;
  // swscale converts fields separately. A progressive output descriptor
  // rejects interlaced sources even for a same-size colour conversion.
  d->flags=f->flags & (AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST);
  d->colorspace=nv12?f->colorspace:AVCOL_SPC_RGB;d->color_range=nv12?AVCOL_RANGE_MPEG:AVCOL_RANGE_JPEG;
  d->color_primaries=f->color_primaries;d->color_trc=f->color_trc;d->chroma_location=f->chroma_location;
  out->width=width;out->height=height;
  out->time_us=f->best_effort_timestamp==AV_NOPTS_VALUE?0:f->best_effort_timestamp;
  const auto pitch=nv12_extent(width),rows_out=nv12_extent(height);
  out->rgba.resize(nv12?std::size_t(pitch)*rows_out*3/2:std::size_t(width)*height*4);
  d->data[0]=out->rgba.data();d->linesize[0]=nv12?pitch:width*4;
  if(nv12){d->data[1]=out->rgba.data()+std::size_t(pitch)*rows_out;d->linesize[1]=pitch;}
  auto result=a.sws_scale_frame(scale,d,f);
  for(auto& plane:d->data)plane=nullptr;
  conversion_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-conversion_begin).count();
  return result>=0?1:unsupported;
}
int Decoder::receive(VideoFrame* out,std::int64_t discard_before_us,int output_width,int output_height,bool nv12,
                     bool shared_image) {
  auto& s=*impl;if(!s.codec || !out || s.codec->codec_type!=AVMEDIA_TYPE_VIDEO)return bad_state;
  auto result=s.receive_video();if(result!=1)return result;
  auto f=s.frame;
  out->time_us=f->best_effort_timestamp==AV_NOPTS_VALUE?0:f->best_effort_timestamp;
  if(out->time_us<discard_before_us)return 2;
  return s.convert(f,out,output_width,output_height,nv12,shared_image);
}
int Decoder::receive_buffer(VideoFrame* out,std::shared_ptr<const std::byte>& mapped) {
  auto& s=*impl;
  if(!s.codec || !out || s.codec->codec_type!=AVMEDIA_TYPE_VIDEO)return bad_state;
  auto result=s.receive_video();if(result!=1)return result;
  mapped.reset();
  return s.convert(s.frame,out,0,0,true,false,&mapped);
}
int Decoder::receive(std::shared_ptr<Picture>* out) {
  auto& s=*impl;if(!s.codec || !out || s.codec->codec_type!=AVMEDIA_TYPE_VIDEO)return bad_state;
  auto result=s.receive_video();if(result!=1)return result;
  auto& a=s.api();auto frame=a.av_frame_alloc();if(!frame)return unsupported;
  a.av_frame_move_ref(frame,s.frame);
  std::shared_ptr<Picture> picture(new Picture);
  picture->library=s.library;picture->frame=frame;
  picture->width=frame->width-int(frame->crop_left+frame->crop_right);
  picture->height=frame->height-int(frame->crop_top+frame->crop_bottom);
  picture->time_us=frame->best_effort_timestamp==AV_NOPTS_VALUE?0:frame->best_effort_timestamp;
  *out=std::move(picture);return 1;
}
int Decoder::convert(const Picture& picture,VideoFrame* out,int output_width,int output_height,bool nv12,bool shared_image) {
  auto& s=*impl;if(!picture.frame || !out)return bad_state;
  std::lock_guard lock(s.conversion_mutex);
  // Conversion crops and retags its frame; the held picture stays intact.
  auto& a=s.api();
  auto copy=a.av_frame_alloc();if(!copy)return unsupported;
  struct Owned{Library::Impl& a;AVFrame* f;~Owned(){a.av_frame_free(&f);}} owned{a,copy};
  if(a.av_frame_ref(copy,static_cast<const AVFrame*>(picture.frame))<0)return unsupported;
  return s.convert(copy,out,output_width,output_height,nv12,shared_image);
}
std::string_view Decoder::video_backend() const{return impl->backend;}
Decoder::Picture::~Picture() {
  if(frame){auto f=static_cast<AVFrame*>(frame);library->impl->av_frame_free(&f);}
}

namespace {
std::mutex codec_registry_mutex;
std::vector<std::weak_ptr<void>> codec_registry;
bool codecs_closing=false;
std::atomic<std::uint64_t> next_codec_id{1};
#ifdef _WIN32
// A Windows condition-variable timeout can overshoot by a display period.
// Reuse Venture's high-resolution timer for timed releases and short
// MediaCodec dequeues. All registrations and wakes hold the codec mutex.
struct CodecCondition {
  std::condition_variable cv;
  std::vector<platform::TimedWait*> timed;
  void notify_all() {
    cv.notify_all();
    for(auto* waiter:timed)waiter->notify();
  }
  void wait(std::unique_lock<std::mutex>& lock) {cv.wait(lock);}
  template<typename P> void wait(std::unique_lock<std::mutex>& lock,P ready) {cv.wait(lock,ready);}
  void wait_until(std::unique_lock<std::mutex>& lock,std::chrono::steady_clock::time_point end) {
    thread_local platform::TimedWait timer;
    timed.push_back(&timer);
    const auto deadline=std::chrono::duration_cast<std::chrono::nanoseconds>(end.time_since_epoch()).count();
    auto result=timer.wait_until(lock,deadline);
    std::erase(timed,&timer);
    if(result<0 && result!=-err::kETIMEDOUT)cv.wait_until(lock,end);
  }
  template<typename P> void wait_for(std::unique_lock<std::mutex>& lock,std::chrono::microseconds timeout,P ready) {
    if(ready() || timeout.count()<=0)return;
    const auto start=std::chrono::steady_clock::now();
    const auto room=std::chrono::duration_cast<std::chrono::microseconds>(start.max()-start);
    const auto end=start+std::min(timeout,room);
    do {wait_until(lock,end);} while(!ready() && std::chrono::steady_clock::now()<end);
  }
};
#else
using CodecCondition=std::condition_variable;
#endif
}
struct Codec::Impl {
  const std::uint64_t id=next_codec_id.fetch_add(1);
  mutable std::mutex mutex;
  CodecCondition cv;
  Decoder decoder;
  std::mutex decoder_mutex;
  std::atomic<std::uint64_t> generation{0};
  std::stop_source playback;
  Track track;
  // A release belongs to the Surface selected at that instant. A later
  // setOutputSurface only redirects outputs still held by the client.
  struct Destination { Sink post; Extent extent; };
  using Surface = std::shared_ptr<const Destination>;
  Surface sink;
  std::vector<std::byte> buffer;
  // A MediaCodec output buffer always exists, even for an empty EOS output:
  // Unity's AndroidVideoMedia converts buffer+offset without a null check.
  std::vector<std::byte> empty_output;
  struct Packet { Sample sample;std::uint32_t flags; };
  struct Prepared { VideoFrame frame; Target target; };
  // Surface output holds the decoded picture; ByteBuffer output its bytes.
  struct Output { std::vector<std::byte> bytes;VideoFrame video;std::shared_ptr<Decoder::Picture> picture;
    std::shared_ptr<const std::byte> mapped;Info info;std::unique_ptr<Prepared> prepared; };
  struct Render { std::shared_ptr<Decoder::Picture> picture;std::optional<std::int64_t> at;Surface surface; };
  struct Ready { VideoFrame video;std::int64_t at;Surface surface; };
  std::deque<Packet> packets;
  std::deque<Output> outputs;
  // A renderer may retain several Surface frames (e.g. for interpolation)
  // while asking for the next one. Move, don't copy, the decoded picture
  // into a stable slot. Queued and owned pictures share the same budget.
  std::array<std::optional<Output>,4> owned;
  std::size_t owned_count=0;
  bool output_available() const {
    if(outputs.empty() || prebuffering)return false;
    if(!sink)return !owned_count;
    // Backpressure at dequeue, never at release. Every output handed to
    // the client reserves a place in the bounded conversion queue.
    return renders.size()+owned_count<owned.size();
  }
  // Reuse released ByteBuffer storage. Clearing a fresh 8K NV12 allocation
  // for every frame costs another ~3 GB/s at 60 fps before copying pixels.
  std::vector<std::uint8_t> spare_nv12,spare_rgba;
  // Burst decoding (e.g. AV1 alternate reference frames) must not hold up a
  // frame whose display deadline has arrived. Reserve a slot for the
  // window AND one for the previous texture's in-flight GPU copy. Otherwise
  // a slow latch can exhaust the pool even during normal, paced playback.
  static constexpr std::size_t ahead=2;
  std::deque<Render> renders;
  std::deque<Ready> ready;
  bool converting=false,immediate=false;
  std::thread converter,presenter;
  std::condition_variable convert_cv;
  CodecCondition present_cv;
  bool configured=false,started=false,input_owned=false;
  bool eos=false,drain=false,eos_output=false,closing=false,format_changed=false;
  int failure=0;
  std::int64_t eos_time=0;
  bool config_packet=false;
  bool first_picture=true,prebuffering=false;
  std::thread worker;
  std::mutex close_mutex;
  Impl():worker([this] {
    try{work();}catch(...) {std::lock_guard lock(mutex);failure=unsupported;started=false;cv.notify_all();}
  }){}
  void close() {
    std::lock_guard closing_lock(close_mutex);
    {std::lock_guard lock(mutex);closing=true;started=false;++generation;playback.request_stop();
      cv.notify_all();present_cv.notify_all();convert_cv.notify_one();}
    if(worker.joinable())worker.join();
    if(converter.joinable())converter.join();
    if(presenter.joinable())presenter.join();
    Surface ending_sink;
    {std::lock_guard lock(mutex);ending_sink=std::move(sink);packets.clear();outputs.clear();renders.clear();ready.clear();
      owned={};owned_count=0;
      spare_nv12=std::vector<std::uint8_t>{};spare_rgba=std::vector<std::uint8_t>{};}
  }
  ~Impl() {close();}
  void clear() {
    packets.clear();outputs.clear();renders.clear();ready.clear();
    owned={};owned_count=0;
    spare_nv12=std::vector<std::uint8_t>{};spare_rgba=std::vector<std::uint8_t>{};
    input_owned=eos=drain=eos_output=immediate=prebuffering=false;failure=0;config_packet=false;eos_time=0;
    ++generation;playback.request_stop();playback=std::stop_source{};
    present_cv.notify_all();
    {std::lock_guard decoder_lock(decoder_mutex);decoder.flush();}
    cv.notify_all();
  }
  void schedule(VideoFrame video, std::optional<std::int64_t> at, Surface surface) {
    // A release timestamp can be a media timeline (e.g. a frame processor
    // starting at zero). Only values close to nanoTime are deadlines, but
    // the consumer must receive both kinds of timestamp.
    const auto now=platform::steady_ns();
    const bool media_time=at && (*at<now-1000000000 || *at>now+1000000000);
    video.render_timestamp_ns=at;
    video.ordered=media_time || !track.allow_frame_drop;
    video.cancelled=playback.get_token();
    if(!presenter.joinable())presenter=std::thread([this]{
      try{present();}catch(...){std::lock_guard lock(mutex);failure=unsupported;started=false;cv.notify_all();}
    });
    ready.push_back({std::move(video),media_time?0:at.value_or(0),std::move(surface)});
    if(ready.size()==1)present_cv.notify_all();
  }
  void present() {
    std::uint64_t posted=0;
    std::unique_lock lock(mutex);
    while(!closing) {
      if(ready.empty()){present_cv.wait(lock);continue;}
      const auto at=ready.front().at;
      if(at>platform::steady_ns()) {
        present_cv.wait_until(lock,std::chrono::steady_clock::time_point(std::chrono::nanoseconds(at)));
        continue;
      }
      const auto epoch=generation.load();
      auto video=std::move(ready.front().video);
      auto target=std::move(ready.front().surface);
      ready.pop_front();
      if(!renders.empty() || immediate)convert_cv.notify_one();
      lock.unlock();
      const bool publish=target && generation==epoch;
      const auto start=av::enabled()?platform::steady_ns():0;
      auto result=publish?target->post(video):0;
      if(publish && !result) {
        ++posted;
        if(posted==1 || posted==120)
          log::info("media","Codec {} posted surface frame {} pts_us={}",id,posted,video.time_us);
      }
      if(target && av::enabled())av::emit("codec_video_present",std::format("\"codec_id\":{},\"pts_us\":{},\"width\":{},\"height\":{},\"result\":{},\"start_ns\":{},\"at_ns\":{}",
        id,video.time_us,video.width,video.height,result,start,at));
      auto spare=std::move(video.rgba);
      video={};lock.lock();
      if(generation==epoch && spare_rgba.empty())spare_rgba.swap(spare);
      if(generation==epoch && result)failure=unsupported;
      if(failure)cv.notify_all();
    }
  }
  // Some players pace themselves and release each frame when it is
  // already due. While idle, prepare just the next Surface picture so
  // conversion can overlap the previous display period. It still belongs
  // to the client until release (which can also discard it).
  Output* next_immediate() {
    if (!immediate || !started || failure || ready.size()>1 || !renders.empty()) return nullptr;
    Output* next=nullptr;
    for (auto& out:owned)
      if (out && out->picture && (!next || out->info.time<next->info.time)) next=&*out;
    if (!next && !outputs.empty()) next=&outputs.front();
    return next && next->picture && !next->prepared ? next : nullptr;
  }
  // A single packet can decode several reference pictures before producing
  // the next output. Keep the GPU copy of an already released picture off
  // that critical path. Audio and ByteBuffer codecs need neither thread.
  void convert_frames() {
    std::unique_lock lock(mutex);
    for(;;) {
      convert_cv.wait(lock,[&]{return closing || (ready.size()<ahead && !renders.empty()) || next_immediate();});
      if(closing)return;
      const auto epoch=generation.load();
      const bool preparing=renders.empty();
      auto render=preparing?Render{next_immediate()->picture,{},sink}:std::move(renders.front());
      if(!preparing)renders.pop_front();
      converting=true;
      if(!preparing)cv.notify_all();
      VideoFrame converted;
      converted.rgba.swap(spare_rgba);
      lock.unlock();
      const auto start=av::enabled()?platform::steady_ns():0;
      auto target=render.surface->extent?render.surface->extent():Target{};
      auto status=preparing && !target.shared_image ? 0 :
        decoder.convert(*render.picture,&converted,target.width,target.height,false,target.shared_image);
      if(status==1 && av::enabled())av::emit("codec_video_convert",std::format(
        "\"codec_id\":{},\"pts_us\":{},\"start_ns\":{},\"ahead\":{},\"gpu\":{}",
        id,converted.time_us,start,preparing,bool(converted.image)));
      if(!preparing)render.picture.reset();
      lock.lock();converting=false;cv.notify_all();
      if(generation!=epoch || (preparing && render.surface!=sink))continue;
      if(preparing) {
        // A shared-image consumer can also accept software pixels.
        // Keep that conversion, too, or each frame on a CPU-only host
        // gets scaled and converted twice.
        if(status!=1){immediate=false;continue;}
        // The output may have been released or dropped during conversion.
        if(!renders.empty() && renders.front().picture==render.picture) {
          render.at=renders.front().at;
          renders.pop_front();
          cv.notify_all();
        } else {
          if(auto* out=next_immediate();out && out->picture==render.picture)
            out->prepared=std::make_unique<Prepared>(Prepared{std::move(converted),target});
          continue;
        }
      }
      if(status!=1){log::warn("media","Codec {} conversion failed status={}",track.mime,status);failure=unsupported;cv.notify_all();continue;}
      schedule(std::move(converted),render.at,std::move(render.surface));
    }
  }
  void work() {
    std::uint64_t decoded=0;
    std::unique_lock lock(mutex);
    while(!closing) {
      const auto epoch=generation.load();
      // Released pictures still retain decoder surfaces until conversion.
      // Share the budget instead of reserving a second full output queue.
      const auto retained=outputs.size()+owned_count+renders.size()+std::size_t(converting);
      if(started && !failure && outputs.size()+owned_count<owned.size() &&
         retained<retained_surface_frames && !eos_output) {
        Output out;int status=0;const bool video=video_mime(track.mime),surface=bool(sink);
        auto initial=video && surface && (first_picture || prebuffering)?sink:Surface{};
        std::int64_t initial_cost=0;
        if(video && !surface)out.video.rgba.swap(spare_nv12);
        Pcm pcm;
        lock.unlock();
        {
          std::lock_guard decoder_lock(decoder_mutex);
          if(generation==epoch)status=!video?decoder.receive(&pcm):surface?decoder.receive(&out.picture):
            decoder.receive_buffer(&out.video,out.mapped);
          // Allocate the upload pool, conversion pipeline and first shared
          // frame before the player sees its first output timestamp. Reuse
          // that frame on release unless the consumer changed in between.
          if(status==1 && out.picture && initial && initial->extent) {
            auto target=initial->extent();
            if(target.shared_image) {
              auto prepared=std::make_unique<Prepared>();
              prepared->target=target;
              const auto start=platform::steady_ns();
              if(decoder.convert(*out.picture,&prepared->frame,target.width,target.height,false,true)==1)
                out.prepared=std::move(prepared);
              initial_cost=platform::steady_ns()-start;
            }
          }
        }
        if(status==1) {
          if(video && out.picture) {
            ++decoded;
            if(decoded==1 || decoded==120)
              log::info("media","Codec {} decoded surface frame {} pts_us={}",id,decoded,out.picture->time_us);
            out.video.width=out.picture->width;out.video.height=out.picture->height;out.video.time_us=out.picture->time_us;
            out.info.time=out.picture->time_us;
            out.info.size=static_cast<int>(std::size_t(out.video.width)*out.video.height*4);
          } else if(video) {
            out.info.time=out.video.time_us;
            out.info.size=out.mapped?out.video.width*out.video.height*3/2:static_cast<int>(out.video.rgba.size());
          }
          else {
            out.info.time=pcm.time_us;out.bytes.resize(pcm.samples.size()*2);
            for(std::size_t i=0;i<pcm.samples.size();++i) {
              auto v=static_cast<std::int16_t>(std::clamp(pcm.samples[i]*32768.0f,-32768.0f,32767.0f));
              std::memcpy(out.bytes.data()+i*2,&v,2);
            }
            out.info.size=static_cast<int>(out.bytes.size());
          }
        }
        lock.lock();if(generation!=epoch)continue;
        if(initial!=sink)out.prepared.reset();
        if(prebuffering && (status || packets.empty() || (packets.front().flags&2))) {
          prebuffering=false;
          cv.notify_all();
        }
        if(status!=1 && spare_nv12.empty())spare_nv12.swap(out.video.rgba);
        if(status==-1)out.video.rgba.clear();
        if(status==1 || status==-1) {
          if(video && status==1) {
            if(av::enabled())av::emit("codec_video_decoded",std::format(
              "\"codec_id\":{},\"pts_us\":{},\"prepared\":{},\"initial_ns\":{},\"backend\":\"{}\"",
              id,out.info.time,bool(out.prepared),initial_cost,decoder.video_backend()));
            // If allocating the first few GPU images takes longer than
            // one display period, warm up at most two more before the
            // player starts its clock. Only use packets already supplied:
            // a synchronous client may be waiting for this output.
            const auto period=1000000000000LL/(track.frame_rate_milli>0?track.frame_rate_milli:60000);
            prebuffering=out.prepared && outputs.size()<ahead && initial_cost>period && !packets.empty() &&
                         !(packets.front().flags&2);
            first_picture=false;
          }
          if(status==-1){out.info.flags=4;out.info.time=eos_time;eos_output=true;}
          outputs.push_back(std::move(out));cv.notify_all();
          if(immediate)convert_cv.notify_one();
          continue;
        }
        if(status<0){log::warn("media","Codec {} receive failed status={}",track.mime,status);failure=unsupported;cv.notify_all();continue;}
        if(!packets.empty()) {
          auto packet=std::move(packets.front());packets.pop_front();
          if(packet.flags&2) {
            if(!config_packet)track.config.clear();
            if(packet.sample.bytes.size()>65536-track.config.size()) {failure=invalid;cv.notify_all();continue;}
            track.config.insert(track.config.end(),packet.sample.bytes.begin(),packet.sample.bytes.end());
            config_packet=true;
          } else config_packet=false;
          // Only configuration packets need a copy of the codec headers
          // and an extent query on the consumer window.
          const bool configuring=packet.flags&2;
          if(configuring)first_picture=true;
          auto config=configuring?track:Track{};
          auto consumer=configuring && sink?sink->extent:Extent{};
          cv.notify_all();lock.unlock();
          const bool shared=surface && consumer && consumer().shared_image;
          int result=0;
          {
            std::lock_guard decoder_lock(decoder_mutex);
            if(generation==epoch) {
              if(packet.flags&2)result=decoder.configure(config,surface,shared);
              else if(!packet.sample.bytes.empty())result=decoder.send(&packet.sample);
            }
          }
          lock.lock();if(generation!=epoch)continue;
          if(result<0){log::warn("media","Codec {} input failed status={} pts_us={} flags={} bytes={}",track.mime,result,packet.sample.time_us,packet.flags,packet.sample.bytes.size());failure=unsupported;cv.notify_all();}
          if(packet.flags&4)drain=true;
          continue;
        }
        if(drain) {
          drain=false;lock.unlock();int result=0;
          {std::lock_guard decoder_lock(decoder_mutex);if(generation==epoch)result=decoder.send(nullptr);}
          lock.lock();if(generation==epoch && result<0){failure=unsupported;cv.notify_all();}
          continue;
        }
      }
      cv.wait(lock);
    }
  }
};
Codec::Codec():impl(std::make_shared<Impl>()) {
  std::lock_guard lock(codec_registry_mutex);
  std::erase_if(codec_registry,[](const auto& entry){return entry.expired();});
  codec_registry.push_back(impl);if(codecs_closing)impl->close();
}
void Codec::shutdown_all() {
  std::vector<std::shared_ptr<Impl>> ending;
  {std::lock_guard lock(codec_registry_mutex);codecs_closing=true;
    for(auto& entry:codec_registry)if(auto state=entry.lock())ending.push_back(std::static_pointer_cast<Impl>(state));}
  for(auto& state:ending)state->close();
}
Codec::~Codec(){release();}
void Codec::release(){impl->close();}
int Codec::configure(const Track& track,Sink sink,Extent extent) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(s.started || s.closing)return bad_state;
  s.configured=false;s.clear();s.first_picture=true;s.track=track;
  s.sink=sink?std::make_shared<Impl::Destination>(std::move(sink),std::move(extent)):nullptr;
  std::lock_guard decoder_lock(s.decoder_mutex);
  auto result=s.decoder.configure(track,bool(s.sink),s.sink && s.sink->extent && s.sink->extent().shared_image);s.configured=result==0;
  if(!result)s.buffer.resize(packet_limit(track));
  if(!result && video_mime(track.mime) && av::enabled())av::emit("codec_video_configure",std::format(
    "\"codec_id\":{},\"surface\":{},\"width\":{},\"height\":{},\"cpus\":{}",
    s.id,bool(s.sink),track.width,track.height,platform::usable_cpu_count()));
  return result;
}
int Codec::start() {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(!s.configured || s.started || s.closing || s.failure)return bad_state;
  s.started=true;s.format_changed=true;s.cv.notify_all();return 0;
}
int Codec::stop() {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(!s.started)return bad_state;
  s.started=false;s.clear();return 0;
}
int Codec::flush(bool resend_format) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(!s.started)return bad_state;
  const auto start=av::enabled()?platform::steady_ns():0;
  s.clear();
  if(av::enabled() && video_mime(s.track.mime))av::emit("codec_video_flush",std::format(
    "\"codec_id\":{},\"start_ns\":{}",s.id,start));
  // An asynchronous client invalidates pending format callbacks on flush.
  if(resend_format)s.format_changed=true;
  return 0;
}
int Codec::surface(Sink sink,Extent extent) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(!s.configured || s.closing || !video_mime(s.track.mime) || !sink)return bad_state;
  s.immediate=s.prebuffering=false;
  for(auto& out:s.owned)if(out)out->prepared.reset();
  for(auto& out:s.outputs)out.prepared.reset();
  s.sink=std::make_shared<Impl::Destination>(std::move(sink),std::move(extent));
  s.cv.notify_all();return 0;
}
void Codec::wait_for_activity(std::int64_t timeout) {
  auto& s=*impl;std::unique_lock lock(s.mutex);
  s.cv.wait_for(lock,std::chrono::microseconds(timeout),[&]{
    return !s.started || s.failure || s.format_changed || s.output_available() ||
           (!s.input_owned && !s.eos && s.packets.size()<4);
  });
}
std::int64_t Codec::input(std::int64_t timeout) {
  auto& s=*impl;std::unique_lock lock(s.mutex);
  auto ready=[&]{return !s.started || s.failure || (!s.input_owned && !s.eos && s.packets.size()<4);};
  const auto start=av::enabled() && video_mime(s.track.mime)?platform::steady_ns():0;
  if(timeout<0)s.cv.wait(lock,ready);
  else if(timeout>0)s.cv.wait_for(lock,std::chrono::microseconds(timeout),ready);
  if(!s.started)return bad_state;if(s.failure)return s.failure;
  if(start && (ready() || timeout))av::emit("codec_video_input",std::format(
    "\"codec_id\":{},\"start_ns\":{},\"timeout_us\":{},\"pending\":{},\"available\":{}",
    s.id,start,timeout,s.packets.size(),ready()));
  if(!ready())return -1;s.input_owned=true;return 0;
}
std::span<std::byte> Codec::input_buffer(std::uint64_t index,bool require_owned) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  return !index && s.started && (!require_owned || s.input_owned)?std::span(s.buffer):std::span<std::byte>{};
}
int Codec::queue(std::uint64_t index,std::uint64_t offset,std::uint64_t size,std::int64_t time,std::uint32_t flags) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(!s.started || !s.input_owned)return bad_state;
  if(index || offset>s.buffer.size() || size>s.buffer.size()-offset || (flags&~7u))return invalid;
  Impl::Packet p;p.flags=flags;p.sample.time_us=time;
  if(av::enabled() && video_mime(s.track.mime))av::emit("codec_video_queue",std::format("\"codec_id\":{},\"surface\":{},\"pts_us\":{},\"flags\":{},\"bytes\":{}",s.id,bool(s.sink),time,flags,size));
  p.sample.bytes.assign(s.buffer.begin()+offset,s.buffer.begin()+offset+size);
  s.packets.push_back(std::move(p));s.input_owned=false;if(flags&4){s.eos=true;s.eos_time=time;}s.cv.notify_all();return 0;
}
std::int64_t Codec::output(Info* info,std::int64_t timeout) {
  auto& s=*impl;std::unique_lock lock(s.mutex);if(!info)return invalid;
  auto ready=[&]{return !s.started || s.failure || s.format_changed || s.output_available();};
  const auto start=av::enabled() && video_mime(s.track.mime)?platform::steady_ns():0;
  if(timeout<0)s.cv.wait(lock,ready);
  else if(timeout>0)s.cv.wait_for(lock,std::chrono::microseconds(timeout),ready);
  if(!s.started)return bad_state;if(s.failure)return s.failure;
  // Decode may already be several frames into the next sequence. Report
  // its dimensions only immediately before dequeuing its first frame, so
  // the old buffers retain their own strides through the transition.
  if(s.output_available()) {
    const auto& video=s.outputs.front().video;
    if(video.width && video.height && (s.track.width!=video.width || s.track.height!=video.height)) {
      s.track.width=video.width;s.track.height=video.height;
      s.format_changed=true;
    }
  }
  if(start && (s.format_changed || (!ready() && timeout)))av::emit("codec_video_wait",std::format(
    "\"codec_id\":{},\"start_ns\":{},\"timeout_us\":{},\"format\":{}",
    s.id,start,timeout,s.format_changed));
  if(s.format_changed){s.format_changed=false;return -2;}
  if(!ready())return -1;
  for(std::size_t index=0; index<s.owned.size(); ++index) {
    if(s.owned[index])continue;
    *info=s.outputs.front().info;
    if(start)av::emit("codec_video_dequeue",std::format(
      "\"codec_id\":{},\"start_ns\":{},\"pts_us\":{},\"timeout_us\":{}",s.id,start,info->time,timeout));
    s.owned[index].emplace(std::move(s.outputs.front()));
    s.outputs.pop_front();
    ++s.owned_count;
    return static_cast<std::int64_t>(index);
  }
  return -1;
}
std::span<const std::byte> Codec::output_buffer(std::uint64_t index) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(index>=s.owned.size() || !s.owned[index])return {};
  auto& out=*s.owned[index];const bool video=video_mime(s.track.mime);
  if(video && (s.sink || out.picture))return {};
  if(out.mapped)return {out.mapped.get(),std::size_t(out.info.size)};
  if(video && !out.video.rgba.empty())return {reinterpret_cast<const std::byte*>(out.video.rgba.data()),out.video.rgba.size()};
  if(!video && !out.bytes.empty())return out.bytes;
  auto capacity=video?std::size_t(nv12_extent(std::max(s.track.width,1)))*nv12_extent(std::max(s.track.height,1))*3/2:std::size_t(16384);
  if(s.empty_output.size()<capacity)s.empty_output.resize(capacity);
  return s.empty_output;
}
int Codec::release(std::uint64_t index,bool render,std::optional<std::int64_t> at) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(!s.started || index>=s.owned.size() || !s.owned[index])return invalid;
  auto& out=*s.owned[index];
  if(av::enabled() && video_mime(s.track.mime) && (out.picture || out.mapped || !out.video.rgba.empty()))
    av::emit("codec_video_release",std::format("\"codec_id\":{},\"surface\":{},\"pts_us\":{},\"render\":{},\"at_ns\":{},\"timed\":{}",s.id,bool(s.sink),out.info.time,render,at.value_or(0),at.has_value()));
  // A timed release can be just as urgent as an untimed one. Media3
  // typically releases the first picture immediately and waits a vsync
  // before releasing the second. Use that time for conversion. Leave
  // arbitrary media-clock timestamps and future deadlines alone.
  s.immediate=render && s.sink && s.sink->extent && out.picture;
  if(s.immediate && at) {
    const auto now=platform::steady_ns();
    s.immediate=*at<=now && *at>=now-1000000000;
  }
  if(render && s.sink && out.picture) {
    // A preconverted first picture can meet its deadline even if the next
    // packet is still decoding (notably AV1 alternate reference frames).
    auto target=out.prepared && s.sink->extent?s.sink->extent():Target{};
    // A warm-up frame already owns its slot. It can join the presenter
    // directly even when the conversion worker has reached its limit.
    const bool prepared=out.prepared && !s.converting && s.renders.empty() &&
       target.shared_image && target.width==out.prepared->target.width && target.height==out.prepared->target.height;
    if((s.immediate || !prepared) && !s.converter.joinable())s.converter=std::thread([state=&s]{
      try{state->convert_frames();}catch(...){std::lock_guard lock(state->mutex);
        state->failure=unsupported;state->started=false;state->cv.notify_all();}
    });
    if(prepared) {
      s.schedule(std::move(out.prepared->frame),at,s.sink);
    } else {
      s.renders.push_back({std::move(out.picture),at,s.sink});
    }
    if(!prepared || s.immediate)s.convert_cv.notify_one();
  }
  if(!out.video.rgba.empty() && s.spare_nv12.empty())s.spare_nv12.swap(out.video.rgba);
  s.owned[index].reset();--s.owned_count;s.cv.notify_all();return 0;
}
Track Codec::format(std::int64_t index) const {auto& s=*impl;std::lock_guard lock(s.mutex);auto track=s.track;
  if(video_mime(track.mime)) {
    track.color_format=s.sink?color_surface:color_nv12;
    if(!s.sink && track.color_range)track.color_range=2; // NV12 is normalized to limited range
    if(std::uint64_t(index)<s.owned.size() && s.owned[index] && s.owned[index]->video.width) {
      track.width=s.owned[index]->video.width;track.height=s.owned[index]->video.height;
    }
  }
  else track.channels=std::min(track.channels,2);
  return track;
}
void trim_pcm(Pcm& pcm,std::int64_t begin,std::int64_t end) {
  if(pcm.rate<=0 || pcm.channels<=0)return;
  if(pcm.time_us<begin) {
    auto skip=std::min<std::int64_t>(pcm.samples.size()/pcm.channels,
      ((begin-pcm.time_us)*pcm.rate+500000)/1000000);
    pcm.samples.erase(pcm.samples.begin(),pcm.samples.begin()+skip*pcm.channels);
    pcm.time_us+=skip*1000000/pcm.rate;
  }
  if(end>0) {
    auto keep=std::max<std::int64_t>(0,((end-pcm.time_us)*pcm.rate+500000)/1000000);
    if(static_cast<std::uint64_t>(keep)<pcm.samples.size()/pcm.channels)
      pcm.samples.resize(static_cast<std::size_t>(keep)*pcm.channels);
  }
}
struct Player::Impl {
  const char* api="MediaPlayer";
  mutable std::mutex mutex;
  Input input;
  std::unique_ptr<Extractor> extractor;
  std::unique_ptr<Decoder> decoder;
  std::unique_ptr<Extractor> video_extractor;
  std::unique_ptr<Decoder> video_decoder;
  Codec::Sink video_sink;
  Codec::Extent video_extent;
  VideoFrame primed_video;
  bool video_primed=false;
  std::thread video_worker;
  CodecCondition video_cv;
  std::mutex close_mutex;
  std::atomic<std::int64_t> video_seek{-1};
  std::atomic<std::uint64_t> video_epoch{0};
  std::shared_ptr<audio::Stream> stream;
  Pcm pending;
  std::size_t pending_offset=0;
  bool looping=false, eof=false, drained=false, done=false, released=false;
  std::atomic<bool> cancelled{false};
  int failure=0;
  std::int64_t duration=0, audio_duration=0, audio_cycle_end=0, base_position=0, frame_origin=0, decode_floor=0;
  int width=0,height=0;
  float left=1,right=1;
  std::int64_t silence_written=0,audio_written=0;
  void video_failed() {
    std::lock_guard lock(mutex);failure=unsupported;done=true;if(stream)stream->stop();
  }
  void video_work() {
    VideoFrame frame=std::move(primed_video);bool pending=video_primed,video_eof=false,video_drained=false;
    std::int64_t previous_clock=0,video_floor=0;
    auto epoch=video_epoch.load();
    while(!cancelled) {
      std::shared_ptr<audio::Stream> output;Codec::Sink sink;
      Codec::Extent extent;
      std::int64_t clock=0;bool loop=false;
      {
        std::lock_guard lock(mutex);
        output=stream;sink=video_sink;extent=video_extent;loop=looping;
        if(output)clock=base_position+(output->frames_read.load()-frame_origin)*1000000/output->config.rate;
        if(loop && duration>0)clock%=duration;
      }
      auto target=video_seek.exchange(-1);
      if(target>=0 || (loop && clock<previous_clock)) {
        epoch=video_epoch.load();
        video_floor=target>=0?target:0;
        if(video_extractor->seek(target>=0?target:0,0)){video_failed();break;}
        video_decoder->flush();pending=video_eof=video_drained=false;
      }
      previous_clock=clock;
      if(!output || output->state!=audio::State::started || video_drained) {
        std::unique_lock lock(mutex);
        auto wake=[&]{return cancelled || video_seek>=0 ||
          (!video_drained && stream && stream->state==audio::State::started);};
        // At EOF a looping clip may restart on the audio clock alone.
        if(video_drained && looping)video_cv.wait_for(lock,std::chrono::milliseconds(8),wake);
        else video_cv.wait(lock,[&]{return wake() || (video_drained && looping);});
        continue;
      }
      if(pending) {
        // Decode reference pictures from the preceding keyframe without
        // flashing their obsolete images after a seek.
        if(frame.time_us<video_floor){pending=false;continue;}
        if(frame.time_us<clock-50000) {
          if(av::enabled())av::emit("media_video_drop",std::format("\"source_id\":{},\"pts_us\":{},\"clock_us\":{},\"reason\":\"late\"",output->telemetry_id,frame.time_us,clock));
          pending=false;continue;
        }
        if(frame.time_us<=clock) {
          if(sink && epoch==video_epoch.load() && !cancelled) {
            auto result=sink(frame);
            if(av::enabled())av::emit("media_video_present",std::format("\"source_id\":{},\"pts_us\":{},\"clock_us\":{},\"width\":{},\"height\":{},\"result\":{}",
              output->telemetry_id,frame.time_us,clock,frame.width,frame.height,result));
          }
          pending=false;
        } else {
          // Recheck the audio clock after a bounded, interruptible wait.
          std::unique_lock lock(mutex);
          auto delay=std::chrono::microseconds(std::min<std::int64_t>(frame.time_us-clock,10000));
          video_cv.wait_for(lock,delay,[&]{return cancelled || video_seek>=0;});
        }
        continue;
      }
      // Skip expensive download/color conversion for pictures which cannot
      // finish within the presentation tolerance. Decode still consumes all
      // reference pictures; audio remains the presentation clock.
      auto floor=std::max(video_floor,clock+video_decoder->video_conversion_us()-50000);
      auto consumer=extent?extent():Codec::Target{};
      auto result=video_decoder->receive(&frame,floor,consumer.width,consumer.height,false,consumer.shared_image);
      if(result==2) {
        av::emit("media_video_drop",std::format("\"source_id\":{},\"pts_us\":{},\"clock_us\":{},\"reason\":\"conversion_deadline\"",output->telemetry_id,frame.time_us,clock));
        continue;
      }
      if(result==1){pending=true;continue;}
      if(result==-1){video_drained=true;continue;}
      if(result<0){video_failed();break;}
      auto& sample=video_extractor->sample();
      if(sample.track>=0) {
        if(video_decoder->send(&sample)<0){video_failed();break;}
        video_extractor->advance();if(video_extractor->error()){video_failed();break;}
      } else if(!video_eof) {if(video_decoder->send(nullptr)<0){video_failed();break;}video_eof=true;}
    }
  }
  void work(audio::Stream& output) {
    std::lock_guard lock(mutex);
    if(released || done)return;
    if(!decoder) {
      // Video-only media uses the same device-consumption clock as AV media.
      std::array<float,2048> silence{};
      auto end=duration*output.config.rate/1000000;
      auto remaining=looping?1024LL:std::max<std::int64_t>(0,end-silence_written);
      auto count=static_cast<unsigned>(std::min<std::int64_t>(1024,remaining));
      silence_written+=output.write(silence.data(),count);
      if(!count){output.source_eos=true;if(!output.ring.readable()){done=true;output.stop();}}
      return;
    }
    // At most one AAC frame remains outside the bounded PCM ring.
    for(int budget=0;budget<16 && output.ring.readable()<static_cast<unsigned>(output.buffer_size.load());++budget) {
      if(pending_offset<pending.samples.size()) {
        auto frames=(pending.samples.size()-pending_offset)/pending.channels;
        auto wrote=output.write(pending.samples.data()+pending_offset,static_cast<unsigned>(frames));
        pending_offset+=static_cast<std::size_t>(wrote)*pending.channels;audio_written+=wrote;
        if(!wrote)return;
        continue;
      }
      pending.samples.clear();pending_offset=0;
      auto status=decoder->receive(&pending);
      if(status==1) {
        if(pending.rate!=output.config.rate || pending.channels!=output.config.channels) {
          done=true;failure=unsupported;output.stop();log::warn("media","Mid-stream audio format change unsupported");return;
        }
        trim_pcm(pending,decode_floor,audio_duration);
        continue;
      }
      if(status==-1) {drained=true;output.source_eos=!video_decoder;break;}
      if(status<0) {done=true;failure=unsupported;output.stop();log::warn("media","Audio decode failed");return;}
      auto& sample=extractor->sample();
      if(sample.track>=0) {
        if(decoder->send(&sample)<0) {done=true;failure=unsupported;output.stop();return;}
        if(!extractor->advance())eof=true;
        if(extractor->error()){done=true;failure=unsupported;output.stop();return;}
      } else if(!eof) eof=true;
      if(eof && extractor->sample().track<0) {
        if(looping && (!video_decoder || audio_duration>=duration)) {
          if(extractor->seek(0,0)) {done=true;failure=unsupported;output.stop();return;}
          decode_floor=0;
          // Continue the decoder without discarding queued samples at the loop.
          eof=false;
        } else if(!drained) decoder->send(nullptr);
      }
    }
    if(drained && video_decoder) {
      // Keep the consumption clock running when video outlasts its audio track.
      auto remaining=std::max<std::int64_t>(0,audio_cycle_end-audio_written);
      if(remaining) {
        std::array<float,2048> silence{};
        audio_written+=output.write(silence.data(),static_cast<unsigned>(std::min<std::int64_t>(1024,remaining)));
        output.source_eos=false;return;
      }
      if(looping) {
        if(extractor->seek(0,0)){done=true;failure=unsupported;output.stop();return;}
        decoder->flush();eof=drained=false;decode_floor=0;audio_written=0;
        audio_cycle_end=duration*output.config.rate/1000000;
        output.source_eos=false;return;
      }
      output.source_eos=true;
    }
    if(drained && output.ring.readable()==0) {
      done=true;output.stop();
      log::info("media","Audio playback completed after PCM consumption");
    }
  }
};
Player::Player(PlayerApi api):impl(std::make_shared<Impl>()) {
  impl->api=api==PlayerApi::open_sl?"OpenSL ES media":"MediaPlayer";
}
Player::~Player(){release();}
int Player::source(Input input) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(s.released || s.stream)return bad_state;
  if(!Library::get()->available() || !input.read_at || (input.length<=0 && !(input.streamed && input.length==-1))) {
    log::warn("media","Audio source unsupported: backend or bounded input unavailable");return unsupported;
  }
  auto read=std::move(input.read_at);
  input.read_at=[read=std::move(read),weak=std::weak_ptr<Impl>(impl)](void* data,std::uint64_t size,std::int64_t offset) {
    auto state=weak.lock();
    return !state || state->cancelled?std::int64_t(-1):read(data,size,offset);
  };
  s.input=std::move(input);return 0;
}
int Player::prepare() {
  // Synchronous prepare waits for the bounded host preparation worker. Guest
  // callbacks and the real-time device callback never demux or allocate here.
  return std::async(std::launch::async,[this]() -> int {
  auto& s=*impl;
  {
    std::unique_lock lock(s.mutex);
    if(s.released || !s.input.read_at)return bad_state;
    if(s.stream) {
      auto state=s.stream->state.load();
      lock.unlock();
      return state==audio::State::stopped || state==audio::State::flushed?seek(0):bad_state;
    }
  }
  std::lock_guard lock(s.mutex);
  if(s.released || s.stream)return bad_state;
  s.extractor=std::make_unique<Extractor>();
  if(s.extractor->open(s.input))return unsupported;
  int index=-1,video_index=-1;
  for(std::size_t i=0;i<s.extractor->tracks().size();++i) {
    auto& t=s.extractor->tracks()[i];
    if(video_mime(t.mime) && video_index<0){video_index=static_cast<int>(i);s.width=t.width;s.height=t.height;}
    if(audio_mime(t.mime) && index<0)index=static_cast<int>(i);
  }
  if(index<0 && video_index<0)return unsupported;
  Track track;
  if(index>=0) {
    track=s.extractor->tracks()[index];s.decoder=std::make_unique<Decoder>();
    if(s.decoder->configure(track) || s.extractor->select(index))return unsupported;
  } else {track.rate=48000;track.channels=2;}
  s.duration=s.audio_duration=track.duration_us;
  if(video_index>=0) {
    auto video=s.extractor->tracks()[video_index];s.duration=std::max(s.duration,video.duration_us);
    s.video_extractor=std::make_unique<Extractor>();s.video_decoder=std::make_unique<Decoder>();
    const auto consumer=s.video_extent?s.video_extent():Codec::Target{};
    if(s.video_extractor->open(s.input,s.extractor->source_hash()) || s.video_extractor->select(video_index) ||
       s.video_decoder->configure(video,true,consumer.shared_image))return unsupported;
    // Pre-roll before audio starts so first-frame decode latency cannot put
    // the picture behind the device-consumption clock. One frame is retained.
    bool draining=false;
    for(int budget=0;budget<128 && !s.cancelled;++budget) {
      auto result=s.video_decoder->receive(&s.primed_video,INT64_MIN,consumer.width,consumer.height,false,consumer.shared_image);
      if(result==1){s.video_primed=true;break;}
      if(result<0)return unsupported;
      const auto& packet=s.video_extractor->sample();
      if(packet.track>=0) {
        if(s.video_decoder->send(&packet)<0)return unsupported;
        s.video_extractor->advance();if(s.video_extractor->error())return unsupported;
      } else {
        if(draining || s.video_decoder->send(nullptr)<0)return unsupported;
        draining=true;
      }
    }
    if(!s.video_primed)return unsupported;
  }
  audio::Config config;config.api=s.api;config.format=audio::Format::f32;
  config.rate=track.rate;config.channels=std::min(track.channels,2);config.follow_default_output=true;
  s.audio_cycle_end=s.duration*track.rate/1000000;
  config.callback_frames=audio::refill_quantum(track.rate);config.capacity=8*config.callback_frames;
  int result;s.stream=audio::Stream::create(config,&result);
  if(!s.stream)return unsupported;
  s.stream->media_source_sha256=s.extractor->source_hash();
  s.stream->set_buffer_size(6*config.callback_frames);
  s.stream->gain_left=s.left;s.stream->gain_right=s.right;
  s.stream->launch_worker([weak=std::weak_ptr<Impl>(impl)](audio::Stream& stream) {
    if(auto state=weak.lock())state->work(stream);
  });
  if(s.video_decoder)s.video_worker=std::thread([state=impl.get()] {
    try{state->video_work();}catch(...) {std::lock_guard lock(state->mutex);state->failure=unsupported;state->done=true;if(state->stream)state->stream->stop();}
  });
  log::info("media","AV player prepared source {} -> stream {}: {} Hz, {} channels, {} us",
    s.extractor->source_hash(),s.stream->telemetry_id,track.rate,track.channels,s.duration);
  return 0;
  }).get();
}
int Player::start() {
  auto& s=*impl;
  {
    std::lock_guard lock(s.mutex);
    if(!s.stream || s.released)return bad_state;
  }
  if(completed() && seek(0))return unsupported;
  auto stream=this->stream();
  // Prime on the control/worker path before attaching the host consumer.
  std::async(std::launch::async,[&]{s.work(*stream);}).get();
  auto result=stream->start();
  if(!result) {
    std::lock_guard lock(s.mutex);
    s.video_cv.notify_all();
    av::emit("media_audio_start",std::format("\"source_sha256\":\"{}\",\"source_id\":{},\"api\":\"{}\"",
      s.extractor->source_hash(),stream->telemetry_id,s.api));
    log::info("media","Source {} -> stream {} playback started",s.extractor->source_hash(),stream->telemetry_id);
  }
  return result;
}
int Player::pause() {auto stream=this->stream();return stream?stream->pause():bad_state;}
int Player::stop() {auto stream=this->stream();if(!stream)return bad_state;stream->stop();return seek(0);}
int Player::seek(std::int64_t time) {
  auto& s=*impl;bool active;std::shared_ptr<audio::Stream> stream;
  {
    std::lock_guard lock(s.mutex);
    if(!s.stream || s.released || time<0)return bad_state;
    stream=s.stream;active=stream->state==audio::State::started;
    stream->stop();stream->flush();stream->source_eos=false;
    time=std::min(time,std::max<std::int64_t>(0,s.duration-1));
    if(s.decoder && s.extractor->seek(time,0))return unsupported;
    if(s.decoder)s.decoder->flush();s.pending={};s.pending_offset=0;s.eof=s.drained=s.done=false;s.failure=0;
    s.base_position=time;s.decode_floor=time;s.frame_origin=stream->frames_read.load();
    s.silence_written=time*stream->config.rate/1000000;s.audio_written=0;
    s.audio_cycle_end=(s.duration-time)*stream->config.rate/1000000;
    ++s.video_epoch;s.video_seek=time;s.video_cv.notify_all();
  }
  std::async(std::launch::async,[&]{s.work(*stream);}).get();
  if(active){stream->start();std::lock_guard lock(s.mutex);s.video_cv.notify_all();}
  return 0;
}
void Player::surface(Codec::Sink sink,Codec::Extent extent) {
  std::lock_guard lock(impl->mutex);impl->video_sink=std::move(sink);impl->video_extent=std::move(extent);
}
void Player::loop(bool enabled) {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(s.looping && !enabled && s.stream && s.duration>0) {
    auto read=s.stream->frames_read.load();
    s.base_position=(s.base_position+(read-s.frame_origin)*1000000/s.stream->config.rate)%s.duration;
    s.frame_origin=read;
    if(!s.decoder)s.silence_written=s.base_position*s.stream->config.rate/1000000+s.stream->ring.readable();
  }
  s.looping=enabled;s.video_cv.notify_all();
}
void Player::volume(float left,float right) {
  std::lock_guard lock(impl->mutex);
  impl->left=std::isfinite(left)?std::clamp(left,0.0f,1.0f):0;
  impl->right=std::isfinite(right)?std::clamp(right,0.0f,1.0f):0;
  if(impl->stream){impl->stream->gain_left=impl->left;impl->stream->gain_right=impl->right;}
}
void Player::release() {
  auto& s=*impl;std::lock_guard closing(s.close_mutex);
  s.cancelled=true;
  std::shared_ptr<audio::Stream> stream;
  {
    std::lock_guard lock(s.mutex);s.released=true;s.video_cv.notify_all();
    if(s.extractor)s.extractor->cancel();stream=s.stream;
  }
  if(stream)stream->close();
  if(s.video_worker.joinable())s.video_worker.join();
  std::lock_guard lock(s.mutex);s.video_sink={};s.video_extent={};
}
bool Player::playing() const {auto stream=this->stream();return stream && stream->state==audio::State::started;}
bool Player::completed() const {std::lock_guard lock(impl->mutex);return impl->done;}
int Player::error() const {std::lock_guard lock(impl->mutex);return impl->failure;}
std::int64_t Player::position_us() const {
  auto& s=*impl;std::lock_guard lock(s.mutex);
  if(!s.stream)return 0;
  auto position=s.base_position+(s.stream->frames_read.load()-s.frame_origin)*1000000/s.stream->config.rate;
  return s.duration>0?(s.looping?position%s.duration:std::min(position,s.duration)):position;
}
std::int64_t Player::duration_us() const {std::lock_guard lock(impl->mutex);return impl->duration;}
int Player::video_width() const {std::lock_guard lock(impl->mutex);return impl->width;}
int Player::video_height() const {std::lock_guard lock(impl->mutex);return impl->height;}
std::vector<Track> Player::tracks() const {
  std::lock_guard lock(impl->mutex);return impl->extractor?impl->extractor->tracks():std::vector<Track>{};
}
std::shared_ptr<audio::Stream> Player::stream() const {std::lock_guard lock(impl->mutex);return impl->stream;}
} // namespace venture::media
