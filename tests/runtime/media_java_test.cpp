#include "android/hardware_buffer.h"
#include <doctest/doctest.h>
#include "audio/audio.h"
#include "media/media.h"
#include "media/codec_surface.h"
#include "core/process.h"
#include "platform/timed_wait.h"
#include <fstream>
#include <unordered_map>
#include <cstring>
#include "java/jvm.h"
#include "java/natives/framework_natives.h"
#include "java/natives/runtime_bridge.h"
#include "java/natives/media_bridge.h"
#include "android_test_support.h"
#include "android/native_window.h"
#include "gfx/angle.h"
#include "gfx/shared_texture.h"
#include "hle/egl/egl.h"
#include "shared_image_test_support.h"
#include <cstdlib>
#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include "media_metrics.h"

// Opt-in hardware check; invoke through gpu_policy.py. CPU codec tests do not
// initialize a graphics device. Sample the actual external texture, including
// replacement of a previously consumed EGLImage sibling.
static void check_surface_texture_gl(JNIEnv* env) {
  using namespace venture;
  using namespace venture::gfx;
  if(!std::getenv("VENTURE_MEDIA_GL_TEST"))return;
  REQUIRE(initialize_angle());auto display=angle_display();
#define EGL_CALL(type,name,...) angle_function<type>(name)(__VA_ARGS__)
#define GL_CALL(type,name,...) angle_function<type>(name)(__VA_ARGS__)
  EGLConfig config{};EGLint count=0;
  const EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
    EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
  REQUIRE(EGL_CALL(PFNEGLCHOOSECONFIGPROC,"eglChooseConfig",display,attrs,&config,1,&count));REQUIRE(count>0);
  const EGLint ca[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE},pa[]={EGL_WIDTH,2,EGL_HEIGHT,2,EGL_NONE};
  auto context=EGL_CALL(PFNEGLCREATECONTEXTPROC,"eglCreateContext",display,config,EGL_NO_CONTEXT,ca);
  REQUIRE(context!=EGL_NO_CONTEXT);
  gles_context_created(context);
  auto surface=EGL_CALL(PFNEGLCREATEPBUFFERSURFACEPROC,"eglCreatePbufferSurface",display,config,pa);
  REQUIRE(surface!=EGL_NO_SURFACE);
  REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,context));gles_context_bound(context);
  auto consumer=EGL_CALL(PFNEGLCREATECONTEXTPROC,"eglCreateContext",display,config,context,ca);REQUIRE(consumer!=EGL_NO_CONTEXT);
  gles_context_created(consumer,context);
  GLuint texture=0;GL_CALL(PFNGLGENTEXTURESPROC,"glGenTextures",1,&texture);
  bind_external_texture(texture);
  GL_CALL(PFNGLTEXPARAMETERIPROC,"glTexParameteri",GL_TEXTURE_EXTERNAL_OES,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
  auto cls=env->FindClass("android/graphics/SurfaceTexture");REQUIRE(cls);
  auto object=env->NewObject(cls,env->GetMethodID(cls,"<init>","(I)V"),jint(texture));REQUIRE(object);
  REQUIRE_FALSE(env->ExceptionCheck());
  auto handle=env->CallLongMethod(object,env->GetMethodID(cls,"ventureAcquireWindow","()J"));
  REQUIRE_FALSE(env->ExceptionCheck());
  auto window=android::pin_native_window(handle);REQUIRE(window);
  auto shader=[&](GLenum type,const char* source) {
    auto id=GL_CALL(PFNGLCREATESHADERPROC,"glCreateShader",type);
    GL_CALL(PFNGLSHADERSOURCEPROC,"glShaderSource",id,1,&source,nullptr);GL_CALL(PFNGLCOMPILESHADERPROC,"glCompileShader",id);
    GLint ok=0;GL_CALL(PFNGLGETSHADERIVPROC,"glGetShaderiv",id,GL_COMPILE_STATUS,&ok);REQUIRE(ok);return id;
  };
  auto vertex=shader(GL_VERTEX_SHADER,"#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}");
  auto fragment=shader(GL_FRAGMENT_SHADER,"#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\nprecision highp float;uniform samplerExternalOES movie;out vec4 color;void main(){color=texture(movie,vec2(.5));}");
  auto program=GL_CALL(PFNGLCREATEPROGRAMPROC,"glCreateProgram");
  GL_CALL(PFNGLATTACHSHADERPROC,"glAttachShader",program,vertex);GL_CALL(PFNGLATTACHSHADERPROC,"glAttachShader",program,fragment);
  GL_CALL(PFNGLLINKPROGRAMPROC,"glLinkProgram",program);GLint linked=0;GL_CALL(PFNGLGETPROGRAMIVPROC,"glGetProgramiv",program,GL_LINK_STATUS,&linked);REQUIRE(linked);
  GL_CALL(PFNGLUSEPROGRAMPROC,"glUseProgram",program);GL_CALL(PFNGLVIEWPORTPROC,"glViewport",0,0,2,2);
  GLuint unpack=0;GL_CALL(PFNGLGENBUFFERSPROC,"glGenBuffers",1,&unpack);
  GL_CALL(PFNGLBINDBUFFERPROC,"glBindBuffer",GL_PIXEL_UNPACK_BUFFER,unpack);
  GL_CALL(PFNGLPIXELSTOREIPROC,"glPixelStorei",GL_UNPACK_ROW_LENGTH,7);
  for(int channel=0;channel<2;++channel) {
    std::vector<std::uint8_t> rgba(16,0);for(int pixel=0;pixel<4;++pixel){rgba[pixel*4+channel]=255;rgba[pixel*4+3]=255;}
    REQUIRE(android::publish_window_rgba(window.get(),rgba,2,2,false,channel*1000)==0);
    bind_external_texture(0);
    env->CallVoidMethod(object,env->GetMethodID(cls,"updateTexImage","()V"));
    if(env->ExceptionCheck())env->ExceptionDescribe();REQUIRE_FALSE(env->ExceptionCheck());
    auto timestamp=env->CallLongMethod(object,env->GetMethodID(cls,"getTimestamp","()J"));REQUIRE_FALSE(env->ExceptionCheck());
    CHECK(timestamp==channel*1000);
    GLint external=0;GL_CALL(PFNGLGETINTEGERVPROC,"glGetIntegerv",GL_TEXTURE_BINDING_EXTERNAL_OES,&external);CHECK(external==texture);
    GL_CALL(PFNGLDRAWARRAYSPROC,"glDrawArrays",GL_TRIANGLES,0,3);
    std::array<std::uint8_t,4> pixel{};GL_CALL(PFNGLREADPIXELSPROC,"glReadPixels",0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
    CHECK(pixel[channel]==255);CHECK(pixel[1-channel]==0);CHECK(pixel[3]==255);
    GLint row=0,bound=0;GL_CALL(PFNGLGETINTEGERVPROC,"glGetIntegerv",GL_UNPACK_ROW_LENGTH,&row);CHECK(row==7);
    GL_CALL(PFNGLGETINTEGERVPROC,"glGetIntegerv",GL_PIXEL_UNPACK_BUFFER_BINDING,&bound);CHECK(bound==unpack);
    CHECK(GL_CALL(PFNGLGETERRORPROC,"glGetError")==GL_NO_ERROR);
    REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,consumer));gles_context_bound(consumer);
    bind_external_texture(texture);
    GL_CALL(PFNGLUSEPROGRAMPROC,"glUseProgram",program);GL_CALL(PFNGLVIEWPORTPROC,"glViewport",0,0,2,2);
    GL_CALL(PFNGLDRAWARRAYSPROC,"glDrawArrays",GL_TRIANGLES,0,3);
    GL_CALL(PFNGLREADPIXELSPROC,"glReadPixels",0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
    CHECK(pixel[channel]==255);CHECK(pixel[1-channel]==0);
    REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,context));gles_context_bound(context);
  }
  // A decoder's GPU picture, exported by another device on this GPU, reaches
  // the external texture by a GPU copy.
  CHECK(android::window_shared_image_consumer(window.get())==gl_imports_shared_images());
  std::weak_ptr<test::ExportedImage> last;
  if(gl_imports_shared_images()) {
    test::ExportedImage exported(gpu_device(),2,2,{{0.2f,0.4f,0.6f,1.0f}});
    auto picture=std::make_shared<SharedImage>(exported.shared);
    REQUIRE(android::publish_window_image(window.get(),picture,2,2,5000)==0);
    bind_external_texture(0);
    env->CallVoidMethod(object,env->GetMethodID(cls,"updateTexImage","()V"));
    if(env->ExceptionCheck())env->ExceptionDescribe();REQUIRE_FALSE(env->ExceptionCheck());
    CHECK(env->CallLongMethod(object,env->GetMethodID(cls,"getTimestamp","()J"))==5000);
    REQUIRE_FALSE(env->ExceptionCheck());
    GL_CALL(PFNGLDRAWARRAYSPROC,"glDrawArrays",GL_TRIANGLES,0,3);
    std::array<std::uint8_t,4> pixel{};GL_CALL(PFNGLREADPIXELSPROC,"glReadPixels",0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
    CHECK(pixel==std::array<std::uint8_t,4>{51,102,153,255});
    CHECK(GL_CALL(PFNGLGETERRORPROC,"glGetError")==GL_NO_ERROR);
    CHECK(android::window_shared_image_consumer(window.get()));
    // The window lets go of the picture with its next frame, and the import
    // cache keeps no reference of its own.
    std::vector<std::uint8_t> rgba(16,0);
    REQUIRE(android::publish_window_rgba(window.get(),rgba,2,2,false,6000)==0);
    CHECK(picture.use_count()==1);
    // The final image supports direct sampling. The consumer context
    // still has this texture bound when the producer deletes its name.
    auto direct=std::make_shared<test::ExportedImage>(gpu_device(),2,2,VkClearColorValue{{.8f,.6f,.4f,1.f}},true);
    direct->shared.allocation=direct;
    last=direct;
    auto view=std::shared_ptr<const SharedImage>(direct,&direct->shared);
    REQUIRE(android::publish_window_image(window.get(),view,2,2,7000)==0);
    env->CallVoidMethod(object,env->GetMethodID(cls,"updateTexImage","()V"));
    REQUIRE_FALSE(env->ExceptionCheck());
    REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,consumer));
    gles_context_bound(consumer);
    bind_external_texture(texture);
    REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,context));
    gles_context_bound(context);
  } else MESSAGE("GL shared-image import unavailable; GPU picture path not exercised");
  env->CallVoidMethod(object,env->GetMethodID(cls,"release","()V"));REQUIRE_FALSE(env->ExceptionCheck());android::release(window.get());
  env->DeleteLocalRef(object);env->DeleteLocalRef(cls);
  GL_CALL(PFNGLDELETEPROGRAMPROC,"glDeleteProgram",program);GL_CALL(PFNGLDELETESHADERPROC,"glDeleteShader",vertex);GL_CALL(PFNGLDELETESHADERPROC,"glDeleteShader",fragment);
  GL_CALL(PFNGLDELETETEXTURESPROC,"glDeleteTextures",1,&texture);external_textures_deleted(1,&texture);
  if(gl_imports_shared_images()) {
    REQUIRE_FALSE(last.expired());
    REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,consumer));
    gles_context_bound(consumer);
    GL_CALL(PFNGLDRAWARRAYSPROC,"glDrawArrays",GL_TRIANGLES,0,3);
    std::array<std::uint8_t,4> pixel{};
    GL_CALL(PFNGLREADPIXELSPROC,"glReadPixels",0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
    CHECK(pixel==std::array<std::uint8_t,4>{204,153,102,255});
    bind_external_texture(0);
    CHECK(last.expired());
    CHECK(GL_CALL(PFNGLGETERRORPROC,"glGetError")==GL_NO_ERROR);
    REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,context));
    gles_context_bound(context);
  }
  GL_CALL(PFNGLDELETEBUFFERSPROC,"glDeleteBuffers",1,&unpack);
  EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);gles_context_bound(EGL_NO_CONTEXT);
  EGL_CALL(PFNEGLDESTROYSURFACEPROC,"eglDestroySurface",display,surface);EGL_CALL(PFNEGLDESTROYCONTEXTPROC,"eglDestroyContext",display,context);gles_context_destroyed(context);
  EGL_CALL(PFNEGLDESTROYCONTEXTPROC,"eglDestroyContext",display,consumer);gles_context_destroyed(consumer);
#undef EGL_CALL
#undef GL_CALL
}

// Opt-in measurement (VENTURE_MEDIA_GL_MOVIE=<movie>, report appended to
// VENTURE_MEDIA_GL_REPORT): a Surface codec feeding a real SurfaceTexture,
// released on presentation deadlines as ExoPlayer does (more than 30 ms late
// is dropped), each new frame latched with updateTexImage and sampled.
static void measure_surface_texture_rate(JNIEnv* env) {
  using namespace venture;
  using namespace venture::gfx;
  const char* movie=std::getenv("VENTURE_MEDIA_GL_MOVIE");const char* report_path=std::getenv("VENTURE_MEDIA_GL_REPORT");
  if(!movie || !report_path)return;
  using clock_type=std::chrono::steady_clock;
  auto now_ns=[]{return std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now().time_since_epoch()).count();};
  REQUIRE(initialize_angle());auto display=angle_display();
#define EGL_CALL(type,name,...) angle_function<type>(name)(__VA_ARGS__)
#define GL_CALL(type,name,...) angle_function<type>(name)(__VA_ARGS__)
  EGLConfig config{};EGLint count=0;
  const EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
                        EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_NONE};
  REQUIRE(EGL_CALL(PFNEGLCHOOSECONFIGPROC,"eglChooseConfig",display,attrs,&config,1,&count));REQUIRE(count>0);
  const bool markers=std::getenv("VENTURE_MEDIA_TEST_BARS")!=nullptr;
  // Record a row of samples from each picture. Read them all in one call
  // outside the timed loop to avoid serializing playback on glReadPixels.
  const bool order=std::getenv("VENTURE_MEDIA_TEST_ORDER")!=nullptr;
  const int rows=markers?2048:1, columns=order?12:4;
  std::unordered_map<std::int64_t,std::uint64_t> expected;
  std::vector<std::int64_t> acquired_stamps(order?rows:0);
  const EGLint ca[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE},pa[]={EGL_WIDTH,columns,EGL_HEIGHT,rows,EGL_NONE};
  auto context=EGL_CALL(PFNEGLCREATECONTEXTPROC,"eglCreateContext",display,config,EGL_NO_CONTEXT,ca);REQUIRE(context!=EGL_NO_CONTEXT);
  gles_context_created(context);
  auto surface=EGL_CALL(PFNEGLCREATEPBUFFERSURFACEPROC,"eglCreatePbufferSurface",display,config,pa);REQUIRE(surface!=EGL_NO_SURFACE);
  REQUIRE(EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,surface,surface,context));gles_context_bound(context);
  GLuint texture=0;GL_CALL(PFNGLGENTEXTURESPROC,"glGenTextures",1,&texture);
  bind_external_texture(texture);
  GL_CALL(PFNGLTEXPARAMETERIPROC,"glTexParameteri",GL_TEXTURE_EXTERNAL_OES,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
  auto cls=env->FindClass("android/graphics/SurfaceTexture");REQUIRE(cls);
  auto object=env->NewObject(cls,env->GetMethodID(cls,"<init>","(I)V"),jint(texture));REQUIRE(object);
  auto handle=env->CallLongMethod(object,env->GetMethodID(cls,"ventureAcquireWindow","()J"));REQUIRE_FALSE(env->ExceptionCheck());
  auto window=android::pin_native_window(handle);REQUIRE(window);
  auto update=env->GetMethodID(cls,"updateTexImage","()V");
  auto shader=[&](GLenum type,const char* source) {
    auto id=GL_CALL(PFNGLCREATESHADERPROC,"glCreateShader",type);
    GL_CALL(PFNGLSHADERSOURCEPROC,"glShaderSource",id,1,&source,nullptr);GL_CALL(PFNGLCOMPILESHADERPROC,"glCompileShader",id);return id;
  };
  auto program=GL_CALL(PFNGLCREATEPROGRAMPROC,"glCreateProgram");
  GL_CALL(PFNGLATTACHSHADERPROC,"glAttachShader",program,shader(GL_VERTEX_SHADER,"#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}"));
  GL_CALL(PFNGLATTACHSHADERPROC,"glAttachShader",program,shader(GL_FRAGMENT_SHADER,R"(#version 300 es
    #extension GL_OES_EGL_image_external_essl3 : require
    precision highp float;
    uniform samplerExternalOES movie;
    out vec4 color;
    void main() {
      float x=gl_FragCoord.x;
      vec2 p=x<3.?vec2(x/3.,.8):x<4.?vec2(.5,.2):vec2((x-4.)/8.,.4);
      color=texture(movie,p);
    }
  )"));
  GL_CALL(PFNGLLINKPROGRAMPROC,"glLinkProgram",program);GL_CALL(PFNGLUSEPROGRAMPROC,"glUseProgram",program);
  GL_CALL(PFNGLVIEWPORTPROC,"glViewport",0,0,4,1);
  auto open_begin=clock_type::now();
  media::Extractor extractor;
  REQUIRE(extractor.open(test::media_input(movie))==0);
  int track=-1;
  for(std::size_t i=0;i<extractor.tracks().size();++i)if(media::video_mime(extractor.tracks()[i].mime)){track=int(i);break;}
  REQUIRE(track>=0);REQUIRE(extractor.select(track)==0);
  std::atomic<std::int64_t> start{0};
  platform::TimedWait posted;
  std::mutex post_mutex;
  bool changed=false;
  std::vector<double> publish_times;
  // Buffer trace events in memory. Synchronous per-frame logging can
  // change the very deadline misses this test is trying to measure.
  struct Event { const char* action; std::int64_t pts_ns, late_ns; double duration_ms; };
  std::vector<Event> producer_events, consumer_events;
  const char* trace=std::getenv("VENTURE_MEDIA_GL_TRACE");
  media::Codec codec;
  auto [post,extent]=media::codec_surface(window);
  auto sink=[&,post=std::move(post)](media::VideoFrame& f) {
    auto status=post(f);
    const auto late=now_ns()-(start.load()+f.time_us*1000);
    std::lock_guard lock(post_mutex);
    publish_times.push_back(late/1e6);
    if(trace)producer_events.push_back({"published",f.time_us*1000,late,0});
    changed=true;
    posted.notify();
    return status;
  };
  const auto configure_begin=clock_type::now();
  const auto open_ms=std::chrono::duration<double,std::milli>(configure_begin-open_begin).count();
  const bool late_surface=std::getenv("VENTURE_MEDIA_TEST_LATE_SURFACE")!=nullptr;
  REQUIRE(codec.configure(extractor.tracks()[track],sink,late_surface?media::Codec::Extent{}:extent)==0);
  REQUIRE(codec.start()==0);
  if(late_surface)REQUIRE(codec.surface(sink,extent)==0);
  const auto configure_ms=std::chrono::duration<double,std::milli>(clock_type::now()-configure_begin).count();
  auto timestamp=env->GetMethodID(cls,"getTimestamp","()J");REQUIRE(timestamp);
  bool sent=false,eos=false;std::uint64_t rendered=0,dropped=0,outputs=0,updates=0,gpu_frames=0,last_serial=0;
  double update_ms=0,update_max_ms=0;std::int64_t late_ns=0,late_max_ns=0;
  std::vector<double> latch_times,update_times;
  double first_output_ms=0;
  auto latch=[&] {
    {std::lock_guard lock(post_mutex);changed=false;}
    std::shared_ptr<const android::SurfaceFrame> frame;
    {std::lock_guard lock(window->lock);frame=window->frame;}
    if(!frame || frame->serial==last_serial)return;
    const auto acquired=now_ns();
    auto begin=clock_type::now();
    env->CallVoidMethod(object,update);REQUIRE_FALSE(env->ExceptionCheck());
    if(markers)GL_CALL(PFNGLVIEWPORTPROC,"glViewport",0,int(updates%rows),columns,1);
    GL_CALL(PFNGLDRAWARRAYSPROC,"glDrawArrays",GL_TRIANGLES,0,3);
    auto ms=std::chrono::duration<double,std::milli>(clock_type::now()-begin).count();
    // The producer can replace an unlatched frame between our initial
    // serial check and updateTexImage. Count only the picture GL acquired.
    const auto stamp=env->CallLongMethod(object,timestamp);REQUIRE_FALSE(env->ExceptionCheck());
    {
      std::lock_guard lock(window->lock);
      REQUIRE(window->texture_serial>last_serial);
      last_serial=window->texture_serial;
      if(frame->serial!=last_serial)frame=window->frame;
    }
    if(frame && frame->image)++gpu_frames;
    if(order)acquired_stamps[updates%rows]=stamp;
    const std::int64_t late=acquired-stamp;
    late_ns+=late;late_max_ns=std::max(late_max_ns,late);
    if(trace)consumer_events.push_back({"acquired",stamp-start.load(),late,ms});
    latch_times.push_back(late/1e6);update_times.push_back(ms);
    update_ms+=ms;update_max_ms=std::max(update_max_ms,ms);++updates;
  };
  // Wait for a frame or the next output release deadline. Polling using
  // sleep_for(1ms) can itself lose a whole display interval on Windows.
  auto latch_until=[&](std::int64_t until) {
    while(now_ns()<until) {
      latch();
      std::unique_lock lock(post_mutex);
      if(!changed)posted.wait_until(lock,until);
    }
    latch();
  };
  auto deadline=clock_type::now()+std::chrono::seconds(180);
  auto begin=clock_type::now();auto cpu_begin=test::cpu_ms();auto cycles=test::cpu_cycles();
  while(!eos && clock_type::now()<deadline) {
    latch();
    if(!sent && codec.input(0)==0) {
      auto& packet=extractor.sample();
      if(packet.track>=0) {
        auto buffer=codec.input_buffer(0);REQUIRE(packet.bytes.size()<=buffer.size());
        std::copy(packet.bytes.begin(),packet.bytes.end(),buffer.begin());
        REQUIRE(codec.queue(0,0,packet.bytes.size(),packet.time_us,0)==0);extractor.advance();
      } else {REQUIRE(codec.queue(0,0,0,0,4)==0);sent=true;}
    }
    media::Codec::Info info;auto index=codec.output(&info,1000);
    if(index==-1 || index==-2)continue;REQUIRE(index>=0);
    eos=info.flags&4;if(eos){codec.release(index,false);break;}
    ++outputs;
    if(!start) {
      first_output_ms=std::chrono::duration<double,std::milli>(clock_type::now()-begin).count();
      start=now_ns()-info.time*1000;
    }
    auto due=start+info.time*1000;
    if(trace)consumer_events.push_back({"decoded",info.time*1000,now_ns()-due,0});
    if(now_ns()>due+30000000){++dropped;REQUIRE(codec.release(index,false)==0);continue;}
    latch_until(due-50000000);
    if(trace)consumer_events.push_back({"released",info.time*1000,now_ns()-due,0});
    if(order)expected.emplace(due,outputs-1);
    ++rendered;REQUIRE(codec.release(index,true,due)==0);
  }
  latch_until(now_ns()+200000000);
  GL_CALL(PFNGLFINISHPROC,"glFinish");
  auto elapsed=std::chrono::duration<double>(clock_type::now()-begin).count();
  auto cpu=(test::cpu_ms()-cpu_begin)/1000;cycles=test::cpu_cycles()-cycles;
  std::array<int,9> bars{};
  if(markers) {
    // Sample the actual external texture after the timed loop, including
    // its shared-memory import and YUV matrix. See tools/media_samples.py.
    const int count=int(std::min<std::uint64_t>(rows,updates));
    const int stride=columns*4;
    std::vector<std::uint8_t> pixels(std::size_t(count)*stride);
    GL_CALL(PFNGLREADPIXELSPROC,"glReadPixels",0,0,columns,count,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
    CHECK(GL_CALL(PFNGLGETERRORPROC,"glGetError")==GL_NO_ERROR);
    bool light=false,dark=false;
    for(int y=0;y<count;++y) {
      const auto* rgb=pixels.data()+y*stride;
      if(order) {
        // Timestamps alone cannot catch a stale EGLImage or reusing a
        // decoder slot while the previous picture is still being sampled.
        const auto it=expected.find(acquired_stamps[y]);
        REQUIRE(it!=expected.end());
        unsigned number=0;
        for(int bit=0;bit<8;++bit)number|=unsigned(rgb[16+bit*4]>127)<<bit;
        if(number!=(it->second&255))
          FAIL_CHECK("SurfaceTexture row ",y," displayed frame byte ",number," for output ",it->second);
      }
      light|=rgb[12]>200;
      dark|=rgb[12]<55;
      for(int x=0;x<3;++x)for(int c=0;c<3;++c) {
        const int value=rgb[4*x+c];
        bars[3*x+c]+=value;
        // A full-range BT.709 container tag on the limited-range test
        // pattern puts the green patch near 200. Allow codec rounding.
        if(x==c?value<190:value>=55) {
          FAIL("Unexpected SurfaceTexture color at sample row ",y,", pixel ",x,", channel ",c,": ",value);
        }
      }
    }
    // Average the static patches over the acquired pictures to suppress
    // film grain. Keep the per-picture primary and order checks above.
    if(count)for(auto& value:bars)value=(value+count/2)/count;
    if(std::getenv("VENTURE_MEDIA_TEST_MOTION"))CHECK((light && dark));
  }
  codec.release();
  if(trace) {
    std::ofstream events(trace);
    REQUIRE(events.good());
    events<<"action,pts_ns,late_ns,duration_ms\n";
    for(auto list:{&producer_events,&consumer_events})for(const auto& e:*list)
      events<<e.action<<','<<e.pts_ns<<','<<e.late_ns<<','<<e.duration_ms<<'\n';
  }
  auto percentile=[](std::vector<double>& times) {
    if(times.empty())return 0.;
    auto p=times.begin()+std::ptrdiff_t((times.size()-1)*95/100);
    std::nth_element(times.begin(),p,times.end());
    return *p;
  };
  std::ofstream report(report_path,std::ios::app);
  REQUIRE(report.good());
  report<<"{\"phase\":\"surface_texture\",\"outputs\":"<<outputs<<",\"rendered\":"<<rendered<<",\"dropped\":"<<dropped
    <<",\"updates\":"<<updates<<",\"gpu_frames\":"<<gpu_frames<<",\"seconds\":"<<elapsed<<",\"cpu_seconds\":"<<cpu
    <<",\"cpu_cycles\":"<<cycles<<",\"cpus\":"<<platform::usable_cpu_count()
    <<",\"peak_resident_kib\":"<<test::peak_resident_kib()
    <<",\"open_ms\":"<<open_ms<<",\"configure_ms\":"<<configure_ms
    <<",\"first_output_ms\":"<<first_output_ms<<",\"startup_ms\":"<<(open_ms+configure_ms+first_output_ms)
    <<",\"update_avg_ms\":"<<(updates?update_ms/updates:0)<<",\"update_max_ms\":"<<update_max_ms
    <<",\"published\":"<<publish_times.size()<<",\"publish_late_p95_ms\":"<<percentile(publish_times)
    <<",\"publish_late_max_ms\":"<<(publish_times.empty()?0:*std::max_element(publish_times.begin(),publish_times.end()))
    <<",\"update_p95_ms\":"<<percentile(update_times)<<",\"latch_late_p95_ms\":"<<percentile(latch_times)
    <<",\"latch_late_avg_ms\":"<<(updates?late_ns/1e6/updates:0)<<",\"latch_late_max_ms\":"<<late_max_ns/1e6;
  if(markers && updates) {
    report<<",\"bars_rgb\":[";
    for(std::size_t i=0;i<bars.size();++i)report<<(i?",":"")<<bars[i];
    report<<"]";
  }
  report<<",\"eos\":"<<eos<<"}\n";
  CHECK(eos);CHECK(updates>0);
  if(const char* count=std::getenv("VENTURE_MEDIA_EXPECT_FRAMES"))CHECK(outputs==std::strtoull(count,nullptr,10));
  env->CallVoidMethod(object,env->GetMethodID(cls,"release","()V"));android::release(window.get());
  env->DeleteLocalRef(object);env->DeleteLocalRef(cls);
  GL_CALL(PFNGLDELETEPROGRAMPROC,"glDeleteProgram",program);GL_CALL(PFNGLDELETETEXTURESPROC,"glDeleteTextures",1,&texture);external_textures_deleted(1,&texture);
  EGL_CALL(PFNEGLMAKECURRENTPROC,"eglMakeCurrent",display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);gles_context_bound(EGL_NO_CONTEXT);
  EGL_CALL(PFNEGLDESTROYSURFACEPROC,"eglDestroySurface",display,surface);EGL_CALL(PFNEGLDESTROYCONTEXTPROC,"eglDestroyContext",display,context);gles_context_destroyed(context);
#undef EGL_CALL
#undef GL_CALL
}

TEST_CASE("MediaPlayer JNI and Looper prepare start seek loop release callbacks") {
  using namespace venture;
  REQUIRE(test::android_has_symbol("libmediandk.so","AMediaExtractor_getSampleFlags"));
  REQUIRE(audio::Backend::get().use_null_device());
  // Give the file URI test a read-only mount, like an app's own APK.
  process_config().package="org.venture.media.test";
  process_config().apk=VENTURE_MEDIA_FIXTURE;
  java::register_framework_natives();java::install_runtime_framework_bridges();
  std::string error;
  // Allows replaying an earlier framework class against the same native test
  // binary for a controlled Java concurrency regression.
  const char* framework=std::getenv("VENTURE_MEDIA_TEST_FRAMEWORK_JAR");
  if(!framework)framework=VENTURE_TEST_FRAMEWORK_JAR;
  REQUIRE(java::start_jvm({VENTURE_TEST_JAVA_HOME,
    {framework,VENTURE_MEDIA_JAVA_CLASSES},{"-Xcheck:jni","-Xverify:all"}},&error));
  auto env=java::host_env();REQUIRE(env);
  auto cls=env->FindClass("MediaFlow");REQUIRE(cls);
  auto method=env->GetStaticMethodID(cls,"run","(Ljava/lang/String;)Ljava/lang/String;");REQUIRE(method);
  auto path=env->NewStringUTF(VENTURE_MEDIA_FIXTURE);REQUIRE(path);
  auto failure=static_cast<jstring>(env->CallStaticObjectMethod(cls,method,path));
  if(env->ExceptionCheck())env->ExceptionDescribe();
  REQUIRE_FALSE(env->ExceptionCheck());
  if(failure){auto text=env->GetStringUTFChars(failure,nullptr);INFO(std::string(text));CHECK(failure==nullptr);env->ReleaseStringUTFChars(failure,text);}
  else CHECK(failure==nullptr);

  std::ifstream input(VENTURE_VIDEO_FIXTURE,std::ios::binary);
  auto bytes=std::make_shared<std::vector<char>>(std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>());
  media::Extractor extractor;
  REQUIRE(extractor.open({static_cast<std::int64_t>(bytes->size()),[bytes](void* out,std::uint64_t size,std::int64_t offset)->std::int64_t {
    if(offset<0 || std::uint64_t(offset)>bytes->size())return -1;
    size=std::min<std::uint64_t>(size,bytes->size()-offset);std::memcpy(out,bytes->data()+offset,size);return size;
  }})==0);
  REQUIRE(extractor.select(0)==0);std::vector<media::Sample> samples;
  do{samples.push_back(extractor.sample());}while(extractor.advance());
  auto byte_array=[&](const std::vector<std::byte>& bytes) {auto array=env->NewByteArray(bytes.size());env->SetByteArrayRegion(array,0,bytes.size(),reinterpret_cast<const jbyte*>(bytes.data()));return array;};
  auto config=byte_array(extractor.tracks()[0].config);auto array_type=env->FindClass("[B");REQUIRE(array_type);
  auto packets=env->NewObjectArray(samples.size(),array_type,nullptr);auto times=env->NewLongArray(samples.size());
  std::vector<jlong> timestamps;
  for(std::size_t i=0;i<samples.size();++i){auto packet=byte_array(samples[i].bytes);env->SetObjectArrayElement(packets,i,packet);env->DeleteLocalRef(packet);timestamps.push_back(samples[i].time_us);}
  env->SetLongArrayRegion(times,0,timestamps.size(),timestamps.data());
  method=env->GetStaticMethodID(cls,"codec","([B[[B[J)Ljava/lang/String;");REQUIRE(method);
  failure=static_cast<jstring>(env->CallStaticObjectMethod(cls,method,config,packets,times));
  if(env->ExceptionCheck())env->ExceptionDescribe();REQUIRE_FALSE(env->ExceptionCheck());
  if(failure){auto text=env->GetStringUTFChars(failure,nullptr);INFO(std::string(text));CHECK(failure==nullptr);env->ReleaseStringUTFChars(failure,text);}
  for(const char* name:{"asyncCodec","image","planar"}) {
    CAPTURE(name);
    method=env->GetStaticMethodID(cls,name,"([B[[B[J)Ljava/lang/String;");REQUIRE(method);
    failure=static_cast<jstring>(env->CallStaticObjectMethod(cls,method,config,packets,times));
    if(env->ExceptionCheck())env->ExceptionDescribe();REQUIRE_FALSE(env->ExceptionCheck());
    if(failure){auto text=env->GetStringUTFChars(failure,nullptr);INFO(std::string(text));CHECK(failure==nullptr);env->ReleaseStringUTFChars(failure,text);}
  }
  // PRIVATE images live in GPU buffers; this stands in for the Vulkan HLE's allocator.
  struct TestPayload : android::GpuPayload { mutable std::size_t writes=0; };
  android::set_gpu_allocator({[](const android::HardwareBufferDesc&){return true;},
    [](const android::HardwareBufferDesc&)->std::shared_ptr<const android::GpuPayload>{return std::make_shared<TestPayload>();},
    [](const android::GpuPayload& p,std::span<const std::uint8_t> rgba){static_cast<const TestPayload&>(p).writes++;return !rgba.empty();}});
  method=env->GetStaticMethodID(cls,"imageReader","([B[[B[JI)Ljava/lang/String;");REQUIRE(method);
  for(jint format:{1,0x22}) {  // RGBA_8888, PRIVATE
    CAPTURE(format);
    failure=static_cast<jstring>(env->CallStaticObjectMethod(cls,method,config,packets,times,format));
    if(env->ExceptionCheck())env->ExceptionDescribe();REQUIRE_FALSE(env->ExceptionCheck());
    if(failure){auto text=env->GetStringUTFChars(failure,nullptr);INFO(std::string(text));CHECK(failure==nullptr);env->ReleaseStringUTFChars(failure,text);}
  }
  android::set_gpu_allocator({});
  env->DeleteLocalRef(config);env->DeleteLocalRef(packets);env->DeleteLocalRef(times);env->DeleteLocalRef(array_type);
  method=env->GetStaticMethodID(cls,"video","(Ljava/lang/String;)Ljava/lang/String;");REQUIRE(method);
  auto video=env->NewStringUTF(VENTURE_VIDEO_FIXTURE);REQUIRE(video);
  failure=static_cast<jstring>(env->CallStaticObjectMethod(cls,method,video));
  if(env->ExceptionCheck())env->ExceptionDescribe();REQUIRE_FALSE(env->ExceptionCheck());
  if(failure){auto text=env->GetStringUTFChars(failure,nullptr);INFO(std::string(text));CHECK(failure==nullptr);env->ReleaseStringUTFChars(failure,text);}
  env->DeleteLocalRef(video);
  env->DeleteLocalRef(path);env->DeleteLocalRef(cls);
  check_surface_texture_gl(env);
  measure_surface_texture_rate(env);
  java::shutdown_media_players();CHECK(java::stop_jvm(&error));
}
