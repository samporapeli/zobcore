// ═══════════════════════════════════════════════════
//  Zobcore — Arduino LED Driver
//  Teknoverka Corporation
//
//  Hardware: Arduino Micro
//  Serial  (USB):           debug output (9600)
//  Serial1 (pins 0/1 RX/TX): ESP8266 at 115200
//  LED pins: RGB on PWM outputs via SparkFun PicoBuck
// ═══════════════════════════════════════════════════

// ── TYPES ────────────────────────────────────────────
// Defined first so Arduino's auto-generated prototypes can reference Color
struct Color { uint8_t r, g, b; };

// ── PIN CONFIG ───────────────────────────────────────
const int PIN_R   = 3;
const int PIN_G   = 5;
const int PIN_B   = 6;
const int PIN_LED = 13; // onboard LED

#define ESP_SERIAL Serial1

const uint8_t PIN_VBAT   = A0;   // analog pin for the battery divider
const uint8_t PIN_ESP    = A1;   // analog pin for the ESP supply

// Divider ratio: Vout = Vin * (Rbottom / (Rtop + Rbottom))
//  Rtop = 100 kΩ, Rbottom = 56 kΩ  →  factor = 56/(100+56) ≈ 0.359
constexpr float DIVIDER_FACTOR = 56.0f / (100.0f + 56.0f);

// ADC reference: Arduino Micro runs at 5 V, 10‑bit ADC (0‑1023)
constexpr float ADC_REF_V = 5.0f;
constexpr float ADC_MAX   = 1023.0f;

// Helper: convert raw ADC to voltage (direct)
inline float adcToVolt(uint16_t raw) {
  return (raw / ADC_MAX) * ADC_REF_V;
}

// Helper: convert raw ADC from the divider to the *source* voltage
inline float adcDividedToVin(uint16_t raw) {
  float v_out = adcToVolt(raw);                 // voltage at the divider node
  return v_out / DIVIDER_FACTOR;                // back‑calculate the original Vin
}

// Helper: format a float with two decimal places (no sprintf on AVR)
String fmtVolt(float v) {
  // Clamp to a sensible range for display
  if (v < 0) v = 0;
  if (v > 99.99) v = 99.99;
  // Two‑decimal formatting
  int whole = (int)v;
  int frac  = (int)((v - whole) * 100 + 0.5);   // round
  return String(whole) + "." + (frac < 10 ? "0" : "") + String(frac);
}

// ── GAMMA TABLE ──────────────────────────────────────
// Maps linear 0-255 to perceptually linear brightness output
static const uint8_t PROGMEM gamma8[] = {
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  1,  1,  1,
    1,  1,  1,  1,  1,  1,  1,  1,  1,  2,  2,  2,  2,  2,  2,  2,
    2,  3,  3,  3,  3,  3,  3,  3,  4,  4,  4,  4,  4,  5,  5,  5,
    5,  6,  6,  6,  6,  7,  7,  7,  7,  8,  8,  8,  9,  9,  9, 10,
   10, 10, 11, 11, 11, 12, 12, 13, 13, 13, 14, 14, 15, 15, 16, 16,
   17, 17, 18, 18, 19, 19, 20, 20, 21, 21, 22, 22, 23, 24, 24, 25,
   25, 26, 27, 27, 28, 29, 29, 30, 31, 32, 32, 33, 34, 35, 35, 36,
   37, 38, 39, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 50,
   51, 52, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 66, 67, 68,
   69, 70, 72, 73, 74, 75, 77, 78, 79, 81, 82, 83, 85, 86, 87, 89,
   90, 92, 93, 95, 96, 98, 99,101,102,104,105,107,109,110,112,114,
  115,117,119,120,122,124,126,127,129,131,133,135,137,138,140,142,
  144,146,148,150,152,154,156,158,160,162,164,167,169,171,173,175,
  177,180,182,184,186,189,191,193,196,198,200,203,205,208,210,213,
  215,218,220,223,225,228,231,233,236,239,241,244,247,249,252,255
};

inline uint8_t applyGamma(uint8_t v) {
  return pgm_read_byte(&gamma8[v]);
}

inline float easeInOut(float t) {
  return 0.5f * (1.0f - cos(t * PI));
}

// ── STATE ────────────────────────────────────────────
Color   colorPrimary    = {255, 20, 0};
Color   colorSecondary  = {0, 0, 0};
bool    hasSecondary    = false;
bool    beatEnabled     = false;
uint8_t brightness      = 200;
// Sway runs at half tempo (SWAY_PERIOD_MULT × beatIntervalMs) so the slider
// range covers ~0.7s–20s. Intensity oscillates at a non-integer multiple of
// the color rate so the two cycles drift against each other organically.
static const float SWAY_PERIOD_MULT    = 2.0f;
static const float SWAY_INTENSITY_FREQ = 1.6180339f; // golden ratio φ — maximally aperiodic drift

uint8_t swayIntensity  = 0;
float   swayIntensityF = 0.0f;   // cached swayIntensity/255, updated on VAIHTELU
float   swayInvPeriodF = 1.0f / 2400.0f; // cached 1/swayPeriodMs; updated on TEMPO
unsigned long swayStartMs = 0;

// ── MASTER STATE ──────────────────────────────────────
// See docs/arduino-state-machine.md for full spec.
enum MasterState {
  DARK,
  FADING_IN,
  STATIC,
  COLOR_CHANGE,
  BEAT,
  BEAT_STOPPING,
  FADING_OUT
};

MasterState master = DARK;

// Fade / transition variables (FADING_IN, FADING_OUT, COLOR_CHANGE)
unsigned long fadeStart    = 0;
unsigned long fadeDuration = 0;
Color   fadeFromColor      = {0, 0, 0};
Color   fadeToColor        = {0, 0, 0};
uint8_t fadeFromBright     = 0;
uint8_t fadeToBright       = 0;

// Secondary-color fade (STATIC mode only)
Color         fadeFromSecondary = {0, 0, 0};
unsigned long secFadeStart      = 0;
unsigned long secFadeDuration   = 0;

// Snapshot of rendered color+brightness used by transitions and overlays
Color   renderColor  = {0, 0, 0};
uint8_t renderBright = 0;

// Beat
unsigned long beatIntervalMs = 1200; // 50 BPM default
unsigned long lastBeatMs     = 0;

// Deferred voltage reporting (scheduled after PONG to avoid blocking animation)
unsigned long voltageDueMs = 0;

// ── OVERLAY STATE ─────────────────────────────────────
// Overlays fire on top of any master state for a fixed duration.
enum OverlayState { OVL_NONE, OVL_SYKAEHDYS, OVL_SYKAEHDYS2, OVL_SYDAERI };

OverlayState overlay       = OVL_NONE;
unsigned long ovlStart     = 0;
unsigned long ovlDuration  = 0;  // used by OVL_SYKAEHDYS and OVL_SYDAERI

// SYDAERI: rapid random color flicker (sydänkohtaus — heart attack effect)
static const Color SYDAERI_PALETTE[] = {
  {255,0,0}, {0,255,0}, {0,0,255},
  {0,255,255}, {255,0,255}, {255,220,0},
  {255,255,255}
};
static const uint8_t SYDAERI_PALETTE_SIZE = 7;
Color         ovlSydaeriColor  = {255, 0, 0};
uint8_t       ovlSydaeriBright = 255;
unsigned long ovlSydaeriNextMs = 0;

// ── ONBOARD LED ──────────────────────────────────────
unsigned long ledOffAt = 0;

void ledFlash() {
  digitalWrite(PIN_LED, HIGH);
  ledOffAt = millis() + 80;
}

void tickLed() {
  if (ledOffAt && millis() >= ledOffAt) {
    digitalWrite(PIN_LED, LOW);
    ledOffAt = 0;
  }
}

// ── SERIAL BUFFER ────────────────────────────────────
char    cmdBuf[128];
uint8_t cmdBufIdx = 0;

// ── RENDER ───────────────────────────────────────────
// Brightness uses a float gamma-2 curve. A floor of 1 prevents a dead zone
// at low values: any non-zero channel at non-zero brightness stays visible.
void writeColor(Color c, uint8_t bright) {
  float b = bright / 255.0f;
  float scale = b * b;
  auto ch = [&](uint8_t ch) -> uint8_t {
    if (ch == 0 || bright == 0) return 0;
    uint8_t v = (uint8_t)(applyGamma(ch) * scale + 0.5f);
    return v == 0 ? 1 : v;
  };
  analogWrite(PIN_R, ch(c.r));
  analogWrite(PIN_G, ch(c.g));
  analogWrite(PIN_B, ch(c.b));
}

Color blendColor(Color a, Color b, float t) {
  return {
    (uint8_t)(a.r + (b.r - a.r) * t),
    (uint8_t)(a.g + (b.g - a.g) * t),
    (uint8_t)(a.b + (b.b - a.b) * t)
  };
}

// ── BEAT FRAME ───────────────────────────────────────
// Shared by BEAT, BEAT_STOPPING, and OVL_SYKAEHDYS2.
// beatPos: position within one beatIntervalMs cycle (0 … beatIntervalMs-1)
//
// The lub and dub have FIXED absolute durations so the pulse always feels
// crisp regardless of tempo. Only the trailing silence stretches.
//
// Fixed durations:
//   lub  = 150 ms  (secondary color, softer)
//   gap  =  60 ms  silence between lub and dub
//   dub  = 250 ms  (primary color, full brightness)
//   rest = beatIntervalMs - 460 ms  (≥ 0; clamped for fast tempos)
//
// If beatIntervalMs < 460 ms the active phases scale proportionally to fit.
//
// Returns: true when currently in the trailing silence (for BEAT_STOPPING).
bool writeBeatFrame(unsigned long beatPos) {
  const unsigned long LUB_MS = 100UL;
  const unsigned long GAP_MS =  40UL;
  const unsigned long DUB_MS = 180UL;
  const unsigned long ACTIVE = LUB_MS + GAP_MS + DUB_MS; // 320 ms

  unsigned long lubEnd, gapEnd, dubEnd;
  if (beatIntervalMs >= ACTIVE) {
    lubEnd = LUB_MS;
    gapEnd = LUB_MS + GAP_MS;
    dubEnd = LUB_MS + GAP_MS + DUB_MS;
  } else {
    // Fast tempo: scale active phases to fit the whole interval
    lubEnd = (unsigned long)(beatIntervalMs * LUB_MS / ACTIVE);
    gapEnd = lubEnd + (unsigned long)(beatIntervalMs * GAP_MS / ACTIVE);
    dubEnd = gapEnd + (unsigned long)(beatIntervalMs * DUB_MS / ACTIVE);
  }

  float envelope = 0.0f;
  Color beatColor = colorPrimary;

  if (beatPos < lubEnd) {
    float t = lubEnd > 0 ? (float)beatPos / lubEnd : 1.0f;
    envelope = (t < 0.3f)
      ? (t / 0.3f) * 0.7f
      : 0.7f * (1.0f - pow((t - 0.3f) / 0.7f, 1.5f));
    beatColor = hasSecondary ? colorSecondary : colorPrimary;

  } else if (beatPos < gapEnd) {
    envelope = 0.0f;

  } else if (beatPos < dubEnd) {
    unsigned long dubDuration = dubEnd - gapEnd;
    float t = dubDuration > 0 ? (float)(beatPos - gapEnd) / dubDuration : 1.0f;
    envelope = (t < 0.25f)
      ? pow(t / 0.25f, 0.4f)
      : 1.0f - pow((t - 0.25f) / 0.75f, 2.0f);
    beatColor = colorPrimary;

  } else {
    envelope = 0.0f;
  }

  uint8_t b = (uint8_t)(brightness * envelope);
  renderColor  = beatColor;
  renderBright = b;
  writeColor(beatColor, b);

  return beatPos >= dubEnd; // true = trailing silence
}

// ── MASTER TICK ───────────────────────────────────────
void tickMaster(unsigned long now) {
  switch (master) {

    case DARK:
      renderColor  = {0, 0, 0};
      renderBright = 0;
      writeColor({0, 0, 0}, 0);
      break;

    case FADING_IN: {
      float t = 1.0f;
      if (fadeDuration > 0)
        t = (float)(now - fadeStart) / (float)fadeDuration;
      if (t > 1.0f) t = 1.0f;

      uint8_t b = (uint8_t)(fadeToBright * easeInOut(t));
      renderColor  = fadeToColor;
      renderBright = b;
      writeColor(fadeToColor, b);

      if (t >= 1.0f) {
        renderBright = fadeToBright;
        master = beatEnabled ? BEAT : STATIC;
        if (master == BEAT) lastBeatMs = now;
        else swayStartMs = now;
      }
      break;
    }

    case STATIC: {
      float phase   = 2.0f * PI * (float)(now - swayStartMs) * swayInvPeriodF;
      float colorT  = 0.5f * (1.0f - cos(phase));
      float intensT = 0.5f * (1.0f - cos(phase * SWAY_INTENSITY_FREQ));
      Color effSecondary = colorSecondary;
      if (secFadeDuration > 0) {
        if (secFadeStart == 0) secFadeStart = now;
        float secT = (float)(now - secFadeStart) / (float)secFadeDuration;
        if (secT >= 1.0f) { secFadeDuration = 0; }
        else { effSecondary = blendColor(fadeFromSecondary, colorSecondary, easeInOut(secT)); }
      }
      Color secondColor = hasSecondary ? effSecondary : colorPrimary;
      Color swayColor   = blendColor(colorPrimary, secondColor, colorT);
      uint8_t swayBright = (uint8_t)(brightness * (1.0f - swayIntensityF * intensT));
      renderColor  = swayColor;
      renderBright = swayBright;
      writeColor(swayColor, swayBright);
      break;
    }

    case COLOR_CHANGE: {
      float t = 1.0f;
      if (fadeDuration > 0)
        t = (float)(now - fadeStart) / (float)fadeDuration;
      if (t > 1.0f) t = 1.0f;

      Color blended = blendColor(fadeFromColor, fadeToColor, easeInOut(t));
      renderColor  = blended;
      renderBright = brightness;
      writeColor(blended, brightness);

      if (t >= 1.0f) {
        renderColor = colorPrimary;
        master = (beatEnabled) ? BEAT : STATIC;
        if (master == BEAT) lastBeatMs = now;
        else swayStartMs = now;
      }
      break;
    }

    case BEAT: {
      unsigned long beatPos = (now - lastBeatMs) % beatIntervalMs;
      writeBeatFrame(beatPos);
      break;
    }

    case BEAT_STOPPING: {
      unsigned long beatPos = (now - lastBeatMs) % beatIntervalMs;
      bool silence = writeBeatFrame(beatPos);
      if (silence) {
        // Silence phase reached — settle to static
        renderColor  = colorPrimary;
        renderBright = brightness;
        writeColor(colorPrimary, brightness);
        master = STATIC;
        swayStartMs = now;
      }
      break;
    }

    case FADING_OUT: {
      float t = 1.0f;
      if (fadeDuration > 0)
        t = (float)(now - fadeStart) / (float)fadeDuration;
      if (t > 1.0f) t = 1.0f;

      uint8_t b = (uint8_t)(fadeFromBright * (1.0f - easeInOut(t)));
      renderColor  = fadeFromColor;
      renderBright = b;
      writeColor(fadeFromColor, b);

      if (t >= 1.0f) {
        renderBright = 0;
        writeColor({0, 0, 0}, 0);
        master = DARK;
      }
      break;
    }
  }
}

// ── OVERLAY TICK ──────────────────────────────────────
// Returns true if overlay wrote to the LED (master should not).
bool tickOverlay(unsigned long now) {
  if (overlay == OVL_NONE) return false;

  unsigned long elapsed = now - ovlStart;

  if (overlay == OVL_SYKAEHDYS) {
    if (elapsed >= ovlDuration) {
      overlay = OVL_NONE;
      return false;
    }
    float t = (float)elapsed / (float)ovlDuration;
    float envelope = (t < 0.1f)
      ? t / 0.1f
      : 1.0f - easeInOut((t - 0.1f) / 0.9f);

    // Blend: from off we flash primary; from on we dim current
    bool isOn = (master != DARK && master != FADING_OUT);
    if (!isOn || renderBright == 0) {
      writeColor(colorPrimary, (uint8_t)(brightness * envelope));
    } else {
      writeColor(renderColor, (uint8_t)(renderBright * (1.0f - envelope)));
    }
    return true;
  }

  if (overlay == OVL_SYKAEHDYS2) {
    if (elapsed >= beatIntervalMs) {
      overlay = OVL_NONE;
      return false;
    }
    // Active beat phases fit within ACTIVE ms; beyond that ease the pre-overlay state back in
    const unsigned long ACTIVE = 320UL;
    unsigned long activeEnd = (beatIntervalMs < ACTIVE) ? beatIntervalMs : ACTIVE;
    if (elapsed < activeEnd) {
      writeBeatFrame(elapsed);
    } else {
      unsigned long silenceDur = beatIntervalMs - activeEnd;
      float t = silenceDur > 0 ? (float)(elapsed - activeEnd) / (float)silenceDur : 1.0f;
      if (t > 1.0f) t = 1.0f;
      writeColor(ovlSydaeriColor, (uint8_t)(ovlSydaeriBright * easeInOut(t)));
    }
    return true;
  }

  if (overlay == OVL_SYDAERI) {
    if (ovlDuration > 0 && elapsed >= ovlDuration) {
      overlay = OVL_NONE;
      return false;
    }
    if (now >= ovlSydaeriNextMs) {
      uint8_t idx  = random(SYDAERI_PALETTE_SIZE);
      ovlSydaeriColor  = SYDAERI_PALETTE[idx];
      ovlSydaeriBright = random(100, 256);
      ovlSydaeriNextMs = now + random(25, 95);
    }
    writeColor(ovlSydaeriColor, ovlSydaeriBright);
    return true;
  }

  return false;
}

// ── ANIMATION TICK ────────────────────────────────────
void tickAnimation() {
  unsigned long now = millis();
  bool overlayActive = tickOverlay(now);
  if (!overlayActive) tickMaster(now);
}

// -------------------------------------------------------------------
//  Send voltage readings. Called from loop() after a non-blocking delay
//  so the ESP has time to forward the preceding PONG over TCP first.
void sendVoltageReadings() {
  uint16_t rawBat = analogRead(PIN_VBAT);
  ESP_SERIAL.println("JAENNITE BAT " + fmtVolt(adcDividedToVin(rawBat)));
  uint16_t rawEsp = analogRead(PIN_ESP);
  ESP_SERIAL.println("JAENNITE ESP " + fmtVolt(adcToVolt(rawEsp)));
}

// ── COMMAND PARSER ────────────────────────────────────
void processCommand(char* cmd) {
  Serial.print("CMD: "); Serial.println(cmd);

  // PING ARDUINO <timestamp>
  if (strncmp(cmd, "PING ARDUINO", 12) == 0) {
    char response[64];
    snprintf(response, sizeof(response), "PONG ARDUINO%s", cmd + 12);
    // Send PONG, then schedule voltage readings after a short delay so the
    // ESP has time to forward the PONG over TCP before the next messages arrive.
    ESP_SERIAL.println(response);
    voltageDueMs = millis() + 15;
    return;
  }

  // PAEAELLE <ms>
  if (strncmp(cmd, "PAEAELLE ", 9) == 0) {
    // Only act when currently dark
    if (master != DARK) { ledFlash(); return; }

    unsigned long ms = atol(cmd + 9);
    if (beatEnabled) {
      // Skip fade — go straight to beat
      lastBeatMs   = millis();
      master       = BEAT;
    } else {
      fadeFromColor  = {0, 0, 0};
      fadeToColor    = colorPrimary;
      fadeFromBright = 0;
      fadeToBright   = brightness;
      fadeStart      = millis();
      fadeDuration   = ms;
      master         = FADING_IN;
    }
    ledFlash();
    return;
  }

  // POIS <ms>
  if (strncmp(cmd, "POIS ", 5) == 0) {
    if (master == DARK) { ledFlash(); return; }

    unsigned long ms = atol(cmd + 5);
    fadeFromColor  = renderColor;
    fadeFromBright = renderBright;
    // If in beat, snap renderBright to full brightness for a clean fade
    if (master == BEAT || master == BEAT_STOPPING) {
      fadeFromColor  = colorPrimary;
      fadeFromBright = brightness;
    }
    fadeStart    = millis();
    fadeDuration = ms;
    master       = FADING_OUT;
    ledFlash();
    return;
  }

  // BLACKOUT
  if (strcmp(cmd, "BLACKOUT") == 0) {
    master       = DARK;
    overlay      = OVL_NONE;
    renderColor  = {0, 0, 0};
    renderBright = 0;
    writeColor({0, 0, 0}, 0);
    ledFlash();
    return;
  }

  // SYKAEHDYS <ms>
  if (strncmp(cmd, "SYKAEHDYS ", 10) == 0) {
    if (overlay == OVL_NONE) {
      ovlDuration = atol(cmd + 10);
      ovlStart    = millis();
      overlay     = OVL_SYKAEHDYS;
    }
    return;
  }

  // SYKAEHDYS2 — one-shot lub-dub overlay; re-triggers from start if already running
  if (strcmp(cmd, "SYKAEHDYS2") == 0) {
    ovlSydaeriColor  = renderColor;   // capture return-to target for silence fade
    ovlSydaeriBright = renderBright;
    ovlStart = millis();
    overlay  = OVL_SYKAEHDYS2;
    return;
  }

  // SYDAERI PAEAELLE — start indefinitely (hold mode)
  if (strcmp(cmd, "SYDAERI PAEAELLE") == 0) {
    ovlDuration      = 0; // 0 = run until POIS
    ovlStart         = millis();
    ovlSydaeriNextMs = 0;
    overlay          = OVL_SYDAERI;
    ledFlash();
    return;
  }

  // SYDAERI POIS — stop
  if (strcmp(cmd, "SYDAERI POIS") == 0) {
    if (overlay == OVL_SYDAERI) overlay = OVL_NONE;
    return;
  }

  // SYDAERI <ms> — timed fallback (kept for compatibility)
  if (strncmp(cmd, "SYDAERI ", 8) == 0) {
    ovlDuration      = atol(cmd + 8);
    ovlStart         = millis();
    ovlSydaeriNextMs = 0;
    overlay          = OVL_SYDAERI;
    ledFlash();
    return;
  }

  // SYKE PAEAELLE — enable beat
  if (strcmp(cmd, "SYKE PAEAELLE") == 0) {
    beatEnabled = true;
    if (master == STATIC || master == COLOR_CHANGE) {
      lastBeatMs = millis();
      master     = BEAT;
    } else if (master == BEAT_STOPPING) {
      master = BEAT; // cancel graceful stop
    }
    // DARK / FADING_IN / FADING_OUT: flag stored; takes effect on next settle
    return;
  }

  // SYKE POIS — disable beat gracefully
  if (strcmp(cmd, "SYKE POIS") == 0) {
    beatEnabled = false;
    if (master == BEAT) {
      master = BEAT_STOPPING;
    }
    return;
  }

  // SYKE NOLLAA — reset beat phase to zero (sway unaffected)
  if (strcmp(cmd, "SYKE NOLLAA") == 0) {
    lastBeatMs = millis();
    return;
  }

  // VAERI <r>,<g>,<b> <ms>
  if (strncmp(cmd, "VAERI ", 6) == 0) {
    int r, g, b;
    unsigned long ms = 0;
    if (sscanf(cmd + 6, "%d,%d,%d %lu", &r, &g, &b, &ms) >= 3) {
      Color newColor = {
        (uint8_t)constrain(r, 0, 255),
        (uint8_t)constrain(g, 0, 255),
        (uint8_t)constrain(b, 0, 255)
      };
      colorPrimary = newColor;
      if (master == STATIC) {
        if (ms > 0) {
          fadeFromColor = renderColor;
          fadeToColor   = newColor;
          fadeStart     = millis();
          fadeDuration  = ms;
          master        = COLOR_CHANGE;
        }
        // ms == 0: static tick will render new color next frame
      }
      // BEAT / BEAT_STOPPING: picked up immediately by writeBeatFrame
      // Other: applied at next settle
    }
    return;
  }

  // VAERI2 <r>,<g>,<b> [<ms>]
  if (strncmp(cmd, "VAERI2 ", 7) == 0) {
    int r, g, b;
    unsigned long ms = 0;
    int parsed = sscanf(cmd + 7, "%d,%d,%d %lu", &r, &g, &b, &ms);
    if (parsed >= 3) {
      Color newSec = {
        (uint8_t)constrain(r, 0, 255),
        (uint8_t)constrain(g, 0, 255),
        (uint8_t)constrain(b, 0, 255)
      };
      if (ms > 0 && (master == STATIC || master == COLOR_CHANGE)) {
        fadeFromSecondary = colorSecondary;
        secFadeStart    = 0;  // 0 = start on first STATIC tick
        secFadeDuration = ms;
      }
      colorSecondary = newSec;
      hasSecondary   = true;
    }
    return;
  }

  // KIRKKAUS <0-255>
  if (strncmp(cmd, "KIRKKAUS ", 9) == 0) {
    brightness = (uint8_t)constrain(atoi(cmd + 9), 0, 255);
    // STATIC: will render on next tick; BEAT: picked up immediately.
    return;
  }

  // TEMPO <bpm>
  if (strncmp(cmd, "TEMPO ", 6) == 0) {
    int bpm = atoi(cmd + 6);
    if (bpm > 0) {
      unsigned long newInterval = 60000UL / bpm;
      unsigned long now = millis();
      // Preserve beat phase
      if ((master == BEAT || master == BEAT_STOPPING) && newInterval > 0) {
        unsigned long beatPos = (now - lastBeatMs) % beatIntervalMs;
        float phase   = (float)beatPos / (float)beatIntervalMs;
        lastBeatMs    = now - (unsigned long)(phase * newInterval);
      }
      // Preserve sway phase: scale elapsed by interval ratio (no modulo needed)
      if (master == STATIC) {
        float elapsed = (float)(now - swayStartMs);
        swayStartMs = now - (unsigned long)(elapsed * (float)beatIntervalMs / (float)newInterval);
      }
      beatIntervalMs = newInterval;
      swayInvPeriodF = 1.0f / ((float)newInterval * SWAY_PERIOD_MULT);
    }
    return;
  }

  // VAIHTELU <0-255>
  if (strncmp(cmd, "VAIHTELU ", 9) == 0) {
    swayIntensity  = (uint8_t)constrain(atoi(cmd + 9), 0, 255);
    swayIntensityF = swayIntensity / 255.0f;
    return;
  }
}

// ── SETUP ─────────────────────────────────────────────
void setup() {
  randomSeed(analogRead(A0));
  Serial.begin(9600);
  ESP_SERIAL.begin(115200);

  pinMode(PIN_R,   OUTPUT);
  pinMode(PIN_G,   OUTPUT);
  pinMode(PIN_B,   OUTPUT);
  pinMode(PIN_LED, OUTPUT);
  writeColor({0, 0, 0}, 0);

  Serial.println("Zobcore Arduino ready");
}

// ── LOOP ──────────────────────────────────────────────
void loop() {
  while (ESP_SERIAL.available()) {
    char c = ESP_SERIAL.read();
    if (c == '\n' || c == '\r') {
      if (cmdBufIdx > 0) {
        cmdBuf[cmdBufIdx] = '\0';
        processCommand(cmdBuf);
        cmdBufIdx = 0;
      }
    } else {
      if (cmdBufIdx < sizeof(cmdBuf) - 1) {
        cmdBuf[cmdBufIdx++] = c;
      }
    }
  }

  if (voltageDueMs && millis() >= voltageDueMs) {
    voltageDueMs = 0;
    sendVoltageReadings();
  }
  tickAnimation();
  tickLed();
}
