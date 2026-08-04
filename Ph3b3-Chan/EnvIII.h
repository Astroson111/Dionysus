#pragma once
#include <Arduino.h>
#include <M5Unified.h>

// ── ENV-III (Grove Port A) — SHT30 temp/humidity + QMP6988 pressure ──────────
//
// Self-contained on purpose. The official M5Unit-ENV library drags in
// M5UnitUnified + M5Utility + M5HAL + BME68x — four libraries and a second HAL
// layered under the M5Unified this firmware is already pinned to. This header
// talks to both chips over `M5.Ex_I2C`, the bus M5.begin() has already brought
// up on the CoreS3 Grove port, and adds nothing to the build's dependency list.
//
// Bus safety: Ex_I2C is I2C port 0 (CoreS3 Port A, SDA=2 / SCL=1). The camera's
// SCCB and the servo/AXP/touch traffic all live on the INTERNAL bus (port 1 —
// see CamServer.h's `sccb_i2c_port = 1`). Nothing here can starve them.
//
// Absent hardware is not an error: begin() probes, and every read returns false
// with the sample marked invalid when a chip did not answer. Ghost Hunting logs
// "env=absent" and keeps recording — a missing unit must never end a session.

static const uint8_t  ENV_SHT30_ADDR   = 0x44;
static const uint8_t  ENV_QMP_ADDR_LO  = 0x70;   // ENV-III wiring (SDO low)
static const uint8_t  ENV_QMP_ADDR_HI  = 0x56;   // some clones strap SDO high
static const uint32_t ENV_I2C_FREQ     = 100000; // 100 kHz — long Grove leads

// One environmental sample. `valid` is per-chip: a dead QMP6988 still leaves
// usable temp/humidity behind, and the manifest records exactly what was read.
// Sensors speak Celsius; the operator reads Fahrenheit. Convert at the edges —
// on screen and as an extra manifest field — and keep °C as the stored truth, so
// the recorded format keeps one canonical unit and never has to be guessed at.
static inline float envToF(float c)     { return c * 9.0f / 5.0f + 32.0f; }
static inline float envToInHg(float pa) { return pa * 0.00029530f; }

struct EnvSample {
    bool        tempValid  = false;
    bool        presValid  = false;
    float       tempC      = 0.0f;      // °C
    float       humidity   = 0.0f;      // %RH — SHT30 only; 0 when it is absent
    float       pressPa    = 0.0f;      // QMP6988, Pa
    const char* tempSource = "sht30";   // "sht30" | "qmp6988" (fallback die temp)
    bool  any()      const { return tempValid || presValid; }
    bool  humValid() const { return tempValid && tempSource[0] == 's'; }
};

class EnvIII {
public:
    // Probe both chips and load the QMP6988 calibration ROM. Safe to call again
    // on every Ghost Hunting entry — it re-probes, so hot-plugging the unit
    // between sessions works without a reboot.
    bool begin() {
        _bus = &M5.Ex_I2C;
        // ALWAYS begin(). Do NOT guard this on isEnabled().
        //
        // isEnabled() reports `_port_num >= 0` — that a port NUMBER was assigned,
        // not that the driver is running. On CoreS3 the internal and external
        // buses land on different ports, so M5Unified's _setup_i2c() takes the
        // Ex_I2C.setPort() branch, which records the pins and returns; only
        // begin() calls m5gfx::i2c::init(). Guarding on isEnabled() therefore
        // skipped initialisation entirely and every probe failed on a bus that
        // was never brought up — indistinguishable from a missing sensor.
        // begin() is idempotent, so calling it every entry is free.
        _bus->begin();

        // Re-assert 5V on the Grove port before probing. M5.begin() already
        // tries this (cfg.output_power defaults true), but on CoreS3 that call
        // carries a cancel clause: running on USB with no battery state, the bus
        // rail is silently left OFF. A unit with no power answers exactly like a
        // unit that isn't plugged in, so make the attempt here where the failure
        // would otherwise be blamed on the sensor.
        M5.Power.setExtOutput(true);
        delay(120);   // SHT30 needs ~1.5ms after power-on; the regulator is slower

        _sht30Ok = _bus->scanID(ENV_SHT30_ADDR, ENV_I2C_FREQ);

        _qmpAddr = 0;
        const uint8_t qmpCandidates[2] = {ENV_QMP_ADDR_LO, ENV_QMP_ADDR_HI};
        for (int i = 0; i < 2; i++) {
            uint8_t addr = qmpCandidates[i];
            if (!_bus->scanID(addr, ENV_I2C_FREQ)) continue;
            // Address ACK alone is not proof — confirm the chip ID before we
            // start writing config registers into whatever answered.
            if (_bus->readRegister8(addr, QMP_REG_CHIP_ID, ENV_I2C_FREQ) != QMP_CHIP_ID) continue;
            _qmpAddr = addr;
            break;
        }
        _qmpOk = (_qmpAddr != 0) && _qmpConfigure() && _qmpLoadCalibration();

        Serial.printf("[env] SHT30@0x44 %s  QMP6988@0x%02X %s\n",
                      _sht30Ok ? "ok" : "absent",
                      _qmpAddr, _qmpOk ? "ok" : "absent");
        return _sht30Ok || _qmpOk;
    }

    bool present() const { return _sht30Ok || _qmpOk; }

    // ── On-screen diagnostic ────────────────────────────────────────────────
    // Dio's USB serial is dead (documented: "the screen is the instrument"), so
    // the Serial.printf above is invisible on the actual device. This walks the
    // external bus and returns a line short enough for the footer, because the
    // three failure modes are indistinguishable from "absent" alone:
    //
    //   "port A: nothing"        → no power, or nothing plugged into Port A
    //   "port A: 0x44 0x70"      → the ENV-III is there and answering
    //   "port A: 0x38"           → something else is on the port; wrong unit
    //
    // Scanning is only done on demand, never during a session — it walks 112
    // addresses and each miss costs a bus timeout.
    String scanReport() {
        if (!_bus) _bus = &M5.Ex_I2C;
        _bus->begin();   // unconditional, for the reason spelled out in begin()
        M5.Power.setExtOutput(true);
        delay(120);

        bool found[128] = {false};
        _bus->scanID(found, ENV_I2C_FREQ);

        String out = "port A: ";
        int n = 0;
        for (int addr = 8; addr < 0x78; addr++) {
            if (!found[addr]) continue;
            if (n < 5) {
                char hex[8];
                snprintf(hex, sizeof(hex), "0x%02X ", addr);
                out += hex;
            }
            n++;
        }
        if (n == 0)      out += "nothing (check power + Port A)";
        else if (n > 5)  out += "+" + String(n - 5) + " more";
        return out;
    }

    // Blocking, ~20 ms worst case (SHT30 high-repeatability conversion). Called
    // from the poll tick, never from an audio drain loop.
    EnvSample read() {
        EnvSample s;
        if (_sht30Ok) s.tempValid = _readSht30(s.tempC, s.humidity);
        if (_qmpOk) {
            float qmpTempC = -999.0f;   // sentinel: untouched if the read fails
            s.presValid = _readQmp(s.pressPa, qmpTempC);
            // The QMP6988's die temperature exists only to compensate its own
            // pressure reading — it sits next to a warm regulator and reads
            // high. Use it ONLY when the SHT30 is missing, and say so in the
            // manifest via tempSource, so a warm baseline is never mistaken for
            // a room that is actually warm.
            if (!s.tempValid && qmpTempC > -100.0f) {
                s.tempC      = qmpTempC;
                s.tempValid  = true;
                s.tempSource = "qmp6988";
            }
        }
        return s;
    }

private:
    m5::I2C_Class* _bus     = nullptr;
    bool           _sht30Ok = false;
    bool           _qmpOk   = false;
    uint8_t        _qmpAddr = 0;

    // ── SHT30 ───────────────────────────────────────────────────────────────
    // Single-shot, high repeatability, clock stretching DISABLED (0x2400).
    // Stretching would hold SCL for up to 15 ms; on a shared bus that is a
    // latency bomb, so we issue the command, wait, then read.
    bool _readSht30(float& tempC, float& humidity) {
        static const uint8_t cmd[2] = {0x24, 0x00};
        if (!_bus->start(ENV_SHT30_ADDR, false, ENV_I2C_FREQ)) return false;
        bool sent = _bus->write(cmd, 2);
        _bus->stop();
        if (!sent) return false;

        delay(20);   // datasheet: 15 ms max for high repeatability

        uint8_t buf[6] = {0};
        if (!_bus->start(ENV_SHT30_ADDR, true, ENV_I2C_FREQ)) return false;
        bool got = _bus->read(buf, 6);
        _bus->stop();
        if (!got) return false;

        // Both CRCs must pass. A corrupt reading logged as fact is worse than a
        // gap in the log — evidence has to be trustworthy or absent.
        if (_crc8(buf, 2) != buf[2] || _crc8(buf + 3, 2) != buf[5]) {
            Serial.println("[env] SHT30 CRC fail — sample dropped");
            return false;
        }

        uint16_t rawT = ((uint16_t)buf[0] << 8) | buf[1];
        uint16_t rawH = ((uint16_t)buf[3] << 8) | buf[4];
        tempC    = -45.0f + 175.0f * ((float)rawT / 65535.0f);
        humidity = 100.0f * ((float)rawH / 65535.0f);
        return true;
    }

    static uint8_t _crc8(const uint8_t* data, int len) {
        uint8_t crc = 0xFF;                       // SHT3x: poly 0x31, init 0xFF
        for (int i = 0; i < len; i++) {
            crc ^= data[i];
            for (int b = 0; b < 8; b++)
                crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
        return crc;
    }

    // ── QMP6988 ─────────────────────────────────────────────────────────────
    static const uint8_t QMP_REG_CHIP_ID  = 0xD1;
    static const uint8_t QMP_CHIP_ID      = 0x5C;
    static const uint8_t QMP_REG_RESET    = 0xE0;
    static const uint8_t QMP_REG_CALIB    = 0xA0;   // 25 bytes of coefficient ROM
    static const uint8_t QMP_REG_CONFIG   = 0xF1;   // IIR filter
    static const uint8_t QMP_REG_CTRLMEAS = 0xF4;   // osrs_t | osrs_p | power mode
    static const uint8_t QMP_REG_PRESS    = 0xF7;   // 6 bytes: press[23:0], temp[23:0]
    static const int32_t QMP_SUBTRACTOR   = 8388608;  // raw counts are offset-binary

    // Coefficient ROM, unpacked. Names follow the datasheet's compensation
    // formula so the fixed-point maths below can be diffed against it.
    struct QmpCoe {
        int32_t a0, b00;
        int16_t a1, a2;
        int16_t bt1, bt2, bp1, b11, bp2, b12, b21, bp3;
    } _coe;

    bool _qmpConfigure() {
        // Soft reset, then: temp 1x oversampling, pressure 8x, IIR coeff 4,
        // normal (continuous) power mode. This is M5's ENV-III profile — 8x on
        // pressure is what makes a ~1 Pa drift visible instead of noise.
        _bus->writeRegister8(_qmpAddr, QMP_REG_RESET, 0xE6, ENV_I2C_FREQ);
        delay(10);
        if (!_bus->writeRegister8(_qmpAddr, QMP_REG_CONFIG, 0x02, ENV_I2C_FREQ)) return false;
        const uint8_t osrs_t = 0x01, osrs_p = 0x04, mode = 0x03;   // 1x / 8x / normal
        uint8_t ctrl = (uint8_t)((osrs_t << 5) | (osrs_p << 2) | mode);
        if (!_bus->writeRegister8(_qmpAddr, QMP_REG_CTRLMEAS, ctrl, ENV_I2C_FREQ)) return false;
        delay(20);   // let the first conversion land before anyone reads
        return true;
    }

    bool _qmpLoadCalibration() {
        uint8_t c[25] = {0};
        if (!_bus->readRegister(_qmpAddr, QMP_REG_CALIB, c, sizeof(c), ENV_I2C_FREQ))
            return false;

        // a0 and b00 are 20-bit signed, split across three bytes with their low
        // nibbles sharing byte 24. Shift up to the sign bit and back down to
        // sign-extend — the datasheet's own trick.
        _coe.a0  = (int32_t)(((uint32_t)c[18] << 12 | (uint32_t)c[19] << 4 | (c[24] & 0x0F)) << 12) >> 12;
        _coe.b00 = (int32_t)(((uint32_t)c[16] << 12 | (uint32_t)c[17] << 4 | ((c[24] & 0xF0) >> 4)) << 12) >> 12;

        _coe.a1  = (int16_t)((c[20] << 8) | c[21]);
        _coe.a2  = (int16_t)((c[22] << 8) | c[23]);
        _coe.bt1 = (int16_t)((c[0]  << 8) | c[1]);
        _coe.bt2 = (int16_t)((c[2]  << 8) | c[3]);
        _coe.bp1 = (int16_t)((c[4]  << 8) | c[5]);
        _coe.b11 = (int16_t)((c[6]  << 8) | c[7]);
        _coe.bp2 = (int16_t)((c[8]  << 8) | c[9]);
        _coe.b12 = (int16_t)((c[10] << 8) | c[11]);
        _coe.b21 = (int16_t)((c[12] << 8) | c[13]);
        _coe.bp3 = (int16_t)((c[14] << 8) | c[15]);
        return true;
    }

    bool _readQmp(float& pressPa, float& dieTempC) {
        uint8_t b[6] = {0};
        if (!_bus->readRegister(_qmpAddr, QMP_REG_PRESS, b, sizeof(b), ENV_I2C_FREQ))
            return false;

        int32_t rawP = (int32_t)(((uint32_t)b[0] << 16) | ((uint32_t)b[1] << 8) | b[2]) - QMP_SUBTRACTOR;
        int32_t rawT = (int32_t)(((uint32_t)b[3] << 16) | ((uint32_t)b[4] << 8) | b[5]) - QMP_SUBTRACTOR;

        int16_t tx = (int16_t)_compensateT(rawT);   // die temperature, Q8 °C
        dieTempC = (float)tx / 256.0f;
        pressPa  = (float)_compensateP(rawP, tx) / 16.0f;
        return true;
    }

    // Datasheet compensation, verbatim in intent: 64-bit fixed point throughout,
    // with the Q-format of each intermediate noted so the shifts can be checked
    // against Section 5 of the QMP6988 datasheet. Do not "simplify" these — the
    // shift amounts encode the scaling and are not arbitrary.
    int32_t _compensateT(int32_t dt) const {
        int64_t wk1 = (int64_t)_coe.a1 * (int64_t)dt;                 // 54Q23
        int64_t wk2 = ((int64_t)_coe.a2 * (int64_t)dt) >> 14;         // 53Q33
        wk2 = (wk2 * (int64_t)dt) >> 10;                              // 76Q59
        wk2 = ((wk1 + wk2) / 32767) >> 19;                            // 60Q23
        return (int32_t)((_coe.a0 + wk2) >> 4);   // Q8 — caller divides by 256
    }

    int32_t _compensateP(int32_t dp, int16_t tx) const {
        int64_t wk1 = (int64_t)_coe.bt1 * (int64_t)tx;                // 57Q31
        int64_t wk2 = ((int64_t)_coe.bp1 * (int64_t)dp) >> 5;         // 54Q15
        wk1 += wk2;                                                   // 57Q15

        wk2 = ((int64_t)_coe.bt2 * (int64_t)tx) >> 1;                 // 63Q37
        wk2 = (wk2 * (int64_t)tx) >> 8;                               // 92Q66
        int64_t wk3 = wk2;
        wk2 = ((int64_t)_coe.b11 * (int64_t)tx) >> 4;                 // 57Q30
        wk2 = (wk2 * (int64_t)dp) >> 1;                               // 80Q29
        wk3 += wk2;
        wk2 = ((int64_t)_coe.bp2 * (int64_t)dp) >> 13;                // 52Q30
        wk2 = (wk2 * (int64_t)dp) >> 1;                               // 75Q29
        wk3 += wk2;
        wk1 += wk3 >> 14;                                             // Q29 → Q15

        wk2 = (int64_t)_coe.b12 * (int64_t)tx;                        // 58Q52
        wk2 = (wk2 * (int64_t)tx) >> 22;                              // 87Q74
        wk2 = (wk2 * (int64_t)dp) >> 1;                               // 110Q73
        wk3 = wk2;
        wk2 = ((int64_t)_coe.b21 * (int64_t)tx) >> 6;                 // 58Q54
        wk2 = (wk2 * (int64_t)dp) >> 23;                              // 81Q31
        wk2 = (wk2 * (int64_t)dp) >> 1;                               // 104Q30
        wk3 += wk2;
        wk2 = ((int64_t)_coe.bp3 * (int64_t)dp) >> 12;                // 51Q53
        wk2 = (wk2 * (int64_t)dp) >> 23;                              // 74Q30
        wk2 = wk2 * (int64_t)dp;                                      // 97Q30
        wk3 += wk2;
        wk1 += wk3 >> 15;                                             // Q30 → Q15

        wk1 /= 32767L;
        wk1 >>= 11;                                                   // 44Q15 → 44Q4
        wk1 += _coe.b00;                                              // 45Q4
        return (int32_t)wk1;          // Q4 — the caller's /16 yields Pa
    }
};
