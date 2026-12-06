#version 330 core
// GLSL 3.30 has no loop attributes (path_trace_rq.comp has [[dont_unroll]]).
#define DONT_UNROLL
// The OpenGL tracer's declarations: GLSL 3.30, a fragment shader over a
// full-screen triangle, the scene in buffer textures (trace::GpuScenePack).
layout(location = 0) out vec4 o_color;  // radiance, coverage
layout(location = 1) out vec4 o_albedo; // first-hit albedo, distance
layout(location = 2) out vec4 o_normal; // first-hit normal, luminance^2
// The passes (g_aov 0..4), or with u_passes 2 the colours (g_aov 5, 6) in
// the first two.
layout(location = 3) out vec4 o_pass0;
layout(location = 4) out vec4 o_pass1;
layout(location = 5) out vec4 o_pass2;
layout(location = 6) out vec4 o_pass3;
layout(location = 7) out vec4 o_pass4;

uniform usamplerBuffer t_nodes;
uniform usamplerBuffer t_tris;
uniform usamplerBuffer t_shading;
uniform usamplerBuffer t_materials;
uniform usamplerBuffer t_texinfo;
uniform samplerBuffer t_texels;
// Texture texels, RGBA8 in turn (the Vulkan tracer reads its own way).
vec4 texel_at(int i) { return texelFetch(t_texels, i); }
uniform usamplerBuffer t_lights;
uniform usamplerBuffer t_env;
uniform usamplerBuffer t_marginal;
uniform usamplerBuffer t_rows;
// Meshes' voxel paint (GpuScenePack::paint), one word a texel.
uniform usamplerBuffer t_paint;
uint paint_word(int i) { return texelFetch(t_paint, i).r; }

uniform int u_node_count;
uniform int u_light_count;
uniform int u_emitter_count; // 0 when emission sampling is off
uniform int u_tree_base;     // the light tree's first texel in t_lights
uniform int u_tree_nodes;    // 0 when the light tree is off
uniform int u_has_volume;    // some material has a volume or no surface
uniform int u_volume_bounces;
uniform int u_env_w;
uniform int u_env_h;
uniform float u_env_total;
uniform int u_camera_bg; // screen sky texel offset + 1
uniform int u_env_bg; // the background's texels follow the environment's
uniform int u_has_alpha; // some material lets light through by alpha
uniform float u_epsilon;
uniform vec3 u_cam_pos;
uniform vec3 u_cam_fwd;
uniform vec3 u_cam_right;
uniform vec3 u_cam_up;
uniform float u_half_w;
uniform float u_half_h;
uniform int u_ortho;
uniform float u_aperture; // lens radius, scene units; 0 is a pinhole
uniform float u_focus;    // distance to the focal plane
uniform float u_blades;   // 0 is a round aperture
uniform float u_blade_rotation;
uniform float u_inv_ratio; // 1 / the aperture ratio
uniform uint u_sample;
uniform ivec2 u_size;
uniform int u_max_bounces;
uniform float u_env_exposure;
uniform float u_emission_strength;
uniform float u_height_strength;
uniform float u_indirect_clamp;
uniform float u_sss_scale; // multiplies each material's radius
uniform int u_show_env;
uniform int u_passes; // 0 none, 1 the light passes, 2 the colours
uniform float u_ao_distance;


uniform int u_diffuse_bounces,u_glossy_bounces,u_transmission_bounces,u_transparent_bounces;

uniform uint u_visibility_flags;
uniform int u_adaptive;
uniform usampler2D t_sampling;
