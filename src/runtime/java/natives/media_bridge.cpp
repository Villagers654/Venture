#include "java/natives/media_bridge.h"
#include "java/natives/path_bridge.h"
#include "java/internal.h"
#include "media/media.h"
#include "media/codec_surface.h"
#include "media/yuv.h"
#include "hle/libc/vfs.h"
#include "android/native_window.h"
#include "java/natives/surface_bridge.h"
#include "common/paths.h"
#include "common/log.h"
#include <algorithm>
#include <climits>
#include <map>
#include <mutex>
#include <optional>

namespace venture::java {
namespace {
std::mutex mutex;
std::map<jlong,std::shared_ptr<media::Player>> players;
std::map<jlong,std::shared_ptr<media::Codec>> codecs;
jlong next=1;
bool closing=false;
std::shared_ptr<media::Player> player(jlong id) {
  std::lock_guard lock(mutex);auto it=players.find(id);
  return it==players.end()?nullptr:it->second;
}
template<class F> auto guard(JNIEnv* env,F&& f)->decltype(f()) {
  try{return f();}
  catch(...) {throw_java(env,"java/io/IOException","Host audio media operation failed");return {};}
}

std::shared_ptr<media::Codec> codec(jlong id) {
  std::lock_guard lock(mutex);auto it=codecs.find(id);return it==codecs.end()?nullptr:it->second;
}
// A Surface's frame sink (taking each frame's pixels) and its consumer size.
std::pair<media::Codec::Sink,media::Codec::Extent> window_sink(JNIEnv* env,jobject object) {
  auto* window=acquire_surface_window(env,object);if(!window)return {};
  auto owner=std::shared_ptr<android::NativeWindow>(window,android::release);
  return media::codec_surface(std::move(owner));
}
jboolean JNICALL hardware_decoder(JNIEnv* env,jclass,jstring mime) {
  return guard(env,[&]() -> jboolean {
    if (!mime) return JNI_FALSE;
    auto text = env->GetStringUTFChars(mime, nullptr);
    if (!text) return JNI_FALSE;
    std::string type(text);
    env->ReleaseStringUTFChars(mime, text);
    return media::hardware_decoder(type);
  });
}
jlong JNICALL codec_create(JNIEnv* env,jclass,jstring mime) {
  return guard(env,[&]()->jlong {
    if(!mime || !media::Library::get()->available())return 0;
    auto text=env->GetStringUTFChars(mime,nullptr);if(!text)return 0;
    std::string name(text);env->ReleaseStringUTFChars(mime,text);
    if(!media::audio_mime(name) && !media::video_mime(name))return 0;
    auto value=std::make_shared<media::Codec>();std::lock_guard lock(mutex);
    if(closing)return 0;auto id=next++;codecs.emplace(id,std::move(value));return id;
  });
}
jint JNICALL codec_configure(JNIEnv* env,jclass,jlong id,jstring mime,jint width,jint height,jint rate,jint channels,
                             jbyteArray bytes,jobject surface,jboolean allow_frame_drop,jint frame_rate_milli,jboolean packet_clock,
                             jint bit_rate,jint block_align,jint coded_bits,jint channel_mask,jboolean extended_yuv,
                             jint color_standard,jint color_transfer,jint color_range) {
  return guard(env,[&]()->jint {
    auto c=codec(id);if(!c || !mime)return media::bad_state;
    auto text=env->GetStringUTFChars(mime,nullptr);if(!text)return media::invalid;
    media::Track track;track.mime=text;env->ReleaseStringUTFChars(mime,text);
    track.width=width;track.height=height;track.rate=rate;track.channels=channels;
    track.allow_frame_drop=allow_frame_drop;
    if(frame_rate_milli>0 && frame_rate_milli<=1000000)track.frame_rate_milli=frame_rate_milli;
    track.packet_clock=packet_clock;
    track.bit_rate=bit_rate;track.block_align=block_align;track.coded_bits=coded_bits;
    track.channel_mask=std::uint32_t(channel_mask);
    track.extended_yuv=extended_yuv;
    track.color_standard=color_standard;track.color_transfer=color_transfer;track.color_range=color_range;
    if(bytes){auto size=env->GetArrayLength(bytes);if(size>65536)return media::invalid;
      track.config.resize(size);env->GetByteArrayRegion(bytes,0,size,reinterpret_cast<jbyte*>(track.config.data()));}
    auto [sink,extent]=window_sink(env,surface);if(surface && !sink)return media::invalid;
    return c->configure(track,std::move(sink),std::move(extent));
  });
}
jlong JNICALL codec_control(JNIEnv* env,jclass,jlong id,jint operation,jlong value) {
  return guard(env,[&]()->jlong {
    auto c=codec(id);if(!c)return media::bad_state;
    switch(operation){case 0:return c->start();case 1:return c->stop();case 2:return c->flush(value!=0);
      case 3:return c->input(value);
      case 4:{auto f=c->format(value);return (jlong(f.width)<<32)|std::uint32_t(f.height);}
      case 6:return c->format().color_format;
      default:return media::invalid;}
  });
}
void JNICALL codec_wait_for_activity(JNIEnv* env,jclass,jlong id) {
  guard(env,[&]()->int {
    if(auto c=codec(id))c->wait_for_activity(2000);
    return 0;
  });
}
jobject JNICALL codec_buffer(JNIEnv* env,jclass,jlong id,jboolean input,jint index) {
  return guard(env,[&]()->jobject {
    auto c=codec(id);if(!c)return nullptr;
    if(input){auto b=c->input_buffer(index,false);return b.empty()?nullptr:env->NewDirectByteBuffer(b.data(),b.size());}
    auto b=c->output_buffer(index);return b.empty()?nullptr:env->NewDirectByteBuffer(const_cast<std::byte*>(b.data()),b.size());
  });
}
// MediaCodec.getOutputImage: the owned output frame (NV12 for ByteBuffer video,
// RGBA where a codec still outputs it) as YUV_420_888 planes in the image's
// direct buffer.
jint JNICALL codec_image(JNIEnv* env,jclass,jlong id,jint index,jobject target) {
  return guard(env,[&]()->jint {
    auto c=codec(id);if(!c)return media::bad_state;if(!target)return media::invalid;
    auto track=c->format(index);const bool nv12=track.color_format==media::color_nv12;
    if(!media::video_mime(track.mime) || (!nv12 && track.color_format!=media::color_rgba))return media::unsupported;
    auto frame=c->output_buffer(index);const std::size_t w=track.width,h=track.height;
    const std::size_t pitch=media::nv12_extent(int(w)),rows=media::nv12_extent(int(h));
    if(frame.size()<(nv12?pitch*rows*3/2:w*h*4))return media::bad_state;
    auto* out=static_cast<std::uint8_t*>(env->GetDirectBufferAddress(target));
    if(!out || env->GetDirectBufferCapacity(target)<jlong(media::yuv420_size(w,h)))return media::invalid;
    auto* in=reinterpret_cast<const std::uint8_t*>(frame.data());
    if(nv12)media::nv12_to_yuv420(in,pitch,rows,w,h,out);else media::rgba_to_yuv420(in,w,h,out);
    return 0;
  });
}
jint JNICALL codec_queue(JNIEnv* env,jclass,jlong id,jint index,jint offset,jint size,jlong pts,jint flags) {
  return guard(env,[&]()->jint {auto c=codec(id);return c?c->queue(index,offset,size,pts,flags):media::bad_state;});
}
jint JNICALL codec_output(JNIEnv* env,jclass,jlong id,jlong timeout,jlongArray values) {
  return guard(env,[&]()->jint {
    auto c=codec(id);if(!c)return media::bad_state;if(!values || env->GetArrayLength(values)<4)return media::invalid;
    media::Codec::Info info;auto result=c->output(&info,timeout);
    if(result>=0){jlong data[]={info.offset,info.size,info.time,info.flags};env->SetLongArrayRegion(values,0,4,data);}return static_cast<jint>(result);
  });
}
jint JNICALL codec_render(JNIEnv* env,jclass,jlong id,jint index,jboolean render,jboolean timed,jlong at) {
  return guard(env,[&]()->jint {auto c=codec(id);return c?c->release(index,render,timed?std::optional<std::int64_t>(at):std::nullopt):media::bad_state;});
}
jint JNICALL codec_surface(JNIEnv* env,jclass,jlong id,jobject surface) {
  return guard(env,[&]()->jint {auto c=codec(id);if(!c)return media::bad_state;auto [sink,extent]=window_sink(env,surface);return sink?c->surface(std::move(sink),std::move(extent)):media::invalid;});
}
void JNICALL codec_release(JNIEnv* env,jclass,jlong id) {
  guard(env,[&]()->int {std::shared_ptr<media::Codec> c;{std::lock_guard lock(mutex);auto it=codecs.find(id);if(it!=codecs.end()){c=it->second;codecs.erase(it);}}if(c)c->release();return 0;});
}
// A path or descriptor region from an android.media setDataSource overload.
std::optional<media::Input> java_input(JNIEnv* env,jstring path,jobject fd,jlong offset,jlong length) {
  if(path) {
    auto count=env->GetStringLength(path);
    if(count>32768)return {};
    std::u16string text(count,0);env->GetStringRegion(path,0,count,reinterpret_cast<jchar*>(text.data()));
    if(env->ExceptionCheck() || text.find(u'\0')!=text.npos)return {};
    auto name=paths::utf8(std::filesystem::path(text));
    std::string_view local=name;
    if(local.starts_with("file://"))local.remove_prefix(7);
#ifdef _WIN32
    // Uri.fromFile adds a leading slash before the Windows drive
    // letter in a framework file URI. Resolve only through
    // Venture's mapped roots. Guest /storage/... paths are unchanged.
    if(local.size()>=4 && local.front()=='/' && local[2]==':' &&
       (local[3]=='/' || local[3]=='\\'))local.remove_prefix(1);
#endif
    if(auto guest=framework_path_to_guest(local))return media::path_input(*guest);
    return media::path_input(name);
  }
  if(fd && offset>=0 && length>=0) {
    auto cls=env->GetObjectClass(fd);
#ifdef _WIN32
    auto field=env->GetFieldID(cls,"handle","J");
    auto handle=field?env->GetLongField(fd,field):-1;
#else
    auto field=env->GetFieldID(cls,"fd","I");
    auto handle=field?env->GetIntField(fd,field):-1;
#endif
    env->DeleteLocalRef(cls);if(env->ExceptionCheck())return {};
    return media::file_input(hle::libc::host::import_readonly_handle(static_cast<std::intptr_t>(handle)),offset,length);
  }
  return media::Input{};
}
// One track's MediaFormat values {width,height,sample-rate,channel-count,durationUs}; returns its mime.
jstring track_values(JNIEnv* env,const std::vector<media::Track>& tracks,jint index,jlongArray values) {
  if(index<0 || std::size_t(index)>=tracks.size() || !values || env->GetArrayLength(values)<5)return nullptr;
  const auto& t=tracks[index];
  const jlong data[]={t.width,t.height,t.rate,t.channels,t.duration_us,t.bit_rate,t.rotation,
                      t.color_standard,t.color_transfer,t.color_range,t.frame_count,t.frame_rate_milli,t.packet_clock,
                      t.block_align,t.coded_bits,t.channel_mask,t.extended_yuv};
  env->SetLongArrayRegion(values,0,std::min<jsize>(env->GetArrayLength(values),std::size(data)),data);
  return env->NewStringUTF(t.mime.c_str());
}
std::optional<media::Input> java_source(JNIEnv*,jobject,jlong,bool);
jlong JNICALL source(JNIEnv* env,jclass,jstring path,jobject fd,jlong offset,jlong length,jobject callback) {
  return guard(env,[&]()->jlong {
    auto input=callback?java_source(env,callback,length,true):java_input(env,path,fd,offset,length);if(!input)return 0;
    auto value=std::make_shared<media::Player>();if(value->source(std::move(*input)))return 0;
    std::lock_guard lock(mutex);if(closing)return 0;
    auto id=next++;players.emplace(id,std::move(value));return id;
  });
}
jstring JNICALL player_track(JNIEnv* env,jclass,jlong id,jint index,jlongArray values) {
  return guard(env,[&]()->jstring {auto p=player(id);return p?track_values(env,p->tracks(),index,values):nullptr;});
}
// android.media.MediaExtractor over the extractor AMediaExtractor uses.
struct JavaExtractor { std::mutex mutex; media::Extractor backend; };
std::map<jlong,std::shared_ptr<JavaExtractor>> extractors;
std::shared_ptr<JavaExtractor> extractor(jlong id) {
  std::lock_guard lock(mutex);auto it=extractors.find(id);return it==extractors.end()?nullptr:it->second;
}
jlong JNICALL extractor_open(JNIEnv* env,jclass,jstring path,jobject fd,jlong offset,jlong length) {
  return guard(env,[&]()->jlong {
    if(!media::Library::get()->available())return 0;
    auto input=java_input(env,path,fd,offset,length);if(!input || !input->read_at)return 0;
    auto value=std::make_shared<JavaExtractor>();if(value->backend.open(std::move(*input)))return 0;
    std::lock_guard lock(mutex);if(closing)return 0;
    auto id=next++;extractors.emplace(id,std::move(value));return id;
  });
}
// MediaExtractor reads on the calling Java thread. MediaPlayer also reads
// on its prepare, video and audio workers. The shared callback cache
// serializes reads and the scratch array can be reused on all of them.
std::optional<media::Input> java_source(JNIEnv* env,jobject source,jlong size,bool player) {
  if(!source || !size || size<-1)return {};
  struct Source {
    jobject object=nullptr;
    jbyteArray buffer=nullptr;
    jmethodID read=nullptr;
    jint capacity=0;
    ~Source() {
      JNIEnv* env=nullptr;
      if(object && attach_host(true,nullptr,&env)==JNI_OK) {
        if(buffer)env->DeleteGlobalRef(buffer);
        env->DeleteGlobalRef(object);
      }
    }
  };
  auto s=std::make_shared<Source>();
  auto cls=env->GetObjectClass(source);
  s->read=cls?env->GetMethodID(cls,"readAt","(J[BII)I"):nullptr;
  if(cls)env->DeleteLocalRef(cls);
  if(!s->read || env->ExceptionCheck()){env->ExceptionClear();return {};}
  s->object=env->NewGlobalRef(source);if(!s->object)return {};
  return media::callback_input(size,[s](void* out,std::uint64_t count,std::int64_t offset)->std::int64_t {
    JNIEnv* env=nullptr;
    if(attach_host(true,nullptr,&env)!=JNI_OK || count>INT_MAX)return -1;
    const auto want=static_cast<jint>(count);
    if(s->capacity<want) {
      auto local=env->NewByteArray(want);
      auto array=local?static_cast<jbyteArray>(env->NewGlobalRef(local)):nullptr;
      if(local)env->DeleteLocalRef(local);
      if(!array){env->ExceptionClear();return -1;}
      if(s->buffer)env->DeleteGlobalRef(s->buffer);
      s->buffer=array;s->capacity=want;
    }
    auto got=env->CallIntMethod(s->object,s->read,static_cast<jlong>(offset),s->buffer,0,want);
    if(env->ExceptionCheck()){env->ExceptionClear();return -1;}
    if(got==-1)return 0; // MediaDataSource's end of stream
    if(got<0 || got>want)return -1;
    if(got)env->GetByteArrayRegion(s->buffer,0,got,static_cast<jbyte*>(out));
    return got;
  },player);
}
jlong JNICALL extractor_open_source(JNIEnv* env,jclass,jobject source,jlong size) {
  return guard(env,[&]()->jlong {
    if(!media::Library::get()->available())return 0;
    auto input=java_source(env,source,size,false);if(!input)return 0;
    auto value=std::make_shared<JavaExtractor>();if(value->backend.open(std::move(*input)))return 0;
    std::lock_guard lock(mutex);if(closing)return 0;
    auto id=next++;extractors.emplace(id,std::move(value));return id;
  });
}
jstring JNICALL extractor_track(JNIEnv* env,jclass,jlong id,jint index,jlongArray values) {
  return guard(env,[&]()->jstring {
    auto e=extractor(id);if(!e)return nullptr;std::lock_guard lock(e->mutex);
    return track_values(env,e->backend.tracks(),index,values);
  });
}
jbyteArray JNICALL extractor_config(JNIEnv* env,jclass,jlong id,jint index) {
  return guard(env,[&]()->jbyteArray {
    auto e=extractor(id);if(!e)return nullptr;std::lock_guard lock(e->mutex);
    auto& tracks=e->backend.tracks();
    if(index<0 || std::size_t(index)>=tracks.size() || tracks[index].config.empty())return nullptr;
    auto& config=tracks[index].config;auto array=env->NewByteArray(static_cast<jsize>(config.size()));
    if(array)env->SetByteArrayRegion(array,0,static_cast<jsize>(config.size()),reinterpret_cast<const jbyte*>(config.data()));
    return array;
  });
}
jlong JNICALL extractor_control(JNIEnv* env,jclass,jlong id,jint operation,jlong value,jint mode) {
  return guard(env,[&]()->jlong {
    auto e=extractor(id);if(!e)return media::bad_state;std::lock_guard lock(e->mutex);
    // sample() starts demuxing. Keep selection lazy until the app has
    // selected all tracks, and avoid a redundant read on seek.
    switch(operation) {
      case 0:case 1:return value<0 || value>INT_MAX?media::invalid:e->backend.select(static_cast<int>(value),operation==0);
      case 2:return e->backend.advance();
      case 3:return e->backend.seek(value,mode);
      case 4:return e->backend.sample().time_us;
      case 5:return e->backend.sample().track;
      case 6:return e->backend.sample().flags;
      case 7:{const auto& sample=e->backend.sample();return sample.track<0?-1:static_cast<jlong>(sample.bytes.size());}
      default:return media::invalid;
    }
  });
}
jint JNICALL extractor_read_direct(JNIEnv* env,jclass,jlong id,jobject out,jint offset) {
  return guard(env,[&]()->jint {
    auto e=extractor(id);if(!e || !out)return -1;std::lock_guard lock(e->mutex);
    const auto& sample=e->backend.sample();
    if(sample.track<0)return -1;
    const auto capacity=env->GetDirectBufferCapacity(out);
    auto* data=static_cast<std::byte*>(env->GetDirectBufferAddress(out));
    if(!data || offset<0 || offset>capacity || sample.bytes.size()>std::uint64_t(capacity-offset))return -2;
    std::copy(sample.bytes.begin(),sample.bytes.end(),data+offset);
    return static_cast<jint>(sample.bytes.size());
  });
}
jint JNICALL extractor_read(JNIEnv* env,jclass,jlong id,jbyteArray out,jint offset) {
  return guard(env,[&]()->jint {
    auto e=extractor(id);if(!e || !out)return -1;std::lock_guard lock(e->mutex);
    const auto& sample=e->backend.sample();
    if(sample.track<0 || offset<0 || offset>env->GetArrayLength(out) ||
       std::size_t(env->GetArrayLength(out)-offset)<sample.bytes.size())return -1;
    env->SetByteArrayRegion(out,offset,static_cast<jsize>(sample.bytes.size()),reinterpret_cast<const jbyte*>(sample.bytes.data()));
    return static_cast<jint>(sample.bytes.size());
  });
}
// MediaMetadataRetriever owns a dedicated extractor. Seek to a keyframe
// first, and decode interframes only for OPTION_CLOSEST. Keep candidate
// pictures in their native format and scale just the selected one.
bool preview(media::Extractor& input,int index,std::int64_t us,int option,int width,int height,
             media::VideoFrame& frame) {
  if(index<0 || std::size_t(index)>=input.tracks().size() || option<0 || option>3 ||
     width<0 || height<0 || width>8192 || height>8192)return false;
  const auto& track=input.tracks()[index];
  if(!media::video_mime(track.mime) || input.select(index)!=0)return false;
  if(us<0){us=0;option=0;}
  if(track.duration_us>0)us=std::min(us,track.duration_us-1);
  if(input.sample().time_us!=us || input.sample().track!=index) {
    if(input.seek(us,option==1?1:0)!=0 && input.seek(us,0)!=0)return false;
    if(option==2 && input.sample().time_us>=0 && input.sample().time_us<us) {
      const auto previous=input.sample().time_us;
      if(input.seek(us,1)!=0 || input.sample().time_us<us || input.sample().time_us-us>=us-previous)
        if(input.seek(us,0)!=0)return false;
    }
  }
  media::Decoder decoder;
  if(decoder.configure_preview(track)!=0)return false;
  std::shared_ptr<media::Decoder::Picture> best;
  bool drained=false;
  for(;;) {
    std::shared_ptr<media::Decoder::Picture> picture;
    int status=decoder.receive(&picture);
    if(status==1) {
      if(option==3 && picture->time_us<us){best=std::move(picture);continue;}
      if(!best || picture->time_us-us<us-best->time_us)best=std::move(picture);
      break;
    }
    if(status<0 || drained)break;
    drained=input.sample().track<0;
    if(decoder.send(drained?nullptr:&input.sample())!=0)return false;
    if(!drained)input.advance();
  }
  return best && decoder.convert(*best,&frame,width,height)==1 && !frame.rgba.empty();
}

jobject JNICALL extractor_frame(JNIEnv* env,jclass cls,jlong id,jint index,jlong us,jint option,jint width,jint height) {
  return guard(env,[&]()->jobject {
    auto e=extractor(id);
    if(!e)return nullptr;
    media::VideoFrame frame;
    {
      std::lock_guard lock(e->mutex);
      if(!preview(e->backend,index,us,option,width,height,frame))return nullptr;
    }
    // The synchronous bitmap copy ends before frame's pixels are released.
    // Even a full-resolution preview needs no large intermediate Java array.
    auto create=env->GetStaticMethodID(cls,"bitmap","(Ljava/nio/ByteBuffer;II)Landroid/graphics/Bitmap;");
    if(!create)return nullptr;
    auto pixels=env->NewDirectByteBuffer(frame.rgba.data(),jlong(frame.rgba.size()));
    if(!pixels)return nullptr;
    return env->CallStaticObjectMethod(cls,create,pixels,jint(frame.width),jint(frame.height));
  });
}
void JNICALL extractor_release(JNIEnv* env,jclass,jlong id) {
  guard(env,[&]()->int {
    std::shared_ptr<JavaExtractor> e;
    {std::lock_guard lock(mutex);auto it=extractors.find(id);if(it!=extractors.end()){e=it->second;extractors.erase(it);}}
    if(e)e->backend.cancel();
    return 0;
  });
}
jint JNICALL control(JNIEnv* env,jclass,jlong id,jint operation,jlong value) {
  return guard(env,[&]()->jint {
    auto p=player(id);if(!p)return media::bad_state;
    switch(operation) {
      case 0:return p->prepare();case 1:return p->start();case 2:return p->pause();
      case 3:return p->stop();case 4:return p->seek(value);case 5:p->loop(value!=0);return 0;
      default:return media::invalid;
    }
  });
}
jlong JNICALL query(JNIEnv* env,jclass,jlong id,jint operation) {
  return guard(env,[&]()->jlong {
    auto p=player(id);if(!p)return -1;
    switch(operation){case 0:return p->duration_us();case 1:return p->position_us();
      case 2:return p->playing();case 3:return p->completed();case 4:return p->error();
      case 5:return p->video_width();case 6:return p->video_height();default:return -1;}
  });
}
void JNICALL volume(JNIEnv* env,jclass,jlong id,jfloat left,jfloat right) {
  guard(env,[&]()->int {if(auto p=player(id))p->volume(left,right);return 0;});
}
void JNICALL surface(JNIEnv* env,jclass,jlong id,jobject object) {
  guard(env,[&]()->int {
    auto p=player(id);if(!p)return 0;
    auto* window=acquire_surface_window(env,object);
    if(!window){p->surface({});return 0;}
    auto owner=std::shared_ptr<android::NativeWindow>(window,android::release);
    {std::lock_guard lock(window->lock);
      log::info("media","MediaPlayer surface {}x{} image_consumer={}",window->width,window->height,window->image_consumer);}
    p->surface([owner](media::VideoFrame& f) {
      if(f.image)return android::publish_window_image(owner.get(),std::move(f.image),f.width,f.height,f.time_us*1000);
      return android::publish_window_rgba(owner.get(),std::move(f.rgba),f.width,f.height,f.time_us*1000);
    },[owner]{return media::Codec::Target(android::window_consumer_extent(owner.get()),
                                          android::window_shared_image_consumer(owner.get()));});return 0;
  });
}
void JNICALL release(JNIEnv* env,jclass,jlong id) {
  guard(env,[&]()->int {
    std::shared_ptr<media::Player> p;
    {std::lock_guard lock(mutex);auto it=players.find(id);if(it!=players.end()){p=it->second;players.erase(it);}}
    if(p)p->release();return 0;
  });
}
}
void shutdown_media_players() {
  std::map<jlong,std::shared_ptr<media::Player>> ending;
  std::map<jlong,std::shared_ptr<media::Codec>> ending_codecs;
  std::map<jlong,std::shared_ptr<JavaExtractor>> ending_extractors;
  {std::lock_guard lock(mutex);closing=true;ending.swap(players);ending_codecs.swap(codecs);ending_extractors.swap(extractors);}
  for(auto& [id,e]:ending_extractors)e->backend.cancel();
  for(auto& [id,p]:ending)p->release();
  media::Codec::shutdown_all();
}
void register_media_players(JNIEnv* env) {
  register_surface_textures(env);if(env->ExceptionCheck())return;
  register_image_readers(env);if(env->ExceptionCheck())return;
  auto cls=env->FindClass("android/media/MediaPlayer");if(!cls)return;
  const JNINativeMethod methods[]{
    {const_cast<char*>("nativeSource"),const_cast<char*>("(Ljava/lang/String;Ljava/io/FileDescriptor;JJLandroid/media/MediaDataSource;)J"),reinterpret_cast<void*>(source)},
    {const_cast<char*>("nativeControl"),const_cast<char*>("(JIJ)I"),reinterpret_cast<void*>(control)},
    {const_cast<char*>("nativeQuery"),const_cast<char*>("(JI)J"),reinterpret_cast<void*>(query)},
    {const_cast<char*>("nativeVolume"),const_cast<char*>("(JFF)V"),reinterpret_cast<void*>(volume)},
    {const_cast<char*>("nativeSurface"),const_cast<char*>("(JLandroid/view/Surface;)V"),reinterpret_cast<void*>(surface)},
    {const_cast<char*>("nativeRelease"),const_cast<char*>("(J)V"),reinterpret_cast<void*>(release)},
    {const_cast<char*>("nativeTrack"),const_cast<char*>("(JI[J)Ljava/lang/String;"),reinterpret_cast<void*>(player_track)},
  };
  env->RegisterNatives(cls,methods,static_cast<jint>(std::size(methods)));env->DeleteLocalRef(cls);
  if(env->ExceptionCheck())return;
  cls=env->FindClass("android/media/MediaCodec");if(!cls)return;
#define METHOD(n,s,f) {const_cast<char*>(n),const_cast<char*>(s),reinterpret_cast<void*>(f)}
  const JNINativeMethod codec_methods[]{
    METHOD("nativeCreate","(Ljava/lang/String;)J",codec_create),
    METHOD("nativeHardwareDecoder","(Ljava/lang/String;)Z",hardware_decoder),
    METHOD("nativeConfigure","(JLjava/lang/String;IIII[BLandroid/view/Surface;ZIZIIIIZIII)I",codec_configure),
    METHOD("nativeControl","(JIJ)J",codec_control),METHOD("nativeBuffer","(JZI)Ljava/nio/ByteBuffer;",codec_buffer),
    METHOD("nativeWaitForActivity","(J)V",codec_wait_for_activity),
    METHOD("nativeImage","(JILjava/nio/ByteBuffer;)I",codec_image),
    METHOD("nativeQueue","(JIIIJI)I",codec_queue),METHOD("nativeOutput","(JJ[J)I",codec_output),
    METHOD("nativeRender","(JIZZJ)I",codec_render),METHOD("nativeSurface","(JLandroid/view/Surface;)I",codec_surface),
    METHOD("nativeRelease","(J)V",codec_release)
  };
  env->RegisterNatives(cls,codec_methods,std::size(codec_methods));env->DeleteLocalRef(cls);
  if(env->ExceptionCheck())return;
  cls=env->FindClass("android/media/MediaExtractor");if(!cls)return;
  const JNINativeMethod extractor_methods[]{
    METHOD("nativeOpen","(Ljava/lang/String;Ljava/io/FileDescriptor;JJ)J",extractor_open),
    METHOD("nativeOpenSource","(Landroid/media/MediaDataSource;J)J",extractor_open_source),
    METHOD("nativeTrack","(JI[J)Ljava/lang/String;",extractor_track),METHOD("nativeConfig","(JI)[B",extractor_config),
    METHOD("nativeControl","(JIJI)J",extractor_control),METHOD("nativeRead","(J[BI)I",extractor_read),
    METHOD("nativeReadDirect","(JLjava/nio/ByteBuffer;I)I",extractor_read_direct),
    METHOD("nativeFrame","(JIJIII)Landroid/graphics/Bitmap;",extractor_frame),
    METHOD("nativeRelease","(J)V",extractor_release)
  };
  env->RegisterNatives(cls,extractor_methods,std::size(extractor_methods));env->DeleteLocalRef(cls);
#undef METHOD

}
}
