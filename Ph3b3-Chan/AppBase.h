#pragma once
#include "ph3b3_face.h"

// Forward-declared globals set by stackchan_rung4.ino
extern Ph3b3Face face;

class AppBase {
public:
    virtual ~AppBase() = default;
    virtual void init()   = 0;  // called once on switch-in
    virtual void update() = 0;  // called every loop; sets face state + app logic
    virtual void draw()   {}    // called after face.update(); draw overlays here
    virtual void exit()   {}    // called on switch-out
    virtual const char* name() const = 0;
    // Full-screen apps (own the whole display) return true → loop() skips face.update()
    // so the app's own draw() isn't overwritten every frame (no flicker).
    virtual bool ownsScreen() const { return false; }
    // Feature-gated apps return true while switched off → the crescent drawer and
    // the tile menu skip them entirely, so they can't be reached by a stray tap.
    // The app stays REGISTERED (indices are stable); it is only unreachable.
    virtual bool hidden() const { return false; }
    // True while the app must not have sound played over it. Two reasons, both
    // real: the speaker shares BCK/WS with the mic, so starting it mid-capture
    // corrupts the recording; and a pet noise during an EVP session would be
    // recorded AS evidence, which is worse than losing the noise.
    virtual bool wantsQuiet() const { return false; }
    // True while this app is capturing a person: microphone open, or camera armed.
    // Drives the LED tally, which is the ONLY signal someone else in the room
    // gets. A recording device that gives no outward sign is not an honest one.
    virtual bool isRecording() const { return false; }
};
