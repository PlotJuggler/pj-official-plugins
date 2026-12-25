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

/// Everything an entity shows, as one scene entity in `frame`. It is there even when nothing is drawn: it replaces what
/// was drawn before. Without a color of its own, a shape has that of its class.
[[nodiscard]] PJ::sdk::SceneEntities makeSceneEntities(
    const ComponentRows& rows, const ClassTable& classes, std::string id, std::string frame);

}  // namespace pj_rerun
