#pragma once

#include <atomic>
#include <memory>
#include <juce_core/juce_core.h>
#include "WaveformPeakBin.h"

//==============================================================================
// Live recording waveform accumulation for the Rec tab.
//
// The audio thread pushes post-gain capture samples into fixed-size peak bins
// (one bin = kSamplesPerBin samples).  Completed bins are published with a
// release/acquire pair on completedBins; the message thread only reads bins
// below that count, so no locking is needed on the audio thread.
//
// The take grows from left to right in the waveform view; the view displays at
// least kMinVisibleSeconds (so early audio grows instead of stretching across
// the whole width) and then compresses the full take to fit.
//==============================================================================
class LiveRecordingWaveform
{
public:
    static constexpr int    kSamplesPerBin = 128;
    static constexpr int    kMaxBins       = 131072; // ~5.8 min @ 48 kHz
    static constexpr double kMinVisibleSeconds = 2.0;

    LiveRecordingWaveform()
        : bins (std::make_unique<WaveformPeakBin[]> ((size_t) kMaxBins))
    {
    }

    // Message thread, before inputRecordActive is set true.  Resets the take.
    void begin (int channels, double sampleRate)
    {
        numChannels.store (juce::jlimit (1, 2, channels), std::memory_order_relaxed);
        rate.store (sampleRate > 0.0 ? sampleRate : 48000.0, std::memory_order_relaxed);
        completedBins.store (0, std::memory_order_relaxed);
        capturedSamples.store (0, std::memory_order_relaxed);
        curMinL = 1.0f; curMaxL = -1.0f;
        curMinR = 1.0f; curMaxR = -1.0f;
        curCount = 0;
    }

    // Audio thread only.  l/r are post-gain samples.  For mono takes pass the
    // same pointer for l and r (r is ignored when numChannels == 1).
    void pushBlock (const float* l, const float* r, int n) noexcept
    {
        if (l == nullptr || n <= 0)
            return;

        const bool stereo = numChannels.load (std::memory_order_relaxed) > 1;
        int pos = 0;

        while (pos < n)
        {
            const int take = juce::jmin (kSamplesPerBin - curCount, n - pos);

            for (int i = 0; i < take; ++i)
            {
                const float a = l[pos + i];
                const float b = (stereo && r != nullptr) ? r[pos + i] : a;
                curMinL = juce::jmin (curMinL, a);
                curMaxL = juce::jmax (curMaxL, a);
                curMinR = juce::jmin (curMinR, b);
                curMaxR = juce::jmax (curMaxR, b);
            }

            pos += take;
            curCount += take;

            if (curCount >= kSamplesPerBin)
            {
                const int idx = completedBins.load (std::memory_order_relaxed);
                if (idx < kMaxBins)
                {
                    bins[(size_t) idx] = { curMinL, curMaxL, curMinR, curMaxR };
                    completedBins.store (idx + 1, std::memory_order_release);
                }

                curMinL = 1.0f; curMaxL = -1.0f;
                curMinR = 1.0f; curMaxR = -1.0f;
                curCount = 0;
            }
        }

        capturedSamples.fetch_add ((juce::int64) n, std::memory_order_relaxed);
    }

    const WaveformPeakBin* getBins() const noexcept { return bins.get(); }
    int getCompletedBins() const noexcept
    {
        return completedBins.load (std::memory_order_acquire);
    }
    juce::int64 getCapturedSamples() const noexcept
    {
        return capturedSamples.load (std::memory_order_relaxed);
    }
    int getNumChannels() const noexcept
    {
        return numChannels.load (std::memory_order_relaxed);
    }
    double getSampleRate() const noexcept
    {
        return rate.load (std::memory_order_relaxed);
    }

private:
    std::unique_ptr<WaveformPeakBin[]> bins;
    std::atomic<int> completedBins { 0 };
    std::atomic<juce::int64> capturedSamples { 0 };
    std::atomic<int> numChannels { 1 };
    std::atomic<double> rate { 48000.0 };

    // Audio-thread-only accumulation state.
    float curMinL = 1.0f, curMaxL = -1.0f;
    float curMinR = 1.0f, curMaxR = -1.0f;
    int   curCount = 0;
};
