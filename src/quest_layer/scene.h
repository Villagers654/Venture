#pragma once

#include "quest_layer/anchors.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace venture::quest_layer::scene {
// Only the data returned by the user's scene provider. Positions are
// snapshots in this session's LOCAL frame, never reused across sessions.
struct Entity {
  XrUuidEXT uuid{};
  XrPosef pose{};
  std::optional<XrRect2Df> plane;
  std::optional<XrRect3DfFB> box;
  std::vector<XrVector2f> boundary;
  std::vector<XrSemanticLabelBD> labels;
  XrUuidEXT floor{}, ceiling{};
  std::vector<XrUuidEXT> walls, children;
  std::vector<XrVector3f> vertices;
  std::vector<std::uint32_t> indices;
  std::size_t mesh_bytes() const {
    return vertices.size() * sizeof(XrVector3f) + indices.size() * sizeof(std::uint32_t);
  }

  bool supports(XrSpaceComponentTypeFB component) const;
  XrResult read(XrRect2Df* out) const;
  XrResult read(XrRect3DfFB* out) const;
  XrResult read(XrBoundary2DFB* out) const;
  XrResult read(XrSemanticLabelsFB* out) const;
  XrResult read(XrRoomLayoutFB* out) const;
  XrResult read(XrSpaceContainerFB* out) const;
  XrResult read(XrSpaceTriangleMeshMETA* out) const;
};

// Advance at most one native future per poll. A read accesses an existing
// PICO scene. Only a separate, explicit capture request can open Space Setup.
class Provider {
 public:
  enum class Operation { query, capture, mesh };
  std::optional<XrResult> advance(XrSession session, const anchors::Runtime& runtime,
                                  Operation operation, std::vector<Entity>& entities, std::size_t mesh_budget);
  bool owns(XrSenseDataProviderBD provider) const { return handle && provider == handle; }
  bool pending() const { return step != Step::idle; }
  bool querying() const { return step == Step::query; }
  void pause(const anchors::Runtime& runtime);
  void close(const anchors::Runtime& runtime);

 private:
  enum class Step { idle, start, query, capture } step = Step::idle;
  XrSenseDataProviderBD handle{};
  XrFutureEXT future{};
};
}  // namespace venture::quest_layer::scene
