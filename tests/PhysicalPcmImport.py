"""Check the probe, PCM, declared length and completion status for physical PCM extents."""
import ctypes
import json
import os
from pathlib import Path
import struct
import sys
import tempfile


class GuardedOptions(ctypes.Structure):
    _fields_ = [('size', ctypes.c_uint32), ('source', ctypes.c_wchar_p),
                ('directory', ctypes.c_wchar_p), ('progress', ctypes.c_void_p),
                ('cancel', ctypes.c_void_p), ('context', ctypes.c_void_p),
                ('wave', ctypes.c_void_p)]


def samples(frames, channels):
    values = [((i * 337) % 29001) - 14500 for i in range(frames * channels)]
    values[-channels:] = [3731, -1549][:channels]
    return values


def wave_format(channels, rate):
    return struct.pack('<HHIIHH', 1, channels, rate, rate * channels * 2, channels * 2, 16)


def aiff(values, channels, rate, declared, offset=0, block_size=0):
    exponent = rate.bit_length() - 1
    extended = struct.pack('>HQ', 16383 + exponent, rate << (63 - exponent))
    comm = struct.pack('>HIH', channels, declared, 16) + extended
    ssnd = struct.pack('>II', offset, block_size) + b'\xa5' * offset + struct.pack(f'>{len(values)}h', *values)
    body = b'AIFFCOMM' + struct.pack('>I', len(comm)) + comm + b'SSND' + struct.pack('>I', len(ssnd)) + ssnd
    return b'FORM' + struct.pack('>I', len(body)) + body


def aifc(values, channels, rate, declared, codec, offset=0, application_chunk=None, bits=16, block_size=0):
    def chunk(tag, payload):
        return tag + struct.pack('>I', len(payload)) + payload + bytes(len(payload) % 2)

    exponent = rate.bit_length() - 1
    extended = struct.pack('>HQ', 16383 + exponent, rate << (63 - exponent))
    comm = struct.pack('>HIH', channels, declared, bits) + extended + codec + b'\x03PCM'
    byte_order = {b'NONE': '>', b'sowt': '<'}[codec]
    pcm = struct.pack(f'{byte_order}{len(values)}h', *values)
    sound = struct.pack('>II', offset, block_size) + b'\xa5' * offset + pcm
    body = b'AIFC' + chunk(b'FVER', struct.pack('>I', 0xA2805140))
    if application_chunk == 'before':
        body += chunk(b'APPL', b'AV01')
    body += chunk(b'COMM', comm)
    if application_chunk == 'after':
        body += chunk(b'APPL', b'AV01')
    return chunk(b'FORM', body + chunk(b'SSND', sound))


def many_annotations(contents):
    # 32 annotations of 16 bytes preserve alignment and move COMM and SSND past the quick probe.
    annotations = (b'ANNO' + struct.pack('>I', 8) + b'abcdefgh') * 32
    body = contents[8:12] + annotations + contents[12:]
    return b'FORM' + struct.pack('>I', len(body)) + body


def rf64(pcm, channels, rate, declared):
    fmt = wave_format(channels, rate)
    body = b'WAVEds64' + struct.pack('<I', 28) + bytes(28)
    body += b'fmt ' + struct.pack('<I', len(fmt)) + fmt + b'data' + bytes.fromhex('ffffffff') + pcm
    lengths = struct.pack('<QQQI', len(body), len(pcm), declared, 0)
    return b'RF64' + bytes.fromhex('ffffffff') + body[:12] + lengths + body[40:]


WAVE_GUID_TAIL = bytes.fromhex('f3acd3118cd100c04f8edb8a')


def wave64_chunk(guid, data):
    return guid + struct.pack('<Q', 24 + len(data)) + data + bytes((-len(data)) % 8)


def wave64(pcm, channels, rate, tagged):
    body = b'wave' + WAVE_GUID_TAIL
    body += wave64_chunk(b'fmt ' + WAVE_GUID_TAIL, wave_format(channels, rate))
    body += wave64_chunk(b'data' + WAVE_GUID_TAIL, pcm)
    if tagged:
        name = 'test\0'.encode('utf-16-le')
        summary = struct.pack('<I', 1) + b'INAM' + struct.pack('<I', len(name)) + name
        body += wave64_chunk(bytes.fromhex('bc945f925a52d21186dc00c04f8edb8a'), summary)
    return b'riff' + bytes.fromhex('2e91cf11a5d628db04c10000') + struct.pack('<Q', len(body) + 24) + body


def caf(pcm, channels, rate, tagged):
    desc = struct.pack('>d4sIIIII', rate, b'lpcm', 2, channels * 2, 1, channels, 16)
    body = b'caff\x00\x01\x00\x00desc' + struct.pack('>Q', len(desc)) + desc
    body += b'data' + struct.pack('>Q', 4 + len(pcm)) + bytes(4) + pcm
    if tagged:
        body += b'free' + struct.pack('>Q', 4) + b'test'
    return body


def verify(lib, base, name, contents, expected, channels, rate, partial=False, fallback=False,
           impossible=False, generic=False):
    path = base / name
    path.write_bytes(contents)
    frames = len(expected) // (channels * 4)
    probe_file = base / (name + '.probe.json')
    assert lib.AveMediaBridge_ProbeToJson(str(path), str(probe_file)) == 0, name
    probe = json.loads(probe_file.read_bytes())
    probe_frames = probe['decodedSampleFrames']
    if generic:
        assert probe['decodedSampleFramesSource'] != 'physical_pcm_extent', (name, probe)
    elif fallback:
        assert probe.get('pcmLoadingExtentUnproven'), (name, probe)
        assert probe['decodedSampleFramesTrust'] == 'unknown' and probe['durationKind'] != 'exact', (name, probe)
        if impossible:
            assert not probe_frames and not probe['estimatedDecodedBytes'], (name, probe)
    else:
        assert not probe.get('pcmLoadingExtentUnproven'), (name, probe)
        assert probe['frames'] == probe_frames == frames, (name, probe_frames, frames)
        assert (probe['durationKind'], probe['decodedSampleFramesTrust'], probe['decodedSampleFramesSource']) == (
            'exact', 'authoritative', 'physical_pcm_extent'), (name, probe)
        assert abs(probe['durationSec'] * rate - frames) < 0.01, (name, probe['durationSec'])

    for mode in ('ordinary', 'guarded'):
        out = base / (name + '-' + mode)
        if mode == 'guarded':
            options = GuardedOptions(ctypes.sizeof(GuardedOptions), str(path), str(out))
            rc = lib.AveMediaBridge_ImportAudioToSessionGuardedV1(ctypes.byref(options))
        else:
            rc = lib.AveMediaBridge_ImportAudioToSession(str(path), str(out))
        assert rc == 0, (name, mode, rc)
        assert (out / 'original_f32.bin').read_bytes() == expected, (name, mode, 'PCM')
        info = json.loads((out / 'audio_info.json').read_bytes())
        meta = json.loads((out / 'metadata.json').read_bytes())
        assert (info['frames'], info['channels'], info['sampleRate']) == (frames, channels, rate), (name, mode, info)
        assert abs(meta['durationSec'] * rate - frames) < 0.06, (name, mode, meta['durationSec'])
        reason = 'pcm_extent_mismatch' if partial else None
        assert info.get('incompleteAudioReason') == meta.get('incompleteAudioReason') == reason, (name, mode, info)
        budget = meta['presentationBudget']
        if generic:
            continue
        assert not budget['packetScanExecuted'], (
            name, mode, budget['reason'], budget['frames'], budget['packetScanExecuted'])
        if not fallback:
            assert budget['known'] and budget['frames'] == frames, (name, mode, budget['frames'])


def verify_aifc(lib, base):
    for channels, rate in ((1, 48000), (2, 44100)):
        for codec in (b'NONE', b'sowt'):
            for frames in (1, 1023, 1024, 1025, 8193):
                values = samples(frames, channels)
                expected = struct.pack(f'<{len(values)}f', *(v / 32768 for v in values))
                prefix = f'{codec.decode()}-{channels}-{frames}'
                exact = aifc(values, channels, rate, frames, codec)
                verify(lib, base, prefix + '.aifc', exact, expected, channels, rate)
                if frames == 1:
                    continue
                for label, declared in (('low', frames - 1), ('high', frames + 1)):
                    contents = aifc(values, channels, rate, declared, codec)
                    verify(lib, base, f'{prefix}-{label}.aifc', contents, expected, channels, rate,
                           partial=True)
                if channels == 2 and frames in (1023, 1024, 1025):
                    # Leave one, two or three missing bytes in the last stereo frame.
                    # The damaged SSND tail is still detectable when COMM counts only whole frames.
                    cut = {1023: 1, 1024: 2, 1025: 3}[frames]
                    for appl in ('before', 'after'):
                        for declared in (frames, frames - 1):
                            contents = aifc(values, channels, rate, declared, codec, application_chunk=appl)
                            verify(lib, base, f'{prefix}-appl-{appl}-{declared}-cut.aifc', contents[:-cut],
                                   expected[:-channels * 4], channels, rate, partial=True, fallback=True)
                if frames == 1024:
                    for cut in range(1, channels * 2):
                        verify(lib, base, f'{prefix}-cut-{cut}.aifc', exact[:-cut], expected[:-channels * 4],
                               channels, rate, partial=True)
                    offset = aifc(values, channels, rate, frames, codec, offset=3)
                    verify(lib, base, prefix + '-offset.aifc', offset, expected, channels, rate)
                    for label, declared, appl in (('exact', frames, 'after'), ('low', frames - 1, 'after'),
                                                  ('before-low', frames - 1, 'before')):
                        contents = aifc(values, channels, rate, declared, codec, application_chunk=appl)
                        verify(lib, base, f'{prefix}-appl-{label}.aifc', contents, expected,
                               channels, rate, partial=(declared != frames), fallback=True)
                    # Audio starts on a block boundary and ends one whole frame before the last block ends.
                    for label, appl, offset in (('block', None, 6), ('appl-block', 'before', 10)):
                        aligned = aifc(values, channels, rate, frames - 1, codec, offset=offset,
                                       block_size=16, application_chunk=appl)
                        assert (aligned.index(b'SSND') + 16 + offset) % 16 == len(aligned) % 16 == 0
                        verify(lib, base, f'{prefix}-{label}.aifc', aligned, expected[:-channels * 4],
                               channels, rate, generic=True)
                        if appl is None:
                            verify(lib, base, prefix + '-many-block.aifc', many_annotations(aligned),
                                   expected[:-channels * 4], channels, rate, generic=True)
                    low = aifc(values, channels, rate, frames - 1, codec)
                    verify(lib, base, prefix + '-many-low.aifc', many_annotations(low), expected,
                           channels, rate, partial=True, fallback=True)
                    if codec == b'NONE':
                        # FFmpeg exposes the storage width as 16 for 12-bit uncompressed PCM.
                        values12 = [v & ~15 for v in values]
                        expected12 = struct.pack(f'<{len(values12)}f', *(v / 32768 for v in values12))
                        narrow = aifc(values12, channels, rate, frames - 1, codec, bits=12)
                        verify(lib, base, prefix + '-12bit.aifc', narrow, expected12[:-channels * 4],
                               channels, rate, generic=True)


def main(dll_path, dependencies):
    with os.add_dll_directory(dependencies):
        lib = ctypes.CDLL(dll_path)
        lib.AveMediaBridge_ProbeToJson.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        lib.AveMediaBridge_ImportAudioToSession.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        lib.AveMediaBridge_ImportAudioToSessionGuardedV1.argtypes = [ctypes.POINTER(GuardedOptions)]
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            verify_aifc(lib, base)
            for channels, rate in ((1, 48000), (2, 44100)):
                for frames in (1, 1023, 1024, 1025, 8193):
                    values = samples(frames, channels)
                    pcm = struct.pack(f'<{len(values)}h', *values)
                    expected = struct.pack(f'<{len(values)}f', *(v / 32768 for v in values))
                    cases = [
                        ('base.aiff', aiff(values, channels, rate, frames), False),
                        ('base.wav', rf64(pcm, channels, rate, frames), False),
                        ('base.w64', wave64(pcm, channels, rate, False), False),
                        ('tagged.w64', wave64(pcm, channels, rate, True), False),
                        ('base.caf', caf(pcm, channels, rate, False), False),
                        ('tagged.caf', caf(pcm, channels, rate, True), False),
                    ]
                    if frames == 1023:
                        cases.extend([
                            ('comm-low.aiff', aiff(values, channels, rate, frames - 1), True),
                            ('comm-high.aif', aiff(values, channels, rate, frames + 1), True),
                            ('ds64-high.wav', rf64(pcm, channels, rate, frames + 1), True),
                        ])
                    for suffix, contents, partial in cases:
                        verify(lib, base, f'{channels}-{frames}-{suffix}', contents, expected, channels, rate, partial)
                    if frames == 1024:
                        aligned = aiff(values, channels, rate, frames - 1, offset=10, block_size=16)
                        assert aligned.index(b'SSND') + 16 + 10 == 64 and len(aligned) % 16 == 0
                        verify(lib, base, f'{channels}-block.aiff', aligned, expected[:-channels * 4],
                               channels, rate, generic=True)
                        verify(lib, base, f'{channels}-many-block.aiff', many_annotations(aligned),
                               expected[:-channels * 4], channels, rate, generic=True)
                        low = aiff(values, channels, rate, frames - 1)
                        verify(lib, base, f'{channels}-many-low.aiff', many_annotations(low), expected,
                               channels, rate, partial=True, fallback=True)
                        # Data in each base container is aligned and ends at EOF at this length.
                        for suffix, contents, _ in cases:
                            if suffix.startswith('base.'):
                                verify(lib, base, f'{channels}-cut-{suffix}', contents[:-1],
                                       expected[:-channels * 4], channels, rate, partial=True)
                    if frames == 1023:
                        # The audio is intact but COMM claims one frame less. APPL is a
                        # legitimate AIFF application chunk outside the bounded proof.
                        uncommon = aiff(values, channels, rate, frames - 1)[8:] + b'APPL' + struct.pack('>I', 4) + b'AV01'
                        contents = b'FORM' + struct.pack('>I', len(uncommon)) + uncommon
                        verify(lib, base, f'{channels}-app.aiff', contents, expected, channels, rate,
                               partial=True, fallback=True)
                        damaged = bytearray(contents)
                        struct.pack_into('>I', damaged, damaged.index(b'COMM') + 10, 2147483647)
                        verify(lib, base, f'{channels}-impossible.aiff', damaged, expected, channels, rate,
                               partial=True, fallback=True, impossible=True)
                        # A valid fact is a cross-check when an opaque chunk makes the
                        # quick proof unavailable. Its short count cannot serve as end trim.
                        ordinary = wave64(pcm, channels, rate, False)
                        extra = wave64_chunk(b'junk' + WAVE_GUID_TAIL, b'padding!')
                        fact = wave64_chunk(b'fact' + WAVE_GUID_TAIL, struct.pack('<Q', frames - 1))
                        body = ordinary[24:80] + extra + fact + ordinary[80:]
                        contents = ordinary[:16] + struct.pack('<Q', len(body) + 24) + body
                        verify(lib, base, f'{channels}-vendor.w64', contents, expected, channels, rate,
                               partial=True, fallback=True)
                        # In files with no fact FFmpeg may include trailing metadata
                        # in its duration estimate. The intact audio still opens normally.
                        tagged = wave64(pcm, channels, rate, True)
                        body = tagged[24:80] + extra + tagged[80:]
                        contents = tagged[:16] + struct.pack('<Q', len(body) + 24) + body
                        verify(lib, base, f'{channels}-no-fact-tagged.w64', contents, expected,
                               channels, rate, fallback=True)
                        # ds64 explicitly carries a 64-bit sample count. A vendor
                        # chunk makes the physical proof fall back but does not erase ds64.
                        for count in (frames - 1, frames, 0):
                            wide = rf64(pcm, channels, rate, count)
                            body = wide[:48] + b'vend' + struct.pack('<I', 4) + b'AV01' + wide[48:]
                            contents = body[:20] + struct.pack('<Q', len(body) - 8) + body[28:]
                            verify(lib, base, f'{channels}-rf64-vendor-{count}.wav', contents, expected,
                                   channels, rate, partial=(count == frames - 1), fallback=True)


if __name__ == '__main__':
    main(*sys.argv[1:])
