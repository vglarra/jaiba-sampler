# Physical hex pad view

The sampler has an alternate pad view that mirrors the real 16-tile Jaiba drum
shell instead of the two 8-pad rectangular rows.

## Geometry source

Captured from the Blender CAD generator in the
`jaiba-drum-hexa-trays` repository (`jaiva-hexa-drum-trays-walls-full-script.py`):

- 16 pointy-top hexagons in one cluster: **9 right-hemisphere tiles** (R00–R08)
  and **7 left-hemisphere tiles** (L00–L06).
- `HEX_FLAT_WIDTH = 84 mm`; circumradius = `84 / sqrt(3)` mm.
- Tile centres use the script's `grid_orig` coordinates. Row centres are at
  `±109.1192` / `±36.3731 mm`; columns are spaced 84 mm (51 mm horizontal
  stagger on alternate rows).
- The four printable quadrant STLs (`Walls2_TOP_LEFT`, `TOP_RIGHT`,
  `BOTTOM_LEFT`, `BOTTOM_RIGHT`) are the physical print splits of the same
  geometry; the view does not depend on any STL meshes at runtime.

A simplified reference rendering is committed at
[`src/Resources/jaiba-hex-pad-layout.svg`](../src/Resources/jaiba-hex-pad-layout.svg).
The app does **not** parse SVG/STL during audio or UI updates: the coordinates
are compiled as a tiny static vector table in `src/HexPadGrid.h`, and each pad
caches its six-vertex `juce::Path` on resize. Drawing is just fills/strokes of
those cached paths, so the view adds no meaningful latency.

## Pad mapping

Sampler pads are 1-based on screen; internally 0-based.

| Sampler pad | Hemisphere | CAD tile |
|---|---|---|
| 1 | Right | R02 |
| 2 | Right | R03 |
| 3 | Right | R08 |
| 4 | Right | R05 |
| 5 | Right | R07 |
| 6 | Right | R06 |
| 7 | Right | R00 |
| 8 | Right | R01 |
| 9 | Right | R04 |
| 10 | Left | L00 |
| 11 | Left | L01 |
| 12 | Left | L02 |
| 13 | Left | L03 |
| 14 | Left | L04 |
| 15 | Left | L05 |
| 16 | Left | L06 |

The right mapping preserves the existing documented right-board sensor mapping
for pads 1–6 (R02/R03/R08/R05/R07/R06) and assigns the three added right tiles
R00/R01/R04 to sampler pads 7–9. The left hemisphere maps L00–L06 in order to
sampler pads 10–16. The table lives in `JaibaHexLayout::kTiles` and can be
adjusted in one place if the wiring order changes.

## UI

- The **Hex View** button lives in the top bar (between Menu and Reset).
- Pressing it hides the sample card, level meter and loop launcher and shows the
  full-size physical cluster; the button changes to **Row View** to return.
- Hex pads are interactive and use the same callbacks as the rectangular pad
  grid: tap to select/trigger, release to note-off, sample names, selected /
  triggered / MIDI-freeze states and track-edit highlighting.
- A fixed **10 px horizontal gap** separates the left and right hemisphere groups;
  tiles inside each hemisphere still touch edge-to-edge.
- The bank row and top toolbar remain visible in hex view.

## Hex Performance View + Expandable Edit Card

- The Hex View stays in pure performance mode by default: `sampleCard` is hidden and pad taps only select/trigger.
- A dedicated **Edit** toggle appears in the hex top bar. It opens the existing
  `SampleCard` as a centered floating overlay (about 72% of the hex area, clamped
  to 900x620) with chamfered corners, a 92% dark-green panel, a 2px banglad-green
  border/glow and a dedicated **Close** button.
- While Edit is open, the hex grid is dimmed with
  `Theme::richBlack().withAlpha(0.55f)`; triggered pads are redrawn above the dim
  layer so live sensor hits remain visible.
- Tapping a visible hex pad while Edit is open still selects and triggers it, and
  the overlay updates through the existing `onPadSelected` -> `updateUIFromSettings`
  flow. No double-click/long-press edit gesture is used.
- Open/close uses a 140–160 ms `ComponentAnimator` bloom/collapse from the selected
  hex centre; the animator timer stops when finished.
- Audio callback, MIDI collector and Synthesiser noteOn/noteOff paths are unchanged.
