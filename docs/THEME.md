# Unified Jaiba Sampler theme

The entire UI (top chrome, sampler card, controls, ADSR, EQ, Rec, Seq, Loop,
visualizer, row pads, side pad grids and Hex View) now uses one strict palette.

## Palette tokens (`src/Theme.h`)

| Token | Value | Use |
|---|---|---|
| `richBlack` | `#021A1A` | App canvas, dark surfaces, text on green/pink |
| `darkGreen` | `#001C1C` | Header/transport bar, panels, cards, inactive buttons, dropdowns |
| `bangladGreen` | `#00E676` | Primary accent: active tabs/buttons, waveform, borders, sliders, loaded indicators |
| `antiFlashWhite` | `#F5F9F8` | Primary text, icons, neutral light elements |
| `mutedGreen` | `rgba(0,230,118,0.25..0.40)` | Inactive borders, dividers, grid lines |
| `warningRed` | `#D9534F` | Reset, Record, Stop, Clear and Delete actions only |

Pink/fuchsia are **not** part of the chrome or editor palette. They are reserved
for pad interaction states:

| State | Fill | Border | Text |
|---|---|---|---|
| Pad idle | `#001C1C` / `#021A1A` | muted green | `#F5F9F8` (70–75% for labels) |
| Pad selected | `#E86CE6` | `#F5F9F8` or `#00E676`, no glow | `#021A1A` |
| Pad hit | `#FF00FF` + outer glow | `#F5F9F8`, thicker | `#F5F9F8` |

The same selected/hit states are used in Hex View, the row pad strips and the
right-side slot grid.

## Typography

The UI uses the system clean sans-serif (`juce::FontOptions`) with semibold /
bold weights; no monospaced display fonts are used for tabs or controls.
Primary labels are anti-flash-white at 90–100% opacity; metadata and truncated
sample labels use 60–75% opacity.

## Additional notes

- `JaibaLookAndFeel` in `src/Theme.h` sets the same palette for menus, dialogs,
  combo popups, text editors and scrollbars.
- The old multi-theme selector was removed; all views resolve to this one theme.
- Destructive actions use warning red: Reset, Record/Rec, Stop/Rec, Clear,
  Delete, EQ Reset, Slice Reset and Loop Rec.
