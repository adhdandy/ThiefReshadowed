#pragma once
// The renderer's device interface: everything the native replacements of the
// game's render code (src/render/flesh) ask of the GPU. Portable: no OS or
// graphics API headers.
//
// Milestone 2 of docs/RENDERER_REWRITE.md: the calls still mirror Direct3D 8
// (same state numbers, same arguments, same structure layouts), and the
// Windows host implements them over its Direct3D 8 device
// (src/hle/d3d8.cpp), which is the native Vulkan backend. Resources are still the game's: buffers,
// textures, surfaces and shaders are named by the guest handles it already
// holds (object addresses, shader handles).
//
// Every call returns Direct3D's status (0 = success; the game checks some),
// except where it returns a value.
#include <cstdint>

namespace t3r::render {

// Direct3D 8 numbering, as the game passes it.
enum : uint32_t {
  kTransformWorld = 256,
  kRsCullMode = 22,
  kRsAlphaTestEnable = 15,
  kRsAlphaRef = 24,
  kRsAlphaFunc = 25,
  kRsStencilZFail = 54,
  kRsTextureFactor = 60,
  kRsWrap0 = 128,
  kCullCw = 2,
  kCullCcw = 3,
  kCmpGreater = 5,
  kStencilIncrSat = 4,
  kStencilDecrSat = 5,
  kTriangleList = 4,
  kTriangleStrip = 5,
  kClearTarget = 1,
  kClearZBuffer = 2,
  kClearStencil = 4,
};

// The device the calls go to: the engine's (0, the default) or another
// guest device handle. Only for code that names its device itself.
void UseDevice(uint32_t device);

// --- Frame ---
uint32_t TestCooperativeLevel();
uint32_t BeginScene();
uint32_t EndScene();
// Rectangles and the region: host memory or null; window: guest handle.
uint32_t Present(const void* source, const void* dest, uint32_t window, const void* dirty);

// --- State ---
uint32_t SetVertexShader(uint32_t handle);
uint32_t SetPixelShader(uint32_t handle);
// Index buffer and the base vertex index added to every index.
uint32_t SetIndices(uint32_t indexBuffer, uint32_t baseVertex);
uint32_t SetStreamSource(uint32_t stream, uint32_t vertexBuffer, uint32_t stride);
// count float4 registers from data (host memory).
uint32_t SetVertexShaderConstants(uint32_t reg, const void* data, uint32_t count);
uint32_t SetPixelShaderConstants(uint32_t reg, const void* data, uint32_t count);
uint32_t SetRenderState(uint32_t state, uint32_t value);
// Reads a render state back (to restore it after a draw of our own).
uint32_t GetRenderState(uint32_t state);
// A texture (guest handle; 0 = none) on a stage, and a stage's state.
uint32_t SetTexture(uint32_t stage, uint32_t texture);
uint32_t SetTextureStageState(uint32_t stage, uint32_t type, uint32_t value);
// A 4x4 float matrix (host memory).
uint32_t SetTransform(uint32_t type, const void* matrix);
uint32_t GetTransform(uint32_t type, void* matrix);
// The fixed-function material (D3DMATERIAL8 layout, 68 bytes).
uint32_t SetMaterial(const void* material);
// Render target and depth surfaces (guest handles; depth 0 = none).
uint32_t SetRenderTarget(uint32_t surface, uint32_t depth);
// D3DVIEWPORT8 layout (x, y, width, height, minZ, maxZ), host memory.
uint32_t SetViewport(const void* viewport);
uint32_t GetViewport(void* viewport);
// The current viewport: origin and size in pixels.
void GetViewport(uint32_t* x, uint32_t* y, uint32_t* width, uint32_t* height);

// --- Drawing ---
// Indexed primitives from the current stream and index buffer.
uint32_t DrawIndexed(uint32_t type, uint32_t minIndex, uint32_t numVertices, uint32_t startIndex,
                     uint32_t primCount);
// Primitives from the current stream.
uint32_t Draw(uint32_t type, uint32_t startVertex, uint32_t primCount);
// Draws from vertices in host memory. Leaves vertex stream 0 unset (the
// caller resets any cache of it).
uint32_t DrawUP(uint32_t type, uint32_t primCount, const void* vertices, uint32_t stride);
// The whole viewport.
uint32_t Clear(uint32_t flags, uint32_t color, float z, uint32_t stencil);
// count rectangles (D3DRECT, host memory; 0 and null: the whole viewport).
uint32_t Clear(uint32_t count, const void* rects, uint32_t flags, uint32_t color, float z,
               uint32_t stencil);

// --- Resources (guest handles) ---
// Reference counts of any resource; return the new count.
uint32_t AddRef(uint32_t object);
uint32_t Release(uint32_t object);
// Writes the new buffer's handle to *buffer.
uint32_t CreateVertexBuffer(uint32_t length, uint32_t usage, uint32_t fvf, uint32_t pool,
                            uint32_t* buffer);
uint32_t CreateIndexBuffer(uint32_t length, uint32_t usage, uint32_t format, uint32_t pool,
                           uint32_t* buffer);
// Vertex or index buffer: maps size bytes from offset (0, 0: all), writes
// the address (guest) to *data.
uint32_t LockBuffer(uint32_t buffer, uint32_t offset, uint32_t size, uint32_t* data, uint32_t flags);
uint32_t UnlockBuffer(uint32_t buffer);
// D3DSURFACE_DESC layout, host memory.
uint32_t GetTextureLevelDesc(uint32_t texture, uint32_t level, void* desc);
// Writes the level's surface handle (referenced) to *surface.
uint32_t GetTextureSurface(uint32_t texture, uint32_t level, uint32_t* surface);
uint32_t GetSurfaceDesc(uint32_t surface, void* desc);

}  // namespace t3r::render
