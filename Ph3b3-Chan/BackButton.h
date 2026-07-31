#pragma once
#include <M5StackChan.h>

// ── The one back control ─────────────────────────────────────────────────────
// Every full-screen mode draws THIS, in the same place, at the same size. Swipe
// still works where it worked before, but a gesture you have to know about is not
// a way out — it is a trick. A visible target is.
//
// Geometry lives here and nowhere else. Ghost Hunting's mode tiles were once
// unselectable because the draw code used literals while the tap handler used
// screen fractions; two copies of a rectangle WILL drift. One definition, used by
// both bbDraw() and bbHits(), makes that impossible.
//
// Top-right by necessity: the crescent tab owns the top-left 60x60 and the two
// must not overlap.
static const int BB_X = 252, BB_Y = 2, BB_W = 66, BB_H = 30;

inline bool bbHits(int x, int y) {
    return x >= BB_X && x < BB_X + BB_W && y >= BB_Y && y < BB_Y + BB_H;
}

// `bgr` matches the caller's own colour handling — Ph3b3Face and the menu apps
// swap R/B on this panel (SC_FACE_BGR), the raw display helpers do not.
inline void bbDraw(bool bgr = true) {
    auto& d = M5StackChan.Display();
    auto col = [&](uint8_t r, uint8_t g, uint8_t b) -> uint16_t {
#ifdef SC_FACE_BGR
        return bgr ? d.color565(b, g, r) : d.color565(r, g, b);
#else
        return d.color565(r, g, b);
#endif
    };
    d.fillRoundRect(BB_X, BB_Y, BB_W, BB_H, 5, col(28, 14, 60));
    d.drawRoundRect(BB_X, BB_Y, BB_W, BB_H, 5, col(120, 70, 230));
    d.setTextDatum(middle_center);
    d.setTextSize(1);
    d.setTextColor(col(210, 170, 255), col(28, 14, 60));
    d.drawString("< back", BB_X + BB_W / 2, BB_Y + BB_H / 2);
}
