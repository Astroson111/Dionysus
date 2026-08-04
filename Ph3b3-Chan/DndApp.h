#pragma once
#include "BackButton.h"
#include "AppBase.h"
#include "AppManager.h"
#include <M5Unified.h>
#include <M5StackChan.h>
#include <Preferences.h>
#include <esp_random.h>

extern bool       g_overlayOpen;   // crescent menu visible → it owns touch this frame
extern AppManager appMgr;

// D&D — a full-screen menu app. Pick a character, roll dice, keep a sheet.
//
// Four screens, one level deep: MENU → CHARS | DICE | SHEET. A right-to-LEFT swipe
// goes back one level, and from the root menu it leaves for her face (Talk) — the
// same gesture Settings uses, so there is one exit rule to learn, not two.
//
// Rolls use esp_random() (the SoC's hardware RNG), and every roll keeps the
// individual dice, not just the total — seeing the 17 is most of the fun, and it
// is what lets two Stack-Chans sat side by side actually argue about a result.
//
// Two-unit play: the selected character and every character's current HP live in
// this device's own NVS namespace ("dnd"), so Dio and Pan each remember their own
// character across power cycles without knowing anything about each other.
//
// Owns the screen (ownsScreen()=true) so loop() skips the face push; the panel is
// drawn once per change (no flicker), exactly like Settings.

struct DndChar {
    const char* name;
    const char* cls;
    uint8_t     level;
    uint16_t    maxHp;
    uint8_t     ac;
    uint8_t     abil[6];        // STR DEX CON INT WIS CHA — scores, not modifiers
};

// Predefined party (MVP — custom creation is post-MVP per the brief).
static const DndChar DND_CHARS[] = {
    {"Thorin",  "Fighter", 3, 28, 18, {16, 12, 15, 10, 11,  9}},
    {"Sable",   "Rogue",   3, 21, 15, {10, 18, 12, 13, 11, 14}},
    {"Mirwen",  "Wizard",  3, 17, 12, { 8, 14, 12, 18, 13, 11}},
    {"Bram",    "Cleric",  3, 24, 17, {13, 10, 15, 11, 17, 12}},
    {"Kestrel", "Ranger",  3, 23, 15, {12, 17, 13, 11, 15, 10}},
    {"Ozric",   "Bard",    3, 20, 14, { 9, 15, 12, 14, 11, 18}},
};
static const int DND_N_CHARS = sizeof(DND_CHARS) / sizeof(DND_CHARS[0]);

static const char* DND_ABIL_NAMES[6] = {"STR", "DEX", "CON", "INT", "WIS", "CHA"};

// Die faces offered on the roller, in the order they appear on screen.
static const uint16_t DND_DICE[] = {4, 6, 8, 10, 12, 20, 100};
static const int DND_N_DICE = sizeof(DND_DICE) / sizeof(DND_DICE[0]);

static const int DND_MAX_KEEP = 10;   // most dice we display individually

class DndApp : public AppBase {
public:
    void init() override {
        face.setState(Ph3b3Face::IDLE);
        _wasTouch = false; _dirty = true; _prevOverlay = false;
        _screen = MENU;
        _load();
    }

    void update() override {
        face.setState(Ph3b3Face::IDLE);

        if (_prevOverlay && !g_overlayOpen) _dirty = true;   // drawer closed over us
        _prevOverlay = g_overlayOpen;

        if (g_overlayOpen) { _wasTouch = false; return; }    // drawer owns touch

        int16_t tx = 0, ty = 0;
        bool touching = M5StackChan.Display().getTouch(&tx, &ty);
        if (touching) {
            if (!_wasTouch) { _wasTouch = true; _downX = tx; _downY = ty; }
            _lastX = tx; _lastY = ty;
        } else if (_wasTouch) {
            _wasTouch = false;
            int dx = _lastX - _downX, dy = _lastY - _downY;
            if (dx < -SWIPE_EXIT && abs(dy) < 55) { _back(); return; }
            if (abs(dx) < 14 && abs(dy) < 14) {
                if (bbHits(_downX, _downY)) { _back(); return; }
                _onTap(_downX, _downY);
            }
        }
    }

    void draw() override {
        if (g_overlayOpen) return;
        if (!_dirty) return;
        switch (_screen) {
            case MENU:  _drawMenu();  break;
            case CHARS: _drawChars(); break;
            case DICE:  _drawDice();  break;
            case SHEET: _drawSheet(); break;
        }
        bbDraw();          // after the screen, so nothing paints over it
        _dirty = false;
    }

    const char* name() const override { return "D&D"; }
    bool ownsScreen() const override { return true; }

private:
    enum Screen { MENU, CHARS, DICE, SHEET };

    Screen _screen = MENU;
    bool   _wasTouch = false, _dirty = true, _prevOverlay = false;
    int    _downX = 0, _downY = 0, _lastX = 0, _lastY = 0;

    Preferences _prefs;
    int _sel   = 0;                       // selected character index
    int _hp[DND_N_CHARS];                 // current HP per character (persisted)

    // Dice roller state
    int _dieIdx = 5;                      // default d20
    int _count  = 1;
    int _mod    = 0;

    // Last roll (shown on DICE and SHEET)
    int  _rolls[DND_MAX_KEEP];
    int  _nRolled = 0;                    // dice kept for display
    int  _nDice   = 0;                    // dice actually thrown
    int  _total   = 0;
    bool _haveRoll = false;
    char _rollLabel[24] = {0};
    int  _critFace = 0;                   // 20 / 1 on a single d20, else 0

    static const int SWIPE_EXIT = 70;

    // BGR-correct color565 (named _col; picolibc defines _C as a macro).
    static uint16_t _col(uint8_t r, uint8_t g, uint8_t b) {
#ifdef SC_FACE_BGR
        return M5StackChan.Display().color565(b, g, r);
#else
        return M5StackChan.Display().color565(r, g, b);
#endif
    }

    static int _modOf(uint8_t score) { return ((int)score - 10) / 2 - ((score < 10 && score % 2) ? 1 : 0); }

    // ── persistence ──────────────────────────────────────────────────────────
    // Own namespace so it can never collide with the WiFi/server record in "sc".
    void _load() {
        _prefs.begin("dnd", true);
        _sel = _prefs.getInt("sel", 0);
        if (_sel < 0 || _sel >= DND_N_CHARS) _sel = 0;
        for (int i = 0; i < DND_N_CHARS; i++) {
            char k[8]; snprintf(k, sizeof(k), "hp%d", i);
            _hp[i] = _prefs.getInt(k, DND_CHARS[i].maxHp);
            if (_hp[i] < 0 || _hp[i] > DND_CHARS[i].maxHp) _hp[i] = DND_CHARS[i].maxHp;
        }
        _prefs.end();
    }
    void _saveSel() {
        _prefs.begin("dnd", false); _prefs.putInt("sel", _sel); _prefs.end();
    }
    void _saveHp(int i) {
        char k[8]; snprintf(k, sizeof(k), "hp%d", i);
        _prefs.begin("dnd", false); _prefs.putInt(k, _hp[i]); _prefs.end();
    }

    // ── dice ─────────────────────────────────────────────────────────────────
    // esp_random() is the SoC hardware RNG. Modulo bias against a d100 out of 2^32
    // is far below anything a table could notice.
    static int _d(int sides) { return (int)(esp_random() % (uint32_t)sides) + 1; }

    void _roll(int count, int sides, int mod, const char* label) {
        _nRolled = 0; _total = 0; _critFace = 0; _nDice = count;
        for (int i = 0; i < count; i++) {
            int r = _d(sides);
            _total += r;
            if (_nRolled < DND_MAX_KEEP) _rolls[_nRolled++] = r;
        }
        _total += mod;
        if (count == 1 && sides == 20) _critFace = (_rolls[0] == 20) ? 20 : (_rolls[0] == 1) ? 1 : 0;
        snprintf(_rollLabel, sizeof(_rollLabel), "%s", label);
        _haveRoll = true;
        _dirty = true;
    }

    void _back() {
        if (_screen == MENU) { appMgr.switchTo(0); return; }   // out to her face
        _screen = MENU; _dirty = true;
    }

    // ── shared chrome ────────────────────────────────────────────────────────
    void _chrome(const char* title) {
        auto& d = M5StackChan.Display();
        d.fillScreen(_col(10, 7, 25));
        // crescent tab — the face push is skipped for this app, so redraw it
        d.fillSmoothCircle(22, 22, 14, _col(200, 100, 255));
        d.fillSmoothCircle(30, 20, 14, TFT_BLACK);
        d.setTextDatum(top_center); d.setTextSize(2);
        d.setTextColor(_col(210, 170, 255), _col(10, 7, 25));
        d.drawString(title, d.width() / 2, 12);
    }

    void _button(int x, int y, int w, int h, const char* txt, bool hot, int textSize = 1) {
        auto& d = M5StackChan.Display();
        d.fillRoundRect(x, y, w, h, 6, hot ? _col(64, 28, 120) : _col(18, 10, 44));
        d.drawRoundRect(x, y, w, h, 6, hot ? _col(170, 110, 255) : _col(70, 40, 150));
        d.setTextDatum(middle_center); d.setTextSize(textSize);
        d.setTextColor(hot ? _col(235, 215, 255) : _col(185, 165, 225),
                       hot ? _col(64, 28, 120)   : _col(18, 10, 44));
        d.drawString(txt, x + w / 2, y + h / 2);
    }

    // Result strip — total, breakdown, and a loud nat 20 / nat 1.
    void _drawResult(int y) {
        auto& d = M5StackChan.Display();
        int w = d.width();
        if (!_haveRoll) {
            d.setTextDatum(middle_center); d.setTextSize(1);
            d.setTextColor(_col(120, 105, 150), _col(10, 7, 25));
            d.drawString("no roll yet", w / 2, y + 16);
            return;
        }
        uint16_t accent = _critFace == 20 ? _col(140, 255, 170)
                        : _critFace == 1  ? _col(255, 120, 120)
                                          : _col(150, 210, 255);
        d.setTextDatum(middle_center); d.setTextSize(3);
        d.setTextColor(accent, _col(10, 7, 25));
        char tot[12]; snprintf(tot, sizeof(tot), "%d", _total);
        d.drawString(tot, w / 2, y + 18);

        String bd = String(_rollLabel) + "  [";
        for (int i = 0; i < _nRolled; i++) { if (i) bd += ","; bd += String(_rolls[i]); }
        if (_nDice > _nRolled) bd += ",...";   // more dice thrown than we can show
        bd += "]";
        if (_mod && _screen == DICE) bd += (_mod > 0 ? " +" : " ") + String(_mod);
        d.setTextSize(1);
        d.setTextColor(_col(175, 155, 215), _col(10, 7, 25));
        d.drawString(bd.c_str(), w / 2, y + 40);

        if (_critFace) {
            d.setTextColor(accent, _col(10, 7, 25));
            d.drawString(_critFace == 20 ? "NATURAL 20" : "NATURAL 1", w / 2, y + 54);
        }
    }

    // ── MENU ─────────────────────────────────────────────────────────────────
    void _drawMenu() {
        auto& d = M5StackChan.Display();
        _chrome("D&D");
        const DndChar& c = DND_CHARS[_sel];
        d.setTextDatum(top_center); d.setTextSize(1);
        d.setTextColor(_col(150, 210, 255), _col(10, 7, 25));
        char sub[48];
        snprintf(sub, sizeof(sub), "%s  -  %s %d  -  %d/%d hp",
                 c.name, c.cls, c.level, _hp[_sel], c.maxHp);
        d.drawString(sub, d.width() / 2, 36);

        const char* rows[3] = {"Select Character", "Roll Dice", "Character Sheet"};
        for (int i = 0; i < 3; i++)
            _button(20, MENU_Y0 + i * MENU_H, d.width() - 40, MENU_H - 8, rows[i], false, 2);

        d.setTextDatum(bottom_center); d.setTextSize(1);
        d.setTextColor(_col(110, 95, 140), _col(10, 7, 25));
        d.drawString("swipe left to exit", d.width() / 2, d.height() - 4);
    }
    static const int MENU_Y0 = 60, MENU_H = 46;

    // ── CHARACTER SELECT ─────────────────────────────────────────────────────
    void _drawChars() {
        auto& d = M5StackChan.Display();
        _chrome("Character");
        for (int i = 0; i < DND_N_CHARS; i++) {
            int y = CH_Y0 + i * CH_H;
            bool on = (i == _sel);
            d.fillRoundRect(10, y, d.width() - 20, CH_H - 4, 5,
                            on ? _col(64, 28, 120) : _col(18, 10, 44));
            d.drawRoundRect(10, y, d.width() - 20, CH_H - 4, 5,
                            on ? _col(170, 110, 255) : _col(70, 40, 150));
            d.setTextDatum(middle_left); d.setTextSize(1);
            uint16_t bg = on ? _col(64, 28, 120) : _col(18, 10, 44);
            d.setTextColor(on ? _col(235, 215, 255) : _col(185, 165, 225), bg);
            d.drawString(DND_CHARS[i].name, 22, y + CH_H / 2 - 2);
            d.setTextDatum(middle_right);
            d.setTextColor(_col(150, 210, 255), bg);
            char right[28];
            snprintf(right, sizeof(right), "%s %d   %d/%d",
                     DND_CHARS[i].cls, DND_CHARS[i].level, _hp[i], DND_CHARS[i].maxHp);
            d.drawString(right, d.width() - 22, y + CH_H / 2 - 2);
        }
    }
    static const int CH_Y0 = 44, CH_H = 31;

    // ── DICE ─────────────────────────────────────────────────────────────────
    void _drawDice() {
        auto& d = M5StackChan.Display();
        _chrome("Dice");
        int w = d.width();

        int bw = (w - 16) / DND_N_DICE;
        for (int i = 0; i < DND_N_DICE; i++) {
            char lbl[6]; snprintf(lbl, sizeof(lbl), "d%d", DND_DICE[i]);
            _button(8 + i * bw, DIE_Y, bw - 3, 28, lbl, i == _dieIdx);
        }

        char v[8];
        snprintf(v, sizeof(v), "%d", _count);
        _stepper("Dice", CNT_Y, v);
        snprintf(v, sizeof(v), "%+d", _mod);
        _stepper("Mod",  MOD_Y, v);

        _button(8, ROLL_Y, w - 16, 32, "ROLL", true, 2);
        _drawResult(RES_Y);
    }
    static const int DIE_Y = 40, CNT_Y = 76, MOD_Y = 108, ROLL_Y = 142, RES_Y = 178;

    void _stepper(const char* label, int y, const char* value) {
        auto& d = M5StackChan.Display();
        int w = d.width();
        d.setTextDatum(middle_left); d.setTextSize(1);
        d.setTextColor(_col(180, 160, 220), _col(10, 7, 25));
        d.drawString(label, 14, y + 14);
        _button(w - 128, y, 34, 28, "-", false, 2);
        d.setTextDatum(middle_center); d.setTextSize(2);
        d.setTextColor(_col(220, 200, 255), _col(10, 7, 25));
        d.drawString(value, w - 72, y + 14);
        _button(w - 46, y, 34, 28, "+", false, 2);
    }

    // ── SHEET ────────────────────────────────────────────────────────────────
    void _drawSheet() {
        auto& d = M5StackChan.Display();
        const DndChar& c = DND_CHARS[_sel];
        _chrome(c.name);
        int w = d.width();

        d.setTextDatum(top_center); d.setTextSize(1);
        d.setTextColor(_col(150, 210, 255), _col(10, 7, 25));
        char sub[36]; snprintf(sub, sizeof(sub), "%s %d    AC %d", c.cls, c.level, c.ac);
        d.drawString(sub, w / 2, 34);

        // HP row — the one mutable number on the sheet.
        d.setTextDatum(middle_left); d.setTextSize(1);
        d.setTextColor(_col(180, 160, 220), _col(10, 7, 25));
        d.drawString("HP", 14, HP_Y + 14);
        _button(w - 128, HP_Y, 34, 28, "-", false, 2);
        d.setTextDatum(middle_center); d.setTextSize(2);
        d.setTextColor(_hp[_sel] * 2 <= c.maxHp ? _col(255, 150, 150) : _col(160, 255, 190),
                       _col(10, 7, 25));
        char hp[12]; snprintf(hp, sizeof(hp), "%d/%d", _hp[_sel], c.maxHp);
        d.drawString(hp, w - 72, HP_Y + 14);
        _button(w - 46, HP_Y, 34, 28, "+", false, 2);

        // Six abilities, two columns — tap one to roll a d20 check with its modifier.
        for (int i = 0; i < 6; i++) {
            int cx = (i % 2) ? w / 2 + 2 : 8;
            int cy = AB_Y0 + (i / 2) * AB_H;
            int cw = w / 2 - 10;
            int m  = _modOf(c.abil[i]);
            char lbl[20];
            snprintf(lbl, sizeof(lbl), "%s %d (%+d)", DND_ABIL_NAMES[i], c.abil[i], m);
            _button(cx, cy, cw, AB_H - 4, lbl, false);
        }

        d.setTextDatum(bottom_center); d.setTextSize(1);
        d.setTextColor(_col(110, 95, 140), _col(10, 7, 25));
        d.drawString("tap an ability to roll a check", w / 2, d.height() - 3);
    }
    static const int HP_Y = 50, AB_Y0 = 86, AB_H = 34;

    // ── touch routing ────────────────────────────────────────────────────────
    void _onTap(int tx, int ty) {
        if (tx < 60 && ty < 60) return;          // crescent tab belongs to the drawer
        switch (_screen) {
            case MENU:  _tapMenu(tx, ty);  break;
            case CHARS: _tapChars(tx, ty); break;
            case DICE:  _tapDice(tx, ty);  break;
            case SHEET: _tapSheet(tx, ty); break;
        }
    }

    void _tapMenu(int tx, int ty) {
        if (ty < MENU_Y0) return;
        int row = (ty - MENU_Y0) / MENU_H;
        if (row == 0)      _screen = CHARS;
        else if (row == 1) _screen = DICE;
        else if (row == 2) _screen = SHEET;
        else return;
        _dirty = true;
    }

    void _tapChars(int tx, int ty) {
        if (ty < CH_Y0) return;
        int row = (ty - CH_Y0) / CH_H;
        if (row < 0 || row >= DND_N_CHARS) return;
        _sel = row; _saveSel();
        _screen = MENU; _dirty = true;
    }

    void _tapDice(int tx, int ty) {
        auto& d = M5StackChan.Display();
        int w = d.width();
        if (ty >= DIE_Y && ty < DIE_Y + 28) {
            int bw = (w - 16) / DND_N_DICE;
            int i  = (tx - 8) / bw;
            if (i >= 0 && i < DND_N_DICE) { _dieIdx = i; _dirty = true; }
            return;
        }
        if (ty >= CNT_Y && ty < CNT_Y + 28) {
            if (tx >= w - 128 && tx < w - 94)      _count = _count > 1  ? _count - 1 : 1;
            else if (tx >= w - 46 && tx < w - 12)  _count = _count < 20 ? _count + 1 : 20;
            else return;
            _dirty = true; return;
        }
        if (ty >= MOD_Y && ty < MOD_Y + 28) {
            if (tx >= w - 128 && tx < w - 94)      _mod = _mod > -20 ? _mod - 1 : -20;
            else if (tx >= w - 46 && tx < w - 12)  _mod = _mod <  20 ? _mod + 1 :  20;
            else return;
            _dirty = true; return;
        }
        if (ty >= ROLL_Y && ty < ROLL_Y + 32) {
            char lbl[24];
            snprintf(lbl, sizeof(lbl), "%dd%d", _count, DND_DICE[_dieIdx]);
            _roll(_count, DND_DICE[_dieIdx], _mod, lbl);
        }
    }

    void _tapSheet(int tx, int ty) {
        auto& d = M5StackChan.Display();
        int w = d.width();
        const DndChar& c = DND_CHARS[_sel];
        if (ty >= HP_Y && ty < HP_Y + 28) {
            if (tx >= w - 128 && tx < w - 94)      _hp[_sel] = _hp[_sel] > 0 ? _hp[_sel] - 1 : 0;
            else if (tx >= w - 46 && tx < w - 12)  _hp[_sel] = _hp[_sel] < c.maxHp ? _hp[_sel] + 1 : c.maxHp;
            else return;
            _saveHp(_sel); _dirty = true; return;
        }
        if (ty >= AB_Y0) {
            int r = (ty - AB_Y0) / AB_H;
            int col = (tx >= w / 2) ? 1 : 0;
            int i = r * 2 + col;
            if (i < 0 || i >= 6) return;
            char lbl[24];
            snprintf(lbl, sizeof(lbl), "%s d20%+d", DND_ABIL_NAMES[i], _modOf(c.abil[i]));
            _roll(1, 20, _modOf(c.abil[i]), lbl);
        }
    }
};
