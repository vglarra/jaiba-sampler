#pragma once

#include <juce_core/juce_core.h>

//==============================================================================
// Sound-card input sources for the Rec tab.
//
// The workstation sound card is an M-Audio Delta 1010LT:
//   - analog inputs 1-2 are XLR mic/line inputs (jumper-selectable mic/line)
//   - analog inputs 3-8 are unbalanced RCA line inputs (three stereo pairs)
//
// ALSA's ICE1712 "multi" capture device exposes 12 hardware capture channels:
//   - channels 0-7  = analog inputs 1-8 (the direct ADC channels)
//   - channels 8-9  = S/PDIF L/R
//   - channels 10-11 = the digital mixer stereo output (not used here)
//
// The Rec tab requests/captures the 8 direct analog channels so the selected
// source is isolated.  Channel numbers below are 0-based capture-channel
// indices (analog input N -> channel N-1).  Each entry is either a mono
// channel (channelB == -1) or a stereo pair (channelA/channelB).
//==============================================================================
namespace JaibaInput
{
    struct Source
    {
        int         id;
        const char* label;
        int         channelA;   // 0-based hardware capture channel
        int         channelB;   // -1 = mono source, otherwise right channel

        bool isStereo()    const noexcept { return channelB >= 0; }
        int  numChannels() const noexcept { return isStereo() ? 2 : 1; }
    };

    // IDs 0-4 keep the historical stereo/mic mapping so existing saved
    // `recInputSource` values stay valid; the individual-channel IDs are new.
    inline constexpr Source kSources[] =
    {
        { 0,  "Mic 1 (XLR 1)",          0, -1 },
        { 5,  "Mic 1-2 (stereo)",       0,  1 },
        { 1,  "Mic 2 (XLR 2)",          1, -1 },
        { 2,  "RCA 3-4 (stereo)",       2,  3 },
        { 6,  "RCA 3 (mono)",           2, -1 },
        { 7,  "RCA 4 (mono)",           3, -1 },
        { 3,  "RCA 5-6 (stereo)",       4,  5 },
        { 8,  "RCA 5 (mono)",           4, -1 },
        { 9,  "RCA 6 (mono)",           5, -1 },
        { 4,  "RCA 7-8 (stereo)",       6,  7 },
        { 10, "RCA 7 (mono)",           6, -1 },
        { 11, "RCA 8 (mono)",           7, -1 },
    };

    inline constexpr int kNumSources       = (int) (sizeof (kSources) / sizeof (kSources[0]));
    inline constexpr int kNumAnalogInputs  = 8;

    inline const Source* find (int id) noexcept
    {
        for (const auto& s : kSources)
            if (s.id == id)
                return &s;

        return nullptr;
    }

    inline int clampId (int id) noexcept
    {
        return find (id) != nullptr ? id : 0;
    }
}
