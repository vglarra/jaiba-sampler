#pragma once

#include <array>
#include <memory>
#include <atomic>

#include "PadAudioEngine.h"
#include "MasterEq.h"
#include "PadSettings.h"

//==============================================================================
// PadManager — owns up to 16 PadAudioEngine instances and mixes them into one
// stereo output buffer.
//
// Responsibilities:
//   • Lifetime management of PadAudioEngines (index 0–15), lazily created.
//   • prepareToPlay / releaseResources delegation to each active engine.
//   • renderNextBlock: delegates to each engine, then applies master volume.
//   • Per-pad PadSettings array (serializable state for all 16 pads).
//   • Selected pad tracking (which pad the SampleCard UI is connected to).
//   • MIDI routing helper: findPadForMidiNote.
//   • Persistence: saveAllPads / loadAllPads.
//==============================================================================

class PadManager
{
public:
    static constexpr int kMaxPads       = 16;
    static constexpr int kNumGlobalPads = 5;   // persistent loop pads, survive bank switches

    //==========================================================================
    explicit PadManager(juce::AudioFormatManager& fmt)
        : formatManager(fmt)
    {
        // Initialise each PadSettings with its pad index.
        for (int i = 0; i < kMaxPads; ++i)
            padSettings[i].padIndex = i;

        // Global pad settings — indices 16-20 by convention.
        for (int i = 0; i < kNumGlobalPads; ++i)
        {
            globalSettings[i].padIndex = kMaxPads + i;
            // Default midiNote=60 would collide with kit pad defaults; disable until
            // explicitly configured via Transfer or GJM load.
            globalSettings[i].midiNote    = -1;
            globalSettings[i].midiChannel = -1;
        }

        // Create engine 0 immediately — it is always active.
        engines[0] = std::make_unique<PadAudioEngine>(fmt);
        // Engines 1–15 are created lazily on first getEngine() call.
        // Global engines are also created lazily.
    }

    ~PadManager() = default;

    //==========================================================================
    // AudioAppComponent delegation

    void prepareToPlay(int samplesPerBlockExpected, double sampleRate)
    {
        masterEq.prepare (sampleRate);
        // Cache for lazily-created engines that arrive after prepareToPlay.
        lastBlockSize  = samplesPerBlockExpected;
        lastSampleRate = sampleRate;

        for (auto& e : engines)
            if (e != nullptr)
                e->prepareToPlay(samplesPerBlockExpected, sampleRate);

        for (auto& e : globalEngines)
            if (e != nullptr)
                e->prepareToPlay(samplesPerBlockExpected, sampleRate);
    }

    void releaseResources()
    {
        for (auto& e : engines)
            if (e != nullptr)
                e->releaseResources();

        for (auto& e : globalEngines)
            if (e != nullptr)
                e->releaseResources();
    }

    // Render all active pads into outputBuffer, then apply master volume.
    void renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                         const juce::MidiBuffer& midiMessages,
                         int startSample, int numSamples)
    {
        // Choke pass: a note-on on a pad hard-stops every other pad in its group
        // before the note reaches any engine (e.g. closed hat chokes the open hat).
        for (const auto& meta : midiMessages)
        {
            const auto m = meta.getMessage();
            if (! m.isNoteOn()) continue;

            for (int padIdx = 0; padIdx < kMaxPads; ++padIdx)
            {
                const auto& ps = padSettings[padIdx];
                if (ps.midiNote < 0) continue;
                if (m.getNoteNumber() != ps.midiNote) continue;
                if (ps.midiChannel != 0 && ps.midiChannel != m.getChannel()) continue;
                chokeOthers (padIdx);
            }
        }

        for (int padIdx = 0; padIdx < kMaxPads; ++padIdx)
        {
            auto& e = engines[padIdx];
            if (e == nullptr)         continue;
            if (e->muteOutput.load()) continue;

            // Per-pad MIDI gate: a pad only reacts to its own assigned note /
            // channel.  A pad with no assignment (midiNote < 0) gets no notes,
            // so a note stolen by MIDI-learn reassignment can no longer leak
            // into this pad's synth (which still holds the sample for tapping).
            const auto& ps = padSettings[padIdx];
            padMidiScratch.clear();

            const bool assigned = (ps.midiNote >= 0 && ps.midiChannel >= 0);

            for (const auto& meta : midiMessages)
            {
                const auto m = meta.getMessage();
                if (m.isNoteOnOrOff())
                {
                    if (assigned
                        && m.getNoteNumber() == ps.midiNote
                        && (ps.midiChannel == 0 || ps.midiChannel == m.getChannel()))
                        padMidiScratch.addEvent (m, meta.samplePosition);
                }
                else
                {
                    // Non-note events (CC / aftertouch / pitch bend) still reach
                    // every pad, preserving the previous behaviour.
                    padMidiScratch.addEvent (m, meta.samplePosition);
                }
            }

            e->renderNextBlock(outputBuffer, padMidiScratch, startSample, numSamples);
        }

        // Global loop pads — rendered with an empty MIDI buffer since their note-on
        // is injected directly into their Synthesiser (not via the MIDI collector).
        {
            emptyMidiScratch.clear();
            for (int i = 0; i < kNumGlobalPads; ++i)
            {
                auto& e = globalEngines[i];
                if (e == nullptr)         continue;
                if (e->muteOutput.load()) continue;
                e->renderNextBlock(outputBuffer, emptyMidiScratch, startSample, numSamples);
            }
        }

        // Master EQ runs before the volume trim, so the knob stays a clean
        // output level and the EQ curve is independent of it.
        masterEq.process (outputBuffer, startSample, numSamples);

        // Apply master volume last — scales the fully mixed output.
        float mg = masterVolumeGain.load();
        if (mg != 1.0f)
            outputBuffer.applyGain(startSample, numSamples, mg);
    }

    //==========================================================================
    // Engine access

    // Returns engine[index], creating it lazily if needed.
    PadAudioEngine& getEngine(int index)
    {
        jassert(index >= 0 && index < kMaxPads);
        if (engines[index] == nullptr)
        {
            engines[index] = std::make_unique<PadAudioEngine>(formatManager);
            // Prepare the new engine if the audio device is already running.
            if (lastSampleRate > 0.0)
                engines[index]->prepareToPlay(lastBlockSize, lastSampleRate);
        }
        return *engines[index];
    }

    const PadAudioEngine& getEngine(int index) const
    {
        jassert(index >= 0 && index < kMaxPads);
        jassert(engines[index] != nullptr);
        return *engines[index];
    }

    bool hasEngine(int index) const
    {
        return index >= 0 && index < kMaxPads && engines[index] != nullptr;
    }

    //==========================================================================
    // Global engine access (indices 0..kNumGlobalPads-1)

    PadAudioEngine& getGlobalEngine(int index)
    {
        jassert(index >= 0 && index < kNumGlobalPads);
        if (globalEngines[index] == nullptr)
        {
            globalEngines[index] = std::make_unique<PadAudioEngine>(formatManager);
            if (lastSampleRate > 0.0)
                globalEngines[index]->prepareToPlay(lastBlockSize, lastSampleRate);
        }
        return *globalEngines[index];
    }

    const PadAudioEngine& getGlobalEngine(int index) const
    {
        jassert(index >= 0 && index < kNumGlobalPads);
        jassert(globalEngines[index] != nullptr);
        return *globalEngines[index];
    }

    bool hasGlobalEngine(int index) const
    {
        return index >= 0 && index < kNumGlobalPads && globalEngines[index] != nullptr;
    }

    //==========================================================================
    // Selected pad — which pad the SampleCard UI is currently connected to.

    int selectedPadIndex = 0;

    void selectPad(int index)
    {
        jassert(index >= 0 && index < kMaxPads);
        selectedPadIndex = index;
    }

    //==========================================================================
    // Settings access

    PadSettings& getSettings(int index)
    {
        jassert(index >= 0 && index < kMaxPads);
        return padSettings[index];
    }

    const PadSettings& getSettings(int index) const
    {
        jassert(index >= 0 && index < kMaxPads);
        return padSettings[index];
    }

    //==========================================================================
    // Global pad settings (public — MainComponent orchestrates complex sequences)
    PadSettings globalSettings[kNumGlobalPads];

    //==========================================================================
    // MIDI routing — find which pad is mapped to a given note+channel.
    // Returns pad index [0,15] or -1 if none match.
    int findPadForMidiNote(int note, int channel) const
    {
        for (int i = 0; i < kMaxPads; ++i)
        {
            if (padSettings[i].midiNote < 0 || padSettings[i].midiChannel < 0)
                continue;  // disabled
            if (padSettings[i].midiNote == note &&
                (padSettings[i].midiChannel == 0 || padSettings[i].midiChannel == channel))
                return i;
        }
        return -1;
    }

    //==========================================================================
    // Master volume — applied post-mix

    // Master-bus 3-band EQ (applied before the master volume).
    MasterEqProcessor& getMasterEq() { return masterEq; }

    void setMasterVolume(float gain)
    {
        masterVolumeGain.store(juce::jlimit(0.0f, 1.0f, gain));
    }

    float getMasterVolume() const { return masterVolumeGain.load(); }

    //==========================================================================
    // Panic — hard-stop all engines simultaneously

    void stopAllPads()
    {
        for (auto& e : engines)
        {
            if (e == nullptr) continue;
            e->clearActiveSoundFlags();
            e->forceStopAllVoices();
            e->allNotesOff(0, false);
        }
        // Global engines keep looping unless explicitly stopped by stopAllGlobalPads()
    }

    // Choke: hard-stop every other pad in the triggered pad's choke group.
    void chokeOthers (int padIndex)
    {
        if (padIndex < 0 || padIndex >= kMaxPads) return;
        const int group = padSettings[padIndex].chokeGroup;
        if (group == 0) return;

        for (int i = 0; i < kMaxPads; ++i)
        {
            if (i == padIndex) continue;
            if (padSettings[i].chokeGroup != group) continue;
            auto& e = engines[i];
            if (e == nullptr) continue;
            e->clearActiveSoundFlags();
            e->forceStopAllVoices();
        }
    }

    void stopAllGlobalPads()
    {
        for (auto& e : globalEngines)
        {
            if (e == nullptr) continue;
            e->muteOutput.store(true);
            e->clearActiveSoundFlags();
            e->forceStopAllVoices();
            e->allNotesOff(0, false);
            e->muteOutput.store(false);
        }
    }

    //==========================================================================
    // Persistence — read/write all 16 pad settings to a PropertiesFile.

    void saveAllPads(juce::PropertiesFile* props) const
    {
        if (props == nullptr) return;
        for (int i = 0; i < kMaxPads; ++i)
            padSettings[i].saveToProperties(props);
    }

    void loadAllPads(const juce::PropertiesFile* props)
    {
        if (props == nullptr) return;
        for (int i = 0; i < kMaxPads; ++i)
            padSettings[i].loadFromProperties(props);
    }

    //==========================================================================
    // Per-pad settings (public — MainComponent orchestrates complex sequences)
    PadSettings padSettings[kMaxPads];

private:
    juce::AudioFormatManager& formatManager;
    std::array<std::unique_ptr<PadAudioEngine>, kMaxPads>       engines;
    std::array<std::unique_ptr<PadAudioEngine>, kNumGlobalPads> globalEngines;
    std::atomic<float> masterVolumeGain { 0.7f };
    MasterEqProcessor  masterEq;

    // Cached audio device params for lazily-created engines.
    int    lastBlockSize  = 0;
    double lastSampleRate = 0.0;

    // Reused per-pad scratch buffers in renderNextBlock.
    juce::MidiBuffer padMidiScratch;
    juce::MidiBuffer emptyMidiScratch;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PadManager)
};
