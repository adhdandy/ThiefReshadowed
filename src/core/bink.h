// Bink 1 video and Bink audio decoding (portable): the game's movies and video
// textures, for hosts that cannot load the game's 32-bit binkw32.dll.
//
// A port of FFmpeg's Bink demuxer (libavformat/bink.c), video decoder
// (libavcodec/bink.c, binkdsp.c) and audio decoder (libavcodec/binkaudio.c,
// with the transforms of libavutil/tx), n7.1, LGPL 2.1 or later:
//   Copyright (c) 2008-2010 Peter Ross, Daniel Verkamp
//   Copyright (c) 2009 Konstantin Shishkov
//   Copyright (C) 2011 Peter Ross
// Versions 'c' to 'k' of Bink 1 are decoded (not the old 'b' or Bink 2).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <functional>
#include <string>
#include <vector>

namespace t3r::bink {

struct Info {
  uint32_t width = 0, height = 0, frames = 0;
  uint32_t fpsNum = 0, fpsDen = 0;  // frames per second = fpsNum / fpsDen
  uint32_t videoFlags = 0;
  char revision = 0;  // the fourth byte of the signature ('i' for "BIKi")
  // The first audio track, if any.
  uint32_t audioTracks = 0;
  uint32_t sampleRate = 0, channels = 0;
  bool audioDct = false;
};

// The container: header and frame index, and each frame's packets.
class File {
 public:
  File() = default;
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  ~File();

  bool Open(const char* path, std::string* error);
  // A file image in memory (copied): `size` bytes at most, as many as its
  // header says it has.
  bool OpenMemory(const uint8_t* data, size_t size, std::string* error);
  // A file read through `read` (offset, destination, size; false when short),
  // for files that are not plain paths (the Android host's packaged ones).
  bool OpenReader(std::function<bool(uint32_t, void*, size_t)> read, std::string* error);
  const Info& info() const { return info_; }
  bool keyframe(uint32_t index) const { return index < keyframes_.size() && keyframes_[index]; }
  // Frame `index` (0-based): the first audio track's packet (empty if none)
  // and the video packet.
  bool Read(uint32_t index, std::vector<uint8_t>* audio, std::vector<uint8_t>* video);

 private:
  bool Parse(std::string* error);
  bool ReadAt(uint32_t offset, void* dst, size_t size);

  std::FILE* file_ = nullptr;
  std::vector<uint8_t> memory_;  // OpenMemory's copy
  std::function<bool(uint32_t, void*, size_t)> reader_;  // OpenReader's
  Info info_;
  std::vector<uint32_t> offsets_;  // frames + 1
  std::vector<bool> keyframes_;
  std::vector<uint8_t> packet_;
};

// Decodes video packets in order into YUV 4:2:0 planes (plus alpha).
class Video {
 public:
  explicit Video(const Info& info);
  ~Video();
  // The next frame. Frame 0 of a file is a keyframe, so decoding can restart
  // there (to loop) without resetting.
  bool Decode(const uint8_t* data, size_t size);
  // The frame as 32-bit pixels, rows x columns of the picture from (0, 0):
  // bytes B, G, R, A (or R, G, B, A with rgba). Alpha is 255 without an
  // alpha plane.
  void Convert(uint8_t* dst, ptrdiff_t pitch, uint32_t rows, uint32_t columns, bool rgba) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Decodes the audio packets of one track into interleaved 16-bit samples.
class Audio {
 public:
  explicit Audio(const Info& info);
  ~Audio();
  bool Decode(const uint8_t* data, size_t size, std::vector<int16_t>* out);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace t3r::bink
