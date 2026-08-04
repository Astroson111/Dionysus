#pragma once
// ── VAD voice-endpointing streamer (Phase 3a: LOG-ONLY, no cutoff) ────────────
// Streams 16 kHz mic frames to Nyx's /vad/stream over WSS while she records, so
// the server's Silero VAD can tell when the speaker stopped. Runs on the SECOND
// CORE so it never steals a cycle from the tight I2S capture loop (the mic-drop
// landmine): the capture loop only does one fast lock-free ring push per chunk;
// all TLS/network work happens here on core 0.
//
// The WSS link is PERSISTENT across turns: opened once, re-armed per recording with
// {"cmd":"reset"} (which is what the server's control channel is for), and rebuilt
// only if it actually dies. Standing up a fresh TLS context per turn is what broke
// continuous endpointing — after the first chat turn the heap could no longer field
// a second context, so connect() failed and every later turn lost its endpoint.
//
// If the link fails, VAD is silently unavailable that turn — capture is never
// affected (push() drops on a full ring; the record buffer is untouched).
//
// Hand-rolled minimal WS client (RFC 6455 client subset): upgrade handshake,
// masked binary send, one small text-frame read. No external library.
#include <WiFiClientSecure.h>
#include <M5Unified.h>
#include "mbedtls/base64.h"
#include "esp_random.h"

extern String gSrvHost;
extern int    gSrvPort;
extern String gSrvUser;
extern String gSrvPass;

class VadStream {
public:
    void begin() {
        // Persistent worker pinned to core 0 (loopTask runs core 1). Generous stack
        // for the mbedtls TLS handshake.
        xTaskCreatePinnedToCore(_trampoline, "vad", 10240, this, 1, &_task, 0);
    }

    // main core — called from _startRecording(), once per capture.
    void arm() {
        _ringHead = _ringTail = 0; _endpointMs = 0; _endpointFrameMs = 0; _connected = false;
        _why = "pending"; _heapFree = 0; _heapMax = 0; _sessionDone = false;
        _arm = true;
        __sync_synchronize();   // fields above must be visible before the worker claims this turn
        _armGen++;              // LAST: the generation bump is what wakes core 0
    }

    // main core — one FAST push per mic chunk from inside the tight capture loop.
    // Lock-free SPSC ring; drops silently if full (VAD tolerates gaps, capture does not).
    void push(const int16_t* s, int n) {
        if (!_arm) return;
        uint32_t h = _ringHead;
        for (int i = 0; i < n; i++) {
            uint32_t nx = (h + 1) & (RING - 1);
            if (nx == _ringTail) break;         // full → drop remainder
            _ring[h] = s[i];
            h = nx;
        }
        // RELEASE barrier: on the dual Xtensa cores, `volatile` blocks compiler reordering
        // but emits NO hardware fence — core-0 could see the new _ringHead before these
        // _ring[] writes land, then _popFrame reads stale/garbage slots. MEMW fixes it.
        __sync_synchronize();
        _ringHead = h;
    }

    void     disarm()     { _arm = false; }
    uint32_t endpointMs() { return _endpointMs; }   // 0 = none seen (RECEIPT time — break trigger)
    // Phase 3b: frame-time (ms into THIS capture) where Silero declared speech→silence —
    // the server's "t". 0 = none. Trim the record buffer to THIS, not endpointMs(), so the
    // cut matches when the speaker actually stopped rather than when the WSS event arrived.
    uint32_t endpointFrameMs() { return _endpointFrameMs; }
    // True once the WSS session handshakes this turn. false → VAD degraded (capture falls
    // back to the cap); the record loop surfaces a "voice endpoint offline" notice on screen.
    bool     streamOk()   { return _connected; }

    // ── Why THIS turn went the way it did ────────────────────────────────────
    // Every diagnostic in here used to be a Serial.println, and this unit's USB
    // serial is silent — so a working turn and a failing one were indistinguishable
    // from outside, which is why "it endpointed once and never again" was never
    // chased down. These are read on the main core after the capture and reported
    // to the screen + /vad/turn.
    //   pending | connect | handshake | send | no-event | ok
    const char* why()      { return (const char*)_why; }
    // Heap sampled at the START of every turn, reused link or not. Largest-free-block
    // collapsing across a session is what killed the old per-turn TLS handshake; with
    // a persistent link this should now stay flat, and if it doesn't, that is the
    // finding.
    uint32_t heapFree()    { return _heapFree; }
    uint32_t heapMax()     { return _heapMax; }
    // disarm() only sets a flag; the core-0 worker still has to finish streaming and
    // drain the ring before why() is final. Poll this before reading the outcome, or
    // you race the worker and report "pending" on a turn that actually succeeded.
    bool     sessionDone() { return _sessionDone; }

private:
    // 4 × 512-sample frames (power of 2), ~128 ms. Was 8192 (~512 ms) = 16 KB of
    // STATIC internal RAM, which is memory the mbedtls handshake needs more than the
    // stream needs depth: the worker drains a frame every ~4 ms, so four frames is
    // ample slack, and push() drops on a full ring — VAD tolerates gaps, capture is
    // never affected. Frees 12 KB.
    static const uint32_t RING = 2048;
    volatile int16_t  _ring[RING];
    volatile uint32_t _ringHead = 0, _ringTail = 0;
    volatile bool     _arm = false;
    volatile uint32_t _endpointMs = 0;
    volatile uint32_t _endpointFrameMs = 0;   // frame-time ms of the endpoint (from server "t")
    volatile bool     _connected = false;     // link was usable for this turn
    const char* volatile _why = "pending";    // outcome tag, written core-0 / read core-1
    volatile uint32_t _heapFree = 0, _heapMax = 0;   // sampled just before connect()
    volatile bool     _sessionDone = false;   // core-0 has finished; _why is settled
    volatile uint32_t _armGen = 0;            // bumped by arm() on the main core
    uint32_t          _servedGen = 0;         // core-0 only: last turn this worker served
    TaskHandle_t      _task = nullptr;

    // The PERSISTENT link. Core-0 only — never touched from the main core. Held as
    // a member, not a per-turn stack object, so one TLS context serves every turn:
    // standing a fresh one up each time is what exhausted the heap after turn 1.
    WiFiClientSecure  _cli;
    bool              _linkUp = false;        // handshaked and believed good

    static void _trampoline(void* p) { ((VadStream*)p)->_run(); }

    // Wait for a turn we have not served yet, serve it, repeat.
    //
    // This used to be `while(!_arm) …; _session(); while(_arm) …;` — an EDGE
    // handshake, and it dropped turns. After _session() returned, the task
    // evaluated `while(_arm)` meaning "hold until the capture disarms"; if the
    // NEXT capture's arm() landed in that window (TLS teardown in cli.stop() can
    // outlast it), the task read that arm as "not disarmed yet" and waited —
    // swallowing the whole next turn. No session, no stream, VAD silently off,
    // freeing only when that turn disarmed, by which point it was over. That is
    // the "endpoints once after boot and never again" everyone kept hitting.
    //
    // A generation counter is durable state instead of an edge: arm() bumps it,
    // the worker records what it has served, and a bump can never be missed no
    // matter how the two cores interleave.
    void _run() {
        for (;;) {
            while (_armGen == _servedGen) {
                _idleService();        // keep the persistent link healthy between turns
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            _servedGen = _armGen;      // claim this turn before running it
            if (_arm) {
                _turn();
            } else {
                _why = "skipped";      // capture ended before we got scheduled — say so
            }
            _sessionDone = true;       // _why/_heap* are final once we're here, by ANY exit
        }
    }

    // Between turns: notice a dead socket, and discard anything the server left in
    // the buffer so a stale frame can't be misread as the NEXT turn's endpoint.
    void _idleService() {
        if (!_linkUp) return;
        if (!_cli.connected()) { _linkUp = false; _cli.stop(); return; }
        while (_cli.available()) _cli.read();
    }

    // Bring the persistent link up if it isn't. Returns false with _why set.
    bool _ensureLink() {
        if (_linkUp && _cli.connected()) return true;   // reuse — no handshake, no allocation
        _linkUp = false;
        _cli.stop();
        _cli.setInsecure();          // encrypted; not yet cert-pinned (see Helios CA note)
        _cli.setTimeout(3000);
        if (!_cli.connect(gSrvHost.c_str(), gSrvPort)) { _why = "connect";   return false; }
        if (!_handshake(_cli))                         { _why = "handshake"; _cli.stop(); return false; }
        _linkUp = true;
        return true;
    }

    void _dropLink(const char* why) { _why = why; _linkUp = false; _cli.stop(); }

    // Clean release: WS close frame, then tear the TLS context down so the heap
    // goes back. Close-notify wait is capped — a slow peer must not hold the
    // memory (and the turn) hostage.
    void _closeLink() {
        if (!_linkUp) return;
        _wsSend(_cli, 0x8, nullptr, 0);   // WS close
        _cli.setTimeout(500);
        _cli.stop();
        _linkUp = false;
    }

    // One capture on the PERSISTENT link.
    //
    // This used to stand up a whole TLS session per turn and tear it down at the
    // end. That is what actually broke continuous VAD: after the first chat turn
    // the heap could no longer field a second TLS context, so cli.connect() failed
    // and every later turn silently lost its endpoint — the same exhaustion that
    // killed the Argus heartbeat and the /vad/turn POST, while /transcribe and
    // /chat kept working on their already-established client. The server was always
    // built for a long-lived socket: its "reset" command re-arms the monitor per
    // recording. So connect once, reset per turn, and only reconnect if the link
    // actually dies.
    void _turn() {
        // Sampled every turn, reused link or not — this is the number that shows
        // headroom trending down before anything visibly fails.
        _heapFree = ESP.getFreeHeap();
        _heapMax  = ESP.getMaxAllocHeap();

        if (!_ensureLink()) return;
        _connected = true;

        // Re-arm the server's monitor for THIS recording (fresh Silero state).
        if (!_wsSend(_cli, 0x1, (const uint8_t*)"{\"cmd\":\"reset\"}", 15)) { _dropLink("send"); return; }
        _idleService();   // drop anything buffered before this turn's frames start

        int16_t  frame[512];
        uint32_t sent = 0;
        while (_arm) {
            if (_popFrame(frame) == 512) {
                if (!_wsSend(_cli, 0x2, (const uint8_t*)frame, 1024)) { _dropLink("send"); return; }
                sent++;
            } else {
                vTaskDelay(pdMS_TO_TICKS(4));
            }
            _pollEndpoint(_cli);
        }
        // Drain the last partial ring. NO close frame and NO stop() — the link
        // stays up for the next turn; tearing it down here is the bug.
        while (_popFrame(frame) == 512) {
            if (!_wsSend(_cli, 0x2, (const uint8_t*)frame, 1024)) { _dropLink("send"); return; }
            _pollEndpoint(_cli);
        }
        _why = _endpointMs ? "ok" : "no-event";
        // Hand the memory BACK before /transcribe and /chat run. Measured: a resident
        // TLS context costs ~41 KB of largest-contiguous internal RAM (77.8 KB free
        // during turn 1's capture vs 36.9 KB once one is held), and this chip cannot
        // field two. Keeping the link open across turns — which is what the previous
        // commit did — just moved the starvation onto TalkApp and the WiFi supplicant.
        // The two are never needed at once: VAD streams during the capture, TalkApp
        // talks after it. So each side releases at the handover.
        _closeLink();
        Serial.printf("[vad] turn end — sent %u frames, endpoint %s, link released\n",
                      sent, _endpointMs ? "SEEN" : "not seen");
    }

    // pop exactly one 512-sample frame if available
    int _popFrame(int16_t* out) {
        uint32_t h = _ringHead, t = _ringTail;
        if (((h - t) & (RING - 1)) < 512) return 0;
        __sync_synchronize();   // ACQUIRE: pair with push()'s RELEASE — the _ring[] reads below
                                // must observe the writes that preceded this _ringHead value
        for (int i = 0; i < 512; i++) { out[i] = _ring[t]; t = (t + 1) & (RING - 1); }
        _ringTail = t;
        return 512;
    }

    int _rd(WiFiClientSecure& cli) {
        uint32_t t0 = millis();
        while (!cli.available()) { if (millis() - t0 > 250 || !cli.connected()) return -1; vTaskDelay(1); }
        return cli.read();
    }

    bool _handshake(WiFiClientSecure& cli) {
        uint8_t rnd[16]; for (int i = 0; i < 16; i++) rnd[i] = esp_random() & 0xFF;
        unsigned char key[32]; size_t kl = 0;
        mbedtls_base64_encode(key, sizeof(key), &kl, rnd, 16); key[kl] = 0;
        String up = gSrvUser + ":" + gSrvPass;
        unsigned char au[200]; size_t al = 0;
        mbedtls_base64_encode(au, sizeof(au), &al, (const unsigned char*)up.c_str(), up.length()); au[al] = 0;
        String req = String("GET /vad/stream HTTP/1.1\r\nHost: ") + gSrvHost + ":" + String(gSrvPort) +
            "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + (char*)key +
            "\r\nSec-WebSocket-Version: 13\r\nAuthorization: Basic " + (char*)au +
            "\r\nX-Ph3b3-Device: " SC_DEVICE_NAME "\r\n\r\n";
        cli.print(req);
        String line = cli.readStringUntil('\n');            // status line
        bool ok = line.indexOf("101") >= 0;
        while (cli.connected()) {                            // consume headers to blank line
            String h = cli.readStringUntil('\n');
            if (h.length() <= 1) break;
        }
        return ok;
    }

    // Send one WS frame (client → server MUST mask). len<65536.
    bool _wsSend(WiFiClientSecure& cli, uint8_t opcode, const uint8_t* data, size_t len) {
        uint8_t hdr[8]; int hl = 0;
        hdr[hl++] = 0x80 | opcode;
        uint8_t mask[4]; uint32_t r = esp_random(); memcpy(mask, &r, 4);
        if (len < 126) { hdr[hl++] = 0x80 | (uint8_t)len; }
        else { hdr[hl++] = 0x80 | 126; hdr[hl++] = (len >> 8) & 0xFF; hdr[hl++] = len & 0xFF; }
        memcpy(hdr + hl, mask, 4); hl += 4;
        if (cli.write(hdr, hl) != (size_t)hl) return false;
        uint8_t buf[512]; size_t off = 0;
        while (off < len) {
            size_t n = (len - off < 512) ? (len - off) : 512;
            for (size_t i = 0; i < n; i++) buf[i] = data[off + i] ^ mask[(off + i) & 3];
            if (cli.write(buf, n) != n) return false;
            off += n;
        }
        return true;
    }

    // Non-blocking-ish read of any server frame; on a text "endpoint" event, stamp the time.
    void _pollEndpoint(WiFiClientSecure& cli) {
        if (!cli.available()) return;
        int b0 = cli.read(); if (b0 < 0) return;
        int b1 = _rd(cli);   if (b1 < 0) return;
        uint8_t op = b0 & 0x0F;
        size_t len = b1 & 0x7F;                              // server frames are unmasked
        if (len == 126) { int a = _rd(cli), b = _rd(cli); if (a < 0 || b < 0) return; len = (a << 8) | b; }
        char pay[160]; size_t n = 0;
        for (size_t i = 0; i < len; i++) { int c = _rd(cli); if (c < 0) break; if (n < sizeof(pay) - 1) pay[n++] = (char)c; }
        pay[n] = 0;
        if (op == 0x1 && strstr(pay, "endpoint")) {
            if (_endpointMs == 0) {
                _endpointMs = millis();                     // receipt — the break trigger
                const char* tp = strstr(pay, "\"t\":");      // server's frame-time seconds
                float t = tp ? atof(tp + 4) : 0.0f;          // 4 = strlen("\"t\":")
                _endpointFrameMs = (uint32_t)(t * 1000.0f);  // → ms into this capture (trim target)
            }
            Serial.printf("[vad] ENDPOINT event: %s\n", pay);   // keep log-only diagnostic (req #8)
        }
    }
};

extern VadStream vadStream;   // instance defined in Ph3b3-Chan.ino
