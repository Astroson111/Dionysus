# Dionysus (Dio)

Firmware for **Dio** — an [M5Stack CoreS3](https://docs.m5stack.com/en/core/CoreS3) (ESP32-S3)
[Stack-Chan](https://github.com/stack-chan/stack-chan) desktop robot: the physical, animated
voice body for the **Ph3b3** assistant. Dio listens on a tap, streams your speech to the Ph3b3
server for transcription + reasoning, and speaks the reply back with a cosmic animated face and
voice-synced captions.

> **New here? Start with [QUICKSTART.md](QUICKSTART.md)** — box to talking in about 20 minutes.
> This README is the full reference.

> Extracted 2026-07-12 from the `ph3b3` monorepo into its own home. The Ph3b3 server (STT,
> reasoning, TTS) lives separately; Dio talks to it over HTTPS on the LAN.

> ### ⚠️ Recording law is your responsibility, not the firmware's
>
> **EVP Recorder and Live Capture record audio. Live Capture also takes photographs.**
> She does this **silently** — there is no light, sound, or on-screen indicator that
> anyone else in the room can see. That makes it your job to tell people.
>
> Recording laws vary enormously by country and, in the US, **by state**. US federal
> law allows one-party consent, but **roughly a dozen states require consent from
> everyone being recorded** — and in those states recording a conversation without it
> can be a criminal offence, not merely inadmissible. Which states, and exactly what
> counts as a "conversation", changes; look up the rules where you actually are
> rather than trusting a list in a README.
>
> Beyond consent, expectations of privacy still apply: bathrooms, changing areas,
> bedrooms, someone else's home, and most businesses and private property need
> permission before you record anything at all — and photographs raise the bar again.
>
> **Practical rule: say out loud that you are recording, before you start.** If
> anyone objects, turn the **EVP audio** switch off — Record Room mode captures
> environment only and records no audio and no photographs whatsoever.
>
> This is not legal advice, and the author of this firmware is not responsible for
> how you use it.

**Ecosystem:** [Ph3b3](https://github.com/astroson111/ph3b3) — the local server (STT · reasoning ·
TTS) · [Iris](https://github.com/astroson111/iris) — the wearable combadge, Ph3b3's other body ·
[Control Panel](https://github.com/astroson111/ph3b3/tree/main/static) — the local web PWA (served
by Ph3b3) · Dio (this repo). All local, all clients of the same server.

## Hardware
- **M5Stack CoreS3** (ESP32-S3, 320×240 display, built-in PDM mic + I2S speaker)
- Stack-Chan servo base (X/Y neck) via the M5StackChan BSP
- Optional: Si12T head-pat touch sensor (I2C `0x68`), SD card for karaoke tracks
- Optional: **M5Stack ENV-III** (SHT30 + QMP6988) on **Grove Port A** — temp / humidity /
  pressure for [Ghost Hunting](#ghost-hunting--recording-a-room). No extra library needed;
  absent hardware just records the session without it.

## Repo layout
```
QUICKSTART.md        first-time setup: build, flash, first boot, first words
Ph3b3-Chan/          the Arduino sketch (open this folder in the IDE)
  Ph3b3-Chan.ino     entry point, app registration, WiFi, boot homing, LED cue
  AppManager.h       cooperative app/state manager
  CrescentMenu.h     the mode drawer (swipe the top-left crescent to open)
  TalkApp.h          voice pipeline: tap→record→/transcribe→/chat/stream→play
  VadStream.h        core-0 mic streamer → /vad/stream; the endpoint that ends a turn
  KaraokeApp.h       SD-card karaoke
  NetworkApp.h       "Network" scan-intent stub (unregistered — Ghost Hunting took its slot)
  GhostApp.h         Ghost Hunting: room / EVP / live capture + sync
  EnvIII.h           ENV-III driver (SHT30 + QMP6988) over M5.Ex_I2C, no extra library
  SettingsApp.h      Settings screen (WiFi / Mic / Volume / LED / Color)
  SettingsStore.h    settings presets + NVS persistence (namespace "sc")
  TouchKeyboard.h    on-screen touch QWERTY (device-native WiFi entry)
  ph3b3_face.h       the animated face + speech bubble renderer
  secrets.example.h  copy to secrets.h (gitignored) and fill in
docs/                audit + hardware contracts
```

## Controls & Settings
- **Mode drawer** — tap/swipe the **crescent tab** (top-left corner); swipe *right* to slide
  it open, then tap a mode: **Talk · Ghost Hunting · Karaoke · D&D · Settings**.
  (Ghost Hunting holds the slot the old **Network** stub used to occupy — that stub only
  set the face to CONNECTING and never routed anything, so it's unregistered. `NetworkApp.h`
  stays in the tree for the server-side scan-intent rung it was a placeholder for.)
- **Head-pat** — pet the Si12T sensor on her head and the LED ring glows **pink**, brighter the
  harder you pet (respects the LED brightness setting below). A pat also counts as activity, so
  petting her keeps her awake instead of dropping to dormant mid-cuddle.
- **Settings** (last item in the drawer) — tap-to-cycle rows; a **right-to-left swipe** anywhere
  exits back to her face. All choices persist to NVS (namespace `"sc"`) and reload at boot:
  | Row | Options | Effect |
  |-----|---------|--------|
  | **WiFi** | 3 saved networks | Shows the network she's *actually* on. Opens a slot list: **tap** a row to type that slot's SSID + password on the on-screen keyboard, **hold** a row ~1s to clear it. No phone needed. The footer opens the `Dio-Setup` phone portal, which is also where the Ph3b3 host / port / device key live. |
  | **Microphone** | Low / **Medium** / High | Capture gain 4 / 6 / 8. Medium is the tuned default. |
  | **Volume** | Low / **Medium** / High | Speaker output 40 / 70 / 100%. |
  | **LED** | Off / Dim / **Full** | Brightness of the status/pet ring. Off = dark (status logic still runs). |
  | **Color** | Purple … White (9) | Color of the *listening* ring. Default Purple; pet stays pink. |
  | **Ghost Hunt** | **On** / Off | Shows or hides the Ghost Hunting mode in the drawer. On by default (it holds Network's old slot); switch it off to remove the tile entirely — it's a recording mode, mic always and camera in Live Capture. |

  On boot — and again after any drop — she walks the filled WiFi slots **top to bottom**, ~8s
  each, and keeps the first that answers. Empty slots are skipped, so slot 3 can be the only one
  filled. Put the everyday network in slot 1 and the away-from-home one at the bottom, where it's
  only reached when the ones above it aren't there. The boot splash names the network she landed
  on (or lists the ones that didn't answer).

## Power — on, off, and when she's stuck
The side **power button** does three different things depending on how long you hold it.

| Press | What happens |
|-------|--------------|
| **Tap** (<1s) | Nothing, deliberately — a tap can't switch her off by accident while she's being handled. When she's already off, a tap **turns her on**. |
| **Hold ~1s** | Normal shutdown. The firmware catches it, **safe-homes the servos** so her head isn't left leaning under load, then powers down. |
| **Hold ~6s** | **Hardware** power-off. The AXP2101 cuts the rails itself, with no firmware involved — so it still works when she's frozen, the screen is dark, or nothing else responds. |

**The 6-second hold is the one to remember.** The 1-second hold is a *software* path: the
firmware has to be running and polling for it. If she's wedged, that press is never seen and
the button can look dead. Keep holding — at around 6 seconds the power-management chip acts
on its own, no code required.

> **On USB? Unplug it as well.** With USB attached the rails stay up and she comes straight
> back, which makes the hold appear to do nothing. A genuine power-cycle needs the cable out
> *and* the button held.

That full power-cycle is also the fix for a **latched power state** — a dark, unresponsive
screen that survives reflashing. If she comes back afterwards, the firmware was never the
problem.

Cold boot to connected is about **9 seconds**.

## Karaoke — bring your own music
**No music ships with this repo — supply your own tracks** (and respect the copyright of
whatever you load; that's on you, not this project). Dio's `KaraokeApp` plays **WAV** files
from a `/karaoke/` folder on a **FAT32** SD card, browsed on-screen (top⅓ = prev · center =
play · bottom⅓ = next).

Per-file requirements:
- **PCM signed 16-bit, mono or stereo** (44.1 kHz works well), with a **canonical 44-byte
  WAV header** — stray metadata chunks make the on-device parser mis-read the stream.
- The filename (minus `.wav`) is the on-screen title; tracks sort alphabetically — lead with
  `01 `, `02 `… to order them.
- Optional `<name>.lrc` (LRC timestamps) beside a track → synced on-screen lyrics.

Convert any source file with ffmpeg — these flags strip metadata/art and force a clean header:
```
ffmpeg -i "your song.mp3" -map 0:a:0 -c:a pcm_s16le -ar 44100 -ac 2 \
       -map_metadata -1 -fflags +bitexact -flags:a +bitexact "/karaoke/01 Your Song.wav"
```
The card must be **FAT32** — the ESP32 SD library cannot mount exFAT (a big card formatted
on Windows is usually exFAT; reformat it FAT32).

## Ghost Hunting — recording a room
> ⚠️ **She records audio and photographs, silently.** Read the recording-law
> notice at the top of this README before you use this with other people present.

Second tile in the drawer. Needs an SD card, and an
**ENV-III** on Grove Port A for the environmental log (without one she still records,
and says so). Full contract: **[docs/dio_ghost_hunting.md](docs/dio_ghost_hunting.md)**.

Three ways to record, sharing one session format:

| Mode | Records |
|---|---|
| **Record Room** | ENV telemetry only, every 5 s. No mic, no camera — a baseline of what the room does when nothing is asking it anything. |
| **EVP Recorder** | 10-second WAV chunks (mono 16-bit, 16 kHz), each tagged with the ENV reading taken beside it. Camera stays off. |
| **Live Capture** | The same audio, plus **tap anywhere to photograph**. Every chunk and every photo carries an ENV snapshot and a timestamp. |

The **EVP audio** switch on the menu is authoritative over the mode: with it off,
EVP Recorder and Live Capture record no audio at all, and the manifest records
`audio: false` plus an `audio_disabled_by_switch` entry rather than implying a
session holds audio it does not. It persists across reboots.

The bottom strip is **STOP** in all three. Everything lands on the card under
`/investigations/<session_id>/` as it happens — `audio/`, `photos/`, and an
**append-only** `manifest.ndjson` that is flushed after every line, so a session
that dies on a flat battery still yields everything written before the cut.

Recording never touches the network. **Sync to Nyx** (the fourth tile) uploads any
session not yet marked `.synced`, and Ph3b3 assembles
`~/Desktop/investigations/<session_id>/` with `photos/`, `audio/` and a full
`manifest.json`. Re-syncing is safe.

## Build & flash
Use **arduino-cli** (or the Arduino IDE). **Never PlatformIO** — `pio run` builds the wrong
~1.0 MB binary from an orphaned prototype and bricks the device. A correct build is **~1.53 MB**
(it was ~1.39 MB before the three-slot WiFi work and ~1.51 MB before Ghost Hunting; the ~1.0 MB
wrong-target signature is what matters).

```bash
# one-time: copy and fill in your WiFi + Ph3b3-server creds
cp Ph3b3-Chan/secrets.example.h Ph3b3-Chan/secrets.h   # then edit it

./flash.sh                    # toolchain, MAC check, build, verify, write
./flash.sh --build-only       # compile only, no device needed
./flash.sh --device pan       # a second unit, with its own identity
```

`flash.sh` does everything below and adds the checks that hand-flashing skips:
it reads the MAC off the board before it builds, confirms the compiled image
carries the identity you asked for, and refuses a ~1.0 MB wrong-target binary.

By hand:

```bash
# build to a NAMED directory — see the warning below
arduino-cli compile --fqbn m5stack:esp32:m5stack_cores3 \
  --output-dir Ph3b3-Chan/build-dio Ph3b3-Chan

# flash (NVS-safe: app @ 0x10000 + boot_app0 @ 0xe000, preserves saved WiFi/creds)
esptool --chip esp32s3 --port /dev/ttyACM0 --baud 921600 write-flash \
  0xe000  ~/.arduino15/packages/m5stack/hardware/esp32/<ver>/tools/partitions/boot_app0.bin \
  0x10000 Ph3b3-Chan/build-dio/Ph3b3-Chan.ino.bin
```

### A second unit

Identity is compiled in. `SC_DEVICE_NAME` is what the server keys device auth,
capture filenames and Mnemosyne rows off, so two units sharing one name fight
over the same host record and file each other's conversations.

```bash
cp units.example.conf units.conf     # add each unit's MAC (gitignored)
./flash.sh --device pan
```

By hand, the identity is three build flags — **double quotes**, since single
quotes leave literal backslashes and the build fails:

```bash
arduino-cli compile --fqbn m5stack:esp32:m5stack_cores3 \
  --build-property "compiler.cpp.extra_flags=-DSC_DEVICE_NAME=\"pan\" -DSC_DEVICE_LABEL=\"Pan\" -DARGUS_FW_HASH=\"pan-pwrhold1\"" \
  --output-dir Ph3b3-Chan/build-pan Ph3b3-Chan
```

> **Build to a named directory and flash from that one.** `arduino-cli` writes
> `Ph3b3-Chan/build/` as well and ignores `--output-dir` when it does — so after
> a Pan build, `build/` holds a **Pan** binary under a neutral name. Flash from
> there and Pan's identity lands on Dio. Confirmed by reading the image back,
> not theorised. `flash.sh` deletes that directory after every build, and never
> flashes from it.
>
> Check any binary you are about to write by hand:
> ```bash
> strings <binary> | grep -E '^[A-Za-z0-9_]+-Setup$'    # Dio-Setup or Pan-Setup
> ```

**Verify the device before flashing.** Dio's USB serial is silent (USB-Serial-JTAG) and its
splash reads "Ph3b3", so it can be confused with the Iris combadge — confirm the MAC first:
```bash
esptool --port /dev/ttyACM0 read-mac     # note YOUR unit's MAC and check it every flash
```

## Landmines (don't trip)
- **`arduino-cli` only** — never `pio run` (wrong 1.0 MB binary).
- **Never flash from `Ph3b3-Chan/build/`** — `arduino-cli` overwrites it on every
  build regardless of `--output-dir`, so it holds whichever unit you built last.
  Build to `build-<device>/` and flash from there, or just use `flash.sh`.
- **Never `SPI.begin(36,35,37,-1)`** — GPIO35 is M5GFX's DC pin; it kills the display bus.
  `SD.begin(4, SPI, 20000000)` works without it.
- **VAD `VAD_SILENCE_MS = 700`** is demo-tuned — don't retune it casually.
- Speaker (I2S_NUM_1) and mic (I2S_NUM_0) share BCK/WS; call `M5.Speaker.end()` before
  `M5.Mic.begin()` or the mic records zeros.
- Serial is dead on this unit — the **screen is the instrument**.
- **The tilt (vertical) servo needs battery power to home** — USB-only is current-limited and
  can't lift the head against gravity (pan homes fine, tilt droops). This is power, not code;
  don't "fix" it by firming up `gentleHome()` (more torque draws more current → brown-out).
- Row/array names must not be `LOW`/`HIGH` — those are Arduino GPIO macros.

## Voice & session
- **A turn ends when you stop talking.** While she records, `VadStream` streams 16 kHz mic
  frames to the server over a WebSocket (`/vad/stream`) on the *second core*, so the tight
  I2S capture loop is never starved. The server runs neural VAD on them and pushes back
  `{"event":"endpoint","t":<sec>}` the instant speech stops; she trims the recording to that
  **frame-time** (plus a short pad, so trailing consonants survive) rather than to when the
  event arrived, which would lag by the round trip. Typical turn: ~2–4 s of audio, ending
  ~1 s after your last word. `REC_CAP_MS` (8 s) is a **backstop**, not the normal exit — a
  cap-exit means the endpoint didn't fire. A screen tap still ends a turn early.
  - Why neural and not an energy/silence threshold: a fan or HEPA unit holds the level above
    any silence floor, even high-passed, so an energy VAD never fires in a real room. This
    judges *speech vs noise*, which room hum can't fool.
  - **One TLS connection at a time.** The mic stream and the `/transcribe`+`/chat` calls each
    need their own encrypted socket, and the ESP32-S3 has internal RAM for exactly one. They
    never overlap — the stream runs *during* the capture, the requests *after* it — so each
    side releases at the handover. Adding another concurrent HTTPS feature to the capture
    path means re-measuring the heap first; there is no headroom for a third.
- **Long stories play whole.** Replies stream as chunked TTS (a manifest chunk, then lazy
  `GET /tts/chunk/{sid}/{n}`), played first-chunk-while-fetching-next. There is **no wall-clock
  cap** on the reply: an **inter-chunk watchdog** resets on every byte from the server and tears down
  only a genuinely *stalled* stream, so a five-minute recitation holds to the end while a hung
  connection still bails fast. (Replaces the old fixed 60 s per-chunk read deadline that could
  truncate a long reply when the server was slow to synthesize.)
- **Completion = audio drained, not stream closed.** She keeps talking until her local playback
  buffer empties, even if the network stream closed while she was still mid-sentence.
- **Activity-based session exit.** A chunk arriving, audio playing, detected speech, or a
  head-pat all reset the idle clock; she drops to dormant only after true dead air (~10 s), never
  on a fixed timer. Tap her face (or pet her) to keep her awake / wake her back up.

## Server
Dio targets the Ph3b3 server at `https://<host>:7331` (mkcert TLS, `setInsecure()`); WiFi is set
via **Settings → WiFi** (on-screen keyboard, three saved networks) and host/port/device key via
the `Dio-Setup` captive portal, stored atomically in NVS.

Endpoints, in the order one conversational turn uses them:

| # | Endpoint | When | What it does |
|---|----------|------|--------------|
| 1 | `WS /vad/stream` | while recording | Mic frames up, `{"event":"endpoint","t":…}` back — this is what ends the turn. Audio is processed in memory and discarded; only the finished capture in step 2 is ever persisted. |
| 2 | `POST /transcribe` | capture done | The trimmed recording → text. |
| 3 | `POST /chat/stream` | after transcribe | Reasoning; returns a manifest plus the first audio chunk, with per-chunk caption text ahead of its audio so captions track her voice. |
| 4 | `GET /tts/chunk/{sid}/{n}` | during playback | Remaining chunks, fetched lazily so a long reply starts fast and never has to fit in RAM. |
| — | `POST /argus/heartbeat` | every 60 s | Fleet telemetry (battery, RSSI, uptime, firmware). Not part of a turn. |

Steps 1 and 2–4 deliberately do not hold sockets at the same time — see the TLS note under
**Voice & session**.
