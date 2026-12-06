#include "dcc/rotation.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dcc {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

// `angle` plus whole turns, nearest `near`.
float nearest_turn(float angle, float near) {
    return angle + 2.F * kPi * std::round((near - angle) / (2.F * kPi));
}

} // namespace

Rotation3 euler_rotation(Vec3 e) {
    const float cx = std::cos(e.x), sx = std::sin(e.x);
    const float cy = std::cos(e.y), sy = std::sin(e.y);
    const float cz = std::cos(e.z), sz = std::sin(e.z);
    return {cz * cy,
            cz * sy * sx - sz * cx,
            cz * sy * cx + sz * sx,
            sz * cy,
            sz * sy * sx + cz * cx,
            sz * sy * cx - cz * sx,
            -sy,
            cy * sx,
            cy * cx};
}

Rotation3 axis_rotation(Vec3 a, float radians) {
    const float c = std::cos(radians), s = std::sin(radians), t = 1.F - c;
    return {t * a.x * a.x + c,       t * a.x * a.y - s * a.z,
            t * a.x * a.z + s * a.y, t * a.x * a.y + s * a.z,
            t * a.y * a.y + c,       t * a.y * a.z - s * a.x,
            t * a.x * a.z - s * a.y, t * a.y * a.z + s * a.x,
            t * a.z * a.z + c};
}

Rotation3 multiply(const Rotation3 &a, const Rotation3 &b) {
    Rotation3 out{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            float sum = 0.F;
            for (int k = 0; k < 3; ++k)
                sum += a[static_cast<std::size_t>(r * 3 + k)] *
                       b[static_cast<std::size_t>(k * 3 + c)];
            out[static_cast<std::size_t>(r * 3 + c)] = sum;
        }
    return out;
}

Vec3 rotation_euler(const Rotation3 &r, Vec3 near) {
    const float r20 = std::clamp(r[6], -1.F, 1.F);
    // Gimbal lock: Y is a quarter turn and only X - Z (or X + Z) is fixed.
    // Keep Z where it was and give X the rest.
    if (std::abs(r20) > 0.99999F) {
        const float y = r20 < 0.F ? kPi * 0.5F : -kPi * 0.5F;
        const float z = near.z;
        const float sy = std::sin(y);
        // With cos y = 0, [r01 r02] = [cz sy, -sz; sz, cz sy] [sx cx], whose
        // determinant is 1.
        const float cz = std::cos(z), sz = std::sin(z);
        const float sx = cz * sy * r[1] + sz * r[2];
        const float cx = -sz * r[1] + cz * sy * r[2];
        return {nearest_turn(std::atan2(sx, cx), near.x),
                nearest_turn(y, near.y), z};
    }
    const float y0 = -std::asin(r20);
    const float x0 = std::atan2(r[7], r[8]);
    const float z0 = std::atan2(r[3], r[0]);
    const Vec3 first{nearest_turn(x0, near.x), nearest_turn(y0, near.y),
                     nearest_turn(z0, near.z)};
    const Vec3 second{nearest_turn(x0 + kPi, near.x),
                      nearest_turn(kPi - y0, near.y),
                      nearest_turn(z0 + kPi, near.z)};
    const auto gap = [&](Vec3 e) {
        return std::abs(e.x - near.x) + std::abs(e.y - near.y) +
               std::abs(e.z - near.z);
    };
    return gap(second) < gap(first) ? second : first;
}

namespace {
// Columns are Blender's X, Y and Z axes in formwright' frame.
constexpr Rotation3 kZUpAxes{1, 0, 0, 0, 0, 1, 0, -1, 0};
Rotation3 transpose(const Rotation3 &r) {
    return {r[0], r[3], r[6], r[1], r[4], r[7], r[2], r[5], r[8]};
}
} // namespace

Vec3 z_up_euler(Vec3 y_up, Vec3 near) {
    return rotation_euler(multiply(transpose(kZUpAxes),
                                   multiply(euler_rotation(y_up), kZUpAxes)),
                          near);
}

Vec3 y_up_euler(Vec3 z_up, Vec3 near) {
    return rotation_euler(multiply(kZUpAxes, multiply(euler_rotation(z_up),
                                                      transpose(kZUpAxes))),
                          near);
}

Vec3 turn_euler(Vec3 euler, Vec3 axis, float radians) {
    return rotation_euler(
        multiply(axis_rotation(axis, radians), euler_rotation(euler)), euler);
}

} // namespace dcc
