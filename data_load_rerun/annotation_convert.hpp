// SPDX-License-Identifier: MIT
#pragma once

#include <pj_base/builtin/image_annotations.hpp>
#include <pj_base/types.hpp>
#include <string>

#include "class_colors.hpp"
#include "component_values.hpp"

/// Rerun's 2D shapes (Boxes2D, Points2D, LineStrips2D, Arrows2D) as PlotJuggler image annotations.
namespace pj_rerun {

/// The components makeImageAnnotations() reads.
[[nodiscard]] const ComponentTable& annotationComponents();

/// Everything an entity draws in 2D. `image_topic` is the image it lies on, empty when unknown.
[[nodiscard]] PJ::sdk::ImageAnnotations makeImageAnnotations(
    const ComponentRows& rows, const ClassTable& classes, std::string image_topic, PJ::Timestamp time);

}  // namespace pj_rerun
