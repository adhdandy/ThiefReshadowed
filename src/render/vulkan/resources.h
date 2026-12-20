#pragma once
// Direct3D 8 resources on Vulkan (milestone 3 of docs/RENDERER_REWRITE.md):
// vertex/index buffers and textures with D3D8's lock rules. Portable.
//
// Buffers live in host-visible memory. A lock that would write over data
// the GPU may still read renames the buffer instead (a free older copy, or a
// new one), as drivers do:
//   DISCARD      a fresh copy; the old contents are dropped;
//   NOOVERWRITE  as none: the game locks with it over bytes that
//                unfinished draws still read;
//   READONLY     in place;
//   none         in place if no unfinished draw reads the locked bytes,
//                otherwise a fresh copy with the old contents, so earlier
//                draws keep theirs (D3D would wait for the GPU instead).
// Each copy tracks the bytes written since it was last current, and only
// those are copied into it. A buffer locked more than once also keeps its
// contents in host memory: locks return that, Unlock copies the locked bytes
// to the GPU buffer, and renames copy from it, since reading the mapped
// buffer is slow (uncached). The game rewrites parts of a 7.5 MB vertex
// buffer every frame; copying all of it from mapped memory each time made
// level loads 20 times slower and cost a third of the frame rate.
//
// Textures keep a system-memory copy of every level in D3D's layout (as
// D3DPOOL_MANAGED does): Lock returns it, Unlock uploads the level. Uploads
// run before the next frame's draws, so a texture changed after a draw in
// the same frame shows the new contents in that draw too (counted as
// lateUploads; the game's managed textures are filled once).
//
// Render targets (D3DUSAGE_RENDERTARGET, one level, A8R8G8B8 or X8R8G8B8)
// have no system-memory copy: they start black and stay in the GENERAL
// layout, so they can be drawn to and sampled without transitions.
//
// The formats are the game's: A8R8G8B8, X8R8G8B8 (alpha reads 1) and
// DXT1/3/5 (BC1/2/3; decoded to A8R8G8B8 on the CPU where the GPU has no
// BC formats). Index buffers are 16 or 32 bits.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "render/vulkan/context.h"

namespace t3r::render::vk {

// D3DLOCK_*.
enum : uint32_t { kLockReadOnly = 0x10, kLockNoOverwrite = 0x1000, kLockDiscard = 0x2000 };
// D3DFORMAT values the resources take.
enum : uint32_t {
  kFormatA8R8G8B8 = 21,
  kFormatX8R8G8B8 = 22,
  kFormatIndex16 = 101,
  kFormatIndex32 = 102,
  kFormatDXT1 = 0x31545844,  // MAKEFOURCC('D','X','T','1')
  kFormatDXT3 = 0x33545844,
  kFormatDXT5 = 0x35545844,
};

struct ResourceStats {
  uint32_t renames = 0, uploads = 0, lateUploads = 0;
  uint64_t renameBytes = 0;  // copied by renames
};
extern ResourceStats resourceStats;

class BufferResource {
 public:
  // `indexFormat` is kFormatIndex16/32 for an index buffer, 0 otherwise.
  bool Create(Context* context, uint32_t size, uint32_t indexFormat = 0);
  void Destroy();
  ~BufferResource() { Destroy(); }

  // The bytes at `offset`; `size` 0 means to the end, as in D3D.
  void* Lock(uint32_t offset, uint32_t flags, uint32_t size = 0);
  void Unlock();

  const Buffer& buffer() const { return versions_[current_].buffer; }
  VkIndexType indexType() const { return index32_ ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16; }
  uint32_t size() const { return size_; }
  // The frame being recorded reads bytes [begin, end) of it.
  void Use(uint64_t serial, uint32_t begin, uint32_t end);
  size_t versions() const { return versions_.size(); }

 private:
  struct Version {
    Buffer buffer;
    uint64_t lastUse = 0;
    // Bytes [staleBegin, staleEnd) were written in other copies since this
    // one was current.
    uint32_t staleBegin = 0, staleEnd = 0;
    // What unfinished frames read: per frame, the bytes' bounds.
    struct Read {
      uint64_t serial;
      uint32_t begin, end;
    };
    std::vector<Read> reads;
  };
  // Whether an unfinished frame reads any of [begin, end) of the current copy.
  bool Busy(uint32_t begin, uint32_t end);
  bool Rename(bool keep);
  Context* ctx_ = nullptr;
  std::vector<Version> versions_;
  size_t current_ = 0;
  uint32_t size_ = 0;
  std::vector<uint8_t> shadow_;  // the contents, once locked twice
  uint32_t locks_ = 0;
  uint32_t lockBegin_ = 0, lockEnd_ = 0;  // written since Lock
  VkBufferUsageFlags usage_ = 0;
  bool index32_ = false;
};

class TextureResource {
 public:
  // `levels` 0 = the full chain. Six faces when `cube`.
  bool Create(Context* context, uint32_t format, uint32_t width, uint32_t height, uint32_t levels, bool cube);
  bool CreateRenderTarget(Context* context, uint32_t format, uint32_t width, uint32_t height);
  void Destroy();
  ~TextureResource() { Destroy(); }

  struct Rect {
    uint32_t left, top, right, bottom;
  };
  struct Locked {
    void* bits = nullptr;
    uint32_t pitch = 0;  // bytes per row (per row of 4x4 blocks for DXT)
  };
  // `rect` null = the whole level. Face 0 for 2D textures.
  bool Lock(uint32_t face, uint32_t level, const Rect* rect, uint32_t flags, Locked* out);
  void Unlock(uint32_t face, uint32_t level);

  VkImageView view() const { return image_.view; }
  VkImage image() const { return image_.image; }
  VkImageLayout layout() const {
    return renderTarget_ ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  bool renderTarget() const { return renderTarget_; }
  bool hasAlpha() const { return format_ != kFormatX8R8G8B8 && format_ != kFormatDXT1; }
  // A render target's framebuffer for `pass`, with `depth` (or none);
  // made once per depth choice and destroyed with the texture.
  VkFramebuffer Framebuffer(VkRenderPass pass, VkImageView depth);
  bool cube() const { return faces_ == 6; }
  uint32_t format() const { return format_; }
  uint32_t levels() const { return levels_; }
  uint32_t width(uint32_t level) const { return std::max(width_ >> level, 1u); }
  uint32_t height(uint32_t level) const { return std::max(height_ >> level, 1u); }
  void Use(uint64_t serial) { lastUse_ = serial; }

 private:
  struct Level {
    std::vector<uint8_t> bits;
    uint32_t pitch = 0, rows = 0;  // rows of texels, or of blocks
    uint32_t lockFlags = 0;
  };
  Level& At(uint32_t face, uint32_t level) { return shadow_[face * levels_ + level]; }
  bool Upload(uint32_t face, uint32_t level);

  Context* ctx_ = nullptr;
  Image image_;
  std::vector<Level> shadow_;
  uint32_t format_ = 0, width_ = 0, height_ = 0, levels_ = 0, faces_ = 1;
  uint32_t block_ = 0;  // bytes per 4x4 block; 0 = 4 bytes per texel
  bool decode_ = false;  // DXT decoded on the CPU
  bool renderTarget_ = false;
  VkFramebuffer framebuffers_[2] = {};  // without, with depth
  VkImageView framebufferDepth_ = VK_NULL_HANDLE;  // the depth view framebuffers_[1] has
  VkImageView attachment_ = VK_NULL_HANDLE;  // identity swizzle
  uint64_t lastUse_ = 0;
};

}  // namespace t3r::render::vk
