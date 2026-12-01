"""Verify physical container progress on the existing import callback."""
import ctypes
import hashlib
import json
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys
import tempfile

from ConcurrentAacImports import CancelCallback, Gate
from G711PcmImport import CODES, wave_header
from MatroskaVorbisTrack import Options, Progress, ProgressCallback


class ExtendedProgress(ctypes.Structure):
    _fields_ = [('legacy', Progress), ('offset', ctypes.c_uint64), ('file_bytes', ctypes.c_uint64)]


def run_import(dll, path, session, positioned=True, gate=None, records=None):
    size = path.stat().st_size
    if records is None:
        records = []

    def observe(ptr, _):
        prefix = ptr.contents
        if prefix.size >= ctypes.sizeof(ExtendedProgress):
            tail = ctypes.cast(ptr, ctypes.POINTER(ExtendedProgress)).contents
            records.append((prefix.written_frames, tail.offset, tail.file_bytes, prefix.flags))
        else:
            records.append((prefix.written_frames, 0, 0, prefix.flags))
        if gate and not (prefix.flags & 1):
            gate.observe(prefix.written_frames)

    cancel = CancelCallback(lambda _: int(gate is not None and gate.cancel.is_set()))
    options = Options(ctypes.sizeof(Options), str(path), str(session), ProgressCallback(observe),
                      ctypes.cast(cancel, ctypes.c_void_p))
    code = dll.AveMediaBridge_ImportAudioToSessionGuardedV1(ctypes.byref(options))
    if code == 4:
        assert gate and gate.cancel.is_set() and not list(session.glob('*'))
        assert all(not (flags & 1) for _, _, _, flags in records)
        return None
    error = ctypes.create_unicode_buffer(2048)
    dll.AveMediaBridge_GetLastErrorText(error, len(error))
    assert code == 0, (path, code, error.value)
    valid = [(offset, total) for _, offset, total, _ in records if total]
    if positioned:
        assert len(set(valid)) > 2 and valid == sorted(valid), (path, valid[:8])
        assert all(total == size and offset < total for offset, total in valid), path
        assert records[-1][2] == size, (path, records[-1])
    else:
        assert all((offset, total) == (0, 0) for _, offset, total, _ in records), path
    assert records[-1][3] & 1 and not any(flags & 1 for _, _, _, flags in records[:-1])
    info = json.loads((session / 'audio_info.json').read_bytes())
    with (session / 'original_f32.bin').open('rb') as pcm:
        checksum = hashlib.sha256()
        for chunk in iter(lambda: pcm.read(1024 * 1024), b''):
            checksum.update(chunk)
    result = dict(file=path.name, frames=info['frames'], pcm=checksum.hexdigest(), updates=len(records),
                  distinctOffsets=len(set(valid)), bytes=size, first=valid[0][0] if valid else None,
                  last=valid[-1][0] if valid else None, incomplete=info.get('incompleteAudioReason'))
    print(json.dumps(result), flush=True)
    return result


def main(library, libs, ffmpeg, *extra):
    with os.add_dll_directory(str(Path(libs).resolve())), tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        dll = ctypes.WinDLL(str(Path(library).resolve()))
        dll.AveMediaBridge_ImportAudioToSessionGuardedV1.argtypes = [ctypes.POINTER(Options)]
        if extra:
            for index, name in enumerate(extra):
                run_import(dll, Path(name), root / str(index))
            return
        cases = [('aac.mkv', 'aac'), ('lossless.caf', 'alac'), ('dvd.vob', 'ac3'), ('control.mp4', 'aac')]
        for name, codec in cases:
            subprocess.run([ffmpeg, '-nostdin', '-v', 'error', '-f', 'lavfi', '-i',
                            'sine=frequency=391:sample_rate=48000:duration=8', '-ac', '2',
                            '-c:a', codec, str(root / name)], check=True)
            run_import(dll, root / name, root / (name + '-import'), name != 'control.mp4')
        data = CODES * 32000
        partial = root / 'truncated.wav'
        partial.write_bytes(wave_header('alaw', 1, len(data) + 99) + data)
        rec = run_import(dll, partial, root / 'recovered')
        assert rec['frames'] == len(data) and rec['incomplete'] == 'pcm_extent_mismatch'
        gate = Gate(16384)
        with ThreadPoolExecutor(max_workers=2) as pool:
            blocked = pool.submit(run_import, dll, root / 'aac.mkv', root / 'cancel', True, gate)
            try:
                assert gate.reached.wait(10)
                run_import(dll, root / 'lossless.caf', root / 'peer')
                assert not blocked.done()
                gate.cancel.set()
            finally:
                gate.release.set()
            assert blocked.result(timeout=10) is None and not gate.timed_out


if __name__ == '__main__':
    main(*sys.argv[1:])
