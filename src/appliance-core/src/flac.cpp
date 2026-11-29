// FLAC reading for playback: see flac.h. RFC 9639 section numbers in comments.
#include "flac.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>

namespace pna {
namespace flac {

namespace {

constexpr size_t kWindow = 64 * 1024;          // first read of a frame
constexpr size_t kMaxFrameBytes = 16u << 20;   // a frame larger than this is not played
constexpr uint64_t kScanBytes = 4u << 20;      // how far a search for the next frame looks
constexpr uint64_t kLinearBytes = 256 * 1024;  // a search narrows to this, then reads on
const char* const kNotPlayable = "not playable: the core plays 16-bit FLAC, 1 or 2 channels, 1000 to 192000 Hz";

std::array<uint8_t, 256> crc8_table() {
    std::array<uint8_t, 256> t{};
    for (int i = 0; i < 256; ++i) {
        uint8_t c = static_cast<uint8_t>(i);
        for (int k = 0; k < 8; ++k) c = static_cast<uint8_t>((c & 0x80) ? (c << 1) ^ 0x07 : c << 1);
        t[static_cast<size_t>(i)] = c;
    }
    return t;
}
std::array<uint16_t, 256> crc16_table() {
    std::array<uint16_t, 256> t{};
    for (int i = 0; i < 256; ++i) {
        uint16_t c = static_cast<uint16_t>(i << 8);
        for (int k = 0; k < 8; ++k) c = static_cast<uint16_t>((c & 0x8000) ? (c << 1) ^ 0x8005 : c << 1);
        t[static_cast<size_t>(i)] = c;
    }
    return t;
}
uint8_t crc8(const unsigned char* p, size_t n) {
    static const auto t = crc8_table();
    uint8_t c = 0;
    for (size_t i = 0; i < n; ++i) c = t[c ^ p[i]];
    return c;
}
uint16_t crc16(const unsigned char* p, size_t n) {
    static const auto t = crc16_table();
    uint16_t c = 0;
    for (size_t i = 0; i < n; ++i) c = static_cast<uint16_t>((c << 8) ^ t[((c >> 8) ^ p[i]) & 0xff]);
    return c;
}

// Big-endian bits from a buffer. Reading past its end sets `over` and gives 0.
struct Bits {
    const unsigned char* p;
    size_t n;  // bytes
    size_t pos = 0;  // bits
    bool over = false;
    Bits(const unsigned char* d, size_t len) : p(d), n(len) {}
    uint64_t get(int k) {
        uint64_t v = 0;
        while (k > 0) {
            if (pos >= n * 8) {
                over = true;
                return 0;
            }
            const int off = static_cast<int>(pos & 7), avail = 8 - off, take = std::min(avail, k);
            const uint64_t b = (p[pos >> 3] >> (avail - take)) & ((1u << take) - 1);
            v = (v << take) | b;
            pos += static_cast<size_t>(take);
            k -= take;
        }
        return v;
    }
    int64_t sget(int k) {
        if (k == 0) return 0;
        uint64_t v = get(k);
        if (v >> (k - 1) & 1) return static_cast<int64_t>(v) - (static_cast<int64_t>(1) << k);
        return static_cast<int64_t>(v);
    }
    // Zeros before the next one bit.
    uint64_t unary() {
        uint64_t z = 0;
        for (;;) {
            if (pos >= n * 8) {
                over = true;
                return 0;
            }
            if ((pos & 7) == 0 && p[pos >> 3] == 0) {
                z += 8;
                pos += 8;
                continue;
            }
            if (p[pos >> 3] >> (7 - (pos & 7)) & 1) {
                ++pos;
                return z;
            }
            ++z;
            ++pos;
        }
    }
    void align() { pos = (pos + 7) & ~static_cast<size_t>(7); }
};

enum class Got { ok, bad, short_buffer };

struct Header {
    bool variable = false;
    int block = 0, rate = 0, assign = 0, bits = 0, channels = 0;
    uint64_t number = 0;
};

// 9.1: the frame header, CRC-8 checked, and consistent with the stream's.
Got header(Bits& b, const Info& si, Header* h) {
    if (b.get(14) != 0x3FFE || b.get(1) != 0) return b.over ? Got::short_buffer : Got::bad;
    h->variable = b.get(1) != 0;
    const int bs = static_cast<int>(b.get(4)), sr = static_cast<int>(b.get(4));
    h->assign = static_cast<int>(b.get(4));
    const int ss = static_cast<int>(b.get(3));
    if (b.get(1) != 0 || bs == 0 || sr == 15 || h->assign > 10 || ss == 3) return b.over ? Got::short_buffer : Got::bad;
    // 9.1.5: the coded number, UTF-8 style.
    uint64_t x = b.get(8);
    if (!(x & 0x80)) {
        h->number = x;
    } else {
        int ones = 0;
        while (ones < 8 && (x >> (7 - ones) & 1)) ++ones;
        if (ones < 2 || ones > (h->variable ? 7 : 6)) return Got::bad;
        uint64_t v = x & (0x7Fu >> ones);
        for (int i = 1; i < ones; ++i) {
            uint64_t y = b.get(8);
            if ((y & 0xC0) != 0x80) return b.over ? Got::short_buffer : Got::bad;
            v = v << 6 | (y & 0x3F);
        }
        h->number = v;
    }
    if (bs == 1) h->block = 192;
    else if (bs <= 5) h->block = 576 << (bs - 2);
    else if (bs == 6) h->block = static_cast<int>(b.get(8)) + 1;
    else if (bs == 7) h->block = static_cast<int>(b.get(16)) + 1;
    else h->block = 256 << (bs - 8);
    static const int kRates[] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
    if (sr == 0) h->rate = si.rate;
    else if (sr <= 11) h->rate = kRates[sr];
    else if (sr == 12) h->rate = static_cast<int>(b.get(8)) * 1000;
    else if (sr == 13) h->rate = static_cast<int>(b.get(16));
    else h->rate = static_cast<int>(b.get(16)) * 10;
    static const int kBits[] = {0, 8, 12, 0, 16, 20, 24, 32};
    h->bits = ss == 0 ? si.bits : kBits[ss];
    h->channels = h->assign <= 7 ? h->assign + 1 : 2;
    if (b.over) return Got::short_buffer;
    const size_t end = b.pos / 8;
    const uint64_t crc = b.get(8);
    if (b.over) return Got::short_buffer;
    if (crc8(b.p, end) != crc) return Got::bad;
    if (h->rate != si.rate || h->bits != si.bits || h->channels != si.channels) return Got::bad;
    if (h->block < 1 || (si.max_block > 0 && h->block > si.max_block)) return Got::bad;
    return Got::ok;
}

// 9.2.7: a residual of `block - order` values into s[order..].
Got residual(Bits& b, int block, int order, int64_t* s) {
    const uint64_t method = b.get(2);
    if (method > 1) return b.over ? Got::short_buffer : Got::bad;
    const int pbits = method ? 5 : 4;
    const uint64_t esc = method ? 31 : 15;
    const int po = static_cast<int>(b.get(4));
    const int parts = 1 << po;
    if ((block & (parts - 1)) != 0 || (block >> po) < order) return b.over ? Got::short_buffer : Got::bad;
    int i = order;
    for (int part = 0; part < parts; ++part) {
        const int n = (block >> po) - (part == 0 ? order : 0);
        const uint64_t param = b.get(pbits);
        if (b.over) return Got::short_buffer;
        if (param == esc) {
            const int rb = static_cast<int>(b.get(5));
            for (int k = 0; k < n; ++k) s[i++] = b.sget(rb);
        } else {
            const int k_ = static_cast<int>(param);
            for (int k = 0; k < n; ++k) {
                // A long quotient is legal; running off the buffer is caught by `over`.
                const uint64_t q = b.unary();
                const uint64_t u = q << k_ | b.get(k_);
                s[i++] = static_cast<int64_t>(u >> 1) ^ -static_cast<int64_t>(u & 1);
            }
        }
        if (b.over) return Got::short_buffer;
    }
    return Got::ok;
}

// 9.2: one subframe of `block` samples at `bps` bits.
Got subframe(Bits& b, int block, int bps, int64_t* s) {
    if (b.get(1) != 0) return b.over ? Got::short_buffer : Got::bad;
    const int type = static_cast<int>(b.get(6));
    int wasted = 0;
    if (b.get(1)) wasted = static_cast<int>(b.unary()) + 1;
    if (b.over) return Got::short_buffer;
    bps -= wasted;
    if (bps <= 0 || bps > 33) return Got::bad;
    if (type == 0) {
        const int64_t v = b.sget(bps);
        std::fill(s, s + block, v);
    } else if (type == 1) {
        for (int i = 0; i < block; ++i) s[i] = b.sget(bps);
    } else if (type >= 8 && type <= 12) {
        const int order = type - 8;
        if (order > block) return Got::bad;
        for (int i = 0; i < order; ++i) s[i] = b.sget(bps);
        Got g = residual(b, block, order, s);
        if (g != Got::ok) return g;
        for (int i = order; i < block; ++i) {
            int64_t p = 0;
            switch (order) {
                case 1: p = s[i - 1]; break;
                case 2: p = 2 * s[i - 1] - s[i - 2]; break;
                case 3: p = 3 * s[i - 1] - 3 * s[i - 2] + s[i - 3]; break;
                case 4: p = 4 * s[i - 1] - 6 * s[i - 2] + 4 * s[i - 3] - s[i - 4]; break;
                default: break;
            }
            s[i] += p;
        }
    } else if (type >= 32) {
        const int order = type - 31;
        if (order > block) return Got::bad;
        for (int i = 0; i < order; ++i) s[i] = b.sget(bps);
        const int prec = static_cast<int>(b.get(4)) + 1;
        if (prec == 16) return b.over ? Got::short_buffer : Got::bad;
        const int64_t shift = b.sget(5);
        if (shift < 0) return b.over ? Got::short_buffer : Got::bad;
        int64_t coef[32];
        for (int j = 0; j < order; ++j) coef[j] = b.sget(prec);
        if (b.over) return Got::short_buffer;
        Got g = residual(b, block, order, s);
        if (g != Got::ok) return g;
        for (int i = order; i < block; ++i) {
            int64_t sum = 0;
            for (int j = 0; j < order; ++j) sum += coef[j] * s[i - 1 - j];
            s[i] += sum >> shift;
        }
    } else {
        return Got::bad;
    }
    if (b.over) return Got::short_buffer;
    if (wasted)
        for (int i = 0; i < block; ++i) s[i] = static_cast<int64_t>(static_cast<uint64_t>(s[i]) << wasted);
    return Got::ok;
}

// A whole frame from the start of the buffer: its samples, interleaved, and its length in bytes.
Got decode(const unsigned char* p, size_t n, const Info& si, Header* h, std::vector<int32_t>* out, size_t* used) {
    Bits b(p, n);
    Got g = header(b, si, h);
    if (g != Got::ok) return g;
    const int block = h->block, ch = h->channels;
    std::vector<int64_t> s(static_cast<size_t>(block) * static_cast<size_t>(ch));
    for (int c = 0; c < ch; ++c) {
        int bps = h->bits;
        if ((h->assign == 8 && c == 1) || (h->assign == 9 && c == 0) || (h->assign == 10 && c == 1)) ++bps;
        g = subframe(b, block, bps, s.data() + static_cast<size_t>(c) * static_cast<size_t>(block));
        if (g != Got::ok) return g;
    }
    b.align();
    const size_t end = b.pos / 8;
    const uint64_t crc = b.get(16);
    if (b.over) return Got::short_buffer;
    if (crc16(p, end) != crc) return Got::bad;
    *used = end + 2;
    // 4.2: undo the stereo decorrelation.
    int64_t* a = s.data();
    int64_t* c2 = ch == 2 ? s.data() + block : nullptr;
    if (h->assign == 8) {  // left, side
        for (int i = 0; i < block; ++i) c2[i] = a[i] - c2[i];
    } else if (h->assign == 9) {  // side, right
        for (int i = 0; i < block; ++i) a[i] += c2[i];
    } else if (h->assign == 10) {  // mid, side
        for (int i = 0; i < block; ++i) {
            const int64_t side = c2[i], mid = static_cast<int64_t>(static_cast<uint64_t>(a[i]) << 1) | (side & 1);
            a[i] = (mid + side) >> 1;
            c2[i] = (mid - side) >> 1;
        }
    }
    out->resize(s.size());
    for (int i = 0; i < block; ++i)
        for (int c = 0; c < ch; ++c) {
            const int64_t v = s[static_cast<size_t>(c) * static_cast<size_t>(block) + static_cast<size_t>(i)];
            (*out)[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] =
                static_cast<int32_t>(std::max<int64_t>(-32768, std::min<int64_t>(32767, v)));
        }
    return Got::ok;
}

uint64_t be(const unsigned char* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v = v << 8 | p[i];
    return v;
}

}  // namespace

Reader::~Reader() {
    if (fd_ >= 0) ::close(fd_);
}

bool Reader::pread_all(uint64_t at, size_t n, std::string* out) const {
    out->resize(n);
    size_t got = 0;
    while (got < n) {
        ssize_t r = ::pread(fd_, out->data() + got, n - got, static_cast<off_t>(at + got));
        if (r < 0) {
            if (errno == EINTR) continue;
            out->clear();
            return false;
        }
        if (r == 0) break;
        got += static_cast<size_t>(r);
    }
    out->resize(got);
    return true;
}

bool Reader::open(const std::string& path, std::string* why) {
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st {};
    if (fd_ < 0 || ::fstat(fd_, &st) != 0) {
        *why = "that recording can't be read now";
        return false;
    }
    size_ = static_cast<uint64_t>(st.st_size);
    std::string b;
    if (!pread_all(0, 4, &b)) {
        *why = "that recording can't be read now";
        return false;
    }
    if (b != "fLaC") {
        *why = "not playable: not a FLAC file";
        return false;
    }
    uint64_t at = 4;
    bool streaminfo = false, last = false;
    while (!last) {
        if (!pread_all(at, 4, &b)) {
            *why = "that recording can't be read now";
            return false;
        }
        if (b.size() < 4) {
            *why = "not playable: the FLAC file ends in its metadata";
            return false;
        }
        const auto* h = reinterpret_cast<const unsigned char*>(b.data());
        last = h[0] & 0x80;
        const int type = h[0] & 0x7F;
        const uint64_t len = be(h + 1, 3);
        at += 4;
        if (type == 127 || at + len > size_) {
            *why = "not playable: the FLAC file's metadata is not valid";
            return false;
        }
        if (type == 0 || type == 3) {
            std::string m;
            if (len > kMaxFrameBytes || !pread_all(at, static_cast<size_t>(len), &m) || m.size() != len) {
                *why = "that recording can't be read now";
                return false;
            }
            const auto* d = reinterpret_cast<const unsigned char*>(m.data());
            if (type == 0) {
                if (len < 34) {
                    *why = "not playable: the FLAC file's metadata is not valid";
                    return false;
                }
                info_.min_block = static_cast<int>(be(d, 2));
                info_.max_block = static_cast<int>(be(d + 2, 2));
                const uint64_t x = be(d + 10, 8);  // rate 20, channels-1 3, bits-1 5, frames 36
                info_.rate = static_cast<int>(x >> 44);
                info_.channels = static_cast<int>((x >> 41) & 7) + 1;
                info_.bits = static_cast<int>((x >> 36) & 31) + 1;
                info_.frames = x & ((static_cast<uint64_t>(1) << 36) - 1);
                streaminfo = true;
            } else {
                for (uint64_t i = 0; i + 18 <= len; i += 18) {
                    const uint64_t smp = be(d + i, 8), off = be(d + i + 8, 8);
                    if (smp == ~static_cast<uint64_t>(0)) continue;  // a placeholder
                    seek_.push_back({smp, off});
                }
                std::sort(seek_.begin(), seek_.end(), [](const SeekPoint& a, const SeekPoint& c) { return a.sample < c.sample; });
            }
        }
        at += len;
    }
    first_frame_ = at;
    if (!streaminfo) {
        *why = "not playable: the FLAC file has no STREAMINFO";
        return false;
    }
    if (info_.bits != 16 || info_.channels < 1 || info_.channels > 2 || info_.rate < 1000 || info_.rate > 192000) {
        *why = kNotPlayable;
        return false;
    }
    return true;
}

bool Reader::frame_at(uint64_t at, Frame* f, bool* io_error) {
    size_t want = kWindow;
    for (;;) {
        if (at >= size_) return false;
        const uint64_t left = size_ - at;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(left, want));
        std::string buf;
        if (!pread_all(at, n, &buf)) {
            *io_error = true;
            return false;
        }
        Header h;
        size_t used = 0;
        Got g = decode(reinterpret_cast<const unsigned char*>(buf.data()), buf.size(), info_, &h, &f->pcm, &used);
        if (g == Got::ok) {
            f->at = at;
            f->next = at + used;
            f->block = h.block;
            const uint64_t nominal = info_.max_block > 0 ? static_cast<uint64_t>(info_.max_block) : static_cast<uint64_t>(h.block);
            f->first = h.variable ? h.number : h.number * nominal;
            return true;
        }
        if (g == Got::bad || buf.size() < n || n == left || want >= kMaxFrameBytes) return false;
        want *= 2;
    }
}

bool Reader::frame_after(uint64_t from, uint64_t limit, Frame* f, bool* io_error) {
    limit = std::min(limit, std::min(size_, from + kScanBytes));
    uint64_t at = from;
    while (at + 1 < limit) {
        std::string buf;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(kWindow, limit - at));
        if (!pread_all(at, n, &buf)) {
            *io_error = true;
            return false;
        }
        if (buf.size() < 2) return false;
        for (size_t i = 0; i + 1 < buf.size(); ++i) {
            const auto b0 = static_cast<unsigned char>(buf[i]), b1 = static_cast<unsigned char>(buf[i + 1]);
            if (b0 != 0xFF || (b1 & 0xFE) != 0xF8) continue;
            if (frame_at(at + i, f, io_error)) return true;
            if (*io_error) return false;
        }
        at += buf.size() - 1;
    }
    return false;
}

bool Reader::locate(uint64_t target, uint64_t* at, bool* io_error) {
    *at = first_frame_;
    if (target == 0) return true;
    if (!seek_.empty()) {
        auto it = std::upper_bound(seek_.begin(), seek_.end(), target,
                                   [](uint64_t t, const SeekPoint& p) { return t < p.sample; });
        if (it != seek_.begin()) {
            --it;
            Frame f;
            if (frame_at(first_frame_ + it->offset, &f, io_error) && f.first <= target) {
                *at = f.at;
                return true;
            }
            if (*io_error) return false;
        }
    }
    // No usable seek point: narrow by bisection on the bytes, each probe the
    // first valid frame after its offset.
    uint64_t lo = first_frame_, hi = size_;
    for (int i = 0; i < 64 && hi - lo > kLinearBytes; ++i) {
        const uint64_t mid = lo + (hi - lo) / 2;
        Frame f;
        if (!frame_after(mid, hi, &f, io_error)) {
            if (*io_error) return false;
            hi = mid;
            continue;
        }
        if (f.first <= target) lo = f.at;
        else hi = mid;
    }
    *at = lo;
    return true;
}

bool Reader::read(uint64_t first, uint64_t max_frames, std::string* pcm, std::string* why) {
    pcm->clear();
    if (max_frames == 0 || (info_.frames && first >= info_.frames)) return true;
    bool io = false;
    uint64_t at = 0;
    if (!locate(first, &at, &io)) {
        *why = "that recording can't be read now";
        return false;
    }
    const size_t ch = static_cast<size_t>(info_.channels);
    uint64_t have = 0;
    Frame f;
    while (have < max_frames && at < size_) {
        if (!frame_at(at, &f, &io)) {
            if (io) {
                *why = "that recording can't be read now";
                return false;
            }
            // A frame that does not decode: the rest is not played (a file cut short ends here).
            if (have == 0 && pcm->empty() && at == first_frame_ && first == 0) {
                *why = "not playable: the FLAC file's first frame does not decode";
                return false;
            }
            break;
        }
        at = f.next;
        const uint64_t end = f.first + static_cast<uint64_t>(f.block);
        if (end <= first + have) continue;
        const uint64_t from = std::max(f.first, first + have);
        const uint64_t take = std::min<uint64_t>(end - from, max_frames - have);
        const size_t i0 = static_cast<size_t>(from - f.first) * ch;
        for (size_t i = 0; i < static_cast<size_t>(take) * ch; ++i) {
            const int32_t v = f.pcm[i0 + i];
            pcm->push_back(static_cast<char>(v & 0xff));
            pcm->push_back(static_cast<char>((v >> 8) & 0xff));
        }
        have += take;
    }
    return true;
}

}  // namespace flac
}  // namespace pna
