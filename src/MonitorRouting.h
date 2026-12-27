#pragma once

#include <juce_core/juce_core.h>

//==============================================================================
// Monitor output routing for the Rec tab.
//
// The Delta 1010LT exposes 8 analog outputs (1-8).  The sampler's pad / seq
// mix always renders to outputs 1-2; the selected input can additionally be
// monitored to any stereo pair or any single output.  Choosing "Out 1-2
// (main)" sums the monitor signal into the normal pad mix (useful for a mic
// added to the mix); choosing any other output leaves outputs 1-2 untouched.
//==============================================================================
namespace JaibaMonitor
{
    struct OutputRoute
    {
        int         id;
        const char* label;
        int         channelA;   // 0-based analog output channel
        int         channelB;   // -1 = mono output, otherwise second output channel

        bool isStereo() const noexcept { return channelB >= 0; }
    };

    inline constexpr OutputRoute kRoutes[] =
    {
        { 0,  "Out 1-2 (main)", 0,  1 },
        { 1,  "Out 3-4",        2,  3 },
        { 2,  "Out 5-6",        4,  5 },
        { 3,  "Out 7-8",        6,  7 },
        { 4,  "Out 1 (mono)",   0, -1 },
        { 5,  "Out 2 (mono)",   1, -1 },
        { 6,  "Out 3 (mono)",   2, -1 },
        { 7,  "Out 4 (mono)",   3, -1 },
        { 8,  "Out 5 (mono)",   4, -1 },
        { 9,  "Out 6 (mono)",   5, -1 },
        { 10, "Out 7 (mono)",   6, -1 },
        { 11, "Out 8 (mono)",   7, -1 },
    };

    inline constexpr int kNumRoutes         = (int) (sizeof (kRoutes) / sizeof (kRoutes[0]));
    inline constexpr int kNumAnalogOutputs  = 8;
    inline constexpr int kDefaultRouteId    = 1; // Out 3-4 (does not touch main 1-2)

    inline const OutputRoute* find (int id) noexcept
    {
        for (const auto& r : kRoutes)
            if (r.id == id)
                return &r;

        return nullptr;
    }

    inline int clampId (int id) noexcept
    {
        return find (id) != nullptr ? id : kDefaultRouteId;
    }
}
