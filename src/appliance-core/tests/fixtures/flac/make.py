#!/usr/bin/env python3
"""Makes the FLAC test recordings for test_flac and test_capture_audio.

Two encoders, so the reader is not tested against itself: libsndfile (libFLAC,
the library gale-rx records through) by ctypes, and ffmpeg's own FLAC encoder.
The sound is made up: an integer signal, the same one tests/test_flac.cpp
computes (signal() there), so the test knows every sample without a copy.

    python3 -I make.py OUT_DIR     (needs libsndfile.so.1 and ffmpeg on PATH)
"""
import ctypes
import os
import struct
import subprocess
import sys


def signal(frames, channels):
    """Interleaved int16 samples: four kinds of block, 2048 frames each."""
    x = 1
    out = []
    for i in range(frames):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        noise = (x >> 16) % 201 - 100
        seg = (i // 2048) % 4
        tri = (i * 37) % 4000 - 2000
        if seg == 0:
            left = tri * 7 + noise          # smooth: fixed and LPC predictors
        elif seg == 1:
            left = 0                        # silence: CONSTANT subframes
        elif seg == 2:
            left = (tri * 5 + noise) * 2    # even only: wasted bits
        else:
            left = ((x >> 8) & 0xFFFF) - 32768  # full-scale noise: VERBATIM or escapes
        left = max(-32768, min(32767, left))
        out.append(left)
        if channels == 2:
            right = max(-32768, min(32767, (left >> 1) + noise * 3))
            out.append(right)
    return out


class SfInfo(ctypes.Structure):
    _fields_ = [("frames", ctypes.c_int64), ("samplerate", ctypes.c_int), ("channels", ctypes.c_int),
                ("format", ctypes.c_int), ("sections", ctypes.c_int), ("seekable", ctypes.c_int)]


def sndfile(path, rate, channels, frames):
    lib = ctypes.CDLL("libsndfile.so.1")
    lib.sf_open.restype = ctypes.c_void_p
    lib.sf_open.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(SfInfo)]
    lib.sf_writef_short.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_short), ctypes.c_int64]
    lib.sf_close.argtypes = [ctypes.c_void_p]
    info = SfInfo(0, rate, channels, 0x170000 | 0x0002, 0, 0)  # SF_FORMAT_FLAC | SF_FORMAT_PCM_16
    f = lib.sf_open(path.encode(), 0x20, ctypes.byref(info))  # SFM_WRITE
    if not f:
        raise SystemExit(f"sf_open failed for {path}")
    s = signal(frames, channels)
    buf = (ctypes.c_short * len(s))(*s)
    if lib.sf_writef_short(f, buf, frames) != frames:
        raise SystemExit("sf_writef_short wrote short")
    lib.sf_close(f)


def ffmpeg(path, rate, channels, frames, extra):
    raw = struct.pack(f"<{frames * channels}h", *signal(frames, channels))
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "s16le", "-ar", str(rate), "-ac", str(channels),
                    "-i", "-", "-map_metadata", "-1", "-fflags", "+bitexact", "-c:a", "flac", *extra, path],
                   input=raw, check=True)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    sndfile(os.path.join(out, "sndfile-mono-8k.flac"), 8000, 1, 12000)
    sndfile(os.path.join(out, "sndfile-stereo-48k.flac"), 48000, 2, 10000)
    ffmpeg(os.path.join(out, "ffmpeg-l0-mono-8k.flac"), 8000, 1, 12000, ["-compression_level", "0", "-frame_size", "2048"])
    ffmpeg(os.path.join(out, "ffmpeg-l12-stereo-8k.flac"), 8000, 2, 12000,
           ["-compression_level", "12", "-frame_size", "2048", "-ch_mode", "auto"])
    ffmpeg(os.path.join(out, "ffmpeg-ms-stereo-8k.flac"), 8000, 2, 12000,
           ["-compression_level", "5", "-frame_size", "1152", "-ch_mode", "mid_side"])
    ffmpeg(os.path.join(out, "ffmpeg-ls-stereo-8k.flac"), 8000, 2, 12000,
           ["-compression_level", "5", "-frame_size", "1152", "-ch_mode", "left_side"])
    ffmpeg(os.path.join(out, "ffmpeg-rs-stereo-8k.flac"), 8000, 2, 12000,
           ["-compression_level", "5", "-frame_size", "1152", "-ch_mode", "right_side"])


if __name__ == "__main__":
    main()
