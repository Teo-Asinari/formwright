// ---- BVH -------------------------------------------------------------------
struct Hit {
  float t, u, v;
  int tri;
};

bool box_hit(vec3 lo, vec3 hi, vec3 o, vec3 inv, float tmax, out float tenter) {
  vec3 t0 = (lo - o) * inv;
  vec3 t1 = (hi - o) * inv;
  vec3 near = min(t0, t1);
  vec3 far = max(t0, t1);
  float a = max(max(max(near.x, near.y), near.z), 0.0);
  float b = min(min(min(far.x, far.y), far.z), tmax);
  tenter = a;
  return a <= b;
}

bool tri_hit(int i, vec3 o, vec3 d, inout Hit h) {
  vec3 v0 = f3(texelFetch(t_tris, i * 3));
  vec3 e1 = f3(texelFetch(t_tris, i * 3 + 1));
  vec3 e2 = f3(texelFetch(t_tris, i * 3 + 2));
  vec3 p = cross(d, e2);
  float det = dot(e1, p);
  if (abs(det) < 1e-12) return false;
  float inv = 1.0 / det;
  vec3 s = o - v0;
  float u = dot(s, p) * inv;
  if (u < 0.0 || u > 1.0) return false;
  vec3 q = cross(s, e1);
  float v = dot(d, q) * inv;
  if (v < 0.0 || u + v > 1.0) return false;
  float t = dot(e2, q) * inv;
  if (t <= 0.0 || t >= h.t) return false;
  h.t = t;
  h.u = u;
  h.v = v;
  h.tri = i;
  return true;
}

float safe_inv(float x) {
  return 1.0 / (abs(x) > 1e-20 ? x : (x < 0.0 ? -1e-20 : 1e-20));
}

// Leaf triangles, first to first + count.
bool leaf_hits(uint first, uint count, vec3 o, vec3 d, inout Hit h, bool any_hit, uint hidden) {
  bool found = false;
  for (uint k = 0u; k < count; ++k)
    if (hidden == 0u || (texelFetch(t_shading, int(first+k)*5+4).z & hidden) == 0u)
    if (tri_hit(int(first + k), o, d, h)) {
      found = true;
      if (any_hit) return true;
    }
  return found;
}

// Each node holds its children's boxes (pack_nodes): one visit is four
// texel reads and two box tests. Leaf children are intersected on the spot;
// of two interior children the nearer is taken next and the other pushed,
// with its entry distance, so it is skipped once a closer hit is found.
bool traverse(vec3 o, vec3 d, inout Hit h, bool any_hit, uint hidden) {
  if (u_node_count == 0) return false;
  vec3 inv = vec3(safe_inv(d.x), safe_inv(d.y), safe_inv(d.z));
  // Deeper than any binned-SAH tree over the 40M-triangle preview limit.
  int stack[48];
  float stack_t[48];
  int top = 0;
  int node = 0;
  bool found = false;
  while (node >= 0) {
    uvec4 a0 = texelFetch(t_nodes, node * 4);
    uvec4 a1 = texelFetch(t_nodes, node * 4 + 1);
    uvec4 b0 = texelFetch(t_nodes, node * 4 + 2);
    uvec4 b1 = texelFetch(t_nodes, node * 4 + 3);
    float ta, tb;
    bool ha = box_hit(f3(a0), f3(a1), o, inv, h.t, ta);
    bool hb = box_hit(f3(b0), f3(b1), o, inv, h.t, tb);
    if (ha && a1.w > 0u) {
      if (leaf_hits(a0.w, a1.w, o, d, h, any_hit, hidden)) {
        found = true;
        if (any_hit) return true;
      }
      ha = false;
    }
    if (hb && b1.w > 0u) {
      if (leaf_hits(b0.w, b1.w, o, d, h, any_hit, hidden)) {
        found = true;
        if (any_hit) return true;
      }
      hb = false;
    }
    // A leaf hit above may have moved h.t in front of an interior box.
    ha = ha && ta <= h.t;
    hb = hb && tb <= h.t;
    if (ha && hb) {
      bool a_near = ta <= tb;
      if (top < 48) {
        stack[top] = int(a_near ? b0.w : a0.w);
        stack_t[top] = a_near ? tb : ta;
        ++top;
      }
      node = int(a_near ? a0.w : b0.w);
    } else if (ha) {
      node = int(a0.w);
    } else if (hb) {
      node = int(b0.w);
    } else {
      node = -1;
      while (top > 0) {
        --top;
        if (stack_t[top] <= h.t) {
          node = stack[top];
          break;
        }
      }
    }
  }
  return found;
}

Hit intersect_masked(vec3 o, vec3 d, float tmax, uint hidden) {
  hidden &= u_visibility_flags;
  Hit h;
  h.t = tmax;
  h.u = 0.0;
  h.v = 0.0;
  h.tri = -1;
  traverse(o, d, h, false, hidden);
  return h;
}

bool occluded_masked(vec3 o, vec3 d, float tmax, uint hidden) {
  Hit h;
  h.t = tmax;
  h.u = 0.0;
  h.v = 0.0;
  h.tri = -1;
  return traverse(o, d, h, true, hidden & u_visibility_flags);
}


Hit intersect(vec3 o,vec3 d,float tmax){return intersect_masked(o,d,tmax,0u);}
bool occluded(vec3 o,vec3 d,float tmax){return occluded_masked(o,d,tmax,0u);}
