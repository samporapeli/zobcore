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
bool    beatEnabled     = false;   // separate from hasSecondary
uint8_t brightness      = 200;

Color   currentColor    = {0, 0, 0};
uint8_t currentBright   = 0;
bool    isOn            = false;

// ── ANIMATION ────────────────────────────────────────
enum AnimMode {
  ANIM_NONE,
  ANIM_FADE_IN,
  ANIM_FADE_OUT,
  ANIM_COLOR_CHANGE,
  ANIM_SYKAEHDYS,
  ANIM_SYKAEHDYS2,
  ANIM_BEAT
};

AnimMode      animMode      = ANIM_NONE;
unsigned long animStart     = 0;
unsigned long animDuration  = 0;

Color   fadeFromColor   = {0, 0, 0};
Color   fadeToColor     = {0, 0, 0};
uint8_t fadeFromBright  = 0;
uint8_t fadeToBright    = 0;

// Beat state
unsigned long beatIntervalMs = 1200; // 50 BPM default
unsigned long lastBeatMs     = 0;
bool          beatStopping   = false;

// Sykahdys direction
bool sykahdysFromOff = true;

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
// Brightness and color are gamma-corrected independently so all
// channels reach zero at the same brightness value.
void writeColor(Color c, uint8_t bright) {
  // Colour channels use the gamma LUT (perceptually linear mixing).
  // Brightness uses a float gamma-2 curve so all channels reach zero together
  // AND there is no dead zone at the low end (unlike the LUT which rounds to 0
  // for inputs < 28).
  float b = bright / 255.0f;
  float scale = b * b;
  analogWrite(PIN_R, (uint8_t)(applyGamma(c.r) * scale + 0.5f));
  analogWrite(PIN_G, (uint8_t)(applyGamma(c.g) * scale + 0.5f));
  analogWrite(PIN_B, (uint8_t)(applyGamma(c.b) * scale + 0.5f));
}

Color blendColor(Color a, Color b, float t) {
  return {
    (uint8_t)(a.r + (b.r - a.r) * t),
    (uint8_t)(a.g + (b.g - a.g) * t),
    (uint8_t)(a.b + (b.b - a.b) * t)
  };
}

// ── BEAT ENVELOPE ────────────────────────────────────
// Shared by ANIM_BEAT (continuous) and ANIM_SYKAEHDYS2 (one-shot).
//
// Timing within one beatIntervalMs cycle (proportions):
//   0–15%   lub attack+decay   (secondary color, softer)
//   15–20%  gap
//   20–45%  dub attack+decay   (primary color, full brightness)
//   45–100% silence
void writeBeatFrame(unsigned long beatPos) {
  unsigned long lubEnd = (unsigned long)(beatIntervalMs * 0.15f);
  unsigned long gapEnd = (unsigned long)(beatIntervalMs * 0.20f);
  unsigned long dubEnd = (unsigned long)(beatIntervalMs * 0.45f);

  float envelope = 0.0f;
  Color beatColor = colorPrimary;

  if (beatPos < lubEnd) {
    float t = (float)beatPos / lubEnd;
    if (t < 0.3f)
      envelope = (t / 0.3f) * 0.7f;
    else
      envelope = 0.7f * (1.0f - pow((t - 0.3f) / 0.7f, 1.5f));
    beatColor = hasSecondary ? colorSecondary : colorPrimary;

  } else if (beatPos < gapEnd) {
    envelope = 0.0f;

  } else if (beatPos < dubEnd) {
    float t = (float)(beatPos - gapEnd) / (dubEnd - gapEnd);
    if (t < 0.25f)
      envelope = pow(t / 0.25f, 0.4f);
    else
      envelope = 1.0f - pow((t - 0.25f) / 0.75f, 2.0f);
    beatColor = colorPrimary;

  } else {
    envelope = 0.0f;
  }

  writeColor(beatColor, (uint8_t)(brightness * envelope));
}

// ── BEAT TICK ────────────────────────────────────────
void tickBeat(unsigned long now) {
  unsigned long beatPos = (now - lastBeatMs) % beatIntervalMs;
  writeBeatFrame(beatPos);

  // Graceful stop: once silence phase begins, restore static primary colour.
  // Lights stay ON — only the beat animation stops.
  if (beatStopping) {
    unsigned long dubEnd = (unsigned long)(beatIntervalMs * 0.45f);
    if (beatPos >= dubEnd) {
      currentColor  = colorPrimary;
      currentBright = brightness;
      writeColor(colorPrimary, brightness);
      animMode     = ANIM_NONE;
      beatStopping = false;
    }
  }
}

// ── ANIMATION TICK ────────────────────────────────────
void tickAnimation() {
  unsigned long now = millis();
  if (animMode == ANIM_NONE) return;

  float t = 1.0f;
  if (animDuration > 0) {
    t = (float)(now - animStart) / (float)animDuration;
    if (t > 1.0f) t = 1.0f;
  }

  if (animMode == ANIM_FADE_IN) {
    uint8_t bright = (uint8_t)(fadeToBright * easeInOut(t));
    writeColor(fadeToColor, bright);
    currentColor  = fadeToColor;
    currentBright = bright;
    if (t >= 1.0f) {
      isOn          = true;
      currentBright = fadeToBright;
      if (beatEnabled) {
        animMode   = ANIM_BEAT;
        lastBeatMs = now;
        beatStopping = false;
      } else {
        animMode = ANIM_NONE;
      }
    }
  }

  else if (animMode == ANIM_FADE_OUT) {
    uint8_t bright = (uint8_t)(fadeFromBright * (1.0f - easeInOut(t)));
    writeColor(currentColor, bright);
    currentBright = bright;
    if (t >= 1.0f) {
      isOn          = false;
      animMode      = ANIM_NONE;
      currentBright = 0;
      writeColor({0, 0, 0}, 0);
    }
  }

  else if (animMode == ANIM_COLOR_CHANGE) {
    Color blended = blendColor(fadeFromColor, fadeToColor, easeInOut(t));
    writeColor(blended, currentBright);
    currentColor = blended;
    if (t >= 1.0f) {
      currentColor = fadeToColor;
      if (beatEnabled && isOn) {
        animMode = ANIM_BEAT;
        // Keep lastBeatMs unchanged for continuity
      } else {
        animMode = ANIM_NONE;
      }
    }
  }

  else if (animMode == ANIM_SYKAEHDYS) {
    float envelope;
    if (t < 0.1f) {
      envelope = t / 0.1f;
    } else {
      float decayT = (t - 0.1f) / 0.9f;
      envelope = 1.0f - easeInOut(decayT);
    }

    if (sykahdysFromOff) {
      writeColor(colorPrimary, (uint8_t)(brightness * envelope));
    } else {
      writeColor(currentColor, (uint8_t)(currentBright * (1.0f - envelope)));
    }

    if (t >= 1.0f) {
      if (sykahdysFromOff) {
        writeColor({0, 0, 0}, 0);
        currentBright = 0;
      } else {
        writeColor(currentColor, currentBright);
      }
      // Resume beat if it was running when sykähdys fired
      if (beatEnabled && isOn) {
        animMode = ANIM_BEAT;
      } else {
        animMode = ANIM_NONE;
      }
    }
  }

  else if (animMode == ANIM_SYKAEHDYS2) {
    unsigned long elapsed = now - animStart;
    if (elapsed >= beatIntervalMs) {
      // One-shot complete: restore output
      if (isOn) writeColor(currentColor, currentBright);
      else      writeColor({0, 0, 0}, 0);
      animMode = ANIM_NONE;
    } else {
      writeBeatFrame(elapsed);
    }
  }

  else if (animMode == ANIM_BEAT) {
    tickBeat(now);
  }
}

// ── COMMAND PARSER ────────────────────────────────────
void processCommand(char* cmd) {
  Serial.print("CMD: "); Serial.println(cmd);

  // PING ARDUINO <timestamp>
  if (strncmp(cmd, "PING ARDUINO", 12) == 0) {
    char response[64];
    snprintf(response, sizeof(response), "PONG ARDUINO%s", cmd + 12);
    ESP_SERIAL.println(response);
    return;
  }

  // PAEAELLE <ms>
  if (strncmp(cmd, "PAEAELLE ", 9) == 0) {
    unsigned long ms = atol(cmd + 9);
    if (beatEnabled) {
      // Skip fade — go straight to beat
      if (animMode != ANIM_BEAT) {
        isOn          = true;
        currentColor  = colorPrimary;
        currentBright = brightness;
        animMode      = ANIM_BEAT;
        lastBeatMs    = millis();
        beatStopping  = false;
      }
    } else {
      fadeFromColor  = currentColor;
      fadeToColor    = colorPrimary;
      fadeFromBright = currentBright;
      fadeToBright   = brightness;
      animStart      = millis();
      animDuration   = ms;
      animMode       = ANIM_FADE_IN;
      isOn           = true;
    }
    ledFlash();
    return;
  }

  // POIS <ms>
  if (strncmp(cmd, "POIS ", 5) == 0) {
    unsigned long ms = atol(cmd + 5);
    if (animMode == ANIM_BEAT) {
      // Cut beat immediately and fade to off
      beatStopping  = false;
      currentColor  = colorPrimary;
      currentBright = brightness;
    }
    fadeFromBright = currentBright;
    animStart      = millis();
    animDuration   = ms;
    animMode       = ANIM_FADE_OUT;
    ledFlash();
    return;
  }

  // BLACKOUT
  if (strcmp(cmd, "BLACKOUT") == 0) {
    animMode      = ANIM_NONE;
    isOn          = false;
    currentBright = 0;
    beatStopping  = false;
    ledFlash();
    writeColor({0, 0, 0}, 0);
    return;
  }

  // SYKAEHDYS <ms>
  if (strncmp(cmd, "SYKAEHDYS ", 10) == 0) {
    unsigned long ms = atol(cmd + 10);
    sykahdysFromOff = !isOn;
    animStart       = millis();
    animDuration    = ms;
    animMode        = ANIM_SYKAEHDYS;
    return;
  }

  // SYKAEHDYS2 — one-shot lub-dub
  if (strcmp(cmd, "SYKAEHDYS2") == 0) {
    if (animMode == ANIM_NONE) {
      animStart = millis();
      animMode  = ANIM_SYKAEHDYS2;
    }
    return;
  }

  // SYKE PAEAELLE — enable beat (independent of secondary color)
  if (strcmp(cmd, "SYKE PAEAELLE") == 0) {
    beatEnabled = true;
    if (animMode == ANIM_BEAT) {
      beatStopping = false; // cancel any pending stop
    } else if (isOn && animMode == ANIM_NONE) {
      animMode   = ANIM_BEAT;
      lastBeatMs = millis();
    }
    return;
  }

  // SYKE POIS — disable beat gracefully
  if (strcmp(cmd, "SYKE POIS") == 0) {
    beatEnabled = false;
    if (animMode == ANIM_BEAT) {
      beatStopping = true;
    }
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
      // Don't interrupt beat — tickBeat picks up colorPrimary immediately.
      // For non-beat static-on, do a color change animation.
      if (isOn && animMode != ANIM_FADE_IN && animMode != ANIM_FADE_OUT
                && animMode != ANIM_BEAT) {
        fadeFromColor = currentColor;
        fadeToColor   = newColor;
        animStart     = millis();
        animDuration  = ms;
        animMode      = ANIM_COLOR_CHANGE;
      }
    }
    return;
  }

  // VAERI2 <r>,<g>,<b>
  // Sets secondary color only — beat is controlled by SYKE PAEAELLE/POIS
  if (strncmp(cmd, "VAERI2 ", 7) == 0) {
    int r, g, b;
    if (sscanf(cmd + 7, "%d,%d,%d", &r, &g, &b) == 3) {
      colorSecondary = {
        (uint8_t)constrain(r, 0, 255),
        (uint8_t)constrain(g, 0, 255),
        (uint8_t)constrain(b, 0, 255)
      };
      hasSecondary = true;
    }
    return;
  }

  // KIRKKAUS <0-255>
  if (strncmp(cmd, "KIRKKAUS ", 9) == 0) {
    brightness = (uint8_t)constrain(atoi(cmd + 9), 0, 255);
    if (isOn && animMode == ANIM_NONE) {
      writeColor(currentColor, brightness);
      currentBright = brightness;
    }
    return;
  }

  // TEMPO <bpm>
  if (strncmp(cmd, "TEMPO ", 6) == 0) {
    int bpm = atoi(cmd + 6);
    if (bpm > 0) {
      unsigned long newInterval = 60000UL / bpm;
      // Preserve phase position so the beat doesn't jump on tempo change
      if (animMode == ANIM_BEAT && newInterval > 0) {
        unsigned long now    = millis();
        unsigned long beatPos = (now - lastBeatMs) % beatIntervalMs;
        float phase  = (float)beatPos / (float)beatIntervalMs;
        lastBeatMs   = now - (unsigned long)(phase * newInterval);
      }
      beatIntervalMs = newInterval;
    }
    return;
  }
}

// ── SETUP ─────────────────────────────────────────────
void setup() {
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

  tickAnimation();
  tickLed();
}
