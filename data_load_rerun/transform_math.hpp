// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <optional>
#include <pj_base/builtin/frame_transforms.hpp>

namespace pj_rerun {

/// Column-major, as Rerun stores them.
using Matrix3 = std::array<double, 9>;

inline constexpr Matrix3 kIdentity3 = {1, 0, 0, 0, 1, 0, 0, 0, 1};

/// p -> linear * p + translation
struct Affine {
  Matrix3 linear = kIdentity3;
  PJ::sdk::Vector3 translation;
};

[[nodiscard]] Matrix3 multiply(const Matrix3& a, const Matrix3& b);
[[nodiscard]] PJ::sdk::Vector3 multiply(const Matrix3& m, const PJ::sdk::Vector3& v);
/// Applies `inner` first.
[[nodiscard]] Affine multiply(const Affine& outer, const Affine& inner);
[[nodiscard]] PJ::sdk::Vector3 apply(const Affine& transform, const PJ::sdk::Vector3& point);
/// Of a transform that only rotates and translates.
[[nodiscard]] Affine inverseRigid(const Affine& transform);

/// nullopt for a quaternion without a direction.
[[nodiscard]] std::optional<PJ::sdk::Quaternion> normalized(const PJ::sdk::Quaternion& q);
[[nodiscard]] PJ::sdk::Quaternion toQuaternion(const Matrix3& rotation);
/// Of a normalized quaternion.
[[nodiscard]] Matrix3 toMatrix(const PJ::sdk::Quaternion& q);

/// Rotation part of `m` by Gram-Schmidt. Sets `rigid` to whether `m` already was that rotation.
[[nodiscard]] std::optional<Matrix3> orthonormalize(const Matrix3& m, bool& rigid);

/// `m` as a scale along the local axes followed by a rotation. Shear is lost; a mirrored `m` has a negative scale.
/// nullopt when `m` is singular.
struct RotationScale {
  Matrix3 rotation;
  PJ::sdk::Vector3 scale;
};
[[nodiscard]] std::optional<RotationScale> decompose(const Matrix3& m);

/// The linear part of a Rerun transform: axis-angle (x, y, z, radians) * quaternion (x, y, z, w) * scale * mat3x3, each
/// optional. nullopt when a rotation is invalid: Rerun shows nothing below such a transform.
[[nodiscard]] std::optional<Matrix3> composeLinear(
    const std::optional<std::array<double, 4>>& axis_angle, const std::optional<std::array<double, 4>>& quaternion,
    const std::optional<std::array<double, 3>>& scale, const std::optional<Matrix3>& mat3x3);

}  // namespace pj_rerun
