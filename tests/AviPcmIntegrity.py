"""Check surviving AVI PCM and distinguish audio loss from missing ancillary bytes."""
import ctypes
import json
import os
import struct
import sys
import tempfile
from pathlib import Path

from PhysicalPcmImport import GuardedOptions


def chunk(tag, body):
    return tag + struct.pack('<I', len(body)) + body + bytes(len(body) & 1)


def stream(kind, handler, scale, rate, length, stride, fmt):
    hdr = struct.pack('<4s4sIHH8I4h', kind, handler, 0, 0, 0, 0, scale, rate, 0,
                      length, 4096, 0xffffffff, stride, 0, 0, 0, 0)
    return chunk(b'LIST', b'strl' + chunk(b'strh', hdr) + chunk(b'strf', fmt))


def avi(frames, channels, width, floating=False, declared_extra=0, second_audio=False):
    rate = 44100
    stride = channels * width
    header = struct.pack('<14I', 40000, 0, 0, 16, 2, 0, 2 + int(second_audio), 4096, 2, 2, 0, 0, 0, 0)
    bitmap = struct.pack('<IiiHHIIiiII', 40, 2, 2, 1, 24, 0, 16, 0, 0, 0, 0)
    fmt = struct.pack('<HHIIHH', 3 if floating else 1, channels, rate, rate * stride, stride, width * 8)
    streams = stream(b'vids', b'DIB ', 1, 25, 2, 0, bitmap)
    streams += stream(b'auds', bytes(4), 1, rate, frames + declared_extra, stride, fmt)
    if second_audio:
        streams += stream(b'auds', bytes(4), 1, rate, 16, 2, struct.pack('<HHIIHH', 1, 1, rate, rate*2, 2, 16))
    hdrl = chunk(b'LIST', b'hdrl' + chunk(b'avih', header) + streams)
    # Multiples of 1/128 are exactly representable at every tested sample width.
    codes = [((i * 17) % 251) - 125 for i in range(frames * channels)]
    if floating:
        pcm = b''.join(struct.pack('<f' if width == 4 else '<d', c / 128) for c in codes)
    elif width == 1:
        pcm = bytes(c + 128 for c in codes)
    else:
        pcm = b''.join((c << (8 * width - 8)).to_bytes(width, 'little', signed=True) for c in codes)
    expected = b''.join(struct.pack('<f', c / 128) for c in codes)
    split = max(0, frames // 3)
    # The bytes in the last video packet resemble a short selected audio chunk.
    fake_audio_header = b'01wb' + struct.pack('<I', 0x20000)
    parts = [(b'00db', bytes(16)), (b'01wb', pcm[:split * stride]),
             (b'01wb', pcm[split * stride:]), (b'00db', fake_audio_header + bytes(8))]
    if second_audio:
        parts.append((b'02wb', bytes(32)))
    movi = bytearray(b'movi')
    idx = bytearray()
    ranges = []
    for tag, data in parts:
        idx.extend(struct.pack('<4sIII', tag, 16, len(movi), len(data)))
        start = 12 + len(hdrl) + 8 + len(movi)
        ranges.append((start, start + 8, start + 8 + len(data)))
        movi.extend(chunk(tag, data))
    before_index = 12 + len(hdrl) + 8 + len(movi)
    full = chunk(b'RIFF', b'AVI ' + hdrl + chunk(b'LIST', movi) + chunk(b'idx1', idx))
    return full, ranges, before_index, expected, split


def check(lib, base, name, source, expected, channels, partial):
    path = base / (name + '.avi')
    path.write_bytes(source)
    for mode in ('ordinary', 'guarded'):
        output = base / (name + '-' + mode)
        if mode == 'guarded':
            opts = GuardedOptions(ctypes.sizeof(GuardedOptions), str(path), str(output))
            rc = lib.AveMediaBridge_ImportAudioToSessionGuardedV1(ctypes.byref(opts))
        else:
            rc = lib.AveMediaBridge_ImportAudioToSession(str(path), str(output))
        assert rc == 0, (name, mode, rc)
        info = json.loads((output / 'audio_info.json').read_bytes())
        meta = json.loads((output / 'metadata.json').read_bytes())
        pcm = (output / 'original_f32.bin').read_bytes()
        assert (pcm == expected and info['frames'] * channels * 4 == len(expected)), (
            name, mode, len(pcm), len(expected), info)
        reason = 'pcm_extent_mismatch' if partial else None
        assert info.get('incompleteAudioReason') == meta.get('incompleteAudioReason') == reason, (name, mode, info)


def main(dll, dependencies):
    with os.add_dll_directory(dependencies), tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        lib = ctypes.CDLL(dll)
        lib.AveMediaBridge_ImportAudioToSession.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        lib.AveMediaBridge_ImportAudioToSessionGuardedV1.argtypes = [ctypes.POINTER(GuardedOptions)]
        full, chunks, _, expected, _ = avi(1025, 2, 2, second_audio=True)
        check(lib, base, 'other-audio-cut', full[:chunks[-1][2]-1], expected, 2, False)
        full, _, _, expected, _ = avi(1023, 2, 2)
        for cut in (1, 11, 16, 33, 63):
            check(lib, base, f'partial-index-{cut}', full[:-cut], expected, 2, False)
        for width, fp in ((2, False), (1, False), (3, False), (4, False), (4, True), (8, True)):
            for channels in (1, 2):
                stride = channels * width
                for frames in (1, 17, 1023, 1024, 1025, 8193):
                    full, chunks, index, expected, split = avi(frames, channels, width, fp)
                    header, body, end = chunks[2]
                    prefix = f'{width}-{int(fp)}-{channels}-{frames}'
                    check(lib, base, prefix + '-clean', full, expected, channels, False)
                    check(lib, base, prefix + '-no-index', full[:index], expected, channels, False)
                    if frames == 1:
                        continue
                    if frames in (17, 1024):
                        check(lib, base, prefix + '-video-cut', full[:chunks[-1][2]-3], expected, channels, False)
                        check(lib, base, prefix + '-last-audio-intact', full[:end], expected, channels, False)
                        # The selected ##wb header proves loss even if no byte of its payload remains.
                        check(lib, base, prefix + '-header-only', full[:body], expected[:split*channels*4],
                              channels, True)
                        # Without the terminal header or an index the remaining stream count
                        # alone cannot establish which track occupied the missing bytes.
                        check(lib, base, prefix + '-missing-header', full[:header], expected[:split*channels*4],
                              channels, False)
                    for cut in sorted({1, max(1, stride-1), stride}):
                        complete = (frames * stride - cut) // stride
                        check(lib, base, prefix + f'-cut-{cut}', full[:end-cut], expected[:complete*channels*4],
                              channels, True)
                    if frames == 1024:
                        bad_header, timeline, _, _, _ = avi(frames, channels, width, fp, declared_extra=1)
                        check(lib, base, prefix + '-stale-video', bad_header[:timeline[-1][2]-3],
                              expected, channels, False)
                    if frames == 8193 and width == 2 and channels == 2:
                        # EOF falls exactly on an internal demux packet boundary of the last
                        # large audio chunk, so there need not be a corrupt final AVPacket.
                        keep = 1024
                        check(lib, base, prefix + '-packet-boundary', full[:body + keep*stride],
                              expected[:(split + keep)*channels*4], channels, True)


if __name__ == '__main__':
    main(*sys.argv[1:])
