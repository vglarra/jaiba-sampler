# Sequence Slots + Perform + Song — Plan

Status: **design agreed, not started**.
Replaces the per-bank sequencer with **session-global sequence slots** (Koala-style),
plus a perform launcher, a song mode, and a set of borrowed Koala features.

---

## 1. Goal

A bank no longer carries its groove. The **session** carries up to 16 **sequence
slots**, each a full `SeqPattern` instance (16 tracks, steps, blocks). Banks only
carry the live percussion pads. You build a groove in a slot, trigger slots live
(**Perform**), or chain slots into a **Song**.

---

## 2. Locked decisions

| # | Decision | Value |
|---|---|---|
| D1 | Slot count | **16**, shown as a **4×4** launcher grid |
| D2 | Scope | Slots are **session-global** (survive bank switches), persisted in `.gjm` |
| D3 | Slot contents | Each slot = a full `SeqPattern` (self-contained track sounds, snapshotted from pads) |
| D4 | Bank switch | Swaps **pads only**; the sequencer/slots stay put |
| D5 | Loop pads | **Remove** G1–G5 global loop pads; the launcher replaces them |
| D6 | Looper | A **per-bank looper** is added later in the Rec tab (not now) |
| D7 | Perform | Trigger slots live; **one slot active at a time** (trigger switches the groove) |
| D8 | Song | A song is an **ordered group of slots** (slot + loop count), played sequentially |
| D9 | Trigger timing | User setting: **immediate** or **next bar** |
| D10 | Source bank | Each slot stores a **source-bank tag** (label + optional jump-to-bank) |

---

## 3. Data model (Phase A)

```cpp
// Session level (GjmManager), persisted in the .gjm as <Slots>.
struct SequenceSlot
{
    SeqPattern  pattern;       // a full sequencer instance (16 tracks)
    int         sourceBank = -1;   // bank it was created from (label only)
    juce::String name;             // optional user label
};

std::array<SequenceSlot, 16> sequenceSlots;
int activeSlot = 0;              // which slot the Seq tab edits / plays
```

- Track sounds stay **self-contained**: each track stores its sample path + settings
  and a shared reference to the decoded buffer, so a slot keeps its groove+sounds
  regardless of later bank switches.
- Migration: the existing per-bank `.jai <Sequencer>` is imported into slot 1 once,
  then the per-bank sequencer is removed from bank switch.

---

## 4. Phases

### Phase A — Session slots: data + persistence + editor
- Add `sequenceSlots[16]` + `activeSlot` to the session model.
- Persist/load `<Slots>` in the `.gjm`.
- Point the Seq tab at `slots[activeSlot]` (step view + block view).
- Bank switch stops swapping the sequencer.
- Source-bank tag + jump-to-bank.
- Migrate the old `.jai` sequencer into slot 1.

**Acceptance:** record a slot from any bank; switch banks; the slot keeps its
groove/sounds while the pads become the new bank's percussion.

### Phase B — Launcher + Perform
- Replace the global loop column with a **4×4 slot grid**.
- Tap a slot = select for editing; while playing = trigger it.
- Slot states: empty / has-content / active / playing.
- Immediate vs next-bar trigger toggle.
- Layered ("Lay") vs single ("Sin") toggle: layered merges the playing slots' hits
  (sounds come from the active slot).

**Deferred:** true per-slot × per-track voice pools, so layered slots can use
*different* sounds on the *same* track number. Not needed while slots share the
current bank's pad sounds.

**Acceptance:** trigger slots live with no hiccup; groove switches on the chosen
timing while pads keep playing percussion on top.

### Phase C — Song mode
- A song = ordered list of `(slot, loops)`.
- Play the song sequentially; loop each slot its count; the song loops as a whole.

**Acceptance:** chain slot 1 ×4 → slot 2 ×2 → slot 3 ×1 and have it play through.

### Phase D — Koala quick wins
- **Choke groups** (pad setting 0–16; a hit cuts others in the group, live + sequenced).
- **Swing / shuffle** (16th-note swing %).
- **Count-in** (1–2 bars before recording into a slot).
- **Slot duplicate** (copy a slot for variations).

### Phase E — Koala bigger features
- **Sample slicing** (auto-slice a loop across pads).
- **Per-pad FX** (reverb / delay; extends the existing per-pad EQ).
- **Undo**.
- **Chromatic keyboard view**.

---

## 5. Engine impact

`SequencerEngine` already plays one published `SeqPattern` through 16 resident track
engines, so:

- **Perform** = publish `slots[activeSlot]` and restart on the chosen boundary.
- **Song** = the engine walks the song's slot list instead of looping one pattern.
- No engine rewrite — mainly new session plumbing and a launcher/song UI.

---

## 6. Suggested build order

1. **Phase A** — slots data + persistence + editor + migration.
2. **Phase B** — launcher + perform + timing toggle.
3. **Phase C** — song mode.
4. **Phase D** — choke groups → swing → count-in → slot duplicate.
5. **Phase E** — slicing → per-pad FX → undo → keyboard.
