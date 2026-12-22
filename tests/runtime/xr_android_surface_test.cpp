#include "../mock_openxr_runtime/control.h"
#include "android/native_window.h"
#include "gfx/gpu_device.h"
#include "gfx/shared_texture.h"
#include "hle/egl/egl.h"
#include "shared_image_test_support.h"
#include "hle/openxr/state.h"
#include "java/jvm.h"
#include "java/natives/framework_natives.h"
#include "java/natives/runtime_bridge.h"
#include "xr_images_fixture.h"
#include "media/codec_surface.h"
#include <jni.h>
#include <numbers>
#include <set>
#include <atomic>
#include <future>
#include <doctest/doctest.h>


TEST_CASE("XR Android Surface consumes real producer pixels and owns JNI lifetime") {
  using namespace venture;
  namespace xg = hle::openxr::guest;
  java::install_runtime_framework_bridges();
  java::register_framework_natives();
  std::string error;
  REQUIRE(java::start_jvm({VENTURE_TEST_JAVA_HOME, {VENTURE_TEST_FRAMEWORK_JAR},
      {"-Xcheck:jni", "-Xverify:all"}}, &error));
  auto* env = java::host_env();
  const char* extensions[]{"XR_KHR_vulkan_enable2", "XR_KHR_android_surface_swapchain", "XR_FB_composition_layer_image_layout",
                           "XR_KHR_composition_layer_equirect2"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = std::size(extensions);
  ci.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  auto& gpu = gfx::gpu_device();
  gfx::GpuDevice producer_gpu;
  producer_gpu.instance = gpu.instance;
  producer_gpu.physical_device = gpu.physical_device;
  producer_gpu.get_instance_proc_addr = gpu.get_instance_proc_addr;
  producer_gpu.queue_family = gpu.queue_family;
  float priority = 1;
  VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue_info.queueFamilyIndex = gpu.queue_family;
  queue_info.queueCount = 1;
  queue_info.pQueuePriorities = &priority;
  VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  device_info.queueCreateInfoCount = 1;
  device_info.pQueueCreateInfos = &queue_info;
  // Guest devices enable the shared-image import extension where available.
  const bool shared_images = gfx::host_gpu() && test::device_extension(gpu, gfx::shared_image_extension);
  const char* import_extension = gfx::shared_image_extension;
  if (shared_images) {
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = &import_extension;
  }
  auto create_device = reinterpret_cast<PFN_vkCreateDevice>(gpu.get_instance_proc_addr(gpu.instance, "vkCreateDevice"));
  REQUIRE(create_device(gpu.physical_device, &device_info, nullptr, &producer_gpu.device) == VK_SUCCESS);
  auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gpu.get_instance_proc_addr(gpu.instance, "vkGetDeviceQueue"));
  get_queue(producer_gpu.device, gpu.queue_family, 0, &producer_gpu.queue);
  gfx::note_shared_image_device(producer_gpu.device, shared_images);
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  binding.instance = gpu.instance;
  binding.physicalDevice = gpu.physical_device;
  binding.device = producer_gpu.device;
  binding.queueFamilyIndex = gpu.queue_family;
  binding.queueIndex = 0;
  XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding};
  si.systemId = xr::host_xr().system;
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
  while (xg::xrPollEvent(instance, &event) == XR_SUCCESS)
    event = {XR_TYPE_EVENT_DATA_BUFFER};
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
  begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo reference{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  reference.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  reference.poseInReferenceSpace.orientation.w = 1;
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &reference, &space) == XR_SUCCESS);
  XrSwapchainCreateInfo sc{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  sc.width = 4; sc.height = 2;
  XrSwapchain chain{};
  void* surface{};
  sc.format = VK_FORMAT_R8G8B8A8_UNORM;
  CHECK(xg::xrCreateSwapchainAndroidSurfaceKHR(session, &sc, &chain, &surface) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(chain == XR_NULL_HANDLE);
  CHECK(surface == nullptr);
  sc.format = 0;
  sc.createFlags = XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT;
  CHECK(xg::xrCreateSwapchainAndroidSurfaceKHR(session, &sc, &chain, &surface) == XR_ERROR_FEATURE_UNSUPPORTED);
  sc.createFlags = 0;
  REQUIRE(xg::xrCreateSwapchainAndroidSurfaceKHR(session, &sc, &chain, &surface) == XR_SUCCESS);
  CHECK(hle::openxr::state().swapchains.at(chain).info.format == VK_FORMAT_R8G8B8A8_SRGB);
  REQUIRE(surface);
  CHECK(env->GetObjectRefType(static_cast<jobject>(surface)) == JNILocalRefType);
  auto cls = env->GetObjectClass(static_cast<jobject>(surface));
  REQUIRE(cls);
  auto valid = env->GetMethodID(cls, "isValid", "()Z");
  auto native = env->GetMethodID(cls, "ventureNativeWindow", "()J");
  REQUIRE(valid); REQUIRE(native);
  CHECK(env->CallBooleanMethod(static_cast<jobject>(surface), valid));
  REQUIRE_FALSE(env->ExceptionCheck());
  auto address = env->CallLongMethod(static_cast<jobject>(surface), native);
  REQUIRE_FALSE(env->ExceptionCheck());
  auto window = android::pin_native_window(address);
  REQUIRE(window);
  CHECK(window->width == 4);
  CHECK(window->height == 2);
  CHECK(window->fixed_consumer_extent);
  // Padded layoutlib rows omit the padding after the last row. Reuse
  // storage only after every outstanding compositor read has ended.
  std::vector<std::uint8_t> padded(36, 20);
  padded[20] = 51;
  REQUIRE(android::publish_window_rgba(window.get(), padded, 4, 2, false, 1, 20) == 0);
  auto held = window->frame;
  REQUIRE(held->rgba.size() == 32);
  CHECK(held->rgba[16] == 51);
  for (int i = 0; i < 5; ++i) {
    padded[20] = std::uint8_t(i);
    REQUIRE(android::publish_window_rgba(window.get(), padded, 4, 2, true, i, 20) == 0);
    CHECK(window->frame->rgba[0] == i);
  }
  CHECK(held->rgba[16] == 51);
  CHECK(android::publish_window_rgba(window.get(), padded, 4, 2, false, 0, 21) < 0);
  auto* previous_storage = window->frame->rgba.data();
  std::vector<std::uint8_t> owned_pixels(32, 72);
  auto* original_storage = owned_pixels.data();
  REQUIRE(android::publish_window_rgba(window.get(), std::move(owned_pixels), 4, 2, 6) == 0);
  CHECK(window->frame->rgba.data() == original_storage);
  owned_pixels.assign(32, 73);
  REQUIRE(android::publish_window_rgba(window.get(), std::move(owned_pixels), 4, 2, 7) == 0);
  CHECK(owned_pixels.data() == previous_storage);
  CHECK(window->frame->rgba[0] == 73);
  CHECK(held->rgba[16] == 51);
  window->frame.reset();
  std::uint32_t count = 17, index{};
  CHECK(xg::xrEnumerateSwapchainImages(chain, 0, &count, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_ERROR_VALIDATION_FAILURE);
  XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
  CHECK(xg::xrWaitSwapchainImage(chain, &wait) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  android::WindowBuffer pixels{};
  REQUIRE(android::lock_window(window.get(), &pixels, nullptr) == 0);
  auto* bytes = g2h<std::uint8_t>(pixels.bits);
  for (int i = 0; i < 8; ++i) {
    bytes[i*4] = 63; bytes[i*4+1] = 127; bytes[i*4+2] = 191; bytes[i*4+3] = 255;
  }
  REQUIRE(android::unlock_window(window.get()) == 0);
  // As CitraVR on a Quest: a Surface chain shows upright with VERTICAL_FLIP.
  XrCompositionLayerImageLayoutFB flip{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
  flip.flags = XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD, &flip};
  quad.space = space;
  quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
  quad.subImage = {chain, {{0, 1}, {4, 1}}, 0};
  quad.pose.orientation.w = 1;
  quad.pose.position.z = -1;
  quad.size = {1, .5f};
  auto* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
  XrFrameState frame{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
  end.displayTime = frame.predictedDisplayTime;
  end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  end.layerCount = 1; end.layers = &layer;
  // A private XR queue must progress while an unrelated ANGLE queue is busy.
  // The bounded guard also makes this regression fail rather than deadlock.
  std::promise<void> host_busy;
  std::promise<void> release_host;
  auto released = release_host.get_future();
  std::atomic<bool> guard_expired{false};
  auto guard = std::async(std::launch::async, [&] {
    std::lock_guard lock(gpu.queue_lock);
    host_busy.set_value();
    guard_expired = released.wait_for(std::chrono::seconds(30)) != std::future_status::ready;
  });
  host_busy.get_future().wait();
  const auto submitted = xg::xrEndFrame(session, &end);
  const bool independent = !guard_expired.load();
  release_host.set_value();
  guard.get();
  INFO("xrEndFrame result=", submitted, " queue guard expired=", guard_expired.load());
  REQUIRE(submitted == XR_SUCCESS);
  CHECK(independent); // Submission completed while the unrelated queue stayed locked.
  // With VERTICAL_FLIP, rects reach the host as submitted and rows as written.
  XrSwapchainSubImage host{};
  CHECK(ventureMockXrLastSubImages(&host, 1) == 1);
  CHECK(host.imageRect.offset.y == 1);
  CHECK(host.imageRect.extent.height == 1);
  // Verify the actual host image chosen by the runtime at lazy publication.
  {
    test::XrImageFixture reader(producer_gpu);
    reader.last_destination = hle::openxr::state().swapchains.at(chain).host_images.at(hle::openxr::state().swapchains.at(chain).host_index).image;
    const std::array<std::uint8_t, 4> expected{63, 127, 191, 255};
    CHECK(reader.read_pixel() == expected);
  }
  // Movie buffers can resize independently of the XR consumer. Verify a
  // nonuniform corner after each change, including cached sampling offsets.
  for(auto shape:{std::array<int,3>{8,4,0},std::array<int,3>{3,6,2}}) {
    auto [width,height,image_index]=shape;
    std::vector<std::uint8_t> rgba(width*height*4);
    for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
      auto* pixel=rgba.data()+(y*width+x)*4;pixel[0]=x*17;pixel[1]=y*31;pixel[2]=77;pixel[3]=255;
    }
    REQUIRE(android::publish_window_rgba(window.get(),rgba,width,height)==0);
    REQUIRE(xg::xrWaitFrame(session,nullptr,&frame)==XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session,nullptr)==XR_SUCCESS);end.displayTime=frame.predictedDisplayTime;
    REQUIRE(xg::xrEndFrame(session,&end)==XR_SUCCESS);
    test::XrImageFixture reader(producer_gpu);
    reader.last_destination=hle::openxr::state().swapchains.at(chain).host_images.at(hle::openxr::state().swapchains.at(chain).host_index).image;
    const std::array<std::uint8_t,4> expected{std::uint8_t((3*width/4)*17),std::uint8_t((height/2)*31),77,255};
    CHECK(reader.read_pixel(3,1)==expected);
  }
  // Without it, a Quest samples the buffer bottom row first: the rows reverse
  // and the rect is mirrored to name the same pixels.
  {
    quad.next = nullptr;
    REQUIRE(xg::xrWaitFrame(session,nullptr,&frame)==XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session,nullptr)==XR_SUCCESS);end.displayTime=frame.predictedDisplayTime;
    REQUIRE(xg::xrEndFrame(session,&end)==XR_SUCCESS);
    XrSwapchainSubImage unflipped{};
    CHECK(ventureMockXrLastSubImages(&unflipped, 1) == 1);
    CHECK(unflipped.imageRect.offset.y == 0);
    test::XrImageFixture reader(producer_gpu);
    reader.last_destination=hle::openxr::state().swapchains.at(chain).host_images.at(hle::openxr::state().swapchains.at(chain).host_index).image;
    // The last buffer was 3x6: host row 1 is the copy's row 0, source row 0.
    const std::array<std::uint8_t,4> expected{std::uint8_t((3*3/4)*17),0,77,255};
    CHECK(reader.read_pixel(3,1)==expected);
    quad.next = &flip;
  }
  // Arkham Shadow on SteamVR: a decoder posts a top-down 180-degree
  // panorama. Read the projected image above and below the horizon.
  {
    auto& extensions = xr::host_xr().enabled_extensions;
    struct Restore {
      std::set<std::string>& extensions;
      std::set<std::string>::node_type node;
      ~Restore() { extensions.insert(std::move(node)); }
    } restore{extensions, extensions.extract("XR_KHR_composition_layer_equirect2")};
    media::VideoFrame movie;
    movie.width = 4;
    movie.height = 2;
    movie.rgba.resize(32, 255);
    for (int x = 0; x < 4; ++x) movie.rgba[16 + 4 * x + 1] = 0;
    REQUIRE(media::codec_surface(window).first(movie) == 0);
    XrCompositionLayerEquirect2KHR sphere{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR, &flip};
    sphere.space = space;
    sphere.subImage = {chain, {{0, 0}, {4, 2}}, 0};
    sphere.pose.orientation.w = 1;
    sphere.centralHorizontalAngle = std::numbers::pi_v<float>;
    sphere.upperVerticalAngle = sphere.centralHorizontalAngle / 2;
    sphere.lowerVerticalAngle = -sphere.upperVerticalAngle;
    layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&sphere);
    test::XrImageFixture reader(producer_gpu);
    for (bool inverted : {false, true}) {
      flip.flags = inverted ? XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB : 0;
      REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
      REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
      end.displayTime = frame.predictedDisplayTime;
      REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
      std::array<XrSwapchainSubImage, 2> eyes{};
      REQUIRE(ventureMockXrLastSubImages(eyes.data(), 2) == 2);
      for (auto& eye : eyes) {
        auto image = reinterpret_cast<VkImage>(ventureMockXrReleasedImage(eye.swapchain));
        REQUIRE(image);
        const auto size = eye.imageRect.extent;
        auto top = reader.read_pixel(size.width / 2, size.height / 4, eye.imageArrayIndex, image);
        auto bottom = reader.read_pixel(size.width / 2, 3 * size.height / 4, eye.imageArrayIndex, image);
        if (inverted) CHECK(top[1] < bottom[1]);
        else CHECK(top[1] > bottom[1]);
      }
    }
    layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
  }
  // A decoder's GPU picture: imported from another device on this GPU and
  // copied into the swapchain image, with no pixels through system memory.
  CHECK(android::window_shared_image_consumer(window.get()) == shared_images);
  if (shared_images) {
    test::ExportedImage exported(gpu, 4, 2, {{0.2f, 0.4f, 0.6f, 1.0f}});
    auto picture = std::make_shared<gfx::SharedImage>(exported.shared);
    media::VideoFrame movie;
    movie.image = picture;
    movie.width = 4;
    movie.height = 2;
    movie.time_us = 1;
    REQUIRE(media::codec_surface(window).first(movie) == 0);
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = frame.predictedDisplayTime;
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    test::XrImageFixture reader(producer_gpu);
    auto& published = hle::openxr::state().swapchains.at(chain);
    reader.last_destination = published.host_images.at(published.host_index).image;
    CHECK(published.flip_rows);  // Explicit VERTICAL_FLIP on a decoded image.
    const std::array<std::uint8_t, 4> expected{51, 102, 153, 255};
    CHECK(reader.read_pixel(3, 1) == expected);
    CHECK(android::window_shared_image_consumer(window.get()));
    // A submitted GPU copy can outlive the window's last reference.
    // Reusing the uploader for a CPU frame must retire that copy and
    // return its allocation to the producer.
    std::vector<std::uint8_t> rgba(4 * 2 * 4, 0);
    REQUIRE(android::publish_window_rgba(window.get(), rgba, 4, 2) == 0);
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = frame.predictedDisplayTime;
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    CHECK(picture.use_count() == 1);
  } else {
    MESSAGE("Shared-image import not available on this Vulkan device; GPU picture path not exercised");
  }
  // A GL video processor renders to the XR window on ANGLE's device. Read
  // the other device's copy, including after reusing the same allocation.
  const auto& egl = gfx::egl_host_api();
  auto display = egl.get_display(EGL_DEFAULT_DISPLAY);
  REQUIRE(egl.initialize(display, nullptr, nullptr));
  const EGLint attributes[]{EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
  EGLConfig config{};
  EGLint configs{};
  REQUIRE(egl.choose_config(display, attributes, &config, 1, &configs));
  REQUIRE(configs == 1);
  const EGLint context_attrs[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  auto context = egl.create_context(display, config, EGL_NO_CONTEXT, context_attrs);
  REQUIRE(context);
  auto ws = egl.create_window(display, config, address, nullptr);
  REQUIRE(ws);
  REQUIRE(egl.make_current(display, ws, ws, context));
  const bool gpu_path = shared_images && gfx::gl_imports_shared_images();
  GLuint texture{};
  gfx::angle_function<PFNGLGENTEXTURESPROC>("glGenTextures")(1, &texture);
  gfx::angle_function<PFNGLBINDTEXTUREPROC>("glBindTexture")(GL_TEXTURE_2D, texture);
  gfx::angle_function<PFNGLPIXELSTOREIPROC>("glPixelStorei")(GL_PACK_ROW_LENGTH, 13);
  gfx::angle_function<PFNGLREADBUFFERPROC>("glReadBuffer")(GL_NONE);
  for (int i = 0; i < 7; ++i) {
    // Simulate a compositor refusing a shared picture and exercise fallback.
    if (i == 6) window->shared_image_consumer = false;
    gfx::angle_function<PFNGLCLEARCOLORPROC>("glClearColor")(i / 15.0f, 0.4f, 0.6f, 1.0f);
    gfx::angle_function<PFNGLCLEARPROC>("glClear")(GL_COLOR_BUFFER_BIT);
    REQUIRE(egl.presentation_time(display, ws, i * 10000));
    REQUIRE(egl.swap_buffers(display, ws));
    REQUIRE(window->frame);
    CHECK(window->frame->timestamp_ns == i * 10000);
    CHECK(bool(window->frame->image) == (gpu_path && i != 6));
    auto get = gfx::angle_function<PFNGLGETINTEGERVPROC>("glGetIntegerv");
    GLint value{};
    get(GL_TEXTURE_BINDING_2D, &value);
    CHECK(value == GLint(texture));
    get(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 13);
    get(GL_READ_BUFFER, &value);
    CHECK(value == GL_NONE);
    CHECK(gfx::angle_function<PFNGLGETERRORPROC>("glGetError")() == GL_NO_ERROR);
    // The compositor need not sample every produced buffer.
    if (i == 3) continue;
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = frame.predictedDisplayTime;
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    test::XrImageFixture reader(producer_gpu);
    auto& published = hle::openxr::state().swapchains.at(chain);
    reader.last_destination = published.host_images.at(published.host_index).image;
    const std::array<std::uint8_t, 4> expected{std::uint8_t(i * 17), 102, 153, 255};
    CHECK(reader.read_pixel(3, 1) == expected);
  }
  gfx::angle_function<PFNGLDELETETEXTURESPROC>("glDeleteTextures")(1, &texture);
  REQUIRE(egl.make_current(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
  REQUIRE(egl.destroy_surface(display, ws));
  REQUIRE(egl.destroy_context(display, context));
  REQUIRE(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  CHECK_FALSE(env->CallBooleanMethod(static_cast<jobject>(surface), valid));
  REQUIRE_FALSE(env->ExceptionCheck());
  CHECK_FALSE(android::pin_native_window(address));
  env->DeleteLocalRef(static_cast<jobject>(surface));
  env->DeleteLocalRef(cls);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  auto destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(gpu.get_instance_proc_addr(gpu.instance, "vkDestroyDevice"));
  destroy_device(producer_gpu.device, nullptr);
}
