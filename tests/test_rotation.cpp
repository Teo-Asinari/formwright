#include "dcc/rotation.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void expect(bool ok, const std::string &what) {
    if (!ok)
        throw std::runtime_error(what);
}

void same(const dcc::Rotation3 &a, const dcc::Rotation3 &b,
          const std::string &what) {
    for (std::size_t i = 0; i < 9; ++i)
        if (std::abs(a[i] - b[i]) > 2e-5F)
            throw std::runtime_error(what + ": element " + std::to_string(i) +
                                     " " + std::to_string(a[i]) + " vs " +
                                     std::to_string(b[i]));
}

void near(float got, float want, const std::string &what) {
    if (std::abs(got - want) > 2e-5F)
        throw std::runtime_error(what + ": got " + std::to_string(got) +
                                 ", want " + std::to_string(want));
}

constexpr float kQuarter = 1.5707963F;

// A turn about a world axis composes on the left; the Euler angles it
// gives describe exactly that matrix.
void world_turns() {
    const dcc::Vec3 start{0.3F, -0.7F, 1.1F};
    for (const dcc::Vec3 axis :
         {dcc::Vec3{1, 0, 0}, dcc::Vec3{0, 1, 0}, dcc::Vec3{0, 0, 1},
          dcc::Vec3{0.48F, 0.6F, 0.64F}}) {
        for (const float angle : {0.2F, -1.3F, 2.9F}) {
            const auto turned = dcc::turn_euler(start, axis, angle);
            same(dcc::euler_rotation(turned),
                 dcc::multiply(dcc::axis_rotation(axis, angle),
                               dcc::euler_rotation(start)),
                 "turn about a world axis");
        }
    }
}

// From rest, a turn about world X, Y or Z is that one angle.
void single_axis() {
    const auto x = dcc::turn_euler({}, {1, 0, 0}, 0.5F);
    near(x.x, 0.5F, "X");
    near(x.y, 0.F, "X leaves Y");
    near(x.z, 0.F, "X leaves Z");
    const auto z = dcc::turn_euler({}, {0, 0, 1}, -2.F);
    near(z.z, -2.F, "Z");
    // Past a half turn the angle keeps counting rather than wrapping.
    const auto far = dcc::turn_euler({0.F, 0.F, 3.F}, {0, 0, 1}, 0.4F);
    near(far.z, 3.4F, "no wrap at 180");
    near(far.x, 0.F, "no flip into X");
}

// Small steps never jump: each result is near the last.
void continuity() {
    dcc::Vec3 e{0.2F, 0.1F, -0.4F};
    const dcc::Vec3 axis{0.F, 1.F, 0.F};
    for (int i = 0; i < 400; ++i) {
        const auto next = dcc::turn_euler(e, axis, 0.03F);
        const float step = std::abs(next.x - e.x) + std::abs(next.y - e.y) +
                           std::abs(next.z - e.z);
        expect(step < 0.3F,
               "a small turn jumped at step " + std::to_string(i));
        e = next;
    }
}

// Through gimbal lock (Y a quarter turn) the matrix still comes out right.
void gimbal() {
    const dcc::Vec3 start{0.4F, kQuarter, 0.25F};
    const auto r = dcc::euler_rotation(start);
    const auto e = dcc::rotation_euler(r, start);
    same(dcc::euler_rotation(e), r, "gimbal lock round trip");
    near(e.z, 0.25F, "gimbal keeps Z");
}

// Blender's Z-up angles: a spin about its Z is a spin about formwright' Y,
// and the two conversions undo each other.
void z_up() {
    const auto spun = dcc::y_up_euler({0.F, 0.F, kQuarter}, {});
    near(spun.x, 0.F, "Z-up spin leaves X");
    near(spun.y, kQuarter, "Z-up Z is Y-up Y");
    near(spun.z, 0.F, "Z-up spin leaves Z");
    const auto tipped = dcc::y_up_euler({0.F, 0.5F, 0.F}, {});
    near(tipped.z, -0.5F, "Z-up Y is Y-up -Z");
    const dcc::Vec3 shown{0.3F, -0.7F, 1.1F};
    const auto back = dcc::z_up_euler(dcc::y_up_euler(shown, {}), shown);
    near(back.x, shown.x, "round trip X");
    near(back.y, shown.y, "round trip Y");
    near(back.z, shown.z, "round trip Z");
}

} // namespace

int main() {
    try {
        world_turns();
        single_axis();
        continuity();
        gimbal();
        z_up();
        std::cout << "rotation passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
