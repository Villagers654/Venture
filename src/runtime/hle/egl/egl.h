#pragma once
#include <cstdint>

#include "gfx/angle.h"
namespace venture::hle { class CallContext; }
namespace venture::gfx {
// Admit an audited forward only when the lifecycle lock is immediately available.
bool try_egl_dispatch(hle::CallContext& ctx);
// Host Java EGL uses the same resource lifecycle and capability filtering as
// guest native EGL. These handles stay on the host side of JNI, even for A32.
struct EglHostApi {
  PFNEGLGETDISPLAYPROC get_display;
  PFNEGLINITIALIZEPROC initialize;
  PFNEGLCHOOSECONFIGPROC choose_config;
  PFNEGLCREATEPBUFFERSURFACEPROC create_pbuffer;
  PFNEGLCREATECONTEXTPROC create_context;
  PFNEGLMAKECURRENTPROC make_current;
  PFNEGLDESTROYSURFACEPROC destroy_surface;
  PFNEGLDESTROYCONTEXTPROC destroy_context;
  PFNEGLTERMINATEPROC terminate;
  PFNEGLGETERRORPROC get_error;
  PFNEGLGETCURRENTDISPLAYPROC get_current_display;
  PFNEGLGETCURRENTCONTEXTPROC get_current_context;
  PFNEGLGETCURRENTSURFACEPROC get_current_surface;
  PFNEGLQUERYCONTEXTPROC query_context;
  PFNEGLQUERYSTRINGPROC query_string;
  // Java's window surfaces and the rest of EGL 1.4 (android.opengl.EGL14,
  // javax.microedition.khronos.egl.EGL10). A window is a Surface's native
  // window, as ANativeWindow_fromSurface gives it.
  PFNEGLGETCONFIGSPROC get_configs;
  PFNEGLGETCONFIGATTRIBPROC get_config_attrib;
  EGLSurface (*create_window)(EGLDisplay, EGLConfig, std::uint64_t window, const EGLint*);
  PFNEGLSWAPBUFFERSPROC swap_buffers;
  PFNEGLSWAPINTERVALPROC swap_interval;
  PFNEGLQUERYSURFACEPROC query_surface;
  PFNEGLSURFACEATTRIBPROC surface_attrib;
  PFNEGLRELEASETHREADPROC release_thread;
  PFNEGLBINDAPIPROC bind_api;
  PFNEGLWAITGLPROC wait_gl;
  PFNEGLWAITNATIVEPROC wait_native;
  PFNEGLPRESENTATIONTIMEANDROIDPROC presentation_time;
};
const EglHostApi& egl_host_api();
const GLubyte* gles_host_string(GLenum name);
const GLubyte* gles_host_string_i(GLenum name, GLuint index);
GLint gles_host_extension_count();
GLenum gles_host_error();
// Context lifecycle hooks keep extension strings and callback userdata alive
// through EGL's deferred destruction of contexts current on other threads.
void gles_context_created(EGLContext context,
                          EGLContext share = EGL_NO_CONTEXT,
                          bool no_error = false);
void gles_context_destroyed(EGLContext context);
void gles_context_bound(EGLContext context);
std::uint64_t egl_frame_count();
}  // namespace venture::gfx
