// Test of the state tracker and the resources (Windows): Direct3D 8-style
// state, locks and draws in the cells of a window (4 x 4), read back and
// checked.
//
//   t3r_vk_tracker_test [--no-validation]
//
//   cell 0  opaque quad                          red
//   cell 1  SRCALPHA / INVSRCALPHA blend         green at alpha 0.5 over red
//   cell 2  depth test (LESSEQUAL)               near green wins over far red
//   cell 3  D3DCULL_CCW, clockwise quad          drawn (white)
//   cell 4  D3DCULL_CW, clockwise quad           culled (the clear colour)
//   cell 5  alpha test GREATER 0x80              left (alpha 0x40) killed,
//                                                right (alpha 0xC0) red
//   cell 6  stencil: REPLACE with colour writes off on the left half,
//           then EQUAL                           left green, right clear
//   cell 7  indexed draw with a base vertex; ps `tex t0` with no texture
//           (an empty stage reads 0)             yellow
//   cell 8  DXT1 texture, 8x8: red blocks left,
//           green right                          red | green
//   cell 9  X8R8G8B8 texture whose alpha bytes are 0, alpha test GREATER
//           0x80: alpha reads 1                  red
//   cell 10 vertex buffer, DISCARD lock between two draws in one frame
//                                                yellow | white
//   cell 11 the same with plain locks (the buffer is renamed with its
//           contents)                            cyan | white
//   cell 12 A8R8G8B8 texture made red, locked and made green before the
//           last frame                           green
//   cell 13 render-target texture: cleared green, a red quad over its left
//           half, then sampled on the back buffer red | green
//   cell 14 fixed function, XYZRHW|DIFFUSE|TEX1 quad from memory (DrawUP)
//           in screen pixels, MODULATE(TEXTURE, DIFFUSE): grey x green
//                                                (0, 128, 0)
//   cell 15 fixed function, XYZ|DIFFUSE through WORLD (scale) * VIEW
//           (translate), MODULATE(DIFFUSE, TFACTOR) over the left half
//                                                orange | clear
// The back buffer is cleared to blue with Tracker::Clear, then copied to the
// swap chain at EndFrame and read back from there. Exit code 0 = all right and no
// validation errors.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "render/vulkan/tracker.h"

#include <vulkan/vulkan_win32.h>  // after vulkan.h

using namespace t3r::render;

namespace {
constexpr uint32_t kWidth = 640, kHeight = 480;

struct Vertex {
  float x, y, z;
  uint32_t color;  // D3DCOLOR
  float u, v;
};
// D3DVSD_STREAM(0), D3DVSD_REG(0, FLOAT3), D3DVSD_REG(1, D3DCOLOR),
// D3DVSD_REG(2, FLOAT2), D3DVSD_END.
const uint32_t kDecl[] = {0x20000000, 0x40020000, 0x40040001, 0x40010002, 0xFFFFFFFF};
// vs.1.1: mov oPos, v0 / mov oD0, v1 / mov oT0, v2
const uint32_t kVs[] = {0xFFFE0101, 0x00000001, 0xC00F0000, 0x90E40000, 0x00000001, 0xD00F0000,
                        0x90E40001, 0x00000001, 0xE00F0000, 0x90E40002, 0x0000FFFF};
// ps.1.1: mov r0, v0
const uint32_t kPsColor[] = {0xFFFF0101, 0x00000001, 0x800F0000, 0x90E40000, 0x0000FFFF};
// ps.1.1: tex t0 / mov r0, t0
const uint32_t kPsSample[] = {0xFFFF0101, 0x00000042, 0xB00F0000, 0x00000001, 0x800F0000, 0xB0E40000, 0x0000FFFF};
// ps.1.1: tex t0 / add r0, v0, t0
const uint32_t kPsTexture[] = {0xFFFF0101, 0x00000042, 0xB00F0000, 0x00000002, 0x800F0000, 0x90E40000, 0xB0E40000,
                               0x0000FFFF};

// D3D8 numbers used here.
enum : uint32_t {
  RS_ZWRITEENABLE = 14, RS_ALPHATESTENABLE = 15, RS_SRCBLEND = 19, RS_DESTBLEND = 20, RS_CULLMODE = 22,
  RS_ALPHAREF = 24, RS_ALPHAFUNC = 25, RS_ALPHABLENDENABLE = 27, RS_STENCILENABLE = 52, RS_STENCILPASS = 55,
  RS_STENCILFUNC = 56, RS_STENCILREF = 57, RS_COLORWRITEENABLE = 168,
};

bool g_quit = false;
LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_CLOSE) {
    g_quit = true;
    return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

// A cell's quad in clip space (Direct3D: +y up), clockwise on screen; u, v
// run 0..1 over the whole cell.
constexpr int kColumns = 4, kRows = 4;
struct Cells {
  std::vector<Vertex> v;
  static Vertex At(int cell, float fx, float fy, float z, uint32_t color) {
    const float x0 = -1 + 2.0f / kColumns * static_cast<float>(cell % kColumns);
    const float y0 = 1 - 2.0f / kRows * static_cast<float>(cell / kColumns);
    return {x0 + 2.0f / kColumns * fx, y0 - 2.0f / kRows * fy, z, color, fx, fy};
  }
  uint32_t Quad(int cell, float z, uint32_t color, float from = 0, float to = 1) {
    const uint32_t start = static_cast<uint32_t>(v.size());
    v.insert(v.end(), {At(cell, from, 0, z, color), At(cell, to, 0, z, color), At(cell, from, 1, z, color),
                       At(cell, to, 0, z, color), At(cell, to, 1, z, color), At(cell, from, 1, z, color)});
    return start;
  }
  // Four corners (TL, TR, BL, BR) for the indexed draw.
  uint32_t Corners(int cell, float z, uint32_t color) {
    const uint32_t start = static_cast<uint32_t>(v.size());
    v.insert(v.end(), {At(cell, 0, 0, z, color), At(cell, 1, 0, z, color), At(cell, 0, 1, z, color),
                       At(cell, 1, 1, z, color)});
    return start;
  }
};
// Writes one quad (6 vertices) into a locked buffer.
void WriteQuad(void* to, int cell, uint32_t color, float from, float to_) {
  Cells c;
  c.Quad(cell, 0.5f, color, from, to_);
  std::memcpy(to, c.v.data(), 6 * sizeof(Vertex));
}
}  // namespace

int main(int argc, char** argv) {
  const bool validation = !(argc > 1 && std::strcmp(argv[1], "--no-validation") == 0);
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSW wc{};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.lpszClassName = L"t3r_vk_tracker_test";
  RegisterClassW(&wc);
  RECT rc{0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight)};
  AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
  HWND hwnd = CreateWindowW(wc.lpszClassName, L"ThiefReshadowed tracker test", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                            CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
  ShowWindow(hwnd, SW_SHOW);

  vk::Config config;
  config.surfaceExtensions = {VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
  config.createSurface = [&](VkInstance instance, VkSurfaceKHR* surface) {
    auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vk::InstanceProc(instance, "vkCreateWin32SurfaceKHR"));
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance = inst;
    ci.hwnd = hwnd;
    return create(instance, &ci, nullptr, surface);
  };
  config.width = kWidth;
  config.height = kHeight;
  config.vsync = false;
  config.validation = validation;
  config.readable = true;
  vk::Context ctx;
  std::string error;
  if (!ctx.Init(config, &error)) {
    std::fprintf(stderr, "FAILED: init %s\n", error.c_str());
    return 1;
  }
  const VkExtent2D extent = ctx.extent();
  if (extent.width != kWidth || extent.height != kHeight) std::printf("note: window is %ux%u\n", extent.width, extent.height);

  int failures = 0;
  {
    vk::Tracker t(&ctx);
    if (!t.Init(&error, extent.width, extent.height)) {
      std::fprintf(stderr, "FAILED: tracker %s\n", error.c_str());
      return 1;
    }
    const uint32_t vs = t.CreateVertexShader(kDecl, kVs, std::size(kVs));
    const uint32_t psColor = t.CreatePixelShader(kPsColor, std::size(kPsColor));
    const uint32_t psTexture = t.CreatePixelShader(kPsTexture, std::size(kPsTexture));
    const uint32_t psSample = t.CreatePixelShader(kPsSample, std::size(kPsSample));
    if (!vs || !psColor || !psTexture || !psSample) {
      std::fprintf(stderr, "FAILED: shaders %s\n", t.lastError().c_str());
      return 1;
    }

    // Geometry.
    Cells g;
    const uint32_t red0 = g.Quad(0, 0.5f, 0xFFFF0000);
    const uint32_t red1 = g.Quad(1, 0.5f, 0xFFFF0000);
    const uint32_t green1 = g.Quad(1, 0.5f, 0x8000FF00);
    const uint32_t near2 = g.Quad(2, 0.3f, 0xFF00FF00);
    const uint32_t far2 = g.Quad(2, 0.6f, 0xFFFF0000);
    const uint32_t white3 = g.Quad(3, 0.5f, 0xFFFFFFFF);
    const uint32_t white4 = g.Quad(4, 0.5f, 0xFFFFFFFF);
    const uint32_t low5 = g.Quad(5, 0.5f, 0x40FF0000, 0, 0.5f);
    const uint32_t high5 = g.Quad(5, 0.5f, 0xC0FF0000, 0.5f, 1);
    const uint32_t mask6 = g.Quad(6, 0.5f, 0xFFFFFFFF, 0, 0.5f);
    const uint32_t green6 = g.Quad(6, 0.5f, 0xFF00FF00);
    const uint32_t yellow7 = g.Corners(7, 0.5f, 0xFFFFFF00);
    const uint32_t dxt8 = g.Quad(8, 0.5f, 0xFFFFFFFF);
    const uint32_t x8_9 = g.Quad(9, 0.5f, 0xFFFFFFFF);
    const uint32_t update12 = g.Quad(12, 0.5f, 0xFFFFFFFF);
    const uint32_t target13 = g.Quad(13, 0.5f, 0xFFFFFFFF);
    // The left half of a whole target, in clip space.
    const uint32_t targetLeft = static_cast<uint32_t>(g.v.size());
    static const float kLeft[6][2] = {{-1, 1}, {0, 1}, {-1, -1}, {0, 1}, {0, -1}, {-1, -1}};
    for (const auto& p : kLeft) g.v.push_back({p[0], p[1], 0.5f, 0xFFFF0000, 0, 0});
    const uint16_t indices[6] = {0, 1, 2, 1, 3, 2};

    vk::BufferResource vb, ib, dynamic, plain;
    vk::Buffer readback;
    if (!vb.Create(&ctx, static_cast<uint32_t>(g.v.size() * sizeof(Vertex))) ||
        !ib.Create(&ctx, sizeof indices, vk::kFormatIndex16) || !dynamic.Create(&ctx, 6 * sizeof(Vertex)) ||
        !plain.Create(&ctx, 6 * sizeof(Vertex)) ||
        !ctx.CreateBuffer(VkDeviceSize{extent.width} * extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true,
                          &readback)) {
      std::fprintf(stderr, "FAILED: buffers %s\n", ctx.lastError().c_str());
      return 1;
    }
    std::memcpy(vb.Lock(0, 0), g.v.data(), g.v.size() * sizeof(Vertex));
    vb.Unlock();
    std::memcpy(ib.Lock(0, 0), indices, sizeof indices);
    ib.Unlock();

    // Textures: DXT1 8x8 (2x2 blocks: red left, green right; colour 0 of
    // each block, all indices 0), X8R8G8B8 2x2 red with alpha bytes 0, and
    // A8R8G8B8 2x2 red (green later).
    vk::TextureResource dxt, x8, updated, target, copy;
    if (!dxt.Create(&ctx, vk::kFormatDXT1, 8, 8, 1, false) || !x8.Create(&ctx, vk::kFormatX8R8G8B8, 2, 2, 1, false) ||
        !updated.Create(&ctx, vk::kFormatA8R8G8B8, 2, 2, 1, false) ||
        !target.CreateRenderTarget(&ctx, vk::kFormatA8R8G8B8, 64, 64) ||
        !copy.CreateRenderTarget(&ctx, vk::kFormatA8R8G8B8, 64, 64)) {
      std::fprintf(stderr, "FAILED: textures %s\n", ctx.lastError().c_str());
      return 1;
    }
    auto fill = [](vk::TextureResource& tex, auto write) {
      vk::TextureResource::Locked l;
      tex.Lock(0, 0, nullptr, 0, &l);
      write(static_cast<uint8_t*>(l.bits), l.pitch);
      tex.Unlock(0, 0);
    };
    fill(dxt, [](uint8_t* p, uint32_t pitch) {
      for (int by = 0; by < 2; ++by)
        for (int bx = 0; bx < 2; ++bx) {
          const uint16_t c0 = bx == 0 ? 0xF800 : 0x07E0;
          uint8_t* b = p + by * pitch + bx * 8;
          std::memset(b, 0, 8);
          std::memcpy(b, &c0, 2);
        }
    });
    auto solid = [](uint32_t argb) {
      return [argb](uint8_t* p, uint32_t pitch) {
        for (int y = 0; y < 2; ++y)
          for (int x = 0; x < 2; ++x) std::memcpy(p + y * pitch + x * 4, &argb, 4);
      };
    };
    fill(x8, solid(0x00FF0000));
    fill(updated, solid(0xFFFF0000));

    const int frames = 3;
    std::vector<uint32_t> targetPixels(64 * 64), copyPixels(64 * 64);
    for (int f = 0; f < frames && !g_quit;) {
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
      if (f == frames - 1) fill(updated, solid(0xFF00FF00));
      if (!t.BeginFrame()) {
        if (t.lastError() != "no frame") {
          std::fprintf(stderr, "FAILED: frame %s\n", t.lastError().c_str());
          return 1;
        }
        continue;
      }
      t.Clear(7, 0xFF0000FF, 1.0f, 0);
      t.SetVertexShader(vs);
      t.SetPixelShader(psColor);
      t.SetStreamSource(&vb, sizeof(Vertex));
      t.Draw(4, red0, 2);
      // Blend.
      t.Draw(4, red1, 2);
      t.SetRenderState(RS_ALPHABLENDENABLE, 1);
      t.SetRenderState(RS_SRCBLEND, 5);
      t.SetRenderState(RS_DESTBLEND, 6);
      t.Draw(4, green1, 2);
      t.SetRenderState(RS_ALPHABLENDENABLE, 0);
      // Depth.
      t.Draw(4, near2, 2);
      t.Draw(4, far2, 2);
      // Cull.
      t.SetRenderState(RS_CULLMODE, 3);
      t.Draw(4, white3, 2);
      t.SetRenderState(RS_CULLMODE, 2);
      t.Draw(4, white4, 2);
      t.SetRenderState(RS_CULLMODE, 3);
      // Alpha test.
      t.SetRenderState(RS_ALPHATESTENABLE, 1);
      t.SetRenderState(RS_ALPHAFUNC, 5);
      t.SetRenderState(RS_ALPHAREF, 0x80);
      t.Draw(4, low5, 2);
      t.Draw(4, high5, 2);
      t.SetRenderState(RS_ALPHATESTENABLE, 0);
      // Stencil.
      t.SetRenderState(RS_STENCILENABLE, 1);
      t.SetRenderState(RS_STENCILFUNC, 8);
      t.SetRenderState(RS_STENCILPASS, 3);
      t.SetRenderState(RS_STENCILREF, 1);
      t.SetRenderState(RS_COLORWRITEENABLE, 0);
      t.SetRenderState(RS_ZWRITEENABLE, 0);
      t.Draw(4, mask6, 2);
      t.SetRenderState(RS_COLORWRITEENABLE, 0xF);
      t.SetRenderState(RS_STENCILFUNC, 3);
      t.SetRenderState(RS_STENCILPASS, 1);
      t.Draw(4, green6, 2);
      t.SetRenderState(RS_STENCILENABLE, 0);
      t.SetRenderState(RS_ZWRITEENABLE, 1);
      // Indexed, empty stage.
      t.SetPixelShader(psTexture);
      t.SetIndices(&ib, yellow7);
      t.DrawIndexed(4, 0, 4, 0, 2);
      // Textures.
      t.SetPixelShader(psSample);
      t.SetTexture(0, &dxt);
      t.Draw(4, dxt8, 2);
      t.SetTexture(0, &x8);
      t.SetRenderState(RS_ALPHATESTENABLE, 1);
      t.Draw(4, x8_9, 2);
      t.SetRenderState(RS_ALPHATESTENABLE, 0);
      t.SetTexture(0, &updated);
      t.Draw(4, update12, 2);
      t.SetTexture(0, nullptr);
      // Render target.
      t.SetRenderTarget(&target, false);
      t.SetPixelShader(psColor);
      t.Clear(1, 0xFF00FF00, 1.0f, 0);
      t.Draw(4, targetLeft, 2);
      t.SetRenderTarget(nullptr, true);
      // Target to target on the GPU (all, then the red left half over the
      // right), then both read back mid-frame; drawing goes on after.
      const int32_t leftHalf[4] = {0, 0, 32, 64};
      bool transfers = t.CopyTarget(&target, nullptr, &copy, 0, 0) && t.CopyTarget(&target, leftHalf, &copy, 32, 0) &&
                       t.ReadTarget(&target, targetPixels.data(), 64 * 4) &&
                       t.ReadTarget(&copy, copyPixels.data(), 64 * 4);
      if (!transfers) {
        std::fprintf(stderr, "FAILED: transfers %s\n", t.lastError().c_str());
        return 1;
      }
      t.SetPixelShader(psSample);
      t.SetTexture(0, &target);
      t.Draw(4, target13, 2);
      t.SetTexture(0, nullptr);
      // Locks between draws.
      t.SetPixelShader(psColor);
      t.SetStreamSource(&dynamic, sizeof(Vertex));
      WriteQuad(dynamic.Lock(0, vk::kLockDiscard), 10, 0xFFFFFF00, 0, 0.5f);
      dynamic.Unlock();
      t.Draw(4, 0, 2);
      WriteQuad(dynamic.Lock(0, vk::kLockDiscard), 10, 0xFFFFFFFF, 0.5f, 1);
      dynamic.Unlock();
      t.Draw(4, 0, 2);
      t.SetStreamSource(&plain, sizeof(Vertex));
      WriteQuad(plain.Lock(0, 0), 11, 0xFF00FFFF, 0, 0.5f);
      plain.Unlock();
      t.Draw(4, 0, 2);
      WriteQuad(plain.Lock(0, 0), 11, 0xFFFFFFFF, 0.5f, 1);
      plain.Unlock();
      t.Draw(4, 0, 2);
      t.SetStreamSource(&vb, sizeof(Vertex));
      // Fixed function.
      {
        struct Rhw {
          float x, y, z, rhw;
          uint32_t color;
          float u, v;
        };
        const float cw = static_cast<float>(extent.width) / kColumns, ch = static_cast<float>(extent.height) / kRows;
        const float l = 2 * cw, r = 3 * cw, top = 3 * ch, b = 4 * ch;
        const uint32_t grey = 0xFF808080;
        const Rhw quad[6] = {{l, top, 0.5f, 1, grey, 0, 0}, {r, top, 0.5f, 1, grey, 1, 0}, {l, b, 0.5f, 1, grey, 0, 1},
                             {r, top, 0.5f, 1, grey, 1, 0}, {r, b, 0.5f, 1, grey, 1, 1},   {l, b, 0.5f, 1, grey, 0, 1}};
        t.SetFVF(0x144);
        t.SetPixelShader(0);
        t.SetTexture(0, &updated);
        t.SetTextureStageState(0, 1, 4);  // COLOROP MODULATE
        t.SetTextureStageState(0, 2, 2);  // TEXTURE
        t.SetTextureStageState(0, 3, 0);  // DIFFUSE
        t.DrawUP(4, 2, quad, sizeof(Rhw));
        t.SetTexture(0, nullptr);

        struct Xyz {
          float x, y, z;
          uint32_t color;
        };
        const uint32_t white = 0xFFFFFFFF;
        const Xyz unit[6] = {{0, 1, 0.5f, white}, {1, 1, 0.5f, white}, {0, 0, 0.5f, white},
                             {1, 1, 0.5f, white}, {1, 0, 0.5f, white}, {0, 0, 0.5f, white}};
        const float scale[16] = {0.25f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const float move[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.5f, -1, 0, 1};
        const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        t.SetFVF(0x042);
        t.SetTransform(256, scale);
        t.SetTransform(2, move);
        t.SetTransform(3, identity);
        t.SetRenderState(60, 0xFFFF8000);  // TEXTUREFACTOR
        t.SetTextureStageState(0, 2, 2);   // TEXTURE, none bound: white under fixed function
        t.SetTextureStageState(0, 3, 3);   // TFACTOR
        t.DrawUP(4, 2, unit, sizeof(Xyz));
        t.SetTransform(2, identity);
        t.SetTransform(256, identity);
        t.SetVertexShader(vs);
      }
      if (!t.EndFrame(++f == frames ? &readback : nullptr)) {
        std::fprintf(stderr, "FAILED: present %s\n", t.lastError().c_str());
        return 1;
      }
    }
    t.Finish();
    std::printf("draws %u, pipelines %u, descriptor sets %u, skipped %u\n", t.stats().draws, t.stats().pipelines,
                t.stats().descriptorSets, t.stats().skipped);
    std::printf("fixed-function shaders %u, unsupported ops %u\n", t.stats().fixedShaders, t.stats().unsupportedOps);
    std::printf("renames %u, uploads %u, late uploads %u; buffer copies: discard %zu, plain %zu\n",
                vk::resourceStats.renames, vk::resourceStats.uploads, vk::resourceStats.lateUploads,
                dynamic.versions(), plain.versions());

    struct Expect {
      const char* name;
      int cell;
      float at;  // across the cell
      int r, g, b;
    } expect[] = {
        {"0 opaque", 0, 0.5f, 255, 0, 0},       {"1 blend", 1, 0.5f, 127, 128, 0},
        {"2 depth", 2, 0.5f, 0, 255, 0},        {"3 cull CCW (drawn)", 3, 0.5f, 255, 255, 255},
        {"4 cull CW (culled)", 4, 0.5f, 0, 0, 255}, {"5 alpha test, killed", 5, 0.25f, 0, 0, 255},
        {"5 alpha test, passed", 5, 0.75f, 255, 0, 0}, {"6 stencil, inside", 6, 0.25f, 0, 255, 0},
        {"6 stencil, outside", 6, 0.75f, 0, 0, 255},   {"7 indexed, empty stage", 7, 0.5f, 255, 255, 0},
        {"8 DXT1, left", 8, 0.25f, 255, 0, 0},           {"8 DXT1, right", 8, 0.75f, 0, 255, 0},
        {"9 X8 alpha reads 1", 9, 0.5f, 255, 0, 0},      {"10 DISCARD, first", 10, 0.25f, 255, 255, 0},
        {"10 DISCARD, second", 10, 0.75f, 255, 255, 255}, {"11 plain lock, first", 11, 0.25f, 0, 255, 255},
        {"11 plain lock, second", 11, 0.75f, 255, 255, 255}, {"12 texture updated", 12, 0.5f, 0, 255, 0},
        {"13 target, left", 13, 0.25f, 255, 0, 0},       {"13 target, right", 13, 0.75f, 0, 255, 0},
        {"14 fixed, XYZRHW modulate", 14, 0.5f, 0, 128, 0},
        {"15 fixed, transformed", 15, 0.25f, 255, 128, 0}, {"15 fixed, outside", 15, 0.75f, 0, 0, 255},
    };
    const bool bgra = ctx.colorFormat() == VK_FORMAT_B8G8R8A8_UNORM;
    const uint8_t* px = static_cast<const uint8_t*>(readback.mapped);
    for (const Expect& e : expect) {
      const uint32_t cw = extent.width / kColumns, ch = extent.height / kRows;
      const uint32_t x = (e.cell % kColumns) * cw + static_cast<uint32_t>(e.at * cw);
      const uint32_t y = (e.cell / kColumns) * ch + ch / 2;
      const uint8_t* p = px + (static_cast<size_t>(y) * extent.width + x) * 4;
      const int r = bgra ? p[2] : p[0], gg = p[1], b = bgra ? p[0] : p[2];
      const bool ok = std::abs(r - e.r) <= 3 && std::abs(gg - e.g) <= 3 && std::abs(b - e.b) <= 3;
      std::printf("%-26s %3d %3d %3d  %s\n", e.name, r, gg, b, ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
    }
    // Readback of render targets (D3D order: 0xAARRGGBB).
    const struct {
      const char* name;
      const std::vector<uint32_t>* pixels;
      int x;
      uint32_t argb;
    } texels[] = {{"read target, left", &targetPixels, 16, 0xFFFF0000},
                  {"read target, right", &targetPixels, 48, 0xFF00FF00},
                  {"copied target, left", &copyPixels, 16, 0xFFFF0000},
                  {"copied rect, right", &copyPixels, 48, 0xFFFF0000}};
    for (const auto& e : texels) {
      const uint32_t v = (*e.pixels)[32 * 64 + e.x];
      const bool ok = v == e.argb;
      std::printf("%-26s %08X  %s\n", e.name, v, ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
    }
    // One light's shadow volumes (BeginShadowLight): the light reaches cells 0
    // and 1, at the floor's depth. Faces behind the floor count +1 (front),
    // then -1 (back), volume by volume and never below 0; the floor is lit
    // where 0 is left.
    {
      const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      const auto draw = [&](int cell, float z, uint32_t color, float from, float to, bool back = false) {
        Cells c;
        c.Quad(cell, z, color, from, to);
        if (back) std::swap(c.v[1], c.v[2]), std::swap(c.v[4], c.v[5]);
        t.DrawUP(4, 2, c.v.data(), sizeof(Vertex));
      };
      const auto volume = [&](int cell, bool front, bool back, float from, float to) {
        t.SetRenderState(RS_CULLMODE, 3);
        t.SetRenderState(54, 4);  // STENCILZFAIL INCRSAT
        if (front) draw(cell, 0.7f, 0, from, to);
        t.SetRenderState(RS_CULLMODE, 2);
        t.SetRenderState(54, 5);  // DECRSAT
        if (back) draw(cell, 0.7f, 0, from, to, true);
      };
      bool drawn = t.BeginFrame();
      if (drawn) {
        t.SetRenderTarget(nullptr, true);
        t.SetViewport(0, 0, extent.width, extent.height, 0, 1);
        t.Clear(7, 0xFF0000FF, 1.0f, 0);
        t.SetVertexShader(vs);
        t.SetPixelShader(psColor);
        t.SetRenderState(RS_CULLMODE, 3);
        for (int cell : {0, 1, 2, 4}) draw(cell, 0.5f, 0xFFFF0000, 0, 1);
        t.SetRenderState(RS_ZWRITEENABLE, 0);
        t.SetRenderState(RS_STENCILENABLE, 1);
        t.SetRenderState(RS_STENCILREF, 0);
        // The second light is over cell 2, but ends in front of its floor.
        const float boxes[2][2][3] = {{{-1, 0.5f, 0.4f}, {0, 1, 0.6f}}, {{0, 0.5f, 0.1f}, {0.5f, 1, 0.2f}}};
        for (int light = 0; light < 2; ++light) {
          t.BeginShadowLight(boxes[light][0], boxes[light][1], identity);
          t.Clear(4, 0, 1.0f, 0);
          t.SetRenderState(RS_COLORWRITEENABLE, 0);
          t.SetRenderState(RS_STENCILFUNC, 8);
          t.SetRenderState(RS_STENCILPASS, 1);
          if (light == 0) {
            volume(0, false, true, 0, 0.5f);  // an open volume, then a shadow
            volume(0, true, false, 0, 0.5f);
            volume(1, true, true, 0, 0.5f);   // a whole volume
            volume(1, false, true, 0.5f, 1);  // an open one
          }
          t.SetRenderState(RS_CULLMODE, 3);
          t.SetRenderState(RS_COLORWRITEENABLE, 0xF);
          t.SetRenderState(RS_STENCILFUNC, 3);
          for (int cell : {0, 1, 2, 4}) draw(cell, 0.5f, 0xFF00FF00, 0, 1);
          t.EndShadowLight();
        }
        t.SetRenderState(54, 1);
        t.SetRenderState(RS_STENCILENABLE, 0);
        t.SetRenderState(RS_ZWRITEENABLE, 1);
        drawn = t.EndFrame(&readback);
      }
      t.Finish();
      const struct {
        const char* name;
        int cell;
        float at;
        bool lit;
      } spots[] = {{"light, open, then shadow", 0, 0.25f, false},     {"light, lit", 0, 0.75f, true},
                   {"light, volume behind", 1, 0.25f, true},  {"light, open volume", 1, 0.75f, true},
                   {"light, beside its box", 4, 0.5f, false}, {"light, behind its box", 2, 0.5f, !ctx.features().depthBounds}};
      for (const auto& s : spots) {
        const uint32_t cw = extent.width / kColumns, ch = extent.height / kRows;
        const uint32_t x = static_cast<uint32_t>((static_cast<float>(s.cell % kColumns) + s.at) * static_cast<float>(cw));
        const uint32_t y = static_cast<uint32_t>(s.cell / kColumns) * ch + ch / 2;
        const uint8_t* p = px + (static_cast<size_t>(y) * extent.width + x) * 4;
        const bool right = drawn && p[1] == (s.lit ? 255 : 0) && p[bgra ? 2 : 0] == (s.lit ? 0 : 255);
        std::printf("%-26s %s\n", s.name, right ? "ok" : "WRONG");
        failures += right ? 0 : 1;
      }
    }
    // Temporal anti-aliasing: a white shape's slanted edges, with the camera
    // still, then panning by some pixels each frame, then turning under a
    // projection like the game's (infinite, the world in half of the depth
    // range, the sky with a camera of its own in the rest). Every pixel
    // has to be close to the share of it that the shape covers, which needs
    // the jitter taken out and the history moved the right way.
    {
      struct Colored {
        float x, y, z;
        uint32_t color;
      };
      t.SetTaa(true);
      for (int motion = 0; motion < 3; ++motion) {
        const bool panning = motion == 1, turning = motion == 2;
        const float w = static_cast<float>(extent.width), h = static_cast<float>(extent.height);
        // In Direct3D's pixels (centres at whole numbers) at the last frame.
        const float left = w * 0.3f, right = w * 0.6f, top = h * 0.2f, bottom = h * 0.8f, slant = h * 0.07f;
        constexpr int kFrames = 48;
        bool drawn = true;
        for (int f = 0; f < kFrames && drawn; ++f) {
          const float dx = panning ? 4.37f * static_cast<float>(kFrames - 1 - f) : 0.0f;
          const float dy = panning ? -1.21f * static_cast<float>(kFrames - 1 - f) : 0.0f;
          const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
          float view[16];
          std::memcpy(view, identity, sizeof view);
          view[12] = 2 * dx / w;
          view[13] = -2 * dy / h;
          float projection[16], skyView[16];
          std::memcpy(projection, identity, sizeof projection);
          if (turning) {
            // The last frame's camera is the world's axes; before it, yaw.
            const float yaw = 0.0046f * static_cast<float>(kFrames - 1 - f);
            view[0] = view[10] = std::cos(yaw);
            view[2] = -std::sin(yaw);
            view[8] = std::sin(yaw);
            projection[0] = 1.25f, projection[5] = 2.03f, projection[11] = 1, projection[14] = -1, projection[15] = 0;
          }
          std::memcpy(skyView, view, sizeof view);
          if (turning) view[12] = 300 * (1 - view[0]), view[14] = -300 * view[2];  // and it is not at the origin
          const auto at = [&](float x, float y) {
            const float cx = 2 * x / w - 1, cy = 1 - 2 * y / h, distance = 500;
            if (turning) return Colored{cx * distance / 1.25f, cy * distance / 2.03f, distance, 0xFFFFFFFF};
            return Colored{cx, cy, 0.5f, 0xFFFFFFFF};
          };
          const Colored quad[6] = {at(left, top),          at(right, top + slant),    at(left, bottom),
                                   at(right, top + slant), at(right, bottom + slant), at(left, bottom)};
          drawn = t.BeginFrame();
          if (!drawn) break;
          t.SetRenderTarget(nullptr, true);
          t.SetViewport(0, 0, extent.width, extent.height, 0, turning ? 0.5f : 1.0f);
          t.Clear(7, 0xFF000000, 1.0f, 0);
          t.BeginScenePart(vk::TaaPass::kWorld, view, projection, 0, turning ? 0.5f : 1.0f);
          if (turning) t.BeginScenePart(vk::TaaPass::kSky, skyView, projection, 0.5f, 1);
          t.SetTransform(256, identity);
          t.SetTransform(2, view);
          t.SetTransform(3, projection);
          t.SetFVF(0x42);  // XYZ | DIFFUSE
          t.SetPixelShader(0);
          t.SetTexture(0, nullptr);
          t.SetTextureStageState(0, 1, 2);  // COLOROP SELECTARG1
          t.SetTextureStageState(0, 2, 0);  // COLORARG1 DIFFUSE
          t.SetTextureStageState(1, 1, 1);  // COLOROP DISABLE
          t.SetRenderState(RS_CULLMODE, 1);
          t.DrawUP(4, 2, quad, sizeof(Colored));
          t.EndScenePart(true);
          drawn = t.EndFrame(&readback);
        }
        t.Finish();
        // The covered share, from 16 x 16 points of each pixel.
        double total = 0, worst = 0;
        int edge = 0;
        for (uint32_t y = 2; drawn && y + 2 < extent.height; ++y)
          for (uint32_t x = 2; x + 2 < extent.width; ++x) {
            int inside = 0;
            for (int s = 0; s < 256; ++s) {
              const float sx = static_cast<float>(x) + (static_cast<float>(s % 16) + 0.5f) / 16 - 0.5f;
              const float sy = static_cast<float>(y) + (static_cast<float>(s / 16) + 0.5f) / 16 - 0.5f;
              const float skew = (sx - left) / (right - left) * slant;
              inside += sx >= left && sx < right && sy >= top + skew && sy < bottom + skew;
            }
            const double off =
                std::fabs(px[(static_cast<size_t>(y) * extent.width + x) * 4 + 1] / 255.0 - inside / 256.0);
            if (inside > 0 && inside < 256) total += off, ++edge;
            worst = std::max(worst, off);
          }
        const double mean = edge ? total / edge : 1;
        const bool right_ = drawn && mean < 0.12 && worst < 0.5;
        std::printf("%-26s mean %.3f worst %.3f  %s\n", turning ? "TAA edges, turning" : panning ? "TAA edges, panning" : "TAA edges, still", mean,
                    worst, right_ ? "ok" : "WRONG");
        failures += right_ ? 0 : 1;
      }
      // Fine detail: stripes of 4, 6 and 8 pixels, whose contrast has to
      // survive a pan (the history is filtered anew each frame).
      for (bool panning : {false, true}) {
        const float w = static_cast<float>(extent.width), h = static_cast<float>(extent.height);
        constexpr int kFrames = 48;
        const int periods[3] = {4, 6, 8};
        bool drawn = true;
        for (int f = 0; f < kFrames && drawn; ++f) {
          const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
          float view[16];
          std::memcpy(view, identity, sizeof view);
          if (panning) view[12] = 2 * -4.31f * static_cast<float>(kFrames - 1 - f) / w;
          std::vector<Colored> stripes;
          for (int band = 0; band < 3; ++band)
            for (int k = -300 / periods[band]; k * periods[band] < static_cast<int>(w) + 300; ++k) {
              const float x0 = static_cast<float>(k * periods[band]) - 0.5f, x1 = x0 + static_cast<float>(periods[band]) / 2;
              const float y0 = h * (0.1f + 0.3f * static_cast<float>(band)), y1 = y0 + h * 0.2f;
              const auto at = [&](float x, float y) {
                return Colored{2 * x / w - 1, 1 - 2 * y / h, 0.5f, 0xFF808080};
              };
              for (const Colored& c : {at(x0, y0), at(x1, y0), at(x0, y1), at(x1, y0), at(x1, y1), at(x0, y1)})
                stripes.push_back(c);
            }
          drawn = t.BeginFrame();
          if (!drawn) break;
          t.Clear(7, 0xFF202020, 1.0f, 0);
          t.BeginScenePart(vk::TaaPass::kWorld, view, identity, 0, 1);
          t.SetTransform(2, view);
          t.SetTransform(3, identity);
          t.DrawUP(4, static_cast<uint32_t>(stripes.size() / 3), stripes.data(), sizeof(Colored));
          t.EndScenePart(true);
          drawn = t.EndFrame(&readback);
        }
        t.Finish();
        double contrast[3] = {};
        for (int band = 0; band < 3; ++band) {
          const uint32_t y = static_cast<uint32_t>(h * (0.2f + 0.3f * static_cast<float>(band)));
          double re = 0, im = 0;
          int n = 0;
          for (uint32_t x = 120; x < 120 + 240; ++x, ++n) {
            const double v = px[(static_cast<size_t>(y) * extent.width + x) * 4 + 1], a = 6.283185307 * x / periods[band];
            re += v * std::cos(a), im += v * std::sin(a);
          }
          // Against the same stripes drawn exactly (96 apart).
          double er = 0, ei = 0;
          for (int x = 0; x < periods[band] / 2; ++x)
            er += std::cos(6.283185307 * x / periods[band]), ei += std::sin(6.283185307 * x / periods[band]);
          contrast[band] = std::hypot(re, im) / n / (96.0 * std::hypot(er, ei) / periods[band]);
        }
        const bool kept = drawn && contrast[0] > 0.4 && contrast[1] > 0.6 && contrast[2] > 0.7;
        std::printf("%-26s %.2f %.2f %.2f  %s\n", panning ? "TAA detail, panning" : "TAA detail, still", contrast[0],
                    contrast[1], contrast[2], kept ? "ok" : "WRONG");
        failures += kept ? 0 : 1;
      }
      t.SetTaa(false);
    }
    // Bloom's source: a scene with a bright line every 16 pixels drawn to a
    // target 16 times smaller with one sample a pixel (bloom's first pass,
    // XYZRHW and four texture coordinates). Each sample falls between the
    // lines; the scene is averaged first, so every pixel gets 1/16 of white.
    {
      vk::TextureResource scene, small;
      std::vector<uint8_t> got(32 * 16 * 4);
      bool ok = scene.CreateRenderTarget(&ctx, vk::kFormatX8R8G8B8, 512, 256) &&
                small.CreateRenderTarget(&ctx, vk::kFormatX8R8G8B8, 32, 16) && t.BeginFrame();
      if (ok) {
        struct Line {
          float x, y, z, rhw;
          uint32_t color;
        };
        std::vector<Line> lines;
        for (int k = 0; k < 32; ++k) {
          const float x0 = static_cast<float>(k * 16) + 7.5f, x1 = x0 + 1;
          for (const Line& v : {Line{x0, 0, 0.5f, 1, 0xFFFFFFFF}, Line{x1, 0, 0.5f, 1, 0xFFFFFFFF},
                                Line{x0, 256, 0.5f, 1, 0xFFFFFFFF}, Line{x1, 0, 0.5f, 1, 0xFFFFFFFF},
                                Line{x1, 256, 0.5f, 1, 0xFFFFFFFF}, Line{x0, 256, 0.5f, 1, 0xFFFFFFFF}})
            lines.push_back(v);
        }
        t.SetRenderTarget(&scene, false);
        t.Clear(1, 0xFF000000, 1.0f, 0);
        t.SetFVF(0x044);  // XYZRHW | DIFFUSE
        t.SetPixelShader(0);
        t.SetTexture(0, nullptr);
        t.SetTextureStageState(0, 1, 2);  // COLOROP SELECTARG1
        t.SetTextureStageState(0, 2, 0);  // COLORARG1 DIFFUSE
        t.SetTextureStageState(1, 1, 1);  // COLOROP DISABLE
        t.SetRenderState(RS_CULLMODE, 1);
        t.DrawUP(4, static_cast<uint32_t>(lines.size() / 3), lines.data(), sizeof(Line));
        struct Bloom {
          float x, y, z, rhw;
          float uv[8];
        };
        const auto corner = [](float x, float y) {
          const float u = x / 32, v = y / 16, d = 0.0003f;
          return Bloom{x, y, 0, 1, {u - d, v - d, u - d, v + d, u + d, v - d, u + d, v + d}};
        };
        const Bloom quad[4] = {corner(0, 16), corner(32, 16), corner(0, 0), corner(32, 0)};
        t.SetRenderTarget(&small, false);
        t.SetFVF(0x404);  // XYZRHW | TEX4
        t.SetTexture(0, &scene);
        t.SetTextureStageState(0, 2, 2);   // COLORARG1 TEXTURE
        t.SetTextureStageState(0, 16, 2);  // MAGFILTER LINEAR
        t.SetTextureStageState(0, 17, 2);  // MINFILTER LINEAR
        t.DrawUP(5, 2, quad, sizeof(Bloom));
        t.SetTexture(0, nullptr);
        t.SetRenderTarget(nullptr, true);
        ok = t.EndFrame(&readback);
        t.Finish();
        ok = ok && t.ReadTarget(&small, got.data(), 32 * 4);
      }
      int lowest = 255, highest = 0;
      for (size_t i = 0; i < got.size(); i += 4) lowest = std::min<int>(lowest, got[i + 1]), highest = std::max<int>(highest, got[i + 1]);
      ok = ok && lowest >= 12 && highest <= 20;
      std::printf("%-26s %3d..%d  %s\n", "bloom source averaged", lowest, highest, ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
    }
    // Reset to another size (half), then the gamma ramp (inverted): one
    // cleared frame each, read back from the swap chain (scaled up).
    auto frameColor = [&](uint32_t argb, int* rgb) {
      if (!t.BeginFrame()) return false;
      t.Clear(1, argb, 1.0f, 0);
      if (!t.EndFrame(&readback)) return false;
      t.Finish();
      const uint8_t* p = px + (static_cast<size_t>(extent.height / 2) * extent.width + extent.width / 2) * 4;
      rgb[0] = bgra ? p[2] : p[0];
      rgb[1] = p[1];
      rgb[2] = bgra ? p[0] : p[2];
      return true;
    };
    const bool resized = t.ResizeTargets(extent.width / 2, extent.height / 2, vk::kFormatX8R8G8B8) &&
                         t.TargetWidth() == extent.width / 2;
    int rgb[3] = {};
    bool ok = resized && frameColor(0xFF204060, rgb) && rgb[0] == 0x20 && rgb[1] == 0x40 && rgb[2] == 0x60;
    std::printf("%-26s %3d %3d %3d  %s\n", "reset to half size", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
    failures += ok ? 0 : 1;
    uint16_t ramp[768];
    for (uint32_t i = 0; i < 768; ++i) ramp[i] = static_cast<uint16_t>((255 - i % 256) * 257);
    t.SetGammaRamp(ramp);
    ok = frameColor(0xFF204060, rgb) && rgb[0] == 0xDF && rgb[1] == 0xBF && rgb[2] == 0x9F;
    std::printf("%-26s %3d %3d %3d  %s\n", "gamma ramp inverted", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
    failures += ok ? 0 : 1;

    // HDR output: the encoding's anchors (PQ of 100 nits is 0.508), then,
    // when the display offers HDR10, frames through it: grey and the black
    // level, and back to SDR.

    for (uint32_t i = 0; i < 768; ++i) ramp[i] = static_cast<uint16_t>((i % 256) * 257);
    t.SetGammaRamp(ramp);
    // Vsync switched (the options screen's VSync, at a Reset): a swap chain
    // with the other present mode, drawn to at once; then back.
    {
      bool switched = true;
      for (bool on : {false, true}) {
        ctx.RequestVsync(on);
        switched = switched && frameColor(0xFF204060, rgb) && rgb[0] == 0x20 && rgb[1] == 0x40 && rgb[2] == 0x60;
      }
      std::printf("%-26s %3d %3d %3d  %s\n", "vsync switched", rgb[0], rgb[1], rgb[2], switched ? "ok" : "WRONG");
      failures += switched ? 0 : 1;
    }

    const float pq100 = vk::PresentPass::EncodeHdr(1.0f, 100.0f, 0);
    const float pqTop = vk::PresentPass::EncodeHdr(1.0f, 10000.0f, 0);
    const float pqBlack = vk::PresentPass::EncodeHdr(0.0f, 200.0f, 0);
    ok = std::fabs(pq100 - 0.5081f) < 0.002f && std::fabs(pqTop - 1.0f) < 0.001f && pqBlack < 0.001f &&
         vk::PresentPass::EncodeHdr(0.0f, 200.0f, 5) > 0.01f;
    std::printf("%-26s %.4f %.4f %.6f  %s\n", "HDR encoding anchors", pq100, pqTop, pqBlack, ok ? "ok" : "WRONG");
    failures += ok ? 0 : 1;
    // The encoding on this 8-bit swap chain: its code values to 8 bits.
    {
      const auto within8 = [](int got, float want) { return std::abs(got - static_cast<int>(want * 255.0f + 0.5f)) <= 1; };
      t.ForceHdrEncoding(true);
      t.SetHdr(200.0f, 0);
      ok = frameColor(0xFF808080, rgb) && within8(rgb[0], vk::PresentPass::EncodeHdr(128 / 255.0f, 200.0f, 0)) &&
           rgb[0] == rgb[1] && rgb[1] == rgb[2];
      std::printf("%-26s %3d %3d %3d  %s\n", "HDR grey 0x80 (8-bit)", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
      // Pure red in BT.2020 keeps some green and blue (BT.709's red is inside it).
      ok = frameColor(0xFFFF0000, rgb) && rgb[0] > rgb[1] && rgb[1] > rgb[2] && rgb[2] > 0;
      std::printf("%-26s %3d %3d %3d  %s\n", "HDR red to BT.2020", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
      ok = frameColor(0xFFFFFFFF, rgb) && within8(rgb[0], vk::PresentPass::EncodeHdr(1.0f, 200.0f, 0)) &&
           rgb[0] == rgb[1] && rgb[1] == rgb[2];
      std::printf("%-26s %3d %3d %3d  %s\n", "HDR white, 200 nits", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
      t.SetHdr(200.0f, 6);
      ok = frameColor(0xFF000000, rgb) && within8(rgb[0], vk::PresentPass::EncodeHdr(0.0f, 200.0f, 6)) && rgb[0] > 0;
      std::printf("%-26s %3d %3d %3d  %s\n", "HDR black level +6", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
      t.SetHdr(200.0f, 0);
      t.ForceHdrEncoding(false);
    }
    if (!ctx.hdrAvailable()) {
      std::printf("%-26s skipped: the display has no HDR10 (Windows HDR off?)\n", "HDR frames");
    } else {
      // A packed 10-bit swap-chain texel's red, green and blue (0..1023).
      auto hdrFrame = [&](uint32_t argb, int* rgb) {
        if (!t.BeginFrame()) return false;
        t.Clear(1, argb, 1.0f, 0);
        if (!t.EndFrame(&readback)) return false;
        t.Finish();
        const uint8_t* p = px + (static_cast<size_t>(extent.height / 2) * extent.width + extent.width / 2) * 4;
        uint32_t v;
        std::memcpy(&v, p, 4);
        const bool abgr = ctx.colorFormat() == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        rgb[0] = static_cast<int>(abgr ? v & 1023 : v >> 20 & 1023);
        rgb[1] = static_cast<int>(v >> 10 & 1023);
        rgb[2] = static_cast<int>(abgr ? v >> 20 & 1023 : v & 1023);
        return true;
      };
      const auto within = [](int got, float want) { return std::abs(got - static_cast<int>(want * 1023.0f + 0.5f)) <= 2; };
      ctx.RequestHdr(true);
      t.SetHdr(200.0f, 0);
      ok = hdrFrame(0xFF808080, rgb) && ctx.output() == vk::Output::kHdr10 &&
           within(rgb[0], vk::PresentPass::EncodeHdr(128 / 255.0f, 200.0f, 0)) && rgb[0] == rgb[1] && rgb[1] == rgb[2];
      std::printf("%-26s %4d %4d %4d  %s\n", "HDR grey 0x80 at 200 nits", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
      t.SetHdr(200.0f, 4);
      ok = hdrFrame(0xFF000000, rgb) && within(rgb[0], vk::PresentPass::EncodeHdr(0.0f, 200.0f, 4));
      std::printf("%-26s %4d %4d %4d  %s\n", "HDR black level +4", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
      t.SetHdr(200.0f, 0);
      ctx.RequestHdr(false);
      ok = frameColor(0xFF204060, rgb) && ctx.output() == vk::Output::kSdr && rgb[0] == 0x20 && rgb[1] == 0x40 &&
           rgb[2] == 0x60;
      std::printf("%-26s %3d %3d %3d  %s\n", "back to SDR", rgb[0], rgb[1], rgb[2], ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
    }
    ctx.Destroy(&readback);
  }
  ctx.Shutdown();  // first: the layer checks for leaks at vkDestroyDevice
  std::printf("validation errors: %u\n", ctx.validationErrors());
  failures += ctx.validationErrors() ? 1 : 0;
  DestroyWindow(hwnd);
  std::printf(failures ? "FAILED\n" : "PASSED\n");
  return failures ? 1 : 0;
}
