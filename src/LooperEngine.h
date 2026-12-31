#pragma once

#include <atomic>
#include <cmath>
#include <cstring>
#include <array>
#include <vector>
#include <juce_audio_basics/juce_audio_basics.h>

//==============================================================================
// Multi-track stereo looper for the Loop tab.
//
// Four independent stereo tracks share one capture source.  Each track has its
// own pre-allocated loop/replacement buffers, state machine, overdub flag,
// reverse/feedback/volume controls and in-memory overdub undo stack.
//
// Threading:
//   • Message thread owns configuration and transport requests; all requests
//     are published through atomics on each LoopTrack.
//   • Audio thread owns LoopTrack::state/writePos/playPos/loopLength and the
//     published status atomics.  process() performs no locking and no heap
//     allocation.
//   • replaceLoopSamples() is a non-blocking handshake: the message thread
//     copies into replacementBuffer, sets replacementRequested, and the audio
//     thread consumes it at the next block boundary.
//==============================================================================
class LooperEngine
{
public:
    enum State
    {
        Idle = 0,          // empty / no loop
        Recording = 1,
        Playing = 2,
        Overdubbing = 3,
        Stopped = 4        // a loop exists but the transport is parked
    };

    enum class AfterRecordMode
    {
        Play = 0,
        Overdub = 1
    };

    enum class QuantizeMode
    {
        Off = 0,
        Beat = 1,          // 1 beat
        Quarter = 2,       // 1/4 beat
        Eighth = 3         // 1/8 beat
    };

    static constexpr int    kNumTracks    = 4;
    static constexpr int    kMaxTracks    = kNumTracks;
    static constexpr double kMaxLoopSeconds = 120.0;

    //==========================================================================
    struct LoopTrack
    {
        juce::AudioBuffer<float> loopBuffer;
        juce::AudioBuffer<float> replacementBuffer;

        int writePos   = 0;
        int playPos    = 0;
        int loopLength = 0;
        State state    = Idle;

        std::atomic<State> requestedState   { Idle };
        std::atomic<State> publishedState   { Idle };
        std::atomic<bool>  overdubRequested { false };
        std::atomic<bool>  overdubActive    { false };
        std::atomic<bool>  clearRequested   { false };
        std::atomic<bool>  replacementRequested { false };
        std::atomic<bool>  reverseRequested { false };
        std::atomic<float> volume           { 1.0f };
        std::atomic<float> feedback         { 1.0f };
        std::atomic<uint32_t> takeRevision  { 0 };

        // Additional status/configuration atomics.
        std::atomic<int> replacementLength  { 0 };
        std::atomic<int> publishedLoopLength { 0 };
        std::atomic<int> publishedWritePos  { 0 };
        std::atomic<int> publishedPlayPos   { 0 };

        // Fixed-bar recording: 0 = Auto (manual stop), otherwise 1/2/4/8 bars.
        std::atomic<int> loopBars           { 0 };
        std::atomic<int> targetRecordSamples { 0 };
        std::atomic<int> afterRecordMode    { 0 };   // 0 Play, 1 Overdub
        std::atomic<int> startDelaySamples  { 0 };   // count-in / quantize delay
        std::atomic<int> stopDelaySamples   { 0 };   // quantized stop delay

        // Message-thread only: pre-overdub snapshots (max 4 per track, global cap).
        std::vector<juce::AudioBuffer<float>> undoStack;

        LoopTrack() = default;
        LoopTrack (const LoopTrack&) = delete;
        LoopTrack& operator= (const LoopTrack&) = delete;
    };

    LooperEngine() = default;

    // Called from MainComponent::prepareToPlay with the audio stopped.
    // tracksToAllocate = 1 gives compact mode; default is all 4 tracks.
    void prepare (double newSampleRate,
                  int tracksToAllocate = kNumTracks,
                  double newMaxLoopSeconds = kMaxLoopSeconds)
    {
        if (newSampleRate <= 0.0)
            newSampleRate = 48000.0;
        newMaxLoopSeconds = juce::jlimit (1.0, 600.0, newMaxLoopSeconds);
        tracksToAllocate = juce::jlimit (1, kNumTracks, tracksToAllocate);

        const bool sameAllocation =
            sampleRate == newSampleRate
            && activeTracks == tracksToAllocate
            && std::abs (maxLoopSeconds - newMaxLoopSeconds) < 1.0e-9
            && tracks[0].loopBuffer.getNumSamples() > 0;

        if (sameAllocation)
        {
            // No reallocation needed; reset transport/status on the stopped path.
            resetAllTracks();
            return;
        }

        sampleRate = newSampleRate;
        activeTracks = tracksToAllocate;
        maxLoopSeconds = newMaxLoopSeconds;
        maxSamples = juce::jmax (1, (int) std::ceil (maxLoopSeconds * sampleRate));

        for (int i = 0; i < kNumTracks; ++i)
        {
            auto& t = tracks[(size_t) i];
            const bool allocated = i < activeTracks;
            if (allocated)
            {
                t.loopBuffer.setSize (2, maxSamples, false, false, false);
                t.replacementBuffer.setSize (2, maxSamples, false, false, false);
            }
            else
            {
                t.loopBuffer.setSize (0, 0);
                t.replacementBuffer.setSize (0, 0);
            }

            t.writePos = 0;
            t.playPos = 0;
            t.loopLength = 0;
            t.state = Idle;
            t.undoStack.clear();

            t.requestedState.store (Idle, std::memory_order_release);
            t.publishedState.store (Idle, std::memory_order_release);
            t.overdubRequested.store (false, std::memory_order_relaxed);
            t.overdubActive.store (false, std::memory_order_relaxed);
            t.clearRequested.store (false, std::memory_order_relaxed);
            t.replacementRequested.store (false, std::memory_order_release);
            t.reverseRequested.store (false, std::memory_order_relaxed);
            t.volume.store (1.0f, std::memory_order_relaxed);
            t.feedback.store (1.0f, std::memory_order_relaxed);
            t.takeRevision.store (0, std::memory_order_release);
            t.replacementLength.store (0, std::memory_order_relaxed);
            t.publishedLoopLength.store (0, std::memory_order_relaxed);
            t.publishedWritePos.store (0, std::memory_order_relaxed);
            t.publishedPlayPos.store (0, std::memory_order_relaxed);
            t.loopBars.store (0, std::memory_order_relaxed);
            t.targetRecordSamples.store (0, std::memory_order_relaxed);
            t.afterRecordMode.store (0, std::memory_order_relaxed);
            t.startDelaySamples.store (0, std::memory_order_relaxed);
            t.stopDelaySamples.store (0, std::memory_order_relaxed);
        }

        tempoBpm.store (120.0, std::memory_order_relaxed);
        beatsPerBar.store (4, std::memory_order_relaxed);
        quantizeMode.store (0, std::memory_order_relaxed);
        countInEnabled.store (false, std::memory_order_relaxed);
        beatPhase.store (0.0, std::memory_order_relaxed);
        defaultTrack = 0;
    }

    void setMaxLoopSeconds (double seconds)
    {
        maxLoopSeconds = juce::jlimit (1.0, 600.0, seconds);
    }

    double getMaxLoopSeconds() const noexcept { return maxLoopSeconds; }

    int getNumTracks() const noexcept { return activeTracks; }
    int getMaxTracks() const noexcept { return kNumTracks; }
    bool isTrackAllocated (int track) const noexcept
    {
        return track >= 0 && track < activeTracks;
    }

    // ── Configuration (message thread) ──────────────────────────────────────
    void setTempo (double bpm, int newBeatsPerBar = 4)
    {
        tempoBpm.store (juce::jlimit (20.0, 300.0, bpm), std::memory_order_relaxed);
        beatsPerBar.store (juce::jlimit (1, 16, newBeatsPerBar), std::memory_order_relaxed);
        for (int i = 0; i < activeTracks; ++i)
            updateTargetForTrack (i);
    }

    void setQuantizeMode (QuantizeMode mode)
    {
        quantizeMode.store ((int) mode, std::memory_order_relaxed);
    }

    QuantizeMode getQuantizeMode() const noexcept
    {
        return (QuantizeMode) quantizeMode.load (std::memory_order_relaxed);
    }

    void setCountInEnabled (bool enabled)
    {
        countInEnabled.store (enabled, std::memory_order_relaxed);
    }

    bool isCountInEnabled() const noexcept
    {
        return countInEnabled.load (std::memory_order_relaxed);
    }

    // MainComponent keeps the quantize grid aligned with the global metronome
    // beat when the click is running.  When disabled, the engine advances its
    // own free-running grid from the current tempo.
    void syncBeatClock (bool externalBeatRunning, double globalBeat) noexcept
    {
        externalBeatPhase.store (externalBeatRunning, std::memory_order_relaxed);
        if (externalBeatRunning)
            beatPhase.store (globalBeat, std::memory_order_release);
    }

    void setLoopLengthBars (int track, int bars)
    {
        if (! isTrackAllocated (track)) return;
        bars = juce::jlimit (0, 8, bars);
        if (bars != 0 && bars != 1 && bars != 2 && bars != 4 && bars != 8)
            bars = 0;
        tracks[(size_t) track].loopBars.store (bars, std::memory_order_relaxed);
        updateTargetForTrack (track);
    }

    int getLoopLengthBars (int track) const noexcept
    {
        return isTrackAllocated (track) ? tracks[(size_t) track].loopBars.load (std::memory_order_relaxed) : 0;
    }

    // True when the fixed length for `bars` (before clamping) exceeds the
    // pre-allocated kMaxLoopSeconds buffer at the current tempo/sample rate.
    // Used by the UI to reject impossible lengths instead of silently capping.
    bool fixedLengthExceedsMax (int bars) const noexcept
    {
        if (bars <= 0 || sampleRate <= 0.0 || maxSamples <= 0)
            return false;
        const double bpm = tempoBpm.load (std::memory_order_relaxed);
        if (bpm <= 0.0)
            return false;
        const int bpb = beatsPerBar.load (std::memory_order_relaxed);
        const double target = (double) bars * (double) bpb * 60.0 / bpm * sampleRate;
        return target > (double) maxSamples;
    }

    void setAfterRecordMode (int track, AfterRecordMode mode)
    {
        if (! isTrackAllocated (track)) return;
        tracks[(size_t) track].afterRecordMode.store ((int) mode, std::memory_order_relaxed);
    }

    AfterRecordMode getAfterRecordMode (int track) const noexcept
    {
        if (! isTrackAllocated (track)) return AfterRecordMode::Play;
        return (AfterRecordMode) tracks[(size_t) track].afterRecordMode.load (std::memory_order_relaxed);
    }

    void setVolume (int track, float v)
    {
        if (isTrackAllocated (track))
            tracks[(size_t) track].volume.store (juce::jlimit (0.0f, 1.0f, v), std::memory_order_relaxed);
    }

    void setFeedback (int track, float f)
    {
        if (isTrackAllocated (track))
            tracks[(size_t) track].feedback.store (juce::jlimit (0.0f, 1.0f, f), std::memory_order_relaxed);
    }

    void setReverse (int track, bool reverse)
    {
        if (isTrackAllocated (track))
            tracks[(size_t) track].reverseRequested.store (reverse, std::memory_order_relaxed);
    }

    float getVolume (int track) const noexcept
    {
        return isTrackAllocated (track) ? tracks[(size_t) track].volume.load (std::memory_order_relaxed) : 1.0f;
    }

    float getFeedback (int track) const noexcept
    {
        return isTrackAllocated (track) ? tracks[(size_t) track].feedback.load (std::memory_order_relaxed) : 1.0f;
    }

    void setMasterVolume (float v)
    {
        masterVolume.store (juce::jlimit (0.0f, 1.0f, v), std::memory_order_relaxed);
    }

    float getMasterVolume() const noexcept
    {
        return masterVolume.load (std::memory_order_relaxed);
    }

    void clearUndoHistory (int track)
    {
        if (isTrackAllocated (track))
            tracks[(size_t) track].undoStack.clear();
    }

    void clearAllUndoHistory()
    {
        for (auto& t : tracks)
            t.undoStack.clear();
    }

    bool isReverse (int track) const noexcept
    {
        return isTrackAllocated (track) && tracks[(size_t) track].reverseRequested.load (std::memory_order_relaxed);
    }

    // ── Transport requests (message thread) ─────────────────────────────────
    void startRecording (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];

        t.undoStack.clear();
        t.clearRequested.store (false, std::memory_order_relaxed);
        t.overdubRequested.store (false, std::memory_order_relaxed);
        t.overdubActive.store (false, std::memory_order_relaxed);
        t.stopDelaySamples.store (0, std::memory_order_relaxed);

        const int delay = computeStartDelaySamples (track, true);
        t.startDelaySamples.store (delay, std::memory_order_relaxed);
        updateTargetForTrack (track);
        t.requestedState.store (Recording, std::memory_order_release);
    }

    // Stops recording; the audio thread finalises and starts autoplay.
    void stopRecording (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        t.overdubRequested.store (false, std::memory_order_relaxed);
        const int delay = computeQuantizeDelaySamples();
        t.stopDelaySamples.store (delay, std::memory_order_relaxed);
        t.requestedState.store (Playing, std::memory_order_release);
    }

    void stopPlayback (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        t.overdubRequested.store (false, std::memory_order_relaxed);
        t.overdubActive.store (false, std::memory_order_relaxed);
        t.stopDelaySamples.store (0, std::memory_order_relaxed);
        t.requestedState.store (Stopped, std::memory_order_release);
    }

    void playLoop (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        if (getLoopLengthSamples (track) <= 0) return;
        t.overdubRequested.store (false, std::memory_order_relaxed);
        // Play starts immediately; quantize only, never a count-in bar.
        const int delay = computeStartDelaySamples (track, false);
        t.startDelaySamples.store (delay, std::memory_order_relaxed);
        t.requestedState.store (Playing, std::memory_order_release);
    }

    void startOverdub (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        if (getLoopLengthSamples (track) <= 0) return;

        // Capture the pre-overdub baseline before requesting overdub.
        pushUndoBaseline (track);

        t.clearRequested.store (false, std::memory_order_relaxed);
        t.overdubRequested.store (true, std::memory_order_release);
        // Overdub starts immediately; quantize only, never a count-in bar.
        const int delay = computeStartDelaySamples (track, false);
        t.startDelaySamples.store (delay, std::memory_order_relaxed);
        t.stopDelaySamples.store (0, std::memory_order_relaxed);
        t.requestedState.store (Overdubbing, std::memory_order_release);
    }

    void stopOverdub (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        t.overdubRequested.store (false, std::memory_order_release);
        const int delay = computeQuantizeDelaySamples();
        const auto current = t.requestedState.load (std::memory_order_acquire);
        if (current == Overdubbing || current == Playing)
        {
            t.stopDelaySamples.store (delay, std::memory_order_relaxed);
            t.requestedState.store (Playing, std::memory_order_release);
        }
    }

    void clearLoop (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        t.overdubRequested.store (false, std::memory_order_relaxed);
        t.overdubActive.store (false, std::memory_order_relaxed);
        t.clearRequested.store (true, std::memory_order_relaxed);
        t.replacementRequested.store (false, std::memory_order_release);
        t.startDelaySamples.store (0, std::memory_order_relaxed);
        t.stopDelaySamples.store (0, std::memory_order_relaxed);
        t.requestedState.store (Idle, std::memory_order_release);
        t.undoStack.clear();
    }

    bool undoOverdub (int track)
    {
        if (! isTrackAllocated (track)) return false;
        auto& t = tracks[(size_t) track];
        if (t.undoStack.empty()) return false;
        if (t.replacementRequested.load (std::memory_order_acquire)) return false;

        const auto st = getState (track);
        const auto req = getRequestedState (track);
        if (st == Recording || req == Recording || st == Overdubbing || req == Overdubbing)
            return false;

        auto snapshot = std::move (t.undoStack.back());
        t.undoStack.pop_back();
        if (! replaceLoopSamples (track, snapshot))
        {
            t.undoStack.push_back (std::move (snapshot));
            return false;
        }
        return true;
    }

    // Non-blocking replacement handshake.  Returns false when the track is busy
    // or a previous replacement has not yet been consumed by the audio thread.
    bool replaceLoopSamples (int track, const juce::AudioBuffer<float>& data)
    {
        if (! isTrackAllocated (track) || data.getNumSamples() <= 0 || data.getNumChannels() <= 0)
            return false;
        auto& t = tracks[(size_t) track];
        if (t.replacementRequested.load (std::memory_order_acquire))
            return false;

        const auto st = getState (track);
        const auto req = getRequestedState (track);
        if (st == Recording || req == Recording || st == Overdubbing || req == Overdubbing
            || t.overdubRequested.load (std::memory_order_relaxed))
            return false;

        const int cap = t.loopBuffer.getNumSamples();
        if (cap <= 0) return false;
        const int len = juce::jlimit (0, cap, data.getNumSamples());
        if (t.replacementBuffer.getNumSamples() < cap)
            t.replacementBuffer.setSize (2, cap, false, false, false);

        const int srcCh = data.getNumChannels();
        for (int ch = 0; ch < 2; ++ch)
        {
            float* dst = t.replacementBuffer.getWritePointer (ch);
            const float* src = data.getReadPointer (juce::jmin (ch, srcCh - 1));
            std::memcpy (dst, src, sizeof (float) * (size_t) len);
        }
        t.replacementLength.store (len, std::memory_order_relaxed);
        t.replacementRequested.store (true, std::memory_order_release);
        return true;
    }

    bool replaceLoopSamples (const juce::AudioBuffer<float>& data) { return replaceLoopSamples (0, data); }
    bool isReplacementPending (int track) const noexcept
    {
        return isTrackAllocated (track)
            && tracks[(size_t) track].replacementRequested.load (std::memory_order_acquire);
    }

    bool isClearRequested (int track) const noexcept
    {
        return isTrackAllocated (track)
            && tracks[(size_t) track].clearRequested.load (std::memory_order_acquire);
    }

    bool doubleLength (int track)
    {
        if (! isTrackAllocated (track)) return false;
        auto& t = tracks[(size_t) track];
        const int len = getLoopLengthSamples (track);
        if (len <= 0 || t.replacementRequested.load (std::memory_order_acquire)) return false;
        const auto st = getState (track);
        const auto req = getRequestedState (track);
        if (st == Recording || req == Recording || st == Overdubbing || req == Overdubbing) return false;

        // Write directly into the pre-allocated replacement buffer (no message
        // thread heap allocation); the audio thread consumes it at the next
        // block boundary via the atomic handshake.
        const int cap = t.loopBuffer.getNumSamples();
        if (cap <= 0) return false;
        if (t.replacementBuffer.getNumSamples() < cap)
            t.replacementBuffer.setSize (2, cap, false, false, false);

        const int newLen = juce::jmin (cap, len * 2);
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* src = t.loopBuffer.getReadPointer (
                juce::jmin (ch, t.loopBuffer.getNumChannels() - 1));
            float* dst = t.replacementBuffer.getWritePointer (ch);
            std::memcpy (dst, src, sizeof (float) * (size_t) len);
            if (newLen > len)
                std::memcpy (dst + len, src, sizeof (float) * (size_t) (newLen - len));
        }
        t.undoStack.clear();
        return publishReplacement (track, newLen);
    }

    bool halfLength (int track)
    {
        if (! isTrackAllocated (track)) return false;
        auto& t = tracks[(size_t) track];
        const int len = getLoopLengthSamples (track);
        if (len <= 1 || t.replacementRequested.load (std::memory_order_acquire)) return false;
        const auto st = getState (track);
        const auto req = getRequestedState (track);
        if (st == Recording || req == Recording || st == Overdubbing || req == Overdubbing) return false;

        const int newLen = juce::jmax (1, len / 2);
        const int cap = t.loopBuffer.getNumSamples();
        if (cap <= 0) return false;
        if (t.replacementBuffer.getNumSamples() < cap)
            t.replacementBuffer.setSize (2, cap, false, false, false);

        for (int ch = 0; ch < 2; ++ch)
        {
            const float* src = t.loopBuffer.getReadPointer (
                juce::jmin (ch, t.loopBuffer.getNumChannels() - 1));
            std::memcpy (t.replacementBuffer.getWritePointer (ch), src,
                         sizeof (float) * (size_t) newLen);
        }
        t.undoStack.clear();
        return publishReplacement (track, newLen);
    }

    // Backward-compatible single-track aliases (operate on the default track).
    void startRecording() { startRecording (defaultTrack); }
    void stopRecording() { stopRecording (defaultTrack); }
    void stopPlayback() { stopPlayback (defaultTrack); }
    void playLoop() { playLoop (defaultTrack); }
    void startOverdub() { startOverdub (defaultTrack); }
    void stopOverdub() { stopOverdub (defaultTrack); }
    void clearLoop() { clearLoop (defaultTrack); }
    void undoOverdub() { undoOverdub (defaultTrack); }
    void setVolume (float v) { setVolume (defaultTrack, v); }
    void setFeedback (float f) { setFeedback (defaultTrack, f); }
    void setReverse (bool r) { setReverse (defaultTrack, r); }
    void setLoopLengthBars (int bars) { setLoopLengthBars (defaultTrack, bars); }

    //── Audio-thread processing ─────────────────────────────────────────────
    // inL/inR: post-gain selected input samples for this block.
    // capturePtr: optional mono capture override; when null, inL/inR are used.
    // mainMix: first two channels are the main pad/seq/loop bus.
    void process (juce::AudioBuffer<float>& mainMix,
                  const float* inL, const float* inR,
                  const float* capturePtr, int numSamples) noexcept
    {
        if (numSamples <= 0 || maxSamples <= 0)
            return;

        const float* capL = capturePtr != nullptr ? capturePtr : inL;
        const float* capR = capturePtr != nullptr ? capturePtr : inR;

        for (int ti = 0; ti < activeTracks; ++ti)
        {
            auto& t = tracks[(size_t) ti];
            if (t.loopBuffer.getNumSamples() <= 0)
                continue;

            const int req = (int) t.requestedState.load (std::memory_order_acquire);

            // Undo/structural replacement: swap at block boundary.
            if (t.replacementRequested.load (std::memory_order_acquire))
            {
                const int len = juce::jlimit (0, t.loopBuffer.getNumSamples(),
                                              t.replacementLength.load (std::memory_order_relaxed));
                if (t.replacementBuffer.getNumSamples() >= len)
                {
                    for (int ch = 0; ch < 2; ++ch)
                        std::memcpy (t.loopBuffer.getWritePointer (ch),
                                     t.replacementBuffer.getReadPointer (ch),
                                     sizeof (float) * (size_t) len);
                }
                t.loopLength = juce::jmin (len, t.loopBuffer.getNumSamples());
                t.writePos = t.loopLength;
                if (t.playPos >= t.loopLength)
                    t.playPos = 0;
                t.publishedLoopLength.store (t.loopLength, std::memory_order_release);
                t.publishedWritePos.store (t.writePos, std::memory_order_relaxed);
                t.publishedPlayPos.store (t.playPos, std::memory_order_relaxed);
                t.replacementRequested.store (false, std::memory_order_release);
            }

            if (t.clearRequested.load (std::memory_order_relaxed))
            {
                t.clearRequested.store (false, std::memory_order_relaxed);
                t.overdubRequested.store (false, std::memory_order_relaxed);
                t.overdubActive.store (false, std::memory_order_relaxed);
                t.loopLength = 0;
                t.writePos = 0;
                t.playPos = 0;
                t.state = Idle;
                t.publishedState.store (Idle, std::memory_order_release);
                t.publishedLoopLength.store (0, std::memory_order_relaxed);
                t.publishedWritePos.store (0, std::memory_order_relaxed);
                t.publishedPlayPos.store (0, std::memory_order_relaxed);
                t.overdubActive.store (false, std::memory_order_relaxed);
            }

            int blockOffset = 0;
            int blockCount = numSamples;

            // Quantized stop while recording: stop at the exact sample boundary
            // instead of rounding to the start of the block.
            if (req == (int) Playing && t.state == Recording)
            {
                int sd = t.stopDelaySamples.load (std::memory_order_relaxed);
                if (sd > 0)
                {
                    if (sd >= blockCount)
                    {
                        t.stopDelaySamples.store (sd - blockCount, std::memory_order_relaxed);
                        processTrackOutput (t, mainMix, capL, capR, blockOffset, blockCount);
                        continue;
                    }
                    processTrackOutput (t, mainMix, capL, capR, blockOffset, sd);
                    blockOffset += sd;
                    blockCount -= sd;
                    t.stopDelaySamples.store (0, std::memory_order_relaxed);
                    if (blockCount <= 0)
                        continue;
                }
            }

            // Delayed start (count-in / quantize).  Keep the current transport
            // running during the count-in and switch at the exact sample.
            if (req == (int) Recording || req == (int) Playing || req == (int) Overdubbing)
            {
                int delay = t.startDelaySamples.load (std::memory_order_relaxed);
                if (delay > 0)
                {
                    if (delay >= blockCount)
                    {
                        t.startDelaySamples.store (delay - blockCount, std::memory_order_relaxed);
                        processTrackOutput (t, mainMix, capL, capR, blockOffset, blockCount);
                        continue;
                    }
                    processTrackOutput (t, mainMix, capL, capR, blockOffset, delay);
                    blockOffset += delay;
                    blockCount -= delay;
                    t.startDelaySamples.store (0, std::memory_order_relaxed);
                    if (blockCount <= 0)
                        continue;
                }
            }

            if (req != (int) t.state)
            {
                const State previousState = t.state;
                if (req == (int) Recording)
                {
                    t.state = Recording;
                    t.overdubRequested.store (false, std::memory_order_relaxed);
                    t.overdubActive.store (false, std::memory_order_relaxed);
                    t.writePos = 0;
                    t.playPos = 0;
                    t.loopLength = 0;
                    t.publishedLoopLength.store (0, std::memory_order_release);
                    t.publishedWritePos.store (0, std::memory_order_relaxed);
                    t.publishedPlayPos.store (0, std::memory_order_relaxed);
                    t.publishedState.store (Recording, std::memory_order_release);
                }
                else if (req == (int) Playing)
                {
                    t.stopDelaySamples.store (0, std::memory_order_relaxed);
                    if (t.state == Recording)
                    {
                        finishRecording (t);
                        if (t.loopLength > 0)
                        {
                            t.state = Playing;
                            t.publishedState.store (Playing, std::memory_order_release);
                            t.requestedState.store (Playing, std::memory_order_release);
                        }
                        else
                        {
                            t.state = Idle;
                            t.publishedState.store (Idle, std::memory_order_release);
                            t.requestedState.store (Idle, std::memory_order_release);
                        }
                    }
                    else
                    {
                        t.overdubRequested.store (false, std::memory_order_relaxed);
                        t.overdubActive.store (false, std::memory_order_relaxed);
                        if (t.loopLength > 0)
                        {
                            if (t.state == Stopped || t.state == Idle)
                                t.playPos = 0;
                            t.state = Playing;
                            t.publishedState.store (Playing, std::memory_order_release);
                            t.publishedPlayPos.store (t.playPos, std::memory_order_relaxed);
                        }
                        else
                        {
                            t.state = Idle;
                            t.publishedState.store (Idle, std::memory_order_release);
                        }
                    }
                }
                else if (req == (int) Overdubbing)
                {
                    if (t.loopLength > 0)
                    {
                        if (t.state == Recording)
                            finishRecording (t);
                        if (t.state == Stopped || t.state == Idle)
                            t.playPos = 0;
                        t.overdubRequested.store (true, std::memory_order_release);
                        t.overdubActive.store (true, std::memory_order_release);
                        t.state = Overdubbing;
                        t.publishedState.store (Overdubbing, std::memory_order_release);
                        t.requestedState.store (Overdubbing, std::memory_order_release);
                    }
                    else
                    {
                        t.overdubRequested.store (false, std::memory_order_relaxed);
                        t.overdubActive.store (false, std::memory_order_relaxed);
                        t.state = Idle;
                        t.publishedState.store (Idle, std::memory_order_release);
                    }
                }
                else if (req == (int) Stopped || req == (int) Idle)
                {
                    t.overdubRequested.store (false, std::memory_order_relaxed);
                    t.overdubActive.store (false, std::memory_order_relaxed);
                    if (t.state == Recording)
                    {
                        finishRecording (t);
                        t.state = t.loopLength > 0 ? Stopped : Idle;
                        t.publishedState.store (t.state, std::memory_order_release);
                        t.requestedState.store (t.state, std::memory_order_release);
                    }
                    else
                    {
                        t.state = (req == (int) Stopped && t.loopLength > 0) ? Stopped : Idle;
                        t.playPos = 0;
                        t.publishedState.store (t.state, std::memory_order_release);
                        t.publishedPlayPos.store (0, std::memory_order_relaxed);
                    }
                }

                if (previousState == Overdubbing && t.state != Overdubbing)
                    t.takeRevision.fetch_add (1, std::memory_order_release);
            }

            if (blockCount > 0)
                processTrackOutput (t, mainMix, capL, capR, blockOffset, blockCount);
        }

        // Free-running beat grid for message-thread quantization delays.
        if (! externalBeatPhase.load (std::memory_order_relaxed))
        {
            const double bpm = tempoBpm.load (std::memory_order_relaxed);
            beatPhase.store (beatPhase.load (std::memory_order_relaxed)
                                 + (double) numSamples * bpm / 60.0 / sampleRate,
                             std::memory_order_release);
        }
    }

    void process (juce::AudioBuffer<float>& mainMix,
                  const float* inL, const float* inR, int numSamples) noexcept
    {
        process (mainMix, inL, inR, nullptr, numSamples);
    }

    // ── Message-thread status / analysis ────────────────────────────────────
    int getState (int track) const noexcept
    {
        if (! isTrackAllocated (track)) return (int) Idle;
        return (int) tracks[(size_t) track].publishedState.load (std::memory_order_acquire);
    }

    State getTrackState (int track) const noexcept
    {
        return (State) getState (track);
    }

    int getRequestedState (int track) const noexcept
    {
        if (! isTrackAllocated (track)) return (int) Idle;
        return (int) tracks[(size_t) track].requestedState.load (std::memory_order_acquire);
    }

    int getLoopLengthSamples (int track) const noexcept
    {
        if (! isTrackAllocated (track)) return 0;
        return tracks[(size_t) track].publishedLoopLength.load (std::memory_order_acquire);
    }

    int getRecordedSamples (int track) const noexcept
    {
        if (! isTrackAllocated (track)) return 0;
        return tracks[(size_t) track].publishedWritePos.load (std::memory_order_relaxed);
    }

    int getPlayheadSamples (int track) const noexcept
    {
        if (! isTrackAllocated (track)) return 0;
        return tracks[(size_t) track].publishedPlayPos.load (std::memory_order_relaxed);
    }

    uint32_t getTakeRevision (int track) const noexcept
    {
        if (! isTrackAllocated (track)) return 0;
        return tracks[(size_t) track].takeRevision.load (std::memory_order_acquire);
    }

    double getSampleRate() const noexcept { return sampleRate; }

    bool isPrepared (int track) const noexcept
    {
        return isTrackAllocated (track) && tracks[(size_t) track].loopBuffer.getNumSamples() > 0;
    }

    bool hasLoop (int track) const noexcept
    {
        return isTrackAllocated (track) && getLoopLengthSamples (track) > 0;
    }

    bool isOverdubActive (int track) const noexcept
    {
        return isTrackAllocated (track)
            && tracks[(size_t) track].overdubActive.load (std::memory_order_acquire);
    }

    bool isOverdubRequested (int track) const noexcept
    {
        return isTrackAllocated (track)
            && tracks[(size_t) track].overdubRequested.load (std::memory_order_acquire);
    }

    bool canUndo (int track) const noexcept
    {
        return isTrackAllocated (track) && ! tracks[(size_t) track].undoStack.empty();
    }

    int getUndoCount (int track) const noexcept
    {
        return isTrackAllocated (track) ? (int) tracks[(size_t) track].undoStack.size() : 0;
    }

    // Message-thread snapshots (safe while not recording/overdubbing).
    void copyLoopMono (int track, std::vector<float>& out) const
    {
        out.clear();
        if (! isTrackAllocated (track)) return;
        const auto& t = tracks[(size_t) track];
        const int len = juce::jmin (getLoopLengthSamples (track), t.loopBuffer.getNumSamples());
        if (len <= 0 || t.loopBuffer.getNumChannels() <= 0) return;
        out.resize ((size_t) len);
        const float* l = t.loopBuffer.getReadPointer (0);
        const float* r = t.loopBuffer.getNumChannels() > 1 ? t.loopBuffer.getReadPointer (1) : l;
        for (int i = 0; i < len; ++i)
            out[(size_t) i] = 0.5f * (l[i] + r[i]);
    }

    void copyLoopMono (std::vector<float>& out) const { copyLoopMono (defaultTrack, out); }

    void copyLoopStereo (int track, juce::AudioBuffer<float>& out) const
    {
        out.setSize (0, 0);
        if (! isTrackAllocated (track)) return;
        const auto& t = tracks[(size_t) track];
        const int len = juce::jmin (getLoopLengthSamples (track), t.loopBuffer.getNumSamples());
        out.setSize (2, juce::jmax (0, len), false, false, false);
        if (len <= 0 || t.loopBuffer.getNumChannels() <= 0) return;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* src = t.loopBuffer.getReadPointer (
                juce::jmin (ch, t.loopBuffer.getNumChannels() - 1));
            std::memcpy (out.getWritePointer (ch), src, sizeof (float) * (size_t) len);
        }
    }

    void copyLoopStereo (juce::AudioBuffer<float>& out) const { copyLoopStereo (defaultTrack, out); }

    // Load a WAV into a track parked (Stopped), resampling if its source SR
    // differs from the device sample rate.  Message thread, engine idle only.
    void loadLoop (int track, const juce::AudioBuffer<float>& data,
                   double sourceSampleRate = 0.0, bool moveToEnd = false)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        t.state = Stopped;
        t.requestedState.store (Stopped, std::memory_order_release);
        t.clearRequested.store (false, std::memory_order_relaxed);
        t.overdubRequested.store (false, std::memory_order_relaxed);
        t.overdubActive.store (false, std::memory_order_relaxed);
        t.replacementRequested.store (false, std::memory_order_release);
        t.playPos = 0;
        t.startDelaySamples.store (0, std::memory_order_relaxed);
        t.stopDelaySamples.store (0, std::memory_order_relaxed);

        juce::AudioBuffer<float> converted;
        const juce::AudioBuffer<float>* src = &data;
        if (sourceSampleRate > 0.0 && sampleRate > 0.0
            && std::abs (sourceSampleRate - sampleRate) > 0.5
            && data.getNumSamples() > 0)
        {
            const double ratio = sourceSampleRate / sampleRate;
            const int newLen = juce::jlimit (1, maxSamples,
                (int) std::ceil ((double) data.getNumSamples() / ratio));
            converted.setSize (2, newLen);
            const int srcCh = data.getNumChannels();
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* in = data.getReadPointer (juce::jmin (ch, srcCh - 1));
                float* out = converted.getWritePointer (ch);
                for (int i = 0; i < newLen; ++i)
                {
                    const double pos = (double) i * (double) data.getNumSamples() / (double) newLen;
                    const int i0 = juce::jlimit (0, data.getNumSamples() - 1, (int) std::floor (pos));
                    const int i1 = juce::jlimit (0, data.getNumSamples() - 1, i0 + 1);
                    const float frac = (float) (pos - (double) i0);
                    out[i] = in[i0] + (in[i1] - in[i0]) * frac;
                }
            }
            src = &converted;
        }

        const int cap = t.loopBuffer.getNumSamples();
        const int len = juce::jlimit (0, cap, src->getNumSamples());
        const int srcCh = src->getNumChannels();
        if (len > 0 && srcCh > 0 && cap > 0)
        {
            const float* srcL = src->getReadPointer (0);
            const float* srcR = srcCh > 1 ? src->getReadPointer (1) : srcL;
            std::memcpy (t.loopBuffer.getWritePointer (0), srcL, sizeof (float) * (size_t) len);
            if (t.loopBuffer.getNumChannels() > 1)
                std::memcpy (t.loopBuffer.getWritePointer (1), srcR, sizeof (float) * (size_t) len);
        }

        t.loopLength = len;
        t.writePos = len;
        t.publishedLoopLength.store (len, std::memory_order_release);
        t.publishedWritePos.store (len, std::memory_order_relaxed);
        t.publishedPlayPos.store (0, std::memory_order_relaxed);
        t.state = len > 0 ? Stopped : Idle;
        t.publishedState.store (t.state, std::memory_order_release);
        t.undoStack.clear();
        if (moveToEnd)
            t.playPos = 0;
    }

    void loadLoop (const juce::AudioBuffer<float>& data) { loadLoop (defaultTrack, data); }

    void unloadLoop (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        t.state = Idle;
        t.requestedState.store (Idle, std::memory_order_release);
        t.clearRequested.store (false, std::memory_order_relaxed);
        t.overdubRequested.store (false, std::memory_order_relaxed);
        t.overdubActive.store (false, std::memory_order_relaxed);
        t.replacementRequested.store (false, std::memory_order_release);
        t.loopLength = 0;
        t.writePos = 0;
        t.playPos = 0;
        t.publishedLoopLength.store (0, std::memory_order_release);
        t.publishedWritePos.store (0, std::memory_order_relaxed);
        t.publishedPlayPos.store (0, std::memory_order_relaxed);
        t.publishedState.store (Idle, std::memory_order_release);
        t.undoStack.clear();
    }

    void unloadLoop() { unloadLoop (defaultTrack); }

    void stopAllTracks()
    {
        for (int i = 0; i < activeTracks; ++i)
        {
            auto& t = tracks[(size_t) i];
            t.overdubRequested.store (false, std::memory_order_relaxed);
            t.overdubActive.store (false, std::memory_order_relaxed);
            t.startDelaySamples.store (0, std::memory_order_relaxed);
            t.stopDelaySamples.store (0, std::memory_order_relaxed);
            if (t.replacementRequested.load (std::memory_order_acquire) == false)
                t.requestedState.store (Stopped, std::memory_order_release);
        }
    }

    void resetOverdubStates()
    {
        for (int i = 0; i < activeTracks; ++i)
        {
            auto& t = tracks[(size_t) i];
            t.overdubRequested.store (false, std::memory_order_relaxed);
            t.overdubActive.store (false, std::memory_order_relaxed);
        }
    }

    // Backward-compatible status aliases.
    int getState() const noexcept { return getState (defaultTrack); }
    int getRequestedState() const noexcept { return getRequestedState (defaultTrack); }
    int getLoopLengthSamples() const noexcept { return getLoopLengthSamples (defaultTrack); }
    int getRecordedSamples() const noexcept { return getRecordedSamples (defaultTrack); }
    int getPlayheadSamples() const noexcept { return getPlayheadSamples (defaultTrack); }
    uint32_t getTakeRevision() const noexcept { return getTakeRevision (defaultTrack); }
    bool isPrepared() const noexcept { return isPrepared (defaultTrack); }
    bool isOverdubActive() const noexcept { return isOverdubActive (defaultTrack); }
    bool isOverdubRequested() const noexcept { return isOverdubRequested (defaultTrack); }
    bool hasLoop() const noexcept { return hasLoop (defaultTrack); }
    bool canUndo() const noexcept { return canUndo (defaultTrack); }
    void copyLoopStereo (juce::AudioBuffer<float>& out, int track) const { copyLoopStereo (track, out); }

private:
    //==========================================================================
    // Publishes a replacement that has already been written into the track's
    // pre-allocated replacementBuffer.  Message thread only; the audio thread
    // consumes it at the next block boundary via the atomic handshake and never
    // waits for this writer.
    bool publishReplacement (int track, int newLen) noexcept
    {
        if (! isTrackAllocated (track) || newLen <= 0)
            return false;
        auto& t = tracks[(size_t) track];
        if (t.replacementRequested.load (std::memory_order_acquire))
            return false;
        t.replacementLength.store (newLen, std::memory_order_relaxed);
        t.replacementRequested.store (true, std::memory_order_release);
        return true;
    }

    void resetAllTracks()
    {
        for (int i = 0; i < kNumTracks; ++i)
        {
            auto& t = tracks[(size_t) i];
            t.writePos = 0;
            t.playPos = 0;
            t.loopLength = 0;
            t.state = Idle;
            t.undoStack.clear();
            t.requestedState.store (Idle, std::memory_order_release);
            t.publishedState.store (Idle, std::memory_order_release);
            t.overdubRequested.store (false, std::memory_order_relaxed);
            t.overdubActive.store (false, std::memory_order_relaxed);
            t.clearRequested.store (false, std::memory_order_relaxed);
            t.replacementRequested.store (false, std::memory_order_release);
            t.reverseRequested.store (false, std::memory_order_relaxed);
            t.takeRevision.store (0, std::memory_order_release);
            t.replacementLength.store (0, std::memory_order_relaxed);
            t.publishedLoopLength.store (0, std::memory_order_relaxed);
            t.publishedWritePos.store (0, std::memory_order_relaxed);
            t.publishedPlayPos.store (0, std::memory_order_relaxed);
            t.startDelaySamples.store (0, std::memory_order_relaxed);
            t.stopDelaySamples.store (0, std::memory_order_relaxed);
        }
    }

    int computeQuantizeDelaySamples() const noexcept
    {
        const auto mode = (QuantizeMode) quantizeMode.load (std::memory_order_relaxed);
        if (mode == QuantizeMode::Off) return 0;
        const double bpm = tempoBpm.load (std::memory_order_relaxed);
        if (bpm <= 0.0 || sampleRate <= 0.0) return 0;

        double gridBeats = 1.0;
        if (mode == QuantizeMode::Quarter) gridBeats = 0.25;
        else if (mode == QuantizeMode::Eighth) gridBeats = 0.125;

        const double phase = beatPhase.load (std::memory_order_acquire);
        const double gridSamples = gridBeats * 60.0 / bpm * sampleRate;
        double beatsUntil = gridBeats - std::fmod (phase, gridBeats);
        if (beatsUntil < 1.0e-6)
            beatsUntil = gridBeats;
        return juce::jmax (0, (int) std::round (beatsUntil * 60.0 / bpm * sampleRate));
    }

    int computeStartDelaySamples (int track, bool includeCountIn) const noexcept
    {
        if (! isTrackAllocated (track)) return 0;
        int delay = computeQuantizeDelaySamples();
        if (includeCountIn && countInEnabled.load (std::memory_order_relaxed))
        {
            const double bpm = tempoBpm.load (std::memory_order_relaxed);
            if (bpm > 0.0)
                delay += (int) std::round ((double) beatsPerBar.load (std::memory_order_relaxed)
                                           * 60.0 / bpm * sampleRate);
        }
        return delay;
    }

    void updateTargetForTrack (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        const int bars = t.loopBars.load (std::memory_order_relaxed);
        if (bars <= 0)
        {
            t.targetRecordSamples.store (0, std::memory_order_relaxed);
            return;
        }
        const double bpm = tempoBpm.load (std::memory_order_relaxed);
        const int bpb = beatsPerBar.load (std::memory_order_relaxed);
        const int target = bpm > 0.0 && sampleRate > 0.0
            ? (int) std::llround ((double) bars * bpb * 60.0 / bpm * sampleRate)
            : 0;
        t.targetRecordSamples.store (juce::jlimit (0, maxSamples, target), std::memory_order_relaxed);
    }

    void pushUndoBaseline (int track)
    {
        if (! isTrackAllocated (track)) return;
        auto& t = tracks[(size_t) track];
        const int len = getLoopLengthSamples (track);
        if (len <= 0 || t.loopBuffer.getNumChannels() <= 0) return;

        juce::AudioBuffer<float> snapshot;
        snapshot.setSize (2, len, false, false, false);
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* src = t.loopBuffer.getReadPointer (
                juce::jmin (ch, t.loopBuffer.getNumChannels() - 1));
            std::memcpy (snapshot.getWritePointer (ch), src, sizeof (float) * (size_t) len);
        }
        t.undoStack.push_back (std::move (snapshot));

        // Bound: max 4 snapshots per track and ~128 MB globally.
        constexpr size_t kMaxBytes = 128ull * 1024ull * 1024ull;
        auto bytesOf = [] (const juce::AudioBuffer<float>& b)
        {
            return (size_t) b.getNumSamples() * (size_t) juce::jmax (1, b.getNumChannels()) * sizeof (float);
        };
        while (t.undoStack.size() > 4)
            t.undoStack.erase (t.undoStack.begin());

        size_t total = 0;
        for (const auto& tr : tracks)
            for (const auto& snap : tr.undoStack)
                total += bytesOf (snap);
        while (total > kMaxBytes && ! t.undoStack.empty())
        {
            total -= bytesOf (t.undoStack.front());
            t.undoStack.erase (t.undoStack.begin());
        }
        if (total > kMaxBytes)
        {
            for (auto& tr : tracks)
            {
                if (&tr == &t) continue;
                while (! tr.undoStack.empty() && total > kMaxBytes)
                {
                    total -= bytesOf (tr.undoStack.front());
                    tr.undoStack.erase (tr.undoStack.begin());
                }
            }
        }
    }

    void finishRecording (LoopTrack& t) noexcept
    {
        const int len = juce::jlimit (0, t.loopBuffer.getNumSamples(), t.writePos);
        t.overdubRequested.store (false, std::memory_order_relaxed);
        t.overdubActive.store (false, std::memory_order_relaxed);
        t.loopLength = len;
        t.playPos = 0;
        t.publishedLoopLength.store (len, std::memory_order_release);
        t.publishedWritePos.store (len, std::memory_order_relaxed);
        t.publishedPlayPos.store (0, std::memory_order_relaxed);
        t.startDelaySamples.store (0, std::memory_order_relaxed);
        t.stopDelaySamples.store (0, std::memory_order_relaxed);

        if (len > 0)
        {
            const bool overdubAfter = ((AfterRecordMode) t.afterRecordMode.load (std::memory_order_relaxed))
                                          == AfterRecordMode::Overdub;
            t.state = overdubAfter ? Overdubbing : Playing;
            if (overdubAfter)
            {
                t.overdubRequested.store (true, std::memory_order_release);
                t.overdubActive.store (true, std::memory_order_release);
            }
            t.publishedState.store (t.state, std::memory_order_release);
            t.takeRevision.fetch_add (1, std::memory_order_release);
        }
        else
        {
            t.state = Idle;
            t.publishedState.store (Idle, std::memory_order_release);
        }
    }

    void processTrackOutput (LoopTrack& t, juce::AudioBuffer<float>& mainMix,
                             const float* inL, const float* inR,
                             int offset, int numSamples) noexcept
    {
        if (numSamples <= 0)
            return;

        if (t.state == Recording)
        {
            const int cap = t.loopBuffer.getNumSamples();
            int limit = cap;
            const int target = t.targetRecordSamples.load (std::memory_order_relaxed);
            if (target > 0)
                limit = juce::jmin (limit, target);

            int toWrite = juce::jmin (numSamples, juce::jmax (0, limit - t.writePos));
            if (toWrite > 0 && inL != nullptr)
            {
                float* dstL = t.loopBuffer.getWritePointer (0);
                float* dstR = t.loopBuffer.getNumChannels() > 1
                                ? t.loopBuffer.getWritePointer (1) : dstL;
                const bool hasR = inR != nullptr;
                const float* srcL = inL + offset;
                const float* srcR = hasR ? inR + offset : nullptr;
                for (int i = 0; i < toWrite; ++i)
                {
                    const float l = srcL[i];
                    dstL[t.writePos + i] = l;
                    dstR[t.writePos + i] = hasR ? srcR[i] : l;
                }
                t.writePos += toWrite;
            }

            t.publishedWritePos.store (t.writePos, std::memory_order_relaxed);
            t.overdubActive.store (false, std::memory_order_relaxed);

            const int targetNow = t.targetRecordSamples.load (std::memory_order_relaxed);
            if (t.writePos >= cap || (targetNow > 0 && t.writePos >= targetNow))
            {
                finishRecording (t);
                t.requestedState.store (t.state, std::memory_order_release);
            }
            return;
        }

        if ((t.state == Playing || t.state == Overdubbing) && t.loopLength > 0)
        {
            const float vol = t.volume.load (std::memory_order_relaxed);
            const float masterVol = masterVolume.load (std::memory_order_relaxed);
            const float fb = t.feedback.load (std::memory_order_relaxed);
            const bool reverse = t.reverseRequested.load (std::memory_order_relaxed);
            const bool overdubNow = t.state == Overdubbing;
            t.overdubActive.store (overdubNow, std::memory_order_release);

            float* srcL = t.loopBuffer.getWritePointer (0);
            float* srcR = t.loopBuffer.getNumChannels() > 1
                            ? t.loopBuffer.getWritePointer (1) : srcL;
            float* dstL = mainMix.getNumChannels() > 0
                              ? mainMix.getWritePointer (0) + offset : nullptr;
            float* dstR = mainMix.getNumChannels() > 1
                              ? mainMix.getWritePointer (1) + offset : dstL;

            int p = t.playPos;
            for (int i = 0; i < numSamples; ++i)
            {
                if (p >= t.loopLength) p = 0;
                if (p < 0) p = t.loopLength - 1;

                if (overdubNow && inL != nullptr)
                {
                    const float l = inL[offset + i];
                    const float r = inR != nullptr ? inR[offset + i] : l;
                    srcL[p] = srcL[p] * fb + l * vol;
                    if (t.loopBuffer.getNumChannels() > 1)
                        srcR[p] = srcR[p] * fb + r * vol;
                }

                if (vol > 0.0f && masterVol > 0.0f)
                {
                    const float outGain = vol * masterVol;
                    if (dstL != nullptr) dstL[i] += srcL[p] * outGain;
                    if (dstR != nullptr && t.loopBuffer.getNumChannels() > 1)
                        dstR[i] += srcR[p] * outGain;
                }

                if (reverse)
                {
                    if (--p < 0) p = t.loopLength - 1;
                }
                else
                {
                    if (++p >= t.loopLength) p = 0;
                }
            }
            t.playPos = p;
            t.publishedPlayPos.store (p, std::memory_order_relaxed);
            return;
        }

        t.overdubActive.store (false, std::memory_order_relaxed);
    }

    std::array<LoopTrack, kNumTracks> tracks;
    int    activeTracks = kNumTracks;
    int    defaultTrack = 0;
    int    maxSamples = 0;
    double sampleRate = 48000.0;
    double maxLoopSeconds = kMaxLoopSeconds;

    std::atomic<float>  masterVolume { 1.0f };
    std::atomic<double> tempoBpm { 120.0 };
    std::atomic<int>    beatsPerBar { 4 };
    std::atomic<int>    quantizeMode { 0 };
    std::atomic<bool>   countInEnabled { false };
    std::atomic<double> beatPhase { 0.0 };
    std::atomic<bool>   externalBeatPhase { false };
};
