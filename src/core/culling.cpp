// Visibility culling and clipping the renderer runs many times a frame, done
// natively instead of through the x87 emulation (portable).

#include <cstdint>
#include <cstring>
#include <vector>

#include "runtime/recomp.h"
#include "t3_funcs.h"

// 0x1091F4C0, [[override]] in recomp.toml: an axis-aligned box against a
// convex set of planes (the view frustum or a portal's), the renderer's most
// called test (some 15% of a frame recompiled). __thiscall: ecx = the plane
// set (count at +0x18, planes {x, y, z, d} at +0x20), the box's two corners
// as arguments (the first is used where the plane's normal is positive).
// For each plane, the corner furthest behind it must not be in front:
// returns al = 0 once one is (the box is outside), 1 otherwise.
// Same arithmetic as the recompiled original (doubles, same order), and the
// registers it leaves: ecx at the plane it stopped on, edx its index.
extern "C" void t3r_ovr_box_vs_planes(Ctx* c) {
  constexpr uint32_t kZero = 0x10EAFBDCu;  // the 0.0f the original compares with
  const uint32_t set = c->ecx;
  const auto count = static_cast<int32_t>(R32(set + 0x18u));
  const uint32_t pos = R32(c->esp + 4u), neg = R32(c->esp + 8u);
  const double zero = RF32(kZero);
  uint32_t inside = 1, plane = set, index = 0;
  if (count > 0) {
    plane = R32(set + 0x20u);
    for (; index < static_cast<uint32_t>(count); ++index, plane += 16u) {
      const double nx = RF32(plane), ny = RF32(plane + 4u), nz = RF32(plane + 8u);
      // !(n > 0) also takes NaN to the second corner, as fcom / test ah, 41h.
      const double x = RF32(nx > zero ? pos : neg);
      const double y = RF32((ny > zero ? pos : neg) + 4u);
      const double z = RF32((nz > zero ? pos : neg) + 8u);
      const double d = ((z * nz + x * nx) + y * ny) + RF32(plane + 12u);
      if (d > zero) {
        inside = 0;
        break;
      }
    }
  }
  c->eax = (c->eax & ~0xFFu) | inside;
  c->ecx = plane;
  c->edx = index;
  c->esp += 12u;  // ret 8
}

namespace {
struct Vec {
  uint32_t x, y, z;  // float bits, copied as the original copies them
};

float F(uint32_t bits) {
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}
uint32_t Bits(double v) {
  const float f = static_cast<float>(v);
  uint32_t b;
  std::memcpy(&b, &f, 4);
  return b;
}

// The guest TArray<FVector> {num, capacity in bytes, data}: num = n and the
// vertices copied in. Grown by the game's own TArray resize (0x1091F380,
// __thiscall, one argument) only when it lacks room, as appending did.
void StoreArray(Ctx* c, uint32_t array, const std::vector<Vec>& v) {
  const auto n = static_cast<uint32_t>(v.size());
  if (n > R32(array + 4u) / 12u) {
    PUSH32(n);
    PUSH32(0u);  // return address (unused)
    c->ecx = array;
    f1091F380(c);
  } else {
    W32(array, n);
  }
  if (n) std::memcpy(T3R_PTR(R32(array + 8u)), v.data(), n * sizeof(Vec));
}
}  // namespace

// 0x1092EAF0, [[override]] in recomp.toml: clips a polygon to a convex set of
// planes (the same sets as above), Sutherland-Hodgman. __thiscall: ecx = the
// plane set; arguments: the vertices (FVector, 12 bytes), their count, and
// the TArray<FVector> to receive the result. A vertex is kept when its
// distance is not positive (NaN included). Returns al = 0 when a plane
// leaves nothing, else 1.
// The original appends each vertex through the TArray resize, which takes
// the allocator's lock every time, and runs the arithmetic through the x87
// emulation: together a tenth of a frame. Here the clipping is in host
// buffers with the same arithmetic (doubles in the same order, rounded to
// float where the original stores), and the output array is written once.
// It is left as the original leaves it: planes alternate between a local
// array and the output, so the output holds the last odd-numbered plane's
// result if a later plane empties the polygon, and the final one on success.
extern "C" void t3r_ovr_clip_polygon(Ctx* c) {
  constexpr uint32_t kZero = 0x10EAFBDCu;  // 0.0f
  thread_local std::vector<Vec> bufA, bufB;
  const uint32_t set = c->ecx;
  const uint32_t verts = R32(c->esp + 4u), out = R32(c->esp + 12u);
  const auto count = static_cast<int32_t>(R32(c->esp + 8u));
  const auto planes = static_cast<int32_t>(R32(set + 0x18u));
  const double zero = F(R32(kZero));
  uint32_t ok = 1;
  if (planes > 0) {
    std::vector<Vec>* src = &bufA;
    std::vector<Vec>* dst = &bufB;
    src->resize(count > 0 ? static_cast<size_t>(count) : 0u);
    if (count > 0) std::memcpy(src->data(), T3R_PTR(verts), src->size() * sizeof(Vec));
    const uint32_t planeBase = R32(set + 0x20u);
    for (int32_t k = 0; k < planes; ++k) {
      const uint32_t pl = planeBase + 16u * static_cast<uint32_t>(k);
      const double nx = F(R32(pl)), ny = F(R32(pl + 4u)), nz = F(R32(pl + 8u)), nd = F(R32(pl + 12u));
      auto dist = [&](const Vec& v) {
        return static_cast<double>(F(Bits(((F(v.z) * nz + F(v.y) * ny) + F(v.x) * nx) + nd)));
      };
      dst->clear();
      const size_t n = src->size();
      for (size_t i = 0; i < n; ++i) {
        const Vec p = (*src)[i ? i - 1 : n - 1], q = (*src)[i];
        const double dp = dist(p), dq = dist(q);
        const bool pIn = !(dp > zero), qIn = !(dq > zero);
        if (pIn) dst->push_back(p);
        if (pIn == qIn) continue;
        // The crossing, from the vertex inside's side as the original
        // computes it: start + (other - start) * t.
        const Vec& a = pIn ? q : p;  // starting vertex
        const Vec& b = pIn ? p : q;
        const double da = pIn ? dq : dp, db = pIn ? dp : dq;
        const double t = F(Bits(da / (da - db)));
        const double dz = static_cast<double>(F(b.z)) - F(a.z);
        const double dy = static_cast<double>(F(b.y)) - F(a.y);
        const double dx = F(Bits(static_cast<double>(F(b.x)) - F(a.x)));
        const double sz = F(Bits(dz * t)), sy = F(Bits(dy * t)), sx = F(Bits(dx * t));
        dst->push_back({Bits(F(a.x) + sx), Bits(F(a.y) + sy), Bits(F(a.z) + sz)});
      }
      if (k & 1) StoreArray(c, out, *dst);
      if (dst->empty()) {
        ok = 0;
        break;
      }
      std::swap(src, dst);
    }
    // An even count ended on an odd plane, already in the output.
    if (ok && (planes & 1)) StoreArray(c, out, *src);
  }
  c->eax = (c->eax & ~0xFFu) | ok;
  c->esp += 16u;  // ret 0Ch
}

// 0x10946D90, [[override]] in recomp.toml: which leaves of a tree of planes a
// sphere touches (the renderer's zone and light queries; about 7% of a frame
// recompiled, recursing through the guest stack). __thiscall, ret 14h:
// ecx = the tree (nodes at +0x2C, 36 bytes each; planes {x, y, z, d} at
// +0x34), then the centre, the radius, the output array, a pointer to its
// count, and the first node (-1: none). A node's first dword holds flags
// (bit 0: the front child is a leaf; bit 1: the back one is) and, from
// bit 2, its plane; then the front and back child (a node or leaf index).
// Each leaf reached is appended. Same arithmetic as the recompiled original
// (doubles, same order; the distance is kept as a float for the front test,
// as it was stored); NaN goes neither way, as there. Leaves eax, ecx and edx
// undefined, as callers expect. Both tests allow 0.01 (the constant at
// 0x10E4A750).
namespace {
void SphereLeaves(uint32_t tree, uint32_t centre, double radius, uint32_t out, uint32_t count,
                  uint32_t node) {
  const double slack = RF32(0x10E4A750u);  // -0.01
  while (node != 0xFFFFFFFFu) {
    const uint32_t n = R32(tree + 0x2Cu) + node * 36u;
    const uint32_t flags = R32(n);
    const uint32_t p = static_cast<uint32_t>((static_cast<int32_t>(flags) >> 2) << 4) + R32(tree + 0x34u);
    double d = double(RF32(p + 8u)) * double(RF32(centre + 8u));
    d = d + double(RF32(p + 4u)) * double(RF32(centre + 4u));
    d = d + double(RF32(centre)) * double(RF32(p));
    d = d + double(RF32(p + 12u));
    const float dist = static_cast<float>(d);
    if (d - radius < slack) {  // reaches behind the plane
      const uint32_t back = R32(n + 8u);
      if (flags & 2u) {
        const uint32_t k = R32(count);
        W32(out + k * 4u, back);
        W32(count, k + 1u);
      } else {
        SphereLeaves(tree, centre, radius, out, count, back);
      }
    }
    if (!(double(dist) + radius > slack)) return;  // not in front of it
    const uint32_t front = R32(n + 4u);
    if (R8(n) & 1u) {
      const uint32_t k = R32(count);
      W32(out + k * 4u, front);
      W32(count, k + 1u);
      return;
    }
    node = front;
  }
}
}  // namespace

extern "C" void t3r_ovr_sphere_leaves(Ctx* c) {
  const uint32_t a = c->esp + 4u;
  SphereLeaves(c->ecx, R32(a), RF32(a + 4u), R32(a + 8u), R32(a + 12u), R32(a + 16u));
  c->esp += 24u;  // ret 14h
}
