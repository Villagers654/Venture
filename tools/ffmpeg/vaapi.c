// SPDX-License-Identifier: LGPL-2.1-or-later
// Linked privately into the Linux FFmpeg DSOs. Use the distribution's
// libva dispatcher and its DRM drivers when present. On systems without
// them, opening a VA display fails normally and the same libavcodec can
// still decode in software, with Vulkan Video or with NVDEC.
#include <dlfcn.h>
#include <pthread.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <xf86drm.h>

static void *va, *va_drm, *drm;
static pthread_once_t libraries = PTHREAD_ONCE_INIT;

static void load_libraries(void) {
    drm = dlopen("libdrm.so.2", RTLD_NOW | RTLD_LOCAL);
    va = dlopen("libva.so.2", RTLD_NOW | RTLD_LOCAL);
    if (va && drm) va_drm = dlopen("libva-drm.so.2", RTLD_NOW | RTLD_LOCAL);
}

// Keep the handles alive for the lifetime of the process. Check every
// declaration against the public headers and look up each entry only once.
// Compile with -fvisibility=hidden so these names never interpose on a driver.
#define FORWARD(lib, result, name, params, args, unavailable)               \
    static __typeof__(&name) real_##name;                                   \
    static void resolve_##name(void) {                                     \
        pthread_once(&libraries, load_libraries);                          \
        if (lib) real_##name = (__typeof__(&name))dlsym(lib, #name);       \
    }                                                                       \
    result name params {                                                    \
        static pthread_once_t once = PTHREAD_ONCE_INIT;                    \
        pthread_once(&once, resolve_##name);                               \
        if (real_##name) return real_##name args;                           \
        return unavailable;                                                 \
    }

FORWARD(drm, drmVersionPtr, drmGetVersion, (int fd), (fd), NULL)
FORWARD(drm, void, drmFreeVersion, (drmVersionPtr version), (version), (void)0)
FORWARD(drm, int, drmGetDevice, (int fd, drmDevicePtr *dev), (fd, dev), -1)
FORWARD(drm, void, drmFreeDevice, (drmDevicePtr *dev), (dev), (void)0)
FORWARD(drm, int, drmGetNodeTypeFromFd, (int fd), (fd), -1)
FORWARD(drm, char *, drmGetRenderDeviceNameFromFd, (int fd), (fd), NULL)
FORWARD(va_drm, VADisplay, vaGetDisplayDRM, (int fd), (fd), NULL)

#define VA(name, params, args) FORWARD(va, VAStatus, name, params, args, VA_STATUS_ERROR_UNIMPLEMENTED)
VA(vaAcquireBufferHandle, (VADisplay dpy, VABufferID buf_id, VABufferInfo *buf_info), (dpy, buf_id, buf_info))
VA(vaBeginPicture,
    (VADisplay dpy, VAContextID context, VASurfaceID render_target),
    (dpy, context, render_target))
VA(vaCreateBuffer,
    (VADisplay dpy, VAContextID context, VABufferType type, unsigned int size, unsigned int num_elements, void
     *data, VABufferID *buf_id),
    (dpy, context, type, size, num_elements, data, buf_id))
VA(vaCreateConfig,
    (VADisplay dpy, VAProfile profile, VAEntrypoint entrypoint, VAConfigAttrib *attrib_list, int num_attribs,
     VAConfigID *config_id),
    (dpy, profile, entrypoint, attrib_list, num_attribs, config_id))
VA(vaCreateContext,
    (VADisplay dpy, VAConfigID config_id, int picture_width, int picture_height, int flag, VASurfaceID
     *render_targets, int num_render_targets, VAContextID *context),
    (dpy, config_id, picture_width, picture_height, flag, render_targets, num_render_targets, context))
VA(vaCreateImage,
    (VADisplay dpy, VAImageFormat *format, int width, int height, VAImage *image),
    (dpy, format, width, height, image))
VA(vaCreateSurfaces,
    (VADisplay dpy, unsigned int format, unsigned int width, unsigned int height, VASurfaceID *surfaces,
     unsigned int num_surfaces, VASurfaceAttrib *attrib_list, unsigned int num_attribs),
    (dpy, format, width, height, surfaces, num_surfaces, attrib_list, num_attribs))
VA(vaDeriveImage, (VADisplay dpy, VASurfaceID surface, VAImage *image), (dpy, surface, image))
VA(vaDestroyBuffer, (VADisplay dpy, VABufferID buffer_id), (dpy, buffer_id))
VA(vaDestroyConfig, (VADisplay dpy, VAConfigID config_id), (dpy, config_id))
VA(vaDestroyContext, (VADisplay dpy, VAContextID context), (dpy, context))
VA(vaDestroyImage, (VADisplay dpy, VAImageID image), (dpy, image))
VA(vaDestroySurfaces, (VADisplay dpy, VASurfaceID *surfaces, int num_surfaces), (dpy, surfaces, num_surfaces))
VA(vaEndPicture, (VADisplay dpy, VAContextID context), (dpy, context))
FORWARD(va, const char *, vaErrorStr, (VAStatus error_status), (error_status), "VA-API unavailable")
VA(vaExportSurfaceHandle,
    (VADisplay dpy, VASurfaceID surface_id, uint32_t mem_type, uint32_t flags, void *descriptor),
    (dpy, surface_id, mem_type, flags, descriptor))
VA(vaGetDisplayAttributes,
    (VADisplay dpy, VADisplayAttribute *attr_list, int num_attributes),
    (dpy, attr_list, num_attributes))
VA(vaGetImage,
    (VADisplay dpy, VASurfaceID surface, int x, int y, unsigned int width, unsigned int height, VAImageID
     image),
    (dpy, surface, x, y, width, height, image))
VA(vaInitialize, (VADisplay dpy, int *major_version, int *minor_version), (dpy, major_version, minor_version))
VA(vaMapBuffer, (VADisplay dpy, VABufferID buf_id, void **pbuf), (dpy, buf_id, pbuf))
FORWARD(va, int, vaMaxNumImageFormats, (VADisplay dpy), (dpy), 0)
FORWARD(va, int, vaMaxNumProfiles, (VADisplay dpy), (dpy), 0)
VA(vaPutImage,
    (VADisplay dpy, VASurfaceID surface, VAImageID image, int src_x, int src_y, unsigned int src_width,
     unsigned int src_height, int dest_x, int dest_y, unsigned int dest_width, unsigned int dest_height),
    (dpy, surface, image, src_x, src_y, src_width, src_height, dest_x, dest_y, dest_width, dest_height))
VA(vaQueryConfigProfiles,
    (VADisplay dpy, VAProfile *profile_list, int *num_profiles),
    (dpy, profile_list, num_profiles))
VA(vaQueryImageFormats,
    (VADisplay dpy, VAImageFormat *format_list, int *num_formats),
    (dpy, format_list, num_formats))
VA(vaQuerySurfaceAttributes,
    (VADisplay dpy, VAConfigID config, VASurfaceAttrib *attrib_list, unsigned int *num_attribs),
    (dpy, config, attrib_list, num_attribs))
FORWARD(va, const char *, vaQueryVendorString, (VADisplay dpy), (dpy), "VA-API unavailable")
VA(vaReleaseBufferHandle, (VADisplay dpy, VABufferID buf_id), (dpy, buf_id))
VA(vaRenderPicture,
    (VADisplay dpy, VAContextID context, VABufferID *buffers, int num_buffers),
    (dpy, context, buffers, num_buffers))
VA(vaSetDriverName, (VADisplay dpy, char *driver_name), (dpy, driver_name))
FORWARD(va, VAMessageCallback, vaSetErrorCallback,
    (VADisplay dpy, VAMessageCallback callback, void *user_context),
    (dpy, callback, user_context), NULL)
FORWARD(va, VAMessageCallback, vaSetInfoCallback,
    (VADisplay dpy, VAMessageCallback callback, void *user_context),
    (dpy, callback, user_context), NULL)
VA(vaSyncSurface, (VADisplay dpy, VASurfaceID render_target), (dpy, render_target))
VA(vaTerminate, (VADisplay dpy), (dpy))
VA(vaUnmapBuffer, (VADisplay dpy, VABufferID buf_id), (dpy, buf_id))
