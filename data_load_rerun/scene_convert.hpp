// SPDX-License-Identifier: MIT
#pragma once

#include <pj_base/builtin/scene_entities.hpp>
#include <string>

#include "class_colors.hpp"
#include "component_values.hpp"

/// Rerun's 3D shapes (Boxes3D, Mesh3D, Asset3D, ...) as PlotJuggler scene entities.
namespace pj_rerun {

/// The components makeSceneEntities() reads.
[[nodiscard]] const ComponentTable& sceneComponents();

/// Bytes of shapes in one entity: few bytes of poses can repeat a large mesh any number of times. It is also what
/// PlotJuggler accepts at most in one object.
inline constexpr size_t kMaxSceneBytes = size_t{512} << 20U;

/// Whether there is an Asset3D of a type that PlotJuggler cannot load.
[[nodiscard]] bool hasUnsupportedAsset(const ComponentRows& rows);

/// Everything an entity shows, as one scene entity in `frame`. It is there even when nothing is drawn: it replaces what
/// was drawn before. Without a color of its own, a shape has that of its class. What does not fit
/// in `bytes_left`, which it reduces, is left out.
[[nodiscard]] PJ::sdk::SceneEntities makeSceneEntities(
    const ComponentRows& rows, const ClassTable& classes, std::string id, std::string frame, size_t& bytes_left);

}  // namespace pj_rerun
