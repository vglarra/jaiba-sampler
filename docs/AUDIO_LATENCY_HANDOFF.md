# Jaiba Sampler — Audio Latency & Host Handoff

**Date:** 2026-12-26  
**Host:** `jaiba-sampler` — Ubuntu 24.04.5, Intel i7-3770K, M-Audio Delta 1010LT
**Purpose:** hand the current host audio state and measurements to the sampler
project so code-level latency decisions can be reviewed and implemented.

Related docs:

- Host runbook: `/home/jaiba/Documents/Linux-fixes/AUDIO_REBUILD_RUNBOOK.md`
- Sampler code analysis: [`ANALYSIS.md`](ANALYSIS.md) — dated 2026-06-14; re-check
  against current source, some items may already be fixed
- Parent project docs: `Docs/AUDIO_WORKSTATION.md`,
  `Docs/AUDIO_MIGRATION_REPORT.md`, `Docs/JAIBA_SAMPLER_ROADMAP.md`

---

## TL;DR

- The host now routes the sampler **directly to ALSA**, not through PulseAudio:
  `~/.asoundrc` defines a custom `pcm.delta` with hint **`Delta 1010LT direct`**
  → `hw:CARD=M1010LT,DEV=0` at 48 kHz.
- Current sampler settings: ALSA **`Delta 1010LT direct`**, **48000 Hz**,
  **96 samples** (2.0 ms period). `128` is the validated baseline; `64` has not
  been tested with the Release build yet.
- Live stream while playing: Delta card 4, `S32_LE`, 10 channels,
  **period 96**, **buffer 384 = 4 periods** (8 ms), and only `JaibaSampler`
  holds the PCM. PulseAudio is suspended.
- Host scheduler: `7.0.0-38-generic` with `threadirqs preempt=full`;
  `irq/18-snd_ice1712` is `SCHED_FIFO/80`; realtime limits are active.
- The sampler process observed during the measurement was the **Debug** build,
  not Release. `~/JaibaSampler/run-sampler.sh` points to the Release build.
- All sampler threads observed were `SCHED_OTHER` / nice 0. The audio callback
  thread is **not** real-time.
- On startup the app briefly opens the default device at `44100/512` before
  restoring the saved `48000/96` state.

---

## Current host audio state (verified after reboot)

| Item | Value |
|---|---|
| Kernel | `7.0.0-38-generic`, `threadirqs preempt=full` active |
| GRUB | name-based `GRUB_DEFAULT=saved`, pinned to `7.0.0-38-generic` |
| Fallback kernel | `6.8.0-155-lowlatency` installed (not booted) |
| Delta driver | in-tree `snd_ice1712`; ALSA card id `M1010LT` |
| Card index | currently **4** — floats, never hardcode it |
| Sampler PCM | `pcm.delta` → `hw:CARD=M1010LT,DEV=0`, 48 kHz, hint `Delta 1010LT direct` |
| IRQ | `irq/18-snd_ice1712` **SCHED_FIFO/80** via `set-delta-irq-priority.service` |
| Realtime limits | `@audio`: rtprio 95, memlock unlimited, RLIMIT_NICE 39 (allows nice −19) |
| CPU / VM | governor `performance`; `vm.swappiness=10` |
| Desktop audio | PulseAudio 16.1 active; PipeWire masked |
| Sampler launcher | `~/JaibaSampler/run-sampler.sh` → `pasuspender -- <Release binary>` |
| Browser/desktop audio | returns when the sampler exits; not simultaneous with the sampler |
| Host verification | `/home/jaiba/Documents/Linux-fixes/verify-audio.sh` → 27/27 |

`~/.asoundrc` contains:

```conf
pcm.delta {
    type plug
    slave {
        pcm "hw:CARD=M1010LT,DEV=0"
        rate 48000
    }
    hint {
        show on
        description "Delta 1010LT direct"
    }
}

ctl.!default {
    type hw
    card M1010LT
}
```

> Why a custom `pcm.delta` instead of `pcm.!default`? PulseAudio’s ALSA hook
> (`/usr/share/alsa/alsa.conf.d/pulse.conf`) overrides `pcm.!default` with the
> PulseAudio plugin while PulseAudio is running. The sampler therefore selects
> the explicit `delta` PCM by its hint description, **`Delta 1010LT direct`**.

The sampler launcher suspends PulseAudio only for the lifetime of the sampler
(`pasuspender`), so Chrome/desktop audio resumes when the sampler exits.

---

## Live measurements

### Sampler audio stream while playing

```text
/proc/asound/card4/pcm0p/sub0/hw_params
access: MMAP_INTERLEAVED
format: S32_LE
channels: 10
rate: 48000
period_size: 96
buffer_size: 384        # 4 periods
```

Holders:

```text
/dev/snd/pcmC4D0p:  JaibaSampler   # direct, exclusive
/dev/snd/controlC4: pulseaudio     # control only; PCM is suspended
```

Console:

```text
[LATENCY-REPORT] Buffer: 96 samples = 2.00 ms  SR: 48000 Hz  Driver: ALSA
[AUDIO] Device state restored — output: Delta 1010LT direct  input:   buf: 96  SR: 48000
```

> Note: the app’s `[LATENCY-REPORT]` prints the **period size** (96 = 2.0 ms),
> while the ALSA hardware buffer is 4 periods (384 = 8 ms). The sampler project
> should decide whether to report both, and whether fewer periods are desirable.

### Scheduler health

`cyclictest -m -p80 -i 200 -h 400 -l 100000` after reboot:

```text
Avg Latencies: 00008 us
Max Latencies: 00474 us
Histogram Overflows: 00020   (over 400 us)
```

For comparison, the old validated i5-3570 machine on `6.8` low-latency with
PulseAudio masked reported avg 2 µs / max 265 µs. Test length and desktop load
may differ; compare with the same test.

Block budgets:

| Buffer | Period budget | 474 µs spike share |
|---|---|---|
| 128 samples | 2667 µs | ~18% |
| 96 samples | 2000 µs | ~24% |
| 64 samples | 1333 µs | ~36% |

### Current process observations

- Running binary at measurement:
  `/home/jaiba/Documents/SW/JaibaDrumProjects/jaiba-sampler/build/JaibaSampler_artefacts/Debug/JaibaSampler`
  — **Debug**.
- Release binary:
  `/home/jaiba/Documents/SW/JaibaDrumProjects/jaiba-sampler/build-release/JaibaSampler_artefacts/Release/JaibaSampler`
  — what `run-sampler.sh` now launches.
- Threads: all `TS` (`SCHED_OTHER`), nice 0; including the ALSA audio callback.
  The only RT thread in the audio path is the Delta IRQ at `SCHED_FIFO/80`.
- Startup log sequence:
  ```text
  [AUDIO] prepareToPlay called  SR=44100  blockSize=512
  [LATENCY-REPORT] Buffer: 512 samples = 11.61 ms  SR: 44100 Hz  Driver: ALSA
  [AUDIO] prepareToPlay called  SR=48000  blockSize=96
  [LATENCY-REPORT] Buffer: 96 samples = 2.00 ms  SR: 48000 Hz  Driver: ALSA
  [AUDIO] Device state restored — output: Delta 1010LT direct ...
  ```
  The initial 44100/512 open comes from `setAudioChannels(0, 2)` in
  `src/MainComponent.cpp` (~line 792) before `loadAudioSettings()` (~line 796).

---

## What is already good — do not break

- Sampler uses **direct ALSA** to the Delta; it must stay off PulseAudio.
- Card addressing is **name-based**: `CARD=M1010LT` / `Delta 1010LT direct`.
  Never hardcode card index (`4` today, but it floats).
- `midiDevice` is left empty; the app auto-detects the three Jaiba USB-MIDI
  devices (`Jaiba Right`, `Jaiba Left`, `Jaiba Knobs`). Do not change that to a
  single fixed device.
- MIDI is sample-timestamped into the audio block; the measured MIDI→audio
  readout already exists.
- Host IRQ is `SCHED_FIFO/80`; kernel has `threadirqs preempt=full`.
- PulseAudio is suspended only while the sampler runs; Chrome/desktop audio
  returns afterward. Do not expect simultaneous sampler + browser audio.

---

## Decisions requested from the sampler project

### 1. Release build is what gets tested/launched (priority: high)

The measured process was Debug. Release is already built and the launcher
points to it. Decide how to make Release the normal path:

- add a desktop launcher or documented launcher command;
- make the README’s Linux launch instructions explicit;
- never benchmark latency with the Debug binary.

### 2. Real-time priority for the audio callback thread (priority: high)

Current state: every sampler thread is `SCHED_OTHER`, nice 0. The host already
allows `@audio` rtprio 95 / memlock unlimited / nice −19.

Decide whether to set **only the audio callback thread** to `SCHED_FIFO`
(for example priority 70–80). Do **not** make FFT workers, UI or background
threads real-time. Verify with:

```bash
ps -L -o tid,cls,rtprio,ni,comm -p "$(pgrep -x JaibaSampler)"
```

and measure the app’s MIDI→audio latency + xrun behavior before/after. The
JUCE ALSA thread is named from `SystemStats::getJUCEVersion() + ": ALSA"`
(`lib/JUCE/modules/juce_audio_devices/native/juce_ALSA_linux.cpp`).

### 3. Buffer size / period policy (priority: high)

- `96` samples at 48 kHz works for live playing: 2.0 ms period.
- `128` is the validated baseline: 2.667 ms period.
- `64` has not been tested with the Release build yet.
- The ALSA hardware buffer currently uses **4 periods** (384 frames = 8 ms at
  period 96). Investigate whether JUCE can request 2 periods for lower total
  buffering, and whether that is stable.
- `96` is not in the app’s Buffer Size menu (64/128/256/512). Decide whether to
  add it as a selectable preset and/or add a “Low-Latency” preset that sets the
  device (`Delta 1010LT direct`), rate 48000 and the chosen buffer.

### 4. Remove the startup default-device open (priority: medium)

`setAudioChannels(0, 2)` runs before `loadAudioSettings()`, so the app briefly
opens the ALSA default at 44100/512 before restoring the saved Delta-direct
device. Load the saved device state before opening audio, or open the saved
device directly. This avoids an unnecessary default/PulseAudio open at startup.

### 5. Re-check `ANALYSIS.md` real-time issues against current source (priority: medium)

`docs/ANALYSIS.md` is dated 2026-06-14 and some items may already be fixed.
Re-check, in this order:

- `PadAudioEngine::renderNextBlock` still lazy-grows `ownBuffer` with
  `setSize` inside the callback (`src/PadAudioEngine.h`, around line 190);
  `prepareToPlay` should pre-size it so no allocation can happen on the audio
  thread.
- `shiftedMidi` is now a member and `ensureSize(1024)` is called in
  `prepareToPlay` (`src/PadAudioEngine.h` around lines 155, 202–209) — this
  item from the old analysis may already be fixed; confirm.
- EQ double-buffer `front` index race (`EqCoeffDoubleBuffer`) — formally a
  data race.
- Background pre-warm `callAsync` tails resurrecting stale audio after a bank
  switch.
- Message-thread decode freezes / global-pad MIDI injection / other items in
  `ANALYSIS.md` §5.

Prioritize anything that can cause an audio-thread allocation or block at
96/64 samples.

### 6. Latency reporting (priority: medium)

The app’s `[LATENCY-REPORT]` prints period size, not total hardware buffer.
Decide whether to report:

- period size and sample rate (already),
- ALSA buffer/period count and total buffer ms,
- measured MIDI→audio latency (`lastMidiLatencyUs`, already tracked).

This makes before/after measurements unambiguous.

### 7. Host kernel decision (host-side, not sampler code)

Current: `7.0.0-38-generic` + `threadirqs preempt=full`.
Installed fallback: `6.8.0-155-lowlatency` (a dedicated `CONFIG_PREEMPT=y`
image). The old validated i5 machine ran 6.8 low-latency. Host owner can do a
controlled A/B; the sampler project can use the measured result but should not
change host GRUB/kernel from the sampler repo.

---

## What not to do

- Do not set the sampler output device to
  `Playback/recording through the PulseAudio sound server`.
- Do not route the sampler through PulseAudio/PipeWire.
- Do not hardcode `hw:0`, `card 4`, or any card index.
- Do not set `midiDevice` to a single fixed device; leave it empty for the
  three Jaiba auto-detected controllers.
- Do not benchmark or judge latency with the Debug build.
- Do not expect Chrome/desktop audio and the sampler to play simultaneously;
  PulseAudio is suspended while the sampler runs.

---

## Validation commands

```bash
# Host state
uname -r
cat /proc/cmdline | grep -oE 'threadirqs|preempt=full'
ps -eLo pid,cls,rtprio,comm | grep snd_ice1712        # expect FF 80
systemctl is-active set-delta-irq-priority.service
cd /home/jaiba/Documents/Linux-fixes && ./verify-audio.sh

# Sampler devices / live stream
cat /proc/asound/cards
grep -E 'pcm.delta|CARD=M1010LT|Delta 1010LT direct' ~/.asoundrc
grep -E 'audioOutputDeviceName|audioDeviceRate|audioDeviceBufferSize' ~/JaibaSampler/JaibaSampler.settings
cat /proc/asound/card*/pcm*/sub0/hw_params
fuser -v /dev/snd/*

# Sampler threads / priorities
ps -L -o tid,cls,rtprio,ni,comm -p "$(pgrep -x JaibaSampler)"

# Scheduler jitter
cyclictest -m -p80 -i 200 -h 400 -l 100000
```

Expected sampler log on launch:

```text
[AUDIO] Device state restored — output: Delta 1010LT direct  input:   buf: 96  SR: 48000
[LATENCY-REPORT] Buffer: 96 samples = 2.00 ms  SR: 48000 Hz  Driver: ALSA
```

---

## Ready-to-paste prompt for the sampler-project agent

```text
Read docs/AUDIO_LATENCY_HANDOFF.md and docs/ANALYSIS.md in the Jaiba Sampler repo.

Review the sampler audio path against the current host state described in the
handoff, then propose and implement low-latency improvements in this order:

1. Make sure the Release build is what gets launched/tested; add a desktop
   launcher or explicit launch instructions. Do not benchmark the Debug build.
2. Evaluate setting ONLY the audio callback thread to SCHED_FIFO (host allows
   rtprio 95); keep FFT/UI/background threads non-RT. Measure before/after.
3. Evaluate buffer/period policy: 96 samples (2.0 ms period) currently works;
   128 is the validated baseline; try 64 with Release. Check why ALSA uses
   4 periods (buffer 384 at period 96) and whether 2 periods is stable. Add a
   Low-Latency preset if appropriate.
4. Remove the startup 44100/512 default-device open before loadAudioSettings;
   load saved settings before opening audio or open the saved device directly.
5. Re-check the real-time issues in docs/ANALYSIS.md against current source
   (audio-thread allocation in PadAudioEngine::renderNextBlock, EQ front-index
   race, background pre-warm stale audio, etc.) and fix anything that can cause
   dropouts at 96/64 samples.
6. Improve latency reporting: period size vs total hardware buffer, plus the
   measured MIDI→audio latency.

For each change: measure before/after using the app's MIDI→audio latency
readout, and report the device, sample rate, buffer size, period count, xruns
and CPU behavior. Do not route the sampler through PulseAudio or hardcode ALSA
card indices.
```
