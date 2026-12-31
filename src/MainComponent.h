#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <memory>
#include <vector>

#include "UIComponents.h"
#include "SampleCard.h"
#include "ConfigurationManager.h"
#include "MidiActivityLight.h"
#include "LoopingSampler.h"
#include "PadManager.h"
#include "PadGridView.h"
#include "GjmManager.h"
#include "SequencerEngine.h"
#include "GlobalLoopColumn.h"
#include "LevelMeter.h"
#include "FftVisualizerView.h"
#include "Theme.h"
#include "InputRecorder.h"
#include "MonitorRouting.h"
#include "LiveWaveform.h"
#include "LooperEngine.h"

class MainComponent : public juce::AudioAppComponent,
                      public juce::Button::Listener,
                      public juce::ChangeListener,
                      public juce::MidiInputCallback,
                      public juce::Slider::Listener,
                      public MidiSelectorComponent::OwnerInterface,
                      public MappingComponent::OwnerInterface,
                      public SampleCard::Listener  // Add this
{
public:
    MainComponent();
    ~MainComponent() override;

    //==============================================================================
    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill) override;
    void releaseResources() override;

    //==============================================================================
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;

    //==============================================================================
    void buttonClicked(juce::Button* button) override;
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) override;
    void sliderValueChanged(juce::Slider* slider) override;
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

    //==============================================================================
    // SampleListModel access methods
    int getSamplesCount() const { return pad().samples.size(); }
    juce::String getSampleName(int index) const
    {
        if (index >= 0 && index < pad().samples.size())
            return pad().samples[index]->name;
        return juce::String();
    }
    int getSampleLowNote(int index) const
    {
        if (index >= 0 && index < pad().samples.size())
            return pad().samples[index]->lowNote;
        return 0;
    }
    int getSampleHighNote(int index) const
    {
        if (index >= 0 && index < pad().samples.size())
            return pad().samples[index]->highNote;
        return 0;
    }
    int getSampleRootNote(int index) const
    {
        if (index >= 0 && index < pad().samples.size())
            return pad().samples[index]->rootNote;
        return 0;
    }
    int getSelectedSampleIndex() const { return pad().selectedSampleIndex; }
    void setSelectedSampleIndex(int index)
    {
        pad().selectedSampleIndex = index;
        updateMappingUI();
    }

    // Called by Main.cpp closeButtonPressed — shows save-before-close dialog if needed.
    void requestQuit();

private:
    //==============================================================================
    // Snapshot of all SampleCard settings captured just before a Trim write begins.
    // Passed to loadSampleFileAsync so the trimmed file inherits everything except
    // start/end points (which reset to 0/full since the file length changes).
    // Must be declared before loadSampleFileAsync which uses it as a default parameter.
    struct TrimSettingsSnapshot
    {
        bool valid = false;

        // Pitch
        int    pitchCents      = 0;
        int    basePitchOffset = 0;
        int    centerPitchCents = 0;
        bool   tuneApplied      = false;
        bool   pitchManual      = false;
        double baseTuningHz    = 440.0;
        int    pitchStepCents  = 100;
        juce::String detectedNoteName;
        double       detectedFreqHz = 0.0;

        // Playback modes
        bool loopEnabled    = false;
        bool oneShotEnabled = false;
        bool reverseEnabled = false;
        bool bounceEnabled  = false;

        // Volume
        float volumeLevel  = 1.0f;
        float metronomeVolume = 0.5f;   // per-pad Rec-tab metronome level

        // Normalize
        bool  normEnabled  = false;
        float normTargetDb = -6.0f;

        // ADSR
        bool  adsrEnabled  = false;
        float adsrAttackMs = 0.0f;
        float adsrDecayMs  = 0.0f;
        float adsrSustain  = 1.0f;
        float adsrReleaseMs= 0.0f;

        // EQ
        bool  eqEnabled = false;
        float eq1Freq = 100.0f, eq1Gain = 0.0f, eq1Q = 1.0f; int eq1Mode = 2;
        float eq2Freq = 500.0f, eq2Gain = 0.0f, eq2Q = 1.0f; int eq2Mode = 2;
        float eq3Freq = 8000.0f,eq3Gain = 0.0f, eq3Q = 1.0f; int eq3Mode = 2;
        float padGain = 1.0f;

        // Transient
        bool  transientDetectionEnabled = true;
        float transientThreshold        = 4.0f;

        // Grid
        bool gridSnapEnabled    = false;
        int  gridResolutionIndex= 5;

        // MIDI routing
        int midiNote    = 60;
        int midiChannel = 1;

        // Start / end markers — restored for kit loads; trim loads leave at defaults (0.0 / -1.0)
        double startPointSeconds = 0.0;
        double endPointSeconds   = -1.0;
    };

    //==============================================================================
    // Sample loading and management
    void loadSampleFile(const juce::File& file);
    // deferTransients=true during Prev/Next navigation: skips detectTransients() on the
    // message thread and fires it via transientDetectionTimer 800ms after navigation stops.
    // trimSnapshot: when valid=true, restore all settings from snapshot instead of config lookup.
    // Full form: takes an explicit settings snapshot (trim / kit / GJM loads).
    void loadSampleFileAsync(const juce::File& file, bool autoPlay, bool resetZoom,
                             bool deferTransients, TrimSettingsSnapshot trimSnapshot,
                             bool preserveManualPitch = false);
    // Convenience overload with an all-defaults snapshot. Declared as a separate
    // overload instead of a `= {}` default argument because GCC rejects a
    // braced-init-list default for a type whose default member initializers are
    // not yet usable while still inside its enclosing class definition.
    void loadSampleFileAsync(const juce::File& file, bool autoPlay = true, bool resetZoom = false,
                             bool deferTransients = false);
    // Loads a sample into a specific pad engine WITHOUT touching the SampleCard UI.
    // Used at startup to restore all saved pads into RAM so pad switching is instant.
    void preloadPadEngineAsync(int padIdx, juce::File file, PadSettings settings);
    void preloadGlobalPadEngineAsync(int globalPadIdx, juce::File file, PadSettings settings);
    void updateSamplerSounds();

    // Audio device management
    void showAudioDeviceSettings();
    void updateDeviceInfo();
    void saveAudioSettings();
    void loadAudioSettings();

    // MIDI device management
    void showMidiDeviceSettings();
    void updateMidiDeviceList();

    // Sine wave test
    void toggleSineWave();

    // Multi-sample mapping interface
    void showMappingInterface();
    void addSampleToMap();
    void removeSelectedSample();
    void clearAllSamples();
    void updateMappingUI();

    //==============================================================================
    // Panic reset — hard-cuts all audio immediately
    void performPanicReset();

    //==============================================================================
    // Trim — writes a new WAV containing only the Start-to-End region.
    // Validates, shows confirmation dialog, writes on background thread, then loads.
    void performTrimAsync();

    // Slice — splits the current pad's sample across pads at its transients.
    void sliceSampleAcrossPads();
    void resetSliceAction();

    // Scale — throws a musical scale across chosen pads from the current sample.
    void scaleSampleAcrossPads();
    void applyScaleToPads (int scaleType, int sourcePad, const juce::File& file,
                           juce::uint32 padMask);
    void showScalePadPicker (int scaleType, int sourcePad, const juce::File& file);
    void autoClearScaleStateForFile (const juce::File& file);
    void clearSpreadState();

    // Shuffle — randomly reorders the 16 kit pads (with confirmation).
    void shufflePadsAction();

    //==============================================================================
    // Normalize — delegates to pad().computeNormGainFromAudio()
    float computeNormGainFromAudio(float targetDb) const
    {
        return pad().computeNormGainFromAudio(targetDb);
    }

    //==============================================================================
    // Playhead — called 60fps from SampleCard's PlayheadTimer.
    // Iterates voices, reads playheadPositionAtomic / totalSamplesAtomic (both atomic),
    // returns normalized [0,1] position or -1.0 when no voice is active.
    double getPlayheadPositionNormalized()
    {
        return pad().getPlayheadPositionNormalized();
    }

    //==============================================================================
    // Navigation optimizations
    // Flushes the deferred save (called 500ms after last navigation press stops).
    void flushNavigationSave();
    // Runs transient detection on the current sample (called 800ms after navigation stops).
    void runDeferredTransientDetection();

    bool hasAnySamplesLoaded() const;
    void showSettingsMenu();
    // Re-fit the top-level window to the current display after an HDMI/panel
    // resolution change that the window manager did not propagate (recovers the
    // native title bar with CPU status + window buttons and the OS top panel).
    void refitWindowToScreen();
    void insetWindow();
    void toggleFullscreen();
    void applyFullscreen (bool on);

    // ===== UI theme (Dark / Terminal Green) =====
    void applyUiTheme (UiTheme theme);
    UiTheme currentUiTheme() const { return uiTheme; }
    void showKitMenu();
    void newKitAction();
    void clearBankKitAction();       // confirm + wipe only the current bank's kit
    void clearCurrentBankKit();      // worker for clearBankKitAction() — no confirmation
    void dumpPadSamplesAction();     // export each loaded kit pad's sample to a WAV
    void clearEngineAudio (PadAudioEngine& engine);   // stop + empty one pad engine
    void clearAllPadsForNewKit();
    void saveKitToFile   (const juce::File& file);
    void loadKitFromFile (const juce::File& file);
    void navigateKit     (int direction);   // -1 = prev, +1 = next .jai in same folder

    // GJM — Global Jaiba Map (16-bank manifest)
    void loadGjmFromFile  (const juce::File& file);
    void saveGjmToFile    (const juce::File& file);
    void switchGjmBank    (int bankIdx);   // 0-based; instant swap + async audio pre-warm
    void finishGjmLoad    ();             // called on message thread after background parse
    void updateGjmUI      ();
    juce::String activeBankNameSuffix() const;   // "kit name" / "no_name" / "empty" for the active bank
    void markKitDirty ();                        // flag unsaved edits to the active bank's kit + refresh UI

    // ---- Session tempo sources ("songs", D4/D9) --------------------------------
    void markSessionDirty ();                    // flag a session-level change + refresh UI
    double activeBankTempo() const;              // BPM for the active bank's tempo source
    void applyActiveTempo ();                    // resolve + push it into the live clock
    void refreshSeqTempoUI ();                   // rebuild the Seq tab's tempo-source selector
    void setActiveBankTempoGroup (int group);    // kKitTempo, or a tempoSources index
    void addTempoSource (const juce::String& name);
    juce::String nextSongName() const;
    void promptForNewSong ();
    void promptRenameSong ();
    void promptDeleteSong ();

    // ---- Sequencer playback pool (D7) ---------------------------------------
    void publishSeqPattern ();                   // snapshot the live pattern for the audio thread
    bool captureTrackFromPad (int trackIdx);     // snapshot a pad's sound into a track
    void reconcileTrackSounds ();                // adopt pad buffers for stored-but-unloaded tracks
    void startSequencer ();
    void stopSequencer ();
    void setActiveSlot (int slotIdx);              // save current slot, switch the live pattern to another
    void triggerSlot (int slotIdx);                // perform: switch groove (and tempo) live
    void beginSequencerRecording ();               // start the transport + capture (after any count-in)
    void refreshSlotLauncher ();                   // update the launcher's empty/filled/active/playing states
    void duplicateActiveSlot ();                   // copy the active slot into the next empty slot
    void pushSeqUndo ();                           // snapshot the active slot's pattern for undo
    void undoSeq ();                               // restore the last pattern snapshot
    void rebuildLayeredPattern ();                 // merge all playing slots into one pattern and publish
    void toggleSlotInSong (int slotIdx);           // add/remove a slot from the song
    void playSong ();                              // start playing the song from the top
    void adoptSongSlot (int entryIdx);             // switch the Seq tab + sounds to a song entry
    void queueNextSongEntry (int nextIdx, int currentLoops);   // queue the next entry's pattern for a loop-boundary swap
    void songTimerCallback ();                     // advance the song when the current entry finishes
    void syncSongOrderToLauncher ();               // push the song's slot order to the launcher
    void applySeqOptions ();                     // session click-sync + sequencer master level
    void setSeqSyncEnabled (bool on);
    void setSeqMasterVolume (float volume);
    void setClickTimeSig (int num, int den);     // pattern's signature (grid + accent)
    void refreshSeqTracksFromPad (int padIndex);   // LINKED tracks captured from a pad follow it
    bool ensureSeqTrackSound (int trackIdx);       // capture/adopt a track's sound if it can
    void retrySeqTrackCapture (int padIdx);        // called once a pad's sample is decoded
    void decodeTrackSoundFromFile (int trackIdx);  // decode a detached track's own file (async)
    std::array<bool, SeqPattern::kTracks> seqTrackDecoding {};   // guards the async decode above
    void enterTrackEdit (int trackIdx);            // borrow pad N to edit a track's sound in the card
    void applyTrackEdit ();                        // commit the card back to the track, restore pad
    void cancelTrackEdit ();                       // discard the edit, restore pad
    void restoreBorrowedTrackPad ();               // put the borrowed pad back the way it was
    void refreshTrackEditSound ();                 // live-recapture a changed sample into the edited track
    void handleSeqTrackAction (int trackIdx, SeqTrackAction action);
    void loadSampleIntoTrack (int trackIdx);
    void pushTrackToPad (int trackIdx, int padIdx);
    void eraseSequencerHitsAction ();            // confirm, then drop the steps only
    void eraseSequencerHits ();
    void clearSequencerAction ();                // confirm, then wipe the pattern
    void clearSequencer ();
    void resetTracksFromPadsAction ();           // confirm, then clear tracks + recapture from pads
    void resetTracksFromPads ();
    void applyClickSettings ();                  // push the active pattern's signature out

    // ---- Live capture (Record mode, Phase 3c) --------------------------------
    // The audio thread timestamps incoming note-ons into a lock-free ring; the
    // message thread maps note -> pad and writes them into the pattern.  Keeping
    // the pad lookup off the audio thread avoids racing padSettings.
    //
    // `gate` carries a note's held length in ticks (0 until its note-off arrives),
    // so a hit plays back for the length it was actually played, not a fixed step.
    struct SeqCaptureEvent
    {
        int   note     = 0;
        int   channel  = 1;
        int   tick     = 0;     // raw note-on tick (what the hit is keyed to)
        float velocity = 0.8f;
        int   gate     = 0;     // held length in ticks; 0 = unknown
    };

    static constexpr int kCaptureCapacity = 256;
    std::array<SeqCaptureEvent, kCaptureCapacity> captureRing {};
    std::atomic<int> captureWrite { 0 };
    std::atomic<int> captureRead  { 0 };

    // Audio-thread-only note-on/note-off pairing.  Holds the note-on tick of each
    // currently-held note so a note-off (possibly several blocks later) can measure
    // how long the note was held.  Only touched inside getNextAudioBlock's capture
    // path, so it needs no locking.
    struct PendingSeqNote
    {
        int   note     = -1;
        int   channel  = 1;
        int   tick     = 0;
        float velocity = 0.8f;
        bool  active   = false;
    };
    static constexpr int kMaxPendingSeqNotes = 32;
    std::array<PendingSeqNote, kMaxPendingSeqNotes> pendingSeqNotes {};

    void pushSeqCapture (const SeqCaptureEvent& e) noexcept;   // audio thread
    bool popSeqCapture  (SeqCaptureEvent& out) noexcept;       // message thread
    void drainSeqCapture ();
    void applySeqMode ();                        // react to Live/Record/Arrange changes

    class CaptureDrainTimer : public juce::Timer
    {
    public:
        explicit CaptureDrainTimer (MainComponent& o) : owner (o) {}
        void timerCallback() override { owner.drainSeqCapture(); }
    private:
        MainComponent& owner;
    };
    CaptureDrainTimer captureTimer { *this };
    bool seqRecordingActive = false;

    void saveSessionAction (bool forceDialog);
    void loadSessionAction ();
    void saveBankKitAction (bool forceDialog);   // false = overwrite the bank's .jai, true = pick a new one
    void loadBankKitAction ();
    TrimSettingsSnapshot padSettingsToSnapshot (const PadSettings& ps) const;

    // Push EQ coefficients, pad gain and normalize gain from `ps` into `engine`.
    // Must be called whenever a pad's sound is (re)installed or the pad becomes the
    // active one — otherwise the engine keeps the previous pad's EQ/norm and the
    // saved values only "appear" after the user toggles the EQ/norm button.
    void applyAudioSettingsToEngine (PadAudioEngine& engine, const PadSettings& ps);
    void scanCurrentFolderForAudioFiles();
    void navigateToFile(int index);
    void loadNextSample();
    void loadPrevSample();
    
    //==============================================================================
    // SampleCard::Listener implementation
    void midiNoteChanged(int newNote) override;
    void midiChannelChanged(int newChannel) override;
    void learningModeChanged(bool isLearning) override;
    void pitchOffsetChanged(int pitchOffset) override;
    void volumeChanged(float volume) override;
    void startPointChanged(double startPointSeconds) override;
    void endPointChanged(double endPointSeconds) override;
    void loopEnabledChanged(bool isLooping) override;
    void freezeChanged(bool isFrozen) override;
    void gridSnapChanged(bool isEnabled) override;
    void gridResolutionChanged(int index) override;
    void detectedNoteChanged(const juce::String& noteName, double freqHz) override;
    void transientDetectionEnabledChanged(bool enabled) override;
    void oneShotEnabledChanged(bool enabled) override;
    void reverseEnabledChanged(bool enabled) override;
    void bounceEnabledChanged(bool enabled) override;
    void mnFreezeEnabledChanged(bool enabled) override;
    void chokeGroupChanged(int group) override;
    void pitchStepCentsChanged(int cents) override;
    void adsrParamsChanged(bool enabled, float attackMs, float decayMs, float sustain, float releaseMs) override;
    void activeTabChanged(int tabIndex) override;
    void eqParamsChanged(bool enabled,
                         float f1, float g1, float q1,
                         float f2, float g2, float q2,
                         float f3, float g3, float q3) override;
    void eqFilterModesChanged(int mode1, int mode2, int mode3) override;
    void fxParamsChanged() override;
    void keysEnabledChanged(bool enabled) override;
    void normChanged(bool enabled, float targetDb) override;
    void padGainChanged(float gain) override;
    void panChanged(float pan) override;
    void beginRecording(int inputSourceId) override;
    void proceedWithRecording(int inputSourceId, int targetPadIndex);
    void endRecording() override;
    void inputSourceChanged(int inputSourceId) override;
    void inputGainChanged(float gainDb) override;
    void monitorChanged(bool on) override;
    void monitorRouteChanged(int routeId) override;
    void monitorVolumeChanged(float volume) override;
    void metronomeStandaloneChanged (bool on, double bpm) override;
    void metronomeVolumeChanged     (float vol) override;
    void dropTargetPad(int padIndex) override;
    void dropTargetPadWithCallback(int padIndex, std::function<void()> onDropComplete);
    void executeDropPad(int padIdx);  // runs the actual drop after file-disposition dialogs

    // Looper tab (4 stereo loop tracks; selected track is used by transport).
    void looperStartRequested() override;
    void looperStopRequested() override;
    void looperPlayRequested() override;
    void looperOverdubRequested() override;
    void looperUndoRequested() override;
    void looperClearRequested() override;
    void looperVolumeChanged(float volume) override;
    void looperSourceChanged(int mode) override;
    void looperStoreRequested() override;
    void looperLoadRequested(int kind, int index) override;
    void looperLoopSelected(int kind, int index) override;
    void looperDeleteRequested(int kind, int index) override;
    void updateLooperUi();
    void applyLooperTempo(double bpm);
    void confirmTapTempo();
    double computeTapTempoBpm() const noexcept;

    // New multi-track UI callbacks (SampleCard::Listener overrides).
    void looperTrackSelected(int track) override;
    void looperFeedbackChanged(float feedback) override;
    void looperReverseRequested(bool reverse) override;
    void looperDoubleLengthRequested() override;
    void looperHalfLengthRequested() override;
    void looperQuantizeChanged(bool enabled) override;
    void looperQuantizeModeChanged(int mode) override;
    void looperCountInChanged(bool enabled) override;
    void looperLengthBarsChanged(int bars) override;
    void looperTrackRecordRequested(int track) override;
    void looperTrackOverdubRequested(int track) override;
    void looperTrackPlayRequested(int track) override;
    void looperTrackStopRequested(int track) override;
    void looperTrackVolumeChanged(int track, float volume) override;
    void looperTrackFeedbackChanged(int track, float feedback) override;
    void looperTrackReverseChanged(int track, bool reverse) override;
    void looperTrackDoubleRequested(int track) override;
    void looperTrackHalfRequested(int track) override;
    void looperClearTrackRequested(int track) override;
    void looperClearAllRequested() override;
    void looperTapTempoRequested() override;
    void looperBpmNudgeRequested(int delta) override;
    void looperMidiChannelChanged(int channel) override;
    void looperKnobModeChanged(bool looperMode);
    void handleLooperMidiMessage(const juce::MidiMessage& message);

    // Looper per-bank temp/named loop persistence + loading.
    juce::File ensureBankLooperKitFile(int bankIdx);
    bool writeBankLooperMetadata(int bankIdx);
    void saveLooperTempSnapshot(const juce::AudioBuffer<float>& snapshot, double sr,
                                int bankIdx, int sourceMode, double bpm);
    void saveLooperTempSnapshots(const std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks>& snapshots,
                                 double sr, int bankIdx, int sourceMode, double bpm);
    void saveLooperTempForTake(const juce::AudioBuffer<float>& snapshot, double sr);
    void saveLooperTempForTake(const std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks>& snapshots,
                               double sr);
    void loadBankLoopNow(int bankIdx);
    void requestBankLoopLoad(int bankIdx);
    void processPendingLooperLoad();
    void clearLiveLooperInfo();
    void promptStoreLoop();
    void storeCurrentLoop(const juce::String& name, int targetBank);
    void promptDeleteLoop(int kind, int index);
    void deleteNamedLoop(int bankIdx, int index);
    void pushLooperUndoBaseline();
    void clearLooperUndoHistory();

    static constexpr int kLooperMidiDefaultChannel = 16;
    juce::String looperRelativePath(const juce::File& file, const juce::File& kitFile) const;
    juce::File looperResolvePath(const juce::String& path, const juce::File& kitFile) const;
    void recomputeLooperPeaks(int track);
    void refreshLooperPeaksIfDirty();
    int getLooperMasterTrack() const noexcept;
    bool isLooperTransportIdle() const noexcept;
    void saveLooperTempFromEngine (int bankIdx, double bpm);

    struct LooperHistoryEntry
    {
        juce::AudioBuffer<float> audio;
        double bpm = 0.0;
    };
    std::vector<LooperHistoryEntry> looperUndoStack; // legacy, unused
    juce::AudioBuffer<float> looperOverdubBaseline;  // legacy, unused
    double looperOverdubBaselineBpm = 0.0;           // legacy, unused
    bool   looperOverdubBaselineValid = false;       // legacy, unused

    //==============================================================================
    // MIDI Learn handling
    void handleMidiLearn(int noteNumber, int channel);

    //==============================================================================
    // Draggable label for base tuning frequency (400–480 Hz, default 440 Hz).
    // Drag up = increase Hz, drag down = decrease Hz.
    // Hold Shift while dragging for coarser 1.0 Hz steps (default 0.1 Hz).
    class DraggableHzLabel : public juce::Label
    {
    public:
        std::function<void(double newHz)> onHzChanged;
        std::function<void()>            onDragFinished;
        std::function<void()>            onDoubleClick;

        void mouseEnter(const juce::MouseEvent&) override
        { isHovered = true; setMouseCursor(juce::MouseCursor::UpDownResizeCursor); repaint(); }
        void mouseExit(const juce::MouseEvent&) override
        { isHovered = false; setMouseCursor(juce::MouseCursor::NormalCursor); repaint(); }

        void mouseDown(const juce::MouseEvent& e) override
        { dragStartY = e.getScreenPosition().y; hzAtDragStart = currentHz; isDragging = true; repaint(); }

        void mouseDrag(const juce::MouseEvent& e) override
        {
            int deltaY = dragStartY - e.getScreenPosition().y;
            double step = e.mods.isShiftDown() ? 1.0 : 0.1;
            double raw  = hzAtDragStart + deltaY * step;
            currentHz   = juce::jlimit(400.0, 480.0, std::round(raw / step) * step);
            updateHzDisplay();
            if (onHzChanged) onHzChanged(currentHz);
        }

        void mouseUp(const juce::MouseEvent& e) override
        {
            // Two quick taps at (nearly) the same spot snap back to A4 = 440 Hz.
            const juce::int64 now = juce::Time::currentTimeMillis();
            if (lastTapTime > 0 && now - lastTapTime < 350
                && std::abs (e.getScreenPosition().y - lastTapY) < 10)
            {
                lastTapTime = 0;
                setHz (440.0);
                if (onHzChanged) onHzChanged (currentHz);
                if (onDragFinished) onDragFinished();
                isDragging = false;
                repaint();
                return;
            }
            lastTapTime = now;
            lastTapY    = e.getScreenPosition().y;

            int deltaY = dragStartY - e.getScreenPosition().y;
            double step = e.mods.isShiftDown() ? 1.0 : 0.1;
            double raw  = hzAtDragStart + deltaY * step;
            currentHz   = juce::jlimit(400.0, 480.0, std::round(raw / step) * step);
            updateHzDisplay();
            if (onHzChanged) onHzChanged(currentHz);
            if (onDragFinished) onDragFinished();
            isDragging = false; repaint();
        }

        void setHz(double hz)
        { currentHz = juce::jlimit(400.0, 480.0, hz); updateHzDisplay(); }

        double getHz() const { return currentHz; }

        void paint(juce::Graphics& g) override
        {
            juce::Label::paint(g);
            if (isHovered || isDragging)
            { g.setColour(juce::Colour(0x44FFFFFF)); g.drawRect(getLocalBounds().reduced(1), 1); }
        }

    private:
        void updateHzDisplay()
        { setText(juce::String(currentHz, 1) + " Hz", juce::dontSendNotification); }

        double currentHz      = 440.0;
        double hzAtDragStart  = 440.0;
        int    dragStartY     = 0;
        bool   isHovered      = false;
        bool   isDragging     = false;
        juce::int64 lastTapTime = 0;
        int    lastTapY      = 0;
    };

    //==============================================================================
    // Compact knob LookAndFeel — shared with SampleCard knobs (defined in KnobLookAndFeel.h)
    CompactKnobLookAndFeel compactKnobLaf;

    // ── Pad grid UI (Part 1 — visual only) ──────────────────
    GlobalControlsBar globalControlsBar;
    PadGridView       padGrid;
    GlobalLoopColumn  globalLoopColumn;
    SlotLauncher      slotLauncher;

    // UI Components

    juce::TextButton menuButton{ "Menu" };
    juce::TextButton kitButton     { "Kit" };
    juce::Label      kitNameLabel;              // shiny display showing the loaded kit name
    juce::TextButton kitPrevButton { "<" };     // navigate to previous .jai file in same folder
    juce::TextButton kitNextButton { ">" };     // navigate to next .jai file in same folder
    juce::TextButton resetButton{ "Reset" };
    juce::TextButton testToneButton{ "Test tone" };
    juce::Slider masterVolumeKnob;
    juce::Label  masterVolumeLabel;
    juce::Label  masterVolValueLabel;  // percentage display to the right of the master vol knob
    DraggableHzLabel baseTuningLabel;      // Draggable display of base tuning frequency
    SampleCard sampleCard{formatManager};  // New card component with waveform support
    juce::Label audioDeviceInfoLabel;
    juce::Label midiDeviceInfoLabel;
    juce::Label cpuUsageLabel;
    std::unique_ptr<juce::FileChooser> fileChooser;
    std::unique_ptr<juce::FileChooser> kitFileChooser;  // kept alive during async kit dialogs
    std::unique_ptr<juce::FileChooser> gjmFileChooser;  // kept alive during async GJM dialogs
    std::unique_ptr<juce::FileChooser> dumpFolderChooser; // kept alive during dump-pads folder pick
    AudioPreviewComponent* activePreviewComp = nullptr;  // non-owning; JUCE owns via fileChooser
    
    //==============================================================================
    // Kit navigation
    juce::File currentKitFile;   // last successfully loaded/saved .jai file; empty if none
    bool kitIsDirty = false;     // true when pads changed since last save/load/new-kit

    //==============================================================================
    // Global Loop Pads — 5 persistent loop-pad slots that survive bank switching.
    enum class PadSelectionSource { Bank, Global };
    PadSelectionSource padSelectionSource  = PadSelectionSource::Bank;
    int                selectedGlobalPadIndex = -1;
    bool               globalPadPlaying[PadManager::kNumGlobalPads] = {};

    // Track edit (borrow-pad) state: which track is being edited in the card,
    // and the borrowed pad's original settings so it can be restored afterwards.
    int         trackEditIndex     = -1;
    PadSettings trackEditPadBackup;
    SeqSound    trackEditTrackBackup;   // the track's original sound, restored on Cancel

    void selectGlobalPad          (int slotIdx);
    void toggleGlobalPadPlayback  (int slotIdx);
    void captureGlobalPadFromSampleCard (int slotIdx);
    void saveGlobalPadStateFromEngine   (int slotIdx);
    void updateGlobalPadVisuals   ();
    void transferKitPadToGlobal   (int kitPadIdx, int globalPadIdx);
    void dropGlobalPad            (int globalPadIdx);

    //==============================================================================
    // GJM — Global Jaiba Map
    GjmManager  gjmManager;
    juce::Label gjmStatusLabel;              // shows "No GJM" or "filename ● N/16"
    std::atomic<bool> gjmParsing { false };  // true while background kit-parse job runs

    // Live working copy of the active bank's step pattern.  Mirrors
    // gjmManager.banks[activeBank].sequence the same way padManager.padSettings
    // mirrors banks[].pads.  The Seq tab edits this directly.
    SeqPattern seqPattern;

    //==============================================================================
    // Folder navigation
    juce::File currentFolder;
    juce::Array<juce::File> folderAudioFiles;
    int currentFileIndex = -1;
    std::atomic<bool> isScanning{false};
    juce::ReadWriteLock folderLock;  // Protect folderAudioFiles
    
    //==============================================================================
    // Audio components
    juce::AudioFormatManager formatManager;
    juce::MidiMessageCollector midiCollector;
    juce::ThreadPool backgroundThreads{1};  // 1 thread — prevents stale loads finishing after newer ones

    // Phase 2: PadManager owns all audio processing for all pads.
    // padManager must be declared AFTER formatManager (PadManager ctor takes a ref to it).
    PadManager padManager { formatManager };

    // Resident playback pool for the Seq tab (D7).  Lives outside the bank swap,
    // so a pattern keeps sounding while another bank is active.
    SequencerEngine seqEngine { formatManager };

    // Convenience accessor — returns engine for the currently selected pad.
    // When a global loop pad is selected (padSelectionSource == Global), routes to
    // padManager.getGlobalEngine(selectedGlobalPadIndex) instead.
    PadAudioEngine& pad()
    {
        if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex >= 0)
            return padManager.getGlobalEngine(selectedGlobalPadIndex);
        return padManager.getEngine(padManager.selectedPadIndex);
    }
    const PadAudioEngine& pad() const
    {
        if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex >= 0)
            return padManager.getGlobalEngine(selectedGlobalPadIndex);
        return padManager.getEngine(padManager.selectedPadIndex);
    }
    
    //==============================================================================
    // MIDI components
    //
    // The drum is two USB-MIDI devices with fixed names ("Jaiba Right" /
    // "Jaiba Left"), plus the Teensy knob hub ("Jaiba Knobs"). They are
    // auto-detected and opened together, so the USB side survives
    // replug/reboot with no saved port id. All streams feed the same
    // lock-free collector — no extra buffering, no added latency.
    static constexpr int kNumAutoMidiInputs = 3;
    std::unique_ptr<juce::MidiInput> autoMidiInputs[kNumAutoMidiInputs];
    bool autoMidiConnected[kNumAutoMidiInputs] { false, false, false };
    static juce::String autoMidiNamePrefix (int slot);

    // 14-bit pitch CC pair from the hub: CC20 = MSB, CC52 = LSB.
    std::atomic<int> pitch14Msb_ { 0 };

    std::unique_ptr<juce::MidiInput> midiInput;
    juce::StringArray midiInputNames;
    juce::String currentMidiDeviceName;
    juce::CriticalSection midiLock;  // Thread safety for MIDI device management

    // Saved-device restore: at construction time JUCE's MIDI device list may
    // not be populated yet (getAvailableDevices() == 0), so keep retrying on
    // the 500 ms timer until the saved device appears (or we give up).
    juce::String midiRestoreName;
    int midiRestoreAttempts = 0;

    // Last periodic autosave (ms since launch), see updateDeviceInfo().
    juce::uint32 lastAutosaveMs = 0;
    // Suppresses "saved" toasts during background autosaves.
    bool quietSave = false;
    
    // MIDI Learn mode
    bool isLearningMode = false;
    
    //==============================================================================
    // Volume — master volume lives in PadManager; per-pad volume lives in PadAudioEngine.
    // These thin wrappers keep the existing MainComponent callsites unchanged.
    std::atomic<float> masterVolumeGain { 0.7f };  // mirrored to padManager for the knob callback
    std::atomic<float> outputPeakLevelL { 0.0f };  // left-channel peak, written each block
    std::atomic<float> outputPeakLevelR { 0.0f };  // right-channel peak, written each block
    LevelMeter         levelMeter;
    juce::Label        appTitleLabel;   // first-row title (replaces the SVG logo)

    //==============================================================================
    // Master EQ / FFT visualizer view — toggled via the EQ button in the footer.
    // The view defaults to the master EQ; its viz modes are selected from inside.
    FftVisualizerView fftVisualizer;
    juce::TextButton  vizToggleButton { "EQ" };
    bool              vizMode = false;

    // Physical 16-hex CAD pad view (alternative to the two rectangular rows).
    juce::TextButton  hexViewButton { "Hex View" };
    bool              hexViewMode = false;
    void setHexViewMode (bool shouldShowHex);

    // Explicit Edit toggle + floating artistic SampleCard overlay for Hex View.
    // No double-click/long-press is used to open the editor.
    juce::TextButton  editPadButton { "Edit" };
    bool              hexEditOverlayOpen = false;
    juce::ComponentAnimator hexEditAnimator;
    void setHexEditOverlay (bool open);
    juce::Rectangle<int> getHexEditCardBounds() const;
    juce::Rectangle<int> getHexEditBloomBounds() const;

    // True when the "Fullscreen (hide OS bar)" display mode is active. On Linux
    // this is driven by an X11 _NET_WM_STATE_FULLSCREEN request (JUCE's
    // setFullScreen only maximises a native-titlebar window there).
    bool              fullscreenActive_ = false;

    // Floating button shown only while fullscreen is active, so there is always
    // an obvious tap target to leave fullscreen when the OS bars are hidden.
    juce::TextButton  exitFullscreenButton { "EXIT FULLSCREEN" };

    //==============================================================================
    // Sine wave generation
    bool sineWaveActive = false;
    double sineWavePhase = 0.0;
    double sineWaveFrequency = 440.0;
    float sineWaveAmplitude = 0.2f;
    
    // MappedSample is now PadAudioEngine::MappedSample.
    // Use pad().samples, pad().selectedSampleIndex, pad().sampleLock throughout.
    // This typedef keeps existing code in .cpp that uses MappedSample by name compiling.
    using MappedSample = PadAudioEngine::MappedSample;
    
    //==============================================================================
    // Mapping UI components
    std::unique_ptr<::SampleListModel> sampleListModel;
    juce::ListBox sampleListBox;
    
    juce::TextButton addSampleButton{ "Add Sample" };
    juce::TextButton removeSampleButton{ "Remove Sample" };
    juce::TextButton clearAllButton{ "Clear All" };
    juce::Slider rootNoteSlider;
    juce::Slider lowNoteSlider;
    juce::Slider highNoteSlider;
    juce::Label rootNoteLabel{ "Root Note:" };
    juce::Label lowNoteLabel{ "Low Note:" };
    juce::Label highNoteLabel{ "High Note:" };
    juce::Label mappingInstructions;
    
    //==============================================================================
    // Timer for updates
    class CpuTimer : public juce::Timer
    {
    public:
        CpuTimer(MainComponent& owner) : mainOwner(owner) {}
        void timerCallback() override { mainOwner.updateDeviceInfo(); }
    private:
        MainComponent& mainOwner;
    };
    
    CpuTimer cpuTimer;
    double lastCPU = 0.0;
    int cpuUpdateCounter = 0;

    //==============================================================================
    // One-shot tail detection — polls voice activity to know when the tail has finished.
    class OneShotTailTimer : public juce::Timer
    {
    public:
        OneShotTailTimer(MainComponent& owner) : mainOwner(owner) {}
        void timerCallback() override { mainOwner.checkOneShotTailDone(); }
    private:
        MainComponent& mainOwner;
    };

    OneShotTailTimer oneShotTailTimer;
    bool isOneShotTailPlaying = false;

    void checkOneShotTailDone();

    //==============================================================================
    // Looper UI polling — status labels, loop progress, and taking the tempo
    // analysis snapshot when a recording finishes.
    class LooperTimer : public juce::Timer
    {
    public:
        LooperTimer(MainComponent& owner) : mainOwner(owner) {}
        void timerCallback() override { mainOwner.updateLooperUi(); }
    private:
        MainComponent& mainOwner;
    };

    LooperTimer looperTimer;

    // Tap Tempo confirmation — commits the tapped BPM after ~2 s with no taps.
    class TapTempoTimer : public juce::Timer
    {
    public:
        explicit TapTempoTimer (MainComponent& o) : owner (o) {}
        void timerCallback() override { owner.confirmTapTempo(); }
    private:
        MainComponent& owner;
    };
    TapTempoTimer tapTempoTimer { *this };

    //==============================================================================
    // MNFreeze — MIDI Note Freeze: per-pad tracking so any pad's freeze keeps
    // working independently of which pad is currently selected in the UI.
    // Atomics are written on the MIDI callback thread; non-atomic fields are
    // message-thread-only.
    struct PadMnFreezeState
    {
        std::atomic<bool> enabled  { false };  // MNFreeze button is ON for this pad
        std::atomic<bool> isActive { false };  // freeze is currently engaged on this pad
        std::atomic<int>  note     { 60 };     // MIDI note this pad listens to
        std::atomic<int>  ch       { 1 };      // MIDI channel (0 = any)
        float             preVol   = 1.0f;     // volumeGain before freeze (message thread)
        bool              preLoop  = false;    // loop state before freeze (message thread)
    };
    PadMnFreezeState padMnFreeze[16];

    // Applies or removes MNFreeze for an arbitrary pad engine.
    // Must be called on the message thread.
    void activateMnFreezeForPad (int padIdx, bool nowActive, float velocity);

    //==============================================================================
    // Opt 3 — deferred transient detection: runs once after 800ms of navigation idle
    class TransientDetectionTimer : public juce::Timer
    {
    public:
        TransientDetectionTimer(MainComponent& o) : owner(o) {}
        void timerCallback() override { stopTimer(); owner.runDeferredTransientDetection(); }
    private:
        MainComponent& owner;
    };
    TransientDetectionTimer transientDetectionTimer { *this };

    // MIDI-to-audio latency measurement atomics live in PadAudioEngine (pad().midiNoteOnTicks etc.)
    // Thin accessors kept here so existing MainComponent.cpp references compile unchanged.

    // Timing: millisecond counter captured on Prev/Next press; printed when audio is ready.
    juce::int64 navStartTimeMs = 0;

    // Fix 1 — generation counter: incremented on each new navigation press.
    // Background jobs capture their generation; stale jobs abort before doing any work.
    std::atomic<int> navigationGeneration { 0 };

    // Fix 2 — 50ms debounce: rapid presses update currentFileIndex immediately but only
    // one load job fires after the presses stop.
    class NavDebounceTimer : public juce::Timer
    {
    public:
        NavDebounceTimer(MainComponent& o) : owner(o) {}
        void timerCallback() override { stopTimer(); owner.fireDebounceNavigation(); }
    private:
        MainComponent& owner;
    };
    NavDebounceTimer navDebounceTimer { *this };
    void fireDebounceNavigation();

    //==============================================================================
    // Heartbeat thread — prints every 100ms on its own OS thread.
    // During a message-thread freeze the heartbeat keeps printing, confirming
    // that the process is alive and pinpointing which operation caused the hang.
    class HeartbeatThread : public juce::Thread
    {
    public:
        HeartbeatThread() : juce::Thread("UI Heartbeat") {}
        void run() override
        {
            while (!threadShouldExit())
            {
                wait(100);
                if (!threadShouldExit())
                {
                }
            }
        }
    };
    HeartbeatThread heartbeatThread;

    // Called once after scanCurrentFolderForAudioFiles() completes (lazy scan on first Prev/Next).
    std::function<void()> postScanAction;

    //==============================================================================
    // MidiSelectorComponent::OwnerInterface implementation
    juce::String getCurrentMidiDeviceName() const override 
    { 
        juce::ScopedLock lock(midiLock);
        return currentMidiDeviceName; 
    }
    void setCurrentMidiDeviceName(const juce::String& deviceName) override 
    { 
        juce::ScopedLock lock(midiLock);
        currentMidiDeviceName = deviceName; 
    }
    void stopMidiInput() override 
    { 
        juce::ScopedLock lock(midiLock);
        
        if (midiInput != nullptr)
        {
            // First stop the input
            midiInput->stop();
            
            // Then reset the unique_ptr to properly delete the object
            midiInput.reset();
        }
        
        // Reset the collector with current sample rate (or default if not playing)
        double sampleRate = pad().getSampleRate();
        if (sampleRate <= 0)
            sampleRate = 44100.0; // Default if not set
            
        midiCollector.reset(sampleRate);
    }
    void startMidiInput(const juce::String& deviceName) override
    {
        // Jaiba boards are managed by updateAutoMidiInputs(); never open one
        // through the manual path or the same ALSA port would be opened twice.
        if (deviceName.startsWithIgnoreCase ("Jaiba "))
            return;

        juce::ScopedLock lock(midiLock);
        
        auto devices = juce::MidiInput::getAvailableDevices();
        for (auto& device : devices)
        {
            if (device.name == deviceName)
            {
                midiInput = juce::MidiInput::openDevice(device.identifier, this);
                if (midiInput != nullptr)
                {
                    midiInput->start();
                }
                else
                {
                }
                break;
            }
        }
    }

    //==============================================================================
    // MappingComponent::OwnerInterface implementation
    juce::ListBox& getSampleListBox() override { return sampleListBox; }
    juce::TextButton& getAddSampleButton() override { return addSampleButton; }
    juce::TextButton& getRemoveSampleButton() override { return removeSampleButton; }
    juce::TextButton& getClearAllButton() override { return clearAllButton; }
    juce::Slider& getLowNoteSlider() override { return lowNoteSlider; }
    juce::Slider& getHighNoteSlider() override { return highNoteSlider; }
    juce::Slider& getRootNoteSlider() override { return rootNoteSlider; }
    juce::Label& getLowNoteLabel() override { return lowNoteLabel; }
    juce::Label& getHighNoteLabel() override { return highNoteLabel; }
    juce::Label& getRootNoteLabel() override { return rootNoteLabel; }
    juce::Label& getMappingInstructions() override { return mappingInstructions; }

    //==============================================================================
    // Session persistence
    void saveOutgoingSampleState();  // Save current sample's state BEFORE loading a new one
    void saveCurrentSampleState();   // Save current sample's state (called on every change)
    // Capture current SampleCard UI state + sample file path into padManager.padSettings[padIdx].
    // Called on pad switch (outgoing) and in saveCurrentSampleState (current pad).
    void captureSampleCardToPadSettings(int padIdx);
    std::unique_ptr<ConfigurationManager> configManager;
    MidiActivityLight midiActivityLight;
    
    //==============================================================================
    // Session management methods
    void loadLastSession();
    void saveCurrentSession();
    bool isValidMidiDevice(const juce::String& deviceName);
    void midiDeviceChanged(const juce::String& newDevice);
    void maybeRestoreMidiDevice();
    void updateAutoMidiInputs();
    void handleKnobControlChange(int cc, int value);
    void applyKnobControl(int cc, int value);
    void applyKnobPitch14(int value);
    void applyEqBand(int band, float freq, float gainDb, float q);
    void restoreLastSavedSetup();
    void autosaveCurrentSetup();
    juce::File getAutosaveFile() const;
    bool writeKitXmlToFile (const juce::File& file);

    //==============================================================================
    // Rec tab input recorder + shared click/sequencer transport state
    //
    // The audio thread captures the selected sound-card input channels into a WAV
    // via ThreadedWriter.  The message thread owns the writer lifetime and, after
    // Stop, loads the finished take into inputRecordTargetPad.
    std::atomic<bool>    inputRecordActive   { false };
    std::atomic<int>     inputRecordChL      { 0 };
    std::atomic<int>     inputRecordChR      { -1 };
    std::atomic<juce::AudioFormatWriter::ThreadedWriter*> inputRecordWriter { nullptr };

    // Live input monitoring + digital gain (Rec tab meter and capture).
    std::atomic<int>   inputMonitorChL { 0 };
    std::atomic<int>   inputMonitorChR { -1 };
    std::atomic<float> inputGainLinear { 1.0f };
    std::atomic<float> inputPeakL { 0.0f };
    std::atomic<float> inputPeakR { 0.0f };
    std::atomic<float> looperInputPeakL { 0.0f };
    std::atomic<float> looperInputPeakR { 0.0f };
    float recInputGainDb = 0.0f;

    // Rec-tab monitor output (default OFF every launch).
    std::atomic<bool>  monitorActive { false };
    std::atomic<int>   monitorRouteId { JaibaMonitor::kDefaultRouteId };
    std::atomic<float> monitorVolume { 1.0f };
    // When the Loop tab is visible, the shared Monitor controls audibly monitor
    // the Looper's selected input source instead of the Rec-tab source.
    std::atomic<bool>  monitorUseLooperInput { false };
    int   recMonitorRoute = JaibaMonitor::kDefaultRouteId;
    float recMonitorVolume = 1.0f;
    int   activeOutputCount = 2;

    // Scratch used to apply gain to capture blocks before writing (never resized
    // from the audio thread; processing chunks to this capacity if needed).
    juce::AudioBuffer<float> inputCaptureScratch { 2, 512 };
    // Post-gain monitor source copied before the outputs are cleared.
    juce::AudioBuffer<float> inputMonitorScratch { 2, 512 };

    // Live peak bins accumulated by the audio thread while recording and read
    // by the WaveformComponent to draw the take in progress.
    LiveRecordingWaveform liveRecordingWaveform;

    // Looper tab — single stereo loop track.
    LooperEngine looperEngine;
    juce::AudioBuffer<float> looperInputScratch { 2, 512 };
    juce::AudioBuffer<float> looperSamplerScratch { 2, 512 };
    juce::MidiBuffer audioMidiMessages;
    juce::MidiBuffer audioIncomingMidi;
    std::atomic<int>    looperSourceMode { LooperSourceMode::kDefault };
    std::atomic<double> looperDetectedBpm { 0.0 };
    bool  looperAnalysisPending = false;
    int   looperAnalysisToken   = 0;
    float looperVolume          = 1.0f; // master loop playback level
    int   looperSelectedTrack   = 0;
    int   looperRecordingBank   = 0;    // bank active when Loop Rec was pressed
    int   looperLiveBank        = -1;   // bank that owns the currently loaded/playing loop
    int   looperLiveKind        = 0;    // 0 none, 1 temp, 2 named
    int   looperLiveNamedIndex  = -1;   // index in owner bank's loops when kind == 2
    int   looperPendingLoadBank = -1;   // deferred bank loop load once stopped/idle
    bool  looperOverdubActive   = false; // legacy UI mirror; engine state is authoritative
    bool  looperOverdubFinalizePending = false; // legacy
    bool  looperStopAfterOverdubFinalize = false; // legacy
    std::array<int, LooperEngine::kNumTracks> looperLastRevision { -1, -1, -1, -1 };
    std::array<double, LooperEngine::kNumTracks> looperTrackBpm { 0.0, 0.0, 0.0, 0.0 };
    std::array<bool, LooperEngine::kNumTracks> looperPeaksDirty { true, true, true, true };
    std::array<std::vector<WaveformPeakBin>, LooperEngine::kNumTracks> looperPeakBins;
    bool  looperLoadInFlight = false;
    int   looperLoadToken = 0;
    int   looperLoadingBank = -1;
    int   looperMidiChannel = kLooperMidiDefaultChannel;
    int   looperQuantizeModePref = 1;

    // Tap Tempo — fixed ring of the last 5 tap timestamps (ms).
    std::array<juce::int64, 5> tapTempoTimes {};
    int tapTempoCount = 0;
    bool  knobHubLooperMode = false;
    bool  looperPeaksDirtyAll = true;
    bool  looperTempSavePending = false;
    int   looperTempSaveToken = 0;

    // Cross-thread transport/click atomics
    std::atomic<bool>    metronomeStandalone { false };
    std::atomic<float>   metronomeVolume     { 0.5f  };
    std::atomic<double>  recSongBeatPos      { 0.0   };
    std::atomic<double>  recBpmAtomic        { 120.0 };
    std::atomic<bool>    syncClickToSeq      { true  };
    std::atomic<bool>    seqStartPending     { false };
    std::atomic<int>     clickBeatsPerBar    { 4 };
    std::atomic<int>     clickDenominator    { 4 };
    std::atomic<bool>    seqRecording        { false };
    std::atomic<bool>    nextBarTrigger      { false };

    // Message-thread-only input recorder state
    bool   inputFinalizePending = false;
    int    recInputSource       = 0;
    juce::File inputRecordOutputFile;
    TrimSettingsSnapshot inputTargetSnap;
    int    inputRecordTargetPad = -1;

    // Audio-thread-only metronome state (no sync needed)
    int    recLastBeat       = -1;
    bool   looperBeatWasPlaying = false; // audio-thread: metronome phase locked to loop
    int    recMetroBeepLeft  = 0;
    double recMetroBeepPhase = 0.0;
    double recMetroBeepFreq  = 1000.0;   // accented (higher) on the bar's first beat

    // Physical input channel -> compact buffer channel (built in prepareToPlay).
    std::array<int, JaibaInput::kNumAnalogInputs> inputToBufferMap {};

    // Song mode: advances the song when the current entry finishes its loops.
    class SongTimer : public juce::Timer
    {
    public:
        SongTimer(MainComponent& o) : owner(o) {}
        void timerCallback() override { owner.songTimerCallback(); }
    private:
        MainComponent& owner;
    };
    SongTimer songTimer { *this };

    // Input capture writer thread.  Audio thread writes to the writer; message
    // thread owns its lifetime through finalizeInputRecording() / cancel.
    juce::TimeSliceThread wavWriterThread { "WAV Writer" };

    bool isInputSourceAvailable(int sourceId, juce::String* reason = nullptr);
    void finalizeInputRecording();
    void cancelInputRecording();

    // ===== UI theme =====
    // Horizontal waveform zoom that survives pad switches (global editing
    // preference, not per-pad). Initialised from the saved settings.
    double globalZoomLevel = 1.0;
    bool   cardMaximized = false;   // sample card fills the whole window (any tab)

    // Global maximise toggle, docked in the bank/session row.
    juce::TextButton maximizeButton { "Max" };
    void toggleCardMaximized ();

    // Slot launcher state: layered = several slots play at once; single = one groove.
    bool   layeredMode = false;
    std::array<bool, GjmManager::kNumSlots> slotPlaying {};

    // Slice state: the pad that was slice 0 and how many pads were sliced.
    int sliceSourcePad = -1;
    int sliceCount     = 0;
    juce::File sliceSourceFile;   // auto-clears the slice when a different sample loads

    // Scale state: the pad that was the scale root and how many pads were filled.
    int scaleSourcePad = -1;
    int scaleCount     = 0;
    juce::uint32 scalePadMask = 0;   // bit per pad filled by the spread (incl. root)
    juce::File scaleSourceFile;   // auto-clears the scale when a different sample loads

    // Per-pad preload generation tokens — a background preload whose token is stale
    // must not resurrect old audio after a bank switch/clear/shuffle.  Message thread only.
    std::array<int, PadManager::kMaxPads>       padPreloadToken {};
    std::array<int, PadManager::kNumGlobalPads> globalPreloadToken {};

    // Sequencer undo stack (bounded).
    std::vector<SeqPattern> seqUndoStack;

    // Song mode driver state.
    int    songIndex       = -1;
    int    lastSwapCount   = 0;
    bool   songModeActive  = false;

    UiTheme uiTheme = UiTheme::Dark;
    // SafePointer, not raw Label*: some labels (tooltips, transient dialogs)
    // are destroyed during the session and must not be touched again.
    std::vector<std::pair<juce::Component::SafePointer<juce::Label>, juce::Colour>> themedLabels;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

