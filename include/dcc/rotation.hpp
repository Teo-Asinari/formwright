#pragma once
// Turning an XYZ Euler rotation (dcc::Transform::rotation, R = Rz Ry Rx)
// about an arbitrary axis, as the object Rotate tool does.
#include "dcc/core.hpp"

#include <array>

namespace dcc {

// Row-major 3x3.
using Rotation3 = std::array<float, 9>;

[[nodiscard]] Rotation3 euler_rotation(Vec3 euler);
// Right-handed turn of `radians` about the unit `axis`.
[[nodiscard]] Rotation3 axis_rotation(Vec3 axis, float radians);
[[nodiscard]] Rotation3 multiply(const Rotation3 &a, const Rotation3 &b);
// The XYZ Euler angles of `r`, of the two that describe it (and their
// whole turns) the one nearest `near`, so a turn in progress never flips
// its angles through 180 degrees.
[[nodiscard]] Vec3 rotation_euler(const Rotation3 &r, Vec3 near);
// `euler` turned `radians` about the unit world `axis`.
[[nodiscard]] Vec3 turn_euler(Vec3 euler, Vec3 axis, float radians);

// Formwright is Y-up; what it shows is Blender's Z-up frame, where a point
// (x, y, z) here is (x, -z, y). The same rotation's XYZ Euler angles in the
// other frame, the solution nearest `near`.
[[nodiscard]] Vec3 z_up_euler(Vec3 y_up, Vec3 near);
[[nodiscard]] Vec3 y_up_euler(Vec3 z_up, Vec3 near);

} // namespace dcc
