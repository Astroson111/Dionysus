# Dio Ghost Hunting — recording modes, session format, sync contract

Derived from source (`GhostApp.h`, `EnvIII.h`, `CamServer.h`, and Ph3b3's
`/investigations/*` endpoints). This is the read: what the mode records, what
lands on the card, and what a synced bundle looks like on Nyx.

## Before anything else — recording law

EVP Recorder and Live Capture capture audio; Live Capture also captures stills.
She gives **no outward indication** that she is recording — no light, no tone,
nothing on screen that a second person can read from across a room.

Consent rules vary by jurisdiction and, in the US, by state; a number of states
require consent from *every* party to a recorded conversation, and breaching that
can be criminal rather than merely inadmissible. Expectation-of-privacy rules
apply independently of consent, and photography raises the bar further.

Announce that you are recording before starting. If anyone objects, the **EVP
audio** switch off (or Record Room mode) captures environment only — no audio,
no photographs. Not legal advice; the operator carries this, not the firmware.

## Hardware

| Part | Detail |
|---|---|
| Unit | **M5Stack ENV-III** on the CoreS3 **Grove Port A** |
| Sensors | **SHT30** temp/humidity @ I2C `0x44`; **QMP6988** pressure @ `0x70` (`0x56` also probed) |
| Bus | `M5.Ex_I2C` — I2C **port 0** (SDA 2 / SCL 1). The camera's SCCB, the servos, the AXP and the head-pat sensor are all on the **internal** bus (port 1), so nothing here contends with them. |
| Library | **none added** — `EnvIII.h` drives both chips directly. The official `M5Unit-ENV` pulls in M5UnitUnified + M5Utility + M5HAL + BME68x, a second HAL under the M5Unified this firmware is pinned to. |
| Absent unit | **not an error.** `begin()` probes; a missing chip logs `env_unit: "absent"` and the session records anyway. |

The QMP6988 also reports a die temperature. It is used **only** as a fallback
when the SHT30 is missing, and the reading is tagged `temp_source: "qmp6988"` —
it sits beside a warm regulator and reads high, so a warm baseline must never be
mistaken for a warm room.

## Where it lives, and the toggle

Ghost Hunting is the **second drawer tile**, holding the slot the `NetworkApp`
stub used to occupy. That stub only set the face to `CONNECTING` — the scan intent
it was a placeholder for was never wired — so it is unregistered, and the header
stays in the tree for that future rung.

`Settings → Ghost Hunt` (On/**Off**, default **On**, persisted to NVS key `ghost`
in namespace `"sc"`) hides or shows it. While off, `GhostApp::hidden()` returns
true and the crescent drawer skips the tile entirely — it removes the mode rather
than merely refusing to record, which is what keeps the old failure closed for
anyone who wants it gone: a stray top-left crescent-tap used to strand her in
Ghost with no voice, and a mode with no tile has nothing to hit.

The app stays **registered** either way, so app indices never shift.

## The three modes

Entering Ghost Hunting shows a sub-menu (top ¼ = up · bottom ¼ = down · centre =
enter). A fourth tile, **Sync to Nyx**, uploads finished sessions.

| Mode | ENV | Audio | Photos |
|---|:--:|:--:|:--:|
| **Record Room** | ✅ every 5 s | — | — |
| **EVP Recorder** | ✅ + attached to each chunk | ✅ 10 s WAV chunks | — |
| **Live Capture** | ✅ + attached to each capture | ✅ 10 s WAV chunks | ✅ tap to capture |

While recording: the **bottom 44 px is STOP** in every mode; in Live Capture a
tap anywhere else takes a photo. The screen shows elapsed time and counters as a
liveness cue only — the log is the record, and nothing on screen is authoritative.

## On-card layout

```
/investigations/<session_id>/
    manifest.ndjson          append-only event log — always present
    audio/chunk_0001.wav     EVP Recorder + Live Capture
    photos/photo_0001.jpg    Live Capture
    .synced                  written only after Nyx acknowledges
```

`session_id` is `<device>_YYYYMMDD_HHMMSS` from the RTC, or
`<device>_uptime_<millis>` when the clock was never set.

Audio is **mono 16-bit PCM at 16 kHz** with a canonical 44-byte header — the same
rate the voice pipeline uses, so chunks drop straight into Whisper.

## The append-only invariant

`manifest.ndjson` is opened `FILE_APPEND` and **never** `FILE_WRITE` (which
truncates). Nothing seeks backward; nothing closes and reopens to edit; every
write is followed by `flush()`. The file only ever grows. That is what makes it
evidence rather than a note.

Hence **NDJSON, not JSON**: one self-contained object per line. A session that
ends with a flat battery still yields every entry written before the cut, where a
closing `]` you never got to write would poison the whole file. Nyx assembles the
real `manifest.json` at sync time and reports any trailing fragment as
`truncated_lines`.

Media files get the same treatment by a different route: a short write (card
full, card yanked) **deletes** the file rather than leaving it truncated, so
nothing half-real reaches the bundle.

### Line shape

Every line carries `type`, `ms` (session-relative, always authoritative) and
`rtc` (ISO-8601, or **`null`** when the clock was never set — never a fabricated
date).

| `type` | Fields |
|---|---|
| `session_start` | `session_id`, `device`, `mode`, `env_unit`, `audio`, `photos`, `sample_rate`, `chunk_sec` |
| `env` | `temp_c`, `humidity_pct`, `pressure_pa`, `temp_source`, `env_age_ms` |
| `audio` | `file`, `start_ms`, `duration_ms`, `sample_rate`, `channels`, `bits`, + the ENV fields |
| `photo` | `file`, `bytes`, + the ENV fields |
| `audio_gap` | `what`, `gaps_total` — see below |
| `error` | `what` |
| `session_end` | `reason`, `env_samples`, `audio_chunks`, `photos`, `audio_gaps`, `duration_ms` |

`env_age_ms` is how stale the ENV reading was when it was attached to a capture.
Captures carry the **last poll**, not a fresh read — a fresh SHT30 conversion
blocks 20 ms, and the age travelling with the value is more honest than pretending
it was simultaneous.

Null values are real: `"humidity_pct": null` means that chip did not answer, not
that the humidity was zero. A failed SHT30 CRC drops the sample entirely — a
corrupt reading logged as fact is worse than a gap.

## Audio continuity

The mic's request queue is kept 2 deep with 2048-sample (128 ms) staging blocks,
giving ~256 ms of cushion for a slow `loop()`. Chunk buffers are double-buffered
in PSRAM (2 × 320 KB) so a finished chunk's SD write is **sliced across later
frames** while the mic keeps filling the other one — a single buffer would put a
half-second hole in the tape at every chunk boundary, which on an EVP recording is
exactly where the interesting thing happens.

Queue depth is deliberately **not** bought by enlarging the mic's DMA config:
TalkApp copies the live mic config when it starts a turn, so a change there would
follow it into the latency-sensitive VAD path.

When the queue does run dry the samples are gone, and the session says so:
`audio_gap`, counted every time, written at most **once per second** (each append
is an SD flush; a device slow enough to drop slices must not then be asked to
write a line about every one).

**Taking a photo will drop a slice** — camera grab + JPEG encode + SD write
exceeds the cushion. That is expected, and the `audio_gap` lands next to the
`photo` entry so the hole in the tape is explained rather than mysterious.

## Sync to Nyx

Offline-first, and deliberately a **separate, explicit act**: Dio gets carried
into places with no WiFi, so nothing in the recording path may depend on the
network. A session is complete on the card the moment it ends.

`Sync to Nyx` walks `/investigations/`, skips any directory holding `.synced`,
and for each remaining one streams every file straight off the card (a 320 KB WAV
never lands in RAM), then finalizes. `.synced` is written **only** after Nyx
acknowledges.

| Endpoint | Purpose |
|---|---|
| `POST /investigations/{sid}/file` | One file. Body = raw bytes; destination from the **`X-Inv-Path`** header. |
| `POST /investigations/{sid}/finalize` | Build `manifest.json` from the uploaded NDJSON; ensure `photos/` and `audio/` exist. |
| `GET /investigations` | Read-only index, newest first. |

All three sit behind Ph3b3's global basic-auth middleware.

Both the session id and `X-Inv-Path` arrive from a device header, so both are
untrusted. Only `manifest.ndjson` at the bundle root and **single-level** files
under `photos/` or `audio/` are accepted; anything else is **refused, not
normalised**, so there is no traversal to reason about. Uploads land via temp
file + atomic replace — an interrupted upload cannot leave half a WAV in the
bundle looking like evidence.

Sync is **idempotent**: re-uploading a session overwrites the same files and
rebuilds an identical manifest (only `synced_at` moves).

### Bundle on Nyx

`~/Desktop/investigations/<session_id>/` — `photos/`, `audio/`, `manifest.ndjson`,
and the assembled `manifest.json`. **`photos/` and `audio/` always exist**, empty
in the modes that don't populate them, so every bundle has the same shape.

`manifest.json` carries session metadata, `counts`, `env_readings` (every poll),
`captures` (each with its file, timestamps and nested `env` snapshot), a `files`
listing taken **from disk** rather than from what the device believed it wrote,
and `events` — the raw log, verbatim. `complete: false` marks a session with no
`session_end`, i.e. one that was cut short.

Covered by `tests/test_investigations.py` in the Ph3b3 repo (56 checks: all three
mode shapes, ENV nesting, truncated-manifest recovery, path refusals, idempotence).
