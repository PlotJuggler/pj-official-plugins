// SPDX-License-Identifier: MIT
#include "transform_math.hpp"

#include <cmath>

namespace pj_rerun {

Matrix3 toMatrix(const PJ::sdk::Quaternion& q) {
  return {1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y + q.w * q.z),     2 * (q.x * q.z - q.w * q.y),
          2 * (q.x * q.y - q.w * q.z),     1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z + q.w * q.x),
          2 * (q.x * q.z + q.w * q.y),     2 * (q.y * q.z - q.w * q.x),     1 - 2 * (q.x * q.x + q.y * q.y)};
}

Matrix3 multiply(const Matrix3& a, const Matrix3& b) {
  Matrix3 out{};
  for (size_t column = 0; column < 3; ++column) {
    for (size_t row = 0; row < 3; ++row) {
      for (size_t k = 0; k < 3; ++k) {
        out[column * 3 + row] += a[k * 3 + row] * b[column * 3 + k];
      }
    }
  }
  return out;
}

PJ::sdk::Vector3 multiply(const Matrix3& m, const PJ::sdk::Vector3& v) {
  return {
      m[0] * v.x + m[3] * v.y + m[6] * v.z, m[1] * v.x + m[4] * v.y + m[7] * v.z, m[2] * v.x + m[5] * v.y + m[8] * v.z};
}

Affine multiply(const Affine& outer, const Affine& inner) {
  return {multiply(outer.linear, inner.linear), apply(outer, inner.translation)};
}

PJ::sdk::Vector3 apply(const Affine& transform, const PJ::sdk::Vector3& point) {
  const auto p = multiply(transform.linear, point);
  const auto& t = transform.translation;
  return {p.x + t.x, p.y + t.y, p.z + t.z};
}

Affine inverseRigid(const Affine& transform) {
  const Matrix3& m = transform.linear;
  const Matrix3 back = {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]};
  const auto t = multiply(back, transform.translation);
  return {back, {-t.x, -t.y, -t.z}};
}

std::optional<PJ::sdk::Quaternion> normalized(const PJ::sdk::Quaternion& q) {
  const double norm = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  if (!std::isfinite(norm) || norm < 1e-9) {
    return std::nullopt;
  }
  return PJ::sdk::Quaternion{q.x / norm, q.y / norm, q.z / norm, q.w / norm};
}

PJ::sdk::Quaternion toQuaternion(const Matrix3& m) {
  const auto at = [&](size_t row, size_t column) { return m[column * 3 + row]; };
  // Shepperd's method: divide by the largest of the four components.
  const double trace = at(0, 0) + at(1, 1) + at(2, 2);
  PJ::sdk::Quaternion q;
  if (trace > 0) {
    const double s = 2 * std::sqrt(1 + trace);
    q = {(at(2, 1) - at(1, 2)) / s, (at(0, 2) - at(2, 0)) / s, (at(1, 0) - at(0, 1)) / s, s / 4};
  } else if (at(0, 0) > at(1, 1) && at(0, 0) > at(2, 2)) {
    const double s = 2 * std::sqrt(1 + at(0, 0) - at(1, 1) - at(2, 2));
    q = {s / 4, (at(0, 1) + at(1, 0)) / s, (at(0, 2) + at(2, 0)) / s, (at(2, 1) - at(1, 2)) / s};
  } else if (at(1, 1) > at(2, 2)) {
    const double s = 2 * std::sqrt(1 + at(1, 1) - at(0, 0) - at(2, 2));
    q = {(at(0, 1) + at(1, 0)) / s, s / 4, (at(1, 2) + at(2, 1)) / s, (at(0, 2) - at(2, 0)) / s};
  } else {
    const double s = 2 * std::sqrt(1 + at(2, 2) - at(0, 0) - at(1, 1));
    q = {(at(0, 2) + at(2, 0)) / s, (at(1, 2) + at(2, 1)) / s, s / 4, (at(1, 0) - at(0, 1)) / s};
  }
  return normalized(q).value_or(PJ::sdk::Quaternion{});
}

std::optional<Matrix3> orthonormalize(const Matrix3& m, bool& rigid) {
  constexpr double kTolerance = 1e-3;
  Matrix3 out = m;
  for (size_t column = 0; column < 3; ++column) {
    double* axis = &out[column * 3];
    for (size_t previous = 0; previous < column; ++previous) {
      const double* other = &out[previous * 3];
      const double dot = axis[0] * other[0] + axis[1] * other[1] + axis[2] * other[2];
      for (size_t i = 0; i < 3; ++i) {
        axis[i] -= dot * other[i];
      }
    }
    const double norm = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (!std::isfinite(norm) || norm < 1e-12) {
      return std::nullopt;
    }
    for (size_t i = 0; i < 3; ++i) {
      axis[i] /= norm;
    }
  }
  const double determinant = out[0] * (out[4] * out[8] - out[5] * out[7]) -
                             out[3] * (out[1] * out[8] - out[2] * out[7]) +
                             out[6] * (out[1] * out[5] - out[2] * out[4]);
  if (determinant < 0) {
    for (size_t i = 6; i < 9; ++i) {
      out[i] = -out[i];
    }
  }
  rigid = true;
  for (size_t i = 0; i < 9; ++i) {
    rigid = rigid && std::abs(out[i] - m[i]) < kTolerance;
  }
  return out;
}

std::optional<RotationScale> decompose(const Matrix3& m) {
  bool rigid = false;
  const auto r = orthonormalize(m, rigid);
  if (!r) {
    return std::nullopt;
  }
  const auto along = [&](size_t axis) {
    const size_t i = axis * 3;
    return (*r)[i] * m[i] + (*r)[i + 1] * m[i + 1] + (*r)[i + 2] * m[i + 2];
  };
  return RotationScale{*r, {along(0), along(1), along(2)}};
}

std::optional<Matrix3> composeLinear(
    const std::optional<std::array<double, 4>>& axis_angle, const std::optional<std::array<double, 4>>& quaternion,
    const std::optional<std::array<double, 3>>& scale, const std::optional<Matrix3>& mat3x3) {
  Matrix3 linear = kIdentity3;
  if (const auto& v = axis_angle) {
    const double norm = std::sqrt((*v)[0] * (*v)[0] + (*v)[1] * (*v)[1] + (*v)[2] * (*v)[2]);
    const double s = std::sin((*v)[3] / 2);
    if (norm > 1e-9) {
      const auto q = normalized({(*v)[0] / norm * s, (*v)[1] / norm * s, (*v)[2] / norm * s, std::cos((*v)[3] / 2)});
      if (!q) {
        return std::nullopt;
      }
      linear = toMatrix(*q);
    } else if ((*v)[3] != 0) {
      return std::nullopt;
    }
  }
  if (const auto& v = quaternion) {
    const auto q = normalized({(*v)[0], (*v)[1], (*v)[2], (*v)[3]});
    if (!q) {
      return std::nullopt;
    }
    linear = multiply(linear, toMatrix(*q));
  }
  if (const auto& v = scale) {
    linear = multiply(linear, {(*v)[0], 0, 0, 0, (*v)[1], 0, 0, 0, (*v)[2]});
  }
  if (mat3x3) {
    linear = multiply(linear, *mat3x3);
  }
  return linear;
}

}  // namespace pj_rerun
