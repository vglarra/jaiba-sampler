#pragma once

#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>
#include <juce_audio_basics/juce_audio_basics.h>

//==============================================================================
// Single stereo loop track for the Looper tab.
//
// Recording and playback are driven by an audio-thread state machine:
//   Idle -> Recording -> (Stop request) -> Playing -> ... -> Idle
// Message thread requests transitions through requestedState; the audio thread
// owns writePos/playPos/loopLength and publishes read-only snapshots through
// atomics.  The loop buffer itself is allocated once in prepare() (message
// thread, audio stopped) and is never resized from the audio callback.
//
// Input samples passed to process() are already post-gain.  Playback is added
// to the front two channels of the supplied main mix buffer (pads/seq bus).
//==============================================================================
class LooperEngine
{
public:
    enum State
    {
        Idle = 0,
        Recording = 1,
        Playing = 2
    };

    static constexpr double kMaxLoopSeconds = 120.0;

    LooperEngine() = default;

    // Called from MainComponent::prepareToPlay (audio stopped).  Allocates the
    // maximum loop storage for the current device sample rate.
    void prepare (double newSampleRate)
    {
        if (newSampleRate <= 0.0)
            newSampleRate = 48000.0;

        if (loopBuffer.getNumSamples() > 0
            && std::abs (sampleRate - newSampleRate) < 0.5)
            return;

        sampleRate = newSampleRate;
        maxSamples = juce::jmax (1, (int) std::ceil (kMaxLoopSeconds * sampleRate));
        loopBuffer.setSize (2, maxSamples, false, false, false);
        replacementBuffer.setSize (2, maxSamples, false, false, false);

        replacementRequested.store (false, std::memory_order_relaxed);
        replacementLength.store (0, std::memory_order_relaxed);
        state = Idle;
        writePos = 0;
        playPos = 0;
        loopLength = 0;
        clearRequested.store (false, std::memory_order_relaxed);
        overdubRequested.store (false, std::memory_order_relaxed);
        requestedState.store ((int) Idle, std::memory_order_release);
        publishedState.store ((int) Idle, std::memory_order_release);
        publishedLoopLength.store (0, std::memory_order_relaxed);
        publishedWritePos.store (0, std::memory_order_relaxed);
        publishedPlayPos.store (0, std::memory_order_relaxed);
        publishedTakeRevision.store (0, std::memory_order_release);
        publishedOverdub.store (false, std::memory_order_release);
    }

    // ---- message-thread transport requests --------------------------------
    void startRecording()
    {
        clearRequested.store (false, std::memory_order_relaxed);
        overdubRequested.store (false, std::memory_order_relaxed);
        requestedState.store ((int) Recording, std::memory_order_release);
    }

    // Stops recording; the audio thread finalises the loop and immediately
    // switches to auto-loop playback on the next block.
    void stopRecording()
    {
        overdubRequested.store (false, std::memory_order_relaxed);
        requestedState.store ((int) Playing, std::memory_order_release);
    }

    void stopPlayback()
    {
        overdubRequested.store (false, std::memory_order_relaxed);
        requestedState.store ((int) Idle, std::memory_order_release);
    }

    // Replays the existing loop from the start.
    void playLoop()
    {
        overdubRequested.store (false, std::memory_order_relaxed);
        if (getLoopLengthSamples() > 0)
            requestedState.store ((int) Playing, std::memory_order_release);
    }

    // Plays the existing loop and layers the incoming input samples into the
    // loop buffer at the playback position.  If the engine was parked, playback
    // starts from the beginning while overdubbing.
    void startOverdub()
    {
        if (getLoopLengthSamples() > 0)
        {
            clearRequested.store (false, std::memory_order_relaxed);
            overdubRequested.store (true, std::memory_order_release);
            requestedState.store ((int) Playing, std::memory_order_release);
        }
    }

    // Stops layering input; existing playback (if any) continues.
    void stopOverdub()
    {
        overdubRequested.store (false, std::memory_order_release);
    }

    void clearLoop()
    {
        overdubRequested.store (false, std::memory_order_relaxed);
        clearRequested.store (true, std::memory_order_relaxed);
        requestedState.store ((int) Idle, std::memory_order_release);
    }

    // Replace the live loop samples without changing the loop length/playback
    // position or take revision (used for Undo of an overdub phrase).  Safe
    // while Playing: the audio thread copies the prepared buffer at the start of
    // its next block, and this method waits briefly for that acknowledgement.
    // Message thread only; do not call while recording or overdubbing.
    bool replaceLoopSamples (const juce::AudioBuffer<float>& data)
    {
        if (! isPrepared() || data.getNumSamples() <= 0
            || data.getNumChannels() <= 0
            || getState() == Recording
            || getRequestedState() == Recording
            || overdubRequested.load (std::memory_order_relaxed))
            return false;

        const int len = juce::jlimit (0, loopBuffer.getNumSamples(),
                                      data.getNumSamples());
        const int srcCh = data.getNumChannels();

        for (int ch = 0; ch < 2; ++ch)
        {
            float* dst = replacementBuffer.getWritePointer (ch);
            const float* src = data.getReadPointer (juce::jmin (ch, srcCh - 1));
            std::memcpy (dst, src, sizeof (float) * (size_t) len);
        }

        replacementLength.store (len, std::memory_order_relaxed);
        replacementRequested.store (true, std::memory_order_release);

        // Audio callback runs every ~2 ms; wait for it to consume the request.
        for (int tries = 0; tries < 25; ++tries)
        {
            if (! replacementRequested.load (std::memory_order_acquire))
                return true;
            juce::Thread::sleep (2);
        }

        return ! replacementRequested.load (std::memory_order_acquire);
    }

    void setVolume (float v)
    {
        volume.store (juce::jlimit (0.0f, 1.0f, v), std::memory_order_relaxed);
    }

    // ---- audio-thread processing -------------------------------------------
    // inL/inR: post-gain selected-input samples for this block.
    // mainMix:  front two channels are the pad/seq main bus where loop playback is added.
    void process (juce::AudioBuffer<float>& mainMix,
                  const float* inL, const float* inR, int numSamples) noexcept
    {
        if (numSamples <= 0 || loopBuffer.getNumSamples() <= 0)
            return;

        // Undo/overdub-history replacement: swap in the prepared loop slice at
        // the block boundary, preserving the current playhead.
        if (replacementRequested.load (std::memory_order_acquire))
        {
            const int len = juce::jlimit (0, loopBuffer.getNumSamples(),
                                          replacementLength.load (std::memory_order_relaxed));
            const int chans = juce::jmin (2, loopBuffer.getNumChannels());

            for (int ch = 0; ch < chans; ++ch)
                std::memcpy (loopBuffer.getWritePointer (ch),
                             replacementBuffer.getReadPointer (ch),
                             sizeof (float) * (size_t) len);

            loopLength = len;
            writePos   = len;
            if (playPos >= loopLength)
                playPos = 0;

            publishedLoopLength.store (len, std::memory_order_release);
            publishedWritePos.store (len, std::memory_order_relaxed);
            publishedPlayPos.store (playPos, std::memory_order_relaxed);
            replacementRequested.store (false, std::memory_order_release);
        }

        const int req = requestedState.load (std::memory_order_acquire);
        const bool clearNow = clearRequested.load (std::memory_order_relaxed);

        if (clearNow)
        {
            clearRequested.store (false, std::memory_order_relaxed);
            overdubRequested.store (false, std::memory_order_relaxed);
            loopLength = 0;
            playPos = 0;
            writePos = 0;
            publishedLoopLength.store (0, std::memory_order_relaxed);
            publishedWritePos.store (0, std::memory_order_relaxed);
            publishedPlayPos.store (0, std::memory_order_relaxed);
        }

        if (req != (int) state)
        {
            if (req == (int) Recording)
            {
                state = Recording;
                overdubRequested.store (false, std::memory_order_relaxed);
                writePos = 0;
                playPos = 0;
                loopLength = 0;
                publishedLoopLength.store (0, std::memory_order_release);
                publishedWritePos.store (0, std::memory_order_relaxed);
                publishedPlayPos.store (0, std::memory_order_relaxed);
                publishedState.store ((int) Recording, std::memory_order_release);
            }
            else if (req == (int) Playing)
            {
                if (state == Recording)
                {
                    finishRecording();
                }
                else
                {
                    if (loopLength > 0)
                    {
                        state = Playing;
                        playPos = 0;
                        publishedPlayPos.store (0, std::memory_order_relaxed);
                        publishedState.store ((int) Playing, std::memory_order_release);
                    }
                    else
                    {
                        state = Idle;
                        publishedState.store ((int) Idle, std::memory_order_release);
                    }
                }
            }
            else
            {
                state = Idle;
                overdubRequested.store (false, std::memory_order_relaxed);
                publishedState.store ((int) Idle, std::memory_order_release);
            }
        }

        if (state == Recording)
        {
            const int cap = loopBuffer.getNumSamples();
            const int toWrite = juce::jmin (numSamples, cap - writePos);

            if (toWrite > 0 && inL != nullptr)
            {
                float* dstL = loopBuffer.getWritePointer (0);
                float* dstR = loopBuffer.getNumChannels() > 1
                                ? loopBuffer.getWritePointer (1) : dstL;
                const bool hasR = (inR != nullptr);

                for (int i = 0; i < toWrite; ++i)
                {
                    const float l = inL[i];
                    dstL[writePos + i] = l;
                    dstR[writePos + i] = hasR ? inR[i] : l;
                }

                writePos += toWrite;
            }

            publishedWritePos.store (writePos, std::memory_order_relaxed);
            publishedOverdub.store (false, std::memory_order_release);

            if (writePos >= cap)
                finishRecording();
        }
        else if (state == Playing && loopLength > 0)
        {
            const float vol = volume.load (std::memory_order_relaxed);
            const bool overdubNow = overdubRequested.load (std::memory_order_acquire);
            publishedOverdub.store (overdubNow, std::memory_order_release);

            float* srcL = loopBuffer.getWritePointer (0);
            float* srcR = loopBuffer.getNumChannels() > 1
                            ? loopBuffer.getWritePointer (1) : srcL;
            float* dstL = mainMix.getNumChannels() > 0 ? mainMix.getWritePointer (0) : nullptr;
            float* dstR = mainMix.getNumChannels() > 1 ? mainMix.getWritePointer (1) : dstL;
            int p = playPos;

            for (int i = 0; i < numSamples; ++i)
            {
                if (p >= loopLength)
                    p = 0;

                if (overdubNow && inL != nullptr)
                {
                    const float l = inL[i];
                    const float r = (inR != nullptr) ? inR[i] : l;
                    srcL[p] += l;
                    if (loopBuffer.getNumChannels() > 1)
                        srcR[p] += r;
                }

                if (vol > 0.0f)
                {
                    if (dstL != nullptr)
                        dstL[i] += srcL[p] * vol;
                    if (dstR != nullptr && loopBuffer.getNumChannels() > 1)
                        dstR[i] += srcR[p] * vol;
                }

                if (++p >= loopLength)
                    p = 0;
            }

            playPos = p;
            publishedPlayPos.store (playPos, std::memory_order_relaxed);
        }
        else
        {
            publishedOverdub.store (false, std::memory_order_release);
        }
    }

    // ---- message-thread status / analysis ----------------------------------
    int getRequestedState() const noexcept
    {
        return requestedState.load (std::memory_order_acquire);
    }

    int getState() const noexcept
    {
        return publishedState.load (std::memory_order_acquire);
    }

    int getLoopLengthSamples() const noexcept
    {
        return publishedLoopLength.load (std::memory_order_acquire);
    }

    int getRecordedSamples() const noexcept
    {
        return publishedWritePos.load (std::memory_order_relaxed);
    }

    int getPlayheadSamples() const noexcept
    {
        return publishedPlayPos.load (std::memory_order_relaxed);
    }

    int getTakeRevision() const noexcept
    {
        return publishedTakeRevision.load (std::memory_order_acquire);
    }

    double getSampleRate() const noexcept
    {
        return sampleRate;
    }

    bool isPrepared() const noexcept
    {
        return loopBuffer.getNumSamples() > 0;
    }

    bool isOverdubActive() const noexcept
    {
        return publishedOverdub.load (std::memory_order_acquire);
    }

    bool isOverdubRequested() const noexcept
    {
        return overdubRequested.load (std::memory_order_acquire);
    }

    // Copy the finished loop to a mono vector for tempo analysis.  Must only be
    // called on the message thread when not recording (audio thread is only
    // reading the loop for playback at this point).
    void copyLoopMono (std::vector<float>& out) const
    {
        const int len = juce::jmin (getLoopLengthSamples(), loopBuffer.getNumSamples());
        if (len <= 0 || loopBuffer.getNumChannels() <= 0)
        {
            out.clear();
            return;
        }

        out.resize ((size_t) len);
        const float* l = loopBuffer.getReadPointer (0);
        const float* r = loopBuffer.getNumChannels() > 1
                           ? loopBuffer.getReadPointer (1) : l;

        for (int i = 0; i < len; ++i)
            out[(size_t) i] = 0.5f * (l[i] + r[i]);
    }

    // Copy the finished loop as stereo for WAV saving / snapshots.  Message
    // thread only, while recording is stopped.
    void copyLoopStereo (juce::AudioBuffer<float>& out) const
    {
        const int len = juce::jmin (getLoopLengthSamples(), loopBuffer.getNumSamples());
        out.setSize (2, juce::jmax (0, len), false, false, false);
        if (len <= 0 || loopBuffer.getNumChannels() <= 0)
            return;

        for (int ch = 0; ch < 2; ++ch)
        {
            const float* src = loopBuffer.getReadPointer (
                juce::jmin (ch, loopBuffer.getNumChannels() - 1));
            std::memcpy (out.getWritePointer (ch), src,
                         sizeof (float) * (size_t) len);
        }
    }

    // Load an existing loop into the buffer parked (stopped) so Play can start
    // it.  Call ONLY on the message thread when the engine is Idle and the audio
    // thread is not touching the loop buffer.
    void loadLoop (const juce::AudioBuffer<float>& data)
    {
        state = Idle;
        requestedState.store ((int) Idle, std::memory_order_release);
        clearRequested.store (false, std::memory_order_relaxed);
        overdubRequested.store (false, std::memory_order_relaxed);
        publishedOverdub.store (false, std::memory_order_release);
        playPos = 0;

        const int cap = loopBuffer.getNumSamples();
        const int len = juce::jlimit (0, cap, data.getNumSamples());
        const int srcCh = data.getNumChannels();

        if (len > 0 && srcCh > 0 && loopBuffer.getNumChannels() > 0 && cap > 0)
        {
            const float* srcL = data.getReadPointer (0);
            const float* srcR = srcCh > 1 ? data.getReadPointer (1) : srcL;
            float* dstL = loopBuffer.getWritePointer (0);
            float* dstR = loopBuffer.getNumChannels() > 1
                            ? loopBuffer.getWritePointer (1) : dstL;
            std::memcpy (dstL, srcL, sizeof (float) * (size_t) len);
            std::memcpy (dstR, srcR, sizeof (float) * (size_t) len);
        }

        loopLength = len;
        writePos   = len;
        publishedLoopLength.store (len, std::memory_order_release);
        publishedWritePos.store (len, std::memory_order_relaxed);
        publishedPlayPos.store (0, std::memory_order_relaxed);
        publishedState.store ((int) Idle, std::memory_order_release);
    }

    // Unload the live loop (leave the buffer allocated, parked empty).
    // Same threading requirement as loadLoop().
    void unloadLoop()
    {
        state = Idle;
        requestedState.store ((int) Idle, std::memory_order_release);
        clearRequested.store (false, std::memory_order_relaxed);
        overdubRequested.store (false, std::memory_order_relaxed);
        publishedOverdub.store (false, std::memory_order_release);
        loopLength = 0;
        writePos   = 0;
        playPos    = 0;
        publishedLoopLength.store (0, std::memory_order_release);
        publishedWritePos.store (0, std::memory_order_relaxed);
        publishedPlayPos.store (0, std::memory_order_relaxed);
        publishedState.store ((int) Idle, std::memory_order_release);
    }

private:
    void finishRecording() noexcept
    {
        const int len = juce::jlimit (0, loopBuffer.getNumSamples(), writePos);
        overdubRequested.store (false, std::memory_order_relaxed);
        publishedOverdub.store (false, std::memory_order_release);
        loopLength = len;
        playPos = 0;
        publishedLoopLength.store (len, std::memory_order_release);
        publishedWritePos.store (len, std::memory_order_relaxed);
        publishedPlayPos.store (0, std::memory_order_relaxed);

        if (len > 0)
        {
            state = Playing;
            publishedState.store ((int) Playing, std::memory_order_release);
            publishedTakeRevision.fetch_add (1, std::memory_order_release);
        }
        else
        {
            state = Idle;
            publishedState.store ((int) Idle, std::memory_order_release);
        }
    }

    juce::AudioBuffer<float> loopBuffer;
    juce::AudioBuffer<float> replacementBuffer;
    double sampleRate = 48000.0;
    int    maxSamples = 0;

    // Audio-thread-only state (published for UI reading).
    State state = Idle;
    int   writePos = 0;
    int   playPos = 0;
    int   loopLength = 0;

    std::atomic<int>    requestedState { Idle };
    std::atomic<bool>   clearRequested { false };
    std::atomic<bool>   overdubRequested { false };
    std::atomic<bool>   replacementRequested { false };
    std::atomic<int>    replacementLength { 0 };

    std::atomic<int>    publishedState { Idle };
    std::atomic<int>    publishedLoopLength { 0 };
    std::atomic<int>    publishedWritePos { 0 };
    std::atomic<int>    publishedPlayPos { 0 };
    std::atomic<int>    publishedTakeRevision { 0 };
    std::atomic<bool>   publishedOverdub { false };
    std::atomic<float>  volume { 1.0f };
};
