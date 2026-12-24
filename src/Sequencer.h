#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

#include "PadSettings.h"

//==============================================================================
// SeqSnap — step resolution (the grid's subdivision / snap density).  The enum
// values are persisted, so new entries are APPENDED after Free to keep existing
// kits' `snap` integers meaning the same thing.  The UI display order is given
// by seqSnapOrder() below (finer subdivisions listed before "Free").
//==============================================================================
enum class SeqSnap
{
    Quarter = 0,        // 1/4
    Eighth,             // 1/8
    EighthT,            // 1/8T
    Sixteenth,          // 1/16
    SixteenthT,         // 1/16T
    ThirtySecond,       // 1/32
    ThirtySecondT,      // 1/32T
    SixtyFourth,        // 1/64
    Free,               // no snap
    SixtyFourthT,       // 1/64T
    HundredTwentyEighth,// 1/128
    TwoHundredFiftySixth// 1/256
};

/** Steps per beat for a snap (0 = Free / no quantise). */
inline int seqSnapStepsPerBeat (SeqSnap s)
{
    switch (s)
    {
        case SeqSnap::Quarter:       return 1;
        case SeqSnap::Eighth:        return 2;
        case SeqSnap::EighthT:       return 3;
        case SeqSnap::Sixteenth:     return 4;
        case SeqSnap::SixteenthT:    return 6;
        case SeqSnap::ThirtySecond:  return 8;
        case SeqSnap::ThirtySecondT: return 12;
        case SeqSnap::SixtyFourth:   return 16;
        case SeqSnap::Free:          return 0;
        case SeqSnap::SixtyFourthT:          return 24;
        case SeqSnap::HundredTwentyEighth:   return 32;
        case SeqSnap::TwoHundredFiftySixth:  return 64;
    }
    return 4;
}

/** Steps per beat used to DRAW the grid.  Free mode still needs columns, so it
    falls back to 1/16 spacing — its hits are simply never snapped. */
inline int seqGridStepsPerBeat (SeqSnap s)
{
    const int n = seqSnapStepsPerBeat (s);
    return n > 0 ? n : 4;
}

inline juce::String seqSnapName (SeqSnap s)
{
    switch (s)
    {
        case SeqSnap::Quarter:       return "1/4";
        case SeqSnap::Eighth:        return "1/8";
        case SeqSnap::EighthT:       return "1/8T";
        case SeqSnap::Sixteenth:     return "1/16";
        case SeqSnap::SixteenthT:    return "1/16T";
        case SeqSnap::ThirtySecond:  return "1/32";
        case SeqSnap::ThirtySecondT: return "1/32T";
        case SeqSnap::SixtyFourth:   return "1/64";
        case SeqSnap::Free:          return "Free";
        case SeqSnap::SixtyFourthT:          return "1/64T";
        case SeqSnap::HundredTwentyEighth:   return "1/128";
        case SeqSnap::TwoHundredFiftySixth:  return "1/256";
    }
    return "1/16";
}

/** Snap choices in UI display order: coarse → fine, then "Free" (no snap). */
inline const std::array<SeqSnap, 12>& seqSnapOrder()
{
    static const std::array<SeqSnap, 12> order {
        SeqSnap::Quarter, SeqSnap::Eighth, SeqSnap::EighthT, SeqSnap::Sixteenth,
        SeqSnap::SixteenthT, SeqSnap::ThirtySecond, SeqSnap::ThirtySecondT, SeqSnap::SixtyFourth,
        SeqSnap::SixtyFourthT, SeqSnap::HundredTwentyEighth, SeqSnap::TwoHundredFiftySixth,
        SeqSnap::Free
    };
    return order;
}

//==============================================================================
// Tempo-source constants, shared by the session model (GjmManager) and the UI.
// A session owns a list of named tempos ("songs"); each bank points at one.
namespace TempoSourceDefaults
{
    constexpr int kDefaultIndex = 0;    // every bank starts here
    constexpr int kKitTempo     = -1;   // bank uses its own SeqPattern::bpm
}

//==============================================================================
// Grid modes (D5 / section 3.5).
//
//   Live     plays; pads play live but the pattern is read-only
//   Record   capture incoming hits into the matching track (Phase 3c)
//   Arrange  full mouse editing; the pattern can be reshaped freely
//
// Lock is orthogonal: it forces read-only regardless of mode, so an approved
// take cannot be disturbed during a performance.
enum class SeqMode { Live = 0, Record = 1, Arrange = 2 };

inline const char* seqModeName (SeqMode m)
{
    switch (m)
    {
        case SeqMode::Record:  return "Record";
        case SeqMode::Arrange: return "Arrange";
        case SeqMode::Live:
        default:               return "Live";
    }
}

//==============================================================================
// Hit velocities.
namespace SequencerVelocity
{
    constexpr float kMin     = 0.05f;   // below this a hit is effectively silent
    constexpr float kDefault = 0.8f;    // what a new hit gets, and what a reset restores

    /** Velocity after dragging `dyPixels` up from `startVel`.
        `fullRangePx` of travel spans the whole range; shift = quarter rate. */
    inline float fromDrag (float startVel, int dyPixels, bool fine, int fullRangePx = 150)
    {
        const float span = (float) juce::jmax (1, fullRangePx);
        const float rate = fine ? 0.25f : 1.0f;

        return juce::jlimit (kMin, 1.0f, startVel + ((float) dyPixels / span) * rate);
    }
}

//==============================================================================
// Grid layout helpers.
namespace SequencerLayout
{
    /** Row height that fits `tracks` rows into `availH`.  Rows fill the space, so
        there is no upper bound; `minRowH` only applies when the window is too
        short, in which case the grid scrolls instead of squashing. */
    inline int rowHeightFor (int availH, int tracks, int minRowH)
    {
        return juce::jmax (minRowH, availH / juce::jmax (1, tracks));
    }

    /** Height to reserve for a horizontal scrollbar: only needed when the content
        is wider than the viewport. */
    inline int scrollbarReserve (int contentW, int viewW, int barThickness)
    {
        return contentW > viewW ? juce::jmax (0, barThickness) : 0;
    }
}

//==============================================================================
// Tempo field interaction: drag to set, double-click to reset.
namespace SequencerTempo
{
    constexpr double kResetBpm = 120.0;
    constexpr double kMinBpm   = 20.0;
    constexpr double kMaxBpm   = 300.0;

    /** BPM after dragging `dyPixels` up from `startBpm` (positive dy = faster).
        `fine` (shift) quarters the rate for precision work. */
    inline double bpmFromDrag (double startBpm, int dyPixels, bool fine)
    {
        const double step = fine ? 0.25 : 1.0;
        return juce::jlimit (kMinBpm, kMaxBpm, startBpm + (double) dyPixels * step);
    }
}

//==============================================================================
// Metronome accent grouping, driven by the time signature.
namespace SeqClick
{
    /** Compound meters (6/8, 9/8, 12/8) get a secondary accent every 3rd click. */
    inline int compoundGroup (int numerator, int denominator)
    {
        return (denominator == 8 && numerator > 3 && numerator % 3 == 0) ? 3 : 0;
    }

    /** Which click of the bar this beat is: 0 = bar, 1 = pulse, 2 = plain beat. */
    inline int accentFor (int beat, int numerator, int denominator)
    {
        const int beats = juce::jmax (1, numerator);
        const int inBar = ((beat % beats) + beats) % beats;

        if (inBar == 0) return 0;

        const int group = compoundGroup (numerator, denominator);
        if (group > 0 && inBar % group == 0) return 1;

        return 2;
    }

    /** Click pitch for an accent level — the bar is the highest. */
    inline double pitchFor (int accent)
    {
        return accent == 0 ? 1568.0 : (accent == 1 ? 1318.5 : 1046.5);
    }
}

//==============================================================================
// Tap-tempo accumulator shared by the Rec and Seq tabs.  Keeps a small ring of
// tap timestamps and averages the intervals; returns -1 until there are two.
struct TapTempoState
{
    static constexpr int         kMaxTaps   = 8;
    static constexpr juce::int64 kTimeoutMs = 2000;

    juce::int64 times[kMaxTaps] = {};
    int         count           = 0;

    void addTap (juce::int64 nowMs)
    {
        // Reset the sequence if the gap since the last tap exceeds the timeout.
        if (count > 0 && nowMs - times[0] > kTimeoutMs)
            count = 0;

        // Shift the ring and insert the newest tap at the front.
        for (int i = kMaxTaps - 1; i > 0; --i)
            times[i] = times[i - 1];

        times[0] = nowMs;
        count    = juce::jmin (count + 1, kMaxTaps);
    }

    /** Average BPM from the collected taps, or -1 if there are fewer than two. */
    double getBpm() const
    {
        if (count < 2) return -1.0;

        double sumMs = 0.0;
        for (int i = 0; i < count - 1; ++i)
            sumMs += (double) (times[i] - times[i + 1]);

        const double avgMs = sumMs / (count - 1);
        return avgMs > 0.0 ? 60000.0 / avgMs : -1.0;
    }

    void clear() { count = 0; }
};

//==============================================================================
struct SeqHit
{
    int   tick     = 0;     // absolute ticks from the pattern start
    float velocity = 0.8f;  // 0..1
    int   gate     = 0;     // note length in ticks; 0 = default (one step)
};

//==============================================================================
// A track's self-contained sound.  Captured from a pad when the track is first
// used, so the pattern keeps playing what it was recorded with, independent of
// the live pads and of which bank is currently selected.
//
// `audio` is runtime-only (never serialised) and shares the pad engine's decoded
// buffer, so detaching costs no duplicate sample RAM.
// What a track's row-header menu can ask for.
enum class SeqTrackAction { ToggleLink = 0, UpdateFromPad, LoadSample, ClearTrack,
                            ToggleLoop, ToggleOneShot, PushToPad, EditInCard,
                            EraseHits };

struct SeqSound
{
    bool        hasSound  = false;
    // A captured track owns its sound (independent of the pads).  `linked` is a
    // runtime-only state meaning "an edit session is currently open against a pad"
    // (see the track edit slot); it is false the rest of the time.
    bool        linked    = false;
    int         sourcePad = 0;    // pad it came from — label/default only
    PadSettings settings;         // includes sampleFilePath; sound-relevant fields only
    double      sampleRate = 44100.0;   // of the captured audio (runtime; rebuilt on load)
    std::shared_ptr<juce::AudioBuffer<float>> audio;

    juce::String name() const
    {
        return settings.sampleFilePath.isEmpty()
                   ? juce::String{}
                   : juce::File (settings.sampleFilePath).getFileName();
    }

    void saveToXml (juce::XmlElement& el) const
    {
        el.setAttribute ("pad", sourcePad);
        el.setAttribute ("linked", linked ? 1 : 0);
        settings.saveToXml (el);   // same attribute names as <Pad>
    }

    void loadFromXml (const juce::XmlElement& el)
    {
        sourcePad = el.getIntAttribute ("pad", 0);
        linked    = el.getIntAttribute ("linked", 0) != 0;
        settings.loadFromXml (el);
        hasSound = settings.sampleFilePath.isNotEmpty();
    }
};

//==============================================================================
// A placed block (arrangement layer).  Each block plays a chosen SECTION of the
// pattern, looped N times, at a position on the song timeline.  A track holds a
// LIST of blocks, so one track can chain different sections.  Ticks are absolute
// within the pattern for start/length, and song-relative for posTick.
struct SeqTrackClip
{
    int  startTick  = 0;    // section start within the pattern (0 = pattern start)
    int  lengthTick = 0;    // section length in ticks (0 = full pattern length)
    int  loopCount  = 1;    // how many times the section repeats (>= 1)
    int  posTick    = 0;    // block position on the song timeline

    void saveToXml (juce::XmlElement& el) const
    {
        el.setAttribute ("startTick", startTick);
        el.setAttribute ("lengthTick", lengthTick);
        el.setAttribute ("loopCount", loopCount);
        el.setAttribute ("posTick",   posTick);
    }

    void loadFromXml (const juce::XmlElement& el)
    {
        startTick  = el.getIntAttribute ("startTick", 0);
        lengthTick = el.getIntAttribute ("lengthTick", 0);
        loopCount  = juce::jmax (1, el.getIntAttribute ("loopCount", 1));
        posTick    = el.getIntAttribute ("posTick", 0);
    }
};

//==============================================================================
struct SeqTrack
{
    float volume = 1.0f;   // mixer fader — always live, layered over the captured sound
    float pan    = 0.0f;   // stereo balance: -1 (left) .. +1 (right), 0 = centre
    bool  mute   = false;
    bool  solo   = false;
    SeqSound     sound;
    std::vector<SeqTrackClip> blocks;
    std::vector<SeqHit> hits;

    void saveToXml (juce::XmlElement& el, int index) const
    {
        el.setAttribute ("index",  index);
        el.setAttribute ("volume", (double) volume);
        el.setAttribute ("pan",    (double) pan);
        el.setAttribute ("mute",   mute ? 1 : 0);
        el.setAttribute ("solo",   solo ? 1 : 0);

        if (sound.hasSound)
        {
            auto* se = el.createNewChildElement ("Sound");
            sound.saveToXml (*se);
        }

        for (const auto& b : blocks)
        {
            auto* be = el.createNewChildElement ("Block");
            b.saveToXml (*be);
        }

        for (const auto& h : hits)
        {
            auto* he = el.createNewChildElement ("Hit");
            he->setAttribute ("tick", h.tick);
            he->setAttribute ("vel",  (double) h.velocity);
            he->setAttribute ("gate", h.gate);
        }
    }

    void loadFromXml (const juce::XmlElement& el)
    {
        volume = (float) el.getDoubleAttribute ("volume", 1.0);
        pan    = (float) el.getDoubleAttribute ("pan", 0.0);
        mute   = el.getIntAttribute ("mute", 0) != 0;
        solo   = el.getIntAttribute ("solo", 0) != 0;
        hits.clear();
        blocks.clear();
        sound = SeqSound{};

        for (auto* child : el.getChildIterator())
        {
            if (child->getTagName() == "Sound")
                sound.loadFromXml (*child);
            else if (child->getTagName() == "Block")
            {
                SeqTrackClip b;
                b.loadFromXml (*child);
                blocks.push_back (b);
            }
            else if (child->getTagName() == "Clip")
            {
                // Legacy single-clip (Stage 1/2): migrate to one block.
                SeqTrackClip b;
                b.startTick  = child->getIntAttribute ("startTick", 0);
                b.lengthTick = child->getIntAttribute ("lengthTick", 0);
                b.loopCount  = juce::jmax (1, child->getIntAttribute ("loopCount", 1));
                b.posTick    = child->getIntAttribute ("entryTick", 0);
                if (child->getIntAttribute ("enabled", 0) != 0)
                    blocks.push_back (b);
            }
            else if (child->getTagName() == "Hit")
            {
                SeqHit h;
                h.tick     = child->getIntAttribute ("tick", 0);
                h.velocity = (float) child->getDoubleAttribute ("vel", 0.8);
                h.gate     = child->getIntAttribute ("gate", 0);
                hits.push_back (h);
            }
        }
    }
};

//==============================================================================
// Live capture (Record mode).  The audio thread turns an incoming note-on into a
// tick; the message thread maps it to a pad and writes it into the pattern.
namespace SequencerCapture
{
    /** Tick for a MIDI event that arrived `samplesBeforeEnd` samples before the end
        of an audio block whose playhead finished at `endTick`.  Wrapped into
        [0, totalTicks) so a hit captured across the loop point lands correctly. */
    inline int tickFor (double endTick, int samplesBeforeEnd, double ticksPerSample,
                        int totalTicks)
    {
        if (! (ticksPerSample > 0.0) || totalTicks <= 0)
            return 0;

        double t = endTick - (double) juce::jmax (0, samplesBeforeEnd) * ticksPerSample;

        while (t < 0.0)                  t += (double) totalTicks;
        while (t >= (double) totalTicks) t -= (double) totalTicks;

        return (int) std::llround (t);
    }

    /** Record a hit: replaces the velocity of the hit already on that step, so
        overdubbing a step does not stack duplicates.  `gate` is the note's held
        length in ticks (0 = unknown, so playback falls back to one step).  Returns
        true if it changed. */
    inline bool addOrUpdateHit (std::vector<SeqHit>& hits, int tick, float velocity,
                                int gate = 0)
    {
        for (auto& h : hits)
        {
            if (h.tick != tick) continue;

            bool changed = false;
            if (std::abs (h.velocity - velocity) >= 1e-4f) { h.velocity = velocity; changed = true; }
            if (h.gate != gate)                             { h.gate     = gate;     changed = true; }
            return changed;
        }

        hits.push_back ({ tick, velocity, gate });
        std::sort (hits.begin(), hits.end(),
                   [] (const SeqHit& a, const SeqHit& b) { return a.tick < b.tick; });
        return true;
    }
}

//==============================================================================
// SeqPattern — one per bank/kit.  Serialised into the bank's .jai as
// <Sequencer>, so a kit carries its groove as well as its sounds.
//==============================================================================
struct SeqPattern
{
    static constexpr int kTracks = 16;

    SeqSnap snap        = SeqSnap::Sixteenth;
    int     bars        = 1;      // bars of the signature below
    int     sigNum      = 4;      // time signature numerator (beats per bar)
    int     sigDen      = 4;      // time signature denominator (beat unit)
    int     ppq         = 960;
    double  bpm         = 120.0;  // this kit's own tempo — used when the session's
                                  // tempo source for the bank is "Kit" (tempoGroup == -1)
    float   clickVolume = 0.5f;   // bank-level metronome level
    float   swing       = 0.5f;   // 0.5 = straight; higher delays off-beat 16ths (shuffle)
    int     countInBars = 0;      // 0 = none; else metronome count-in bars before recording
    // Arrange by default: editing is the normal state, and Live/Record are
    // deliberate choices for performing.  (Before Phase 3 the "Live" flag never
    // actually gated editing, so making it the default would lock people out.)
    SeqMode mode        = SeqMode::Arrange;
    bool    locked      = false;

    std::array<SeqTrack, kTracks> tracks;

    //==========================================================================
    /** True when the grid may be edited: Arrange mode and not locked. */
    bool isEditable() const { return mode == SeqMode::Arrange && ! locked; }

    /** Erase every recorded step but keep the musical setup: tempo, bars, time
        signature, snap, track levels and the captured sounds all survive.  This is
        "scrap the take", not "start over". */
    void clearHits()
    {
        for (auto& t : tracks)
            t.hits.clear();
    }

    /** Recording is a live activity, not a stored state: a kit that was saved
        while armed comes back in Arrange rather than recording on load. */
    SeqMode safeRestoreMode() const
    {
        return mode == SeqMode::Record ? SeqMode::Arrange : mode;
    }

    int ticksPerStep() const { return ppq / juce::jmax (1, seqGridStepsPerBeat (snap)); }

    /** Steps in one bar of THIS signature.  A bar holds (num*4/den) quarter notes
        and each quarter note holds seqGridStepsPerBeat() grid steps -- so 4/4 at
        1/16 is 16 steps, 3/4 is 12, 6/8 is 12, 7/8 is 14. */
    int stepsPerBar() const
    {
        const int num = juce::jmax (1, sigNum);
        const int den = juce::jmax (1, sigDen);
        const int spq = juce::jmax (1, seqGridStepsPerBeat (snap));

        return juce::jmax (1, (num * spq * 4 + den / 2) / den);
    }
    int totalSteps()   const { return juce::jmax (1, bars) * stepsPerBar(); }
    int totalTicks()   const { return totalSteps() * ticksPerStep(); }
    int ticksPerBar()  const { return totalTicks() / juce::jmax (1, bars); }

    /** The arrangement length: the pattern's own loop, stretched to fit every
        block (section length x loop count, plus its timeline position). */
    int songLengthTicks() const
    {
        int len = totalTicks();

        for (const auto& t : tracks)
        {
            for (const auto& b : t.blocks)
            {
                const int seg = b.lengthTick > 0 ? b.lengthTick : totalTicks();
                len = juce::jmax (len, b.posTick + seg * juce::jmax (1, b.loopCount));
            }
        }

        return len;
    }

    /** Quantises a tick to the current snap.  Free mode returns it unchanged. */
    int snapTick (int tick) const
    {
        if (snap == SeqSnap::Free)
            return tick;

        const int tps = juce::jmax (1, ticksPerStep());
        return (int) std::llround ((double) tick / (double) tps) * tps;
    }

    /** Steps needed to draw every stored hit, including hits past the loop end.
        Never less than totalSteps(). */
    int displaySteps() const
    {
        const int tps = juce::jmax (1, ticksPerStep());
        int last = totalSteps();

        for (const auto& t : tracks)
            for (const auto& h : t.hits)
                if (h.tick >= 0)
                    last = juce::jmax (last, h.tick / tps + 1);

        return last;
    }

    /** Hits stored past the end of the loop: kept and saved, but not played. */
    int hitsPastLoop() const
    {
        const int end = totalTicks();
        int n = 0;

        for (const auto& t : tracks)
            for (const auto& h : t.hits)
                if (h.tick < 0 || h.tick >= end)
                    ++n;

        return n;
    }

    bool hasHitsPastLoop() const { return hitsPastLoop() > 0; }

    bool hasAnyHits() const
    {
        for (const auto& t : tracks)
            if (! t.hits.empty()) return true;
        return false;
    }

    //==========================================================================
    void saveToXml (juce::XmlElement& el) const
    {
        el.setAttribute ("snap",     (int) snap);
        el.setAttribute ("bars",     bars);
        el.setAttribute ("sigNum",   sigNum);
        el.setAttribute ("sigDen",   sigDen);
        el.setAttribute ("ppq",      ppq);
        el.setAttribute ("bpm",      bpm);
        el.setAttribute ("clickVol", (double) clickVolume);
        el.setAttribute ("swing",    (double) swing);
        el.setAttribute ("countIn",  countInBars);
        el.setAttribute ("mode",     (int) mode);
        el.setAttribute ("locked",   locked   ? 1 : 0);

        for (int i = 0; i < kTracks; ++i)
        {
            const auto& t = tracks[i];

            // Skip untouched tracks so the kit file stays small.
            if (! t.sound.hasSound && t.hits.empty() && t.blocks.empty()
                && t.volume == 1.0f && t.pan == 0.0f && ! t.mute && ! t.solo)
                continue;

            auto* te = el.createNewChildElement ("Track");
            t.saveToXml (*te, i);
        }
    }

    void loadFromXml (const juce::XmlElement& el)
    {
        *this = SeqPattern{};

        snap        = (SeqSnap) juce::jlimit (0, (int) SeqSnap::TwoHundredFiftySixth,
                                              el.getIntAttribute ("snap", (int) SeqSnap::Sixteenth));
        bars        = juce::jlimit (1, 32, el.getIntAttribute ("bars", 1));
        sigNum      = juce::jlimit (1, 32, el.getIntAttribute ("sigNum", 4));
        sigDen      = juce::jlimit (1, 32, el.getIntAttribute ("sigDen", 4));
        ppq         = juce::jmax (24, el.getIntAttribute ("ppq", 960));
        bpm         = juce::jlimit (20.0, 300.0, el.getDoubleAttribute ("bpm", 120.0));
        clickVolume = juce::jlimit (0.0f, 1.0f, (float) el.getDoubleAttribute ("clickVol", 0.5));
        swing       = juce::jlimit (0.5f, 0.75f, (float) el.getDoubleAttribute ("swing", 0.5));
        countInBars = juce::jlimit (0, 4, el.getIntAttribute ("countIn", 0));
        // `mode` is current.  The pre-Phase-3 `live` boolean never gated editing,
        // so a pattern saved with it loads as Arrange -- still editable, exactly as
        // it behaved before.
        mode = (SeqMode) juce::jlimit (0, 2,
                                       el.getIntAttribute ("mode", (int) SeqMode::Arrange));
        locked      = el.getIntAttribute ("locked", 0) != 0;

        for (auto* child : el.getChildIterator())
        {
            if (child->getTagName() != "Track") continue;

            const int idx = child->getIntAttribute ("index", -1);
            if (idx < 0 || idx >= kTracks) continue;

            tracks[idx].loadFromXml (*child);
        }
    }
};
