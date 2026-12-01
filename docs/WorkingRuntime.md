# Accepted runtime and development checkout

## Container read progress during import, 2026-12-01

The [runtime receipt](../tools/runtime/accepted-runtime-20261201-source-packet-progress.json)
pins Bridge source `d7c04327`. During a sequential import, the progress callback
can report the byte offset of the selected audio packet and the size of the
open file. AveVoice uses this to show progress while the waveform is deferred.
The offset comes from packets already sent to the decoder. Some VOB packets
have no position, so progress holds until the next positioned packet. Import
completion and the number of decoded audio frames are reported separately.

The nine tests listed in the receipt were rerun against the packaged DLL.
Traces from Matroska/AAC, CAF/ALAC, VOB/AC-3 and AIFF/PCM are in the snapshot.
The 72-byte legacy callback prefix, 28 export names and ordinals, and four
FFmpeg DLL identities match the [previous release](../tools/runtime/accepted-runtime-20261130-g711-avi-pcm.json).

## G.711 in WAV and AU, and PCM in AVI, 2026-11-30

The [runtime receipt](../tools/runtime/accepted-runtime-20261130-g711-avi-pcm.json)
pins Bridge source `768e164b`. A proven cut in the selected audio now preserves
every complete sample frame and records `pcm_extent_mismatch`. A complete AVI
movie with a truncated classic seek index can still be read in full. In G.711
RF64, a terminal alignment byte counted by the muxer is excluded when the
physical layout and sample counts identify it. [Frame-count policy](AveMediaBridge_FrameCountPolicy.md#g711-in-wav-and-au-and-native-pcm-in-avi)

Qualification covered 704 G.711 imports, 878 AVI PCM imports and 168 additional
AVI imports using partially truncated indexes on files from the reference corpus. The three 40-minute
G.711 controls matched the reference PCM in full. All 28 public exports and
their ordinals and the four FFmpeg libraries match the
[preceding runtime](../tools/runtime/accepted-runtime-20261130-aifc-pcm.json).
The clean main build and the pinned DLL each passed 40 available Release
tests. Nine tests require historical media absent from this checkout. The
standalone reader demux test also passed all 12 checks on a generated AAC/M4A
with its index at the front. Test target linkage is recorded at `5ef39255`.

## Native 16-bit AIFF-C and AIFF block padding, 2026-11-30

The [runtime receipt](../tools/runtime/accepted-runtime-20261130-aifc-pcm.json)
pins Bridge source `d31757d3`. AIFF-C with mono or stereo 16-bit PCM tagged
`NONE` or `sowt` retains complete frames when the verified sound block
disagrees with the header. The editor reports a partial import and preserves
that warning in the saved project's audio information. For block-aligned
AIFF and AIFF-C, the declared audio end excludes any trailing padding.
[Frame count and fallback policy](AveMediaBridge_FrameCountPolicy.md#native-16-bit-pcm-in-aiff-rf64-wave64-and-caf)

Qualification covered 424 imports, both byte orders, interrupted imports
and 15 GUI Save As/Open round trips. On 897 short fixtures from 69 profiles,
the import results and decoded PCM matched the preceding production build.
In the final cold-HDD pair for a 40-minute AIFF-C recording,
the first waveform appeared at 0.41 s with this runtime and 10.13 s with
the preceding runtime. Both reached Ready in about 14 seconds. The four
FFmpeg DLLs and the 28 public C export names and ordinals match the
[previous snapshot](../tools/runtime/accepted-runtime-20261130-native-pcm-extent.json).

## Native PCM extent in AIFF, RF64, Wave64 and CAF, 2026-11-30

The [runtime receipt](../tools/runtime/accepted-runtime-20261130-native-pcm-extent.json) pins
Bridge source `15c6d87d`. For supported native 16-bit mono and stereo
streams, the importer can derive the audio frame count from the physical PCM
data block before decoding. For these verified layouts, truncated data and inconsistent declarations
preserve the complete PCM frames and emit `pcm_extent_mismatch`.
In an unverified Wave64 layout with a vendor chunk and no explicit frame
count, a recording cut short on a complete frame can still open without
a partial-import warning. This also occurs with the preceding runtime.
[Frame count and fallback policy](AveMediaBridge_FrameCountPolicy.md#native-16-bit-pcm-in-aiff-rf64-wave64-and-caf)

On five 40-minute sources, the first progressive waveform appeared in
0.30–0.39 s in the Windows application. All five matched the reference PCM
and final view. The same runtime preserved expected frame counts and hashes
on 69 short inputs. The Release test suite passed 38 cases and skipped nine
requiring external historical fixtures. All four FFmpeg binaries and the 28
public C export names and ordinals match the
[previous runtime](../tools/runtime/accepted-runtime-20261130-ogg-opus-crc.json).

## Rejected Ogg Opus audio pages, 2026-11-30

The [runtime receipt](../tools/runtime/accepted-runtime-20261130-ogg-opus-crc.json)
pins Bridge source `cf93e0dd`. A confirmed checksum failure on a selected audio
page sets the partial-import reason `corrupted_ogg_opus_audio_page`. When the
selected audio gap is proven and its cause is ambiguous, the importer uses the
existing missing-audio reason. The decoder supplies all surviving PCM. See the
[identification criteria and limits](AveMediaBridge_FrameCountPolicy.md#incomplete-ogg-opus-audio).

Qualification compared 33 inputs with and without a probe against a standalone
decoder. It covered first and final audio pages, payload and checksum errors,
two consecutive damaged pages, multi-stream and chained recordings, ambiguous
stream IDs, reordered pages and valid duplicates. On a 40-minute healthy Opus
file, the packet observer read zero additional bytes. The release test suite
passed 37 cases and skipped nine requiring external historical fixtures. Three
targeted tests also passed. All 28 ABI exports and ordinals and the four FFmpeg
libraries match the [preceding release](../tools/runtime/accepted-runtime-20261130-short-aac-ogg-opus.json).

## Short HDMV AAC and Ogg Opus, 2026-11-30

The [runtime receipt](../tools/runtime/accepted-runtime-20261130-short-aac-ogg-opus.json)
pins the combined source `85830c95`. If normal track selection fails for a short HDMV
transport, the importer can recognize AAC from consistent program tables and complete
audio frames. All 34 previously rejected recordings opened with the expected 2048
frames per channel in both the probe and the decoded output. Across 333 intact
transport fixtures, direct import and import after a probe returned the expected PCM.

A protected local path can reuse verified Ogg Opus length. During import the bridge
checks suspicious boundaries in the selected audio stream. A proven missing audio
page yields the decoded PCM and a partial-import reason. For 29 Ogg inputs both
import paths matched the standalone decoder. All nine known page removals on the selected
track yielded the reason. A present page with an invalid CRC can still be discarded
silently by FFmpeg. When loss is immediately before the final page, the original end
trim can be unknowable.

The merged Release DLL passed 37 CTests and six targeted repeat tests. Nine tests
skipped for unavailable historical media. The 28 public C exports and their ordinals,
and all four FFmpeg DLL hashes, match the
[previous release](../tools/runtime/accepted-runtime-20261130-ts-aac-recovery.json).

## Selected AAC recovery in TS, M2TS and MTS, 2026-11-30

The [runtime receipt](../tools/runtime/accepted-runtime-20261130-ts-aac-recovery.json) pins Bridge `5b6c233d`.
The streaming importer observes selected AAC transport integrity as it reads. A proven
incomplete tail or a lost packet starts verified recovery on the same input. The importer
compares the already submitted prefix and emits each proven complete frame once.
It reports the reason for partial import. When it cannot establish safe frame boundaries,
it returns an error. A timestamp jump or the filename suffix alone does not prove audio loss.

The native bench covered 110 scenarios on 76 distinct inputs, including 16 formerly silent
partial imports. All 107 opened documents matched the reference audio and final length.
Two damaged sources lacked an identifiable next boundary. One separate intact short
private-data stream remained unsupported. The main-source build and qualified library
passed 34 available Release tests each. Nine historical fixtures were unavailable.
The 28 C export names and ordinals and all four FFmpeg DLLs match the previous release.

## Selected FLV/MP3 frame recovery, 2026-11-29

The [accepted runtime](../tools/runtime/accepted-runtime-20261129-flv-mp3-prefix.json) uses Bridge `e2520619`. When a file ends inside a selected MP3 frame, the streaming importer keeps all preceding complete frames and records `truncated_flv_mp3_frame` in both session reports. A terminal FLV tag can contain several complete MP3 frames. A partial first frame yields no document. Damage inside the stream or conflicting frame and tag lengths fails the import. The 28 C export names and ordinals match the previous runtime. The four FFmpeg DLLs are byte-identical.

The five original damaged examples recovered 264,960 stereo frames each, matching the complete source prefix byte for byte. Native AveVoice also covered short mono streams, frame-boundary lengths, the 40-minute stereo file and damage on an unselected stream. Both the released DLL and the main-source rebuild passed the available Release tests.

## Optional loading waveform for fresh media imports, 2026-11-29

The [runtime receipt](../tools/runtime/accepted-runtime-20261129-deferred-waveform.json)
pins the qualified Bridge built from `48432cf`. The four FFmpeg libraries match the
[previous DVD AC-3 release](../tools/runtime/accepted-runtime-20261125-vob-ac3-integrity.json).
A probe flag identifies Matroska AAC tracks that qualify for a separate loading-scale
scan. A bounded CAF/ALAC query checks the existing packet-table prerequisites through
the pinned source handle. AveVoice can then start decoding and display the final
waveform at the actual decoded length. The ordinary audio presentation and completion
checks still run. On the tested 40-minute CAF/ALAC and VOB/AC-3 files the decoder
retained its own packet scan.

The Matroska importer also rejects a physical end of file that provably falls inside
a block of the selected AAC track. A cut after the last complete audio packet can
still open with the full audio. The runtime retains the previous 27 named C exports
and adds `AveMediaBridge_CafAlacLoadingExtentScanEligibleV1`.

Qualification included the full PCM and final timeline of the 70,286,336-frame
stereo MKV, short files with different lengths, and interruption and resumption
in the Windows application. Release CTest passed 31 tests on the main checkout
build and also on the pinned runtime. Nine tests require unavailable historical fixtures.

## Selected DVD AC-3 audio integrity, 2026-11-25

The [runtime receipt](../tools/runtime/accepted-runtime-20261125-vob-ac3-integrity.json)
pins Bridge `fde3ebb` and the four FFmpeg libraries from the
[MOV PCM release](../tools/runtime/accepted-runtime-20261125-mov-pcm-index.json).
The streaming importer checks AC-3 frame sizes and both checksums in the selected
DVD audio track as it decodes. It also checks whether a readable packet header
declares selected audio beyond the physical end of the final DVD sector.
This catches an incomplete frame even when the decoder would conceal the loss
by emitting all 1536 samples. The ordinary packet scan and the 27 exported
functions retain their previous contracts.

Qualification covered 64 VOB files, ten recordings with byte-swapped AC-3
and four additional checksum cases. The correct selected audio opened even
when only another track was damaged. In three warm Windows pairs on the same
40-minute VOB and AveVoice executable, the median first visible waveform went
from 0.593 to 0.599 seconds and median time to Ready went from 6.015 to 6.086.
Release CTest passed 31 tests and skipped nine requiring historical media.

## Indexed PCM in MOV, 2026-11-25

The [runtime receipt](../tools/runtime/accepted-runtime-20261125-mov-pcm-index.json)
pins Bridge `8712f40` and the four FFmpeg libraries from the indexed ALAC release.
A classic MOV with one supported mono or stereo fixed-width PCM track can
establish its sample count from the local track tables. The importer verifies
frame size, timing and physical coverage. For a single sample-accurate edit it
reads the selected ranges from the same open source and sends them to the PCM
decoder. This preserves an edit consisting only of the last sample, even when
the demuxer groups it with discarded samples. Missing selected audio fails the
import. Ambiguous edits and unsupported layouts retain the existing packet checks.

Qualification covered 217 MOV cases and 897 short files across 69 format
profiles. The independent PCM check for the 40-minute stereo MOV covered
105,840,000 frames. Release CTest passed 31 tests and skipped nine that require
external media. The [preceding release](../tools/runtime/accepted-runtime-20261125-alac-index.json)
remains available.

## Indexed ALAC import, 2026-11-25

The [runtime receipt](../tools/runtime/accepted-runtime-20261125-alac-index.json)
pins the Bridge built from `203b5aa`. One local mono or stereo ALAC track in a
classic MP4, M4A or MOV can establish its exact native sample count from the
track's sample tables before decoding. A single edit starting at zero can
round up to the next movie tick if its headers agree and the overhang is
under one millisecond. Each decoded block must start at the indexed sample
and the final frame count must agree. Ambiguous timing uses the existing
packet checks. Missing selected audio produces an import error.

The qualified FFmpeg 7.1.4 decoder accepts verbatim 32-bit stereo ALAC
blocks by applying the prediction-width check only to compressed blocks.
The `-AlacVerbatim32` build of `tools/export/BuildExportRuntime.ps1` supplies
`avcodec-61.dll`. The [previous runtime](../tools/runtime/accepted-runtime-20261124-aac-index.json)
supplies the other three FFmpeg libraries. The snapshot maps each library
to its corresponding full source archive and compiler configuration.

The ordinary import regression covers full blocks, one-, two- and three-sample
tails, mono and stereo, and rejection of incomplete data. Valid 32-bit
verbatim samples matched their expected Float32 conversion. A separate matrix
covers short ALAC recordings, edits, packet boundaries and fallback in all
three containers. With the five pinned binaries, Release CTest passed 30
tests and skipped nine that require external historical media.

## Indexed AAC-LC import, 2026-11-24

The [runtime receipt](../tools/runtime/accepted-runtime-20261124-aac-index.json)
pins the Bridge built from `10a024a1395299e30aa4c09a9321e8707a435959` and the
four FFmpeg DLLs from the RIFF PCM release. For a supported AAC-LC track in
a classic MP4-family file, the Bridge verifies the sample tables and edit
against the selected stream. A matching index supplies the presentation length
without a packet prescan. Ambiguous edits keep the packet-based policy.

A missing final packet can look like normal EOF to the decoder. If the
selected AAC index points beyond the available bytes, the Bridge reports the
missing audio or explains that its completeness could not be confirmed.
The indexed fast path also checks the decoded frame count before end trimming.
Closing a loading document removes its partial session.

In the Windows GUI the two concurrent imports produced 70,286,304 and
105,840,000 frames per channel, with the same PCM and timeline as the
individual imports. Canceling one of two imports of the same source left the
other session intact. The Bridge suite passed 28 tests and skipped nine that
require the historical external corpus. The previous
[RIFF PCM receipt](../tools/runtime/accepted-runtime-20261124-riff-pcm.json)
remains available.

## Fixed-width RIFF PCM budget, 2026-11-24

The [five-file receipt](../tools/runtime/accepted-runtime-20261124-riff-pcm.json)
contains the Bridge built from `49fd515717268581acb3a2d6242402b8aec2ec29` and
the same four FFmpeg binaries as the preceding import-boundaries snapshot.
During import a verified mono or stereo RIFF/WAVE payload can establish the
PCM presentation budget from the first 4 KiB and the physical file size.

The 240 combinations of sample format, channel count, length and layout
matched every expected PCM byte. Nine additional layouts exercised fallback
or refusal, including truncated data, conflicting lengths and RF64. Across
897 short inputs the probe and import results matched the preceding release.
The Release CTest suite passed 25 tests and skipped nine requiring historical
external fixtures. The snapshot contains the exact source archive, all runtime
dependencies, build logs, corpus results and CTest XML. Deployment to the
editor is qualified separately.

## Import boundaries and verified loading scales, 2026-11-24

The [five-file receipt](../tools/runtime/accepted-runtime-20261124-import-boundaries.json)
pins the Bridge built from `86940232f771d74662d6fc97d331117a3a7871fa` and the
FFmpeg 7.1.4 runtime. The new format DLL preserves both ends of a short Opus
packet, reads one-tick ALAC in MOV and recognizes complete short elementary
AAC and Dolby streams. Bridge checks weakly detected elementary audio for
decode errors. It measures qualified DVD VOB/AC-3 and FLV/MP3 loading scales
from the selected audio while decoding the stream through EOF.

The snapshot under `out/runtime-baselines/2026-11-24-import-boundaries/` contains
the exact Bridge Git archive and full corresponding FFmpeg sources for both builds.
The new `avformat-61.dll` uses the five-patch `-ShortPacketImports` recipe.
The original candidate-002 provides the codec, utility and resampling DLLs.
The receipt maps each library to its source archive and build manifest. The
snapshot includes the upstream Xiph archives, private patch, licenses and notices.

All 897 short cases produced the expected import results. For 124 medium
files the decoded PCM matched the saved hashes. The three new regression
suites also passed against the five files in the snapshot. The Release CTest
run passed 24 tests and skipped nine suites requiring external fixtures.

## Pinned CAF/ALAC sample counts, 2026-11-23

The optional CAF export summed all ALAC packets in the 40-minute stereo corpus
file and returned 105,840,000 frames per channel. The same pass established
the source SHA-256. Qualification covered short mono and stereo recordings,
short interior packets, six headers crossing input blocks and the ordinary
fallback for unsupported edit, trim and packet layouts. The inspector passed
40 cases. The importer matched the expected PCM across 29 short files.

The [five-file receipt](../tools/runtime/accepted-runtime-20261123-caf-alac.json)
records the new Bridge DLL with the same four FFmpeg DLLs. Its snapshot
contains the source archive, inspection and import results, export-name check
and Release CTest log. Twenty-one tests passed. Nine existing suites require
separate external fixtures.

## Video track inventory, 2026-11-23

The quick probe reports whether the bundled decoder found a video stream
without the attached-picture disposition. A Matroska MJPEG movie returned true.
An AAC file with an attached JPEG, an AAC file with subtitles and a file with
two audio streams all returned false.

The [five-file receipt](../tools/runtime/accepted-runtime-20261123-matroska-video-track.json)
records the Bridge and the same four FFmpeg DLLs. Its snapshot includes the
source archive, Release test log and comparison of all 73 corpus probes.
The previous JSON fields matched apart from elapsed scan times. Twenty tests
passed and nine required unavailable external fixtures.

## Matroska AAC import with a longer picture track, 2026-11-23

The previous Bridge rejected a short stereo AAC track when the movie duration
implied approximately 97 GB of decoded audio on a volume with less space
available. The updated Bridge opens the same audio even when the pictures span
that interval. The decoded PCM matched the reference byte for byte. An
audio-only Matroska control retained its disk-space check.

The [five-file receipt](../tools/runtime/accepted-runtime-20261123-matroska-aac-disk.json)
records the Bridge and the four previously qualified FFmpeg DLLs. The snapshot
under `out/runtime-baselines/2026-11-23-matroska-aac-disk/` includes the source
archive, the original refusal, the Release CTest report and the probe comparison
for 73 files. Twenty tests passed. Nine tests require separate external fixtures.

## Selected Vorbis audio in Matroska and WebM video, 2026-11-23

The bounded probe measures native Vorbis packet overlap for the initial waveform
width in small mono/stereo videos. Six stereo fixtures with short and long video
tracks produced the same respective audio extents of 44,736, 882,368 and 2,646,720
frames. The writer reads all PCM through EOF. A selected-track duration tag may
provide progress for larger files. Testing included a file with 44,608 audio
frames whose tag implied more than 120 GB of output; both import APIs wrote
the actual samples.

The [five-file receipt](../tools/runtime/accepted-runtime-20261123-video-audio-extent.json)
identifies the qualified Bridge DLL and the four previously qualified FFmpeg
DLLs. The staging snapshot at `out/runtime-baselines/2026-11-23-video-audio-extent/`
includes the exact source archive, six probe comparisons and the Release CTest
log. Twenty tests passed. Nine historical tests skipped unavailable external
fixtures. The previous runtime snapshot is preserved.

## Extended Ogg Vorbis length verification, 2026-11-23

When the bounded check of an audio-only Vorbis file exhausts its budget, AveVoice
can request a cancellable sequential check on a pinned source. The prepared
reader then imports from that same source. At qualification the files with a
large comment and with 32 chained streams reached Ready, with all 48,011 and
193,538,144 frames respectively compared to Xiph. Corrupt tails, unsupported
channel changes, and cancellation were also checked.

The [runtime receipt](../tools/runtime/accepted-runtime-20261123-vorbis-extended.json)
records the new Bridge DLL and the four FFmpeg DLLs from the previous runtime.
`out/runtime-baselines/2026-11-23-vorbis-extended/` contains the verified five
files, a Git archive of the exact Bridge source commit, and qualification results.
The full CTest run recorded 18 passes and 9 skipped corpus-dependent tests.

## Chained Ogg Vorbis, 2026-11-23

The [runtime receipt](../tools/runtime/accepted-runtime-20261123-vorbis-links.json) pins
the new Bridge and the four previously shipped FFmpeg DLLs. The Bridge includes
the private Xiph code described in the [build instructions](../third_party/xiph/README.md).
The archived package, source and qualification results are under
`out/runtime-baselines/2026-11-23-vorbis-links/`. The short-Vorbis runtime below is retained.

The selected audio-only Ogg path verifies logical stream boundaries before import.
On the short mixed-rate regression it imports all 48,044 document frames. Two guarded
imports exceeding 2 GiB matched the qualified full PCM hashes. Native single-link
six-channel audio is supported, including very short files. A switch from stereo to
5.1 during a chain produces an explicit refusal. Files that exhaust the quick probe
also receive a distinct refusal. This includes a previously importable single-link
file with a 1.4 MB comment. No partial document is published in that case.

## Short Vorbis streams, 2026-11-22

The [five-file receipt](../tools/runtime/accepted-runtime-20261122-vorbis.json) identifies the Product runtime for short Ogg, OGA and OGV files. It uses the previously qualified Bridge, codec, resampler and utilities, plus a full MSVC build of the Ogg demuxer. The demuxer accounts for initial Vorbis overlap when the first audio packet is on the final audio page, including packets spanning multiple lacing segments. Exact packet boundaries keep the terminal duration and trim consistent with the decoded signal.

The exact set is archived under `out/runtime-baselines/2026-11-22-short-vorbis/` with qualification evidence. Rebuild FFmpeg with `tools/export/BuildExportRuntime.ps1 -Archive <ffmpeg-7.1.4.tar.xz> -LabRoot <lab> -OutputRoot <new-directory-under-lab> -ShortVorbis`. The build manifest records the original archive, the Matroska and Vorbis patches, compiler and configuration. Packaging selects the new `avformat-61.dll` and verifies the other four runtime files against the previous receipt. The earlier MKV snapshot is retained. The CTest `short_vorbis_import` generates single-page and multi-page versions of identical compressed audio, then checks every PCM frame at five lengths in each container.

## Combined Matroska AAC source inspection, 2026-11-22

The accepted DLL exports `AveMediaBridge_InspectMatroskaAacSourceV1`. On an eligible video MKV it hashes the pinned file while proving the selected AAC-LC track's frame count. It publishes both values only after checking the relevant CRCs, track mapping, continuity and physical EOF. If stronger existing evidence applies or the scan cannot establish the result, the caller uses its ordinary import path. Cancellation and non-success leave the output arguments untouched. [Five-file receipt](../tools/runtime/accepted-runtime-20261122.json)

The exact qualified DLL and four FFmpeg libraries are archived under `out/runtime-baselines/2026-11-22-combined-mkv/`. Its evidence directory contains the original Release build log and cache, an archive of the exact sources used, per-file qualification results, and the tests from the production source checkout. The 175-file source archive is identified in the receipt. With line endings normalized, 102 of its 103 files under `src/` and `include/` match the recorded production source commit exactly. The remaining public header differs only in its description of the optional export. The production build includes that export by default. The earlier qualification build enabled it explicitly with the same compiler, linker inputs for the new files, and pinned FFmpeg package.

At qualification, the user recording contained 70,286,336 decoded frames per channel. A generated positive control and a copy missing one interior AAC block exercise the combined proof and clean fallback. The regression test recalculates the cluster CRC on the edited fixture, so the missing interval still has to be detected. It also checks cancellation, independence of the file cursor, and SHA-256 against a separate reader. The complete Release CTest run passed 18 tests and skipped nine historical external-fixture suites. Previous October and November 18 runtime snapshots are retained.

## Guarded progressive imports, 2026-11-18

The five production file sizes and SHA256 hashes are recorded in [accepted-runtime-20261118.json](../tools/runtime/accepted-runtime-20261118.json). The Bridge DLL was built from `3394d2a95dcc05755efa444b9ff6fc07cc1eaf60` with the external FFmpeg 7.1.4 `candidate-002` package. All four FFmpeg DLLs retain their October hashes. The output layout is `AveVoice/build/product/Release/Modules` and `Lib/ffmpeg`.

For a fresh editing workspace a consumer may explicitly request the guarded path or reader import entry point. On supported local NTFS a read of `AveMediaBridge_GuardedPcmFileIdV1` on the import callback thread identifies the current append-only file. The caller must pin and check the matching file handle, consume only committed frames, and verify the final identity and byte count before adopting a progressive fingerprint. A missing identity requires reading the completed file. The existing path and reader import APIs retain their original output contract.

Qualification compared the October DLL directly with this DLL on the same stereo AAC/MP4. Probe JSON, both import sidecars and all 768,000 PCM bytes matched exactly. A 2,048-frame Float32 WAV export preserved the format and every sample, including values above unity. A pre-existing change in the development branch (`b4a37ad`) omits the generated encoder metadata from the WAV container. Import and export smoke tests ran with the four pinned FFmpeg libraries. The native guard regression test covers cancellation, a nested legacy import, an occupied output name, write access after close and exact PCM samples. Additional Windows probes checked write access in a second process before and after writer close and exercised the guarded reader on real media.

The previous five-file baseline remains available under `out/runtime-baselines/2026-10-27-working/`. The new local five-file snapshot follows the same layout under `out/runtime-baselines/2026-11-18-guarded/`.

## October 2026 runtime and preserved backups

On 2026-10-27 the user accepted the currently working AveVoice runtime. The user subsequently requested that the existing development state from `AveMediaBridge_audio_export` continue under the ordinary `AveMediaBridge` folder name, after complete backups, with the deployed runtime left unchanged.

### October binary set

[`accepted-runtime-20261027.json`](../tools/runtime/accepted-runtime-20261027.json) records the sizes and SHA256 hashes of exactly five files: `Modules/AveMediaBridge.dll` and the four FFmpeg DLLs under `Lib/ffmpeg`, relative to `AveVoice/build/product/Release`.

The October Bridge hash starts with `B26FB5CB`. Its historical source reference is `b293466`; the installed binary hash is authoritative. A newer commit or a successful rebuild does not automatically replace this accepted binary set. The FFmpeg set is the existing qualified 7.1.4 `candidate-002` runtime with Float32 WAV export support.

A verified local copy is kept in this checkout at `out/runtime-baselines/2026-10-27-working/`, using the same `Modules/` and `Lib/ffmpeg/` layout, with a copy of the manifest. This directory is ignored by Git. Preserve it during local artifact cleanup; do not commit its binaries.

The manifest and its copied snapshot remain unchanged. Its `development` fields describe the checkout and source checkpoint when the runtime was pinned; the current development location is specified below.

## Development workflow

- Make future changes in `AveMediaBridge`, on `main`. The transferred development checkpoint is `e3f1c2a` (production source checkpoint: `b4a37ad`), with no additional production-code changes during the folder transfer. The October baseline retained the previously deployed binary at the time of that transfer.
- The former `codex/audio-export` branch is retained as a history checkpoint. Its separate working folder is retired after verification. Complete archives of both original folders, including hidden Git metadata, local binaries, and build outputs, are kept at `out/workspace-backups/layout-20261027/`; per-file inventories and archive hashes accompany them. Preserve these ignored local backups.
- Build and test locally. Do not copy a development DLL or FFmpeg libraries into AveVoice as part of routine build, testing, or folder cleanup.
- Replacing the accepted runtime requires a new explicit user request. Before an authorized replacement, retain the accepted five-file set and verify the candidate against the user's actual import/export workflow.
- Do not change the accepted manifest merely to match a new build. A changed baseline must record a separately accepted runtime.

The AveVoice executable is outside this five-file baseline and is not included in the local snapshot.

## Local development build

For a build against the short-Vorbis runtime, use the headers and import libraries under the completed FFmpeg build's `install/`. Populate the SDK's `bin/` with the four FFmpeg DLLs from the accepted snapshot when qualifying the exact shipped set. Configure a fresh Bridge build with that SDK from the repository root:

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DAVEMEDIABRIDGE_FFMPEG_ROOT="<qualified-ffmpeg-sdk>"
cmake --build build --config Release
cmake -E env AMBE_EXPECT_FLOAT_WAV=1 ctest --test-dir build -C Release -j1 --output-on-failure
```

The former CMake cache is preserved with the full backups. Generated files containing the old absolute source path are not reused. The optional reader laboratory roots remain empty because that historical corpus is unavailable; available container and reader-media-facts fixtures can still be configured independently. None of these commands invokes AveVoice deployment.
