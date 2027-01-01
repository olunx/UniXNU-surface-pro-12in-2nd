#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Writes package/video/VideoSamples.h: short streams of real sizes for level 5 of the video unit (kern.surface_video=5).

Everything is made here: the pictures (coloured squares, and a chequered one that moves), the streams (ffmpeg with libx264, libx265,
libvpx-vp9 and libaom-av1), and what has to come out of them, as SHA-256 of each picture decoded by ffmpeg's own software decoders.
The output depends on the encoders' versions, so the header is kept in the repository and carries what it was made with.

    python3 tools/gen-surface-video-samples.py            writes the header
    python3 tools/gen-surface-video-samples.py --check    decodes the streams that are in the header and compares the sums
    ... --check --pictures DIRECTORY                      and keeps the pictures there (0.raw and so on), for tests/surface-video.sh
"""
import argparse, hashlib, random, re, struct, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / 'package/video/VideoSamples.h'
FRAMES = 4
X264 = 'keyint=60:bframes=0:ref=2:scenecut=0:repeat-headers=1:annexb=1:info=0:sliced-threads=0:threads=1'
X265 = 'keyint=60:bframes=0:ref=2:scenecut=0:repeat-headers=1:annexb=1:info=0:hrd=0:aud=0:frame-threads=1:pools=1:wpp=0:log-level=error:level-idc=%s:high-tier=0'
# name, codec (VideoCaps' number), coded and shown size, bits, profile and level as the firmware counts them (V4L2's), pictures kept
# for reference, ffmpeg's words, the container each access unit is taken out of
CASES = [
    ('H.264 1920x1080', 1, (1920, 1088), (1920, 1080), 8, 4, 11, 2, ['-c:v', 'libx264', '-profile:v', 'high', '-level', '4.0', '-crf', '38', '-x264-params', X264], 'h264'),
    ('H.265 1920x1080', 2, (1920, 1088), (1920, 1080), 8, 0, 5, 2, ['-c:v', 'libx265', '-crf', '38', '-x265-params', X265 % '4.0'], 'hevc'),
    ('VP9 1920x1080', 3, (1920, 1088), (1920, 1080), 8, 0, 6, 0, ['-c:v', 'libvpx-vp9', '-crf', '50', '-b:v', '0', '-lag-in-frames', '0', '-auto-alt-ref', '0', '-g', '60', '-threads', '1', '-level', '4'], 'ivf'),
    ('AV1 1920x1080', 4, (1920, 1088), (1920, 1080), 8, 0, 8, 0, ['-c:v', 'libaom-av1', '-crf', '50', '-b:v', '0', '-lag-in-frames', '0', '-usage', 'realtime', '-cpu-used', '8', '-g', '60', '-threads', '1'], 'ivf'),
    ('H.264 3840x2160', 1, (3840, 2160), (3840, 2160), 8, 4, 15, 2, ['-c:v', 'libx264', '-profile:v', 'high', '-level', '5.1', '-crf', '38', '-x264-params', X264], 'h264'),
    ('H.265 3840x2160, 10 bits', 2, (3840, 2176), (3840, 2160), 10, 2, 8, 2, ['-c:v', 'libx265', '-crf', '38', '-x265-params', X265 % '5.1'], 'hevc'),
]


def pictures(width, height):
    """Planar 4:2:0, 8 bits: squares of about 1/4 of the height, one of chequers on them that moves by 10 and 6 points a picture."""
    rng = random.Random(20270101)
    side = height // 4 & ~63
    colours = [[(rng.randrange(40, 220), rng.randrange(70, 186), rng.randrange(70, 186)) for _ in range(width // side + 1)] for _ in range(height // side + 1)]
    out = b''
    for n in range(FRAMES):
        planes = [[], [], []]
        x0, y0, size = width // 4 + 10 * n, height // 4 + 6 * n, side
        for p in range(3):
            s = 2 if p else 1
            for y in range(height // s):
                line = b''.join(bytes([c[p]]) * (side // s) for c in colours[y * s // side])[:width // s]
                if y0 <= y * s < y0 + size:
                    a, b = ((200, 40), (100, 160), (160, 100))[p]
                    t = side // 4
                    v = ((y * s - y0) // t) & 1
                    inside = b''.join(bytes([b if (k & 1) ^ v else a]) * (t // s) for k in range(size // t))
                    line = line[:x0 // s] + inside + line[x0 // s + len(inside):]
                planes[p].append(line)
        out += b''.join(b''.join(p) for p in planes)
    return out


def ffmpeg(*words, data=None):
    return subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', *words], input=data, stdout=subprocess.PIPE, check=True).stdout


def nals(stream):
    at = [m.start() for m in re.finditer(b'\0\0\1', stream)]
    starts = [a - 1 if a and not stream[a - 1] else a for a in at]
    return [stream[a:b] for a, b in zip(starts, starts[1:] + [len(stream)])]


def units(stream, kind):
    """One access unit a picture. H.264 and H.265: start codes kept, no SEI. VP9, AV1: as in the IVF file, AV1 without the delimiter."""
    if kind == 'ivf':
        at, out = struct.unpack_from('<H', stream, 6)[0], []
        while at < len(stream):
            size = struct.unpack_from('<I', stream, at)[0]
            unit = stream[at + 12:at + 12 + size]
            out.append(unit[2:] if stream[8:12] == b'AV01' and unit[:2] == b'\x12\0' else unit)
            at += 12 + size
        return out
    out, held = [], b''
    for nal in nals(stream):
        first = nal[nal.index(b'\1') + 1]
        t = first & 31 if kind == 'h264' else first >> 1 & 63
        if t in ((6, 9) if kind == 'h264' else (35, 39, 40)):
            continue
        held += nal
        if t in (1, 5) if kind == 'h264' else t < 32:
            out.append(held)
            held = b''
    return out


def again(units_, kind, codec, size):
    """The stream as a file ffmpeg reads."""
    if kind != 'ivf':
        return b''.join(units_)
    head = b'DKIF' + struct.pack('<HH', 0, 32) + (b'VP90' if codec == 3 else b'AV01') + struct.pack('<HHIIII', *size, 30, 1, len(units_), 0)
    return head + b''.join(struct.pack('<IQ', len(u) + (2 if codec == 4 else 0), n) + (b'\x12\0' if codec == 4 else b'') + u for n, u in enumerate(units_))


def sums(units_, kind, codec, size, bits, keep=None):
    raw = ffmpeg('-f', kind, '-i', '-', '-fps_mode', 'passthrough', '-pix_fmt', 'p010le' if bits == 10 else 'nv12', '-f', 'rawvideo', '-', data=again(units_, kind, codec, size))
    one = size[0] * size[1] * 3 // 2 * (2 if bits == 10 else 1)
    assert len(raw) == one * FRAMES, (len(raw), one)
    if keep:
        keep.write_bytes(raw)
    return [hashlib.sha256(raw[n * one:(n + 1) * one]).hexdigest() for n in range(FRAMES)]


def make():
    version = subprocess.run(['ffmpeg', '-version'], stdout=subprocess.PIPE, text=True).stdout.split()[2]
    text = ['''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by tools/gen-surface-video-samples.py (ffmpeg %s): do not edit. Short streams of real sizes, all made there, with the
// SHA-256 of every picture as ffmpeg's software decoders give it (two planes, 10 bits in the upper bits of 16). Level 5 of the video unit.
#pragma once
#include <stdint.h>
namespace sm8750video { namespace session {
constexpr unsigned kSampleFrames = %d;
struct Sample {
  const char *name;
  caps::CodecId codec;
  uint32_t codedWidth, codedHeight, width, height, bits, profile, level, references;
  const uint8_t *bytes;
  uint32_t unit[kSampleFrames];                             // the access units' sizes, one behind the other in bytes
  uint8_t sum[kSampleFrames][32];
};''' % (version, FRAMES)]
    table, total = [], 0
    for n, (name, codec, coded, size, bits, profile, level, refs, words, kind) in enumerate(CASES):
        source = pictures(*size)
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'stream'
            ffmpeg('-f', 'rawvideo', '-pix_fmt', 'yuv420p', '-s', '%dx%d' % size, '-r', '30', '-i', '-', *words, '-pix_fmt', 'yuv420p10le' if bits == 10 else 'yuv420p', '-f', kind, str(path), data=source)
            parts = units(path.read_bytes(), kind)
        assert len(parts) == FRAMES, (name, len(parts))
        found = sums(parts, kind, codec, size, bits)
        assert len(set(found)) == FRAMES
        data = b''.join(parts)
        total += len(data)
        print('%-26s %5d bytes: %s' % (name, len(data), ' '.join(str(len(p)) for p in parts)))
        text.append('constexpr uint8_t kSample%d[] = {' % n)
        text += ['  ' + ' '.join('0x%02x,' % b for b in data[i:i + 32]) for i in range(0, len(data), 32)]
        text.append('};')
        rows = ',\n      '.join('{' + ', '.join('0x%02x' % b for b in bytes.fromhex(h)) + '}' for h in found)
        table.append('    {"%s", caps::CodecId(%d), %d, %d, %d, %d, %d, %d, %d, %d, kSample%d, {%s},\n     {%s}},' %
                     (name, codec, *coded, *size, bits, profile, level, refs, n, ', '.join(str(len(p)) for p in parts), rows))
    text += ['constexpr Sample kSamples[] = {', *table, '};', 'constexpr unsigned kSampleCount = sizeof kSamples / sizeof kSamples[0];', '} }', '']
    OUT.write_text('\n'.join(text))
    print(total, 'bytes of streams ->', OUT.relative_to(ROOT))


def check(pictures_to=None):
    text = OUT.read_text()
    for n, (name, codec, coded, size, bits, *_, kind) in enumerate(CASES):
        data = bytes(int(v, 16) for v in re.findall(r'0x(..)', re.search(r'kSample%d\[\] = \{(.*?)\};' % n, text, re.S).group(1)))
        row = re.search(r'kSample%d, \{([^}]*)\},\s*\{(.*?)\}\},' % n, text, re.S)
        parts, at = [], 0
        for s in map(int, row.group(1).split(',')):
            parts.append(data[at:at + s])
            at += s
        assert at == len(data)
        told = [''.join(re.findall(r'0x(..)', r)) for r in (row.group(2) + '}').split('}')[:FRAMES]]
        assert told == sums(parts, kind, codec, size, bits, Path(pictures_to) / ('%d.raw' % n) if pictures_to else None), name
    print('PASS: every stream in VideoSamples.h gives the pictures it says')


if __name__ == '__main__':
    a = argparse.ArgumentParser()
    a.add_argument('--check', action='store_true')
    a.add_argument('--pictures')
    o = a.parse_args()
    check(o.pictures) if o.check else make()
