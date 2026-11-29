// A FLAC reader for playback (capture_audio): the receivers' own recordings,
// played on the box's speakers. Read only; nothing is ever written. Physical
// layer: sound as recorded, no demodulation and no modem work here.
//
// The format is RFC 9639 (Free Lossless Audio Codec). This reader takes what
// the station's recorders write: 16-bit samples, 1 or 2 channels, any block
// size, fixed or variable blocking, every subframe type (constant, verbatim,
// fixed, LPC) with wasted bits, both Rice codings and escaped partitions, and
// the three stereo decorrelations. Every frame's CRC-8 and CRC-16 are checked;
// a frame that fails is not played.
//
// It reads with pread, a piece at a time, never the whole file and never by
// mmap: a recording on a network store that goes away gives a read error, not
// a signal.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pna {
namespace flac {

struct Info {
    int rate = 0, channels = 0, bits = 0;
    uint64_t frames = 0;  // sample frames in the stream (STREAMINFO); 0: it does not say
    int min_block = 0, max_block = 0;
};

class Reader {
public:
    Reader() = default;
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Opens the file read only and reads its STREAMINFO (and SEEKTABLE, if
    // any). False with *why ("not playable: ...", or "can't be read now").
    bool open(const std::string& path, std::string* why);
    const Info& info() const { return info_; }

    // Up to `max_frames` sample frames from sample frame `first`, as 16-bit
    // little-endian PCM, channels interleaved, into *pcm. False with *why on a
    // read or decode error. Fewer frames than asked: the stream ended.
    bool read(uint64_t first, uint64_t max_frames, std::string* pcm, std::string* why);

    // Tests: find frames by searching, as for a file with no SEEKTABLE.
    void ignore_seektable() { seek_.clear(); }

private:
    struct Frame {
        uint64_t at = 0, next = 0;  // its byte offset, and the next frame's
        uint64_t first = 0;         // its first sample frame
        std::vector<int32_t> pcm;   // interleaved
        int block = 0;
    };
    struct SeekPoint {
        uint64_t sample = 0, offset = 0;
    };
    // The frame at byte `at` (decoded and CRC-checked), or false.
    bool frame_at(uint64_t at, Frame* f, bool* io_error);
    // A frame at or after byte `from`: the first offset holding a valid one.
    bool frame_after(uint64_t from, uint64_t limit, Frame* f, bool* io_error);
    // A byte offset of a frame that starts at or before sample `target`.
    bool locate(uint64_t target, uint64_t* at, bool* io_error);
    bool pread_all(uint64_t at, size_t n, std::string* out) const;

    int fd_ = -1;
    uint64_t size_ = 0, first_frame_ = 0;
    Info info_;
    std::vector<SeekPoint> seek_;
};

}  // namespace flac
}  // namespace pna
