"""Only complete Layer III frames can reach the published PCM at physical EOF."""
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main(bridge_path, runtime, ffmpeg):
    with os.add_dll_directory(runtime), tempfile.TemporaryDirectory() as work:
        root = Path(work)
        dll = ctypes.CDLL(bridge_path)
        load = dll.AveMediaBridge_ImportAudioToSession
        probe = dll.AveMediaBridge_ProbeToJson
        load.argtypes = probe.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        source = root / "source.flv"
        subprocess.run([ffmpeg, "-v", "error", "-f", "lavfi", "-i", "anoisesrc=r=44100:d=1:seed=382",
                        "-ac", "2", "-c:a", "libmp3lame", "-b:a", "128k", str(source)], check=True)
        session = root / "session"
        assert load(str(source), str(session)) == 0
        pcm = session / "original_f32.bin"
        complete = pcm.read_bytes()
        raw = source.read_bytes()
        pos = int.from_bytes(raw[5:9], "big") + 4
        audio = []
        while pos < len(raw):
            size = int.from_bytes(raw[pos+1:pos+4], "big")
            if raw[pos] == 8:
                audio.append((pos, size))
            pos += 15 + size
        frame_bytes = 1152 * 2 * 4
        assert len(complete) == len(audio) * frame_bytes

        def check(name, data, frames, incomplete=False):
            path = root / (name + ".flv")
            path.write_bytes(data)
            j = root / "probe.json"
            if frames:
                assert probe(str(path), str(j)) == 0, name
                if incomplete:
                    authority = json.loads(j.read_bytes())["decodedSampleFramesTrust"]
                    assert authority not in ("authoritative", "aligned_authoritative"), (name, authority)
            rc = load(str(path), str(session))
            if not frames:
                assert rc != 0 and not pcm.exists(), (name, rc)
                return
            assert rc == 0, (name, rc)
            actual = pcm.read_bytes()
            assert actual == complete[:frames * frame_bytes], (name, len(actual) // 8, frames * 1152)
            for filename in ("audio_info.json", "metadata.json"):
                reason = json.loads((session / filename).read_bytes()).get("incompleteAudioReason")
                assert reason == ("truncated_flv_mp3_frame" if incomplete else None), (name, filename, reason)

        p, n = audio[10]
        q, m = audio[11]
        for kept in (12, 1, 2, 3, n - 2, 0):
            check(f"partial-{kept}", raw[:p+12+kept], 10, True)
        check("whole-without-footer", raw[:p+11+n], 11)
        check("unidentified-next-tag", raw[:p+9], 10)
        check("no-complete-frame", raw[:audio[0][0]+24], 0)
        short_tag = raw[p:p+1] + (13).to_bytes(3, "big") + raw[p+4:p+24] + (24).to_bytes(4, "big")
        check("interior-invalid-frame", raw[:p] + short_tag + raw[q:], 0)
        check("complete-tag-invalid-frame", raw[:p] + short_tag, 0)
        for kept, declared in ((0, 8), (1, 24), (2, 28), (3, n-2)):
            changed = raw[:p+1] + declared.to_bytes(3, "big") + raw[p+4:p+12+kept]
            check(f"impossible-length-{kept}", changed, 0)
        # Two full frames can occupy one FLV tag. Keep its first frame if the second is cut.
        assert q == p + n + 15
        combined = raw[p:p+1] + (n+m-1).to_bytes(3, "big") + raw[p+4:p+11+n] + raw[q+12:q+11+m]
        check("multi-partial", raw[:p] + combined[:11+n+12], 11, True)
        check("multi-on-frame-boundary", raw[:p] + combined[:11+n], 11, True)
        check("multi-complete", raw[:p] + combined, 12)
        first = int.from_bytes(raw[5:9], "big") + 4
        assert raw[first] == 18
        metadata = raw[first:first + 15 + int.from_bytes(raw[first+1:first+4], "big")]
        suffix = metadata * 1024
        check("metadata-suffix", raw[:p] + suffix, 10)
        check("unreported-after-metadata", raw[:p] + suffix + raw[p:p+12], 10, True)


if __name__ == "__main__":
    main(*sys.argv[1:])
