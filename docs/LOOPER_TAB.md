# Looper tab (single stereo loop track)

Requirement: a Roland RC-505-inspired looper that captures real audio phrases
while the sampler pads are being performed, loops the take automatically, and
calculates the phrase tempo.

## Scope (v1)

- **Single stereo loop track** (one loop; not 5 tracks).
- **Free-form Start/Stop recording**: press **Loop Rec**, perform, press
  **Stop**. The recorded take immediately becomes a loop and auto-plays.
- **Tempo detection** from the recorded loop audio; the detected BPM is shown in
  the Loop tab and updates the active kit / session tempo.
- **Overdub**: layer the selected source onto the current loop while it plays.
  - Press **Overdub** while parked to start playback from the beginning and
    layer input at the playhead; press **Overdub** again (`Stop Ovd`) to stop
    layering and keep the loop playing.
  - Overdub uses the same selectable source as recording (`Rec input`,
    `Sampler mix`, or `Input + Sampler`); sampler mix capture still excludes
    loop playback, click/test tone and monitor.
  - The loop length stays fixed. Overdub layers input into the loop buffer on
    each pass, like a classic loop pedal.
  - Stopping overdub (or pressing **Stop** while overdubbing) saves the layered
    result as the owner bank's **unsaved working/temp loop**. A stored named
    loop that was overdubbed stays untouched; the edited version becomes temp
    and can be Stored under a new name.
- **Selectable source**:
  - `Rec input (Rec tab)` — selected mic/RCA source (post input Gain), same as the Rec tab
  - `Sampler mix` — the sampler's pads + sequencer main mix (post master volume)
  - `Input + Sampler` — both summed (default)
  - **Direct sound-card inputs** — pick a specific input independently of the
    Rec tab: Mic 1, Mic 1-2 (stereo), Mic 2, RCA 3-4 (stereo), RCA 3, RCA 4,
    RCA 5-6, RCA 5, RCA 6, RCA 7-8, RCA 7, RCA 8. These use the same post-Gain
    level as the Rec tab and capture that source only (use `Rec input (Rec tab)`
    / `Input + Sampler` if you want the mix with the sampler).
  - A live stereo input dBFS meter in the Loop tab shows the selected Looper
    input source (post input Gain), matching the Rec-tab meter.
  - **Input monitoring**: the Loop tab has the same shared **Monitor** toggle,
    output-route selector and monitor volume as the Rec tab (state synced
    across both tabs, OFF at launch). When the Loop tab is active, monitoring
    routes the **Looper-selected input source** (direct Mic/RCA or the Rec-tab
    selected input when source is Rec input / Input + Sampler; Sampler mix
    falls back to the Rec-tab input) so you hear what the Loop Rec/Overdub is
    capturing. Monitoring never records into the loop.
  - Sampler mix is captured after pads/sequencer but **before** the metronome
    click, test tone, loop playback and input monitor, so none of those leak
    into a loop and a loop never records itself.
  - Monitor routing/volume in the Rec tab is unchanged and applies to the live
    input while it is enabled.
- **Per-bank workspace + named library**:
  - Each bank keeps one **working/temp loop** (auto-saved on Stop to a 24-bit
    stereo WAV in `loops/` next to the bank kit file). It survives restarts /
    power cycles and is restored **parked** (loaded, not auto-playing) on launch.
  - **Store...** explicitly saves the current temp loop into a bank's named loop
    list with a user-entered name. The Store dialog defaults to the bank where
    Loop Rec started and lets you pick any of the 16 banks.
  - Named loops are listed per bank in the Loop tab and persist with the bank's
    `.jai` kit (`<Looper>` metadata + WAV path); save the session/bank kit to
    keep references to every bank's kit file.
  - **Cross-bank playback**: a playing/recording loop keeps playing while you
    switch banks. Bank switching only swaps pads/loop lists; the target bank's
    active loop is loaded (parked) only after the current loop is stopped, or
    immediately if the Looper was already stopped.
  - The active loop for a bank is its temp loop if `activeKind=1`, otherwise its
    selected named loop if `activeKind=2`. Loading a loop while stopped recalls
    its stored BPM; a loop playing across banks does not change tempo mid-play.

## UI

The **Loop** tab sits next to **Seq** in the SampleCard tab bar. The waveform
view is hidden while the Loop tab is active so the panel gets the full tab area.

Controls:

- **Loop Rec** — toggle. First press starts a new recording (replaces any
  existing loop); second press stops the take and immediately starts auto-loop
  playback. While playing, pressing Loop Rec starts a new take.
- **Stop** / **Stop Rec** — while recording: finalise the take and start looping
  immediately (same as pressing Loop Rec again). While playing: stop playback
  (loop stays in memory).
- **Play** — start the existing loop from the beginning.
- **Overdub** / **Stop Ovd** — toggle layering input onto the current loop while
  it plays. Enabled only when a loop is loaded and not recording. While
  overdubbing, Load/Store/Delete and new Loop Rec are disabled; press `Stop Ovd`
  to finish and keep looping, or **Stop** to finish and stop playback.
- **Undo** — removes the last recorded overdub phrase by restoring the loop
  snapshot taken before that overdub. Works while the loop is stopped or
  playing (replacement is applied seamlessly at the next audio block, keeping
  the playhead). Each completed overdub adds one Undo step (bounded to 16
  phrases / ~128 MB); Undo is disabled during recording/overdub and when no
  overdub history exists. Undo updates the owner bank's working temp WAV and
  leaves any stored named loop untouched. History is in-memory only: starting a
  new Loop Rec, loading another loop/bank, Clear or Delete clears it. There is
  no Redo.
- **Clear** — unload the live loop; if it is an unsaved temp loop, discard its
  metadata/file too (named loops are only removed with Delete). Also cancels
  recording/overdub without saving.
- **Store...** — save the current unsaved temp loop into a named bank loop.
  Opens a dialog for the name and destination bank (defaults to the recording
  bank).
- **Bank loops list** — shows the active bank's unsaved working loop (if any)
  plus all named loops with duration/BPM; the active loop is marked `>`. Select
  a row to make it the bank's active loop (loads it parked when stopped, or
  after the current loop stops when playing). The list scrolls with a
  finger-friendly 24 px vertical scrollbar when the stored loops exceed the
  visible area; mouse-wheel and drag-to-scroll are enabled.
- **Delete** — remove the selected named loop from the active bank (with
  confirmation) and delete its WAV file.
- **Loop Vol** — loop playback level (0–100%); does not affect the recorded
  signal, pads, or input Gain.
- **Monitor / output / Vol** — shared input-monitor controls matching the Rec
  tab. Route to Out 1-2 (main) or another hardware output; volume is independent
  of the captured signal. OFF at launch to prevent feedback.
- **Metro / metronome volume** — the same shared standalone metronome controls
  as the Rec and Seq tabs (toggle, volume 0–100%, synced across all three tabs;
  the metronome is never captured into a loop). While a loop is playing, the
  click phase is locked to the loop playhead and its tempo follows the loop BPM
  (when known), whether the metronome was already on before Play or switched on
  mid-loop. Starting the loop while the click is off, then enabling the click,
  joins on the next loop beat (or immediately if already on a beat). The loop
  downbeat is clicked again on each loop wrap.
- **Progress bar** — record progress while capturing, loop position while
  playing.
- **BPM** — `--`, `analyzing...`, or the detected tempo.
- **Source** — `Rec input (Rec tab)`, `Sampler mix`, `Input + Sampler`, or a
  specific sound-card input (Mic/RCA); persisted as `looperSourceMode` (default
  `Input + Sampler`). Direct inputs use `100 + JaibaInput source id` encoding.
- **Input meter** — compact stereo L/R dBFS meter for the Looper's selected
  input source, updated live from the audio thread.
- **Capture** — what the next take will record (rec source name, direct input
  name, sampler mix, or both).

## Audio engine (`src/LooperEngine.h`)

- The audio callback calls `process(mainMix, postGainL, postGainR, n)` once per
  block.
- State machine runs on the audio thread:
  - message thread requests `Recording`, `Playing`, or `Idle` through an atomic;
  - the audio thread owns `writePos`, `playPos`, and `loopLength`;
  - recorded samples are written to a pre-allocated stereo buffer (max 120 s at
    the device sample rate);
  - on Stop the audio thread sets `loopLength = writePos`, resets `playPos`, and
    switches straight to `Playing` on the next block (no gap beyond one buffer);
  - loop playback is added to the main 1-2 pad/sequencer bus, with the Loop Vol
    gain applied.
- When the 120 s buffer fills, recording auto-finalises and begins looping.
- UI reads only atomically published state/lengths; the loop buffer is only
  copied for tempo analysis after recording stops.
- Recording input is selected by `looperSourceMode`:
  - `Rec input` uses the same post-gain selected source as the Rec tab;
  - `Sampler mix` uses a pre-loop copy of pads + sequencer;
  - `Input + Sampler` sums both before writing;
  - Direct input modes (`100 + source id`) read that specific sound-card
    source/channels into `looperInputScratch` and publish its post-gain peaks to
    the Looper input meter.  The Rec-tab meter remains independent.
- Loop **Vol** is persisted as `looperVolume`.
- **Overdub** runs on the audio thread while `Playing`: each block adds the
  incoming source samples into the loop buffer at the current playhead (and
  plays the updated sample immediately). Loop length/playhead are unchanged;
  the published overdub flag lets the message thread wait until layering has
  actually stopped before snapshotting/saving the updated temp loop.

## Persistence notes

- Metadata lives in the bank kit `.jai` under `<Looper activeKind="..."
  selectedLoop="...">`:
  - `<Temp ...>` — unsaved working loop
  - `<Loop ...>` entries — named loops
  - each entry stores name, absolute WAV path, samples, sample rate, BPM and
    source mode.
- Audio files: 24-bit stereo WAVs under `loops/` next to the bank kit file.
- Syncing:
  - Stop → temp WAV + metadata written immediately (survives a power cycle).
  - Overdub → when layering stops, the updated loop is written over the owner
    bank's temp WAV + metadata; any stored named source loop is left as-is.
    The pre-overdub snapshot is kept in the in-memory Undo stack (not persisted).
  - Store → new named WAV + metadata written immediately; temp is removed from
    the source bank.
  - Delete → WAV removed, metadata updated immediately.
  - Bank switch while stopped → target bank's active loop loaded from disk
    parked.
  - Bank switch while playing/recording → loop keeps running; Stop later loads
    the target bank's active loop.
- A bank with no kit path gets an auto-named `kit-NNN.jai` when a loop is first
  saved.

## Tempo estimation (`src/LoopTempoEstimator.h`)

Runs on a background job after Stop using a mono snapshot of the finished loop:

1. Build a 5 ms-hop (200 Hz) frame RMS envelope.
2. Reject silence/very quiet loops, very steady tones/pads, and material with
   no onset content.
3. Build a log-energy onset strength signal (positive frame-to-frame changes).
4. Autocorrelate onset strength over lags for 40–240 BPM, preferring the
   musical 70–180 BPM range and a distinct faster peak when its confidence is
   within 92% of the strongest peak (avoids reporting 60 instead of 180 BPM).
5. Parabolically refine the winning lag.

The estimator returns 0 when confidence is too low; the Loop tab then shows
`BPM: --` and leaves the sampler tempo unchanged.

After estimation, `LoopTempo::snapBpmToLoopLength()` snaps the BPM to the
nearest whole number of beats over the actual loop duration (when the
correction is ≤ 10%). Free-form loop lengths are often not an exact whole-beat
multiple of the raw autocorrelation result; without snapping the click grid
drifts against the audio and the final beat flams into the loop-wrap downbeat.
Example: a 3.682 s loop estimated at 132.06 BPM is 8.10 beats; it snaps to
8 beats = 130.36 BPM, so the grid fits the loop exactly. The snapped value is
stored with the loop and re-applied/corrected when a stored loop is loaded.

When a BPM is detected, `MainComponent::applyLooperTempo()`:

- sets the active pattern/clock tempo (`seqPattern.bpm`, `recBpmAtomic`),
- updates the active bank's named session tempo source if it uses one,
- republishes the sequencer pattern and refreshes the Seq/Rec tempo displays.

## Files

- `src/LooperEngine.h` — audio-thread loop capture/playback state machine and
  max-120s stereo loop buffer.
- `src/LoopTempoEstimator.h` — BPM estimator.
- `src/LooperControlPanel.h` — Loop-tab controls, status, progress bar, loop
  library list/Store/Delete.
- `src/LooperLibrary.h` — per-bank temp/named loop metadata + XML.
- `src/LooperStorage.h` — 24-bit stereo WAV read/write helpers.
- `src/SampleCard.h` — Loop tab integration and status forwarding.
- `src/GjmManager.h` — bank kit `<Looper>` persistence (parse/save).
- `src/MainComponent.cpp/.h` — Looper timer, transport callbacks, input/pad-bus
  integration, background tempo analysis, active-tempo update, temp/named loop
  storage, cross-bank load rules.
- root `CMakeLists.txt` — new headers added to the target sources.

## Follow-ups (not implemented)

- Multiple loop tracks
- Redo (Undo history is deliberately undo-only; undone phrases are discarded)
- Persisting Undo history across restarts/bank switches
- Fixed-bar/tempo-synced loop length alongside free-form
- Renaming / reordering named loops
- Loop waveform view (progress bar only in v1)
- S/PDIF input as a loop source
- Relocating loop WAVs when a bank kit is moved/copied between folders or
  machines (paths are currently absolute, like pad sample paths)
