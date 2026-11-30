"""End-to-end regression for silent AAC loss without relying on the external media corpus."""
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def split_audio_packets(packets, audio_pid):
    groups = []
    for index, packet in enumerate(packets):
        assert len(packet) == 188 and packet[0] == 0x47
        if ((packet[1] & 31) << 8 | packet[2]) != audio_pid or not packet[3] & 0x10:
            continue
        start = 5 + packet[4] if packet[3] & 0x20 else 4
        if packet[1] & 0x40:
            groups.append([])
        groups[-1].append((index, start, packet[start:]))
    result = []
    for fragments in groups:
        pes = b''.join(payload for _, _, payload in fragments)
        assert pes[:3] == b'\x00\x00\x01' and len(pes) == 6 + int.from_bytes(pes[4:6], 'big')
        payload_start = 9 + pes[8]
        unit = pes[payload_start:]
        # The fixture uses exactly one whole ADTS access unit per PES.
        assert unit[0] == 255 and unit[1] & 246 == 240
        assert ((unit[3] & 3) << 11 | unit[4] << 3 | unit[5] >> 5) == len(unit)
        result.append((fragments, unit))
    return result


def main(bridge, runtime, ffmpeg):
    with os.add_dll_directory(runtime), tempfile.TemporaryDirectory() as work:
        root = Path(work)
        load = ctypes.CDLL(bridge).AveMediaBridge_ImportAudioToSession
        load.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]

        def decode(name, content, reason=None):
            path = root / name
            path.write_bytes(content)
            session = root / (name + '-session')
            assert load(str(path), str(session)) == 0, name
            for filename in ['audio_info.json', 'metadata.json']:
                meta = json.loads((session / filename).read_bytes())
                assert meta.get('incompleteAudioReason') == reason, (name, reason, meta.get('incompleteAudioReason'))
            return (session / 'original_f32.bin').read_bytes()

        original = root / 'generated.ts'
        pid = 0x111
        subprocess.run([ffmpeg, '-v', 'error', '-f', 'lavfi', '-i', 'anoisesrc=r=44100:d=1:seed=125',
                        '-ac', '2', '-c:a', 'aac', '-b:a', '128k', '-pes_payload_size', '1',
                        '-streamid', f'0:{pid}', '-f', 'mpegts', str(original)], check=True)
        data = original.read_bytes()
        packets = [data[i:i+188] for i in range(0, len(data), 188)]
        groups = split_audio_packets(packets, pid)
        assert len(groups) > 16
        middle = len(groups) // 2
        lost = {index for index, _, _ in groups[middle][0]}
        assert 0 < len(lost) < 16
        retained = b''.join(unit for i, (_, unit) in enumerate(groups) if i != middle)
        expected_middle = decode('middle.aac', retained)
        expected_tail = decode('tail.aac', b''.join(unit for _, unit in groups[:-1]))
        expected_whole = decode('whole.aac', b''.join(unit for _, unit in groups))
        assert len(expected_whole) == 4 * 2 * 1024 * len(groups)
        for extension, prefix_size in [('ts', 0), ('m2ts', 4), ('mts', 0)]:
            transport = [bytes(prefix_size) + pkt for pkt in packets]
            whole = b''.join(transport)
            assert decode('clean.' + extension, whole) == expected_whole
            gap = b''.join(pkt for i, pkt in enumerate(transport) if i not in lost)
            assert decode('gap.' + extension, gap, 'missing_mpegts_aac_packets') == expected_middle
            # Keep all but one compressed byte of the final AU.
            fragments, _ = groups[-1]
            last, start, payload = fragments[-1]
            stop = last * (188 + prefix_size) + prefix_size + start + len(payload) - 1
            assert decode('cut.' + extension, whole[:stop], 'truncated_mpegts_aac_frame') == expected_tail


if __name__ == '__main__':
    main(*sys.argv[1:])
