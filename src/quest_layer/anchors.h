#pragma once

#include <openxr/openxr.h>

#include <string_view>

namespace venture::quest_layer::anchors {
// Each session owns its LOCAL coordinate system. A scene-capable runtime
// can additionally supply read-only entities under its own permission checks.
struct Runtime {
  XrInstance instance;
  PFN_xrCreateReferenceSpace create;
  PFN_xrLocateSpace locate;
  PFN_xrDestroySpace destroy;
  bool entities, query, storage, discovery;
  PFN_xrGetInstanceProcAddr next;
  bool scene, container, capture, mesh;

  bool reads_scene() const { return scene || container; }
  bool active() const { return entities || query || storage || discovery || reads_scene() || capture || mesh; }
};

void start(XrSession session, Runtime runtime);
void stop(XrSession session);
void finish(XrSession session);
void destroyed(XrSpace space);
bool locatable(XrSpace space);
bool internal_event(XrInstance instance, const XrEventDataBuffer& event);
XrResult poll(XrInstance instance, XrEventDataBuffer* event);
PFN_xrVoidFunction function(const Runtime& runtime, std::string_view name);
}  // namespace venture::quest_layer::anchors
