# Rec tab — sound-card input recording

**Date:** 2026-12-27  
**Status:** implemented

## 1. Requirement

The Rec tab must record audio coming from the sound card's inputs instead of
capturing pad triggers / the master output. The workstation card is an
M-Audio Delta 1010LT, which exposes:

- **2 XLR mic/line inputs** (analog inputs 1–2; mic vs line is set by the
  board's hardware jumpers)
- **6 RCA line inputs** (analog inputs 3–8, three stereo pairs)

The Rec tab therefore needs a **source selector** that offers the two mic
inputs and the RCA line input pairs, and the old Rec-tab pattern recorder must
be removed.

## 2. Source mapping

ALSA's ICE1712 "multi" capture stream is 12 channels wide:

- channels `0–7` = analog inputs 1–8 (direct ADC channels)
- channels `8–9` = S/PDIF L/R
- channels `10–11` = the card's digital-mixer stereo output

The app requests and captures only the **8 analog input channels**, so the
selected source is isolated (the mixer output is a mix of all inputs and stays
off). On this Delta 1010LT the mapping is:

The Rec-tab source combo lists stereo pairs **and** individual mono channels:

| Rec tab source          | Delta analog inputs | Capture channels (0-based) | WAV channels |
|-------------------------|---------------------|----------------------------|--------------|
| `Mic 1 (XLR 1)`         | 1                   | 0                          | 1 (mono)     |
| `Mic 1-2 (stereo)`      | 1–2                 | 0–1                        | 2 (stereo)   |
| `Mic 2 (XLR 2)`         | 2                   | 1                          | 1 (mono)     |
| `RCA 3-4 (stereo)`      | 3–4                 | 2–3                        | 2 (stereo)   |
| `RCA 3 (mono)`          | 3                   | 2                          | 1 (mono)     |
| `RCA 4 (mono)`          | 4                   | 3                          | 1 (mono)     |
| `RCA 5-6 (stereo)`      | 5–6                 | 4–5                        | 2 (stereo)   |
| `RCA 5 (mono)`          | 5                   | 4                          | 1 (mono)     |
| `RCA 6 (mono)`          | 6                   | 5                          | 1 (mono)     |
| `RCA 7-8 (stereo)`      | 7–8                 | 6–7                        | 2 (stereo)   |
| `RCA 7 (mono)`          | 7                   | 6                          | 1 (mono)     |
| `RCA 8 (mono)`          | 8                   | 7                          | 1 (mono)     |

The selected option alone decides mono vs stereo; there is no separate mono
toggle. Mono entries write a 1-channel WAV and show the level on both meter
bars; stereo entries write a 2-channel WAV and show L/R separately.

Verified on the host by muting each `ADC Volume` control and measuring the
direct capture channels (analog input N → capture channel N−1).

`src/InputRecorder.h` is the single definition used by both the UI and the
capture engine. The selected source is persisted in the app settings as
`recInputSource`.

## 3. Audio device setup

- On startup the sampler opens **8 analog input channels + 8 analog output
  channels** so the user can switch mic/RCA sources and choose monitor outputs
  without reopening the ALSA device. Pads, sequencer, click and test tone render
  only to main outputs 1-2; monitor routing is the only user of outputs 3-8.
- Older saved audio state has no input device or channel mask. On load it is
  migrated: an empty input device is set to the same full-duplex device as the
  output, and explicit input/output-channel masks are dropped so the requested
  8-in/8-out masks are used. (The ICE1712 hardware capture stream still runs at
  its fixed 12 channels; JUCE only exposes the 8 analog inputs plus 8 analog
  outputs to the app.)
- `AudioSourcePlayer` compacts active inputs into buffer channels. With 8
  inputs, buffer channels 0–1 alias the output channels and 2–7 are temporary
  input buffers. Capture copies the selected source **before** the output
  buffer is cleared/rendered, and the sampler renders only into a 2-channel
  output view so it never processes the temporary input channels.
- **Delta capture mixer init:** ALSA/alsa-restore can leave the analog ADC
  faders attenuated (the workstation state file had them at −18…−34 dB) and the
  capture monitor mixer muted. On Linux, when the active device is the Delta
  1010LT, the app sets `ADC Volume` 0–7 to 127 (0 dB) and unmutes
  `H/W Multi Capture Switch`/`Volume` at unity on startup. Output volume and
  playback routing are not touched.
- If the user disables a required input in **Audio Device Settings**, Record
  reports `Input channel not enabled` instead of recording silence.

## 4. New Rec-tab behaviour

Controls:

- **Source** combo: stereo pairs or individual mono channels
  - Mic: `Mic 1 (XLR 1)`, `Mic 1-2 (stereo)`, `Mic 2 (XLR 2)`
  - RCA: `RCA 3-4 (stereo)`, `RCA 3 (mono)`, `RCA 4 (mono)`, and likewise for 5/6 and 7/8
- **Input meter** (L/R dBFS bars with peak hold and numeric peak readout)
- **Gain** trim slider (−24…+24 dB, 0.5 dB steps, default 0 dB)
- **Monitor** toggle (default **OFF** every launch), **output route** combo,
  and monitor **Vol** slider
- **Record** / **Stop**
- Destination is the **currently selected kit pad** — the pad whose
  SampleCard/Rec tab is displayed (`Pad: N`). There is no separate Target
  selector in normal mode; **Drop Pad** clears the selected pad.
- Shared **Tap tempo / BPM / Lock / Clr** and **Metro / volume** (also used by
  the Seq tab)
- **G-pad transfer mode**: selecting a G pad still swaps Rec-tab controls to
  the Transfer / Drop Pad workflow, and only then do the `-`/`+` buttons pick
  the kit pad to copy into the G pad

### Input meter and gain

- The selected input is monitored continuously (no recording needed) at 30 Hz
  by `InputDbMeter` (`src/InputMeter.h`), showing post-gain L/R bars, a 0 dBFS
  reference line, a peak-hold marker and a numeric dBFS readout. The readout
  turns red above 0 dBFS.
- The gain control is a digital trim applied **before** both the meter and the
  recorded WAV. It can be adjusted live, including while recording.
- Gain is persisted as `recInputGainDb`; the source is persisted as
  `recInputSource`.
- Mono source entries drive both meter bars identically; stereo entries drive
  L and R separately.
- The top-bar device label now shows both input and output channel counts.

### Input monitoring (Rec tab)

- The **Monitor** button is a live on/off switch and always starts **OFF** on
  each launch (not persisted) to prevent accidental feedback. Selecting a
  G-pad (transfer mode) also forces it off because those controls are hidden.
- **Monitor out** routes the selected input (post input **Gain**) to:
  - `Out 1-2 (main)` — sums the monitor signal into the normal pads/seq mix on
    outputs 1-2 (useful for adding a mic to the mix)
  - `Out 3-4`, `Out 5-6`, `Out 7-8` — stereo monitor pairs; pads/seq stay on
    outputs 1-2 untouched
  - `Out 1 (mono)` … `Out 8 (mono)` — a single mono output channel
- For a mono source on a stereo-pair route the signal is duplicated to both
  outputs; a stereo source on a mono route is summed L+R at ×0.5.
- The monitor **Vol** slider controls only the monitor level (0–100%); it does
  not affect the recorded WAV, pad/seq mix, or input meter. Route and volume
  are persisted (`recMonitorRoute`, `recMonitorVolume`).
- Monitoring is independent of recording: it works with or without Record
  armed. It is added to the final output mix only when the Monitor button is on.
- The device is opened with all **8 analog outputs active** so pads/seq/click
  render to **main 1-2** while monitor can use any pair/single output. Outputs
  3-8 stay silent unless monitor is routed there.

Recording flow:

1. **Record** opens `recording-NNN.wav` in the current kit folder (falling back
   to the first loaded sample's folder or the user's Music folder), 24-bit at
   the device sample rate. Mic sources write mono; RCA pairs write stereo.
2. Capture starts immediately — there is no beat wait, pre-roll, quantization
   or overdub.
3. **Stop** closes the writer after an 80 ms drain guard and loads the take
   into the currently selected kit pad (captured when Record was pressed) with
   auto-play. If that pad is occupied, the existing Drop Pad / Delete / Keep /
   Cancel dialog runs before recording; cancelling leaves the Rec tab ready.
   Switching pads while a take is running does not change the destination — the
   take returns to the pad that was selected when Record was pressed.
4. While recording, the waveform view switches to a **live view of the take**:
   post-gain capture peaks are accumulated on the audio thread and drawn growing
   from left to right (stereo L/R or mono), with a time ruler and a `REC` +
   elapsed-time badge. The view shows at least 2 seconds of time so new audio
   grows in from the left instead of stretching over the whole width, then fits
   the full take as it gets longer. This replaces the old pad waveform for the
   duration of the take.
5. The source selector is remembered across restarts and is locked while a
   take is running.

## 5. Removed old Rec behaviour

Removed from the UI, listener API and engine:

- MIDI/pad-hit capture into `recEvents` / `recQuantised`
- Quantized/beat-armed recording and pre-roll handling
- Overdub mode and the disabled Overdub button
- Event quantization and audio cut/splice quantization (`-q.wav`)
- Pattern playback timer and pattern save/load/clear helpers
- Tapping the **master output** into the recording WAV

Pattern data structures (`PatternEvent`, `PadSettings::savedPatterns`, and
their `.jai` XML parse/serialize code) are intentionally **kept** for backwards
compatibility with existing kits; no Rec-tab UI or engine writes to them now.

`Sequencer` Record mode live capture is a separate feature and was not changed.

## 6. Edge cases

- **Panic / reset** cancels an active input capture and discards the partial
  take.
- **Selecting a G pad** cancels an active input capture first because G-pad
  mode replaces the Rec-tab controls with the transfer UI.
- **Starting a second take** while the previous take is still being finalized
  is rejected with `Still saving the previous recording`.
- **Device changes** rebuild the physical-input -> buffer-channel map in
  `prepareToPlay`.

## 7. Files

- `src/InputRecorder.h` — source definitions and channel mapping
- `src/LiveWaveform.h` — lock-free live capture peak bins for the waveform view
- `src/SampleCard.h` — Rec-tab UI (source combo, Record/Stop, selected-pad
  destination, G-pad transfer, shared Metronome/Tap, monitor controls) and the
  live recording waveform rendering
- `src/MainComponent.cpp/.h` — input-channel open/migration, WAV capture,
  finalize-to-pad, removal of old pattern recorder
- `src/ConfigurationManager.h` — `recInputSource`, `recInputGainDb`,
  `recMonitorRoute`, `recMonitorVolume` persistence

## 8. Possible follow-ups (not implemented)

- S/PDIF input as an additional source
- S/PDIF output as a monitor destination
