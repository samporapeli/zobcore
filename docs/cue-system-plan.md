# Zobcore — Cue System Plan

## Status: design phase, not implemented

---

## Concept

A cue is a one-button action that sets the heart to a fully known state:
color, brightness, tempo, beat on/off, lights on/off. Designed to be
edited directly in the HTML before a show — no configuration UI.

---

## Cue definition format (proposed)

```js
var CUES = [
  {
    label: 'LEPO',        // shown on button
    color:  {r: 80, g: 0, b: 0},
    color2: null,         // secondary color, or null to leave unchanged
    brightness: 120,
    tempo: 55,
    speed: 900,           // fade duration used for PAEAELLE / POIS
    beat: false,
    on: false,
  },
  {
    label: 'TAISTELU',
    color:  {r: 255, g: 20, b: 0},
    color2: {r: 40, g: 0, b: 60},
    brightness: 230,
    tempo: 110,
    speed: 120,
    beat: true,
    on: true,
  },
];
```

Fields with `null` = leave that aspect of state unchanged.

---

## fireCue(cue) logic (proposed)

1. Apply each field to `state` (kirkkaus, tempo, primaryColor, etc.)
2. Update all relevant UI elements (sliders, swatch selection, speed btn)
3. Send commands in order:
   - KIRKKAUS
   - TEMPO
   - VAERI r,g,b ms
   - VAERI2 r,g,b (if color2 set)
   - SYKE PAEAELLE / SYKE POIS (if beat field set)
   - PAEAELLE ms / POIS ms / neither (based on `on` field vs current state)

The goal: after firing a cue, the UI reflects the new state accurately
so the operator can take manual control immediately without confusion.

---

## Trigger

- **Keyboard**: Shift+1 through Shift+9
- **UI**: buttons auto-generated from CUES array, placed at the **top**
  of the controls panel (above Komennot section)

---

## UI button design (proposed)

- Small row at the very top, full width
- Each button: cue label + `[⇧N]` key hint
- Neutral styling (maybe amber), distinct from cue-btn action buttons
- No PÄÄLLE/POIS semantics — firing a cue always sets a complete state

---

## Open questions

- Should firing a cue always turn lights on/off based on `on` field,
  or should `on: null` mean "leave lights as they are"?
  → Leaning toward: `on: null` = don't change, `true`/`false` = force
- Should cues have an optional `name` for display vs a short `label`?
- Should firing a cue be logged/timestamped in the status panel?

---

## Not in scope

- No cue editor UI
- No cue sequences / timelines
- No MIDI or OSC trigger (keyboard only for now)
