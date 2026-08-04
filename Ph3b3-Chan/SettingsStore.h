#pragma once
#include <Arduino.h>

// ── Device settings store ─────────────────────────────────────────────────────
// Three-preset knobs (Volume / Microphone / LED) persisted to NVS namespace "sc"
// as preset INDICES (0/1/2), read + applied at boot. Runtime state lives in the
// g* globals below (defined in Ph3b3-Chan.ino); the apply points read those:
//   gSpeakerVolume    → M5.Speaker.setVolume() in the playback path (TalkApp)
//   gMicMagnification → mcfg.magnification in the capture path (TalkApp)
//   gLedBrightness    → scales the status LED cue (_listenLeds in the .ino)
//
// WiFi is not a preset — it opens the saved-network slot list (launchWifiSlots:
// three slots, on-screen keyboard per slot, phone portal on the footer).

// Preset tables (index → applied value). static const = per-TU copy, tiny.
static const int   SET_VOL_LEVELS[3] = {102, 178, 255};    // Low 40% / Med 70% / High 100% of 255
static const int   SET_MIC_LEVELS[3] = {4, 6, 8};          // Low / Med(=pre-change) / High magnification
static const float SET_LED_LEVELS[3] = {0.0f, 0.35f, 1.0f};// Off / Dim / Full brightness scale
static const char* SET_VOL_NAMES[3]  = {"Low", "Medium", "High"};
static const char* SET_MIC_NAMES[3]  = {"Low", "Medium", "High"};
static const char* SET_LED_NAMES[3]  = {"Off", "Dim", "Full"};

// LED color palette (applied to the status ring; scaled by brightness above).
// Default Purple keeps the listening-cue color contract; user may override.
static const int     SET_LEDC_N = 9;
static const char*   SET_LEDC_NAMES[SET_LEDC_N] =
    {"Purple", "Pink", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "White"};
static const uint8_t SET_LEDC_RGB[SET_LEDC_N][3] = {
    {140,  20, 255},  // Purple (listening default)
    {255,  40, 150},  // Pink
    {255,  30,  30},  // Red
    {255, 110,  10},  // Orange
    {230, 200,  20},  // Yellow
    { 30, 220,  60},  // Green
    { 20, 210, 210},  // Cyan
    { 40,  80, 255},  // Blue
    {220, 220, 230},  // White
};

// What a head-pat does. Both reuse existing machinery: the pet ring picks from the
// same nine-colour palette as the listening ring, and the sound is synthesised on
// the fly rather than shipped as a file.
static const int     SET_PETSND_N = 4;
static const char*   SET_PETSND_NAMES[SET_PETSND_N] = {"Off", "Purr", "Bark", "Chirp"};

// Defaults (first boot / missing key): Volume Medium, Mic Medium, LED Full (= pre-change), color Purple.
// Pet colour defaults to Pink and pet sound to Purr — the values that were hardcoded
// before these became settings, so an existing unit behaves identically until touched.
static const int   SET_VOL_DEFAULT    = 1;
static const int   SET_MIC_DEFAULT    = 1;
static const int   SET_LED_DEFAULT    = 2;
static const int   SET_LEDC_DEFAULT   = 0;
static const int   SET_PETC_DEFAULT   = 1;   // index into SET_LEDC_* — Pink
static const int   SET_PETSND_DEFAULT = 1;   // Purr

// Ghost Hunting holds the drawer slot Network used to occupy, so it is ON by
// default — a permanent mode, not an opt-in. The toggle survives as a way to hide
// it: it is a recording mode (the mic runs, and in Live Capture the camera too),
// and switching it off removes the tile entirely rather than merely refusing to
// record. That is also what keeps the old "stray corner tap stranded her in
// Ghost" failure closed for anyone who wants it gone.
static const bool  SET_GHOST_DEFAULT = true;

// Whether a Ghost Hunting session captures audio at all. Defaults ON: the mic
// is the point of an EVP session, and a recorder that silently captures nothing
// is the worst failure this app has.
static const bool  SET_EVPAUDIO_DEFAULT = true;

// Runtime state — DEFINED in Ph3b3-Chan.ino.
extern int   gVolIdx, gMicIdx, gLedIdx, gLedColorIdx;
extern int   gSpeakerVolume;      // = SET_VOL_LEVELS[gVolIdx]
extern int   gMicMagnification;   // = SET_MIC_LEVELS[gMicIdx]
extern float gLedBrightness;      // = SET_LED_LEVELS[gLedIdx]
extern bool  gGhostEnabled;       // Ghost Hunting visible in the drawer
extern int   gPetColorIdx;        // pet ring colour — index into SET_LEDC_*
extern int   gPetSoundIdx;        // pet sound — index into SET_PETSND_NAMES
extern bool  gEvpAudio;           // Ghost Hunting captures audio (EVP)
extern String gSrvHost; extern int gSrvPort;   // shown on the Server row

void settingsLoad();              // read indices from NVS "sc" + apply (call once at boot)
void settingsSetVol(int idx);     // set + persist + apply
void settingsSetMic(int idx);
void settingsSetLed(int idx);
void settingsSetLedColor(int idx);
void settingsSetGhost(bool on);
// Plays the currently-selected pet sound once. Defined in the .ino, because the
// TalkApp instance that owns the waveform is constructed after this header is
// included — same bridge as camVisionCapture().
void petSoundPreview();

void settingsSetPetColor(int idx);
void settingsSetPetSound(int idx);
void settingsSetEvpAudio(bool on);

void   launchWifiPortal();        // captive Dio-Setup portal — phone at 192.168.4.1 (defined in .ino)
void   launchServerEdit();       // Ph3b3 host/port editor — DHCP moves, so this must be on-device
void   launchWifiSlots();         // saved-network slot list + per-slot keyboard entry (defined in .ino)
String wifiConnectedSsid();       // SSID we're associated with right now, "" when down (defined in .ino)
