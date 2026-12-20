// Direct3D 8 resources on Vulkan (see resources.h).
#include "render/vulkan/resources.h"

#include <cstring>

#include "core/dxt.h"

namespace t3r::render::vk {

ResourceStats resourceStats;

// --- Buffers ---
bool BufferResource::Create(Context* context, uint32_t size, uint32_t indexFormat) {
  ctx_ = context;
  size_ = size;
  index32_ = indexFormat == kFormatIndex32;
  usage_ = indexFormat ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
  versions_.resize(1);
  current_ = 0;
  if (!ctx_->CreateBuffer(size ? size : 4, usage_, true, &versions_[0].buffer)) return false;
  std::memset(versions_[0].buffer.mapped, 0, size);
  return true;
}

void BufferResource::Destroy() {
  if (!ctx_) return;
  for (Version& v : versions_) ctx_->Retire(&v.buffer);
  versions_.clear();
  shadow_.clear();
  ctx_ = nullptr;
}

bool BufferResource::Rename(bool keep) {
  const uint64_t done = ctx_->completedSerial();
  size_t pick = versions_.size();
  for (size_t i = 0; i < versions_.size(); ++i)
    if (i != current_ && versions_[i].lastUse <= done) {
      pick = i;
      break;
    }
  if (pick == versions_.size()) {
    Version v;
    if (!ctx_->CreateBuffer(size_ ? size_ : 4, usage_, true, &v.buffer)) return false;
    v.staleEnd = size_;
    versions_.push_back(v);
  }
  Version& to = versions_[pick];
  if (keep && to.staleBegin < to.staleEnd) {
    const uint8_t* from = shadow_.empty() ? static_cast<const uint8_t*>(versions_[current_].buffer.mapped)
                                          : shadow_.data();
    std::memcpy(static_cast<uint8_t*>(to.buffer.mapped) + to.staleBegin, from + to.staleBegin,
                to.staleEnd - to.staleBegin);
    resourceStats.renameBytes += to.staleEnd - to.staleBegin;
  }
  to.staleBegin = to.staleEnd = 0;
  to.reads.clear();
  current_ = pick;
  ++resourceStats.renames;
  return true;
}

void BufferResource::Use(uint64_t serial, uint32_t begin, uint32_t end) {
  Version& v = versions_[current_];
  v.lastUse = serial;
  end = std::min(end, size_);
  if (begin >= end) return;
  if (!v.reads.empty() && v.reads.back().serial == serial) {
    v.reads.back().begin = std::min(v.reads.back().begin, begin);
    v.reads.back().end = std::max(v.reads.back().end, end);
  } else {
    v.reads.push_back({serial, begin, end});
  }
}

bool BufferResource::Busy(uint32_t begin, uint32_t end) {
  Version& v = versions_[current_];
  const uint64_t done = ctx_->completedSerial();
  v.reads.erase(std::remove_if(v.reads.begin(), v.reads.end(), [&](const Version::Read& r) { return r.serial <= done; }),
                v.reads.end());
  for (const Version::Read& r : v.reads)
    if (r.begin < end && begin < r.end) return true;
  return false;
}

void* BufferResource::Lock(uint32_t offset, uint32_t flags, uint32_t size) {
  if (!ctx_ || offset > size_) return nullptr;
  const uint32_t end = size == 0 || size > size_ - offset ? size_ : offset + size;
  // Locked again: from now on the contents live in host memory too (reading
  // the mapped buffer is slow, uncached).
  if (++locks_ == 2 && shadow_.empty() && size_) {
    shadow_.resize(size_);
    std::memcpy(shadow_.data(), versions_[current_].buffer.mapped, size_);
  }
  // A new copy when an unfinished frame reads these bytes, NOOVERWRITE
  // included: the game locks with it over bytes its queued draws still read
  // (about one lock in four frames, panning), and written in place those
  // draws took the new indices (VULKAN_BACKEND.md, "Buffer locks").
  const bool inPlace = (flags & kLockReadOnly) || !Busy(offset, end);
  if (!inPlace && !Rename((flags & kLockDiscard) == 0)) return nullptr;
  if (!(flags & kLockReadOnly) && offset < end) {
    // The other copies are now stale here.
    for (size_t i = 0; i < versions_.size(); ++i) {
      if (i == current_) continue;
      Version& v = versions_[i];
      if (v.staleBegin >= v.staleEnd) {
        v.staleBegin = offset;
        v.staleEnd = end;
      } else {
        v.staleBegin = std::min(v.staleBegin, offset);
        v.staleEnd = std::max(v.staleEnd, end);
      }
    }
    // What Unlock copies from the host copy.
    if (lockBegin_ >= lockEnd_) {
      lockBegin_ = offset;
      lockEnd_ = end;
    } else {
      lockBegin_ = std::min(lockBegin_, offset);
      lockEnd_ = std::max(lockEnd_, end);
    }
  }
  return (shadow_.empty() ? static_cast<uint8_t*>(buffer().mapped) : shadow_.data()) + offset;
}

void BufferResource::Unlock() {
  if (!shadow_.empty() && lockBegin_ < lockEnd_)
    std::memcpy(static_cast<uint8_t*>(buffer().mapped) + lockBegin_, shadow_.data() + lockBegin_, lockEnd_ - lockBegin_);
  lockBegin_ = lockEnd_ = 0;
}

// --- Textures ---
bool TextureResource::Create(Context* context, uint32_t format, uint32_t width, uint32_t height, uint32_t levels,
                             bool cube) {
  ctx_ = context;
  format_ = format;
  width_ = width;
  height_ = height;
  faces_ = cube ? 6 : 1;
  uint32_t full = 1;
  while ((width >> full) || (height >> full)) ++full;
  levels_ = levels == 0 || levels > full ? full : levels;

  VkFormat vkFormat = VK_FORMAT_B8G8R8A8_UNORM;
  VkComponentMapping swizzle{};
  switch (format) {
    case kFormatA8R8G8B8: break;
    case kFormatX8R8G8B8: swizzle.a = VK_COMPONENT_SWIZZLE_ONE; break;
    case kFormatDXT1: block_ = 8; vkFormat = VK_FORMAT_BC1_RGBA_UNORM_BLOCK; break;
    case kFormatDXT3: block_ = 16; vkFormat = VK_FORMAT_BC2_UNORM_BLOCK; break;
    case kFormatDXT5: block_ = 16; vkFormat = VK_FORMAT_BC3_UNORM_BLOCK; break;
    default: return false;
  }
  decode_ = block_ && !ctx_->features().textureCompressionBC;
  if (decode_) vkFormat = VK_FORMAT_B8G8R8A8_UNORM;

  shadow_.resize(faces_ * levels_);
  for (uint32_t f = 0; f < faces_; ++f)
    for (uint32_t l = 0; l < levels_; ++l) {
      Level& lv = At(f, l);
      if (block_) {
        lv.pitch = (this->width(l) + 3) / 4 * block_;
        lv.rows = (this->height(l) + 3) / 4;
      } else {
        lv.pitch = this->width(l) * 4;
        lv.rows = this->height(l);
      }
      lv.bits.assign(static_cast<size_t>(lv.pitch) * lv.rows, 0);
    }

  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = vkFormat;
  ii.extent = {width, height, 1};
  ii.mipLevels = levels_;
  ii.arrayLayers = faces_;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (!ctx_->CreateImage(ii, VK_IMAGE_ASPECT_COLOR_BIT, cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D,
                         &image_, swizzle))
    return false;

  // Ready to sample (the contents are the game's to fill).
  VkCommandBuffer cmd = ctx_->UploadCommands();
  if (!cmd) return false;
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image_.image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels_, 0, faces_};
  b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &b);
  return true;
}

bool TextureResource::CreateRenderTarget(Context* context, uint32_t format, uint32_t width, uint32_t height) {
  if (format != kFormatA8R8G8B8 && format != kFormatX8R8G8B8) return false;
  ctx_ = context;
  format_ = format;
  width_ = width;
  height_ = height;
  levels_ = 1;
  faces_ = 1;
  renderTarget_ = true;
  VkComponentMapping swizzle{};
  if (format == kFormatX8R8G8B8) swizzle.a = VK_COMPONENT_SWIZZLE_ONE;
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = VK_FORMAT_B8G8R8A8_UNORM;
  ii.extent = {width, height, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  // Attachments need the identity swizzle: the view for sampling has its
  // own (X8's alpha), the framebuffer gets a plain one.
  if (!ctx_->CreateImage(ii, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, &image_, swizzle)) return false;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = image_.image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = ii.format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vkCreateImageView(ctx_->device(), &vi, nullptr, &attachment_) != VK_SUCCESS) return false;

  VkCommandBuffer cmd = ctx_->UploadCommands();
  if (!cmd) return false;
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image_.image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &b);
  const VkClearColorValue black{};
  vkCmdClearColorImage(cmd, image_.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &b.subresourceRange);
  b.oldLayout = b.newLayout;
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                       nullptr, 0, nullptr, 1, &b);
  return true;
}

VkFramebuffer TextureResource::Framebuffer(VkRenderPass pass, VkImageView depth) {
  VkFramebuffer& fb = framebuffers_[depth ? 1 : 0];
  if (fb && depth && depth != framebufferDepth_) {  // the depth buffer was replaced (Reset)
    const VkFramebuffer old = fb;
    ctx_->Retire([=](VkDevice dev) { vkDestroyFramebuffer(dev, old, nullptr); });
    fb = VK_NULL_HANDLE;
  }
  if (fb) return fb;
  if (depth) framebufferDepth_ = depth;
  const VkImageView views[2] = {attachment_, depth};
  VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  fi.renderPass = pass;
  fi.attachmentCount = depth ? 2 : 1;
  fi.pAttachments = views;
  fi.width = width_;
  fi.height = height_;
  fi.layers = 1;
  vkCreateFramebuffer(ctx_->device(), &fi, nullptr, &fb);
  return fb;
}

void TextureResource::Destroy() {
  if (!ctx_) return;
  const VkFramebuffer fb0 = framebuffers_[0], fb1 = framebuffers_[1];
  const VkImageView attachment = attachment_;
  if (fb0 || fb1 || attachment)
    ctx_->Retire([=](VkDevice dev) {
      if (fb0) vkDestroyFramebuffer(dev, fb0, nullptr);
      if (fb1) vkDestroyFramebuffer(dev, fb1, nullptr);
      if (attachment) vkDestroyImageView(dev, attachment, nullptr);
    });
  framebuffers_[0] = framebuffers_[1] = VK_NULL_HANDLE;
  attachment_ = VK_NULL_HANDLE;
  ctx_->Retire(&image_);
  shadow_.clear();
  ctx_ = nullptr;
}

bool TextureResource::Lock(uint32_t face, uint32_t level, const Rect* rect, uint32_t flags, Locked* out) {
  if (!ctx_ || renderTarget_ || face >= faces_ || level >= levels_) return false;
  Level& lv = At(face, level);
  size_t offset = 0;
  if (rect) {
    offset = block_ ? static_cast<size_t>(rect->top / 4) * lv.pitch + (rect->left / 4) * block_
                    : static_cast<size_t>(rect->top) * lv.pitch + rect->left * 4;
  }
  lv.lockFlags = flags;
  out->bits = lv.bits.data() + offset;
  out->pitch = lv.pitch;
  return true;
}

void TextureResource::Unlock(uint32_t face, uint32_t level) {
  if (!ctx_ || renderTarget_ || face >= faces_ || level >= levels_) return;
  if (!(At(face, level).lockFlags & kLockReadOnly)) Upload(face, level);
}

bool TextureResource::Upload(uint32_t face, uint32_t level) {
  const Level& lv = At(face, level);
  const uint32_t w = width(level), h = height(level);
  const VkDeviceSize bytes = decode_ ? VkDeviceSize{w} * h * 4 : lv.bits.size();
  Context::Staging st;
  if (!ctx_->Stage(bytes, &st)) return false;
  if (decode_) {
    dxt::Decompress(lv.bits.data(), static_cast<int>(lv.pitch), format_, w, h, true, static_cast<uint8_t*>(st.data),
                    static_cast<int>(w * 4));
  } else {
    std::memcpy(st.data, lv.bits.data(), lv.bits.size());
  }
  VkCommandBuffer cmd = ctx_->UploadCommands();
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image_.image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, face, 1};
  b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b.srcAccessMask = 0;  // earlier frames' reads: an execution dependency is enough
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &b);
  VkBufferImageCopy copy{};
  copy.bufferOffset = st.offset;
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, face, 1};
  copy.imageExtent = {w, h, 1};
  vkCmdCopyBufferToImage(cmd, st.buffer, image_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &b);
  ++resourceStats.uploads;
  if (lastUse_ == ctx_->recordingSerial()) ++resourceStats.lateUploads;
  return true;
}

}  // namespace t3r::render::vk
