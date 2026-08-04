#pragma once
#include "AppBase.h"
#include "EnvIII.h"
#include "SettingsStore.h"
#include "BackButton.h"
#include <M5StackChan.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <SD.h>
#include <vector>

extern bool   g_overlayOpen;
extern String gSrvHost; extern int gSrvPort; extern String gSrvUser; extern String gSrvPass;

// Photo capture, forwarded through the .ino because CamServer is constructed
// after this header is included (same trick as TalkApp's camVisionCapture).
extern size_t camCaptureToSd(const char* path);
extern bool   camPreviewToScreen();

// Clock provenance, set by the .ino when it syncs the RTC from Nyx. A session
// records which it had: timestamps from an unsynced RTC are of unknown origin
// and must not be silently joined to anything.
extern int  gClockOffsetMin;
extern bool gClockSynced;

// ── Ghost Hunting ────────────────────────────────────────────────────────────
//
// Three ways to record a room, sharing one session format:
//
//   Record Room   ENV telemetry only. No mic, no camera. Baseline sampling —
//                 what the room does when nothing is asking it anything.
//   EVP Recorder  Audio chunks, each tagged with the ENV reading taken beside
//                 it. Camera stays off.
//   Live Capture  Audio + tap-to-photo. Every chunk and every photo carries an
//                 ENV snapshot and a timestamp.
//
// EVIDENCE ARCHITECTURE (unchanged from the Rung-3 stub, now load-bearing):
//
//   Append-only invariant — manifest.ndjson:
//   - Opened with FILE_APPEND only — NEVER FILE_WRITE (which truncates).
//   - NEVER seek backward. NEVER close + reopen for editing.
//   - flush() after every write so each entry survives a crash.
//   - The file only ever grows. This is what makes it evidence, not a note.
//
//   Hence NDJSON, not JSON: one self-contained object per line, so a session
//   killed by a flat battery still yields every entry written before the cut.
//   A closing `]` you never got to write would poison the whole file. Nyx
//   assembles the real manifest.json from these lines at sync time.
//
//   Media files (WAV/JPEG) are written whole-or-not-at-all: a short write is
//   deleted rather than left truncated, so nothing half-real reaches the bundle.
//
// SESSION LAYOUT ON SD — mirrors the Nyx bundle exactly, so sync is a copy:
//   /investigations/<session_id>/
//       manifest.ndjson
//       audio/chunk_0001.wav       (EVP Recorder + Live Capture)
//       photos/photo_0001.jpg      (Live Capture)
//       .synced                    written only after Nyx acknowledges

static const uint32_t GH_ENV_POLL_MS   = 5000;    // ENV cadence, all three modes
static const uint32_t GH_AUDIO_RATE    = 16000;   // mono 16-bit — Whisper's rate
static const uint32_t GH_CHUNK_SEC     = 10;      // seconds of audio per WAV
static const int      GH_CHUNK_SAMPLES = GH_AUDIO_RATE * GH_CHUNK_SEC;
// Mic staging block. Two of these sit in M5Unified's 2-deep record queue, so the
// cushion is 2 × 128 ms = 256 ms of audio that can arrive while loop() is busy
// with the camera server, the drawer, or an SD write. Deliberately NOT bought by
// enlarging the mic's DMA config: TalkApp copies the live mic config when it
// starts a turn, so a change here would follow it into the latency-sensitive VAD
// path. Queue depth is ours alone; DMA depth is shared.
static const int      GH_SLICE         = 2048;    // 128 ms @ 16 kHz
static const int      GH_WRITE_SLICE   = 4096;    // bytes of WAV flushed per update()
// Viewfinder cadence for Live Capture. Deliberately NOT as fast as possible: each
// frame grab competes with the mic, whose queue holds ~256 ms. At 200 ms a frame
// costs a fraction of that cushion and the tape stays whole; chasing 30 fps would
// trade the audio for a smoother picture, which is the wrong way round for a
// device whose job is EVP.
static const uint32_t GH_PREVIEW_MS    = 200;

class GhostApp : public AppBase {
public:
    // The whole feature is gated on the Settings toggle. Returning true here
    // keeps Ghost Hunting out of the crescent drawer entirely when it is off —
    // which is also why a stray corner tap can no longer strand her in a mode
    // with no voice (the reason this app was unregistered in the first place).
    bool hidden() const override { return !gGhostEnabled; }
    bool ownsScreen() const override { return true; }
    // Silent only while the mic is actually capturing. Record Room takes no audio,
    // so a pet may still be heard there.
    bool wantsQuiet() const override { return _state == RUNNING && _micOn; }
    // Record Room captures no audio and no images — nothing of a person — so it
    // does not raise the tally. EVP and Live Capture do.
    bool isRecording() const override {
        return _state == RUNNING && (_micOn || _mode == MODE_LIVE);
    }
    const char* name() const override { return "Ghost Hunting"; }

    void init() override {
        _state    = CHOOSING;
        _sel      = 0;
        _wasTouch = false;
        _sdOk     = SD.begin(4, SPI, 20000000);
        if (!_sdOk) Serial.println("[ghost] no SD card — recording unavailable");
        _envOk = _env.begin();
        // No sensor: run the bus scan once, now, so the footer can say WHY.
        // Serial is dead on this unit, so an invisible log is no diagnostic.
        _envScan = _envOk ? String() : _env.scanReport();
        face.setState(Ph3b3Face::FOCUSED);
        _dirty = true;
    }

    void exit() override {
        if (_state == RUNNING) _stopSession("switched away");
        _releaseAudio();
        _sdOk = false;   // re-mount on next entry, so a swapped card is picked up
    }

    void update() override {
        // Repaint once after the crescent drawer closes over us. Without this the
        // panel's pixels stay on screen with nothing scheduled to overwrite them,
        // and the mode looks frozen — the drawer was a one-way door.
        if (_prevOverlay && !g_overlayOpen) _dirty = true;
        _prevOverlay = g_overlayOpen;

        _handleTouch();

        switch (_state) {
            case RUNNING: _tickSession(); break;
            case SYNCING: _tickSync();    break;
            default:                      break;
        }
    }

    void draw() override {
        if (g_overlayOpen) return;   // the drawer is on top; don't fight it
        if (!_dirty) return;
        _dirty = false;
        switch (_state) {
            case CHOOSING: _drawMenu();    break;
            case RUNNING:  _drawRunning(); break;
            case SYNCING:  _drawSync();    break;
        }
    }

private:
    enum GState { CHOOSING, RUNNING, SYNCING };
    enum GMode  { MODE_ROOM = 0, MODE_EVP = 1, MODE_LIVE = 2, MODE_SYNC = 3, MODE_N = 4 };

    static const char* _modeName(int m) {
        static const char* names[MODE_N] =
            {"Record Room", "EVP Recorder", "Live Capture", "Sync to Nyx"};
        return (m >= 0 && m < MODE_N) ? names[m] : "?";
    }
    static const char* _modeSlug(int m) {
        static const char* slugs[MODE_N] = {"record_room", "evp_recorder", "live_capture", "sync"};
        return (m >= 0 && m < MODE_N) ? slugs[m] : "?";
    }
    static const char* _modeBlurb(int m) {
        static const char* blurbs[MODE_N] = {
            "env only - no audio, no photos",
            "audio chunks + env, no photos",
            "audio + tap-to-photo + env",
            "upload unsynced sessions",
        };
        return (m >= 0 && m < MODE_N) ? blurbs[m] : "";
    }

    static const int GH_SWIPE_EXIT = 70;   // same threshold Settings uses
    // Four big circles, one per mode. ONE source of truth for both drawing and
    // hit-testing — the previous strip had literals in the draw code and screen
    // fractions in the tap handler, so what you could see and what responded were
    // different rectangles, and the middle tiles could not be selected at all.
    //
    // The true top corners are already taken: the crescent tab owns x<60,y<60 and
    // the back button owns the top-right. So the grid sits below both.
    static const int GH_CIRC_R = 36;
    static constexpr int GH_CX[4] = { 85, 235,  85, 235 };
    static constexpr int GH_CY[4] = { 98,  98, 174, 174 };

    static int _hitsCircle(int x, int y) {
        for (int i = 0; i < MODE_N; i++) {
            int dx = x - GH_CX[i], dy = y - GH_CY[i];
            if (dx * dx + dy * dy <= GH_CIRC_R * GH_CIRC_R) return i;
        }
        return -1;
    }
    static const char* _modeShort(int m) {
        static const char* n[MODE_N] = {"ROOM", "EVP", "LIVE", "SYNC"};
        return (m >= 0 && m < MODE_N) ? n[m] : "?";
    }
    static const char* _modeTiny(int m) {
        static const char* n[MODE_N] = {"env only", "audio", "audio+pics", "upload"};
        return (m >= 0 && m < MODE_N) ? n[m] : "";
    }

    // EVP-audio switch, bottom-right of the menu. Its hit box is tested BEFORE
    // the scroll zones, because it sits inside the bottom-third region that
    // would otherwise scroll the list out from under the finger.
    static const int SW_W = 40, SW_H = 18;
    static bool _hitsSwitch(int x, int y, int W, int H) {
        return x >= W - SW_W - 12 && x <= W - 12 &&
               y >= H - 26 && y <= H - 26 + SW_H + 6;
    }

    GState  _state   = CHOOSING;
    int     _sel     = 0;
    int     _mode    = MODE_ROOM;
    bool    _wasTouch = false;
    int16_t _downX = 0, _downY = 0, _lastX = 0, _lastY = 0;
    bool   _dirty    = true;
    bool   _prevOverlay = false;   // drawer visibility last frame, for the repaint
    bool   _sdOk     = false;

    EnvIII _env;
    bool   _envOk = false;
    String _envScan;      // bus scan result, shown when the unit didn't answer

    // ── Session ─────────────────────────────────────────────────────────────
    File     _log;
    bool     _logOpen        = false;
    char     _sid[56]        = {0};
    char     _dir[80]        = {0};
    uint32_t _sessionStartMs = 0;
    uint32_t _lastEnvMs      = 0;
    int      _envCount       = 0;
    int      _audioCount     = 0;
    int      _photoCount     = 0;
    int      _gapCount       = 0;
    EnvSample _lastEnv;
    uint32_t  _lastEnvStampMs = 0;

    // ── Audio capture ───────────────────────────────────────────────────────
    // Two PSRAM chunk buffers so the SD write of a finished chunk can be sliced
    // across later frames while the mic keeps filling the other one. A single
    // buffer would mean a ~half-second hole in the tape at every chunk boundary,
    // which on an EVP recording is exactly where the interesting thing happens.
    int16_t* _chunk[2]     = {nullptr, nullptr};
    int      _active       = 0;     // buffer the mic is filling
    int      _filled       = 0;     // samples in the active buffer
    int16_t  _slice[2][GH_SLICE];   // SRAM staging — DMA-coherent, see TalkApp
    int      _sliceNext    = 0;
    int      _enqueued     = 0;
    bool     _micOn        = false;

    File     _wav;                  // chunk being flushed, slice by slice
    bool     _wavOpen      = false;
    int      _wavIdx       = 0;     // buffer index being flushed
    int      _wavSent      = 0;     // samples already written
    int      _wavTotal     = 0;
    uint32_t _wavStartMs   = 0;     // session-relative start of that chunk
    // Sized for the worst case the compiler can prove, not the case we expect:
    // _dir is 64 and _wavRel 40, so the joined path needs 105 to never truncate.
    char     _wavPath[128] = {0};
    char     _wavRel[40]   = {0};
    EnvSample _wavEnv;
    uint32_t  _wavEnvAge   = 0;

    // ── Sync ────────────────────────────────────────────────────────────────
    std::vector<String> _pending;
    bool     _syncAbort   = false;
    int      _syncIdx     = 0;
    int      _syncOk      = 0;
    int      _syncFail    = 0;
    String   _syncNote;

    // ─────────────────────────────────────────────────────────────────────────
    // Touch

    // Touch is classified on RELEASE, not on press, so a swipe can be told from a
    // tap. This mirrors SettingsApp and DndApp exactly — right-to-left goes back
    // a level, and out from the root — so there is one exit gesture to learn on
    // this device rather than one per mode.
    void _handleTouch() {
        if (g_overlayOpen) {           // drawer is open — it owns the screen
            int16_t x, y;
            _wasTouch = M5StackChan.Display().getTouch(&x, &y);
            return;
        }
        int16_t tx = 0, ty = 0;
        bool touching = M5StackChan.Display().getTouch(&tx, &ty);

        if (touching) {
            if (!_wasTouch) { _wasTouch = true; _downX = tx; _downY = ty; }
            _lastX = tx; _lastY = ty;      // track for release classification
            return;
        }
        if (!_wasTouch) return;
        _wasTouch = false;

        int dx = _lastX - _downX, dy = _lastY - _downY;
        if (dx < -GH_SWIPE_EXIT && abs(dy) < 55) { _swipeBack(); return; }
        if (abs(dx) > 14 || abs(dy) > 14) return;      // a drag, not a tap
        if (_downX < 60 && _downY < 60) return;        // reserve the crescent tab
        _onTap(_downX, _downY);
    }

    // Back a level from anywhere, including mid-recording. A swipe out of a live
    // session ends it the same way STOP does — session_end written, buffers
    // flushed, file closed — because an exit gesture must never be the one path
    // that loses the tail of a recording.
    void _swipeBack() {
        switch (_state) {
            case RUNNING:  _stopSession("swiped out");                break;
            case SYNCING:  _syncAbort = true;                         break;
            case CHOOSING: appMgr.switchTo(0);                        break;  // root → her face
        }
    }

    void _onTap(int16_t tx, int16_t ty) {
        int H = M5StackChan.Display().height();

        // Checked before anything else, so it works even in Live Capture where
        // a tap anywhere else takes a photo.
        if (bbHits(tx, ty)) { _swipeBack(); return; }

        if (_state == CHOOSING) {
            if (_hitsSwitch(tx, ty, M5StackChan.Display().width(), H)) {
                settingsSetEvpAudio(!gEvpAudio);
                _dirty = true;
                return;
            }
            // Tap the circle you want. Big targets, no scroll-then-confirm dance.
            int idx = _hitsCircle(tx, ty);
            if (idx >= 0) {
                _sel = idx;
                _dirty = true;
                if (idx == MODE_SYNC) _startSync();
                else                  _startSession(idx);
            }
            return;
        }

        if (_state == RUNNING) {
            // Bottom strip is the stop button in every mode, so Live Capture's
            // tap-to-photo can own the rest of the screen without ambiguity.
            if (ty > H - 44) { _stopSession("stopped"); return; }
            if (_mode == MODE_LIVE) _takePhoto();
            return;
        }
        // SYNCING ignores taps; it returns to the menu on its own.
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Session lifecycle

    void _startSession(int mode) {
        if (!_sdOk) {
            _sdOk = SD.begin(4, SPI, 20000000);
            if (!_sdOk) { _syncNote = "no SD card"; _dirty = true; return; }
        }
        _mode           = mode;
        _sessionStartMs = millis();
        _envCount = _audioCount = _photoCount = _gapCount = 0;
        _lastEnvMs      = 0;
        _lastEnvStampMs = 0;
        _lastGapLogMs   = 0;
        _lastRedrawMs   = 0;
        _lastEnv        = EnvSample();

        SD.mkdir("/investigations");
        char logPath[112];
        _buildSessionId(logPath, sizeof(logPath));   // also settles _dir and _sid
        SD.mkdir(_dir);
        if (mode != MODE_ROOM) { char p[96]; snprintf(p, sizeof(p), "%s/audio",  _dir); SD.mkdir(p); }
        if (mode == MODE_LIVE) { char p[96]; snprintf(p, sizeof(p), "%s/photos", _dir); SD.mkdir(p); }

        _log     = SD.open(logPath, FILE_APPEND);   // APPEND, never WRITE
        _logOpen = (bool)_log;
        if (!_logOpen) {
            Serial.printf("[ghost] manifest open failed: %s\n", logPath);
            _syncNote = "manifest open failed";
            _dirty    = true;
            return;
        }

        char kv[256];
        snprintf(kv, sizeof(kv),
                 "\"session_id\":\"%s\",\"device\":\"%s\",\"mode\":\"%s\","
                 "\"env_unit\":\"%s\",\"audio\":%s,\"photos\":%s,"
                 "\"sample_rate\":%lu,\"chunk_sec\":%lu,"
                 "\"clock\":\"%s\",\"tz_offset_min\":%d",
                 _sid, SC_DEVICE_NAME, _modeSlug(mode),
                 _envOk ? "env-iii" : "absent",
                 (mode != MODE_ROOM && gEvpAudio) ? "true" : "false",
                 mode == MODE_LIVE ? "true"  : "false",
                 (unsigned long)GH_AUDIO_RATE, (unsigned long)GH_CHUNK_SEC,
                 gClockSynced ? "server" : "device", gClockOffsetMin);
        _append("session_start", kv);

        // First ENV reading up front so even a session that dies in its first
        // second carries a baseline rather than only a header.
        _pollEnv(true);

        // The switch is authoritative over the mode: EVP Recorder with audio off
        // records env only, and says so in the manifest rather than producing a
        // session that claims to hold audio and does not.
        if (mode != MODE_ROOM && !gEvpAudio) {
            _append("info", "\"what\":\"audio_disabled_by_switch\"");
            Serial.println("[ghost] EVP audio switch is off — env only");
        } else if (mode != MODE_ROOM && !_startAudio()) {
            _append("error", "\"what\":\"audio_unavailable\"");
            Serial.println("[ghost] audio unavailable — continuing ENV-only");
        }

        _state = RUNNING;
        _dirty = true;
        Serial.printf("[ghost] session %s (%s) started\n", _sid, _modeSlug(mode));
    }

    void _stopSession(const char* why) {
        if (_state != RUNNING) return;

        // Flush whatever partial chunk is in hand — a truncated tail is still
        // recording, and dropping it would lose the last few seconds, which on
        // an investigation is the part you were about to care about.
        if (_micOn && _filled > 0) _finishChunk(_active, _filled);
        while (_wavOpen) _flushWavSlice();
        _releaseAudio();

        char kv[192];
        snprintf(kv, sizeof(kv),
                 "\"reason\":\"%s\",\"env_samples\":%d,\"audio_chunks\":%d,"
                 "\"photos\":%d,\"audio_gaps\":%d,\"duration_ms\":%lu",
                 why, _envCount, _audioCount, _photoCount, _gapCount,
                 (unsigned long)(millis() - _sessionStartMs));
        _append("session_end", kv);

        if (_logOpen) { _log.close(); _logOpen = false; }

        _state    = CHOOSING;
        _syncNote = String(_sid) + " saved";
        _dirty    = true;
        Serial.printf("[ghost] session %s ended (%s)\n", _sid, why);
    }

    void _tickSession() {
        // Pumped either side of the blocking work — refill the queue before the
        // ENV read and the SD write, and again after, so a slow frame costs one
        // slice of cushion rather than the whole of it.
        if (_micOn) _pumpAudio();

        uint32_t now = millis();
        if (now - _lastEnvMs >= GH_ENV_POLL_MS) _pollEnv(true);
        if (_wavOpen) _flushWavSlice();     // one slice per frame; mic keeps running

        if (_micOn) _pumpAudio();

        // Live Capture shows what it is capturing. The overlay is repainted over
        // each frame rather than relying on the dirty flag, because the camera
        // push overwrites the whole screen every time.
        if (_mode == MODE_LIVE && now - _lastPreviewMs >= GH_PREVIEW_MS) {
            _lastPreviewMs = now;
            if (camPreviewToScreen()) {
                _drawLiveOverlay();
                if (_micOn) _pumpAudio();   // the grab took time; refill at once
                return;                     // preview owns the screen this frame
            }
        }
        if (now - _lastRedrawMs >= 1000) { _lastRedrawMs = now; _dirty = true; }
    }
    uint32_t _lastRedrawMs = 0;
    uint32_t _lastPreviewMs = 0;

    // ─────────────────────────────────────────────────────────────────────────
    // ENV

    void _pollEnv(bool log) {
        _lastEnvMs = millis();
        if (!_envOk) return;
        EnvSample s = _env.read();
        if (!s.any()) return;
        _lastEnv        = s;
        _lastEnvStampMs = millis();
        _envCount++;
        if (log) {
            char kv[192];
            _envJson(kv, sizeof(kv), s, 0);
            _append("env", kv);
        }
    }

    // Serialise a sample as manifest fields. `ageMs` is how stale the reading
    // was when it got attached to a capture — an ENV snapshot bolted onto a
    // photo is only as good as its age, so the age travels with it.
    void _envJson(char* out, size_t n, const EnvSample& s, uint32_t ageMs) {
        char t[40] = "null", f[40] = "null", h[40] = "null", p[40] = "null";
        if (s.tempValid)  { snprintf(t, sizeof(t), "%.2f", s.tempC);
                            snprintf(f, sizeof(f), "%.2f", envToF(s.tempC)); }
        if (s.humValid())   snprintf(h, sizeof(h), "%.2f", s.humidity);
        if (s.presValid)    snprintf(p, sizeof(p), "%.1f", s.pressPa);
        // temp_c stays canonical; temp_f is derived, so a reader never has to
        // work out which unit a bare "temp" was in.
        snprintf(out, n,
                 "\"temp_c\":%s,\"temp_f\":%s,\"humidity_pct\":%s,\"pressure_pa\":%s,"
                 "\"temp_source\":\"%s\",\"env_age_ms\":%lu",
                 t, f, h, p, s.tempValid ? s.tempSource : "none", (unsigned long)ageMs);
    }

    uint32_t _envAge() const {
        return _lastEnvStampMs ? (millis() - _lastEnvStampMs) : 0;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Audio

    bool _startAudio() {
        for (int i = 0; i < 2; i++) {
            _chunk[i] = (int16_t*)heap_caps_malloc(GH_CHUNK_SAMPLES * sizeof(int16_t),
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!_chunk[i]) { Serial.println("[ghost] OOM: chunk buffer"); _releaseAudio(); return false; }
        }
        _active = _filled = _sliceNext = _enqueued = 0;

        // Speaker (I2S_NUM_1) and mic (I2S_NUM_0) share BCK/WS — the speaker must
        // be fully torn down or the mic records zeros. Same landmine as TalkApp.
        M5.Speaker.stop(0);
        M5.Speaker.end();
        delay(30);
        auto mcfg = M5.Mic.config();
        mcfg.sample_rate   = GH_AUDIO_RATE;
        mcfg.magnification = gMicMagnification;
        M5.Mic.config(mcfg);
        if (!M5.Mic.begin()) { Serial.println("[ghost] mic begin failed"); _releaseAudio(); return false; }
        _micOn = true;
        return true;
    }

    void _releaseAudio() {
        if (_micOn) {
            M5.Mic.end();
            _micOn = false;
            // Hand the shared BCK/WS lines back to the speaker, so whichever app
            // runs next doesn't inherit a device with no output.
            M5.Speaker.begin();
            M5.Speaker.setVolume(gSpeakerVolume);
        }
        if (_wavOpen) { _wav.close(); _wavOpen = false; }
        for (int i = 0; i < 2; i++)
            if (_chunk[i]) { heap_caps_free(_chunk[i]); _chunk[i] = nullptr; }
    }

    // Keep the mic's 2-deep request queue full, draining each completed staging
    // slice into the PSRAM chunk. Unlike TalkApp's tight capture loop this must
    // NOT block — a Ghost session runs for as long as the room is interesting,
    // and loop() still has a camera server and a drawer to service. The queue
    // plus the DMA ring gives ~128 ms of cushion per frame, which is ample so
    // long as nothing here blocks longer than that.
    void _pumpAudio() {
        // Both slots drained before we got back here: nothing was pending, so
        // whatever the mic heard in that window is gone. Log the hole rather
        // than let the tape read as continuous when it isn't.
        if (_enqueued >= 2 && M5.Mic.isRecording() == 0) _logGap();

        while (M5.Mic.isRecording() < 2) {
            // The oldest slot completes first, and _sliceNext is the one we are
            // about to reuse — so it is exactly the one holding finished audio.
            if (_enqueued >= 2) _drainSlice(_slice[_sliceNext], GH_SLICE);
            if (!M5.Mic.record(_slice[_sliceNext], GH_SLICE, GH_AUDIO_RATE)) break;
            _sliceNext ^= 1;
            if (_enqueued < 2) _enqueued++;
        }
    }

    void _drainSlice(const int16_t* src, int count) {
        int room = GH_CHUNK_SAMPLES - _filled;
        int take = min(count, room);
        memcpy(&_chunk[_active][_filled], src, take * sizeof(int16_t));
        _filled += take;

        if (_filled >= GH_CHUNK_SAMPLES) {
            int done = _active;
            _active ^= 1;
            _filled  = 0;
            // Carry the overflow into the fresh buffer so no sample is dropped
            // at a chunk boundary.
            int rest = count - take;
            if (rest > 0) {
                memcpy(_chunk[_active], src + take, rest * sizeof(int16_t));
                _filled = rest;
            }
            _finishChunk(done, GH_CHUNK_SAMPLES);
        }
    }

    // Rate-limited: every gap is counted, but at most one line per second reaches
    // the card. Each _append() is an SD flush, and a device slow enough to be
    // dropping slices must not then be asked to write a line about every one —
    // that feedback loop would turn a hiccup into a stall.
    void _logGap() {
        _gapCount++;
        uint32_t now = millis();
        if (_lastGapLogMs && now - _lastGapLogMs < 1000) return;
        _lastGapLogMs = now;
        char kv[96];
        snprintf(kv, sizeof(kv), "\"what\":\"mic_queue_underrun\",\"gaps_total\":%d", _gapCount);
        _append("audio_gap", kv);
    }
    uint32_t _lastGapLogMs = 0;

    // Open the WAV for a completed chunk and write its header. The samples then
    // stream out over the following frames via _flushWavSlice(), so the mic is
    // never starved by a 320 KB blocking write.
    void _finishChunk(int idx, int samples) {
        while (_wavOpen) _flushWavSlice();   // previous chunk must land first

        _audioCount++;
        snprintf(_wavRel,  sizeof(_wavRel),  "audio/chunk_%04d.wav", _audioCount);
        snprintf(_wavPath, sizeof(_wavPath), "%s/%s", _dir, _wavRel);

        _wav = SD.open(_wavPath, FILE_WRITE);
        if (!_wav) {
            Serial.printf("[ghost] wav open failed: %s\n", _wavPath);
            _audioCount--;
            return;
        }
        uint8_t hdr[44];
        _wavHeader(hdr, samples, GH_AUDIO_RATE);
        _wav.write(hdr, sizeof(hdr));

        _wavOpen    = true;
        _wavIdx     = idx;
        _wavSent    = 0;
        _wavTotal   = samples;
        _wavEnv     = _lastEnv;
        _wavEnvAge  = _envAge();
        // Chunk start = now minus its own duration; the manifest timestamps the
        // beginning of the audio, not the moment the file happened to close.
        uint32_t elapsed = millis() - _sessionStartMs;
        uint32_t durMs   = (uint32_t)((uint64_t)samples * 1000 / GH_AUDIO_RATE);
        _wavStartMs = (elapsed > durMs) ? elapsed - durMs : 0;
    }

    void _flushWavSlice() {
        if (!_wavOpen) return;
        int remain  = _wavTotal - _wavSent;
        int samples = min(remain, GH_WRITE_SLICE / (int)sizeof(int16_t));
        if (samples > 0) {
            size_t want = samples * sizeof(int16_t);
            size_t got  = _wav.write((const uint8_t*)&_chunk[_wavIdx][_wavSent], want);
            if (got != want) {          // card full or yanked mid-chunk
                _wav.close();
                SD.remove(_wavPath);    // a truncated WAV is not evidence
                _wavOpen = false;
                _audioCount--;
                _append("error", "\"what\":\"audio_write_failed\"");
                return;
            }
            _wavSent += samples;
        }
        if (_wavSent < _wavTotal) return;

        _wav.flush();
        _wav.close();
        _wavOpen = false;

        char env[192];
        _envJson(env, sizeof(env), _wavEnv, _wavEnvAge);
        char kv[384];
        snprintf(kv, sizeof(kv),
                 "\"file\":\"%s\",\"start_ms\":%lu,\"duration_ms\":%lu,"
                 "\"sample_rate\":%lu,\"channels\":1,\"bits\":16,%s",
                 _wavRel, (unsigned long)_wavStartMs,
                 (unsigned long)((uint64_t)_wavTotal * 1000 / GH_AUDIO_RATE),
                 (unsigned long)GH_AUDIO_RATE, env);
        _append("audio", kv);
        _dirty = true;
    }

    static void _wavHeader(uint8_t* h, int samples, uint32_t rate) {
        uint32_t d = (uint32_t)samples * 2, f = d + 36, br = rate * 2;
        memcpy(h, "RIFF", 4);
        h[4]=f; h[5]=f>>8; h[6]=f>>16; h[7]=f>>24;
        memcpy(h+8,  "WAVEfmt ", 8);
        h[16]=16; h[17]=0; h[18]=0; h[19]=0;       // fmt chunk size
        h[20]=1;  h[21]=0;                          // PCM
        h[22]=1;  h[23]=0;                          // mono
        h[24]=rate; h[25]=rate>>8; h[26]=rate>>16; h[27]=rate>>24;
        h[28]=br; h[29]=br>>8; h[30]=br>>16; h[31]=br>>24;
        h[32]=2;  h[33]=0;                          // block align
        h[34]=16; h[35]=0;                          // bits per sample
        memcpy(h+36, "data", 4);
        h[40]=d; h[41]=d>>8; h[42]=d>>16; h[43]=d>>24;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Photo (Live Capture only)

    void _takePhoto() {
        char rel[40], path[128];
        snprintf(rel,  sizeof(rel),  "photos/photo_%04d.jpg", _photoCount + 1);
        snprintf(path, sizeof(path), "%s/%s", _dir, rel);

        // The camera grab + JPEG encode + SD write takes longer than the mic's
        // queue cushion, so audio WILL drop a slice here. _pumpAudio() notices
        // and logs an audio_gap; the photo entry sits next to it in the manifest
        // so the hole in the tape is explained rather than mysterious.
        size_t bytes = camCaptureToSd(path);
        if (bytes == 0) {
            _append("error", "\"what\":\"photo_failed\"");
            _dirty = true;
            return;
        }
        _photoCount++;

        char env[192];
        _envJson(env, sizeof(env), _lastEnv, _envAge());
        char kv[384];
        snprintf(kv, sizeof(kv), "\"file\":\"%s\",\"bytes\":%u,%s",
                 rel, (unsigned)bytes, env);
        _append("photo", kv);
        _dirty = true;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Manifest — the ONLY path that touches the log file.

    void _append(const char* type, const char* fields) {
        if (!_logOpen) return;
        char rtc[32];
        _rtcStamp(rtc, sizeof(rtc));
        char rtcField[36];
        // No RTC → JSON null, not a fabricated date. `ms` is always authoritative.
        if (rtc[0]) snprintf(rtcField, sizeof(rtcField), "\"%s\"", rtc);
        else        snprintf(rtcField, sizeof(rtcField), "null");

        char line[640];
        int n = snprintf(line, sizeof(line),
                         "{\"type\":\"%s\",\"ms\":%lu,\"rtc\":%s%s%s}\n",
                         type, (unsigned long)(millis() - _sessionStartMs), rtcField,
                         (fields && *fields) ? "," : "", (fields && *fields) ? fields : "");
        if (n <= 0) return;
        _log.print(line);
        _log.flush();   // every write, every time
    }

    // ISO-8601 local time from the RTC, or "" when the clock was never set —
    // in which case the ms offset is the only truth and the manifest says so.
    void _rtcStamp(char* out, size_t n) {
        out[0] = '\0';
        if (!M5.Rtc.isEnabled()) return;
        auto d = M5.Rtc.getDate();
        auto t = M5.Rtc.getTime();
        if (d.year < 2020) return;   // unset clock — don't invent a timestamp
        snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d",
                 (int)d.year, (int)d.month, (int)d.date,
                 (int)t.hours, (int)t.minutes, (int)t.seconds);
    }

    // Settles _sid and _dir, and returns the manifest path in `logPath`.
    // The RTC only resolves to the second, so stopping and immediately restarting
    // can land on an id that already exists — which, with FILE_APPEND, would grow
    // a SECOND session onto the first one's log. Suffix until the name is free.
    void _buildSessionId(char* logPath, size_t logLen) {
        char stem[48];   // generous: SC_DEVICE_NAME is a build flag, not a fixed literal
        bool haveRtc = false;
        if (M5.Rtc.isEnabled()) {
            auto d = M5.Rtc.getDate();
            auto t = M5.Rtc.getTime();
            if (d.year >= 2020) {
                snprintf(stem, sizeof(stem), "%s_%04d%02d%02d_%02d%02d%02d",
                         SC_DEVICE_NAME, (int)d.year, (int)d.month, (int)d.date,
                         (int)t.hours, (int)t.minutes, (int)t.seconds);
                haveRtc = true;
            }
        }
        if (!haveRtc)
            snprintf(stem, sizeof(stem), "%s_uptime_%010lu",
                     SC_DEVICE_NAME, (unsigned long)millis());

        for (int n = 0; ; n++) {
            if (n == 0) snprintf(_sid, sizeof(_sid), "%s", stem);
            else        snprintf(_sid, sizeof(_sid), "%s_%d", stem, n);
            snprintf(_dir, sizeof(_dir), "/investigations/%s", _sid);
            snprintf(logPath, logLen, "%s/manifest.ndjson", _dir);
            if (!SD.exists(logPath) || n >= 9) return;   // 9 tries, then take it
        }
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Sync — offline-first: a session is complete on SD the moment it ends, and
    // upload is a separate, explicit act. Dio records in places with no WiFi.

    void _startSync() {
        _pending.clear();
        _syncIdx = _syncOk = _syncFail = 0;
        _syncAbort = false;
        _syncNote = "";

        if (!_sdOk) _sdOk = SD.begin(4, SPI, 20000000);
        if (!_sdOk)               { _syncNote = "no SD card";  _dirty = true; return; }
        if (WiFi.status() != WL_CONNECTED) { _syncNote = "no WiFi"; _dirty = true; return; }
        if (gSrvHost.length() == 0 || gSrvPort == 0) { _syncNote = "no server set"; _dirty = true; return; }

        File root = SD.open("/investigations");
        if (root && root.isDirectory()) {
            for (;;) {
                File e = root.openNextFile();
                if (!e) break;
                if (e.isDirectory()) {
                    String nm = String(e.name());
                    int slash = nm.lastIndexOf('/');
                    if (slash >= 0) nm = nm.substring(slash + 1);
                    String marker = "/investigations/" + nm + "/.synced";
                    if (!SD.exists(marker.c_str())) _pending.push_back(nm);
                }
                e.close();
            }
            root.close();
        }
        if (_pending.empty()) { _syncNote = "nothing to sync"; _dirty = true; return; }

        _state = SYNCING;
        _dirty = true;
        Serial.printf("[ghost] sync: %d session(s) pending\n", (int)_pending.size());
    }

    // One session per update() — the screen stays responsive between them and a
    // stall on one session can't wedge the whole loop.
    void _tickSync() {
        // Abort takes effect between sessions, never mid-upload: a half-sent
        // bundle would leave a partial file on Nyx, and finishing the one in
        // flight costs a second or two.
        if (_syncAbort) {
            _syncAbort = false;
            _syncNote  = String(_syncOk) + " synced, stopped";
            _state     = CHOOSING;
            _dirty     = true;
            return;
        }
        if (_syncIdx >= (int)_pending.size()) {
            _syncNote = String(_syncOk) + " synced";
            if (_syncFail) _syncNote += ", " + String(_syncFail) + " failed";
            _state = CHOOSING;
            _dirty = true;
            return;
        }
        String sid = _pending[_syncIdx++];
        if (_syncSession(sid)) _syncOk++; else _syncFail++;
        _dirty = true;
    }

    bool _syncSession(const String& sid) {
        String base = "/investigations/" + sid;
        Serial.printf("[ghost] syncing %s\n", sid.c_str());

        if (!_uploadFile(sid, base + "/manifest.ndjson", "manifest.ndjson")) return false;
        if (!_uploadDir(sid, base + "/audio",  "audio"))  return false;
        if (!_uploadDir(sid, base + "/photos", "photos")) return false;
        if (!_finalize(sid)) return false;

        File m = SD.open((base + "/.synced").c_str(), FILE_WRITE);
        if (m) { m.print("ok\n"); m.close(); }
        return true;
    }

    bool _uploadDir(const String& sid, const String& path, const char* rel) {
        File dir = SD.open(path.c_str());
        if (!dir || !dir.isDirectory()) return true;   // mode didn't produce these
        bool ok = true;
        for (;;) {
            File f = dir.openNextFile();
            if (!f) break;
            String nm = String(f.name());
            int slash = nm.lastIndexOf('/');
            if (slash >= 0) nm = nm.substring(slash + 1);
            f.close();
            if (!_uploadFile(sid, path + "/" + nm, String(rel) + "/" + nm)) { ok = false; break; }
        }
        dir.close();
        return ok;
    }

    // Streamed straight off the card — a 320 KB WAV never lands in RAM.
    bool _uploadFile(const String& sid, const String& sdPath, const String& relPath) {
        File f = SD.open(sdPath.c_str());
        if (!f) return false;
        size_t len = f.size();

        WiFiClientSecure tls; tls.setInsecure(); tls.setTimeout(20);
        HTTPClient http;
        String url = "/investigations/" + sid + "/file";
        if (!http.begin(tls, gSrvHost.c_str(), gSrvPort, url.c_str(), true)) { f.close(); return false; }
        http.setAuthorization(gSrvUser.c_str(), gSrvPass.c_str());
        http.addHeader("X-Ph3b3-Device", SC_DEVICE_NAME);
        http.addHeader("X-Inv-Path", relPath);
        http.addHeader("Content-Type", "application/octet-stream");
        http.setTimeout(20000);
        int code = http.sendRequest("POST", &f, len);
        http.end();
        f.close();

        if (code != 200) Serial.printf("[ghost] upload %s → %d\n", relPath.c_str(), code);
        return code == 200;
    }

    bool _finalize(const String& sid) {
        WiFiClientSecure tls; tls.setInsecure(); tls.setTimeout(20);
        HTTPClient http;
        String url = "/investigations/" + sid + "/finalize";
        if (!http.begin(tls, gSrvHost.c_str(), gSrvPort, url.c_str(), true)) return false;
        http.setAuthorization(gSrvUser.c_str(), gSrvPass.c_str());
        http.addHeader("X-Ph3b3-Device", SC_DEVICE_NAME);
        http.addHeader("Content-Type", "application/json");
        http.setTimeout(20000);
        int code = http.POST("{}");
        http.end();
        return code == 200;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Screen — deliberately plain. Ghost Hunting logs silently; the display is
    // for confirming she is recording, not for reading the room off her face.

    static uint16_t _c(uint8_t r, uint8_t g, uint8_t b) {
        return M5StackChan.Display().color565(r, g, b);
    }

    void _header(const char* title) {
        auto& d = M5StackChan.Display();
        d.fillScreen(TFT_BLACK);

        // Crescent tab — this app owns the screen, so loop() skips the face push
        // and nothing else ever draws it. Without this the drawer handle is
        // invisible and the mode looks like it has no exit at all.
        d.fillSmoothCircle(22, 22, 14, _c(200, 100, 255));
        d.fillSmoothCircle(30, 20, 14, TFT_BLACK);

        bbDraw(false);   // shared control; raw RGB here, not the face's BGR swap

        d.setTextDatum(top_center);
        d.setTextSize(1);
        d.setTextColor(_c(120, 60, 200), TFT_BLACK);
        d.drawString(title, d.width() / 2, 8);
    }

    void _drawMenu() {
        auto& d = M5StackChan.Display();
        int W = d.width(), H = d.height();
        d.startWrite();
        _header("GHOST HUNTING");

        d.setTextDatum(top_center);
        d.setTextColor(_c(70, 70, 110), TFT_BLACK);
        d.drawString("tap a mode   |   < swipe to exit", W / 2, 24);

        for (int i = 0; i < MODE_N; i++) {
            int cx = GH_CX[i], cy = GH_CY[i];
            bool sync = (i == MODE_SYNC);
            d.fillSmoothCircle(cx, cy, GH_CIRC_R, _c(22, 10, 55));
            // Sync is an action, not a recording mode — cyan sets it apart from
            // the three that capture something.
            for (int k = 0; k < 2; k++)      // 2 px ring, drawn as two circles
                d.drawCircle(cx, cy, GH_CIRC_R - k,
                             sync ? _c(60, 200, 220) : _c(120, 70, 230));
            d.setTextDatum(middle_center);
            d.setTextSize(2);
            d.setTextColor(sync ? _c(120, 225, 235) : TFT_CYAN, _c(22, 10, 55));
            d.drawString(_modeShort(i), cx, cy - 7);
            d.setTextSize(1);
            d.setTextColor(_c(120, 115, 160), _c(22, 10, 55));
            d.drawString(_modeTiny(i), cx, cy + 12);
        }

        d.setTextDatum(bottom_center);
        d.setTextSize(1);
        d.setTextColor(_c(90, 90, 130), TFT_BLACK);

        // EVP audio switch — the mic is the point of a hunt, so whether it is
        // armed should be visible on the way in, not buried in Settings.
        int sx = W - SW_W - 12, sy = H - 24, r = SW_H / 2;
        d.setTextDatum(middle_right);
        d.setTextColor(gEvpAudio ? _c(180, 150, 230) : _c(90, 90, 130), TFT_BLACK);
        d.drawString("EVP audio", sx - 8, sy + r);
        d.fillRoundRect(sx, sy, SW_W, SW_H, r,
                        gEvpAudio ? _c(140, 20, 255) : _c(42, 33, 69));
        d.fillSmoothCircle(gEvpAudio ? (sx + SW_W - r) : (sx + r), sy + r, r - 2,
                           gEvpAudio ? _c(210, 170, 255) : _c(110, 100, 150));

        // When the ENV-III is missing, the footer carries the bus scan instead of
        // a bare "not detected" — the scan is the difference between a diagnosis
        // and a shrug.
        String foot = _syncNote.length() ? _syncNote
                    : (_sdOk ? (_envOk ? "tap centre to start" : _envScan)
                             : "no SD card");
        d.setTextColor(_syncNote.length() ? _c(90, 160, 120)
                                          : (_sdOk && _envOk ? _c(80, 100, 80) : _c(170, 90, 70)),
                       TFT_BLACK);
        d.drawString(foot, W / 2, H - 8);
        d.endWrite();
    }

    // Drawn ON TOP of a camera frame, so it stays sparse — the picture is the
    // point. Timer, counters, and the two controls that must always be reachable.
    void _drawLiveOverlay() {
        auto& d = M5StackChan.Display();
        int W = d.width(), H = d.height();
        uint32_t sec = (millis() - _sessionStartMs) / 1000;

        d.fillRect(0, 0, W, 20, TFT_BLACK);
        d.setTextDatum(middle_left);
        d.setTextSize(1);
        d.setTextColor(_c(90, 255, 30), TFT_BLACK);      // same green as the tally
        char buf[48];
        snprintf(buf, sizeof(buf), "REC %02lu:%02lu",
                 (unsigned long)(sec / 60), (unsigned long)(sec % 60));
        d.drawString(buf, 8, 10);
        d.setTextDatum(middle_right);
        d.setTextColor(_c(150, 150, 190), TFT_BLACK);
        snprintf(buf, sizeof(buf), "aud %d  pic %d  env %d",
                 _audioCount, _photoCount, _envCount);
        d.drawString(buf, W - 8, 10);

        d.fillRect(0, H - 20, W, 20, TFT_BLACK);
        d.setTextDatum(middle_center);
        d.setTextColor(_c(120, 115, 160), TFT_BLACK);
        d.drawString("tap to photograph   |   < swipe to stop", W / 2, H - 10);
    }

    void _drawRunning() {
        auto& d = M5StackChan.Display();
        int W = d.width(), H = d.height();
        uint32_t sec = (millis() - _sessionStartMs) / 1000;

        d.startWrite();
        _header("RECORDING");

        d.setTextDatum(top_center);
        d.setTextSize(2);
        d.setTextColor(TFT_CYAN, TFT_BLACK);
        d.drawString(_modeName(_mode), W / 2, 26);

        char buf[64];
        snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu",
                 (unsigned long)(sec / 3600), (unsigned long)((sec / 60) % 60),
                 (unsigned long)(sec % 60));
        d.setTextSize(3);
        d.setTextColor(_c(200, 80, 80), TFT_BLACK);
        d.drawString(buf, W / 2, 56);

        d.setTextSize(1);
        d.setTextColor(_c(130, 130, 170), TFT_BLACK);
        snprintf(buf, sizeof(buf), "env %d   audio %d   photos %d",
                 _envCount, _audioCount, _photoCount);
        d.drawString(buf, W / 2, 100);

        // Latest ENV, shown only as a liveness cue — the log is the record.
        if (_lastEnv.any()) {
            char t[16] = "--", h[16] = "--", p[16] = "--";
            if (_lastEnv.tempValid) snprintf(t, sizeof(t), "%.1fF", envToF(_lastEnv.tempC));
            if (_lastEnv.humValid()) snprintf(h, sizeof(h), "%.0f%%", _lastEnv.humidity);
            if (_lastEnv.presValid) snprintf(p, sizeof(p), "%.2finHg", envToInHg(_lastEnv.pressPa));
            snprintf(buf, sizeof(buf), "%s  %s  %s", t, h, p);
        } else {
            snprintf(buf, sizeof(buf), "%s", _envOk ? "env: waiting" : "env: no unit");
        }
        d.setTextColor(_c(100, 140, 120), TFT_BLACK);
        d.drawString(buf, W / 2, 116);

        d.setTextDatum(middle_center);
        d.setTextColor(_c(90, 90, 130), TFT_BLACK);
        d.drawString(_mode == MODE_LIVE ? "tap to photograph  |  < swipe to stop"
                                        : "logging silently  |  < swipe to stop",
                     W / 2, H - 62);

        d.fillRoundRect(8, H - 40, W - 16, 34, 5, _c(30, 12, 12));
        d.drawRoundRect(8, H - 40, W - 16, 34, 5, _c(150, 60, 60));
        d.setTextColor(_c(220, 130, 130), _c(30, 12, 12));
        d.drawString("STOP", W / 2, H - 23);
        d.endWrite();
    }

    void _drawSync() {
        auto& d = M5StackChan.Display();
        int W = d.width(), H = d.height();
        d.startWrite();
        _header("SYNC TO NYX");
        d.setTextDatum(middle_center);
        d.setTextSize(2);
        d.setTextColor(TFT_CYAN, TFT_BLACK);
        char buf[48];
        snprintf(buf, sizeof(buf), "%d / %d", _syncIdx, (int)_pending.size());
        d.drawString(buf, W / 2, H / 2 - 10);
        d.setTextSize(1);
        d.setTextColor(_c(110, 110, 150), TFT_BLACK);
        d.drawString(_syncIdx < (int)_pending.size() ? _pending[_syncIdx].c_str() : "finishing",
                     W / 2, H / 2 + 20);
        d.setTextColor(_c(90, 90, 130), TFT_BLACK);
        d.drawString("< swipe to stop after this one", W / 2, H - 18);
        d.endWrite();
    }
};
