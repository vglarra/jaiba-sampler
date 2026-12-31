#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <vector>

//==============================================================================
// Per-bank Looper persistence model (multi-track-aware, legacy-compatible).
//
// A clip is either a legacy single-track clip (trackCount == 1) or a bundle of
// up to 4 WAV tracks.  The old direct file/samples/sampleRate attributes remain
// on <Temp>/<Loop> for Track 1 compatibility; new per-track children are:
//   <Track index="0" file="..." samples="..." sampleRate="..." bpm="..."
//          volume="..." feedback="..." reverse="..."/>
//
// Audio files (24-bit stereo WAV) live with the bank kit file, typically in a
// "loops" subfolder.  Files are read/written by MainComponent via
// LooperStorage; LooperClipInfo only stores path and metadata.
//==============================================================================
struct LooperTrackInfo
{
    juce::String file;          // stored path (relative to kit folder when possible, or absolute)
    juce::int64  numSamples = 0;
    double       sampleRate = 48000.0;
    double       bpm        = 0.0;
    float        volume     = 1.0f;
    float        feedback   = 1.0f;
    bool         reverse    = false;
    bool         isValid() const noexcept { return file.isNotEmpty(); }

    void saveToXml (juce::XmlElement& el, int index) const
    {
        el.setAttribute ("index",      index);
        el.setAttribute ("file",       file);
        el.setAttribute ("samples",    (double) numSamples);
        el.setAttribute ("sampleRate", sampleRate);
        el.setAttribute ("bpm",        bpm);
        el.setAttribute ("volume",     (double) volume);
        el.setAttribute ("feedback",   (double) feedback);
        el.setAttribute ("reverse",    reverse);
    }

    static LooperTrackInfo fromXml (const juce::XmlElement& el)
    {
        LooperTrackInfo t;
        t.file       = el.getStringAttribute ("file", "");
        t.numSamples = (juce::int64) el.getDoubleAttribute ("samples", 0.0);
        t.sampleRate = el.getDoubleAttribute ("sampleRate", 48000.0);
        t.bpm        = el.getDoubleAttribute ("bpm", 0.0);
        t.volume     = (float) el.getDoubleAttribute ("volume", 1.0);
        t.feedback   = (float) el.getDoubleAttribute ("feedback", 1.0);
        t.reverse    = el.getBoolAttribute ("reverse", false);
        return t;
    }
};

struct LooperClipInfo
{
    static constexpr int kMaxTracks = 4;

    juce::String name;
    juce::String file;          // legacy/Track 0 path
    juce::int64  numSamples = 0;
    double       sampleRate = 48000.0;
    double       bpm        = 0.0;
    int          sourceMode = 2; // LooperSourceMode at record time
    int          trackCount = 1; // 1 or 4
    std::array<LooperTrackInfo, kMaxTracks> tracks;

    LooperClipInfo() = default;

    bool isValid() const noexcept
    {
        if (name.isEmpty()) return false;
        if (file.isNotEmpty()) return true;
        for (const auto& t : tracks)
            if (t.file.isNotEmpty()) return true;
        return false;
    }

    // Convenience: first legacy file or first valid track file.
    juce::String getFirstFile() const
    {
        if (file.isNotEmpty()) return file;
        for (const auto& t : tracks)
            if (t.file.isNotEmpty()) return t.file;
        return {};
    }

    // Ensure tracks[0] mirrors legacy fields when no per-track data exists.
    void normaliseLegacyTrack()
    {
        if (tracks[0].file.isEmpty())
        {
            tracks[0].file       = file;
            tracks[0].numSamples = numSamples;
            tracks[0].sampleRate = sampleRate;
            tracks[0].bpm        = bpm;
        }
        if (tracks[0].file.isNotEmpty())
        {
            file       = tracks[0].file;
            numSamples = tracks[0].numSamples;
            sampleRate = tracks[0].sampleRate;
            bpm        = tracks[0].bpm;
        }
        bool anyBeyondFirst = false;
        for (int i = 1; i < kMaxTracks; ++i)
            if (tracks[(size_t) i].file.isNotEmpty()) anyBeyondFirst = true;
        if (anyBeyondFirst)
            trackCount = kMaxTracks;
        else if (trackCount != kMaxTracks)
            trackCount = 1;
    }

    void saveToXml (juce::XmlElement& el) const
    {
        el.setAttribute ("name",       name);
        el.setAttribute ("file",       file);
        el.setAttribute ("samples",    (double) numSamples);
        el.setAttribute ("sampleRate", sampleRate);
        el.setAttribute ("bpm",        bpm);
        el.setAttribute ("sourceMode", sourceMode);
        el.setAttribute ("trackCount", trackCount);

        for (int i = 0; i < kMaxTracks; ++i)
            if (tracks[(size_t) i].file.isNotEmpty())
                tracks[(size_t) i].saveToXml (
                    *el.createNewChildElement ("Track"), i);
    }

    static LooperClipInfo fromXml (const juce::XmlElement& el)
    {
        LooperClipInfo c;
        c.name       = el.getStringAttribute ("name", "");
        c.file       = el.getStringAttribute ("file", "");
        c.numSamples = (juce::int64) el.getDoubleAttribute ("samples", 0.0);
        c.sampleRate = el.getDoubleAttribute ("sampleRate", 48000.0);
        c.bpm        = el.getDoubleAttribute ("bpm", 0.0);
        c.sourceMode = el.getIntAttribute ("sourceMode", 2);
        c.trackCount = el.getIntAttribute ("trackCount", 1);

        for (auto* child : el.getChildIterator())
        {
            if (child->getTagName() != "Track")
                continue;
            const int idx = juce::jlimit (0, LooperClipInfo::kMaxTracks - 1,
                                          child->getIntAttribute ("index", 0));
            c.tracks[(size_t) idx] = LooperTrackInfo::fromXml (*child);
        }

        c.normaliseLegacyTrack();
        if (c.trackCount != LooperClipInfo::kMaxTracks)
            c.trackCount = 1;
        return c;
    }
};

struct LooperBankState
{
    std::vector<LooperClipInfo> loops;       // named loops
    int selectedLoop = -1;                   // named list selection
    int activeKind   = 0;                    // 0 none, 1 temp, 2 named
    LooperClipInfo tempLoop;                 // working/unsaved loop
    bool hasTemp = false;

    static constexpr int kActiveNone  = 0;
    static constexpr int kActiveTemp  = 1;
    static constexpr int kActiveNamed = 2;

    void reset()
    {
        loops.clear();
        selectedLoop = -1;
        activeKind   = kActiveNone;
        tempLoop     = LooperClipInfo{};
        hasTemp      = false;
    }

    void saveToXml (juce::XmlElement& parent) const
    {
        auto* el = parent.createNewChildElement ("Looper");
        el->setAttribute ("activeKind",   activeKind);
        el->setAttribute ("selectedLoop", selectedLoop);

        if (hasTemp && tempLoop.isValid())
        {
            auto* t = el->createNewChildElement ("Temp");
            tempLoop.saveToXml (*t);
        }

        for (const auto& c : loops)
        {
            auto* l = el->createNewChildElement ("Loop");
            c.saveToXml (*l);
        }
    }

    void loadFromXml (const juce::XmlElement& el)
    {
        reset();
        if (el.getTagName() != "Looper")
            return;

        activeKind   = el.getIntAttribute ("activeKind", kActiveNone);
        selectedLoop = el.getIntAttribute ("selectedLoop", -1);

        for (auto* child : el.getChildIterator())
        {
            if (child->getTagName() == "Temp")
            {
                tempLoop = LooperClipInfo::fromXml (*child);
                hasTemp = tempLoop.isValid();
            }
            else if (child->getTagName() == "Loop")
            {
                auto c = LooperClipInfo::fromXml (*child);
                if (c.isValid())
                    loops.push_back (std::move (c));
            }
        }

        if (selectedLoop < 0 || selectedLoop >= (int) loops.size())
            selectedLoop = -1;

        if (activeKind == kActiveTemp && ! hasTemp)
            activeKind = loops.empty() ? kActiveNone : kActiveNamed;
        if (activeKind == kActiveNamed && selectedLoop < 0)
            activeKind = hasTemp ? kActiveTemp : kActiveNone;
    }
};
