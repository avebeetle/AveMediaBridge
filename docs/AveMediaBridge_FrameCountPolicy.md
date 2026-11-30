# AveMediaBridge Frame Count Policy

Status: production behavior to preserve during refactor.

## Why This Exists

AveVoice progressive waveform loading needs a stable full-file frame space while import chunks arrive. A fast probe frame estimate that later differs from final decoded PCM frames can cause visible Loading/Ready shrink, growth, or rebuild.

AveMediaBridge therefore classifies `decodedSampleFrames` by trust:

- `authoritative`: accepted as final decoded frame count;
- `aligned_authoritative`: accepted as frame-count evidence that aligns with final decoded geometry;
- `unsafe_estimated`: useful as a provisional Loading/layout estimate, but not final truth;
- `unknown`: no usable count.

The probe JSON keeps both the frame count and its policy evidence so AveVoice can distinguish final authority from provisional extent.

## JSON Fields

Probe JSON frame-count fields include:

- `decodedSampleFrames`
- `decodedSampleFramesKind`
- `decodedSampleFramesTrust`
- `decodedSampleFramesSource`
- `decodedSampleFramesBeforeCorrection`
- `decodedSampleFramesBeforeGaplessCorrection`
- `packetPtsSpanFrames`
- `packetDurationSumFrames`
- `packetFrameCountCandidateUsed`
- `frameCountPolicyReason`
- `skipSamplesStart`
- `skipSamplesEnd`
- `skipSamplesTotal`
- `gaplessCorrectionApplied`
- `gaplessCorrectionSource`
- `gaplessCorrectedDecodedSampleFrames`

These fields are additive compatibility data. Do not remove or rename them without coordinating AveVoice.

The optional top-level Boolean `hasVideoTrack` reports whether the discovered
streams include a video track without the attached-picture disposition. A cover
image may appear as `video` in the `streams` list while this flag is false. Older
probes and results without a stream inventory omit the field.
The result describes the bundled FFmpeg stream inventory. For example, this
audio-oriented build reports audio streams only in the MPEG-PS and VOB samples
50 and 51, where a full FFmpeg build also identifies MPEG-2 video.

## Authoritative Versus Provisional

Authoritative decoded frame counts are exact enough to define final source length. AveVoice should not align them upward or replace them with duration-derived estimates.

Unsafe estimates may still be useful for progress UI or provisional Loading layout. They must not be presented as final-compatible frame counts.

Coverage is always driven by real decoded chunks. The policy never creates fake silence, fake samples, or artificial right-tail audio.

### Very short HDMV recordings with unlabeled AAC-LC

If ordinary FFmpeg audio discovery finds no track, the path-based probe and
streaming importer can examine a seekable HDMV transport with 192-byte packets,
up to 64 KiB. The current, single-program PAT/PMT and their checksums must
agree on one descriptor-free private stream. Each of at least two and at most
64 complete AAC-LC units from its PES packets must decode strictly to 1024
samples at a consistent rate and mono or stereo channel count. Discontinuity
with proven loss, an incomplete last unit, ambiguous private streams and
conflicting registration do not establish this evidence.

When accepted, the probe's exact extent uses the counted decoded units. The
normal importer verifies its actual physical and written frame counts against
the same evidence. A file recognized by ordinary stream selection retains
its existing route. This fallback does not change the original file or guess
AAC from an interior sync pattern.

### CAF with Apple Lossless packets

The optional pinned-source CAF inspector can establish the initial scale during the
ordinary SHA-256 pass. For supported mono and stereo ALAC layouts it checks the
CAF audio description, magic cookie, packet table and data boundaries. It sums
the decoded frame counts from **every** packet header. An explicit short packet
can occur anywhere in the stream. A nominal count multiplied by packet capacity
can overstate the decoded length even in a 40-minute recording.

The bounded metadata lookup accepts unedited data with zero priming and remainder.
If the layout is unsupported, the caller uses its existing estimate and the importer
still decodes through EOF. A late rejection after the source hash has finished
can return that hash alone. See the C ABI in
[`AveMediaBridgeSourceInspectApi.h`](../include/AveMediaBridge/AveMediaBridgeSourceInspectApi.h).

## Exact Packet Presentation Evidence

A complete shared demux traversal may establish a stronger initial authority than rounded container duration metadata when all of the following are known in one sample domain:

- every selected packet contributes a known codec-frame sample count;
- packet and gapless accumulators both reach EOF without warnings;
- initial skip and terminal discard come from FFmpeg/container gapless evidence;
- checked subtraction leaves a positive presentation frame count.

The resulting `exact_packet_presentation` count is the physical codec-frame sum minus authoritative leading skip and terminal discard. Raw duration-derived frames remain in `decodedSampleFramesBeforeCorrection` for provenance. Incomplete scans, unknown zero padding, conflicting evidence, and arithmetic boundary failures remain provisional.

Packet timing and gapless metadata continue to use independent accumulators fed by one physical reader loop. The exact count controls the initial Loading presentation extent; codec skip is still applied only by FFmpeg during decode.

Exact resolution is evaluated after that shared traversal whenever both evidence
components were already collected. Preliminary codec-parameter padding may
request the traversal, but it is not an eligibility gate after packet side data
and sample-exact terminal duration evidence are available. Accepted exact
authority takes precedence over legacy packet-count estimates; rejected or
incomplete evidence retains the existing provisional and typed-reconcile paths.

## Current Codec And Container Rules

### Matroska video with AAC audio

When only the movie duration is known, the native importer can use it for
progress. It checks actual PCM writes as usual. A longer picture track cannot
cause a disk-space refusal for the selected audio based on that duration.
An independently established audio estimate retains its usual preflight checks.

### Matroska/WebM video with Vorbis audio

For a seekable file up to 1 MiB with a finite, complete Matroska segment, one video
track and one mono/stereo Vorbis track, the probe may count the selected packets
using the native Vorbis overlap sizes. The first packet primes the decoder.
The pass accepts millisecond timestamps starting at zero, continuous to within
one tick, without packet side data, padding, discarded packets or codec changes.
It stops after 16,384 demuxed packets or 120 seconds of selected audio. On a
clean EOF, `matroska_vorbis_packet_presentation` supplies the Loading extent.

The probe owns this demuxer. Import opens a fresh reader, decodes through EOF
and publishes actual PCM, including its final frame. The packet count cannot
be used as a decoder trimming or padding budget, even if the probed packets
and the output of a damaged stream differ.

For inputs outside the scan bounds, a selected stream duration takes priority.
If only the movie duration is available, a canonical zero-origin
`DURATION` tag on the selected audio track supplies a provisional estimate
(`selected_track_duration_tag_estimate`). Neither this tag nor the whole
movie duration can gate free disk space in this two-track profile. A valid tag
can supply progress even if its declared size exceeds available disk space.
Import preflight reads the metadata without consuming packets. Actual PCM writes
still report disk errors.

### Audio-only Ogg Vorbis

For an Ogg input with one selected Vorbis stream, the initial probe checks the
constituent logical streams against the open media handle. The final granule
of one logical stream cannot establish the length of a concatenation. When
sample rates differ, the result is the accumulated duration rounded at link
boundaries in the document's output sample rate. Its JSON authority source is
`ogg_vorbis_link_presentation` and its domain is `document_samples`.

A single link with a verified ordinary start, matching native shape and exact
frame count keeps the FFmpeg decoder. A single multichannel link whose first
audible page also ends the stream uses the verified link length with that same
decoder. A separate page containing only the priming packet contributes zero
frames. Mixed mono/stereo links use the measured
link boundaries for PCM and the waveform. A change to an unsupported channel
layout gets a distinct refusal. Reaching the bounded probe's read, seek or link
limit reports `quick_scan_limit` and leaves the length unknown.

Ordinary and guarded path imports use the same open handle for measurement and
decoding. After `quick_scan_limit`, callers may pass an immutable, pinned Ogg
input to `AveMediaBridge_ReaderPrepareVorbisV1`. This optional call reads the
logical streams sequentially, counts Vorbis overlap and granule trimming, and
checks page integrity. Cancellation interrupts the scan at read boundaries.
Comment text is discarded as it is validated. The plan supports up to 65,536
logical streams and compressed audio or setup packets up to 4 MiB each. A
successful prepared reader supplies both the authoritative probe and the import
from the same source. The original prepare entry point retains its MOV/AAC
scope. Ogg containers with a separate video stream retain their FFmpeg route.

### MP3

Two-sided MP3 gapless side data:

- source: FFmpeg `AV_PKT_DATA_SKIP_SAMPLES`;
- policy: subtract start skip and end discard when the correction is safe;
- trust: `authoritative`;
- source string: `mp3_gapless_skip_samples`.

Bare MP3 one-sided start skip:

- applies only when the selected codec is MP3 and the container/demuxer format is bare `mp3`;
- subtracts `skipSamplesStart` when `skipSamplesEnd == 0`;
- trust: `authoritative`;
- reason: `bare_mp3_one_sided_start_skip_applied`.

MP3 inside MP4/MOV/M4A/3GP/3G2:

- does not apply duration-estimate minus one-sided skip as authoritative;
- may use full packet scan candidate `mp3_packet_count_minus_skip_start` when packet count and skip evidence produce the exact decoded frame count;
- trust: `authoritative`;
- reason: `mp4_mp3_packet_count_minus_skip_start_used`.

MP3 frame size is sample-rate aware. Normal MPEG audio packet counts use 1152 samples per packet, while low-rate MP3 can use 576.

For classic FLV with selected Layer III audio, a clean packet traversal can
establish the initial presentation length. A damaged traversal leaves this
length provisional. The streaming importer checks each selected frame before
decoding it. When the final selected tag physically ends early, it publishes
only PCM from complete frames, including complete frames within that tag.
The existing success return covers this usable prefix. Both `audio_info.json`
and `metadata.json` then include `"incompleteAudioReason": "truncated_flv_mp3_frame"`.
The `frames` field in `audio_info.json` counts the published samples per channel.
Earlier damaged frames, contradictory tag lengths, and zero decoded samples
fail the import. A missing size footer after a complete payload preserves all
audio and completes normally.

### ADTS AAC

Raw ADTS AAC duration can be bitrate-estimated and badly wrong. For format `aac` with AAC codec:

- prefer packet-derived frame counts;
- use packet duration sum or packet count evidence when sane;
- source string: `aac_adts_packet_duration_sum` when duration sum is selected;
- trust: `authoritative`;
- reason: `adts_aac_packet_count_or_duration_used`.

AAC packet frame-size fallback uses 1024 samples because that is the codec frame size, not a sample-rate assumption.

### Opus

For an eligible local Ogg/Opus source, the probe can establish the exact
presentation by checking the selected logical stream and its pages. Import can
reuse that evidence after confirming the file and stream identities. A Windows
volume-GUID name obtained from the pinned file is eligible under the same drive
type rules as a drive-letter name. Remote files, incompatible layouts and
stale evidence retain their existing fallback.

For Opus in Ogg/OGA/WebM/Matroska/MKA/WEBA:

- use gapless skip/discard or packet-timeline evidence that matches final decoded frames;
- source string: `opus_gapless_skip_discard`;
- trust: `authoritative`;
- reason: `opus_gapless_or_packet_timeline_used`.

### MPEG-TS, M2TS, And MTS AAC

For MPEG-TS-family containers with AAC:

- use `packetPtsSpanFrames` when a full packet scan has valid, monotonic PTS evidence;
- do not reject a good PTS span only because packet duration sum is poor in the 90 kHz transport time base;
- source string: `packet_pts_span`;
- reason: `mpegts_packet_pts_span_used`.

PTS span conversion uses the selected stream time base and actual stream sample rate.

For streaming import, the selected AAC track has a separate physical integrity check.
The importer observes 188-byte transport packets or 192-byte timestamped packets
during the normal read. A proven missing transport packet or an incomplete selected
audio payload can start recovery from the same open input. A timestamp jump alone
is insufficient evidence of loss.

Recovery must identify complete AAC frames and verify the prefix already submitted
to the decoder. If successful, the imported count is the number of PCM frames actually
written. The session reports the reason as `missing_mpegts_aac_packets` or
`truncated_mpegts_aac_frame`. Missing frames are omitted. If a safe next frame
boundary cannot be established, the import fails.

### MPEGPS MP2

For MPEGPS with selected MP2 audio:

- use packet count times MP2 frame size when sane;
- source string: `mpegps_mp2_packet_count`;
- trust: `authoritative`;
- reason: `mpegps_mp2_packet_count_used`.

MP2 1152 is a codec frame size, not a sample-rate assumption.

Generated MPEGPS validation media may still contain probe-noisy bogus streams. Keep stream-selection changes narrow; stable selected MP2 frame count is the production requirement.

### WMAV2 In ASF/WMA/WMV

For WMAV2 in ASF-family containers:

- compute packet-count candidate minus one decoder delay frame;
- source string: `wmav2_packet_count_minus_decoder_delay`;
- trust: `authoritative`;
- reason: `wmav2_packet_count_minus_decoder_delay_used`.

WMAV2 frame size is sample-rate aware:

```text
sampleRate <= 16000 -> 512
sampleRate <= 22050 -> 1024
sampleRate >  22050 -> 2048
```

### PCM

PCM stream duration in sample-frame time base can be exact:

- source string: `exact_pcm_stream_duration`;
- trust: `authoritative`.

### FLAC STREAMINFO

For FLAC in any container where FFmpeg exposes the canonical 34-byte
STREAMINFO payload through `AVCodecParameters::extradata`, a validated positive
`total_samples` value is sample-exact codec-level presentation evidence.

The parser validates STREAMINFO sample rate and channel count against known
codec parameters. Zero, malformed, truncated, or conflicting metadata remains
unknown. Rounded container duration is retained as diagnostic provenance and
does not override an independently exact STREAMINFO total. This metadata path
does not require a packet scan or decoder open.

### CAF/ALAC

CAF/ALAC remains non-authoritative when no exact no-decode candidate is available.

Do not fake an exact frame count from a near duration estimate. Keep it `unsafe_estimated` until a proven cheap candidate or decode-derived count is available.

## Sample-Rate Rules

No policy should hardcode sample rate as a proxy for frame count. Frame count conversion must use:

- actual selected stream sample rate;
- selected stream time base for timestamp conversion;
- codec frame sizes only where the codec defines them.

Constants such as 1024, 1152, and 2048 are codec frame sizes. They are not assumptions that media is 44.1 kHz or 48 kHz.

## RIFF PCM presentation budget

During progressive import, ordinary RIFF/WAVE can establish the selected PCM
stream's duration from the open input. The proof reads at most the first 4 KiB.
It requires a matching RIFF file size, one final data chunk (including its
alignment pad), the actual channel count and sample width, and a byte count
that exactly matches the demuxer's native sample count. An optional fact count
must agree. It covers mono and stereo unsigned 8-bit, signed 16/24/32-bit and
IEEE 32/64-bit audio, including matching WAVEFORMATEXTENSIBLE subformats.
A successful proof supplies the normal presentation budget before decoding.
Other ordinary RIFF layouts keep the packet cross-check.
The decoder still reads the entire audio. This proof concerns audio length;
AveVoice controls the independent source fingerprint and its publication.

## Native 16-bit PCM in AIFF, RF64, Wave64 and CAF

For mono and stereo streams with a fixed two bytes per channel, the probe and
the importer can count complete frames in the audio payload on the pinned
input. They inspect a bounded number of chunk headers, including recognized
metadata after the audio. Container padding, the AIFF SSND offset and CAF edit
count bytes are excluded. The resulting `physical_pcm_extent` is suitable for
the initial ruler. Import decodes the audio once and verifies its final length.

This also covers AIFF-C version 1 with uncompressed 16-bit PCM tagged
`NONE` (big-endian) or `sowt` (little-endian). The compression tag and
the selected decoder must agree. In a recognized layout, SSND bytes establish
the length even when COMM declares fewer frames. Other layouts of these
two PCM profiles use the native AIFF fallback described below when the raw
COMM fields and a single non-block-aligned SSND have been verified. A nonzero
SSND block size permits trailing alignment bytes even in uncompressed AIFF
and AIFF-C. These files retain the declared presentation end. If 32 chunk
headers are insufficient, the probe defers the ruler. During import the
header walk can continue, checking cancellation and skipping over audio and
metadata bodies, to distinguish padding from additional complete samples.

If a recognized layout declares a conflicting frame count or the PCM data
ends early, import retains complete frames and reports `pcm_extent_mismatch`.
An incomplete frame contains insufficient bytes for all channels. A source
with no decodable frames cannot produce a completed document.

Native AIFF, RF64 and Wave64 with an unrecognized layout can still report a
nominal frame count. The probe sets `pcmLoadingExtentUnproven` so the editor
can defer the growing waveform. Import compares an explicit container count
with the completed decode. A declaration too large to fit in the entire
input contributes neither a progress estimate nor a disk reservation.
The published PCM duration uses the final complete frame count. CAF layouts outside the
validated fixed-packet profile continue through their existing validation.

## G.711 in WAV and AU, and native PCM in AVI

For A-law and µ-law in WAV and AU, a recognized sound-data header establishes
the byte range for the selected audio. If the payload ends early, import
decodes every complete frame in the available range. A stereo frame requires
one byte for each channel. The import result records `pcm_extent_mismatch`
when a declared payload is short or the last frame lacks a channel. WAV
padding, trailing metadata and bytes beyond an explicitly sized AU sound
section contribute no audio. An open-ended payload that ends on a complete
frame can be imported normally.

Some RF64 writers count the terminal alignment byte in the reported data
size. When the final chunk extent, the RF64 sample count and the WAVE fact
field support that layout, the importer excludes the pad. If the byte is
present it must also be zero. A valid zero-valued G.711 codeword is preserved
when the recorded sample count includes it.

For uncompressed PCM in AVI, import checks the selected audio chunks during
demux. A physically truncated audio chunk can end exactly on a frame boundary
and still prove that audio was lost. Truncation in another track, loss of the
seek index, or an imprecise duration alone does not establish audio loss.
When a complete movie section is followed by a physically truncated classic
`idx1`, a bounded check of its headers can establish that sequential reading
is safe. In that case the importer uses the same open handle to read the
movie in file order. This recovers intact audio that the partial index could
otherwise hide. This recovery is restricted to the recognized classic layout
with PCM audio and no requirement to use the index.

## Incomplete Ogg Opus audio

During import the selected Ogg Opus packets supply their page offsets and clock.
A forward time jump, or a short packet total at EOF, can trigger a bounded
inspection on the same seekable input. The two selected pages must have valid
CRCs and the same logical stream serial, skip forward in sequence, and have a
granule difference larger than the complete Opus packets on the later page.
This also handles a gap immediately before the final trimmed page. A backwards
clock on the same link can mean reordering and invalidates tentative evidence.
A new link has its own clock.

When complete Ogg pages with invalid CRCs occupy the entire proven gap, the
importer checks their Opus packet structure and their stream and sequence
numbers against both intact endpoints. A damaged stream or sequence number
can be identified if substituting the expected numbers reproduces the stored
CRC over the whole page. This diagnostic never sends rejected bytes to the decoder.
The reported reason is `corrupted_ogg_opus_audio_page`. A proven audio gap
whose cause remains uncertain, or whose pages are absent, uses
`missing_ogg_opus_audio_pages`. Both session metadata files carry the reason.

At the start, a late first packet can trigger a check from the selected OpusHead
and OpusTags through the first accepted audio page. At the end, physical bytes
beyond the last accepted packet page can trigger a check to physical EOF. An
edge needs a consecutively numbered run of complete, CRC-failed audio pages,
consistent packet durations and granules, and an intact selected anchor. The
end run must terminate in EOS. A missing EOS, a cropped start, a peer's CRC
failure, or an isolated clock or sequence discrepancy cannot prove this loss.
Split packets, interleaved headers, mixed damage or budgets can preclude
attribution at the edges. The optional probe document cannot supply a warning.

The decoder supplies all output PCM. The warning does not estimate an amount
to fill or trim. Near EOF more than one original trim may fit the surviving
input. Ordinary streams with continuous clocks, matching packet totals and
a complete final page ending at EOF require no additional reads. Verification
is bounded across the import (16 boundaries, 1 MiB of page bytes)
and across an individual boundary (256 KiB between selected page offsets,
at most 16 following pages). Unverified boundaries do not establish this
specific warning. These are import diagnostics and confer no length authority.

## Refactor Safety

When extracting this policy into `src/Probe/FrameCountPolicy.hpp/.cpp`, keep the input/output value model explicit:

- probe metadata;
- selected codec/container identity;
- packet scan data;
- gapless scan data;
- final `decodedSampleFrames*` fields.

Regression comparison should include every JSON field listed above for representative short and long files. A refactor is not complete if the values change without an intentional behavior-change stage.
