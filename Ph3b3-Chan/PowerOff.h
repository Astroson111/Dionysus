#pragma once
#include <M5Unified.h>

// Power-off that works while she is busy.
//
// M5.BtnPWR.wasHold() is EDGE-TRIGGERED: it reads true for exactly one
// M5.update() cycle and is gone. So a press is only seen if something calls
// update() while the button is held — and the main loop is not always the thing
// running. During a spoken reply the code sits in TalkApp's streaming path for
// as long as the reply lasts, and the audio waits there
//
//     while (M5.Speaker.isPlaying(0) >= 2) delay(1);
//
// did not poll at all. Hold the button through one of those and the press is
// simply discarded — which is exactly the "hit or miss" behaviour, and it is
// worst while she is mid-story, the moment you most want to stop her.
//
// This got measurably worse when CHUNK_SAMP went 2048 -> 8192 to fix the choppy
// audio: each of those waits went from ~93ms to ~372ms, quadrupling the window
// in which a press is lost.
//
// powerTick() is the fix: update and check, cheap enough to drop inside any
// blocking wait. The 1000ms hold itself is NOT adjustable — it is the AXP2101's
// hardware floor (register 0x27 bits[3:2]=0b00), so the only thing that can be
// improved is whether we are looking when it fires.
void requestPowerOff();          // defined in Ph3b3-Chan.ino (needs safeHome())

// For waits that do NOT poll at all. Updates, then checks.
inline void powerTick() {
    M5.update();
    if (M5.BtnPWR.wasHold()) requestPowerOff();
}

// For waits that ALREADY call M5.update(), directly or via M5StackChan.update()
// (which wraps it — see StackChan-BSP M5StackChan.cpp:31). Those loops are the
// more dangerous case, not the safer one: updating is what CONSUMES the edge, so
// they clear wasHold() and then throw it away, and the press is lost just as
// completely as in a loop that never polled. They need the check, not a second
// update — calling powerTick() here would update twice per iteration and eat the
// edges of every other button the loop is watching for.
inline void powerCheck() {
    if (M5.BtnPWR.wasHold()) requestPowerOff();
}
