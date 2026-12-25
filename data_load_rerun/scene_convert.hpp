// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <pj_base/builtin/scene_entities.hpp>
#include <string>
#include <string_view>

#include "chunk.hpp"

/// Rerun's 3D shapes (Boxes3D, Mesh3D, Asset3D, ...) as PlotJuggler scene entities.
namespace pj_rerun {

/// What an AnnotationContext says of a class.
struct ClassInfo {
  std::optional<PJ::sdk::ColorRGBA> color;
  std::string label;
};
using ClassTable = std::map<uint16_t, ClassInfo>;

/// The classes of an "AnnotationContext:context" component; empty when it has none.
[[nodiscard]] ClassTable readAnnotationContext(const ComponentColumn* column, int64_t row);

/// Whether a component belongs to an archetype that makeSceneEntities() draws, or places with InstancePoses3D.
[[nodiscard]] bool isSceneArchetype(std::string_view component);

/// The components makeSceneEntities() reads.
enum class SceneRole {
  kNone,
  kPrimary,  ///< Its instances are the shapes: nothing is drawn without it.
  kSecondary,
  kPose,  ///< Of InstancePoses3D.
};
[[nodiscard]] SceneRole sceneRole(std::string_view component);
/// Whether `column` has the Arrow type that makeSceneEntities() expects of its component.
[[nodiscard]] bool isReadable(const ComponentColumn& column);

/// Everything an entity shows, as one scene entity in `frame`. It is there even when nothing is drawn: it replaces what
/// was drawn before. Without a color of its own, a shape has that of its class in `classes`.
[[nodiscard]] PJ::sdk::SceneEntities makeSceneEntities(
    const ComponentRows& rows, const ClassTable& classes, std::string id, std::string frame);

}  // namespace pj_rerun
