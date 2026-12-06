#include "world_graph_cpu_math.hpp"
#include "world_graph_node.hpp"

#include "dcc/environment.hpp"
#include "dcc/realtime_render.hpp"
#include "json_value.hpp"
#include "parallel_for.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace dcc::world {

namespace {

constexpr float kPi = 3.14159265F;
constexpr float kDegrees = kPi / 180.F;
// Where a noise's Color output reads its green and blue, from its red: far
// enough along that the three are unrelated. world_graph_glsl.cpp agrees.
constexpr std::array<float, 3> kNoiseG{5.3F, 1.9F, 7.7F};
constexpr std::array<float, 3> kNoiseB{2.9F, 8.1F, 4.3F};

// What a parameter accepts: a number, an RGB triple, a word, a file path
// (relative to the project's folder), colour-ramp stops, the six faces of a
// skybox, another node, another node or a constant, or a curve's points.
enum class Accepts : std::uint8_t {
    number,
    color,
    word,
    path,
    stops,
    faces,
    field,
    field_or_value,
    curve
};

struct Param {
    const char *name;
    Accepts accepts;
    const char *doc;
};
static_assert(static_cast<int>(Accepts::curve) ==
              static_cast<int>(ParamKind::curve));

struct Spec {
    const char *name;
    Kind kind;
    const char *doc;
    std::vector<Param> params;
};

// A table, not logic: one entry per node type, with what it does and what
// each parameter is for, as the World editor's tooltips show them.
// docs/WORLD.md explains each.
// NOLINTNEXTLINE(readability-function-size)
const std::vector<Spec> &specs() {
    using A = Accepts;
    static const std::vector<Spec> table{
        {"sky",
         Kind::sky,
         "A physical sky: sunlight scattered through the atmosphere, blue "
         "overhead at noon and red at the horizon when the sun is low, with "
         "the sun's disc and the ground below the horizon.",
         {{"sun_elevation", A::number,
           "The sun's height above the horizon, in degrees; below 0 is "
           "twilight."},
          {"sun_azimuth", A::number,
           "The sun's direction round the horizon, in degrees from -Z "
           "toward +X."},
          {"sun_size", A::number,
           "The sun disc's angular diameter, in degrees (the real sun is "
           "0.53)."},
          {"sun_intensity", A::number,
           "How strong the sunlight the sky scatters is; the whole sky "
           "brightens with it."},
          {"air", A::number,
           "How much air the light crosses: more deepens the blue and "
           "reddens a low sun."},
          {"dust", A::number,
           "Haze and dust in the air: more widens the bright glow round the "
           "sun and greys the horizon."},
          {"altitude", A::number,
           "How high the eye is above the ground, in metres."},
          {"ground", A::color,
           "The ground's colour below the horizon, lit by the sun and sky."}}},
        {"gradient",
         Kind::gradient,
         "A plain sky: the horizon colour blending up to the zenith and down "
         "to the ground.",
         {{"zenith", A::color, "The colour straight up."},
          {"horizon", A::color, "The colour at the horizon."},
          {"ground", A::color, "The colour below the horizon."},
          {"sharpness", A::number,
           "How quickly the horizon gives way to the zenith: low is a long "
           "soft blend."}}},
        {"image",
         Kind::image,
         "An equirectangular panorama from a file: a Radiance .hdr, or a "
         "PNG or JPEG.",
         {{"path", A::path,
           "The panorama's file, relative to the project's folder."},
          {"rotation", A::number,
           "Turns the panorama round the vertical axis, in degrees."},
          {"strength", A::number, "Multiplies the image's brightness."}}},
        {"skybox",
         Kind::skybox,
         "Six cube-face images round the view, or one image laid out as a "
         "horizontal cross.",
         {{"faces", A::faces,
           "Six images, px nx py ny pz nz, one per side of the cube."},
          {"cross", A::path,
           "One image holding all six faces as a horizontal cross."},
          {"strength", A::number, "Multiplies the images' brightness."}}},
        {"noise",
         Kind::noise,
         "Fractal Perlin noise over the sphere: a grey 0..1 pattern for "
         "masks, ramps and mixes.",
         {{"vector", A::field,
           "Where to sample the noise; unlinked, the view direction. Link a "
           "Mapping, Swirl or Warp node to move or bend it."},
          {"scale", A::number,
           "How small the pattern is: higher is finer and more repeated."},
          {"detail", A::number,
           "Octaves of finer noise layered on: more adds small detail."},
          {"roughness", A::number,
           "How strong each finer octave is against the one before."},
          {"distortion", A::number,
           "Bends the pattern with more noise, for a streaky look."},
          {"billow", A::number,
           "Folds the noise into rounded billows, like cumulus edges."},
          {"seed", A::number, "Picks a different pattern of the same kind."}}},
        {"voronoi",
         Kind::voronoi,
         "Cellular noise: the distance to the nearest scattered point, a "
         "grey 0..1 pattern of cells.",
         {{"vector", A::field,
           "Where to sample the cells; unlinked, the view direction."},
          {"scale", A::number, "How many cells: higher is smaller cells."},
          {"seed", A::number, "Scatters the points differently."}}},
        {"stars",
         Kind::stars,
         "Stars added over the input, above the horizon.",
         {{"input", A::field, "The sky the stars are drawn over."},
          {"density", A::number, "How many stars there are."},
          {"brightness", A::number, "How bright the stars are."},
          {"size", A::number, "How large each star's point is."},
          {"seed", A::number, "Scatters the stars differently."}}},
        {"clouds",
         Kind::clouds,
         "A flat cloud layer overhead, lit from the sun's side and thinning "
         "toward the horizon. Match its sun to the sky's.",
         {{"input", A::field,
           "The sky seen through the gaps between the clouds."},
          {"coverage", A::number,
           "How much of the sky is cloud: 0 clear, 1 overcast."},
          {"softness", A::number,
           "How soft the clouds' edges are: low is crisp."},
          {"scale", A::number, "How large the clouds are."},
          {"detail", A::number,
           "Octaves of noise in the clouds' shapes: more is finer."},
          {"brightness", A::number, "How bright the lit clouds are."},
          {"color", A::color, "The colour of the clouds' lit side."},
          {"shadow", A::color, "The colour of the clouds' shaded side."},
          {"sun_elevation", A::number,
           "Where the clouds are lit from: the sun's height, in degrees."},
          {"sun_azimuth", A::number,
           "Where the clouds are lit from: the sun's direction round the "
           "horizon, in degrees."},
          {"wind", A::color,
           "Slides the clouds across the sky: [x, z], the third ignored."},
          {"seed", A::number, "Picks a different cloud pattern."},
          {"billow", A::number, "Rounds the clouds into puffs, like cumulus."},
          {"warp", A::number, "Bends the clouds' shapes with noise."},
          {"opacity", A::number,
           "How much the clouds hide the sky behind them."},
          {"rim", A::number,
           "How bright the clouds' thin edges are against the sun."},
          {"rim_color", A::color,
           "The colour of the lit edges; the cloud colour unless set."},
          {"swirl", A::number,
           "Turns the clouds round a centre, in turns: a storm's spiral."},
          {"swirl_elevation", A::number,
           "The swirl's centre: its height above the horizon, in degrees."},
          {"swirl_azimuth", A::number,
           "The swirl's centre: its direction round the horizon, in "
           "degrees."},
          {"swirl_radius", A::number,
           "How far the swirl reaches from its centre, in degrees."},
          {"height", A::number,
           "How high the layer is: lower stretches the clouds toward the "
           "horizon."},
          {"dome", A::number,
           "1 wraps the clouds round the whole sphere instead of a flat "
           "layer overhead."}}},
        {"cloud_volume",
         Kind::cloud_volume,
         "A ray-marched slab of cloud over the input, which shows through "
         "its gaps and thin edges. Heavier to draw than Clouds.",
         {{"input", A::field, "The sky seen through and around the clouds."},
          {"coverage", A::number,
           "How much of the sky is cloud: 0 clear, 1 overcast."},
          {"density", A::number,
           "How thick the cloud is: higher is darker inside and harder "
           "edged."},
          {"base", A::number, "The cloud slab's underside, in metres."},
          {"top", A::number, "The cloud slab's top, in metres."},
          {"scale", A::number, "How large the cloud shapes are, in metres."},
          {"detail", A::number,
           "Octaves of noise in the cloud shapes: more is finer and "
           "slower."},
          {"billow", A::number, "Rounds the clouds into puffs, like cumulus."},
          {"warp", A::number, "Bends the cloud shapes with noise."},
          {"swirl", A::number,
           "Turns the clouds round a centre, in turns: a storm's spiral."},
          {"swirl_elevation", A::number,
           "The swirl's centre: its height above the horizon, in degrees."},
          {"swirl_azimuth", A::number,
           "The swirl's centre: its direction round the horizon, in "
           "degrees."},
          {"swirl_radius", A::number,
           "How far the swirl reaches from its centre, in metres."},
          {"sun_elevation", A::number,
           "Where the clouds are lit from: the sun's height, in degrees."},
          {"sun_azimuth", A::number,
           "Where the clouds are lit from: the sun's direction round the "
           "horizon, in degrees."},
          {"sun_color", A::color, "The colour of the sunlight on the cloud."},
          {"ambient", A::color,
           "The skylight that fills the clouds' shaded parts."},
          {"absorb", A::number,
           "How much light the cloud swallows: higher is greyer and "
           "darker."},
          {"forward", A::number,
           "How much light scatters onward: high makes a silver lining "
           "toward the sun."},
          {"distance", A::number, "How far away the march stops, in metres."},
          {"steps", A::number,
           "Samples along each ray: more is smoother and slower."},
          {"brightness", A::number, "Multiplies the clouds' light."},
          {"contrast", A::number,
           "Above 1 breaks an overcast sheet into banks with clear sky "
           "between."},
          {"seed", A::number, "Picks a different cloud pattern."}}},
        {"moon",
         Kind::moon,
         "A moon disc with surface markings, and a glow and halo, added over "
         "the input.",
         {{"input", A::field, "The sky the moon is drawn over."},
          {"elevation", A::number,
           "The moon's height above the horizon, in degrees."},
          {"azimuth", A::number,
           "The moon's direction round the horizon, in degrees."},
          {"size", A::number, "The disc's angular diameter, in degrees."},
          {"intensity", A::number, "How bright the disc is."},
          {"texture", A::number,
           "How strongly the surface's dark markings show: 0 a plain disc."},
          {"glow", A::number, "How bright the halo round the disc is."},
          {"halo_size", A::number, "How far the halo spreads, in degrees."},
          {"color", A::color, "The disc's colour."},
          {"halo_color", A::color,
           "The halo's colour; the disc's colour unless set."},
          {"seed", A::number, "Picks a different pattern of markings."}}},
        {"haze",
         Kind::haze,
         "A band of haze over the input, thickest at the horizon, brighter "
         "toward a light.",
         {{"input", A::field, "The sky the haze lies over."},
          {"color", A::color, "The haze's colour."},
          {"amount", A::number,
           "How much the haze hides the sky at the horizon: 0 none, 1 all."},
          {"height", A::number,
           "How far up the haze reaches: higher is a taller band."},
          {"glow", A::number,
           "How much brighter the haze is toward the light."},
          {"light_elevation", A::number,
           "The light the haze glows toward: its height, in degrees."},
          {"light_azimuth", A::number,
           "The light the haze glows toward: its direction round the "
           "horizon, in degrees."}}},
        {"lightning",
         Kind::lightning,
         "Jagged, branching lightning bolts added over the input, from high "
         "in the sky down to the horizon.",
         {{"input", A::field, "The sky the bolts are drawn over."},
          {"count", A::number, "How many bolts there are."},
          {"brightness", A::number, "How bright the bolts are."},
          {"color", A::color, "The bolts' colour."},
          {"top", A::number, "How high the bolts start, in degrees."},
          {"azimuth", A::number,
           "The direction the bolts gather round, in degrees."},
          {"spread", A::number,
           "How widely round the horizon the bolts are scattered, in "
           "degrees; 360 is all round."},
          {"seed", A::number, "Places and shapes the bolts differently."}}},
        {"sun",
         Kind::sun,
         "A sun disc and glow added over the input: a sun for a gradient or "
         "image sky.",
         {{"input", A::field, "The sky the sun is drawn over."},
          {"elevation", A::number,
           "The sun's height above the horizon, in degrees."},
          {"azimuth", A::number,
           "The sun's direction round the horizon, in degrees."},
          {"size", A::number,
           "The disc's angular diameter, in degrees (the real sun is "
           "0.53)."},
          {"intensity", A::number,
           "How bright the disc is; the real sun is tens of thousands."},
          {"color", A::color, "The sun's colour."},
          {"glow", A::number, "How bright the glow round the disc is."}}},
        {"color_ramp",
         Kind::color_ramp,
         "Maps a grey input through colour stops: 0 takes the leftmost "
         "colour, 1 the rightmost.",
         {{"input", A::field,
           "The value to look up along the ramp; a colour's first channel "
           "is used."},
          {"stops", A::stops,
           "The ramp's colours and where along 0..1 each sits."}}},
        {"elevation",
         Kind::elevation,
         "How high each direction looks: 0 straight down, 0.5 at the "
         "horizon, 1 straight up. Drive a Color Ramp for a custom sky "
         "gradient.",
         {}},
        {"map_range",
         Kind::map_range,
         "Remaps a value from one range to another.",
         {{"input", A::field, "The value to remap."},
          {"from_min", A::number, "The input value that becomes To Min."},
          {"from_max", A::number, "The input value that becomes To Max."},
          {"to_min", A::number, "What From Min becomes."},
          {"to_max", A::number, "What From Max becomes."},
          {"interpolation", A::word,
           "How the value moves from To Min to To Max: linear, stepped, "
           "smoothstep or smootherstep."},
          {"steps", A::number, "How many steps stepped makes."},
          {"clamp", A::number,
           "1 keeps the result between To Min and To Max; 0 lets it run "
           "past them."}}},
        {"mix",
         Kind::mix,
         "Blends B over A by Factor, the way Blend says.",
         {{"a", A::field_or_value, "The colour underneath."},
          {"b", A::field_or_value, "The colour blended over A."},
          {"fac", A::field_or_value,
           "How much of the blend shows: 0 is all A, 1 the full blend. A "
           "colour's first channel is used."},
          {"blend", A::word,
           "How B combines with A: mix, add, multiply, screen, overlay, "
           "subtract, darken or lighten."}}},
        {"rgb",
         Kind::rgb,
         "A constant colour.",
         {{"color", A::color, "The colour."}}},
        {"output",
         Kind::output,
         "The world: what lights the scene and is seen behind it. A graph "
         "has exactly one.",
         {{"input", A::field,
           "The Surface: the world's light, a shader -- or a colour, which "
           "is light of that colour."},
          {"strength", A::number, "Multiplies the whole world's light."},
          {"rotation", A::number,
           "Turns the whole world round the vertical axis, in degrees."}}},
        {"direction",
         Kind::direction,
         "The direction being looked along, a unit vector: the coordinates "
         "the texture nodes read when nothing else is linked.",
         {}},
        {"value",
         Kind::value,
         "A constant number.",
         {{"value", A::number, "The number."}}},
        {"math",
         Kind::math,
         "Arithmetic on each channel of A and B.",
         {{"op", A::word, "The operation; those with one operand use only A."},
          {"a", A::color, "The first operand."},
          {"b", A::color, "The second operand."}}},
        {"vector_math",
         Kind::vector_math,
         "Operations on A and B as vectors: add, dot and cross products, "
         "length, reflection.",
         {{"op", A::word,
           "The operation; those with one operand use only A, and scale "
           "multiplies A by B's first channel."},
          {"a", A::color, "The first vector."},
          {"b", A::color, "The second vector."}}},
        {"smoothstep",
         Kind::smoothstep,
         "An S-curve: 0 below From, 1 above To, and a smooth rise between.",
         {{"input", A::field, "The value to shape."},
          {"from", A::number, "Where the rise begins."},
          {"to", A::number, "Where the rise ends."}}},
        {"clamp",
         Kind::clamp,
         "Keeps a value between Min and Max.",
         {{"input", A::field, "The value to limit."},
          {"min", A::number, "The lowest value let through."},
          {"max", A::number, "The highest value let through."},
          {"clamp_type", A::word,
           "minmax keeps Min and Max as they are; range swaps them when Min "
           "is the larger."}}},
        {"hsv",
         Kind::hsv,
         "Shifts a colour's hue and scales its saturation and brightness.",
         {{"input", A::field, "The colour to adjust."},
          {"hue", A::number,
           "Turns the hue round the colour wheel: 0.5 is the opposite "
           "colour."},
          {"saturation", A::number,
           "Multiplies the saturation: 0 is grey, above 1 more vivid."},
          {"value", A::number, "Multiplies the brightness."}}},
        {"separate",
         Kind::separate,
         "A colour or vector's three channels, each as a value.",
         {{"input", A::field, "The colour or vector to take apart."},
          {"channel", A::word,
           "Which channel a link that names no output reads (x, y or z); "
           "a link to X, Y or Z reads that one."}}},
        {"combine",
         Kind::combine,
         "A colour or vector from three values.",
         {{"r", A::number, "The first channel: red, or x."},
          {"g", A::number, "The second channel: green, or y."},
          {"b", A::number, "The third channel: blue, or z."}}},
        {"angle",
         Kind::angle,
         "The angle, in degrees, between each view direction and the one "
         "given: 0 looking straight at it, 180 straight away.",
         {{"elevation", A::number,
           "The direction's height above the horizon, in degrees."},
          {"azimuth", A::number,
           "The direction round the horizon, in degrees."}}},
        {"transform",
         Kind::transform,
         "Turns, tilts, scales and moves the coordinates a texture reads, to "
         "place its pattern.",
         {{"vector", A::field,
           "The coordinates to transform; unlinked, the view direction."},
          {"turn", A::number, "Turns round the vertical axis, in degrees."},
          {"tilt", A::number, "Tilts about the horizontal axis, in degrees."},
          {"scale", A::number,
           "Multiplies the coordinates: higher makes a pattern smaller."},
          {"offset", A::color,
           "Added to the coordinates: slides the pattern."}}},
        {"plane",
         Kind::plane,
         "Projects the view onto a flat ceiling overhead: coordinates for a "
         "pattern that stretches toward the horizon, like a cloud layer.",
         {{"vector", A::field,
           "The direction to project; unlinked, the view direction."},
          {"height", A::number,
           "How high the ceiling is: higher spreads the pattern wider."}}},
        {"swirl",
         Kind::swirl,
         "Twists coordinates round a direction, most at its centre: a "
         "cyclone's spiral.",
         {{"vector", A::field,
           "The coordinates to twist; unlinked, the view direction."},
          {"elevation", A::number,
           "The centre's height above the horizon, in degrees."},
          {"azimuth", A::number,
           "The centre's direction round the horizon, in degrees."},
          {"amount", A::number,
           "How far the centre turns, in whole turns; negative turns the "
           "other way."},
          {"radius", A::number,
           "How far the twist reaches from the centre, in degrees."}}},
        {"warp",
         Kind::warp,
         "Pushes coordinates about by noise, so a pattern read through them "
         "wobbles and tears.",
         {{"vector", A::field,
           "The coordinates to warp; unlinked, the view direction."},
          {"amount", A::number, "How far the coordinates are pushed."},
          {"scale", A::number,
           "How fine the pushing noise is: higher is choppier."},
          {"seed", A::number, "Picks a different pushing noise."}}},
        {"gradient_texture",
         Kind::gradient_texture,
         "Blender's Gradient Texture: a ramp along the coordinates -- "
         "linear, eased, diagonal, round a centre or out from it.",
         {{"vector", A::field,
           "Where to read the gradient; unlinked, the view direction."},
          {"gradient_type", A::word,
           "The gradient's shape: linear, quadratic, easing, diagonal, "
           "spherical, quadratic_sphere or radial."}}},
        {"wave",
         Kind::wave,
         "Blender's Wave Texture: bands or rings, bent by noise.",
         {{"vector", A::field,
           "Where to read the waves; unlinked, the view direction."},
          {"wave_type", A::word, "bands, or rings round an axis."},
          {"direction", A::word,
           "The axis the waves run along: x, y or z; diagonal (bands) or "
           "spherical (rings)."},
          {"profile", A::word, "The wave's shape: sine, saw or triangle."},
          {"scale", A::number, "How many waves: higher is closer together."},
          {"distortion", A::number, "How far noise bends the waves."},
          {"detail", A::number, "Octaves of the bending noise."},
          {"detail_scale", A::number, "How fine the bending noise is."},
          {"detail_roughness", A::number,
           "How strong each finer octave of the bending noise is."},
          {"phase", A::number, "Slides the waves along, in radians."}}},
        {"magic",
         Kind::magic,
         "Blender's Magic Texture: swirling psychedelic colour from nested "
         "sines.",
         {{"vector", A::field,
           "Where to read the pattern; unlinked, the view direction."},
          {"depth", A::number,
           "How many times the sines fold into each other: more is "
           "busier."},
          {"scale", A::number, "How small the pattern is."},
          {"distortion", A::number, "How strongly each fold bends."}}},
        {"checker",
         Kind::checker,
         "Blender's Checker Texture: two colours in a 3D checkerboard.",
         {{"vector", A::field,
           "Where to read the checks; unlinked, the view direction."},
          {"color1", A::color, "The first squares' colour."},
          {"color2", A::color, "The other squares' colour."},
          {"scale", A::number, "How many squares: higher is smaller."}}},
        {"brick",
         Kind::brick,
         "Blender's Brick Texture: rows of bricks in two colours with mortar "
         "between, read on the x and y of the coordinates.",
         {{"vector", A::field,
           "Where to read the bricks; unlinked, the view direction."},
          {"color1", A::color, "One end of the bricks' colours."},
          {"color2", A::color, "The other end of the bricks' colours."},
          {"mortar", A::color, "The mortar's colour."},
          {"scale", A::number, "How many bricks: higher is smaller."},
          {"mortar_size", A::number, "How wide the mortar is."},
          {"mortar_smooth", A::number,
           "How softly the bricks' edges blend into the mortar."},
          {"bias", A::number,
           "Leans each brick's colour toward Color 1 (below 0) or Color 2 "
           "(above)."},
          {"brick_width", A::number, "How long each brick is."},
          {"row_height", A::number, "How tall each row is."},
          {"offset", A::number,
           "How far every Offset Frequency-th row is shifted, as a share "
           "of a brick."},
          {"offset_frequency", A::number, "Which rows are shifted."},
          {"squash", A::number,
           "How much every Squash Frequency-th row's bricks are stretched."},
          {"squash_frequency", A::number, "Which rows are stretched."}}},
        {"white_noise",
         Kind::white_noise,
         "Blender's White Noise Texture: a random value for every point, "
         "with no pattern at all.",
         {{"vector", A::field,
           "Where to read the noise; unlinked, the view direction."}}},
        {"invert",
         Kind::invert,
         "Blender's Invert Color: each channel becomes one minus itself.",
         {{"fac", A::number,
           "How much of the inversion shows: 0 none, 1 all."},
          {"input", A::field, "The colour to invert."}}},
        {"gamma",
         Kind::gamma,
         "Blender's Gamma: raises each channel to a power.",
         {{"input", A::field, "The colour to adjust."},
          {"gamma", A::number,
           "The power: above 1 darkens the middle tones, below 1 lightens "
           "them."}}},
        {"bright_contrast",
         Kind::bright_contrast,
         "Blender's Brightness/Contrast.",
         {{"input", A::field, "The colour to adjust."},
          {"bright", A::number, "Added to every channel."},
          {"contrast", A::number,
           "Spreads the channels apart round the middle (above 0) or "
           "draws them together (below)."}}},
        {"rgb_to_bw",
         Kind::rgb_to_bw,
         "Blender's RGB to BW: a colour's luminance, as one number.",
         {{"input", A::field, "The colour."}}},
        {"blackbody",
         Kind::blackbody,
         "Blender's Blackbody: the colour of something glowing at a "
         "temperature -- candle orange at 1500 K, white near 6500 K, blue "
         "above.",
         {{"temperature", A::number, "The temperature, in kelvin."}}},
        {"wavelength",
         Kind::wavelength,
         "Blender's Wavelength: the colour of light of one wavelength, "
         "violet at 380 nm to deep red at 700.",
         {{"wavelength", A::number, "The wavelength, in nanometres."}}},
        {"vector_rotate",
         Kind::vector_rotate,
         "Blender's Vector Rotate: turns coordinates or a direction round "
         "an axis through a centre.",
         {{"vector", A::field,
           "The vector to turn; unlinked, the view direction."},
          {"rotation_type", A::word,
           "The axis: x, y (straight up) or z, or axis_angle round Axis."},
          {"center", A::color, "The point the turn is about."},
          {"axis", A::color, "The axis axis_angle turns round."},
          {"angle", A::number, "How far to turn, in degrees."},
          {"invert", A::number, "1 turns the other way."}}},
        {"background",
         Kind::background,
         "Blender's Background shader: the world's light, a colour times a "
         "strength, for the World Output's Surface.",
         {{"color", A::color, "The light's colour."},
          {"strength", A::number, "Multiplies the light."}}},
        {"emission",
         Kind::emission,
         "Blender's Emission shader: light of a colour and strength. In a "
         "world it is the same light as Background.",
         {{"color", A::color, "The light's colour."},
          {"strength", A::number, "Multiplies the light."}}},
        {"add_shader",
         Kind::add_shader,
         "Blender's Add Shader: two lights together.",
         {{"a", A::field, "One shader."}, {"b", A::field, "The other."}}},
        {"mix_shader",
         Kind::mix_shader,
         "Blender's Mix Shader: a blend of two lights.",
         {{"fac", A::number,
           "How much of the second shows: 0 is all the first, 1 all the "
           "second."},
          {"a", A::field, "The first shader."},
          {"b", A::field, "The second shader."}}},
        {"rgb_curves",
         Kind::rgb_curves,
         "Blender's RGB Curves: each channel mapped through a curve -- the "
         "combined curve C first, then the channel's own R, G or B.",
         {{"fac", A::number, "How much of the change shows: 0 none, 1 all."},
          {"input", A::color, "The colour to map."},
          {"curves", A::curve,
           "The four curves, c r g b, each its points [x, y] in 0..1."}}},
        {"float_curve",
         Kind::float_curve,
         "Blender's Float Curve: a value mapped through a curve.",
         {{"fac", A::number, "How much of the change shows: 0 none, 1 all."},
          {"input", A::number, "The value to map."},
          {"curve", A::curve, "The curve: its points [x, y] in 0..1."}}},
        {"reroute",
         Kind::reroute,
         "Blender's Reroute: a point a link passes through, to route it "
         "tidily. It changes nothing.",
         {{"input", A::field, "What passes through."}}},
        {"light_path",
         Kind::light_path,
         "Blender's Light Path, as a world sees it: whether the world is "
         "being looked at, behind the scene, or is lighting it. Mix by Is "
         "Camera Ray to show one sky and light by another.",
         {}},
    };
    return table;
}

const char *find_name(Kind kind);

const Spec *find_spec(std::string_view name) {
    for (const auto &spec : specs())
        if (name == spec.name)
            return &spec;
    return nullptr;
}

const char *find_name(Kind kind) {
    for (const auto &spec : specs())
        if (spec.kind == kind)
            return spec.name;
    return "";
}

// What each node type gives, first the output a link naming none reads.
struct Output {
    const char *name, *label;
    Socket socket;
    const char *doc;
};

// NOLINTNEXTLINE(readability-function-size)
const std::vector<Output> &outputs_of(std::string_view type) {
    using S = Socket;
    static const std::vector<Output> kSky{
        {"color", "Color", S::color, "The sky's light in each direction."}};
    static const std::vector<Output> kOver{
        {"color", "Color", S::color,
         "The input with this node's light drawn over it."}};
    static const std::vector<Output> kCoords{
        {"vector", "Vector", S::vector,
         "The coordinates, for a texture's Vector input."}};
    static const std::vector<Output> kResult{
        {"result", "Result", S::value, "The resulting number."}};
    static const std::vector<Output> kTexture{
        {"color", "Color", S::color, "The texture's colour."},
        {"fac", "Fac", S::value, "The texture as one number, 0..1."}};
    static const std::vector<Output> kNone;
    static const std::map<std::string_view, std::vector<Output>> kTable{
        {"sky", kSky},
        {"gradient", kSky},
        {"image", kSky},
        {"skybox", kSky},
        {"noise",
         {{"fac", "Fac", S::value, "The noise, 0..1."},
          {"color", "Color", S::color,
           "Three unrelated noises, one a channel; red is Fac."}}},
        {"voronoi",
         {{"distance", "Distance", S::value,
           "The distance to the nearest point, 0..1."},
          {"color", "Color", S::color, "A random colour for each cell."},
          {"position", "Position", S::vector,
           "Where the nearest point is, in the input's coordinates."}}},
        {"stars", kOver},
        {"clouds", kOver},
        {"cloud_volume", kOver},
        {"sun", kOver},
        {"moon", kOver},
        {"haze", kOver},
        {"lightning", kOver},
        {"color_ramp",
         {{"color", "Color", S::color,
           "The ramp's colour at the input's value."}}},
        {"elevation",
         {{"value", "Value", S::value,
           "0 straight down, 0.5 at the horizon, 1 straight up."}}},
        {"map_range", kResult},
        {"mix", {{"result", "Result", S::color, "A and B blended."}}},
        {"rgb", {{"color", "Color", S::color, "The colour."}}},
        {"output", kNone},
        {"direction",
         {{"vector", "Vector", S::vector,
           "The direction looked along, a unit vector."}}},
        {"value", {{"value", "Value", S::value, "The number."}}},
        {"math", {{"value", "Value", S::value, "The result."}}},
        {"vector_math",
         {{"vector", "Vector", S::vector, "The result, as a vector."},
          {"value", "Value", S::value,
           "The number dot, length and distance give; 0 for the others."}}},
        {"smoothstep", kResult},
        {"clamp", kResult},
        {"hsv", {{"color", "Color", S::color, "The adjusted colour."}}},
        {"separate",
         {{"x", "X", S::value, "The first channel: red, or x."},
          {"y", "Y", S::value, "The second channel: green, or y."},
          {"z", "Z", S::value, "The third channel: blue, or z."}}},
        {"combine",
         {{"color", "Color", S::color,
           "The three values as one colour or vector."}}},
        {"angle",
         {{"angle", "Angle", S::value,
           "The angle to the direction given, in degrees."}}},
        {"transform", kCoords},
        {"plane", kCoords},
        {"swirl", kCoords},
        {"warp", kCoords},
        {"gradient_texture", kTexture},
        {"wave", kTexture},
        {"magic", kTexture},
        {"checker", kTexture},
        {"brick", kTexture},
        {"white_noise",
         {{"value", "Value", S::value, "A random number, 0..1, per point."},
          {"color", "Color", S::color, "A random colour per point."}}},
        {"invert", {{"color", "Color", S::color, "The inverted colour."}}},
        {"gamma", {{"color", "Color", S::color, "The adjusted colour."}}},
        {"bright_contrast",
         {{"color", "Color", S::color, "The adjusted colour."}}},
        {"rgb_to_bw", {{"val", "Val", S::value, "The colour's luminance."}}},
        {"blackbody",
         {{"color", "Color", S::color,
           "The glow's colour, its luminance 1: multiply it by a "
           "strength."}}},
        {"wavelength", {{"color", "Color", S::color, "The light's colour."}}},
        {"vector_rotate",
         {{"vector", "Vector", S::vector, "The turned vector."}}},
        {"background",
         {{"background", "Background", S::shader, "The light."}}},
        {"emission", {{"emission", "Emission", S::shader, "The light."}}},
        {"add_shader",
         {{"shader", "Shader", S::shader, "The two lights together."}}},
        {"mix_shader",
         {{"shader", "Shader", S::shader, "The two lights blended."}}},
        {"rgb_curves", {{"color", "Color", S::color, "The mapped colour."}}},
        {"float_curve", {{"value", "Value", S::value, "The mapped value."}}},
        {"reroute",
         {{"output", "Output", S::color, "What the input gives, unchanged."}}},
        {"light_path",
         {{"is_camera_ray", "Is Camera Ray", S::value,
           "1 where the camera sees the world behind the scene; 0 where the "
           "world lights the scene (the panorama meshes are lit by, and "
           "every bounce in the path tracer)."}}},
    };
    const auto at = kTable.find(type);
    return at != kTable.end() ? at->second : kNone;
}

// What a parameter a link can feed expects: coordinates take vectors, the
// numbers a node reshapes take values, layers take colours.
Socket socket_of(std::string_view type, std::string_view key,
                 Accepts accepts) {
    if (key == "vector" || key == "offset" || key == "wind" ||
        key == "center" || key == "axis" || type == "vector_math")
        return Socket::vector;
    if ((type == "output" && key == "input") ||
        ((type == "add_shader" || type == "mix_shader") &&
         (key == "a" || key == "b")))
        return Socket::shader;
    const bool scalar_input =
        key == "input" &&
        (type == "color_ramp" || type == "map_range" || type == "smoothstep" ||
         type == "clamp" || type == "float_curve");
    if (accepts == Accepts::number || key == "fac" || type == "math" ||
        scalar_input)
        return Socket::value;
    return Socket::color;
}

using BlendFn = float (*)(float, float);
struct BlendMode {
    const char *name;
    BlendFn fn;
};
constexpr std::array<BlendMode, 8> kBlendModes{{
    {"mix", [](float, float b) { return b; }},
    {"add", [](float a, float b) { return a + b; }},
    {"multiply", [](float a, float b) { return a * b; }},
    {"screen", [](float a, float b) { return 1.F - (1.F - a) * (1.F - b); }},
    {"overlay",
     [](float a, float b) {
         return a < 0.5F ? 2.F * a * b : 1.F - 2.F * (1.F - a) * (1.F - b);
     }},
    {"subtract", [](float a, float b) { return a - b; }},
    {"darken", [](float a, float b) { return std::min(a, b); }},
    {"lighten", [](float a, float b) { return std::max(a, b); }},
}};
BlendFn blend_of(std::string_view name) {
    for (const auto &mode : kBlendModes)
        if (name == mode.name)
            return mode.fn;
    return nullptr;
}

} // namespace

Graph::Graph() = default;
Graph::Graph(const Graph &) = default;
Graph::Graph(Graph &&) noexcept = default;
Graph &Graph::operator=(const Graph &) = default;
Graph &Graph::operator=(Graph &&) noexcept = default;
Graph::~Graph() = default;

namespace {

[[noreturn]] void fail(const std::string &node, const std::string &message) {
    throw std::invalid_argument("world node \"" + node + "\": " + message);
}

std::optional<Color> color_of(const json::Value &v) {
    if (v.kind == json::Kind::number) {
        const auto f = static_cast<float>(v.number);
        return Color{f, f, f};
    }
    if (v.kind != json::Kind::array ||
        (v.items.size() != 3 && v.items.size() != 2))
        return std::nullopt;
    Color c{};
    for (std::size_t i = 0; i < v.items.size(); ++i) {
        if (v.items[i].kind != json::Kind::number)
            return std::nullopt;
        c[i] = static_cast<float>(v.items[i].number);
    }
    return c;
}

std::shared_ptr<const EnvironmentImage>
load(const std::filesystem::path &folder, const std::string &node,
     const json::Value &v) {
    if (v.kind != json::Kind::string || v.text.empty())
        fail(node, "a file path must be a non-empty string");
    std::filesystem::path path(v.text);
    if (path.is_relative())
        path = folder / path;
    // Kept while the file is unchanged: an editor reads the graph again on
    // every change, and an HDRI takes a while to decode.
    struct Cached {
        std::filesystem::file_time_type stamp;
        std::shared_ptr<const EnvironmentImage> image;
    };
    static std::mutex mutex;
    static std::map<std::filesystem::path, Cached> cache;
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    const std::lock_guard lock(mutex);
    if (const auto at = cache.find(path);
        at != cache.end() && !ec && at->second.stamp == stamp)
        return at->second.image;
    auto image =
        std::make_shared<const EnvironmentImage>(load_environment_image(path));
    if (!ec)
        cache[path] = {stamp, image};
    return image;
}

struct Reading {
    std::map<std::string, std::size_t, std::less<>> index;
    std::map<std::string, std::string, std::less<>> types;
    std::filesystem::path folder;
};

// A link that names no output, until every node has been read.
constexpr std::size_t kUnnamed = static_cast<std::size_t>(-1);

// "name", or "name:output".
Ref field_ref(const Reading &r, const std::string &node,
              const json::Value &v) {
    if (const auto at = r.index.find(v.text); at != r.index.end())
        return {at->second, kUnnamed};
    const auto link = parse_link(v.text);
    const auto at = r.index.find(link.node);
    if (at == r.index.end() || link.output.empty())
        fail(node, "input \"" + v.text + "\" names no node");
    const auto type = r.types.find(link.node);
    const auto &outs =
        outputs_of(type != r.types.end() ? type->second : std::string());
    std::string names;
    for (std::size_t o = 0; o < outs.size(); ++o) {
        if (link.output == outs[o].name)
            return {at->second, o};
        names += (names.empty() ? "" : ", ") + std::string(outs[o].name);
    }
    fail(node, "input \"" + v.text + "\": \"" + link.node +
                   "\" has no output \"" + link.output + "\"" +
                   (names.empty() ? "" : " (" + names + ")"));
}

// A link that names no output reads the first -- but a separate node's
// reads the channel the node chooses, as it did before it had three.
void name_outputs(std::vector<Graph::Node> &nodes) {
    for (auto &node : nodes)
        for (auto &[key, ref] : node.fields) {
            if (ref.output != kUnnamed)
                continue;
            ref.output = 0;
            const auto &from = nodes[ref.node];
            const auto channel = from.values.find("channel");
            if (from.kind == Kind::separate && channel != from.values.end())
                ref.output = channel->second.text == "y"   ? 1
                             : channel->second.text == "z" ? 2
                                                           : 0;
        }
    // A shader into anything but a Shader input is no link, as Blender
    // ignores one: the input keeps its own value.
    for (auto &node : nodes)
        std::erase_if(node.fields, [&](const auto &field) {
            const auto &[key, ref] = field;
            return output_socket(nodes[ref.node].kind, ref.output) ==
                       Socket::shader &&
                   param_socket(node.kind, key) != Socket::shader;
        });
}

void read_stops(Graph::Node &node, const json::Value &v) {
    for (const auto &stop : v.items) {
        const auto c = stop.kind == json::Kind::array && stop.items.size() == 2
                           ? color_of(stop.items[1])
                           : std::nullopt;
        if (!c || stop.items[0].kind != json::Kind::number)
            fail(node.name, "\"stops\" must be [[position, [r, g, b]], ...]");
        node.stops.emplace_back(static_cast<float>(stop.items[0].number), *c);
    }
    if (node.stops.empty())
        fail(node.name, "\"stops\" needs at least one stop");
    std::sort(node.stops.begin(), node.stops.end());
}

// A curve's points, [[x, y], ...], kept in 0..1 and put in order of x, as
// Blender's curve widget keeps them.
CurvePoints read_curve(const std::string &node, const std::string &key,
                       const json::Value &v) {
    CurvePoints points;
    const auto wrong = [&] {
        fail(node,
             "\"" + key + "\" must be [[x, y], ...], two points or more");
    };
    if (v.kind != json::Kind::array)
        wrong();
    for (const auto &p : v.items) {
        if (p.kind != json::Kind::array || p.items.size() != 2 ||
            p.items[0].kind != json::Kind::number ||
            p.items[1].kind != json::Kind::number)
            wrong();
        points.push_back(
            {std::clamp(static_cast<float>(p.items[0].number), 0.F, 1.F),
             std::clamp(static_cast<float>(p.items[1].number), 0.F, 1.F)});
    }
    if (points.size() < 2)
        wrong();
    std::stable_sort(points.begin(), points.end(),
                     [](const auto &a, const auto &b) { return a[0] < b[0]; });
    return points;
}

// A float curve's one curve, or RGB Curves' four by channel.
void read_curves(Graph::Node &node, const std::string &key,
                 const json::Value &v) {
    if (node.kind == Kind::float_curve) {
        node.curves.emplace(key, read_curve(node.name, key, v));
        return;
    }
    if (v.kind != json::Kind::object)
        fail(node.name, "\"" + key +
                            "\" must be {\"c\": [[x, y], ...], "
                            "\"r\": ..., \"g\": ..., \"b\": ...}");
    for (const auto &[channel, points] : v.members) {
        if (std::ranges::find_if(kCurveChannels, [&](const char *c) {
                return channel == c;
            }) == kCurveChannels.end())
            fail(node.name, "\"" + key + "\" has no channel \"" + channel +
                                "\" (c, r, g, b)");
        node.curves.emplace(
            channel, read_curve(node.name, key + "." + channel, points));
    }
}

void read_faces(const Reading &r, Graph::Node &node, const json::Value &v) {
    static constexpr std::array<const char *, 6> kFaces{"px", "nx", "py",
                                                        "ny", "pz", "nz"};
    if (v.kind != json::Kind::object)
        fail(node.name, "\"faces\" must name px, nx, py, ny, pz and nz");
    for (const char *face : kFaces) {
        const auto *path = v.get(face);
        if (path == nullptr)
            fail(node.name, std::string("\"faces\" has no \"") + face + "\"");
        node.images.push_back(load(r.folder, node.name, *path));
    }
}

// A number or a word; any number can be read from another node instead
// (on the GPU).
void read_value(const Reading &r, Graph::Node &node, bool number,
                const std::string &key, const json::Value &v) {
    if (number && v.kind == json::Kind::string) {
        node.fields.emplace(key, field_ref(r, node.name, v));
        return;
    }
    if (v.kind != (number ? json::Kind::number : json::Kind::string))
        fail(node.name, "\"" + key + "\" must be " +
                            (number ? "a number or a node's name" : "a word"));
    node.values.emplace(key, v);
}

void read_param(const Reading &r, Graph::Node &node, Accepts accepts,
                const std::string &key, const json::Value &v) {
    const auto wrong = [&](const char *what) {
        fail(node.name, "\"" + key + "\" must be " + what);
    };
    switch (accepts) {
    case Accepts::number:
    case Accepts::word:
        read_value(r, node, accepts == Accepts::number, key, v);
        return;
    case Accepts::color:
        if (v.kind == json::Kind::string)
            node.fields.emplace(key, field_ref(r, node.name, v));
        else if (const auto c = color_of(v))
            node.colors.emplace(key, *c);
        else
            wrong("[r, g, b] or a node's name");
        return;
    case Accepts::path:
        node.images.push_back(load(r.folder, node.name, v));
        return;
    case Accepts::stops:
        read_stops(node, v);
        return;
    case Accepts::curve:
        read_curves(node, key, v);
        return;
    case Accepts::faces:
        read_faces(r, node, v);
        return;
    case Accepts::field:
        if (v.kind != json::Kind::string)
            wrong("the name of a node");
        node.fields.emplace(key, field_ref(r, node.name, v));
        return;
    case Accepts::field_or_value:
        if (v.kind == json::Kind::string)
            node.fields.emplace(key, field_ref(r, node.name, v));
        else if (const auto c = color_of(v))
            node.colors.emplace(key, *c);
        else
            wrong("a node name, a number or [r, g, b]");
        return;
    }
}

std::string type_list() {
    std::string out;
    for (const auto &spec : specs())
        out += (out.empty() ? "" : ", ") + std::string(spec.name);
    return out;
}

Graph::Node read_node(const Reading &r, const std::string &name,
                      const json::Value &body) {
    const auto *type = body.get("type");
    const Spec *spec = type != nullptr ? find_spec(type->text) : nullptr;
    if (spec == nullptr)
        fail(name, "unknown or missing \"type\" (" + type_list() + ")");
    Graph::Node node;
    node.name = name;
    node.kind = spec->kind;
    for (const auto &[key, value] : body.members) {
        if (key == "type")
            continue;
        const auto param =
            std::find_if(spec->params.begin(), spec->params.end(),
                         [&](const Param &p) { return key == p.name; });
        if (param == spec->params.end())
            fail(name, "unknown parameter \"" + key + "\" for " + spec->name);
        read_param(r, node, param->accepts, key, value);
    }
    return node;
}

// A word parameter (a math node's op, a separate node's channel) is one
// its node knows.
void check_words(const Graph::Node &node) {
    for (const auto &[key, v] : node.values) {
        if (v.kind != json::Kind::string || key == "blend")
            continue;
        const auto words = word_choices(find_name(node.kind), key);
        if (!words.empty() && std::ranges::find(words, v.text) == words.end())
            fail(node.name, "unknown " + key + " \"" + v.text + "\"");
    }
}

// What a node needs beyond well-formed parameters.
void check_node(const Graph::Node &node) {
    if (node.kind == Kind::output && node.fields.contains("rotation"))
        fail(node.name, "global rotation requires a constant number");
    // An input left unlinked is black, as in Blender: an output, a ramp, a
    // map range or a mix may stand alone.
    if (node.kind == Kind::image && node.images.size() != 1)
        fail(node.name, "needs a \"path\"");
    if (node.kind == Kind::skybox && node.images.size() != 6 &&
        node.images.size() != 1)
        fail(node.name, "needs \"faces\" or a \"cross\" image");
    if (node.kind == Kind::color_ramp && node.stops.empty())
        fail(node.name, "needs \"stops\"");
    if (const auto word = node.values.find("blend");
        word != node.values.end() && blend_of(word->second.text) == nullptr)
        fail(node.name, "unknown blend \"" + word->second.text + "\"");
    check_words(node);
}

Graph order(std::vector<Graph::Node> nodes, std::size_t output) {
    std::vector<std::size_t> placed;
    std::vector<int> state(nodes.size(), 0);
    const auto visit = [&](auto &&self, std::size_t n) -> void {
        if (state[n] == 2)
            return;
        if (state[n] == 1)
            fail(nodes[n].name, "is part of a cycle");
        state[n] = 1;
        for (const auto &[key, ref] : nodes[n].fields)
            self(self, ref.node);
        state[n] = 2;
        placed.push_back(n);
    };
    for (std::size_t n = 0; n < nodes.size(); ++n)
        visit(visit, n);
    std::vector<std::size_t> position(nodes.size());
    for (std::size_t i = 0; i < placed.size(); ++i)
        position[placed[i]] = i;
    Graph graph;
    for (const auto n : placed) {
        auto node = std::move(nodes[n]);
        for (auto &[key, ref] : node.fields)
            ref.node = position[ref.node];
        graph.nodes.push_back(std::move(node));
    }
    graph.output = position[output];
    return graph;
}

} // namespace

std::vector<std::string> node_types() {
    std::vector<std::string> out;
    for (const auto &spec : specs())
        out.emplace_back(spec.name);
    return out;
}

std::vector<ParamInfo> node_params(std::string_view type) {
    std::vector<ParamInfo> out;
    if (const Spec *spec = find_spec(type))
        for (const auto &p : spec->params)
            out.push_back({p.name, static_cast<ParamKind>(p.accepts), p.doc,
                           socket_of(spec->name, p.name, p.accepts)});
    return out;
}

std::vector<OutputInfo> node_outputs(std::string_view type) {
    std::vector<OutputInfo> out;
    for (const auto &o : outputs_of(type))
        out.push_back({o.name, o.label, o.socket, o.doc});
    return out;
}

LinkRef parse_link(std::string_view text) {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos)
        return {std::string(text), {}};
    return {std::string(text.substr(0, colon)),
            std::string(text.substr(colon + 1))};
}

Socket param_socket(Kind kind, std::string_view key) {
    if (const Spec *spec = find_spec(find_name(kind)))
        for (const auto &p : spec->params)
            if (key == p.name)
                return socket_of(spec->name, key, p.accepts);
    return Socket::color;
}

const char *kind_name(Kind kind) { return find_name(kind); }

Socket output_socket(Kind kind, std::size_t output) {
    const auto &outs = outputs_of(find_name(kind));
    return output < outs.size() ? outs[output].socket : Socket::color;
}

std::string node_doc(std::string_view type) {
    const Spec *spec = find_spec(type);
    return spec != nullptr ? spec->doc : "";
}

std::vector<std::array<float, 4>> curve_handles(const CurvePoints &p) {
    const std::size_t n = p.size();
    if (n < 2)
        return {};
    using P = std::array<float, 2>;
    const auto length = [](float x, float y) {
        const float l = std::hypot(x, y);
        return l > 0.F ? l : 1.F;
    };
    // Blender's calchandle_curvemap: an auto handle lies along the sum of
    // the unit vectors from the previous point and to the next, a missing
    // neighbour mirrored from the other; each side a 2.5614th of the
    // distance to its neighbour against that sum.
    std::vector<P> left(n), right(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto &at = p[i];
        const P prev =
            i > 0 ? p[i - 1] : P{2.F * at[0] - p[1][0], 2.F * at[1] - p[1][1]};
        const P next = i + 1 < n ? p[i + 1]
                                 : P{2.F * at[0] - p[n - 2][0],
                                     2.F * at[1] - p[n - 2][1]};
        const float ax = at[0] - prev[0], ay = at[1] - prev[1];
        const float bx = next[0] - at[0], by = next[1] - at[1];
        const float la = length(ax, ay), lb = length(bx, by);
        const float tx = bx / lb + ax / la, ty = by / lb + ay / la;
        const float len = std::hypot(tx, ty) * 2.5614F;
        left[i] = right[i] = at;
        if (len != 0.F) {
            left[i] = {at[0] - tx * la / len, at[1] - ty * la / len};
            right[i] = {at[0] + tx * lb / len, at[1] + ty * lb / len};
        }
    }
    // With more than two points the ends' handles point at the next
    // point's handle, not its centre, kept their length
    // (curvemap_make_table).
    const auto aim = [](const P &from, P toward, float keep) {
        const float l = std::hypot(toward[0] - from[0], toward[1] - from[1]);
        return l > 1e-7F ? P{from[0] + (toward[0] - from[0]) * keep / l,
                             from[1] + (toward[1] - from[1]) * keep / l}
                         : from;
    };
    if (n > 2) {
        P toward = left[1];
        toward[0] = std::max(toward[0], p[0][0]);
        right[0] =
            aim(p[0], toward,
                std::hypot(right[0][0] - p[0][0], right[0][1] - p[0][1]));
        const auto &last = p[n - 1];
        toward = right[n - 2];
        toward[0] = std::min(toward[0], last[0]);
        left[n - 1] = aim(
            last, toward,
            std::hypot(left[n - 1][0] - last[0], left[n - 1][1] - last[1]));
    }
    std::vector<std::array<float, 4>> out(n - 1);
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const auto &a = p[i], &b = p[i + 1];
        P c1 = right[i], c2 = left[i + 1];
        // Shortened together, along their directions, until they fit the
        // segment's span: x then rises along it, one height for each x.
        const float span = b[0] - a[0];
        const float reach =
            std::max(c1[0] - a[0], 0.F) + std::max(b[0] - c2[0], 0.F);
        if (reach > span) {
            const float k = reach > 0.F ? span / reach : 0.F;
            c1 = {a[0] + (c1[0] - a[0]) * k, a[1] + (c1[1] - a[1]) * k};
            c2 = {b[0] + (c2[0] - b[0]) * k, b[1] + (c2[1] - b[1]) * k};
        }
        c1[0] = std::clamp(c1[0], a[0], b[0]);
        c2[0] = std::clamp(c2[0], c1[0], b[0]);
        out[i] = {c1[0], c1[1], c2[0], c2[1]};
    }
    return out;
}

namespace {

// A segment's height at `x`: the Bezier's parameter there found by
// halving, as the GLSL's w_bezier finds it.
float bezier(float x, std::array<float, 2> a, const std::array<float, 4> &c,
             std::array<float, 2> b) {
    float lo = 0.F, hi = 1.F;
    for (int k = 0; k < 20; ++k) {
        const float t = 0.5F * (lo + hi), u = 1.F - t;
        const float at = u * u * u * a[0] + 3.F * u * u * t * c[0] +
                         3.F * u * t * t * c[2] + t * t * t * b[0];
        (at < x ? lo : hi) = t;
    }
    const float t = 0.5F * (lo + hi), u = 1.F - t;
    return u * u * u * a[1] + 3.F * u * u * t * c[1] + 3.F * u * t * t * c[3] +
           t * t * t * b[1];
}

float curve_with(const CurvePoints &p,
                 const std::vector<std::array<float, 4>> &handles, float x) {
    if (p.empty())
        return x;
    if (x <= p.front()[0])
        return p.front()[1];
    for (std::size_t i = 1; i < p.size(); ++i)
        if (x <= p[i][0])
            return bezier(x, p[i - 1], handles[i - 1], p[i]);
    return p.back()[1];
}

} // namespace

float curve_at(const CurvePoints &points, float x) {
    return curve_with(points, curve_handles(points), x);
}

std::vector<std::string> blend_names() {
    std::vector<std::string> out;
    for (const auto &mode : kBlendModes)
        out.emplace_back(mode.name);
    return out;
}

Graph parse_graph(std::string_view text, const std::filesystem::path &folder) {
    const auto doc =
        flatten_groups(bypass_nodes(json::parse(text, "world graph")));
    const auto *nodes = doc.get("nodes");
    if (doc.kind != json::Kind::object || nodes == nullptr ||
        nodes->kind != json::Kind::object || nodes->members.empty())
        throw std::invalid_argument(
            "world graph: needs \"nodes\", an object of named nodes");
    Reading r;
    r.folder = folder;
    for (const auto &[name, body] : nodes->members) {
        if (!r.index.emplace(name, r.index.size()).second)
            fail(name, "is named twice");
        const auto *type = body.get("type");
        r.types.emplace(name, type != nullptr ? type->text : std::string());
    }
    std::vector<Graph::Node> parsed;
    std::optional<std::size_t> output;
    for (const auto &[name, body] : nodes->members) {
        if (body.kind != json::Kind::object)
            fail(name, "must be an object with a \"type\"");
        parsed.push_back(read_node(r, name, body));
        check_node(parsed.back());
        if (parsed.back().kind == Kind::output) {
            if (output)
                fail(name, "is a second output node; a graph has one");
            output = parsed.size() - 1;
        }
    }
    if (!output)
        throw std::invalid_argument("world graph: no node of type \"output\"");
    name_outputs(parsed);
    return order(std::move(parsed), *output);
}

// --- rendering ------------------------------------------------------------

std::array<std::uint8_t, 256> permutation(std::uint32_t seed) {
    std::array<std::uint8_t, 256> perm{};
    for (std::size_t i = 0; i < 256; ++i)
        perm[i] = static_cast<std::uint8_t>(i);
    std::uint32_t s = seed * 2654435761U + 1U;
    for (std::size_t i = 255; i > 0; --i) {
        s ^= s << 13U;
        s ^= s >> 17U;
        s ^= s << 5U;
        std::swap(perm[i], perm[s % (i + 1)]);
    }
    return perm;
}

namespace {

// A world-space direction (Y up) from elevation and azimuth in degrees:
// azimuth 0 looks along -Z, 90 along +X.
Vec3 toward(float elevation, float azimuth) {
    const float e = elevation * kDegrees, a = azimuth * kDegrees;
    return {std::cos(e) * std::sin(a), std::sin(e),
            -std::cos(e) * std::cos(a)};
}

float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross3(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 unit(Vec3 a) {
    const float l = std::sqrt(dot3(a, a));
    return l > 0.F ? Vec3{a.x / l, a.y / l, a.z / l} : a;
}
// `d` turned about `axis` (a unit vector) by `angle` radians.
Vec3 turn(Vec3 d, Vec3 axis, float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    const Vec3 x = cross3(axis, d);
    const float along = dot3(axis, d) * (1.F - c);
    return {d.x * c + x.x * s + axis.x * along,
            d.y * c + x.y * s + axis.y * along,
            d.z * c + x.z * s + axis.z * along};
}

// Improved Perlin noise, its permutation drawn from `seed`.
class Noise {
  public:
    explicit Noise(std::uint32_t seed) : perm_(permutation(seed)) {}
    // About -1..1.
    [[nodiscard]] float at(Vec3 p) const {
        const auto cell = [](float v) {
            return static_cast<int>(std::floor(v)) & 255;
        };
        const int xi = cell(p.x), yi = cell(p.y), zi = cell(p.z);
        const float x = p.x - std::floor(p.x), y = p.y - std::floor(p.y),
                    z = p.z - std::floor(p.z);
        const float u = fade(x), v = fade(y), w = fade(z);
        const auto h = [&](int a, int b, int c) {
            return perm_[(perm_[(perm_[a & 255] + b) & 255] + c) & 255];
        };
        const auto lerp = [](float t, float a, float b) {
            return a + t * (b - a);
        };
        const auto corner = [&](int dx, int dy, int dz) {
            return grad(h(xi + dx, yi + dy, zi + dz),
                        {x - static_cast<float>(dx),
                         y - static_cast<float>(dy),
                         z - static_cast<float>(dz)});
        };
        return lerp(w,
                    lerp(v, lerp(u, corner(0, 0, 0), corner(1, 0, 0)),
                         lerp(u, corner(0, 1, 0), corner(1, 1, 0))),
                    lerp(v, lerp(u, corner(0, 0, 1), corner(1, 0, 1)),
                         lerp(u, corner(0, 1, 1), corner(1, 1, 1))));
    }
    // Octaves summed, each finer by 2 and weaker by `roughness`; 0..1.
    [[nodiscard]] float fbm(Vec3 p, int octaves, float roughness) const {
        float sum = 0.F, amp = 1.F, norm = 0.F;
        for (int o = 0; o < octaves; ++o) {
            sum += amp * at(p);
            norm += amp;
            amp *= roughness;
            p = {p.x * 2.F + 17.1F, p.y * 2.F + 3.7F, p.z * 2.F + 11.3F};
        }
        return std::clamp(0.5F + 0.5F * sum / std::max(norm, 1e-6F), 0.F, 1.F);
    }

  private:
    std::array<std::uint8_t, 256> perm_{};
    static float fade(float t) {
        return t * t * t * (t * (t * 6.F - 15.F) + 10.F);
    }
    static float grad(std::uint8_t hash, Vec3 d) {
        const int h = hash & 15;
        const float u = h < 8 ? d.x : d.y;
        const float v = h < 4 ? d.y : (h == 12 || h == 14 ? d.x : d.z);
        return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
    }
};

std::uint32_t hash3(int x, int y, int z, std::uint32_t seed) {
    auto h = static_cast<std::uint32_t>(x) * 73856093U ^
             static_cast<std::uint32_t>(y) * 19349663U ^
             static_cast<std::uint32_t>(z) * 83492791U ^ seed * 2654435761U;
    h ^= h >> 13U;
    h *= 1274126177U;
    return h ^ (h >> 16U);
}
float unit_hash(std::uint32_t h) {
    return static_cast<float>(h & 0xFFFFFFU) / static_cast<float>(0xFFFFFF);
}

// Single scattering through a spherical atmosphere (Nishita 1993):
// Rayleigh for the blue, Mie for the haze round the sun.
struct Atmosphere {
    Vec3 sun;
    float air, dust, altitude, intensity;
    static constexpr float earth = 6360e3F, top = 6420e3F;

    // Distance along a ray from height `r0` (centre-relative point p) to
    // the sphere of `radius`; negative when it misses.
    static float reach(Vec3 p, Vec3 d, float radius) {
        const float b = dot3(p, d);
        const float c = dot3(p, p) - radius * radius;
        const float disc = b * b - c;
        if (disc < 0.F)
            return -1.F;
        const float root = std::sqrt(disc);
        return -b - root > 0.F ? -b - root : -b + root;
    }

    // Optical depth (Rayleigh, Mie) from p toward the sun; none when the
    // ground is in the way.
    [[nodiscard]] std::optional<std::array<float, 2>> to_sun(Vec3 p) const {
        if (reach(p, sun, earth) > 0.F && dot3(p, sun) < 0.F)
            return std::nullopt;
        const float length = reach(p, sun, top);
        constexpr int steps = 8;
        std::array<float, 2> depth{};
        for (int i = 0; i < steps; ++i) {
            const float t = (static_cast<float>(i) + 0.5F) * length / steps;
            const Vec3 q{p.x + sun.x * t, p.y + sun.y * t, p.z + sun.z * t};
            const float h = std::sqrt(dot3(q, q)) - earth;
            depth[0] += std::exp(-h / 8000.F) * length / steps;
            depth[1] += std::exp(-h / 1200.F) * length / steps;
        }
        return depth;
    }

    // The light scattered toward the eye along a view ray, before the
    // phase functions: Rayleigh and Mie sums per channel.
    struct Scattered {
        Color rayleigh{}, mie{};
    };
    [[nodiscard]] Scattered scatter(Vec3 d, const Color &beta_r,
                                    float beta_m) const {
        const Vec3 origin{0.F, earth + altitude, 0.F};
        const float ground = reach(origin, d, earth);
        const float length =
            ground > 0.F && d.y < 0.F ? ground : reach(origin, d, top);
        constexpr int steps = 16;
        Scattered sum;
        std::array<float, 2> depth{};
        for (int i = 0; i < steps; ++i) {
            const float t = (static_cast<float>(i) + 0.5F) * length / steps;
            const Vec3 p{origin.x + d.x * t, origin.y + d.y * t,
                         origin.z + d.z * t};
            const float h = std::sqrt(dot3(p, p)) - earth;
            const float hr = std::exp(-h / 8000.F) * length / steps;
            const float hm = std::exp(-h / 1200.F) * length / steps;
            depth[0] += hr;
            depth[1] += hm;
            const auto light = to_sun(p);
            if (!light)
                continue;
            for (std::size_t c = 0; c < 3; ++c) {
                const float a =
                    std::exp(-(beta_r[c] * (depth[0] + (*light)[0]) +
                               beta_m * 1.1F * (depth[1] + (*light)[1])));
                sum.rayleigh[c] += a * hr;
                sum.mie[c] += a * hm;
            }
        }
        return sum;
    }

    [[nodiscard]] Color radiance(Vec3 d) const {
        const Color beta_r{5.8e-6F * air, 13.5e-6F * air, 33.1e-6F * air};
        const float beta_m = 21e-6F * dust;
        const auto sum = scatter(d, beta_r, beta_m);
        const float mu = dot3(d, sun);
        const float phase_r = 3.F / (16.F * kPi) * (1.F + mu * mu);
        constexpr float g = 0.76F;
        const float phase_m =
            3.F / (8.F * kPi) * ((1.F - g * g) * (1.F + mu * mu)) /
            ((2.F + g * g) * std::pow(1.F + g * g - 2.F * g * mu, 1.5F));
        Color out{};
        for (std::size_t c = 0; c < 3; ++c)
            out[c] = intensity * (sum.rayleigh[c] * beta_r[c] * phase_r +
                                  sum.mie[c] * beta_m * phase_m);
        return out;
    }
};

// Volumetric clouds: a slab of 3D cloud between two altitudes over flat
// ground, ray-marched along each view direction with light marched toward
// the sun or moon at every sample (Schneider 2015, Horizon Zero Dawn's
// skies): billows shadow themselves, undersides go dark, thin edges toward
// the light glow, and a vortex can spiral overhead. Distances are metres;
// the eye is at the ground.
struct CloudVolume {
    const Noise &noise;
    Vec3 light;
    Color light_color, ambient;
    float base, top, feature, coverage, density, billow, warp;
    int detail;
    float swirl, swirl_radius;
    std::array<float, 2> swirl_centre;
    float absorb, forward, distance;
    int steps;
    float brightness;
    float contrast; // spreads the noise: banks and clear gaps, not a sheet

    // Cloud density at a point, 0 outside cloud.
    [[nodiscard]] float at(Vec3 p, int octaves) const {
        float x = p.x - swirl_centre[0], z = p.z - swirl_centre[1];
        if (swirl != 0.F) {
            const float r2 = (x * x + z * z) / (swirl_radius * swirl_radius);
            const float angle = swirl * 2.F * kPi * std::exp(-r2);
            const float c = std::cos(angle), s = std::sin(angle);
            const float tx = x * c - z * s;
            z = x * s + z * c;
            x = tx;
        }
        const float h = (p.y - base) / (top - base);
        // Rounded bottoms and tops that thin out.
        const float profile = std::clamp(h / 0.15F, 0.F, 1.F) *
                              std::clamp((1.F - h) / 0.4F, 0.F, 1.F);
        if (profile <= 0.F)
            return 0.F;
        Vec3 q{x / feature, p.y / feature, z / feature};
        if (warp > 0.F)
            q = {q.x + warp * noise.at({q.z, q.y + 4.1F, q.x}), q.y,
                 q.z + warp * noise.at({q.y + 7.7F, q.x, q.z})};
        // The shape is a map over the ground, so a column of sky is cloud
        // or clear all the way up -- 3D noise alone averages along a ray
        // into an even veil. 3D noise then frays the edges.
        float v = noise.fbm({q.x, 0.F, q.z}, std::max(octaves - 1, 1), 0.5F);
        v += (1.F - std::abs(2.F * v - 1.F) - v) * billow;
        v = 0.5F + (v - 0.5F) * contrast;
        v += (noise.fbm({q.x * 4.F, q.y * 4.F, q.z * 4.F}, 3, 0.55F) - 0.5F) *
             0.45F;
        return std::max(v * profile - (1.F - coverage), 0.F) * density;
    }

    // Light reaching a point through the cloud between it and the light.
    [[nodiscard]] float sunlight(Vec3 p) const {
        constexpr int samples = 5;
        const float span = (top - base) / std::max(light.y, 0.15F) / samples;
        float depth = 0.F;
        for (int j = 1; j <= samples; ++j) {
            const auto t = span * static_cast<float>(j);
            depth +=
                at({p.x + light.x * t, p.y + light.y * t, p.z + light.z * t},
                   2) *
                span;
        }
        // Beer's law, with the "powder" darkening of a cloud's sunlit edge
        // seen from the shadow side.
        return std::exp(-depth * absorb) *
               (1.F - std::exp(-depth * absorb * 2.F) * 0.5F);
    }

    static float henyey(float mu, float g) {
        return (1.F - g * g) /
               (4.F * kPi * std::pow(1.F + g * g - 2.F * g * mu, 1.5F));
    }

    // The background seen through the slab, with the cloud's light added.
    [[nodiscard]] Color march(Vec3 d, Color background, float jitter) const {
        if (d.y < 0.02F)
            return background;
        const float t0 = base / d.y,
                    t1 = std::min(top / d.y, t0 + 0.6F * distance);
        if (t0 > distance)
            return background;
        const float step = (t1 - t0) / static_cast<float>(steps);
        const float mu = dot3(d, light);
        const float phase =
            0.7F * henyey(mu, forward) + 0.3F * henyey(mu, -0.3F);
        float through = 1.F;
        Color light_sum{};
        for (int i = 0; i < steps && through > 0.01F; ++i) {
            const float t = t0 + (static_cast<float>(i) + jitter) * step;
            const Vec3 p{d.x * t, d.y * t, d.z * t};
            const float dens = at(p, detail);
            if (dens <= 0.F)
                continue;
            const float lit = sunlight(p) * phase * 12.F * brightness;
            const float h = std::clamp((p.y - base) / (top - base), 0.F, 1.F);
            const float absorbed = 1.F - std::exp(-dens * step);
            for (std::size_t k = 0; k < 3; ++k)
                light_sum[k] +=
                    through * absorbed *
                    (light_color[k] * lit + ambient[k] * (0.35F + 0.65F * h));
            through *= 1.F - absorbed;
        }
        // Far cloud fades into the background, as distance hazes it. Near
        // cloud does not fade at all: a bright moon behind it stays hidden.
        const float near =
            std::exp(-std::max(t0 / distance - 0.3F, 0.F) * 3.F);
        Color out{};
        for (std::size_t k = 0; k < 3; ++k)
            out[k] = background[k] * (1.F - (1.F - through) * near) +
                     light_sum[k] * near;
        return out;
    }
};

class Renderer {
  public:
    Renderer(const Graph &graph, std::uint32_t width, std::uint32_t height,
             bool camera = false)
        : graph_(graph), width_(width), height_(height),
          fields_(graph.nodes.size()), camera_(camera) {
        const auto &out = graph.nodes[graph.output];
        rotation_ = number(out, "rotation", 0.F);
        // Each texel's world direction, turned so the world rotates.
        const float c = std::cos(rotation_ * kDegrees);
        const float s = std::sin(rotation_ * kDegrees);
        dirs_.resize(static_cast<std::size_t>(width) * height);
        for (std::uint32_t y = 0; y < height; ++y)
            for (std::uint32_t x = 0; x < width; ++x) {
                const Vec3 d =
                    probe_to_world(equirect_direction(x, y, width, height));
                dirs_[static_cast<std::size_t>(y) * width + x] = {
                    d.x * c - d.z * s, d.y, d.x * s + d.z * c};
            }
    }

    std::vector<float> run() { return run(graph_.output, false); }
    // Up to node `last`, which reads its "input" as black when `bare`.
    std::vector<float> run(std::size_t last, bool bare) {
        bare_ = bare ? &graph_.nodes[last] : nullptr;
        for (std::size_t n = 0; n <= last; ++n)
            fields_[n] = evaluate(graph_.nodes[n]);
        return std::move(fields_[last]);
    }

  private:
    using Field = std::vector<float>;
    const Graph &graph_;
    std::uint32_t width_, height_;
    std::vector<Field> fields_;
    std::vector<Vec3> dirs_;
    float rotation_{};
    bool camera_ = false; // the world as camera rays see it
    const Graph::Node *bare_ = nullptr;

    [[nodiscard]] float number(const Graph::Node &node, std::string_view key,
                               float fallback) const {
        const auto at = node.values.find(key);
        return at == node.values.end() ? fallback
                                       : static_cast<float>(at->second.number);
    }
    [[nodiscard]] Color color(const Graph::Node &node, std::string_view key,
                              Color fallback) const {
        const auto at = node.colors.find(key);
        return at == node.colors.end() ? fallback : at->second;
    }
    [[nodiscard]] Field blank() const { return Field(dirs_.size() * 3, 0.F); }
    [[nodiscard]] Field fill(Color c) const {
        Field f(dirs_.size() * 3);
        for (std::size_t i = 0; i < dirs_.size(); ++i)
            std::copy(c.begin(), c.end(),
                      f.begin() + static_cast<std::ptrdiff_t>(i * 3));
        return f;
    }
    // A field input, its constant, or the fallback, as a field.
    [[nodiscard]] Field input(const Graph::Node &node, std::string_view key,
                              Color fallback) const {
        if (const auto at = node.fields.find(key);
            at != node.fields.end() && !(&node == bare_ && key == "input"))
            return linked(node, key, at->second);
        if (&node == bare_ && key == "input")
            return blank();
        return fill(color(node, key, fallback));
    }
    // A number parameter, or what is linked to it, as a field.
    [[nodiscard]] Field scalar(const Graph::Node &node, std::string_view key,
                               float fallback) const {
        if (const auto at = node.fields.find(key); at != node.fields.end())
            return linked(node, key, at->second);
        const float v = number(node, key, fallback);
        return fill({v, v, v});
    }
    // The output a link reads, converted for the parameter as Blender
    // converts between sockets: into a Value, a colour gives its luminance
    // and a vector the average of its components.
    [[nodiscard]] Field linked(const Graph::Node &node, std::string_view key,
                               Ref ref) const {
        const auto &from = graph_.nodes[ref.node];
        Field f = ref.output == 0              ? fields_[ref.node]
                  : from.kind == Kind::noise   ? noise(from, ref.output)
                  : from.kind == Kind::voronoi ? voronoi(from, ref.output)
                                               : primitive(from, ref.output);
        const Socket have = output_socket(from.kind, ref.output);
        if (param_socket(node.kind, key) != Socket::value ||
            have == Socket::value)
            return f;
        for (std::size_t i = 0; i + 2 < f.size(); i += 3) {
            const float v =
                have == Socket::color
                    ? 0.2126F * f[i] + 0.7152F * f[i + 1] + 0.0722F * f[i + 2]
                    : (f[i] + f[i + 1] + f[i + 2]) / 3.F;
            f[i] = f[i + 1] = f[i + 2] = v;
        }
        return f;
    }
    // Runs fn(texel, direction) -> Color for every texel, into a field.
    template <class Fn> Field each(Fn &&fn) const {
        Field f(dirs_.size() * 3);
        detail::parallel_for(
            height_, 4, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin * width_; i < end * width_; ++i) {
                    const Color c = fn(i, dirs_[i]);
                    std::copy(c.begin(), c.end(),
                              f.begin() + static_cast<std::ptrdiff_t>(i * 3));
                }
            });
        return f;
    }

    // One case per node type.
    // NOLINTNEXTLINE(readability-function-size)
    Field evaluate(const Graph::Node &node) const {
        switch (node.kind) {
        case Kind::sky:
            return sky(node);
        case Kind::gradient:
            return gradient(node);
        case Kind::image:
            return resample_environment(
                *node.images.front(), width_, height_,
                (number(node, "rotation", 0.F) + rotation_) * kDegrees,
                number(node, "strength", 1.F));
        case Kind::skybox:
            return skybox(node);
        case Kind::noise:
            return noise(node);
        case Kind::voronoi:
            return voronoi(node);
        case Kind::stars:
            return stars(node);
        case Kind::clouds:
            return clouds(node);
        case Kind::sun:
            return sun(node);
        case Kind::moon:
            return moon(node);
        case Kind::haze:
            return haze(node);
        case Kind::lightning:
            return lightning(node);
        case Kind::cloud_volume:
            return cloud_volume(node);
        case Kind::color_ramp:
            return color_ramp(node);
        case Kind::elevation:
            return each([](std::size_t, Vec3 d) {
                const float e = 0.5F + 0.5F * d.y;
                return Color{e, e, e};
            });
        case Kind::map_range:
            return primitive(node);
        case Kind::mix:
            return mix(node);
        case Kind::rgb:
            return input(node, "color", {0.F, 0.F, 0.F});
        case Kind::direction:
        case Kind::value:
        case Kind::math:
        case Kind::vector_math:
        case Kind::smoothstep:
        case Kind::clamp:
        case Kind::hsv:
        case Kind::separate:
        case Kind::combine:
        case Kind::angle:
        case Kind::transform:
        case Kind::plane:
        case Kind::swirl:
        case Kind::warp:
        case Kind::gradient_texture:
        case Kind::wave:
        case Kind::magic:
        case Kind::checker:
        case Kind::brick:
        case Kind::white_noise:
        case Kind::invert:
        case Kind::gamma:
        case Kind::bright_contrast:
        case Kind::rgb_to_bw:
        case Kind::blackbody:
        case Kind::wavelength:
        case Kind::vector_rotate:
            return primitive(node);
        case Kind::background:
        case Kind::emission: {
            Field f = input(node, "color",
                            node.kind == Kind::background
                                ? Color{0.05F, 0.05F, 0.05F}
                                : Color{1.F, 1.F, 1.F});
            const auto strength = scalar(node, "strength", 1.F);
            for (std::size_t i = 0; i < f.size(); ++i)
                f[i] *= strength[i];
            return f;
        }
        case Kind::add_shader: {
            Field f = input(node, "a", {0.F, 0.F, 0.F});
            const Field b = input(node, "b", {0.F, 0.F, 0.F});
            for (std::size_t i = 0; i < f.size(); ++i)
                f[i] += b[i];
            return f;
        }
        case Kind::mix_shader: {
            Field f = input(node, "a", {0.F, 0.F, 0.F});
            const Field b = input(node, "b", {0.F, 0.F, 0.F});
            const auto fac = scalar(node, "fac", 0.5F);
            for (std::size_t i = 0; i < f.size(); ++i)
                f[i] += (b[i] - f[i]) * std::clamp(fac[i], 0.F, 1.F);
            return f;
        }
        case Kind::reroute: // bypassed before a graph is read
            return blank();
        case Kind::light_path:
            return fill(Color{camera_ ? 1.F : 0.F, camera_ ? 1.F : 0.F,
                              camera_ ? 1.F : 0.F});
        case Kind::rgb_curves:
            return rgb_curves(node);
        case Kind::float_curve:
            return float_curve(node);
        case Kind::output: {
            Field f = input(node, "input", {0.F, 0.F, 0.F});
            const auto strength = scalar(node, "strength", 1.F);
            for (std::size_t i = 0; i < f.size(); ++i)
                f[i] = std::max(f[i] * strength[i], 0.F);
            return f;
        }
        }
        return blank();
    }

    // Resolve linked sockets once per node; each pixel then reads its own
    // values. All field storage is immutable during the parallel evaluation.
    Field primitive(const Graph::Node &node, std::size_t output = 0) const {
        std::map<std::string_view, Field, std::less<>> args;
        for (const auto &[key, ref] : node.fields)
            args.emplace(key, linked(node, key, ref));
        const auto word = [&](std::string_view key, const char *fallback) {
            const auto at = node.values.find(key);
            return at == node.values.end() ? std::string(fallback)
                                           : at->second.text;
        };
        const auto op = word("op", "add");
        const auto mode = word("gradient_type", "linear");
        const auto profile = word("profile", "sine");
        const auto direction = word("direction", "x");
        const auto rotation_type = word("rotation_type", "axis_angle");
        const auto wave_type = word("wave_type", "bands");
        const auto clamp_type = word("clamp_type", "minmax");
        const Noise perlin(
            static_cast<std::uint32_t>(number(node, "seed", 0.F)));
        const auto gray = [](float v) { return Color{v, v, v}; };
        const auto vector = [](Color c) { return Vec3{c[0], c[1], c[2]}; };
        const auto triple = [](Vec3 v) { return Color{v.x, v.y, v.z}; };
        Field result = each([&](std::size_t i, Vec3 d) -> Color {
            const auto at = [&](std::string_view key, Color fallback) {
                if (const auto arg = args.find(key); arg != args.end()) {
                    const auto &f = arg->second;
                    return Color{f[i * 3], f[i * 3 + 1], f[i * 3 + 2]};
                }
                if (const auto c = node.colors.find(key);
                    c != node.colors.end())
                    return c->second;
                return gray(number(node, key, fallback[0]));
            };
            const auto num = [&](std::string_view key, float fallback) {
                return at(key, gray(fallback))[0];
            };
            // Preserve a colour/vector fallback, rather than replicating red.
            const auto col = [&](std::string_view key, Color fallback) {
                if (!args.contains(key) && !node.colors.contains(key) &&
                    !node.values.contains(key))
                    return fallback;
                return at(key, fallback);
            };
            const Color input = col("input", {0.F, 0.F, 0.F});
            const Color a = col("a", {0.F, 0.F, 0.F}),
                        b = col("b", {0.F, 0.F, 0.F});
            const Vec3 p = vector(col("vector", triple(d)));
            const auto scaled = [&](float fallback) {
                const float s = num("scale", fallback);
                return Vec3{p.x * s, p.y * s, p.z * s};
            };
            switch (node.kind) {
            case Kind::direction:
                return triple(d);
            case Kind::value:
                return gray(num("value", 0.F));
            case Kind::math: {
                Color c{};
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] = cpu::math(op, a[k], b[k]);
                return c;
            }
            case Kind::vector_math: {
                const Vec3 av = vector(a), bv = vector(b);
                if (output == 1 && op != "dot" && op != "length" &&
                    op != "distance")
                    return gray(0.F);
                if (op == "dot")
                    return gray(dot3(av, bv));
                if (op == "length")
                    return gray(std::sqrt(dot3(av, av)));
                if (op == "distance") {
                    const Vec3 q{av.x - bv.x, av.y - bv.y, av.z - bv.z};
                    return gray(std::sqrt(dot3(q, q)));
                }
                if (op == "cross")
                    return triple(cross3(av, bv));
                if (op == "normalize")
                    return triple(unit(av));
                Color c{};
                const auto normal = unit(bv);
                const float reflect = 2.F * dot3(av, normal);
                const float project =
                    dot3(av, bv) / std::max(dot3(bv, bv), 1e-9F);
                const Color n = triple(normal);
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] = op == "scale"     ? a[k] * b[0]
                           : op == "reflect" ? a[k] - reflect * n[k]
                           : op == "project" ? b[k] * project
                                             : cpu::math(op, a[k], b[k]);
                return c;
            }
            case Kind::smoothstep: {
                Color c{};
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] = cpu::smooth(num("from", 0.F), num("to", 1.F),
                                       input[k]);
                return c;
            }
            case Kind::clamp: {
                float lo = num("min", 0.F), hi = num("max", 1.F);
                if (clamp_type == "range" && lo > hi)
                    std::swap(lo, hi);
                Color c = input;
                for (auto &v : c)
                    v = std::min(std::max(v, lo), hi);
                return c;
            }
            case Kind::map_range: {
                const float a0 = num("from_min", 0.F),
                            a1 = num("from_max", 1.F);
                const float b0 = num("to_min", 0.F), b1 = num("to_max", 1.F);
                const float span = a0 == a1 ? 1.F : a1 - a0;
                const bool clamp = num("clamp", 1.F) > 0.5F;
                const auto how = word("interpolation", "linear");
                Color c{};
                for (std::size_t k = 0; k < 3; ++k) {
                    float t = (input[k] - a0) / span;
                    if (how != "linear" || clamp)
                        t = std::clamp(t, 0.F, 1.F);
                    if (how == "stepped") {
                        const float steps = std::max(num("steps", 4.F), 1.F);
                        t = std::floor(t * (steps + 1.F)) / steps;
                    } else if (how == "smoothstep")
                        t = t * t * (3.F - 2.F * t);
                    else if (how == "smootherstep")
                        t = t * t * t * (t * (6.F * t - 15.F) + 10.F);
                    c[k] = b0 + (b1 - b0) * t;
                    if (clamp)
                        c[k] = std::clamp(c[k], std::min(b0, b1),
                                          std::max(b0, b1));
                }
                return c;
            }
            case Kind::hsv:
                return cpu::hsv(input, num("hue", 0.F), num("saturation", 1.F),
                                num("value", 1.F));
            case Kind::separate:
                return gray(input[std::min<std::size_t>(output, 2)]);
            case Kind::combine:
                return {num("r", 0.F), num("g", 0.F), num("b", 0.F)};
            case Kind::angle:
                return gray(
                    std::acos(std::clamp(dot3(d, toward(num("elevation", 90.F),
                                                        num("azimuth", 0.F))),
                                         -1.F, 1.F)) /
                    kDegrees);
            case Kind::transform: {
                const float yaw = num("turn", 0.F) * kDegrees,
                            pitch = num("tilt", 0.F) * kDegrees;
                const Vec3 q{p.x * std::cos(yaw) - p.z * std::sin(yaw), p.y,
                             p.x * std::sin(yaw) + p.z * std::cos(yaw)};
                const float s = num("scale", 1.F);
                const auto offset = col("offset", {0.F, 0.F, 0.F});
                return {q.x * s + offset[0],
                        (q.y * std::cos(pitch) - q.z * std::sin(pitch)) * s +
                            offset[1],
                        (q.y * std::sin(pitch) + q.z * std::cos(pitch)) * s +
                            offset[2]};
            }
            case Kind::plane: {
                const float f = num("height", 1.F) / std::max(p.y, 0.02F);
                return {p.x * f, 0.F, p.z * f};
            }
            case Kind::swirl: {
                const auto axis =
                    toward(num("elevation", 90.F), num("azimuth", 0.F));
                const float from =
                    std::acos(std::clamp(dot3(p, axis), -1.F, 1.F));
                const float t = std::clamp(
                    1.F -
                        from / (std::max(num("radius", 60.F), 1.F) * kDegrees),
                    0.F, 1.F);
                return triple(
                    turn(p, axis, num("amount", 0.F) * 2.F * kPi * t * t));
            }
            case Kind::warp: {
                const auto q = scaled(2.F);
                const float amount = num("amount", 0.3F);
                return {
                    p.x + amount * perlin.at({q.x + 5.2F, q.y + 1.3F, q.z}),
                    p.y + amount *
                              perlin.at({q.x + 9.1F, q.y + 4.7F, q.z + 2.3F}),
                    p.z + amount *
                              perlin.at({q.x + 1.7F, q.y + 8.3F, q.z + 6.1F})};
            }
            case Kind::noise: {
                const auto sample_noise = [&](Vec3 coord) {
                    const float s = num("scale", 4.F),
                                warp = num("distortion", 0.F);
                    Vec3 q{coord.x * s, coord.y * s, coord.z * s};
                    if (warp > 0.F)
                        q = {q.x + warp * perlin.at({q.y, q.z, q.x}),
                             q.y + warp * perlin.at({q.z, q.x, q.y}), q.z};
                    const float v =
                        perlin.fbm(q,
                                   static_cast<int>(std::clamp(
                                       num("detail", 5.F), 1.F, 12.F)),
                                   num("roughness", 0.5F));
                    return v + (1.F - std::abs(2.F * v - 1.F) - v) *
                                   std::clamp(num("billow", 0.F), 0.F, 1.F);
                };
                const float v = sample_noise(p);
                return output == 0 ? gray(v)
                                   : Color{v,
                                           sample_noise({p.x + kNoiseG[0],
                                                         p.y + kNoiseG[1],
                                                         p.z + kNoiseG[2]}),
                                           sample_noise({p.x + kNoiseB[0],
                                                         p.y + kNoiseB[1],
                                                         p.z + kNoiseB[2]})};
            }
            case Kind::gradient_texture: {
                float v = p.x;
                if (mode == "quadratic")
                    v = std::pow(std::max(p.x, 0.F), 2.F);
                else if (mode == "easing")
                    v = cpu::smooth(0.F, 1.F, p.x);
                else if (mode == "diagonal")
                    v = (p.x + p.y) * 0.5F;
                else if (mode == "spherical" || mode == "quadratic_sphere") {
                    v = std::max(0.999999F - std::sqrt(dot3(p, p)), 0.F);
                    if (mode == "quadratic_sphere")
                        v *= v;
                } else if (mode == "radial")
                    v = std::atan2(p.y, p.x) / (2.F * kPi) + 0.5F;
                return gray(std::clamp(v, 0.F, 1.F));
            }
            case Kind::wave: {
                const float s = num("scale", 5.F) * 0.999999F;
                const Vec3 q{(p.x + 0.000001F) * s, (p.y + 0.000001F) * s,
                             (p.z + 0.000001F) * s};
                float phase{};
                if (wave_type == "rings") {
                    const Vec3 r{direction == "x" ? 0.F : q.x,
                                 direction == "y" ? 0.F : q.y,
                                 direction == "z" ? 0.F : q.z};
                    phase = std::sqrt(dot3(r, r)) * 20.F;
                } else
                    phase = direction == "x"   ? q.x * 20.F
                            : direction == "y" ? q.y * 20.F
                            : direction == "z" ? q.z * 20.F
                                               : (q.x + q.y + q.z) * 10.F;
                phase += num("phase", 0.F);
                const float ds = num("detail_scale", 1.F);
                phase += num("distortion", 0.F) *
                         (perlin.fbm({q.x * ds, q.y * ds, q.z * ds},
                                     static_cast<int>(std::clamp(
                                         num("detail", 2.F), 1.F, 12.F)),
                                     num("detail_roughness", 0.5F)) *
                              2.F -
                          1.F);
                if (profile == "sine")
                    return gray(0.5F + 0.5F * std::sin(phase - kPi * 0.5F));
                phase /= 2.F * kPi;
                return gray(profile == "saw"
                                ? cpu::fract(phase)
                                : std::abs(phase - std::floor(phase + 0.5F)) *
                                      2.F);
            }
            case Kind::magic: {
                const auto q = scaled(5.F);
                float x = std::sin((q.x + q.y + q.z) * 5.F),
                      y = std::cos((-q.x + q.y - q.z) * 5.F),
                      z = -std::cos((-q.x - q.y + q.z) * 5.F);
                const int depth =
                    static_cast<int>(std::clamp(num("depth", 2.F), 0.F, 10.F));
                const float f = num("distortion", 1.F);
                if (depth > 0) {
                    x *= f;
                    y *= f;
                    z *= f;
                    y = -std::cos(x - y + z) * f;
                }
                if (depth > 1)
                    x = std::cos(x - y - z) * f;
                if (depth > 2)
                    z = std::sin(-x - y - z) * f;
                if (depth > 3)
                    x = -std::cos(-x + y - z) * f;
                if (depth > 4)
                    y = -std::sin(-x + y + z) * f;
                if (depth > 5)
                    y = -std::cos(-x + y + z) * f;
                if (depth > 6)
                    x = std::cos(x + y + z) * f;
                if (depth > 7)
                    z = std::sin(x + y - z) * f;
                if (depth > 8)
                    x = -std::cos(-x - y + z) * f;
                if (depth > 9)
                    y = -std::sin(x - y + z) * f;
                if (f != 0.F) {
                    x /= f * 2.F;
                    y /= f * 2.F;
                    z /= f * 2.F;
                }
                const Color c{0.5F - x, 0.5F - y, 0.5F - z};
                return output == 0 ? c : gray((c[0] + c[1] + c[2]) / 3.F);
            }
            case Kind::checker: {
                auto q = scaled(5.F);
                const bool x =
                    std::fmod(
                        std::abs(std::floor((q.x + 0.000001F) * 0.999999F)),
                        2.F) == 1.F;
                const bool y =
                    std::fmod(
                        std::abs(std::floor((q.y + 0.000001F) * 0.999999F)),
                        2.F) == 1.F;
                const bool z =
                    std::fmod(
                        std::abs(std::floor((q.z + 0.000001F) * 0.999999F)),
                        2.F) == 1.F;
                const float v = ((x == y) == z) ? 1.F : 0.F;
                if (output != 0)
                    return gray(v);
                const auto c1 = col("color1", {0.8F, 0.8F, 0.8F}),
                           c2 = col("color2", {0.2F, 0.2F, 0.2F});
                return v == 1.F ? c1 : c2;
            }
            case Kind::brick: {
                const auto q = scaled(5.F);
                const float rh = std::max(num("row_height", 0.25F), 1e-3F),
                            row = std::floor(q.y / rh);
                float bw = num("brick_width", 0.5F), off = 0.F;
                const float of = std::floor(num("offset_frequency", 2.F)),
                            sf = std::floor(num("squash_frequency", 2.F));
                if (of > 0.F && sf > 0.F) {
                    if (cpu::modulo(row, sf) == 0.F)
                        bw *= num("squash", 1.F);
                    if (cpu::modulo(row, of) == 0.F)
                        off = bw * num("offset", 0.5F);
                }
                bw = std::max(bw, 1e-6F);
                const float brick = std::floor((q.x + off) / bw),
                            x = q.x + off - bw * brick, y = q.y - rh * row;
                const float tint = std::clamp(
                    unit_hash(hash3(static_cast<int>(row),
                                    static_cast<int>(brick), 0, 7U)) +
                        num("bias", 0.F),
                    0.F, 1.F);
                const float edge = std::min({x, y, bw - x, rh - y}),
                            ms = num("mortar_size", 0.02F),
                            sm = num("mortar_smooth", 0.1F);
                const float mortar =
                    edge >= ms  ? 0.F
                    : sm == 0.F ? 1.F
                                : cpu::smooth(0.F, sm, 1.F - edge / ms);
                if (output != 0)
                    return gray(mortar);
                const auto c1 = col("color1", {0.8F, 0.8F, 0.8F}),
                           c2 = col("color2", {0.2F, 0.2F, 0.2F}),
                           m = col("mortar", {0.F, 0.F, 0.F});
                Color c{};
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] = (c1[k] + (c2[k] - c1[k]) * tint) * (1.F - mortar) +
                           m[k] * mortar;
                return c;
            }
            case Kind::white_noise: {
                const auto hash_at = [&](std::uint32_t k) {
                    auto h = std::bit_cast<std::uint32_t>(p.x) * 73856093U ^
                             std::bit_cast<std::uint32_t>(p.y) * 19349663U ^
                             std::bit_cast<std::uint32_t>(p.z) * 83492791U ^
                             k * 2654435761U;
                    h ^= h >> 13U;
                    h *= 1274126177U;
                    return unit_hash(h ^ (h >> 16U));
                };
                return output == 0 ? gray(hash_at(0))
                                   : Color{hash_at(1), hash_at(2), hash_at(3)};
            }
            case Kind::invert: {
                Color c{};
                const float f = num("fac", 1.F);
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] = input[k] + (1.F - 2.F * input[k]) * f;
                return c;
            }
            case Kind::gamma: {
                Color c{};
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] =
                        std::pow(std::max(input[k], 0.F), num("gamma", 1.F));
                return c;
            }
            case Kind::bright_contrast: {
                Color c{};
                const float bright = num("bright", 0.F),
                            contrast = num("contrast", 0.F);
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] = std::max((1.F + contrast) * input[k] + bright -
                                        contrast * 0.5F,
                                    0.F);
                return c;
            }
            case Kind::rgb_to_bw:
                return gray(0.2126F * input[0] + 0.7152F * input[1] +
                            0.0722F * input[2]);
            case Kind::blackbody:
                return cpu::blackbody(num("temperature", 1500.F));
            case Kind::wavelength:
                return cpu::wavelength(num("wavelength", 500.F));
            case Kind::vector_rotate: {
                const auto center = col("center", {0.F, 0.F, 0.F});
                const auto axis = rotation_type == "x"   ? Color{1.F, 0.F, 0.F}
                                  : rotation_type == "y" ? Color{0.F, 1.F, 0.F}
                                  : rotation_type == "z"
                                      ? Color{0.F, 0.F, 1.F}
                                      : col("axis", {0.F, 1.F, 0.F});
                const Vec3 av = vector(axis);
                if (dot3(av, av) < 1e-18F)
                    return triple(p);
                const auto q =
                    turn({p.x - center[0], p.y - center[1], p.z - center[2]},
                         unit(av),
                         num("angle", 0.F) * kDegrees *
                             (num("invert", 0.F) > 0.5F ? -1.F : 1.F));
                return {q.x + center[0], q.y + center[1], q.z + center[2]};
            }
            default:
                return {0.F, 0.F, 0.F};
            }
        });
        for (auto &v : result)
            if (!std::isfinite(v))
                v = 0.F;
        return result;
    }

    Field sky(const Graph::Node &node) const {
        const Atmosphere air{toward(number(node, "sun_elevation", 30.F),
                                    number(node, "sun_azimuth", 45.F)),
                             number(node, "air", 1.F),
                             number(node, "dust", 1.F),
                             number(node, "altitude", 200.F),
                             number(node, "sun_intensity", 20.F)};
        const Color ground = color(node, "ground", {0.12F, 0.11F, 0.1F});
        const float disc =
            std::cos(number(node, "sun_size", 0.53F) * 0.5F * kDegrees);
        return each([&](std::size_t, Vec3 d) {
            Color c = air.radiance(d);
            if (d.y < 0.F) {
                // The ground, lit by the sun and the sky above it, under the
                // haze between it and the eye.
                const float lit =
                    std::max(air.sun.y, 0.F) * air.intensity * 0.05F + 0.15F;
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] += ground[k] * lit * std::min(1.F, -d.y * 8.F);
            } else if (dot3(d, air.sun) > disc) {
                // The disc, dimmed by the air in front of it.
                const auto depth =
                    air.to_sun(Vec3{0.F, Atmosphere::earth + 200.F, 0.F});
                for (std::size_t k = 0; k < 3; ++k)
                    c[k] +=
                        air.intensity * 2000.F *
                        (depth
                             ? std::exp(-(std::array<float, 3>{
                                              5.8e-6F, 13.5e-6F, 33.1e-6F}[k] *
                                              air.air * (*depth)[0] +
                                          21e-6F * air.dust * (*depth)[1]))
                             : 0.F);
            }
            return c;
        });
    }

    Field gradient(const Graph::Node &node) const {
        const Color zenith = color(node, "zenith", {0.11F, 0.18F, 0.34F});
        const Color horizon = color(node, "horizon", {0.62F, 0.66F, 0.74F});
        const Color ground = color(node, "ground", {0.15F, 0.14F, 0.13F});
        const float sharp = std::max(number(node, "sharpness", 0.55F), 0.01F);
        return each([&](std::size_t, Vec3 d) {
            const Color &far = d.y >= 0.F ? zenith : ground;
            const float t = std::pow(std::abs(d.y), sharp);
            Color c{};
            for (std::size_t k = 0; k < 3; ++k)
                c[k] = horizon[k] + (far[k] - horizon[k]) * t;
            return c;
        });
    }

    // Six faces, or one image laid out as a horizontal cross: +Y over the
    // second column, then -X +Z +X -Z across, -Y under.
    // Which cube face a direction falls on (+X -X +Y -Y +Z -Z, the OpenGL
    // cube-map convention) and where on it, 0..1 across and down.
    struct FacePoint {
        std::size_t face;
        float u, v;
    };
    static FacePoint cube_face(Vec3 d) {
        const float ax = std::abs(d.x), ay = std::abs(d.y), az = std::abs(d.z);
        FacePoint f{};
        float m{};
        if (ax >= ay && ax >= az) {
            f = {d.x > 0.F ? 0U : 1U, d.x > 0.F ? -d.z : d.z, -d.y};
            m = ax;
        } else if (ay >= az) {
            f = {d.y > 0.F ? 2U : 3U, d.x, d.y > 0.F ? d.z : -d.z};
            m = ay;
        } else {
            f = {d.z > 0.F ? 4U : 5U, d.z > 0.F ? d.x : -d.x, -d.y};
            m = az;
        }
        return {f.face, 0.5F * (f.u / m + 1.F), 0.5F * (f.v / m + 1.F)};
    }

    Field skybox(const Graph::Node &node) const {
        const float strength = number(node, "strength", 1.F);
        const bool cross = node.images.size() == 1;
        return each([&](std::size_t, Vec3 d) {
            const auto [face, u, v] = cube_face(d);
            Color c = cross ? cross_texel(*node.images.front(), face, u, v)
                            : texel(*node.images[face], u, v);
            for (auto &k : c)
                k *= strength;
            return c;
        });
    }
    static Color texel(const EnvironmentImage &img, float u, float v) {
        const auto x = std::min(
            static_cast<std::uint32_t>(u * static_cast<float>(img.width)),
            img.width - 1);
        const auto y = std::min(
            static_cast<std::uint32_t>(v * static_cast<float>(img.height)),
            img.height - 1);
        const auto at = (static_cast<std::size_t>(y) * img.width + x) * 3;
        return {img.rgb[at], img.rgb[at + 1], img.rgb[at + 2]};
    }
    static Color cross_texel(const EnvironmentImage &img, std::size_t face,
                             float u, float v) {
        // Column and row of each face in the 4 by 3 cross.
        static constexpr std::array<std::array<float, 2>, 6> kCells{
            {{2.F, 1.F},
             {0.F, 1.F},
             {1.F, 0.F},
             {1.F, 2.F},
             {1.F, 1.F},
             {3.F, 1.F}}};
        return texel(img, (kCells[face][0] + u) / 4.F,
                     (kCells[face][1] + v) / 3.F);
    }

    // Output 0 is Fac; 1, Color: Fac and two more noises, further along.
    Field noise(const Graph::Node &node, std::size_t output = 0) const {
        return primitive(node, output);
    }

    // Output 0 is Distance; 1, a colour for the cell; 2, its point.
    Field voronoi(const Graph::Node &node, std::size_t output = 0) const {
        const auto scales = scalar(node, "scale", 8.F);
        const auto seeds = scalar(node, "seed", 0.F);
        const auto coordinates = node.fields.find("vector");
        const Field coords = coordinates == node.fields.end()
                                 ? Field{}
                                 : linked(node, "vector", coordinates->second);
        return each([&](std::size_t i, Vec3 d) {
            const float scale = scales[i * 3];
            const auto seed = static_cast<std::uint32_t>(seeds[i * 3]);
            if (!coords.empty())
                d = {coords[i * 3], coords[i * 3 + 1], coords[i * 3 + 2]};
            const Vec3 p{d.x * scale, d.y * scale, d.z * scale};
            const int cx = static_cast<int>(std::floor(p.x)),
                      cy = static_cast<int>(std::floor(p.y)),
                      cz = static_cast<int>(std::floor(p.z));
            float best = 9.F;
            Vec3 nearest{};
            std::array<int, 3> cell{};
            for (int k = 0; k < 27; ++k) {
                const int x = cx + k % 3 - 1, y = cy + (k / 3) % 3 - 1,
                          z = cz + k / 9 - 1;
                const auto h = hash3(x, y, z, seed);
                const Vec3 site{
                    static_cast<float>(x) + unit_hash(h),
                    static_cast<float>(y) + unit_hash(h >> 3U ^ 0x5bd1e995U),
                    static_cast<float>(z) + unit_hash(h * 2654435761U)};
                const Vec3 q{p.x - site.x, p.y - site.y, p.z - site.z};
                if (dot3(q, q) < best) {
                    best = dot3(q, q);
                    nearest = site;
                    cell = {x, y, z};
                }
            }
            if (output == 1) {
                const auto h =
                    hash3(cell[0], cell[1], cell[2], seed ^ 0x9e3779b9U);
                return Color{unit_hash(h), unit_hash(h >> 8U),
                             unit_hash(h >> 16U)};
            }
            if (output == 2)
                return Color{nearest.x / scale, nearest.y / scale,
                             nearest.z / scale};
            const float v = std::clamp(std::sqrt(best), 0.F, 1.F);
            return Color{v, v, v};
        });
    }

    // Points of light: one candidate per cell of a grid over the sphere, a
    // few cells in each thousand lit, each a point a texel or so wide with
    // its brightness falling off as a power law.
    Field stars(const Graph::Node &node) const {
        const Field under = input(node, "input", {0.F, 0.F, 0.F});
        const float density = number(node, "density", 0.004F);
        const float bright = number(node, "brightness", 20.F);
        const float size = std::max(number(node, "size", 1.F), 0.1F);
        const auto seed =
            static_cast<std::uint32_t>(number(node, "seed", 0.F));
        const float texel = kPi / static_cast<float>(height_);
        const float grid = 1024.F / (kPi * 4.F);
        const float angular = kPi / 4096.F * 0.8F * size;
        const float variance = angular * angular + 0.25F * texel * texel;
        const float energy = angular * angular / variance;
        return each([&](std::size_t i, Vec3 d) {
            Color c{under[i * 3], under[i * 3 + 1], under[i * 3 + 2]};
            const Vec3 p{d.x * grid, d.y * grid, d.z * grid};
            const int cx = static_cast<int>(std::floor(p.x));
            const int cy = static_cast<int>(std::floor(p.y));
            const int cz = static_cast<int>(std::floor(p.z));
            const auto h = hash3(cx, cy, cz, seed);
            if (unit_hash(h) > density)
                return c;
            // The star sits somewhere in its cell; how far this texel is
            // from it decides how much of it this texel sees.
            const Vec3 star =
                unit({(static_cast<float>(cx) + unit_hash(h >> 2U)) / grid,
                      (static_cast<float>(cy) + unit_hash(h >> 9U)) / grid,
                      (static_cast<float>(cz) + unit_hash(h >> 15U)) / grid});
            const Vec3 off{d.x - star.x, d.y - star.y, d.z - star.z};
            const float fall = energy * std::exp(-dot3(off, off) / variance);
            const float level = bright *
                                std::pow(unit_hash(h * 747796405U), 6.F) *
                                std::clamp(d.y * 4.F + 0.3F, 0.F, 1.F) * fall;
            const float warm = unit_hash(h ^ 0x9E3779B9U);
            const Color tint{0.85F + 0.3F * warm, 0.9F, 1.15F - 0.3F * warm};
            for (std::size_t k = 0; k < 3; ++k)
                c[k] += level * tint[k];
            return c;
        });
    }

    // Where a cloud layer's noise is read for a direction: on a plane
    // overhead (perspective toward the horizon) or on the sky's dome, turned
    // about the vortex's centre by more the nearer it is, and warped by
    // noise itself so the shapes tear and curl.
    struct CloudShape {
        Vec3 swirl_axis;
        float swirl, swirl_radius, scale, warp, height;
        bool dome;
        Color wind;
    };
    static Vec3 cloud_point(const CloudShape &s, const Noise &n, Vec3 d) {
        if (s.swirl != 0.F) {
            const float from =
                std::acos(std::clamp(dot3(d, s.swirl_axis), -1.F, 1.F));
            const float t = std::clamp(1.F - from / s.swirl_radius, 0.F, 1.F);
            d = turn(d, s.swirl_axis, s.swirl * t * t);
        }
        Vec3 p = s.dome
                     ? Vec3{d.x * s.scale * 2.F, d.y * s.scale * 2.F,
                            d.z * s.scale * 2.F}
                     : Vec3{d.x / std::max(d.y, 0.02F) * s.scale * s.height +
                                s.wind[0],
                            0.37F,
                            d.z / std::max(d.y, 0.02F) * s.scale * s.height +
                                s.wind[1]};
        if (s.warp > 0.F)
            p = {p.x + s.warp * n.at({p.z + 5.2F, p.y, p.x}),
                 p.y + (s.dome ? s.warp * n.at({p.x, p.z + 1.3F, p.y}) : 0.F),
                 p.z + s.warp * n.at({p.y, p.x + 9.1F, p.z})};
        return p;
    }

    // A cloud layer laid over the input. Thick cloud is dark underneath and
    // lit on top; looking toward the light (sun or moon) its thin edges
    // glow with the rim colour, as backlit cloud does.
    Field clouds(const Graph::Node &node) const {
        const Field under = input(node, "input", {0.F, 0.F, 0.F});
        const Noise n(static_cast<std::uint32_t>(number(node, "seed", 0.F)));
        const float coverage = number(node, "coverage", 0.5F);
        const float soft = std::max(number(node, "softness", 0.2F), 1e-3F);
        const int detail =
            std::clamp(static_cast<int>(number(node, "detail", 6.F)), 1, 12);
        const float billow = std::clamp(number(node, "billow", 0.F), 0.F, 1.F);
        const float bright = number(node, "brightness", 1.5F);
        const float opacity =
            std::clamp(number(node, "opacity", 1.F), 0.F, 1.F);
        const float rim = number(node, "rim", 1.F);
        const Color lit = color(node, "color", {1.F, 0.98F, 0.95F});
        const Color shade = color(node, "shadow", {0.45F, 0.5F, 0.6F});
        const Color rim_color = color(node, "rim_color", lit);
        const Vec3 light = toward(number(node, "sun_elevation", 30.F),
                                  number(node, "sun_azimuth", 45.F));
        const CloudShape shape{
            toward(number(node, "swirl_elevation", 90.F),
                   number(node, "swirl_azimuth", 0.F)),
            number(node, "swirl", 0.F) * kDegrees * 360.F,
            std::max(number(node, "swirl_radius", 60.F), 1.F) * kDegrees,
            number(node, "scale", 1.F),
            number(node, "warp", 0.F),
            number(node, "height", 1.F),
            number(node, "dome", 0.F) > 0.5F,
            color(node, "wind", {0.F, 0.F, 0.F})};
        return each([&](std::size_t i, Vec3 d) {
            Color c{under[i * 3], under[i * 3 + 1], under[i * 3 + 2]};
            if (!shape.dome && d.y < 0.01F)
                return c;
            float v = n.fbm(cloud_point(shape, n, d), detail, 0.55F);
            // Billows: creased, rounded heaps instead of soft wisps.
            v += (1.F - std::abs(2.F * v - 1.F) - v) * billow;
            const float horizon = shape.dome
                                      ? std::clamp(d.y * 3.F + 0.6F, 0.F, 1.F)
                                      : std::clamp(d.y * 6.F, 0.F, 1.F);
            const float alpha =
                std::clamp((v - (1.F - coverage)) / soft, 0.F, 1.F) * horizon *
                opacity;
            const float facing = std::max(dot3(d, light), 0.F);
            const float glow =
                rim * std::pow(facing, 6.F) * (1.F - alpha) * (1.F - alpha);
            const float body = 1.F - 0.75F * alpha;
            for (std::size_t k = 0; k < 3; ++k) {
                const float cloud =
                    bright * (shade[k] + (lit[k] - shade[k]) * body) +
                    glow * rim_color[k] * bright * 4.F;
                c[k] += (cloud - c[k]) * alpha;
            }
            return c;
        });
    }

    // Volumetric clouds over the input. Marched at half the panorama's
    // resolution in each direction -- a quarter of the work -- and spread
    // back up, since cloud is soft.
    CloudVolume make_volume(const Graph::Node &node, const Noise &n) const {
        const float base = number(node, "base", 1500.F);
        const Vec3 centre = toward(number(node, "swirl_elevation", 90.F),
                                   number(node, "swirl_azimuth", 0.F));
        const float reach = base / std::max(centre.y, 0.05F);
        return {
            n,
            toward(number(node, "sun_elevation", 30.F),
                   number(node, "sun_azimuth", 45.F)),
            color(node, "sun_color", {1.F, 0.95F, 0.9F}),
            color(node, "ambient", {0.2F, 0.22F, 0.27F}),
            base,
            std::max(number(node, "top", 4000.F), base + 100.F),
            std::max(number(node, "scale", 3000.F), 10.F),
            number(node, "coverage", 0.5F),
            number(node, "density", 0.02F),
            std::clamp(number(node, "billow", 0.5F), 0.F, 1.F),
            number(node, "warp", 0.F),
            std::clamp(static_cast<int>(number(node, "detail", 5.F)), 1, 8),
            number(node, "swirl", 0.F),
            std::max(number(node, "swirl_radius", 8000.F), 1.F),
            {centre.x * reach, centre.z * reach},
            number(node, "absorb", 0.5F),
            std::clamp(number(node, "forward", 0.6F), -0.95F, 0.95F),
            std::max(number(node, "distance", 50000.F), 1000.F),
            std::clamp(static_cast<int>(number(node, "steps", 48.F)), 4, 256),
            number(node, "brightness", 1.F),
            std::max(number(node, "contrast", 1.F), 0.F)};
    }

    // Volumetric clouds over the input. Marched at half the panorama's
    // resolution each way -- a quarter of the work -- and spread back up,
    // since cloud is soft. Each half-size texel holds the cloud's light
    // (RGB) and what it lets through (A).
    Field cloud_volume(const Graph::Node &node) const {
        const Field under = input(node, "input", {0.F, 0.F, 0.F});
        const Noise n(static_cast<std::uint32_t>(number(node, "seed", 0.F)));
        const CloudVolume volume = make_volume(node, n);
        const std::uint32_t hw = std::max(width_ / 2, 1U);
        const std::uint32_t hh = std::max(height_ / 2, 1U);
        std::vector<float> half(static_cast<std::size_t>(hw) * hh * 4, 0.F);
        detail::parallel_for(hh, 2, [&](std::size_t begin, std::size_t end) {
            for (auto y = static_cast<std::uint32_t>(begin); y < end; ++y)
                for (std::uint32_t x = 0; x < hw; ++x) {
                    const Vec3 d =
                        dirs_[static_cast<std::size_t>(y * 2) * width_ +
                              x * 2];
                    const float jitter = unit_hash(hash3(
                        static_cast<int>(x), static_cast<int>(y), 0, 99U));
                    const Color lit = volume.march(d, {0.F, 0.F, 0.F}, jitter);
                    const Color seen =
                        volume.march(d, {1.F, 1.F, 1.F}, jitter);
                    float *o =
                        &half[(static_cast<std::size_t>(y) * hw + x) * 4];
                    std::copy(lit.begin(), lit.end(), o);
                    // Through white less the light alone: transmittance.
                    o[3] = seen[0] - lit[0];
                }
        });
        return each([&](std::size_t i, Vec3) {
            const auto v = upsample(half, hw, hh, i);
            return Color{under[i * 3] * v[3] + v[0],
                         under[i * 3 + 1] * v[3] + v[1],
                         under[i * 3 + 2] * v[3] + v[2]};
        });
    }
    // Texel i of the full panorama, bilinear from the half-size one.
    [[nodiscard]] std::array<float, 4> upsample(const std::vector<float> &half,
                                                std::uint32_t hw,
                                                std::uint32_t hh,
                                                std::size_t i) const {
        const std::size_t row = i / width_;
        const float px = static_cast<float>(i - row * width_) * 0.5F;
        const float py = static_cast<float>(row) * 0.5F;
        const auto x0 = std::min(static_cast<std::uint32_t>(px), hw - 1);
        const auto y0 = std::min(static_cast<std::uint32_t>(py), hh - 1);
        const auto x1 = (x0 + 1) % hw, y1 = std::min(y0 + 1, hh - 1);
        const float tx = px - static_cast<float>(x0);
        const float ty = py - static_cast<float>(y0);
        const auto get = [&](std::uint32_t xx, std::uint32_t yy,
                             std::size_t k) {
            return half[(static_cast<std::size_t>(yy) * hw + xx) * 4 + k];
        };
        std::array<float, 4> v{};
        for (std::size_t k = 0; k < 4; ++k) {
            const float a =
                get(x0, y0, k) + (get(x1, y0, k) - get(x0, y0, k)) * tx;
            const float b =
                get(x0, y1, k) + (get(x1, y1, k) - get(x0, y1, k)) * tx;
            v[k] = a + (b - a) * ty;
        }
        return v;
    }

    // The moon's face at disc point (x, y), -1..1: maria (broad dark
    // seas) and craters (fine pits) by `texture`, darkened toward the limb.
    static float moon_surface(const Noise &n, float x, float y,
                              float texture) {
        const float z = std::sqrt(std::max(1.F - x * x - y * y, 0.F));
        const Vec3 surface{x * 2.F, y * 2.F, z * 2.F};
        const float seas = n.fbm(surface, 4, 0.5F);
        const float pits = n.fbm(
            {surface.x * 6.F, surface.y * 6.F, surface.z * 6.F}, 3, 0.6F);
        const float albedo =
            1.F -
            texture * (0.55F * std::clamp((seas - 0.45F) * 3.F, 0.F, 1.F) +
                       0.3F * std::abs(pits - 0.5F) * 2.F);
        return albedo * (0.45F + 0.55F * std::sqrt(z));
    }

    // A moon: a disc of the given angular size with maria and craters,
    // darkened toward its limb, in a halo that can fill half the sky.
    Field moon(const Graph::Node &node) const {
        const Field under = input(node, "input", {0.F, 0.F, 0.F});
        const Vec3 at = toward(number(node, "elevation", 25.F),
                               number(node, "azimuth", 0.F));
        const float radius = number(node, "size", 12.F) * 0.5F * kDegrees;
        const float intensity = number(node, "intensity", 6.F);
        const float texture =
            std::clamp(number(node, "texture", 0.6F), 0.F, 1.F);
        const float glow = number(node, "glow", 0.4F);
        const float halo =
            std::max(number(node, "halo_size", 30.F), 0.1F) * kDegrees;
        const Color tint = color(node, "color", {1.F, 0.96F, 0.88F});
        const Color halo_tint = color(node, "halo_color", tint);
        const Noise n(static_cast<std::uint32_t>(number(node, "seed", 3.F)));
        // A frame on the disc: u and w across it, `at` out of it.
        const Vec3 u = unit(cross3(
            std::abs(at.y) > 0.99F ? Vec3{1.F, 0.F, 0.F} : Vec3{0.F, 1.F, 0.F},
            at));
        const Vec3 w = cross3(at, u);
        const float edge =
            kPi / static_cast<float>(height_) / std::sin(radius);
        return each([&](std::size_t i, Vec3 d) {
            Color c{under[i * 3], under[i * 3 + 1], under[i * 3 + 2]};
            const float angle = std::acos(std::clamp(dot3(d, at), -1.F, 1.F));
            const float aura =
                glow *
                (std::exp(-std::pow(angle / halo, 2.F)) +
                 2.F * std::exp(-std::pow(angle / (radius * 1.6F), 2.F)));
            for (std::size_t k = 0; k < 3; ++k)
                c[k] += halo_tint[k] * intensity * aura * 0.1F;
            if (angle > radius * 1.05F)
                return c;
            const float x = dot3(d, u) / std::sin(radius);
            const float y = dot3(d, w) / std::sin(radius);
            const float cover =
                std::clamp((1.F - std::sqrt(x * x + y * y)) / edge, 0.F, 1.F);
            const float shade = moon_surface(n, x, y, texture);
            for (std::size_t k = 0; k < 3; ++k)
                c[k] += (tint[k] * intensity * shade - c[k] * 0.9F) * cover;
            return c;
        });
    }

    // Haze: the input fading toward a colour near the horizon, and more
    // toward the light, as air thick with dust or smoke does.
    Field haze(const Graph::Node &node) const {
        const Field under = input(node, "input", {0.F, 0.F, 0.F});
        const Color tint = color(node, "color", {0.5F, 0.45F, 0.4F});
        const float amount =
            std::clamp(number(node, "amount", 0.6F), 0.F, 1.F);
        const float height = std::max(number(node, "height", 0.15F), 1e-3F);
        const float forward = number(node, "glow", 0.F);
        const Vec3 light = toward(number(node, "light_elevation", 10.F),
                                  number(node, "light_azimuth", 0.F));
        return each([&](std::size_t i, Vec3 d) {
            // Thickest at the horizon, thinning upward and downward alike,
            // so the ground below stays the ground.
            const float fac = amount * std::exp(-std::abs(d.y) / height);
            const float lift =
                1.F + forward * std::pow(std::max(dot3(d, light), 0.F), 8.F);
            Color c{};
            for (std::size_t k = 0; k < 3; ++k)
                c[k] = under[i * 3 + k] +
                       (tint[k] * lift - under[i * 3 + k]) * fac;
            return c;
        });
    }

    // Lightning: bolts from the cloud base to the horizon, jagged by
    // repeated midpoint displacement and branching, each drawn as a thin
    // core in a wide glow that lights the sky round it.
    Field lightning(const Graph::Node &node) const {
        Field f = input(node, "input", {0.F, 0.F, 0.F});
        const int count =
            std::clamp(static_cast<int>(number(node, "count", 2.F)), 0, 12);
        const float bright = number(node, "brightness", 40.F);
        const Color tint = color(node, "color", {0.8F, 0.85F, 1.F});
        const float top = number(node, "top", 35.F);
        const float spread = number(node, "spread", 360.F);
        const float centre = number(node, "azimuth", 0.F);
        std::uint32_t state =
            static_cast<std::uint32_t>(number(node, "seed", 1.F)) *
                2654435761U +
            7U;
        const auto random = [&] {
            state ^= state << 13U;
            state ^= state >> 17U;
            state ^= state << 5U;
            return static_cast<float>(state & 0xFFFFFFU) /
                   static_cast<float>(0xFFFFFF);
        };
        for (int b = 0; b < count; ++b) {
            const float az = centre + (random() - 0.5F) * spread;
            std::vector<std::array<float, 2>> path{
                {az, top}, {az + (random() - 0.5F) * 12.F, -1.F}};
            jag(path, random, 7);
            draw_bolt(f, path, tint, bright);
            // Two or three branches leave the main stroke and die out.
            for (int k = 0; k < 3; ++k) {
                const auto from = path[static_cast<std::size_t>(
                    random() * 0.6F * static_cast<float>(path.size()))];
                std::vector<std::array<float, 2>> branch{
                    from,
                    {from[0] + (random() - 0.5F) * 20.F,
                     from[1] - 6.F - random() * 10.F}};
                jag(branch, random, 5);
                draw_bolt(f, branch, tint, bright * 0.35F);
            }
        }
        return f;
    }
    template <class Random>
    static void jag(std::vector<std::array<float, 2>> &path, Random &random,
                    int levels) {
        // Each midpoint pushed sideways by a fixed share of its segment's
        // length, at every level: a fractal zigzag, sharp at every scale.
        for (int l = 0; l < levels; ++l) {
            std::vector<std::array<float, 2>> next{path.front()};
            for (std::size_t s = 1; s < path.size(); ++s) {
                const auto a = path[s - 1], b = path[s];
                const float dx = b[0] - a[0], dy = b[1] - a[1];
                const float push = (random() - 0.5F) * 0.55F;
                next.push_back({(a[0] + b[0]) * 0.5F - dy * push,
                                (a[1] + b[1]) * 0.5F + dx * push});
                next.push_back(b);
            }
            path = std::move(next);
        }
    }
    // Adds a bolt along (azimuth, elevation) points, in degrees: each
    // segment's texels within its glow get the core and the glow.
    void draw_bolt(Field &f, const std::vector<std::array<float, 2>> &path,
                   Color tint, float bright) const {
        const float per_degree = static_cast<float>(height_) / 180.F;
        constexpr float glow_degrees = 1.5F;
        // The core a texel or so wide, whatever the panorama's size.
        const float core = 0.8F / per_degree;
        for (std::size_t s = 1; s < path.size(); ++s) {
            const auto a = path[s - 1], b = path[s];
            const int lo_x = static_cast<int>(
                (std::min(a[0], b[0]) - glow_degrees) * per_degree);
            const int hi_x = static_cast<int>(
                (std::max(a[0], b[0]) + glow_degrees) * per_degree);
            const int lo_y = static_cast<int>(
                (90.F - std::max(a[1], b[1]) - glow_degrees) * per_degree);
            const int hi_y = static_cast<int>(
                (90.F - std::min(a[1], b[1]) + glow_degrees) * per_degree);
            for (int y = std::max(lo_y, 0);
                 y <= std::min(hi_y, static_cast<int>(height_) - 1); ++y)
                for (int x = lo_x; x <= hi_x; ++x) {
                    const std::array<float, 2> p{
                        static_cast<float>(x) / per_degree,
                        90.F - static_cast<float>(y) / per_degree};
                    const float d = segment_distance(p, a, b);
                    const float level =
                        bright *
                        (std::exp(-d * d / (core * core)) +
                         0.003F *
                             std::exp(-d * d / (glow_degrees * glow_degrees)));
                    add_at(f, azimuth_texel(p[0]),
                           static_cast<std::uint32_t>(y), tint, level);
                }
        }
    }
    static float segment_distance(std::array<float, 2> p,
                                  std::array<float, 2> a,
                                  std::array<float, 2> b) {
        const float vx = b[0] - a[0], vy = b[1] - a[1];
        const float t = std::clamp(((p[0] - a[0]) * vx + (p[1] - a[1]) * vy) /
                                       std::max(vx * vx + vy * vy, 1e-6F),
                                   0.F, 1.F);
        return std::hypot(p[0] - a[0] - vx * t, p[1] - a[1] - vy * t);
    }
    // The column looking toward an azimuth (degrees, as toward()), given the
    // world's rotation.
    [[nodiscard]] std::uint32_t azimuth_texel(float azimuth) const {
        const Vec3 w = toward(0.F, azimuth);
        const float c = std::cos(rotation_ * kDegrees),
                    s = std::sin(rotation_ * kDegrees);
        const Vec3 d{w.x * c + w.z * s, 0.F, -w.x * s + w.z * c};
        const Vec3 p = world_to_probe(d);
        float phi = std::atan2(p.y, p.x);
        if (phi < 0.F)
            phi += 2.F * kPi;
        // Rounded, not truncated: consecutive azimuths then land on
        // consecutive columns, with no gaps between them.
        const auto column =
            std::lround(phi / (2.F * kPi) * static_cast<float>(width_)) %
            static_cast<long>(width_);
        return static_cast<std::uint32_t>(column);
    }
    void add_at(Field &f, std::uint32_t x, std::uint32_t y, Color tint,
                float level) const {
        const auto at = (static_cast<std::size_t>(y) * width_ + x) * 3;
        for (std::size_t k = 0; k < 3; ++k)
            f[at + k] += tint[k] * level;
    }

    Field sun(const Graph::Node &node) const {
        const Field under = input(node, "input", {0.F, 0.F, 0.F});
        const Vec3 at = toward(number(node, "elevation", 30.F),
                               number(node, "azimuth", 45.F));
        const float edge =
            std::cos(number(node, "size", 0.53F) * 0.5F * kDegrees);
        const float intensity = number(node, "intensity", 50000.F);
        const float glow = number(node, "glow", 0.5F);
        const Color tint = color(node, "color", {1.F, 0.95F, 0.86F});
        return each([&](std::size_t i, Vec3 d) {
            Color c{under[i * 3], under[i * 3 + 1], under[i * 3 + 2]};
            const float cosine = dot3(d, at);
            const float disc = cosine > edge ? intensity : 0.F;
            const float halo = glow * std::pow(std::max(cosine, 0.F), 64.F);
            for (std::size_t k = 0; k < 3; ++k)
                c[k] += tint[k] * (disc + halo);
            return c;
        });
    }

    Field color_ramp(const Graph::Node &node) const {
        const Field in = input(node, "input", {0.F, 0.F, 0.F});
        const auto &stops = node.stops;
        return each([&](std::size_t i, Vec3) {
            const float t = in[i * 3];
            if (t <= stops.front().first)
                return stops.front().second;
            for (std::size_t s = 1; s < stops.size(); ++s)
                if (t <= stops[s].first) {
                    const float span = stops[s].first - stops[s - 1].first;
                    const float u =
                        span > 0.F ? (t - stops[s - 1].first) / span : 0.F;
                    Color c{};
                    for (std::size_t k = 0; k < 3; ++k)
                        c[k] =
                            stops[s - 1].second[k] +
                            (stops[s].second[k] - stops[s - 1].second[k]) * u;
                    return c;
                }
            return stops.back().second;
        });
    }

    // A curve by name, and its handles; the straight line when left out.
    using Curve = std::pair<CurvePoints, std::vector<std::array<float, 4>>>;
    [[nodiscard]] static Curve curve(const Graph::Node &node,
                                     std::string_view name) {
        const auto at = node.curves.find(name);
        CurvePoints points = at != node.curves.end()
                                 ? at->second
                                 : CurvePoints{{0.F, 0.F}, {1.F, 1.F}};
        auto handles = curve_handles(points);
        return {std::move(points), std::move(handles)};
    }

    // As Blender's GPU code does it: the combined curve on every channel,
    // then each channel's own; Factor blends from the input.
    Field rgb_curves(const Graph::Node &node) const {
        Field f = input(node, "input", {1.F, 1.F, 1.F});
        const Field fac = scalar(node, "fac", 1.F);
        const auto combined = curve(node, "c");
        const std::array<Curve, 3> own{curve(node, "r"), curve(node, "g"),
                                       curve(node, "b")};
        for (std::size_t i = 0; i < f.size(); ++i) {
            const auto &[points, handles] = own[i % 3];
            const float v =
                curve_with(points, handles,
                           curve_with(combined.first, combined.second, f[i]));
            f[i] += (v - f[i]) * fac[i - i % 3];
        }
        return f;
    }

    Field float_curve(const Graph::Node &node) const {
        Field f = scalar(node, "input", 1.F);
        const Field fac = scalar(node, "fac", 1.F);
        const auto [points, handles] = curve(node, "curve");
        for (std::size_t i = 0; i < f.size(); ++i)
            f[i] += (curve_with(points, handles, f[i]) - f[i]) * fac[i];
        return f;
    }

    Field mix(const Graph::Node &node) const {
        const Field a = input(node, "a", {0.F, 0.F, 0.F});
        const Field b = input(node, "b", {0.F, 0.F, 0.F});
        const Field fac = input(node, "fac", {1.F, 1.F, 1.F});
        const auto at = node.values.find("blend");
        const BlendFn blend =
            blend_of(at == node.values.end() ? "mix" : at->second.text);
        Field out(a.size());
        for (std::size_t i = 0; i < a.size(); ++i) {
            const float t = std::clamp(fac[i - i % 3], 0.F, 1.F);
            out[i] = a[i] + (blend(a[i], b[i]) - a[i]) * t;
        }
        return out;
    }
};

} // namespace

std::vector<float> render(const Graph &graph, std::uint32_t width,
                          std::uint32_t height, bool camera) {
    if (width == 0 || height == 0)
        return {};
    return Renderer(graph, width, height, camera).run();
}

bool reads_camera_ray(const Graph &graph) {
    return std::ranges::any_of(graph.nodes, [](const Graph::Node &node) {
        return node.kind == Kind::light_path;
    });
}

std::vector<float> bake(const Graph &graph, std::size_t node,
                        std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0 || node >= graph.nodes.size())
        return {};
    return Renderer(graph, width, height).run(node, true);
}

} // namespace dcc::world
