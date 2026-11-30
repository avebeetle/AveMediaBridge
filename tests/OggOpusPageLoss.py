"""Verify selected audio loss independently of the optional probe receipt."""
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def pages(data):
    result = []
    offset = 0
    while offset < len(data):
        assert data[offset:offset + 4] == b'OggS'
        segments = data[offset + 26]
        body = offset + 27 + segments
        end = body + sum(data[offset + 27:body])
        result.append(data[offset:end])
        offset = end
    assert offset == len(data)
    return result


def main(bridge, runtime, ffmpeg, io_test=None):
    with os.add_dll_directory(runtime), tempfile.TemporaryDirectory() as work:
        root = Path(work)
        whole = root / 'full.opus'
        subprocess.run([ffmpeg, '-v', 'error', '-f', 'lavfi', '-i',
                        'anoisesrc=r=48000:d=5:seed=81', '-c:a', 'libopus',
                        '-ac', '2', str(whole)], check=True)
        original = pages(whole.read_bytes())
        assert len(original) >= 8
        gap = root / 'lost-page.oga'
        gap.write_bytes(b''.join(original[:3] + original[4:]))
        moved = root / 'moved.opus'
        moved.write_bytes(b''.join(original[:3] + original[4:6] + original[3:4] + original[6:]))
        api = ctypes.CDLL(bridge)
        probe = api.AveMediaBridge_ProbeToJson
        decode = api.AveMediaBridge_ImportAudioToSession
        probe.argtypes = decode.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        reason = 'missing_ogg_opus_audio_pages'
        crc_reason = 'corrupted_ogg_opus_audio_page'
        damaged = []
        for index in (2, 3, len(original) - 2, len(original) - 1):
            parts = list(original)
            page = bytearray(parts[index])
            page[22] ^= 1
            parts[index] = page
            path = root / f'crc-{index}.opus'
            path.write_bytes(b''.join(parts))
            damaged += [(f'crc-{index}', path, None, crc_reason)]
        assert len({case for case, *_ in damaged}) == len(damaged)
        if io_test:
            subprocess.run([io_test, '--page-loss-io', str(whole), str(gap),
                            str(damaged[0][1]), str(damaged[-1][1])], check=True)
        for case, source, probe_source, expected in [
                ('unprobed', gap, None, reason), ('own', gap, gap, reason),
                ('unrelated', gap, whole, reason), ('foreign', whole, gap, None),
                ('clean', whole, None, None), ('reordered', moved, None, None),
                ('foreign-crc', whole, damaged[1][1], None),
                ('foreign-clean', damaged[1][1], whole, crc_reason)] + damaged:
            session = root / case
            session.mkdir()
            if probe_source:
                assert probe(str(probe_source), str(session / 'probe.json')) == 0
            assert decode(str(source), str(session)) == 0, case
            for filename in ['audio_info.json', 'metadata.json']:
                metadata = json.loads((session / filename).read_bytes())
                assert metadata.get('incompleteAudioReason') == expected, (case, filename, expected, metadata.get('incompleteAudioReason'))
            if source == gap:
                audio = json.loads((session / 'audio_info.json').read_bytes())
                assert audio['frames'] == 4 * 48000, (case, audio['frames'])
                pcm = (session / 'original_f32.bin').read_bytes()
                if case == 'unprobed':
                    expected_pcm = pcm
                else:
                    assert pcm == expected_pcm, case


if __name__ == '__main__':
    main(*sys.argv[1:])
