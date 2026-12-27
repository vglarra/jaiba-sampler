#pragma once

#include <juce_core/juce_core.h>
#include <vector>

//==============================================================================
// Per-bank Looper persistence model.
//
// Each bank has:
//   - an optional unsaved/temporary working loop (hasTemp + tempLoop).  This is
//     auto-saved on Stop and restored parked after a restart/power cycle;
//   - a named loop library (loops) with a selected entry;
//   - activeKind: which of the two is the bank's active working loop when the
//     bank is loaded while the Looper is stopped:
//         0 = none, 1 = temp loop, 2 = named loop (selectedLoop).
//
// Audio files (24-bit stereo WAV) live with the bank kit file (typically in a
// "loops" subfolder).  Paths are stored absolute, like pad sample paths.
//==============================================================================
struct LooperClipInfo
{
    juce::String name;
    juce::String file;          // absolute path to the WAV
    juce::int64  numSamples = 0;
    double       sampleRate = 48000.0;
    double       bpm        = 0.0;
    int          sourceMode = 2; // LooperSourceMode at record time

    bool isValid() const noexcept
    {
        return name.isNotEmpty() && file.isNotEmpty();
    }

    void saveToXml (juce::XmlElement& el) const
    {
        el.setAttribute ("name",       name);
        el.setAttribute ("file",       file);
        el.setAttribute ("samples",    (double) numSamples);
        el.setAttribute ("sampleRate", sampleRate);
        el.setAttribute ("bpm",        bpm);
        el.setAttribute ("sourceMode", sourceMode);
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

        if (hasTemp && ! tempLoop.file.isEmpty())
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
                hasTemp = tempLoop.file.isNotEmpty();
            }
            else if (child->getTagName() == "Loop")
            {
                auto c = LooperClipInfo::fromXml (*child);
                if (c.file.isNotEmpty())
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
