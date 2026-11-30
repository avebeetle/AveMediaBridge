"""Check G.711 PCM and completion status on AU and RIFF/WAVE boundaries."""
import ctypes
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

from PhysicalPcmImport import GuardedOptions


RATE = 8000
# Independent known A-law and mu-law codewords (signed 16-bit decoder output).
CODES = bytes([0x00, 0x80, 0x01, 0x81, 0x2a, 0xaa, 0x55, 0xd5])
SAMPLES = {
    'alaw': [-5504, 5504, -5248, 5248, -32256, 32256, -8, 8],
    'mulaw': [-32124, 32124, -31100, 31100, -5372, 5372, -716, 716],
}


def chunk(tag, contents):
    return tag + struct.pack('<I', len(contents)) + contents + bytes(len(contents) % 2)


def wave_header(law, channels, data_size, tail=b'', fact=None, extra=b''):
    tag = 6 if law == 'alaw' else 7
    fmt = struct.pack('<HHIIHHH', tag, channels, RATE, RATE * channels, channels, 8, 0)
    if fact is None:
        fact = data_size // channels
    prefix = b'WAVE' + chunk(b'fmt ', fmt) + extra + chunk(b'fact', struct.pack('<I', fact))
    prefix += b'data' + struct.pack('<I', data_size)
    return b'RIFF' + struct.pack('<I', len(prefix) + data_size + data_size % 2 + len(tail)) + prefix


def au_header(law, channels, data_size):
    annotation = b'Title=test\x00\x00\x00\x00\x00\x00'
    tag = 27 if law == 'alaw' else 1
    return struct.pack('>4s5I', b'.snd', 24 + len(annotation), data_size, tag, RATE, channels) + annotation


def cases():
    for law in SAMPLES:
        for channels in (1, 2):
            for n in (1, 3, 127, 1023, 1024, 1025, 8193):
                size = n * channels
                data = (CODES * ((size + len(CODES) - 1) // len(CODES)))[:size]
                prefix = f'{law}-{channels}-{n}'
                def case(label, blob, audio, partial=False):
                    expected = b''.join(struct.pack('<f', SAMPLES[law][CODES.index(b)] / 32768)
                                        for b in audio[:len(audio) - len(audio) % channels])
                    return (prefix + '-' + label, blob, channels, expected, partial)

                wav = wave_header(law, channels, size)
                au = au_header(law, channels, size)
                unknown = au_header(law, channels, 0xffffffff)
                pad = bytes(size % 2)
                yield case('clean.wav', wav + data + pad, data)
                yield case('clean.au', au + data, data)
                yield case('size-unknown.au', unknown + data, data)
                if size % 2:
                    yield case('no-pad.wav', wav + data, data)
                if n == 1:
                    yield case('empty-truncated.au', au, b'', True)
                    yield case('empty-truncated.wav', wav, b'', True)
                    yield case('empty-declared.au', au_header(law, channels, 0) + data, b'')
                    metadata = chunk(b'JUNK', b'padding!')
                    yield case('empty-with-metadata.wav', wave_header(law, channels, 0, tail=metadata) + metadata,
                               b'')
                    if channels == 2:
                        yield case('no-whole-frame.au', au + data[:1], b'', True)
                        yield case('no-whole-frame.wav', wav + data[:1], b'', True)
                if n > 1:
                    yield case('truncated.wav', wav + data[:-channels], data[:-channels], True)
                    yield case('truncated.au', au + data[:-channels], data[:-channels], True)
                    yield case('unknown-aligned.au', unknown + data[:-channels], data[:-channels])
                    if channels > 1:
                        for name, header in [('wav', wav), ('au', au), ('unknown.au', unknown)]:
                            yield case('partial-frame.' + name, header + data[:-1], data[:-1], True)
                if n == 127:
                    tail = chunk(b'JUNK', b'vendor metadata')
                    wav_tail = wave_header(law, channels, size, tail=tail)
                    yield case('metadata.wav', wav_tail + data + pad + tail, data)
                    yield case('truncated-metadata.wav', wav_tail + data + pad + tail[:-3], data)
                    with_chunks = wave_header(law, channels, size, extra=chunk(b'JUNK', b'abc') * 70)
                    yield case('many-chunks-cut.wav', with_chunks + data[:-channels], data[:-channels], True)
                    yield case('fact-estimate.wav', wave_header(law, channels, size, fact=n + 1) + data + pad, data)
                    yield case('trailing.au', au + data + b'\x80\x80', data)
                    # A RIFF size alone is an outer boundary. A short annotation
                    # after audio and extra bytes outside RIFF do not prove lost sound.
                    yield case('outside-riff.wav', wav + data + pad + b'outside', data)
                    fake_data = chunk(b'data', b'\x80' * (4 * channels))
                    for suffix, trailer in [('complete', fake_data), ('short', fake_data[:-channels])]:
                        yield case('data-outside-riff-' + suffix + '.wav', wav + data + pad + trailer, data)
                    stale_outer = bytearray(wav)
                    struct.pack_into('<I', stale_outer, 4, len(wav) - 8 + size - channels)
                    yield case('short-riff-declaration.wav', stale_outer + data + pad, data)
                    yield case('short-riff-still-cut.wav', stale_outer + data[:-channels], data[:-channels], True)
                    first = chunk(b'data', b'\x00' * (channels * 2))
                    multi = wave_header(law, channels, size, extra=first)
                    yield case('last-data-cut.wav', multi + data[:-channels], data[:-channels], True)
                    # G.711 codecs keep the same sample law under these WAVE encodings.
                    code = 6 if law == 'alaw' else 7
                    guid = struct.pack('<I', code) + bytes.fromhex('00001000800000aa00389b71')
                    fmt = struct.pack('<HHIIHHHHI', 0xfffe, channels, RATE, RATE * channels,
                                      channels, 8, 22, 8, 0) + guid
                    prefix_ext = b'WAVE' + chunk(b'fmt ', fmt) + b'data' + struct.pack('<I', size)
                    h = b'RIFF' + struct.pack('<I', len(prefix_ext) + size + len(pad)) + prefix_ext
                    yield case('extensible.wav', h + data + pad, data)
                    yield case('extensible-cut.wav', h + data[:-channels], data[:-channels], True)
                    h = bytearray(wav)
                    h[:4] = b'RF64'
                    h[4:8] = h[-4:] = bytes.fromhex('ffffffff')
                    h[12:12] = chunk(b'ds64', struct.pack('<QQQI', len(wav) - 8 + 36 + size + len(pad),
                                                           size, n, 0))
                    yield case('rf64.wav', h + data + pad, data)
                    yield case('rf64-cut.wav', h + data[:-channels], data[:-channels], True)
                    fmt = struct.pack('>HHIIHH', code, channels, RATE, RATE * channels, channels, 8)
                    body = b'WAVEfmt ' + struct.pack('>I', len(fmt)) + fmt + b'data' + struct.pack('>I', size)
                    h = b'RIFX' + struct.pack('>I', len(body) + size + len(pad)) + body
                    yield case('rifx.wav', h + data + pad, data)
                    yield case('rifx-cut.wav', h + data[:-channels], data[:-channels], True)
                    if channels == 2:
                        for stream_size in (0, 0xffffffff):
                            h = bytearray(wav)
                            h[4:8] = bytes.fromhex('ffffffff')
                            struct.pack_into('<I', h, len(h) - 4, stream_size)
                            yield case(f'open-{stream_size}.wav', h + data, data)
                            yield case(f'open-{stream_size}-cut.wav', h + data[:-1], data[:-1], True)


    # FFmpeg's seekable RF64 mux includes the terminal RIFF pad in ds64.dataSize.
    # Non-seekable WAVE and ordinary seekable RIFF have different size semantics.
    for law in SAMPLES:
        for channels in (1, 2, 3):
            for n in (126, 127):
                size = channels * n
                data = bytearray((CODES * ((size + 7) // 8))[:size])
                data[-1] = 0  # This is a valid codeword in both companding laws.
                def build(payload, large_size=None, frames=n, fact=0xffffffff):
                    actual_size = size + size % 2 if large_size is None else large_size
                    h = bytearray(wave_header(law, channels, size, fact=fact))
                    h[:4] = b'RF64'
                    h[4:8] = h[-4:] = bytes.fromhex('ffffffff')
                    h[12:12] = chunk(b'ds64', struct.pack('<QQQI', len(h) - 8 + 36 + actual_size,
                                                          actual_size, frames, 0))
                    return h + payload
                def item(label, blob, expected, partial=False):
                    length = len(expected) // channels * channels
                    pcm = b''.join(struct.pack('<f', SAMPLES[law][CODES.index(b)] / 32768)
                                   for b in expected[:length])
                    return (f'{law}-{channels}-{n}-rf64-{label}.wav', blob, channels, pcm, partial)
                padded = data + bytes(size % 2)
                yield item('muxed', build(padded), data)
                if size % 2:
                    yield item('missing-pad', build(data), data)
                    yield item('known-fact', build(padded, fact=n), data)
                    yield item('cut-frame', build(data[:-1]), data[:-1], True)
                    if channels == 1:
                        # Stale/conflicting frame counters or a nonzero terminal byte
                        # do not authorize stripping a real audio sample from mono.
                        yield item('conflicting-fact', build(padded, fact=n + 1), padded)
                        yield item('nonzero-tail', build(data + b'\x80'), data + b'\x80')
                        yield item('actual-last-zero', build(padded, frames=n + 1), padded)
                        yield item('wrong-count', build(padded, frames=n - 1), padded)
                else:
                    yield item('aligned-cut', build(data[:-1]), data[:-1], True)
                stream = bytearray(wave_header(law, channels, size))
                stream[4:8] = stream[-4:] = bytes.fromhex('ffffffff')
                yield item('stream', stream + data, data)


def verify(dll, dependencies):
    errors = []
    count = 0
    with os.add_dll_directory(dependencies), tempfile.TemporaryDirectory() as directory:
        lib = ctypes.CDLL(dll)
        lib.AveMediaBridge_ImportAudioToSession.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        lib.AveMediaBridge_ImportAudioToSessionGuardedV1.argtypes = [ctypes.POINTER(GuardedOptions)]
        for name, blob, channels, expected, partial in cases():
            source = Path(directory) / name
            source.write_bytes(blob)
            for mode in ('ordinary', 'guarded'):
                count += 1
                target = Path(directory) / (mode + '-' + name + '.session')
                if mode == 'ordinary':
                    rc = lib.AveMediaBridge_ImportAudioToSession(str(source), str(target))
                else:
                    opts = GuardedOptions(ctypes.sizeof(GuardedOptions), str(source), str(target))
                    rc = lib.AveMediaBridge_ImportAudioToSessionGuardedV1(ctypes.byref(opts))
                if not expected:
                    if rc == 0 or (target / 'audio_info.json').exists():
                        errors.append((name, mode, 'empty source published', rc))
                    continue
                if rc:
                    errors.append((name, mode, 'return', rc))
                    continue
                info = json.loads((target / 'audio_info.json').read_bytes())
                meta = json.loads((target / 'metadata.json').read_bytes())
                pcm = (target / 'original_f32.bin').read_bytes()
                wanted = 'pcm_extent_mismatch' if partial else None
                if (pcm != expected or info['frames'] * channels * 4 != len(expected)
                        or info['sampleRate'] != RATE or info['channels'] != channels
                        or info.get('incompleteAudioReason') != wanted or meta.get('incompleteAudioReason') != wanted):
                    errors.append((name, mode, 'frames', info['frames'], 'pcmMatch', pcm == expected,
                                   'reason', info.get('incompleteAudioReason'), 'expectedReason', wanted))
    print(f'{count} imports, {len(errors)} failed')
    for error in errors:
        print(error)
    return not errors


if __name__ == '__main__':
    sys.exit(0 if verify(*sys.argv[1:]) else 1)
