"""A tiny HDMV transport can carry two complete AAC-LC units in private data."""
import ctypes
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import wave


def crc32_mpeg(data):
    crc = 0xffffffff
    for value in data:
        crc ^= value << 24
        for _ in range(8):
            crc = ((crc << 1) ^ (0x04c11db7 if crc & 0x80000000 else 0)) & 0xffffffff
    return crc


def alternate_registration(data, invalidate_crc):
    result = bytearray(data)
    count = 0
    for offset in range(4, len(data), 192):
        packet = data[offset:offset + 188]
        if (int.from_bytes(packet[1:3], "big") & 0x1fff) != 0x100 or not packet[1] & 0x40:
            continue
        pos = 5 + packet[4] if packet[3] & 0x20 else 4
        begin = offset + pos + 1 + packet[pos]
        size = 3 + (int.from_bytes(result[begin + 1:begin + 3], "big") & 0xfff)
        section = result[begin:begin + size]
        assert section[0] == 2 and crc32_mpeg(section) == 0
        if invalidate_crc:
            section[-1] ^= 1
        else:
            registration = section.index(b"HDMV", 12)
            section[registration:registration + 4] = b"TEST"
            section[-4:] = crc32_mpeg(section[:-4]).to_bytes(4, "big")
        result[begin:begin + size] = section
        count += 1
    assert count
    return result


def main(bridge, runtime, ffmpeg):
    with os.add_dll_directory(runtime), tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        original = root / "short.m2ts"
        signal = root / "signal.wav"
        with wave.open(str(signal), "wb") as wav:
            wav.setparams((1, 2, 44100, 0, "NONE", ""))
            wav.writeframes(b"\x01\x34")
        subprocess.run([ffmpeg, "-v", "error", "-i", str(signal), "-f", "lavfi", "-i",
                        "color=c=black:s=96x64:r=5:d=0.24", "-map", "1:v:0", "-map", "0:a:0",
                        "-c:v", "libx264", "-threads:v", "1", "-preset", "ultrafast", "-c:a", "aac",
                        "-threads:a", "1", "-profile:a", "aac_low", "-b:a", "96k", "-mpegts_m2ts_mode",
                        "1", "-f", "mpegts", str(original)], check=True)
        data = original.read_bytes()
        # HDMV assigns PID 0x1100 to the private elementary stream.
        audio = bytearray()
        damaged = bytearray(data)
        for offset in range(4, len(data), 192):
            packet = data[offset:offset + 188]
            assert packet[0] == 0x47
            if (int.from_bytes(packet[1:3], "big") & 0x1fff) != 0x1100 or not packet[3] & 0x10:
                continue
            pos = 5 + packet[4] if packet[3] & 0x20 else 4
            if packet[1] & 0x40:
                assert packet[pos:pos + 3] == b"\0\0\1"
                pos += 9 + packet[pos + 8]
            audio.extend(packet[pos:])
            damaged[offset + pos:offset + 188] = bytes(188 - pos)
        assert len(audio) > 14
        reference = root / "reference.aac"
        reference.write_bytes(audio)
        raw = subprocess.check_output([ffmpeg, "-v", "error", "-f", "aac", "-i", str(reference),
                                       "-c:a", "pcm_f32le", "-f", "f32le", "pipe:1"])
        assert len(raw) == 2048 * 4
        dll = ctypes.CDLL(bridge)
        probe = dll.AveMediaBridge_ProbeToJson
        load = dll.AveMediaBridge_ImportAudioToSession
        for func in (probe, load):
            func.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        report = root / "probe.json"
        assert probe(str(original), str(report)) == 0, "private AAC was not recognized"
        info = json.loads(report.read_bytes())
        assert info["sampleExactLoadingAvailable"] and info["decodedSampleFrames"] == 2048
        assert info["selectedAudioStreamIndex"] == 1
        # Compare PCM decoded by the same shipped library through elementary AAC and M2TS.
        assert load(str(reference), str(root / "aac")) == 0
        assert load(str(original), str(root / "m2ts")) == 0
        expected = (root / "aac/original_f32.bin").read_bytes()
        assert len(expected) == len(raw) and expected == (root / "m2ts/original_f32.bin").read_bytes()
        assert hashlib.sha256(original.read_bytes()).digest() == hashlib.sha256(data).digest()
        for name, payload in (("opaque", damaged),
                              ("other-registration", alternate_registration(data, False))):
            path = root / (name + ".mts")
            path.write_bytes(payload)
            session = root / (name + "-session")
            assert probe(str(path), str(root / (name + ".json"))) != 0, name
            assert load(str(path), str(session)) != 0, name
            assert not (session / "original_f32.bin").exists(), name
        # Without a valid PMT the ordinary demuxer can independently recognize
        # AAC from the PES. Such a discovery cannot use this HDMV table proof.
        broken = root / "broken-program-crc.m2ts"
        broken.write_bytes(alternate_registration(data, True))
        report = root / "broken-program-crc.json"
        probe(str(broken), str(report))
        assert json.loads(report.read_bytes())["decodedSampleFramesSource"] != "mpegts_private_aac_complete_frames"



if __name__ == "__main__":
    main(*sys.argv[1:])
