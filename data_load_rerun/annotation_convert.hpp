// SPDX-License-Identifier: MIT
#pragma once

#include <pj_base/builtin/image_annotations.hpp>
#include <pj_base/builtin/scene_entities.hpp>
#include <pj_base/types.hpp>
#include <string>
#include <utility>

#include "class_colors.hpp"
#include "cloud_convert.hpp"
#include "component_values.hpp"
#include "transform_math.hpp"

/// Rerun's 2D shapes (Boxes2D, Points2D, LineStrips2D, Arrows2D), and its 3D shapes as a camera sees them, as
/// PlotJuggler image annotations.
namespace pj_rerun {

/// The components makeImageAnnotations() reads.
[[nodiscard]] const ComponentTable& annotationComponents();

/// Everything an entity draws in 2D. `image_topic` is the image it lies on, empty when unknown.
[[nodiscard]] PJ::sdk::ImageAnnotations makeImageAnnotations(
    const ComponentRows& rows, const ClassTable& classes, std::string image_topic, PJ::Timestamp time);

/// A segment, given as x right, y down, z forward of the camera, in image pixels. What is closer than 5 cm or
/// outside the image is cut off. nullopt when nothing of it is in the image, or when `pinhole` has no resolution.
[[nodiscard]] std::optional<std::pair<PJ::sdk::Point2, PJ::sdk::Point2>> projectSegment(
    PJ::sdk::Vector3 a, PJ::sdk::Vector3 b, const Pinhole& pinhole);

/// Adds the lines and arrows of `shapes`, which makeSceneEntities() made, as the camera sees them. What does not fit in
/// `bytes_left`, which it reduces, is left out.
void addProjection(
    const PJ::sdk::SceneEntity& shapes, const Affine& camera_from_shapes, const Pinhole& pinhole, size_t& bytes_left,
    PJ::sdk::ImageAnnotations& out);

}  // namespace pj_rerun
