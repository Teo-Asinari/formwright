void main() {
  ivec2 pixel=ivec2(int(gl_FragCoord.x),u_size.y-1-int(gl_FragCoord.y));
  if (u_adaptive != 0 && texelFetch(t_sampling,pixel,0).r != 0u) discard;
  trace_pixel(int(gl_FragCoord.x), u_size.y - 1 - int(gl_FragCoord.y), o_color, o_albedo,
              o_normal);
  bool colors = u_passes == 2;
  o_pass0 = colors ? g_aov[5] : g_aov[0];
  o_pass1 = colors ? g_aov[6] : g_aov[1];
  o_pass2 = g_aov[2];
  o_pass3 = g_aov[3];
  o_pass4 = g_aov[4];
}
