#include "MainComponent.h"
#include "LoopTempoEstimator.h"
#include "LooperStorage.h"
#include "UIComponents.h"
#include "JuceHeader.h"
#include <juce_audio_devices/juce_audio_devices.h>
#include <string>
#include <vector>
#include <cstring>
#include <algorithm>
#include <memory>

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <vfw.h>  // Add this for GetOpenFileNamePreviewA
#endif

#if JUCE_LINUX
#include <pthread.h>
#include <sched.h>
#include <cerrno>
#include <alsa/asoundlib.h>
#endif

#include "X11Fullscreen.h"

#if JUCE_LINUX
// Write one ICE1712 mixer integer control by name/index.  Used only on the
// Delta 1010LT capture path; missing controls are harmless.
static void setIce1712MixerInt (snd_ctl_t* ctl, const char* name,
                                unsigned int index,
                                long value0, long value1, bool stereo)
{
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_id_alloca (&id);
    snd_ctl_elem_id_set_interface (id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name (id, name);
    snd_ctl_elem_id_set_index (id, index);

    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_value_alloca (&val);
    snd_ctl_elem_value_set_id (val, id);
    snd_ctl_elem_value_set_integer (val, 0, value0);
    if (stereo)
        snd_ctl_elem_value_set_integer (val, 1, value1);

    snd_ctl_elem_write (ctl, val);
}

// ALSA/alsa-restore can leave the Delta 1010LT analog ADC faders attenuated
// (-18…-34 dB in the workstation state file) and the capture monitor mixer
// muted.  Set the capture side to unity so the Rec tab actually receives the
// analog inputs.  This only touches the Delta capture controls (never output
// volume or playback routing).
static void prepareLinuxDeltaCaptureMixer()
{
    snd_ctl_t* ctl = nullptr;
    if (snd_ctl_open (&ctl, "default", 0) < 0 || ctl == nullptr)
    {
        if (snd_ctl_open (&ctl, "hw:CARD=M1010LT", 0) < 0 || ctl == nullptr)
            return;
    }

    for (unsigned int i = 0; i < 8; ++i)
    {
        setIce1712MixerInt (ctl, "ADC Volume", i, 127, 0, false); // 0 dB
        setIce1712MixerInt (ctl, "H/W Multi Capture Switch", i, 1, 1, true);
        setIce1712MixerInt (ctl, "H/W Multi Capture Volume", i, 96, 96, true);
    }

    snd_ctl_close (ctl);
}
#endif

//==============================================================================
static juce::String themeName (UiTheme t)
{
    switch (t)
    {
        case UiTheme::Green: return "green";
        case UiTheme::Amber: return "amber";
        case UiTheme::Cyan:  return "cyan";
        case UiTheme::White: return "white";
        case UiTheme::Dark:
        default:             return "dark";
    }
}

static UiTheme themeFromName (const juce::String& name)
{
    const auto n = name.trim().toLowerCase();
    if (n == "green" || n == "terminal") return UiTheme::Green;   // "terminal" = legacy value
    if (n == "amber")                    return UiTheme::Amber;
    if (n == "cyan")                     return UiTheme::Cyan;
    if (n == "white")                    return UiTheme::White;
    return UiTheme::Dark;
}

// Defined near the bottom of this file; declared here because the status timer
// (which runs before it in the file) needs it.
static double readCpuTemperatureC();

#if JUCE_LINUX
// Promote only the thread that runs the audio callback to SCHED_FIFO.  Called once
// per audio thread from getNextAudioBlock(); if the user lacks RT privileges it
// fails harmlessly and the app keeps running with normal scheduling.
static void promoteAudioThreadToRealtime()
{
    thread_local bool tried = false;
    if (tried) return;
    tried = true;

    struct sched_param cur {};
    int policy = SCHED_OTHER;
    if (pthread_getschedparam (pthread_self(), &policy, &cur) == 0
        && (policy == SCHED_FIFO || policy == SCHED_RR))
        return;

    struct sched_param sp {};
    sp.sched_priority = 70;
    if (pthread_setschedparam (pthread_self(), SCHED_FIFO, &sp) == 0)
    {
        printf ("[AUDIO] Audio callback thread promoted to SCHED_FIFO/70\n");
        fflush (stdout);
    }
    else
    {
        printf ("[AUDIO] Audio callback SCHED_FIFO/70 not permitted: %s\n",
                std::strerror (errno));
        fflush (stdout);
    }
}
#endif

MainComponent::MainComponent()
    : sampleListBox("samples", nullptr),
      cpuTimer(*this),
      oneShotTailTimer(*this),
      looperTimer(*this)
{
    
    // Create configuration manager for session persistence
    configManager = std::make_unique<ConfigurationManager>();
    globalZoomLevel = (double) configManager->getZoomLevel();
    
    // Create the model
    sampleListModel = std::make_unique<SampleListModel>(*this);
    sampleListBox.setModel(sampleListModel.get());
    
    setSize(900, 815);

    // ── Pad grid + global controls (Part 1 — visual only) ──
    addAndMakeVisible (globalControlsBar);
    addAndMakeVisible (padGrid);

    // ── Global Loop Column ──────────────────────────────────────
    addAndMakeVisible (globalLoopColumn);

    globalLoopColumn.onPadSelected = [this] (int slotIdx)
    {
        selectGlobalPad (slotIdx);
    };

    globalLoopColumn.onPadTogglePlayback = [this] (int slotIdx)
    {
        toggleGlobalPadPlayback (slotIdx);
    };

    // ── Slot launcher (session-global sequences, replaces the loop pads) ──
    addAndMakeVisible (slotLauncher);
    globalLoopColumn.setVisible (false);   // loop pads are superseded by the slots

    slotLauncher.onSlotSelected = [this] (int slotIdx)
    {
        setActiveSlot (slotIdx);
    };

    slotLauncher.onSlotTriggered = [this] (int slotIdx)
    {
        triggerSlot (slotIdx);
    };

    slotLauncher.onSongSlotTapped = [this] (int slotIdx)
    {
        toggleSlotInSong (slotIdx);
    };

    slotLauncher.onStopRequested = [this]
    {
        if (slotLauncher.getMode() == SlotLauncher::LauncherMode::Song)
        {
            // In Song mode the Stop button doubles as Play/Stop.
            if (seqEngine.isPlaying()) stopSequencer();
            else                       playSong();
        }
        else
        {
            stopSequencer();
        }
    };

    slotLauncher.onModeChanged = [this] (SlotLauncher::LauncherMode m)
    {
        if (m == SlotLauncher::LauncherMode::Song)
        {
            // Stop any perform playback and refresh the song order marks.
            stopSequencer();
            syncSongOrderToLauncher();
        }
    };

    slotLauncher.onNextBarTriggerChanged = [this] (bool nextBar)
    {
        nextBarTrigger.store (nextBar, std::memory_order_relaxed);
    };

    slotLauncher.onLayeredChanged = [this] (bool layered)
    {
        layeredMode = layered;
        if (! layered)   // going single: keep only the active slot playing
        {
            for (auto& s : slotPlaying) s = false;
            slotPlaying[(size_t) gjmManager.activeSlot] = true;
            rebuildLayeredPattern();
        }
    };

    slotLauncher.onDuplicateRequested = [this]
    {
        duplicateActiveSlot();
    };

    padGrid.onPadTriggered = [this] (int padIndex)
    {
        if (!padManager.hasEngine (padIndex)) return;
        auto& engine = padManager.getEngine (padIndex);

        // Read the root note assigned to this pad under the sample lock
        int note = padManager.getSettings(padIndex).midiNote;
        {
            juce::ScopedLock sl (engine.sampleLock);
            if (!engine.samples.isEmpty())
                note = engine.samples[0]->rootNote;
        }

        // Trigger note on — full velocity.
        // Note off is sent by onPadReleased (mouseUp), not on a timer.
        padManager.chokeOthers (padIndex);
        engine.getSynthesiser().noteOn (1, note, 1.0f);
    };

    padGrid.onPadReleased = [this] (int padIndex)
    {
        if (!padManager.hasEngine (padIndex)) return;
        auto& engine = padManager.getEngine (padIndex);

        int note = padManager.getSettings (padIndex).midiNote;
        {
            juce::ScopedLock sl (engine.sampleLock);
            if (!engine.samples.isEmpty())
                note = engine.samples[0]->rootNote;
        }

        engine.getSynthesiser().noteOff (1, note, 0.0f, true);
    };

    padGrid.onPadSelected = [this] (int padIndex)
    {
        // FIX 1: INSTANT pad switching — audio is ALREADY in RAM in each PadAudioEngine.
        // Never call loadSampleFileAsync here; that reads from disk and causes multi-second lag.

        const auto t0 = static_cast<juce::int64>(juce::Time::getMillisecondCounter());

        // Zoom is a global editing preference: remember the zoom the user is
        // working at and re-apply it once the pad has finished loading (the
        // load path itself may reset the zoom to 1.0 for a new sample).
        {
            const double zoomToKeep = globalZoomLevel;
            juce::MessageManager::callAsync (
                [safe = juce::Component::SafePointer<MainComponent> (this), zoomToKeep]()
                {
                    if (safe == nullptr)
                        return;
                    safe->globalZoomLevel = zoomToKeep;
                    safe->sampleCard.restoreZoomAndScroll (zoomToKeep, 0.0f);
                });
        }

        // If a track edit is in progress, abandon it cleanly first: restore the
        // borrowed pad's settings + reload its original sample in the background,
        // and clear all edit indicators.  The borrowed pad's card state is NOT a
        // real pad edit, so the outgoing capture/save below is skipped for it.
        bool abandonedEdit = false;
        if (trackEditIndex >= 0)
        {
            const int  borrowed = trackEditIndex;
            const auto backup   = trackEditPadBackup;

            padManager.padSettings[borrowed] = backup;
            padManager.padSettings[borrowed].padIndex = borrowed;

            if (backup.sampleFilePath.isNotEmpty())
            {
                const juce::File file (backup.sampleFilePath);
                if (file.existsAsFile())
                    preloadPadEngineAsync (borrowed, file, backup);
            }
            else
            {
                auto& eng = padManager.getEngine (borrowed);
                eng.muteOutput.store (true);
                eng.clearActiveSoundFlags ();
                eng.forceStopAllVoices ();
                eng.clearSoundsAndVoices ();
                eng.allNotesOff (0, false);
                {
                    juce::ScopedLock lock (eng.sampleLock);
                    eng.samples.clear ();
                    eng.selectedSampleIndex = 0;
                }
                eng.clearPeakCache ();
                eng.muteOutput.store (false);
            }

            // Also restore the track's original sound (undo any live sample /
            // shape changes made while the edit was open).
            seqPattern.tracks[(size_t) borrowed].sound = trackEditTrackBackup;
            if (trackEditTrackBackup.hasSound && trackEditTrackBackup.audio != nullptr)
                seqEngine.setTrackSound (borrowed, trackEditTrackBackup);
            else
                seqEngine.clearTrackSound (borrowed);

            sampleCard.setTrackEditMode (false, 0);
            padGrid.clearTrackEditPad ();
            trackEditIndex = -1;
            abandonedEdit  = true;

            publishSeqPattern ();
            sampleCard.refreshSequencer ();
        }

        // ── Step 1: Capture outgoing pad state (in-memory, no disk flush) ──
        // MUST happen BEFORE padSelectionSource is changed.  When we were on a G pad,
        // captureSampleCardToPadSettings checks padSelectionSource==Global and routes to
        // captureGlobalPadFromSampleCard — saving G pad state correctly.  If padSelectionSource
        // were switched to Bank first, that guard would miss and the G pad's SampleCard data
        // (midiNote=60, midiChannel=1 defaults) would be written into the outgoing kit pad,
        // corrupting its MIDI mapping.
        if (! abandonedEdit)
        {
            captureSampleCardToPadSettings (padManager.selectedPadIndex);
            saveOutgoingSampleState();
        }

        // Switching to a bank pad — deselect any active global pad slot.
        padSelectionSource = PadSelectionSource::Bank;
        globalLoopColumn.clearSelection();
        sampleCard.setRecGlobalPadMode(false);

        // ── Step 2: Switch active pad index — instant (atomic-equivalent for UI thread) ──
        padManager.selectPad (padIndex);

        auto& engine         = padManager.getEngine (padIndex);
        const auto& settings = padManager.getSettings (padIndex);

        // ── Step 3: Restore all UI controls from saved PadSettings — instant ──
        sampleCard.updateUIFromSettings (settings);
        baseTuningLabel.setHz (settings.baseTuningHz);

        // ── Step 3b-MNFreeze: sync the incoming pad's MNFreeze atomics. ──────────────
        // We do NOT kill any active freeze on the outgoing pad — its loop keeps running
        // independently (that is the whole point of MNFreeze: set it and navigate freely).
        // The per-pad padMnFreeze[] arrays mean every pad tracks its own state regardless
        // of which pad is currently selected in the UI.
        {
            auto& mf = padMnFreeze[padManager.selectedPadIndex];
            mf.enabled.store(settings.mnFreezeEnabled, std::memory_order_relaxed);
            mf.note   .store(settings.midiNote,        std::memory_order_relaxed);
            mf.ch     .store(settings.midiChannel,     std::memory_order_relaxed);
        }

        // ── Step 3b: Push EQ + pad gain + normalize into the new engine ───────────
        // updateUIFromSettings uses notifyListeners=false for EQ/norm, so the listeners
        // that normally configure the engine never fire on a pad switch. Push the saved
        // PadSettings manually — including normGain, which was previously left at 1.0
        // and only took effect after the user toggled the norm button.
        applyAudioSettingsToEngine (engine, settings);

        // Metronome beep level follows the selected pad's saved value.
        metronomeVolume.store (juce::jlimit (0.0f, 1.0f, settings.metronomeVolume),
                               std::memory_order_relaxed);


        if (!engine.hasSampleLoaded())
        {
            // Empty pad — no audio cached yet.
            sampleCard.setEmptyState (true);
            // Reset folder navigation so Prev/Next won't navigate a stale folder list.
            currentFolder = juce::File{};
            {
                juce::ScopedWriteLock wlock (folderLock);
                folderAudioFiles.clear();
            }
            currentFileIndex = -1;
        }
        else
        {
            // Audio is already in RAM — no disk access needed.
            sampleCard.setEmptyState (false);

            // Update file / duration display without resetting UI controls.
            // setWaveformFileOnly() calls setFile() which clears peaksReady,
            // so setAudioPeaksFromBuffer() MUST come after to restore the peaks.
            sampleCard.setWaveformFileOnly (juce::File (settings.sampleFilePath),
                                            engine.getPeakNumSamples(),
                                            engine.getPeakSampleRate());

            // Deliver cached peak bins to WaveformComponent (deep copy — zero disk I/O).
            sampleCard.setAudioPeaksFromBuffer (engine.getPeakBins(),
                                                engine.getPeakNumBins(),
                                                engine.getPeakNumCh(),
                                                engine.getPeakNumSamples(),
                                                engine.getPeakSampleRate());

            // Restore start/end markers from saved settings.
            // setStartPoint/setEndPoint take seconds; duration must be set first (done above).
            sampleCard.setStartPoint (settings.startPointSeconds);
            if (settings.endPointSeconds > 0.0)
                sampleCard.setEndPoint (settings.endPointSeconds);

            // Zoom is a global editing preference: do NOT restore the pad's own
            // saved zoom here. SampleCard keeps its current zoom factor across
            // setWaveform() calls, so switching pads leaves the zoom untouched
            // and only the container/scroll are rebuilt for the new sample.

            // Reset folder navigation state to this pad's folder.
            // folderAudioFiles is cleared so the lazy-scan in loadNext/PrevSample
            // will re-populate it from the correct folder on the first Prev/Next press.
            currentFolder = juce::File (settings.sampleFilePath).getParentDirectory();
            {
                juce::ScopedWriteLock wlock (folderLock);
                folderAudioFiles.clear();
            }
            currentFileIndex = -1;
        }

        // Update the pad grid label.
        padGrid.setPadSampleName (padIndex,
            settings.sampleFilePath.isEmpty()
                ? juce::String{}
                : juce::File (settings.sampleFilePath).getFileName());

    };
    
    formatManager.registerBasicFormats();

    // PadAudioEngine ctor already adds 16 LoopingSamplerVoice instances and enables note stealing.

    // Configure buttons
    menuButton.setButtonText("Menu");
    menuButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
    menuButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
    addAndMakeVisible(menuButton);
    menuButton.addListener(this);



    // Kit button — save / load bank kits (.jai files)
    kitButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676));
    kitButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
    addAndMakeVisible(kitButton);
    kitButton.onClick = [this] { showKitMenu(); };

    // Kit name display — backlit panel showing the loaded kit filename
    kitNameLabel.setFont(juce::Font(12.0f, juce::Font::bold));
    kitNameLabel.setJustificationType(juce::Justification::centred);
    kitNameLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));  // dark no-kit state
    kitNameLabel.setColour(juce::Label::textColourId,       juce::Colour(0xFFF5F9F8));
    kitNameLabel.setText("no kit loaded", juce::dontSendNotification);
    kitNameLabel.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(kitNameLabel);

    // Kit navigation buttons — step through .jai files in the same folder
    for (auto* btn : { &kitPrevButton, &kitNextButton })
    {
        btn->setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        btn->setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(*btn);
    }
    kitPrevButton.onClick = [this] { navigateKit (-1); };
    kitNextButton.onClick = [this] { navigateKit (+1); };

    // GJM status label — right side of the GlobalControlsBar row
    gjmStatusLabel.setFont (juce::Font (11.0f, juce::Font::bold));
    gjmStatusLabel.setJustificationType (juce::Justification::centredLeft);
    gjmStatusLabel.setColour (juce::Label::backgroundColourId, juce::Colour (0xFF001C1C));
    gjmStatusLabel.setColour (juce::Label::textColourId,       juce::Colour (0xFFF5F9F8));
    gjmStatusLabel.setText ("New Session", juce::dontSendNotification);
    gjmStatusLabel.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (gjmStatusLabel);

    // Wire GlobalControlsBar bank Up/Down to GJM bank switching (always active)
    globalControlsBar.setMaxBank (GjmManager::kNumBanks);
    globalControlsBar.onBankChanged = [this] (int bank1Based)
    {
        if (!gjmParsing.load())
            switchGjmBank (bank1Based - 1);
    };

    // Reset / Panic button — dark red, signals STOP/DANGER
    resetButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFFD9534F));
    resetButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
    addAndMakeVisible(resetButton);
    resetButton.addListener(this);

    setWantsKeyboardFocus(true);

    // Base tuning frequency label — draggable, default 440.0 Hz
    baseTuningLabel.setText("440.0 Hz", juce::dontSendNotification);
    baseTuningLabel.setJustificationType(juce::Justification::centred);
    baseTuningLabel.setColour(juce::Label::textColourId,       juce::Colour(0xFFF5F9F8));
    baseTuningLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
    baseTuningLabel.setFont(juce::Font(14.0f));
    baseTuningLabel.setTooltip("Base tuning: A4 reference frequency. Drag up/down (Shift = coarse 1 Hz steps). Double-tap = 440 Hz");
    baseTuningLabel.onHzChanged = [this](double newHz)
    {
        newHz = juce::jlimit (400.0, 480.0, newHz);

        // Propagate to the SampleCard (shows this as the reference tuning)
        sampleCard.setBaseTuningHz(newHz);

        // Global A4 reference: apply to every pad and global pad, live, and keep
        // their settings in sync so a pad switch doesn't snap the base back.
        const float ratio = (float)(newHz / 440.0);
        auto applyRatio = [ratio](PadAudioEngine& eng)
        {
            for (int i = 0; i < eng.getSynthesiser().getNumSounds(); ++i)
                if (auto* snd = dynamic_cast<LoopingSamplerSound*>(eng.getSynthesiser().getSound(i).get()))
                    snd->baseTuningRatioAtomic.store(ratio);
        };

        for (int i = 0; i < PadManager::kMaxPads; ++i)
        {
            padManager.padSettings[i].baseTuningHz = newHz;
            if (padManager.hasEngine (i)) applyRatio (padManager.getEngine (i));
        }
        for (int g = 0; g < PadManager::kNumGlobalPads; ++g)
        {
            padManager.globalSettings[g].baseTuningHz = newHz;
            if (padManager.hasGlobalEngine (g)) applyRatio (padManager.getGlobalEngine (g));
        }
        seqEngine.setBaseTuningRatio (ratio);

        // Save
        if (configManager != nullptr)
            configManager->saveBaseTuningHz(newHz);
    };
    addAndMakeVisible(baseTuningLabel);

    // Restore the saved A4 reference frequency and apply it everywhere.
    {
        const double savedHz = juce::jlimit (400.0, 480.0, configManager->getBaseTuningHz());
        baseTuningLabel.setHz (savedHz);
        baseTuningLabel.onHzChanged (savedHz);
    }

      testToneButton.setButtonText("Test tone");
      testToneButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
      testToneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
      addAndMakeVisible(testToneButton);
      testToneButton.addListener(this);

    // "EXIT FULLSCREEN" floating button — only visible while in fullscreen, so
    // there is always an obvious tap target to leave it when the OS bars are
    // hidden. Styled to stand out (accent blue) from the other top-bar buttons.
    exitFullscreenButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF001C1C));
    exitFullscreenButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
    exitFullscreenButton.setAlwaysOnTop (true);
    addAndMakeVisible (exitFullscreenButton);
    exitFullscreenButton.addListener (this);
    exitFullscreenButton.setVisible (false);

    // Master volume knob — use compact LookAndFeel so knob circle fills its bounding box
    masterVolumeKnob.setLookAndFeel(&compactKnobLaf);
    masterVolumeKnob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    masterVolumeKnob.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    masterVolumeKnob.setRange(0.0, 1.0, 0.01);
    masterVolumeKnob.setValue(0.7, juce::dontSendNotification);
    masterVolumeKnob.setTooltip("Master Volume. Double-tap = 50%");
    masterVolumeKnob.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xFF021A1A));
    masterVolumeKnob.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xFF00E676));
    masterVolumeKnob.setColour(juce::Slider::thumbColourId, juce::Colour(0xFFF5F9F8));
    masterVolumeKnob.setDoubleClickReturnValue(true, 0.5); // double-tap = 50% (emergency level)
    masterVolumeKnob.onValueChange = [this] {
        float v = (float)masterVolumeKnob.getValue();
        masterVolumeGain.store(v);
        padManager.setMasterVolume(v);
        masterVolValueLabel.setText(juce::String(juce::roundToInt(v * 100)) + "%",
                                    juce::dontSendNotification);
        if (configManager != nullptr)
            configManager->saveMasterVolume(v);
    };
    masterVolumeKnob.addMouseListener(this, false); // MainComponent::mouseDoubleClick flashes label
    addAndMakeVisible(masterVolumeKnob);

    masterVolumeLabel.setText("Master Vol", juce::dontSendNotification);
    masterVolumeLabel.setJustificationType(juce::Justification::centredRight);
    masterVolumeLabel.setFont(juce::Font(14.0f));
    masterVolumeLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
    addAndMakeVisible(masterVolumeLabel);

    masterVolValueLabel.setText("70%", juce::dontSendNotification);
    masterVolValueLabel.setJustificationType(juce::Justification::centredLeft);
    masterVolValueLabel.setFont(juce::Font(13.0f));
    masterVolValueLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
    addAndMakeVisible(masterVolValueLabel);

    // Restore the saved master volume (falls back to the 70% default).
    masterVolumeKnob.setValue (juce::jlimit (0.0, 1.0, (double) configManager->getMasterVolume()),
                               juce::sendNotificationSync);

      // Add MIDI activity light to the title area
      addAndMakeVisible(midiActivityLight);
      midiActivityLight.setAlwaysOnTop(true); // Ensure it's visible

      // Add the sample card
      addAndMakeVisible(sampleCard);

      // Level meter — reads L/R peak atomics written by audio thread each block
      levelMeter.setSources(&outputPeakLevelL, &outputPeakLevelR);
      addAndMakeVisible(levelMeter);

      // Master EQ / visualizer toggle — hides the pad grid / sample card and
      // shows the master EQ view (viz modes are selected from inside the view).
      vizToggleButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
      vizToggleButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
      vizToggleButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
      vizToggleButton.setColour(juce::TextButton::textColourOnId, juce::Colour(0xFF021A1A));
      vizToggleButton.setClickingTogglesState(true);
      vizToggleButton.onClick = [this]
      {
          if (hexViewMode && vizToggleButton.getToggleState())
              setHexViewMode (false);

          vizMode = vizToggleButton.getToggleState();

          sampleCard.setVisible(!vizMode);
          fftVisualizer.setVisible(vizMode);

          if (vizMode)
              fftVisualizer.startVisualizer();
          else
              fftVisualizer.stopVisualizer();

          resized();
      };
      addAndMakeVisible(vizToggleButton);

      fftVisualizer.setVisible(false);
      addAndMakeVisible(fftVisualizer);

      // Always start on the sample view (card + controls), never in the EQ /
      // visualizer. The EQ button still switches to it on demand.
      vizToggleButton.setToggleState(false, juce::dontSendNotification);
      sampleCard.setVisible(true);
      fftVisualizer.setVisible(false);
      fftVisualizer.stopVisualizer();

      // Physical 16-hex pad view toggle (top bar).  The actual geometry is
      // embedded as a compact vector table in HexPadGrid.h (no runtime SVG/STL
      // parsing), captured from the jaiba-drum-hexa-trays Blender CAD.
      hexViewButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
      hexViewButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
      hexViewButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
      hexViewButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
      hexViewButton.setClickingTogglesState (true);
      hexViewButton.setTooltip ("Switch between the rectangular pad rows and the "
                                "real 16-pad hexagon layout");
      hexViewButton.onClick = [this]
      {
          setHexViewMode (hexViewButton.getToggleState());
      };
      addAndMakeVisible (hexViewButton);

      // Explicit Edit toggle for Hex View.  It only opens/closes the floating
      // Edit Card; pad taps never open the editor (no double-click/long-press).
      editPadButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
      editPadButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
      editPadButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
      editPadButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
      editPadButton.setClickingTogglesState (true);
      editPadButton.setTooltip ("Open/close the floating pad editor over the Hex View");
      editPadButton.onClick = [this]
      {
          setHexEditOverlay (editPadButton.getToggleState());
      };
      editPadButton.setVisible (false);
      addAndMakeVisible (editPadButton);

      sampleCard.onHexOverlayClose = [this] { setHexEditOverlay (false); };
      hexEditAnimator.addChangeListener (this);

      // ── Master EQ: restore saved bands and wire the EQ editor ──────────────
      {
          float f[3], g[3];
          int   m[3];
          for (int i = 0; i < 3; ++i)
          {
              f[i] = configManager->getMasterEqFreq(i);
              g[i] = configManager->getMasterEqGain(i);
              m[i] = configManager->getMasterEqMode(i);
              padManager.getMasterEq().setBand(i, f[i], g[i]);
              padManager.getMasterEq().setBandMode(i, m[i]);
          }
          const bool en = configManager->getMasterEqEnabled();
          padManager.getMasterEq().setEnabled(en);
          fftVisualizer.setMasterEqBands(f, g, m, en);
      }

      fftVisualizer.onMasterEqBandChanged = [this](int band, float freq, float gainDb)
      {
          padManager.getMasterEq().setBand(band, freq, gainDb);
      };

      fftVisualizer.onMasterEqEditFinished = [this]
      {
          for (int i = 0; i < 3; ++i)
              configManager->saveMasterEqBand(i,
                                              padManager.getMasterEq().getBandFreq(i),
                                              padManager.getMasterEq().getBandGain(i));
      };

      fftVisualizer.onMasterEqBandModeChanged = [this](int band, int mode)
      {
          padManager.getMasterEq().setBandMode(band, mode);
          configManager->saveMasterEqMode(band, mode);
      };

      fftVisualizer.onMasterEqReset = [this]
      {
          // The view already reset its own state; mirror it into the DSP + settings.
          for (int i = 0; i < 3; ++i)
          {
              static const float defF[3] = { 100.0f, 1000.0f, 8000.0f };
              padManager.getMasterEq().setBand(i, defF[i], 0.0f);
              padManager.getMasterEq().setBandMode(i, 2);
              configManager->saveMasterEqBand(i, defF[i], 0.0f);
              configManager->saveMasterEqMode(i, 2);
          }
      };

      fftVisualizer.onMasterEqEnabledChanged = [this](bool on)
      {
          padManager.getMasterEq().setEnabled(on);
          configManager->saveMasterEqEnabled(on);
      };

      // Persist the SENS knob value as it's changed (in-memory; flushed with
      // the rest of the settings store).
      fftVisualizer.onSensitivityChanged = [this](float v)
      {
          if (configManager != nullptr)
              configManager->saveVizSensitivity(v);
      };

      // Add listeners for the card buttons
      sampleCard.getAddButton().addListener(this);
      sampleCard.getPrevButton().addListener(this);
      sampleCard.getNextButton().addListener(this);

    // Global "Max / Restore" button (top bar) → full-window card, usable from any tab.
    maximizeButton.setButtonText ("Max");
    maximizeButton.setTooltip ("Maximise / restore the sample card (works on every tab)");
    maximizeButton.onClick = [this] { toggleCardMaximized(); };
    addAndMakeVisible (maximizeButton);

    // Add listener for MIDI note changes
      sampleCard.addListener(this);

      // Save zoom level and scroll position whenever they change interactively
      sampleCard.onZoomStateChanged = [this](double zoomLevel, float normalizedScroll)
      {
          globalZoomLevel = zoomLevel;
          if (configManager != nullptr)
          {
              configManager->saveZoomLevel((float)zoomLevel);
              configManager->saveZoomScrollPosition(normalizedScroll);
          }
      };

      // Wire playhead position and direction — read 60fps from SampleCard's PlayheadTimer
      sampleCard.getPlayheadPosition = [this] { return getPlayheadPositionNormalized(); };
      sampleCard.getPlayheadDirection = [this] {
          for (int i = 0; i < pad().getSynthesiser().getNumVoices(); ++i)
              if (auto* v = dynamic_cast<LoopingSamplerVoice*>(pad().getSynthesiser().getVoice(i)))
                  if (v->playheadPositionAtomic.load() >= 0)
                      return v->playDirectionAtomic.load();
          return 1;
      };
      sampleCard.onTrimRequested = [this] { performTrimAsync(); };
      sampleCard.onSliceRequested = [this] { sliceSampleAcrossPads(); };
      sampleCard.onScaleRequested = [this] { scaleSampleAcrossPads(); };
      sampleCard.onShuffleRequested = [this] { shufflePadsAction(); };
      sampleCard.onSliceResetRequested = [this] { resetSliceAction(); };
      sampleCard.onKeysPitchSelected = [this] (int offsetCents)
      {
          // Re-pitch the sample so the tapped key becomes the new centre.
          sampleCard.setPitchOffsetFromMidi (sampleCard.getCenterPitchOffset() + offsetCents);
          // A Keys pick sets a new centre (like Tune) — it is not a manual pitch
          // offset, so browsing with Prev/Next starts the next sample natural.
          sampleCard.setPitchManualState (false);
      };
      sampleCard.onKeysNoteOn = [this] (int cents, float vel)
      {
          if (pad().samples.isEmpty()) return;

          const int root = pad().samples[0]->rootNote;
          const int wholeSemis = (int) std::floor ((double) cents / 100.0);
          const int fracCents  = cents - wholeSemis * 100;

          if (fracCents == 0)
          {
              pad().getSynthesiser().noteOn (1, root + wholeSemis, vel);
          }
          else
          {
              // Quarter-tone: override the sound's pitch offset for this note,
              // trigger at the nearest semitone, then restore on release.
              const int base = sampleCard.getPitchOffset() + sampleCard.getBasePitchOffset() * 100;
              for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
                  if (auto* s = dynamic_cast<LoopingSamplerSound*> (pad().getSynthesiser().getSound (i).get()))
                      s->pitchOffsetAtomic.store (base + fracCents);
              pad().getSynthesiser().noteOn (1, root + wholeSemis, vel);
          }
      };
      sampleCard.onKeysNoteOff = [this] (int cents)
      {
          if (pad().samples.isEmpty()) return;

          const int root = pad().samples[0]->rootNote;
          const int wholeSemis = (int) std::floor ((double) cents / 100.0);
          const int fracCents  = cents - wholeSemis * 100;

          pad().getSynthesiser().noteOff (1, root + wholeSemis, 0.0f, true);

          if (fracCents != 0)
          {
              // Restore the pad's normal pitch offset after quarter-tone release.
              const int base = sampleCard.getPitchOffset() + sampleCard.getBasePitchOffset() * 100;
              for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
                  if (auto* s = dynamic_cast<LoopingSamplerSound*> (pad().getSynthesiser().getSound (i).get()))
                      s->pitchOffsetAtomic.store (base);
          }
      };

      sampleCard.onTransferKitPadToGlobal = [this] (int kitPadIdx, int globalPadIdx)
      {
          transferKitPadToGlobal(kitPadIdx, globalPadIdx);
      };

      sampleCard.onDropGlobalPad = [this] (int globalPadIdx)
      {
          dropGlobalPad(globalPadIdx);
      };

      // FIX 2: Fast path for EQ Reset — write pre-computed flat coefficients atomically.
      // No coefficient math, no resetEqState() data race, no synchronous disk write.
      sampleCard.onEqReset = [this]
      {
          const juce::int64 t0 = juce::Time::getMillisecondCounter();

          // FIX 2: Copy pre-computed flat defaults directly to double buffer — nanoseconds.
          pad().eqCoeffDB.writeFromUI(pad().defaultFlatCoeffs);
          // Stamp the request time so the audio thread can print round-trip latency.
          pad().eqResetRequestedMs.store(t0, std::memory_order_relaxed);

          const juce::int64 tWrite = juce::Time::getMillisecondCounter();
          // FIX 3: No updateSamplerSounds.

          // No disk save — kit must be saved explicitly by the user.
          captureSampleCardToPadSettings(padManager.selectedPadIndex);
      };

      // Set initial sample name
      sampleCard.setSampleName("No sample loaded");

      addAndMakeVisible(audioDeviceInfoLabel);
      audioDeviceInfoLabel.setJustificationType(juce::Justification::left);
      audioDeviceInfoLabel.setFont(juce::Font(12.0f));
      audioDeviceInfoLabel.setColour(juce::Label::textColourId, juce::Colour(0xA6F5F9F8));

      addAndMakeVisible(midiDeviceInfoLabel);
      midiDeviceInfoLabel.setJustificationType(juce::Justification::left);
      midiDeviceInfoLabel.setFont(juce::Font(12.0f));
      midiDeviceInfoLabel.setColour(juce::Label::textColourId, juce::Colour(0xA6F5F9F8));

      addAndMakeVisible(cpuUsageLabel);
      cpuUsageLabel.setJustificationType(juce::Justification::right);
      cpuUsageLabel.setFont(juce::Font(12.0f, juce::Font::bold));
      cpuUsageLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
    
    // Configure sliders
    lowNoteSlider.setRange(0, 127, 1);
    highNoteSlider.setRange(0, 127, 1);
    rootNoteSlider.setRange(0, 127, 1);
    
    lowNoteSlider.addListener(this);
    highNoteSlider.addListener(this);
    rootNoteSlider.addListener(this);
    
    // Set up audio.  If a saved device state exists, pass it straight into the
    // first open so ALSA never briefly grabs the system default (44100/512)
    // before restoring the saved Delta-direct configuration.
    //
    // We open the 8 analog input channels and all 8 analog outputs so the Rec
    // tab can monitor the input on any output pair/single while pads and the
    // sequencer stay on main outputs 1-2.  The ICE1712 hardware streams are
    // 12 capture channels (8 analog + S/PDIF + mixer; only analog 0-7 requested)
    // and 10 playback channels (8 analog + S/PDIF; only analog 0-7 requested).
    // Older saved states have no input/output mask: migrate them to the
    // full-duplex device and request the default 8-in/8-out masks.
    {
        std::unique_ptr<juce::XmlElement> savedXml;
        if (configManager != nullptr)
        {
            const juce::String xmlText = configManager->getAudioDeviceStateXml();
            if (xmlText.isNotEmpty())
                savedXml = juce::XmlDocument::parse (xmlText);
        }

        if (savedXml != nullptr && savedXml->hasTagName ("DEVICESETUP"))
        {
            const juce::String outputName =
                savedXml->getStringAttribute ("audioDeviceName").isNotEmpty()
                    ? savedXml->getStringAttribute ("audioDeviceName")
                    : savedXml->getStringAttribute ("audioOutputDeviceName");

            if (savedXml->getStringAttribute ("audioInputDeviceName").isEmpty()
                && outputName.isNotEmpty())
            {
                if (savedXml->hasAttribute ("audioDeviceName"))
                    savedXml->setAttribute ("audioDeviceName", outputName);
                else
                    savedXml->setAttribute ("audioInputDeviceName", outputName);
            }

            // Always request the 8 analog inputs and all 8 analog outputs.
            // Removing explicit masks lets setAudioChannels(8, 8) apply its
            // default channel masks.
            savedXml->removeAttribute ("audioDeviceInChans");
            savedXml->removeAttribute ("audioDeviceOutChans");
        }

        setAudioChannels (8, 8, savedXml.get());
    }
    loadAudioSettings();

#if JUCE_LINUX
    if (auto* dev = deviceManager.getCurrentAudioDevice())
    {
        const auto deviceName = dev->getName();
        if (deviceName.containsIgnoreCase ("Delta 1010LT")
            || deviceName.containsIgnoreCase ("M1010LT"))
            prepareLinuxDeltaCaptureMixer();
    }
#endif
    
    // Note: Don't set a default buffer size here - it will override saved settings
    // The loadAudioSettings() method above will handle restoring the saved buffer
    
    // Start CPU timer for updates every 500ms
    cpuTimer.startTimer(500);

    // Looper status / progress / tempo-analysis polling.
    looperSourceMode.store (LooperSourceMode::clampMode (
        configManager != nullptr ? configManager->getLooperSourceMode()
                                 : LooperSourceMode::kDefault),
        std::memory_order_relaxed);
    looperVolume = juce::jlimit (0.0f, 1.0f,
        configManager != nullptr ? configManager->getLooperVolume() : 1.0f);
    looperEngine.setMasterVolume (looperVolume);
    sampleCard.setLooperVolume (looperVolume);
    sampleCard.setLooperSourceMode (looperSourceMode.load (std::memory_order_relaxed));
    looperTimer.startTimer (50);

    looperMidiChannel = configManager != nullptr
        ? juce::jlimit (1, 16, configManager->getLooperMidiChannel()) : kLooperMidiDefaultChannel;
    knobHubLooperMode = configManager != nullptr && configManager->getLooperKnobMode();
    looperQuantizeModePref = configManager != nullptr
        ? configManager->getLooperQuantizeMode() : 1;
    if (configManager != nullptr)
    {
        looperEngine.setQuantizeMode (configManager->getLooperQuantize()
                                          ? (LooperEngine::QuantizeMode) looperQuantizeModePref
                                          : LooperEngine::QuantizeMode::Off);
        looperEngine.setCountInEnabled (configManager->getLooperCountIn());
        const auto afterMode = configManager->getLooperAfterOverdub()
            ? LooperEngine::AfterRecordMode::Overdub
            : LooperEngine::AfterRecordMode::Play;
        for (int t = 0; t < looperEngine.getNumTracks(); ++t)
            looperEngine.setAfterRecordMode (t, afterMode);
    }
    if (auto* lp = sampleCard.getLooperControlPanel())
    {
        lp->setQuantizeMode (looperQuantizeModePref);
        lp->setQuantizeEnabled (looperEngine.getQuantizeMode() != LooperEngine::QuantizeMode::Off);
        lp->setCountInEnabled (looperEngine.isCountInEnabled());
        lp->setLooperMidiChannel (looperMidiChannel);
        lp->setKnobHubLooperMode (knobHubLooperMode);
    }
    looperEngine.setTempo (recBpmAtomic.load (std::memory_order_relaxed), 4);
    
    // Add change listener for audio device changes
    deviceManager.addChangeListener(this);
    
    // Load last session (sample, MIDI settings, directory)
    loadLastSession();

    // Restore the Rec tab's selected sound-card input source + input gain, and
    // wire the live post-gain peak atomics into the Rec-tab dB meter.
    recInputSource = JaibaInput::clampId (
        configManager != nullptr ? configManager->getRecInputSource() : 0);
    if (const auto* src = JaibaInput::find (recInputSource))
    {
        inputMonitorChL.store (src->channelA, std::memory_order_relaxed);
        inputMonitorChR.store (src->channelB, std::memory_order_relaxed);
    }
    sampleCard.setRecInputSource (recInputSource);

    recInputGainDb = juce::jlimit (-24.0f, 24.0f,
        configManager != nullptr ? configManager->getRecInputGainDb() : 0.0f);
    inputGainLinear.store (juce::Decibels::decibelsToGain (recInputGainDb),
                           std::memory_order_relaxed);
    sampleCard.setRecInputGain (recInputGainDb);
    sampleCard.setInputMeterSources (&inputPeakL, &inputPeakR);
    sampleCard.setLooperInputMeterSources (&looperInputPeakL, &looperInputPeakR);
    sampleCard.setLiveWaveformSource (&liveRecordingWaveform);

    // Rec tab monitor: route/volume are restored, but the Monitor toggle always
    // starts OFF each launch to prevent accidental feedback.
    recMonitorRoute = JaibaMonitor::clampId (
        configManager != nullptr ? configManager->getRecMonitorRoute()
                                 : JaibaMonitor::kDefaultRouteId);
    recMonitorVolume = juce::jlimit (0.0f, 1.0f,
        configManager != nullptr ? configManager->getRecMonitorVolume() : 1.0f);
    monitorRouteId.store (recMonitorRoute, std::memory_order_relaxed);
    monitorVolume.store (recMonitorVolume, std::memory_order_relaxed);
    monitorActive.store (false, std::memory_order_relaxed);
    sampleCard.setRecMonitorRoute (recMonitorRoute);
    sampleCard.setRecMonitorVolume (recMonitorVolume);
    sampleCard.setRecMonitorOn (false);
    
    // Start heartbeat — prints every 100ms on its own thread so we can see
    // exactly which intervals the message thread is blocked during sample loads.
    heartbeatThread.startThread(juce::Thread::Priority::low);

    // First-row title — replaces the old SVG logo.
    appTitleLabel.setText ("Jaiba - Sampler 1.0", juce::dontSendNotification);
    appTitleLabel.setJustificationType (juce::Justification::centred);
    appTitleLabel.setFont (juce::Font (juce::FontOptions (26.0f, juce::Font::bold)));
    appTitleLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
    appTitleLabel.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (appTitleLabel);

    // ── Seq tab wiring ──────────────────────────────────────────────────────────
    // The tab edits the live per-bank pattern directly; every edit marks the
    // bank's kit dirty so the unsaved-changes asterisk appears.
    sampleCard.setSequencerData (&seqPattern, padManager.padSettings);
    sampleCard.onSequenceEdited = [this]
    {
        markKitDirty();
        publishSeqPattern();
        applySeqMode();
    };

    // The Seq tab's Metro button needs the current tempo (recBpmAtomic for now;
    // Phase 2 promotes the tempo to the bank pattern).  Seed both tabs' metronome
    // controls from the live state so Rec and Seq always agree.
    sampleCard.getMetronomeBpm = [this]
    {
        return recBpmAtomic.load (std::memory_order_relaxed);
    };
    sampleCard.getMetronomeOn = [this]
    {
        return metronomeStandalone.load (std::memory_order_relaxed);
    };
    sampleCard.setMetronomeState (metronomeStandalone.load (std::memory_order_relaxed),
                                  metronomeVolume.load (std::memory_order_relaxed));
    sampleCard.setMetronomeBpm (recBpmAtomic.load (std::memory_order_relaxed));

    // Tempo sources ("songs") chosen / managed from the Seq tab.
    sampleCard.onTempoSourceChosen   = [this] (int group) { setActiveBankTempoGroup (group); };
    sampleCard.onNewSongRequested    = [this] { promptForNewSong(); };
    sampleCard.onRenameSongRequested = [this] { promptRenameSong(); };
    sampleCard.onDeleteSongRequested = [this] { promptDeleteSong(); };

    // Sequencer transport — the pool is resident, so playback survives bank switches.
    sampleCard.onSeqPlayRequested  = [this] { startSequencer(); };
    sampleCard.onSeqStopRequested  = [this] { stopSequencer(); };
    sampleCard.getSeqPlayheadTicks = [this] { return seqEngine.playheadTicks(); };
    sampleCard.getSeqPlayheadSongTicks = [this] { return seqEngine.playheadSongTicks(); };

    sampleCard.onSyncClickToggled = [this] (bool on) { setSeqSyncEnabled (on); };
    sampleCard.onSeqVolumeChanged = [this] (float v) { setSeqMasterVolume (v); };
    sampleCard.onSeqTimeSigChanged = [this] (int num, int den) { setClickTimeSig (num, den); };
    sampleCard.onSeqAuditionTrack = [this] (int track) { seqEngine.auditionTrack (track); };
    sampleCard.onSeqAuditionEnd   = [this] (int track) { seqEngine.endAudition (track); };
    sampleCard.onTrackEditApply   = [this] { applyTrackEdit (); };
    sampleCard.onTrackEditCancel  = [this] { cancelTrackEdit (); };
    sampleCard.onSeqTrackAction = [this] (int track, SeqTrackAction a)
    {
        handleSeqTrackAction (track, a);
    };
    sampleCard.onSeqEraseRequested = [this] { eraseSequencerHitsAction(); };
    sampleCard.onSeqClearRequested = [this] { clearSequencerAction(); };
    sampleCard.onSeqFromPadsRequested = [this] { resetTracksFromPadsAction(); };
    sampleCard.onSeqUndoRequested = [this] { undoSeq(); };
    sampleCard.onSwingChanged = [this] (float swing)
    {
        seqPattern.swing = swing;
        publishSeqPattern();
        markSessionDirty();
    };
    sampleCard.onCountInChanged = [this] (int bars)
    {
        seqPattern.countInBars = bars;
        markSessionDirty();
    };

    publishSeqPattern();
    refreshSeqTempoUI();
    applySeqOptions();

    // Restore the last UI theme (defaults to Dark).
    const auto savedTheme = configManager != nullptr
        ? configManager->getPropertiesFile()->getValue ("uiTheme")
        : juce::String ("dark");
    applyUiTheme (themeFromName (savedTheme));
}

MainComponent::~MainComponent()
{
    hexEditAnimator.removeChangeListener (this);
    hexEditAnimator.cancelAllAnimations (false);
    heartbeatThread.stopThread(500);
    masterVolumeKnob.setLookAndFeel(nullptr);
    cpuTimer.stopTimer();
    looperTimer.stopTimer();
    transientDetectionTimer.stopTimer();
    navDebounceTimer.stopTimer();
    inputRecordActive.store(false, std::memory_order_release);
    deviceManager.removeChangeListener(this);

    // Kill any active freeze/loop voices before audio shutdown.
    // PadAudioEngine owns the FFT worker thread — it will be stopped in its destructor.
    pad().muteOutput.store(true);
    pad().clearActiveSoundFlags();
    pad().forceStopAllVoices();
    pad().clearSoundsAndVoices();
    pad().allNotesOff(0, false);

    shutdownAudio();

    // The audio callback is now stopped, so the capture writer can be safely
    // deleted (which flushes and closes the WAV file).
    if (auto* writer = inputRecordWriter.exchange (nullptr, std::memory_order_acq_rel))
        delete writer;
}

//==============================================================================
void MainComponent::prepareToPlay(int samplesPerBlockExpected, double sampleRate)
{
    printf ("[AUDIO] prepareToPlay called  SR=%.0f  blockSize=%d\n",
            sampleRate, samplesPerBlockExpected);
    fflush (stdout);

    midiCollector.reset(sampleRate);

    // Build the physical-input -> compact-buffer channel map.  JUCE compacts
    // active input channels in ascending order, so buffer channel N is the Nth
    // active physical input.  Opening all 8 analog channels makes this the
    // identity map, but the table keeps capture correct if fewer are enabled.
    inputToBufferMap.fill (-1);
    activeOutputCount = 2;
    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        const auto activeInputs = device->getActiveInputChannels();
        int compact = 0;
        for (int phys = 0; phys < JaibaInput::kNumAnalogInputs; ++phys)
            if (activeInputs[phys])
                inputToBufferMap[(size_t) phys] = compact++;

        activeOutputCount = juce::jlimit (2, JaibaMonitor::kNumAnalogOutputs,
            (int) device->getActiveOutputChannels().countNumberOfSetBits());
    }

    // Pre-allocate the gain-application + monitor scratch (never resized on the
    // audio thread).
    inputCaptureScratch.setSize (2, juce::jmax (512, samplesPerBlockExpected),
                                 false, false, true);
    inputMonitorScratch.setSize (2, juce::jmax (4096, samplesPerBlockExpected),
                                 false, false, true);
    // Looper source scratch uses a safe ceiling (16 384 samples ≈ 341 ms at
    // 48 kHz) so an unexpectedly large device block can never silently truncate
    // loop capture.  JUCE also calls prepareToPlay() whenever the block size
    // changes, so samplesPerBlockExpected is authoritative under normal use.
    looperInputScratch.setSize (2, juce::jmax (16384, samplesPerBlockExpected),
                                false, false, true);
    looperSamplerScratch.setSize (2, juce::jmax (16384, samplesPerBlockExpected),
                                  false, false, true);

    // Allocate the Looper buffer for this device sample rate (audio is stopped
    // while prepareToPlay runs, so this never races the callback).
    looperEngine.prepare (sampleRate);
    looperEngine.setMasterVolume (looperVolume);
    sampleCard.setLooperVolume (looperVolume);
    sampleCard.setLooperSourceMode (looperSourceMode.load (std::memory_order_relaxed));

    // Delegate all audio engine initialization (FFT, EQ, voices) to PadManager.
    padManager.prepareToPlay(samplesPerBlockExpected, sampleRate);

    // Resident sequencer pool (FFT-less engines, lazily created per used track).
    seqEngine.prepareToPlay(sampleRate, samplesPerBlockExpected);

    // Inform EQDisplay of the current sample rate so biquad response rendering is correct.
    sampleCard.setEqSampleRate(sampleRate);

    // OPT 4: Wire spectrum callback — returns true only when new FFT data is ready.
    sampleCard.setEqSpectrumCallback([this](float* dest, int numBins) -> bool {
        return pad().getSpectrumSnapshot(dest, numBins);
    });

    const double periodMs = (double)samplesPerBlockExpected / sampleRate * 1000.0;
    auto* device = deviceManager.getCurrentAudioDevice();
    const char* driverType = device ? device->getTypeName().toRawUTF8() : "none";
    const int outLatency = device ? device->getOutputLatencyInSamples() : 0;
    const double outLatencyMs = sampleRate > 0.0 ? (double)outLatency / sampleRate * 1000.0 : 0.0;
    printf ("[LATENCY-REPORT] Period: %d samples = %.2f ms  Output latency: %d samples = %.2f ms  SR: %.0f Hz  Driver: %s\n",
            samplesPerBlockExpected, periodMs, outLatency, outLatencyMs, sampleRate, driverType);
    fflush (stdout);
}

void MainComponent::getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill)
{
#if JUCE_LINUX
    promoteAudioThreadToRealtime();
#endif

    // ── Input capture + monitor source copy (Rec tab) ────────────────────────
    // Read the selected sound-card inputs BEFORE clearing/rendering the outputs.
    // With 8 inputs + 8 outputs, AudioSourcePlayer presents the active input
    // channels in buffer channels 0..7.  Post-gain peaks feed the meter; while
    // recording the gained samples go to the WAV writer; when monitoring is on
    // the post-gain source is copied to inputMonitorScratch for output routing.
    {
        const bool recording = inputRecordActive.load (std::memory_order_acquire);
        auto* writer = recording ? inputRecordWriter.load (std::memory_order_relaxed)
                                 : nullptr;
        const bool monitorOn = monitorActive.load (std::memory_order_relaxed);

        const int physL = (recording ? inputRecordChL.load (std::memory_order_relaxed)
                                     : inputMonitorChL.load (std::memory_order_relaxed));
        const int physR = (recording ? inputRecordChR.load (std::memory_order_relaxed)
                                     : inputMonitorChR.load (std::memory_order_relaxed));

        const int bufL = (physL >= 0 && physL < JaibaInput::kNumAnalogInputs)
                            ? inputToBufferMap[(size_t) physL] : -1;
        const int bufR = (physR >= 0 && physR < JaibaInput::kNumAnalogInputs)
                            ? inputToBufferMap[(size_t) physR] : -1;
        const int numCh = bufferToFill.buffer->getNumChannels();
        const int n     = bufferToFill.numSamples;
        const float gain = inputGainLinear.load (std::memory_order_relaxed);

        const int monCapacity = juce::jmax (0, inputMonitorScratch.getNumSamples());
        float* monL = (monitorOn && inputMonitorScratch.getNumChannels() > 0)
                        ? inputMonitorScratch.getWritePointer (0) : nullptr;
        float* monR = (monitorOn && inputMonitorScratch.getNumChannels() > 1)
                        ? inputMonitorScratch.getWritePointer (1) : nullptr;
        if (monitorOn && monCapacity > 0)
            inputMonitorScratch.clear (0, juce::jmin (n, monCapacity));

        float peakL = 0.0f;
        float peakR = 0.0f;

        if (bufL >= 0 && bufL < numCh)
        {
            const float* left = bufferToFill.buffer->getReadPointer (
                bufL, bufferToFill.startSample);
            const bool stereoInput = (bufR >= 0 && bufR < numCh);
            const float* right = stereoInput
                ? bufferToFill.buffer->getReadPointer (bufR, bufferToFill.startSample)
                : left;

            if (writer != nullptr)
            {
                const int maxChunk = juce::jmax (1, inputCaptureScratch.getNumSamples());
                int pos = 0;

                while (pos < n)
                {
                    const int chunk = juce::jmin (n - pos, maxChunk);
                    float* dstL = inputCaptureScratch.getWritePointer (0);
                    float* dstR = inputCaptureScratch.getNumChannels() > 1
                                    ? inputCaptureScratch.getWritePointer (1) : dstL;

                    for (int i = 0; i < chunk; ++i)
                    {
                        const float l = left[pos + i] * gain;
                        const float rSample = stereoInput ? right[pos + i] * gain : l;
                        dstL[i] = l;
                        dstR[i] = rSample;
                        peakL = juce::jmax (peakL, std::abs (l));
                        if (stereoInput)
                            peakR = juce::jmax (peakR, std::abs (rSample));

                        const int mi = pos + i;
                        if (monL != nullptr && mi < monCapacity)
                        {
                            monL[mi] = l;
                            if (monR != nullptr)
                                monR[mi] = rSample;
                        }
                    }

                    // Feed the live waveform display with the post-gain take.
                    liveRecordingWaveform.pushBlock (dstL, dstR, chunk);

                    const float* ptrs[2] = { dstL, dstR };
                    writer->write (ptrs, chunk);
                    pos += chunk;
                }

                if (! stereoInput)
                    peakR = peakL;
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    const float l = left[i] * gain;
                    const float rSample = stereoInput ? right[i] * gain : l;
                    peakL = juce::jmax (peakL, std::abs (l));
                    if (stereoInput)
                        peakR = juce::jmax (peakR, std::abs (rSample));

                    if (monL != nullptr && i < monCapacity)
                    {
                        monL[i] = l;
                        if (monR != nullptr)
                            monR[i] = rSample;
                    }
                }

                if (! stereoInput)
                    peakR = peakL;
            }
        }

        inputPeakL.store (peakL, std::memory_order_relaxed);
        inputPeakR.store (peakR, std::memory_order_relaxed);
    }

    // ── Looper input copy + meter ────────────────────────────────────────────
    // The Looper can target a specific sound-card input independently of the
    // Rec tab, so capture it here while the input buffer is still intact.  Its
    // meter always shows the selected input source (post input Gain).
    {
        const int loopCapacity = juce::jmax (0, looperInputScratch.getNumSamples());
        float* dstL = looperInputScratch.getNumChannels() > 0
                          ? looperInputScratch.getWritePointer (0) : nullptr;
        float* dstR = looperInputScratch.getNumChannels() > 1
                          ? looperInputScratch.getWritePointer (1) : dstL;
        if (loopCapacity > 0)
            looperInputScratch.clear (0, juce::jmin (bufferToFill.numSamples, loopCapacity));

        float loopPeakL = 0.0f;
        float loopPeakR = 0.0f;

        const int loopMode = looperSourceMode.load (std::memory_order_relaxed);
        int physL = -1;
        int physR = -1;

        if (LooperSourceMode::isDirectInput (loopMode))
        {
            if (const auto* src = JaibaInput::find (
                    LooperSourceMode::directInputId (loopMode)))
            {
                physL = src->channelA;
                physR = src->channelB;
            }
        }
        else
        {
            // Rec input / Input + Sampler / Sampler mix meter: show the Rec-tab
            // selected input source.
            physL = inputMonitorChL.load (std::memory_order_relaxed);
            physR = inputMonitorChR.load (std::memory_order_relaxed);
        }

        const int bufL = (physL >= 0 && physL < JaibaInput::kNumAnalogInputs)
                            ? inputToBufferMap[(size_t) physL] : -1;
        const int bufR = (physR >= 0 && physR < JaibaInput::kNumAnalogInputs)
                            ? inputToBufferMap[(size_t) physR] : -1;
        const int numCh = bufferToFill.buffer->getNumChannels();
        const int n = bufferToFill.numSamples;
        const float gain = inputGainLinear.load (std::memory_order_relaxed);

        if (bufL >= 0 && bufL < numCh && dstL != nullptr)
        {
            const float* left = bufferToFill.buffer->getReadPointer (
                bufL, bufferToFill.startSample);
            const bool stereoInput = (bufR >= 0 && bufR < numCh);
            const float* right = stereoInput
                ? bufferToFill.buffer->getReadPointer (bufR, bufferToFill.startSample)
                : left;
            const int copyLen = juce::jmin (n, loopCapacity);

            for (int i = 0; i < copyLen; ++i)
            {
                const float l = left[i] * gain;
                const float rSample = stereoInput ? right[i] * gain : l;
                dstL[i] = l;
                if (dstR != nullptr)
                    dstR[i] = rSample;
                loopPeakL = juce::jmax (loopPeakL, std::abs (l));
                loopPeakR = juce::jmax (loopPeakR, std::abs (rSample));
            }
        }

        looperInputPeakL.store (loopPeakL, std::memory_order_relaxed);
        looperInputPeakR.store (loopPeakR, std::memory_order_relaxed);
    }

    // Build two views: all active analog outputs (for monitor routing) and the
    // main 1-2 pair (pads, sequencer, click, test tone).  All outputs are cleared
    // first so unused outputs (3-8) stay silent unless monitor is routed there.
    const int numOutCh = juce::jlimit (2, JaibaMonitor::kNumAnalogOutputs,
        juce::jmin (activeOutputCount, bufferToFill.buffer->getNumChannels()));
    float* outPtrs[8] = { nullptr, nullptr, nullptr, nullptr,
                          nullptr, nullptr, nullptr, nullptr };
    for (int ch = 0; ch < numOutCh; ++ch)
        outPtrs[ch] = bufferToFill.buffer->getWritePointer (ch, bufferToFill.startSample);
    juce::AudioBuffer<float> outputBuffer (outPtrs, numOutCh, bufferToFill.numSamples);

    const int mainCh = juce::jmin (2, numOutCh);
    float* mainPtrs[2] = { outPtrs[0], outPtrs[1] };
    juce::AudioBuffer<float> mainBuffer (mainPtrs, mainCh, bufferToFill.numSamples);

    // muteOutput is set true by the message thread during sample-change to guarantee a
    // silent, zeroed buffer while the sampler is being rebuilt.  Checked atomically so
    // the audio thread sees it within one block (~6 ms) with no locks required.
    outputBuffer.clear();
    if (pad().muteOutput.load())
        return;

    // ── Block budget monitor ─────────────────────────────────────────────────────
    // Measure total time spent in this callback. Anything over half the buffer duration
    // risks an underrun.  Budget = bufferSize / sampleRate * 1e6 us.
    const juce::int64 blockStartTicks = juce::Time::getHighResolutionTicks();

    audioMidiMessages.clear();
    audioIncomingMidi.clear();
    midiCollector.removeNextBlockOfMessages(audioIncomingMidi, bufferToFill.numSamples);
    audioMidiMessages.addEvents(audioIncomingMidi, 0, bufferToFill.numSamples, 0);

    // ── MIDI-to-audio latency measurement ────────────────────────────────────────
    // Store measured latency in an atomic — CPU timer on message thread prints it.
    // No printf here: printf+fflush in the audio thread adds ~1ms latency on Windows.
    {
        const juce::int64 noteTick = pad().midiNoteOnTicks.exchange(0, std::memory_order_relaxed);
        if (noteTick != 0)
        {
            const double ticksPerUs = juce::Time::getHighResolutionTicksPerSecond() / 1.0e6;
            const juce::int64 now   = juce::Time::getHighResolutionTicks();
            pad().lastMidiLatencyUs.store((juce::int64)((double)(now - noteTick) / ticksPerUs),
                                    std::memory_order_relaxed);
        }
    }

    // Delegate all per-pad audio rendering + EQ + FFT + normGain + volumeGain to PadManager.
    // PadManager also applies master volume after mixing all pads.
    padManager.renderNextBlock(mainBuffer, audioMidiMessages, 0, bufferToFill.numSamples);

    // ── Beat clock + metronome beep ──────────────────────────────────────────
    // Runs whenever the standalone metronome / sequencer click is on.  Input
    // recording itself no longer arms the beat clock (the old pattern recorder
    // waited for beat 0; the Rec tab now captures immediately).
    {
        const double sr = pad().getSampleRate();
        if (sr > 0.0)
        {
            const bool clockOn = metronomeStandalone.load (std::memory_order_relaxed);

            if (clockOn)
            {
                // ── Click sync with the Looper ────────────────────────────────
                // Whenever a loop is playing (or is about to start in this same
                // block), derive the beat directly from the loop playhead.  That
                // locks tempo + downbeat phase no matter whether the metronome was
                // already running before Play, or is switched on mid-loop.
                int loopTrack = looperEngine.getNumTracks() > 0 ? 0 : -1;
                for (int t = 0; t < looperEngine.getNumTracks(); ++t)
                {
                    const int st = looperEngine.getState (t);
                    const int rq = looperEngine.getRequestedState (t);
                    if (st == LooperEngine::Recording || st == LooperEngine::Playing
                        || st == LooperEngine::Overdubbing
                        || rq == LooperEngine::Recording || rq == LooperEngine::Playing
                        || rq == LooperEngine::Overdubbing)
                    {
                        loopTrack = t;
                        break;
                    }
                }
                const int loopState = loopTrack >= 0 ? looperEngine.getState (loopTrack) : (int) LooperEngine::Idle;
                const int loopReq   = loopTrack >= 0 ? looperEngine.getRequestedState (loopTrack) : (int) LooperEngine::Idle;
                const int loopLen   = loopTrack >= 0 ? looperEngine.getLoopLengthSamples (loopTrack) : 0;

                const bool loopWillStart =
                    (loopReq == LooperEngine::Playing || loopReq == LooperEngine::Overdubbing)
                    && (loopState == LooperEngine::Idle
                        || loopState == LooperEngine::Stopped
                        || loopState == LooperEngine::Recording)
                    && (loopState == LooperEngine::Recording || loopLen > 0);
                const bool loopIsPlaying =
                    (loopReq == LooperEngine::Playing || loopReq == LooperEngine::Overdubbing)
                    && (loopState == LooperEngine::Playing || loopState == LooperEngine::Overdubbing)
                    && loopLen > 0;
                const bool loopSyncActive = loopWillStart || loopIsPlaying;

                double clockBpm = recBpmAtomic.load (std::memory_order_relaxed);
                if (loopSyncActive)
                {
                    const double loopBpm = looperDetectedBpm.load (std::memory_order_relaxed);
                    if (loopBpm > 0.0)
                        clockBpm = loopBpm;
                }

                const double bps   = clockBpm / 60.0;
                const double delta = (double)bufferToFill.numSamples / sr * bps;
                const double oldBeat = recSongBeatPos.load (std::memory_order_relaxed);
                double newBeat = oldBeat + delta;

                if (loopSyncActive)
                {
                    const double loopSeconds = loopWillStart
                        ? 0.0
                        : (loopTrack >= 0 ? (double) looperEngine.getPlayheadSamples (loopTrack) : 0.0) / sr;
                    newBeat = loopSeconds * bps;

                    if (! looperBeatWasPlaying)
                    {
                        // Loop starting from the top: fire the downbeat now.
                        // Metronome enabled mid-loop: click immediately if we are
                        // right on a beat, otherwise wait for the next boundary.
                        const int beatIndex = (int) std::floor (newBeat);
                        const double frac   = newBeat - (double) beatIndex;
                        recLastBeat = (frac < 0.10) ? beatIndex - 1 : beatIndex;
                    }
                    else if (newBeat < oldBeat - 1e-9)
                    {
                        // Loop wrapped -> click the downbeat again.
                        recLastBeat = -1;
                    }

                    looperBeatWasPlaying = true;
                }
                else
                {
                    looperBeatWasPlaying = false;

                    // Fall back to sequencer playhead sync when no loop is playing.
                    if (syncClickToSeq.load (std::memory_order_relaxed)
                        && seqEngine.isPlaying())
                    {
                        const double ppq = (double) juce::jmax (1, seqEngine.patternPpq());
                        newBeat = seqEngine.playheadTicks() / ppq;

                        // The pattern wrapped: click the downbeat again.
                        if (newBeat < oldBeat)
                            recLastBeat = -1;
                    }
                }

                recSongBeatPos.store (newBeat, std::memory_order_relaxed);

                // ── Beat boundary ─────────────────────────────────────────────
                {
                    const double beat = recSongBeatPos.load (std::memory_order_relaxed);
                    const int beatInt = (int) std::floor (beat);

                    if (beatInt > recLastBeat)
                    {
                        recLastBeat = beatInt;

                        // An armed Play (sync on, click already running) drops the
                        // pattern in on exactly this beat: work out where inside the
                        // block the boundary fell and pre-offset the playhead.
                        if (seqStartPending.exchange (false, std::memory_order_acq_rel))
                        {
                            const double frac = delta > 0.0
                                ? juce::jlimit (0.0, 1.0, ((double) beatInt - oldBeat) / delta)
                                : 0.0;
                            const int k = juce::jlimit (0, juce::jmax (0, bufferToFill.numSamples - 1),
                                                        (int) std::round (frac * (double) bufferToFill.numSamples));

                            const double bpmNow = juce::jlimit (20.0, 300.0,
                                                recBpmAtomic.load (std::memory_order_relaxed));
                            const double seqPpq = (double) juce::jmax (1, seqEngine.patternPpq());
                            const double tps    = bpmNow / 60.0 * seqPpq / sr;

                            seqEngine.beginPlaybackAt (-(double) k * tps);
                        }

                        recMetroBeepLeft  = (int)(sr * 0.020);  // 20ms burst
                        recMetroBeepPhase = 0.0;

                        // Accent the bar's first beat; compound meters also
                        // accent each dotted-quarter pulse.
                        recMetroBeepFreq = SeqClick::pitchFor (
                            SeqClick::accentFor (beatInt,
                                                 clickBeatsPerBar.load (std::memory_order_relaxed),
                                                 clickDenominator.load (std::memory_order_relaxed)));
                    }
                }
            }

            if (! clockOn)
            {
                looperBeatWasPlaying = false;

                // A start armed while the click was running must not hang if the
                // click stops before the next beat arrives.
                if (seqStartPending.exchange (false, std::memory_order_acq_rel))
                    seqEngine.beginPlaybackAt (0.0);
            }
        }
    }

    // ── Sequencer pool ────────────────────────────────────────────────────────
    // Rendered after the beat clock so an armed start can drop in mid-block.
    // Sample-accurate step playback from its own resident engines, so it keeps
    // sounding across bank switches.  It applies master volume itself (the pad mix
    // above already carries it), exactly like the metronome beep does.
    seqEngine.processBlock (bufferToFill.numSamples,
                            mainBuffer,
                            recBpmAtomic.load (std::memory_order_relaxed),
                            padManager.getMasterVolume());

    // ── Looper sampler-mix capture ───────────────────────────────────────────
    // Copy pads + sequencer (master volume already applied) BEFORE the metronome
    // click, test tone, loop playback or input monitor are added.  Used when the
    // Looper source includes "Sampler mix".
    {
        const int cap = juce::jmin (bufferToFill.numSamples,
                                    looperSamplerScratch.getNumSamples());
        const int mainCh = mainBuffer.getNumChannels();
        const int dstCh  = looperSamplerScratch.getNumChannels();

        if (cap > 0)
        {
            for (int c = 0; c < dstCh; ++c)
            {
                float* dst = looperSamplerScratch.getWritePointer (c);
                const float* src = mainCh > 0
                    ? mainBuffer.getReadPointer (juce::jmin (c, mainCh - 1))
                    : nullptr;
                if (src != nullptr)
                    std::memcpy (dst, src, sizeof (float) * (size_t) cap);
                else
                    std::fill (dst, dst + cap, 0.0f);
            }

        }
    }

    // Mix metronome beep (finishes even after clock stops).  Kept after the
    // sampler-mix capture so clicks are never recorded into a loop.
    {
        const double sr = pad().getSampleRate();
        if (sr > 0.0 && recMetroBeepLeft > 0)
        {
            const double phaseInc = juce::MathConstants<double>::twoPi * recMetroBeepFreq / sr;
            const int n  = juce::jmin (recMetroBeepLeft, bufferToFill.numSamples);
            const float mv  = padManager.getMasterVolume();
            const float vol = metronomeVolume.load (std::memory_order_relaxed);

            for (int ch = 0; ch < mainBuffer.getNumChannels(); ++ch)
            {
                float* data = mainBuffer.getWritePointer (ch);
                for (int i = 0; i < n; ++i)
                {
                    const float t   = (float)(i + 0.5f) / (float)n;
                    const float env = std::sin (t * juce::MathConstants<float>::pi);
                    data[i] += (float)(std::sin (recMetroBeepPhase + (double)i * phaseInc)
                                       * vol * env * mv);
                }
            }
            recMetroBeepPhase += phaseInc * n;
            while (recMetroBeepPhase >= juce::MathConstants<double>::twoPi)
                recMetroBeepPhase -= juce::MathConstants<double>::twoPi;
            recMetroBeepLeft -= n;
        }
    }

    // ── Live capture (Record mode) ────────────────────────────────────────────
    // Sample-accurate: the pool has already advanced its playhead to the end of
    // this block, so an event at offset i is (numSamples - i) samples back from it.
    // Only the timestamp is computed here; note -> pad happens on the message
    // thread, which keeps padSettings out of the audio thread.  A note-off is
    // paired with its note-on (across blocks, via pendingSeqNotes) so each hit
    // records how long it was actually held instead of always gating at one step.
    const bool seqCaptureNow = seqRecording.load (std::memory_order_relaxed)
                               && seqEngine.isPlaying();

    if (! seqCaptureNow)
    {
        // Forget any held note-ons so a later session cannot pair a stale note-off
        // with a note that is no longer being captured.
        for (auto& p : pendingSeqNotes) p.active = false;
    }
    else
    {
        const double sr = pad().getSampleRate();

        if (sr > 0.0)
        {
            const int    ppq   = juce::jmax (1, seqEngine.patternPpq());
            const double bpm   = juce::jlimit (20.0, 300.0,
                                   recBpmAtomic.load (std::memory_order_relaxed));
            const double tps   = bpm / 60.0 * (double) ppq / sr;
            const double endT  = seqEngine.playheadTicks();
            const int    total = juce::jmax (1, seqEngine.patternTotalTicks());

            for (const auto meta : audioMidiMessages)
            {
                const auto msg  = meta.getMessage();
                const int  note = msg.getNoteNumber();
                const int  ch   = msg.getChannel();
                const int  beforeEnd = bufferToFill.numSamples - meta.samplePosition;

                if (msg.isNoteOn())
                {
                    const int tick = SequencerCapture::tickFor (endT, beforeEnd, tps, total);

                    // Remember the note-on so its note-off (possibly in a later
                    // block) can measure the held length.  A retrigger before the
                    // note-off simply overwrites the slot.
                    PendingSeqNote* slot = nullptr;
                    for (auto& p : pendingSeqNotes)
                        if (p.active && p.note == note && p.channel == ch) { slot = &p; break; }
                    if (slot == nullptr)
                        for (auto& p : pendingSeqNotes)
                            if (! p.active) { slot = &p; break; }

                    if (slot != nullptr)
                    {
                        slot->note     = note;
                        slot->channel  = ch;
                        slot->tick     = tick;
                        slot->velocity = msg.getFloatVelocity();
                        slot->active   = true;
                    }

                    SeqCaptureEvent ev;
                    ev.note     = note;
                    ev.channel  = ch;
                    ev.tick     = tick;
                    ev.velocity = msg.getFloatVelocity();
                    ev.gate     = 0;   // unknown until the note is released
                    pushSeqCapture (ev);
                }
                else if (msg.isNoteOff())
                {
                    PendingSeqNote* slot = nullptr;
                    for (auto& p : pendingSeqNotes)
                        if (p.active && p.note == note && p.channel == ch) { slot = &p; break; }
                    if (slot == nullptr) continue;   // no captured note-on to pair with

                    const int offTick = SequencerCapture::tickFor (endT, beforeEnd, tps, total);
                    int gate = offTick - slot->tick;
                    if (gate <= 0) gate += total;    // held across the loop wrap

                    SeqCaptureEvent ev;
                    ev.note     = note;
                    ev.channel  = ch;
                    ev.tick     = slot->tick;        // pair with the note-on's hit
                    ev.velocity = slot->velocity;
                    ev.gate     = juce::jmax (1, gate);
                    pushSeqCapture (ev);

                    slot->active = false;
                }
            }
        }
    }

    if (sineWaveActive)
    {
        const double sampleRate = pad().getSampleRate();
        if (sampleRate > 0)
        {
            const double phaseIncrement = sineWaveFrequency * juce::MathConstants<double>::twoPi / sampleRate;

            for (int channel = 0; channel < mainBuffer.getNumChannels(); ++channel)
            {
                float* channelData = mainBuffer.getWritePointer(channel);

                for (int i = 0; i < bufferToFill.numSamples; ++i)
                {
                    channelData[i] += (float)(std::sin(sineWavePhase + i * phaseIncrement) * sineWaveAmplitude);
                }
            }

            sineWavePhase += phaseIncrement * bufferToFill.numSamples;
            while (sineWavePhase >= juce::MathConstants<double>::twoPi)
                sineWavePhase -= juce::MathConstants<double>::twoPi;
        }
    }

    // ── Looper recording + auto-loop playback ────────────────────────────────
    // Source mode: 0 = Rec input, 1 = Sampler mix, 2 = both (sum).  Sampler mix
    // was copied before click/test-tone/loop playback, so a loop never records
    // itself or the metronome.  Playback is added to the main 1-2 pad/seq bus.
    {
        // prepareToPlay() sizes both scratch buffers to the device's maximum
        // expected block; this assertion catches an unexpected block growth.
        jassert (bufferToFill.numSamples <= looperInputScratch.getNumSamples()
                 && bufferToFill.numSamples <= looperSamplerScratch.getNumSamples());
        const int cap = juce::jmin (bufferToFill.numSamples,
            juce::jmin (looperInputScratch.getNumSamples(),
                        looperSamplerScratch.getNumSamples()));
        const float* inL = nullptr;
        const float* inR = nullptr;
        const int mode = looperSourceMode.load (std::memory_order_relaxed);

        if (cap > 0)
        {
            const float* inputL = looperInputScratch.getNumChannels() > 0
                ? looperInputScratch.getReadPointer (0) : nullptr;
            const float* inputR = looperInputScratch.getNumChannels() > 1
                ? looperInputScratch.getReadPointer (1) : inputL;
            const float* samplerL = looperSamplerScratch.getNumChannels() > 0
                ? looperSamplerScratch.getReadPointer (0) : nullptr;
            const float* samplerR = looperSamplerScratch.getNumChannels() > 1
                ? looperSamplerScratch.getReadPointer (1) : samplerL;

            if (mode == LooperSourceMode::kSamplerMix)
            {
                inL = samplerL;
                inR = samplerR;
            }
            else if (mode == LooperSourceMode::kBoth)
            {
                float* mixL = looperSamplerScratch.getWritePointer (0);
                float* mixR = looperSamplerScratch.getWritePointer (1);
                for (int i = 0; i < cap; ++i)
                {
                    mixL[i] += (inputL != nullptr ? inputL[i] : 0.0f);
                    mixR[i] += (inputR != nullptr ? inputR[i] : 0.0f);
                }
                inL = mixL;
                inR = mixR;
            }
            else
            {
                inL = inputL;
                inR = inputR;
            }

            looperEngine.syncBeatClock (
                metronomeStandalone.load (std::memory_order_relaxed),
                recSongBeatPos.load (std::memory_order_relaxed));
            looperEngine.process (mainBuffer, inL, inR, nullptr, cap);
        }
    }

    // ── Input monitor routing ────────────────────────────────────────────────
    // Added after the pad/seq/metronome mix.  Routing to Out 1-2 sums the monitor
    // into the main mix; any other output leaves pads/seq on 1-2 untouched.
    if (monitorActive.load (std::memory_order_relaxed))
    {
        const bool monitorLoopInput =
            monitorUseLooperInput.load (std::memory_order_relaxed);
        const auto& monitorBuffer = monitorLoopInput ? looperInputScratch
                                                     : inputMonitorScratch;

        const auto* route = JaibaMonitor::find (
            monitorRouteId.load (std::memory_order_relaxed));
        const float mv = juce::jlimit (0.0f, 1.0f,
            monitorVolume.load (std::memory_order_relaxed));
        const int monN = juce::jmin (bufferToFill.numSamples,
                                     monitorBuffer.getNumSamples());

        if (route != nullptr && mv > 0.0f && monN > 0
            && monitorBuffer.getNumChannels() >= 2)
        {
            const float* inL = monitorBuffer.getReadPointer (0);
            const float* inR = monitorBuffer.getReadPointer (1);

            bool sourceStereo = inputMonitorChR.load (std::memory_order_relaxed) >= 0;
            if (monitorLoopInput)
            {
                const int loopMode = looperSourceMode.load (std::memory_order_relaxed);
                if (LooperSourceMode::isDirectInput (loopMode))
                {
                    const auto* src = JaibaInput::find (
                        LooperSourceMode::directInputId (loopMode));
                    sourceStereo = src != nullptr && src->isStereo();
                }
            }
            const int chA = route->channelA;
            const int chB = route->channelB;
            float* outA = (chA >= 0 && chA < outputBuffer.getNumChannels())
                            ? outputBuffer.getWritePointer (chA) : nullptr;
            float* outB = (chB >= 0 && chB < outputBuffer.getNumChannels())
                            ? outputBuffer.getWritePointer (chB) : nullptr;

            if (outA != nullptr && outB != nullptr)
            {
                if (sourceStereo)
                {
                    for (int i = 0; i < monN; ++i)
                    {
                        outA[i] += inL[i] * mv;
                        outB[i] += inR[i] * mv;
                    }
                }
                else
                {
                    for (int i = 0; i < monN; ++i)
                    {
                        outA[i] += inL[i] * mv;
                        outB[i] += inL[i] * mv;
                    }
                }
            }
            else if (outA != nullptr)
            {
                if (sourceStereo)
                {
                    for (int i = 0; i < monN; ++i)
                        outA[i] += (inL[i] + inR[i]) * 0.5f * mv;
                }
                else
                {
                    for (int i = 0; i < monN; ++i)
                        outA[i] += inL[i] * mv;
                }
            }
        }
    }

    // Master volume is applied by PadManager::renderNextBlock — do NOT apply it again here.

    // ── Block budget monitor ─────────────────────────────────────────────────────
    // Print a warning if this block took more than 50% of its time budget.
    // Only evaluated every 512 blocks (~3s @ 44.1kHz/256) to avoid print overhead.
    {
        static int blockCounter = 0;
        if (++blockCounter >= 512)
        {
            blockCounter = 0;
            const juce::int64 blockEndTicks = juce::Time::getHighResolutionTicks();
            const double ticksPerUs  = juce::Time::getHighResolutionTicksPerSecond() / 1.0e6;
            const double elapsedUs   = (double)(blockEndTicks - blockStartTicks) / ticksPerUs;
            const double budgetUs    = (double)bufferToFill.numSamples / pad().getSampleRate() * 1.0e6;
            juce::ignoreUnused(elapsedUs, budgetUs);
        }
    }

    // ── Output peak measurement (for level meter) ────────────────────────────────
    // Measured last — after padManager render, metronome beep, and sine wave — so
    // master volume is already applied and all pads are included.
    // Uses startSample offset so the scan covers exactly the region JUCE filled.
    {
        float peakL = 0.0f, peakR = 0.0f;
        const int nCh = mainBuffer.getNumChannels();
        auto* dataL = mainBuffer.getReadPointer(0);
        auto* dataR = nCh > 1
                    ? mainBuffer.getReadPointer(1)
                    : dataL;
        for (int i = 0; i < bufferToFill.numSamples; ++i)
        {
            peakL = juce::jmax(peakL, std::abs(dataL[i]));
            peakR = juce::jmax(peakR, std::abs(dataR[i]));
        }
        outputPeakLevelL.store(peakL, std::memory_order_relaxed);
        outputPeakLevelR.store(peakR, std::memory_order_relaxed);
    }

    // ── Fullscreen FFT visualizer feed ───────────────────────────────────────────
    // Only pushes samples when the visualizer is visible — zero cost otherwise.
    // Feeds the final master mix (post pad sum, metronome, sine wave, master volume),
    // summed to mono so the visualizer reacts to the true output regardless of
    // which channel(s) carry the signal.
    if (fftVisualizer.isVisible())
    {
        const int n = juce::jmin(bufferToFill.numSamples, 2048);
        float monoBuf[2048];
        const int nCh = mainBuffer.getNumChannels();
        auto* left = mainBuffer.getReadPointer(0);

        if (nCh > 1)
        {
            auto* right = mainBuffer.getReadPointer(1);
            for (int i = 0; i < n; ++i)
                monoBuf[i] = (left[i] + right[i]) * 0.5f;
        }
        else
        {
            for (int i = 0; i < n; ++i)
                monoBuf[i] = left[i];
        }

        fftVisualizer.pushSamples(monoBuf, n);
    }
}

void MainComponent::releaseResources()
{
    seqEngine.releaseResources();
}

//==============================================================================
void MainComponent::paint(juce::Graphics& g)
{
    // Main canvas / dark surfaces use rich-black; the header/transport strip
    // uses dark-green.
    g.fillAll(Theme::background());
    g.setColour(Theme::card());
    g.fillRect(0, 0, getWidth(), cardMaximized ? 44 : 90);

    // Line above footer (footer is 50px from bottom)
    g.setColour(Theme::outline());
    auto footerY = getHeight() - 55;
    g.drawHorizontalLine(footerY, 20, getWidth() - 20);

    // Draw dark outline around top-level buttons
    g.setColour(Theme::outline());
    g.drawRect(menuButton.getBounds(), 1);
    g.drawRect(kitButton.getBounds(), 1);
    g.drawRect(kitPrevButton.getBounds(), 1);
    g.drawRect(kitNextButton.getBounds(), 1);
    if (gjmStatusLabel.isVisible() && gjmStatusLabel.getWidth() > 0)
        g.drawRect(gjmStatusLabel.getBounds(), 1);
    g.drawRect(resetButton.getBounds(), 1);
    g.drawRect(baseTuningLabel.getBounds(), 1);
    g.drawRect(testToneButton.getBounds(), 1);
    g.drawRect(masterVolumeKnob.getBounds(), 1);
    if (hexViewButton.isVisible())
        g.drawRect(hexViewButton.getBounds(), 1);
    if (editPadButton.isVisible())
        g.drawRect(editPadButton.getBounds(), 1);
}

void MainComponent::paintOverChildren(juce::Graphics& g)
{
    // While the Seq view is maximised the card covers the whole window, so the
    // top-bar kit/session name bezel would linger as a stray outline over the
    // sequencer.  Skip it in that state.
    if (cardMaximized)
        return;

    // Draw decorative kit-name panel border after children have painted.
    // The label itself draws its own solid background; we add glow + top-edge highlight.
    const auto b = kitNameLabel.getBounds().toFloat();
    const bool hasKit = kitNameLabel.getText() != "no kit loaded";

    // Outer dark bezel (just outside the label bounds — doesn't cover text)
    g.setColour(juce::Colour(0xFF001C1C));
    g.drawRoundedRectangle(b.expanded(1.0f), 5.0f, 1.5f);

    // Inner top-edge highlight — simulates a backlit edge
    g.setColour(hasKit ? juce::Colour(0x6000E676) : juce::Colour(0x3000E676));
    g.drawLine(b.getX() + 5.0f, b.getY() + 1.0f,
               b.getRight() - 5.0f, b.getY() + 1.0f, 1.0f);

    // Subtle rim glow
    g.setColour(hasKit ? juce::Colour(0xFF001C1C) : juce::Colour(0xFF001C1C));
    g.drawRoundedRectangle(b, 4.0f, 1.0f);
}

void MainComponent::resized()
{
    // Guard against recursive resizing
    static bool isResizing = false;
    if (isResizing) return;
    isResizing = true;

    constexpr int kTopBarH   = 90;
    constexpr int kGlobCtrlH = 40;
    // Bank control row runs permanently at the taller, touch-friendly height.
    constexpr int bankRowH = 52;
    constexpr int kPadRowMax = 62;    // preferred pad row height (rectangular pads, another 20% lower)
    constexpr int kPadRowMin = 50;    // smallest still-finger-sized pad row
    constexpr int kCardMinH  = 150;
    constexpr int kHMargin   = 20;
    constexpr int kGap       = 10;

    // On the 11.6" touch panel the window is only ~650-720 px tall, so the pad
    // rows shrink a little when needed instead of letting the sample card push
    // the footer off the bottom of the window.
    const auto fixedRowsFor = [&](int padH)
    {
        return kTopBarH + bankRowH + padH + padH + kGap + kGap;
    };

    int padRowH = kPadRowMax;
    while (padRowH > kPadRowMin && getHeight() - fixedRowsFor (padRowH) < kCardMinH)
        --padRowH;

    // The two pad rows always run at about half height, freeing card space.
    padRowH = juce::jmax (28, padRowH / 2);

    const int fixedRowsH   = fixedRowsFor (padRowH);
    const int dynamicCardH = juce::jmax (kCardMinH, getHeight() - fixedRowsH);

    // Global "Max" button: the sample card fills the window below a compact top
    // strip that holds the minimised top-bar controls + MIDI light + Restore.
    if (cardMaximized)
    {
        constexpr int kMaxStripH = 44;
        auto strip = getLocalBounds().removeFromTop (kMaxStripH);

        sampleCard.setExpandedView (true);
        sampleCard.toFront (false);
        sampleCard.setBounds (getLocalBounds().withTrimmedTop (kMaxStripH));
        fftVisualizer.setBounds (sampleCard.getBounds());

        auto bar = strip.reduced (8, 0);
        constexpr int ctrlH = 24;

        // Right-aligned: MIDI light, then Restore.
        midiActivityLight.setBounds (bar.removeFromRight (28).withSizeKeepingCentre (28, 28));
        bar.removeFromRight (8);
        maximizeButton.setBounds (bar.removeFromRight (74).withSizeKeepingCentre (70, 30));
        bar.removeFromRight (12);

        // Minimised top-bar controls, right-to-left (same order as the top bar).
        testToneButton.setBounds (bar.removeFromRight (68).withSizeKeepingCentre (64, ctrlH));
        bar.removeFromRight (5);
        vizToggleButton.setBounds (bar.removeFromRight (56).withSizeKeepingCentre (52, ctrlH));
        bar.removeFromRight (5);
        masterVolValueLabel.setBounds (bar.removeFromRight (30).withSizeKeepingCentre (28, ctrlH));
        bar.removeFromRight (3);
        masterVolumeKnob.setBounds (bar.removeFromRight (38).withSizeKeepingCentre (38, 38));
        bar.removeFromRight (3);
        masterVolumeLabel.setBounds (bar.removeFromRight (46).withSizeKeepingCentre (44, ctrlH));
        bar.removeFromRight (5);
        baseTuningLabel.setBounds (bar.removeFromRight (66).withSizeKeepingCentre (62, ctrlH));
        bar.removeFromRight (5);
        resetButton.setBounds (bar.removeFromRight (52).withSizeKeepingCentre (48, ctrlH));
        bar.removeFromRight (5);

        // Menu button on the left.
        menuButton.setBounds (bar.removeFromLeft (60).withSizeKeepingCentre (56, ctrlH));
        bar.removeFromLeft (6);
        hexViewButton.setBounds (bar.removeFromRight (84).withSizeKeepingCentre (84, ctrlH));
        bar.removeFromRight (8);
        editPadButton.setBounds (bar.removeFromRight (80).withSizeKeepingCentre (80, ctrlH));
        bar.removeFromRight (8);

        midiActivityLight.toFront (false);
        maximizeButton.toFront (false);

        repaint();   // keep the strip a solid grey across the whole width
        isResizing = false;
        return;
    }

    // The pad rows are always compact, so the card always uses its expanded
    // tab rules; the bank row toggle only trades card height for bigger controls.
    sampleCard.setExpandedView (true);

    // Consume from top (full width — no horizontal margins yet)
    auto strip = getLocalBounds();

    // =========================================================
    // TOP BAR  (40 px, with horizontal margins)
    // =========================================================
    {
        auto topBar = strip.removeFromTop (kTopBarH).reduced (kHMargin, 0);

        // Touch-friendly heights (was 56x30 / 48x30 / 58x30).
        menuButton.setBounds (topBar.removeFromLeft (88).withSizeKeepingCentre (88, 46));
        topBar.removeFromLeft (8);

        // Right side: Reset+Hz+MasterVol+knob+val%+MIDI+TestTone = 470 px
        constexpr int kRightW = 68+8+84+8+70+6+48+6+40+6+30+8+72+8+88; // 550
        auto rightSide = topBar.removeFromRight (kRightW);
        resetButton.setBounds       (rightSide.removeFromLeft (68).withSizeKeepingCentre (68, 46));
        rightSide.removeFromLeft (8);
        baseTuningLabel.setBounds   (rightSide.removeFromLeft (84).withSizeKeepingCentre (84, 40));
        rightSide.removeFromLeft (8);
        masterVolumeLabel.setBounds (rightSide.removeFromLeft (70).withSizeKeepingCentre (70, 22));
        rightSide.removeFromLeft (6);
        masterVolumeKnob.setBounds  (rightSide.removeFromLeft (48).withSizeKeepingCentre (48, 48));
        rightSide.removeFromLeft (6);
        masterVolValueLabel.setBounds (rightSide.removeFromLeft (40).withSizeKeepingCentre (40, 20));
        rightSide.removeFromLeft (6);
        midiActivityLight.setBounds (rightSide.removeFromLeft (30).withSizeKeepingCentre (30, 30));
        rightSide.removeFromLeft (8);
        vizToggleButton.setBounds   (rightSide.removeFromLeft (72).withSizeKeepingCentre (72, 40));
        rightSide.removeFromLeft (8);
        testToneButton.setBounds    (rightSide.removeFromLeft (88).withSizeKeepingCentre (88, 46));

        // Hex View toggle + Edit overlay toggle, in the free middle of the top bar.
        hexViewButton.setBounds (topBar.removeFromRight (104).withSizeKeepingCentre (104, 40));
        topBar.removeFromRight (8);
        editPadButton.setBounds (topBar.removeFromRight (84).withSizeKeepingCentre (84, 40));
        topBar.removeFromRight (8);

        // "EXIT FULLSCREEN" — centred in the top bar's free middle space, shown
        // only while fullscreen is active.
        const int exitW = juce::jmax (0, juce::jmin (200, topBar.getWidth()));
        exitFullscreenButton.setBounds (topBar.withSizeKeepingCentre (exitW, 46));
        exitFullscreenButton.setVisible (fullscreenActive_);

        // The device / MIDI / CPU status is written into the native window
        // title bar, and the app name already shows there, so the in-window
        // title and status labels are all hidden.
        audioDeviceInfoLabel.setVisible (false);
        midiDeviceInfoLabel.setVisible (false);
        cpuUsageLabel.setVisible (false);
        appTitleLabel.setVisible (false);
        appTitleLabel.setBounds (0, 0, 0, 0);
    }

    // =========================================================
    // GLOBAL CONTROLS BAR  (40 px, full width)
    // =========================================================
    {
        auto globRow = strip.removeFromTop (bankRowH);
        globalControlsBar.setBounds (globRow);

        // Kit button + name display: placed after bank controls in the same row.
        // GlobalControlsBar uses reduced(8,0) internally; bank controls = 260px
        // (36 Down + 4 + 180 label + 4 + 36 Up). Keep in sync with its resized().
        auto kitArea = globRow.reduced (8, 0);
        kitArea.removeFromLeft (globalControlsBar.getBankSpanWidth());   // skip bank controls
        kitArea.removeFromLeft (4);        // gap after bankDownBtn
        constexpr int ctrlH  = 24;
        constexpr int kitBtnW = 74;
        kitButton.setBounds    (kitArea.removeFromLeft (kitBtnW).withSizeKeepingCentre (kitBtnW - 4, ctrlH));
        kitArea.removeFromLeft (4);
        kitNameLabel.setFont (juce::Font (14.0f, juce::Font::bold));
        gjmStatusLabel.setFont (juce::Font (12.0f, juce::Font::bold));
        // Reserve space for < > buttons (24px each) + 2px gap + 4px trailing gap = 54px
        constexpr int kNavBtnW = 24;
        constexpr int kNavReserve = kNavBtnW + 2 + kNavBtnW + 4;
        const int labelW = juce::jmin (180, kitArea.getWidth() - kNavReserve - 4);
        kitNameLabel.setBounds   (kitArea.removeFromLeft (labelW).withSizeKeepingCentre (labelW, ctrlH));
        kitArea.removeFromLeft (4);
        kitPrevButton.setBounds  (kitArea.removeFromLeft (kNavBtnW).withSizeKeepingCentre (kNavBtnW, ctrlH));
        kitArea.removeFromLeft (2);
        kitNextButton.setBounds  (kitArea.removeFromLeft (kNavBtnW).withSizeKeepingCentre (kNavBtnW, ctrlH));

        // Global Max / Restore button — far right of the bank/session row.
        maximizeButton.setBounds (kitArea.removeFromRight (70).withSizeKeepingCentre (66, ctrlH));
        kitArea.removeFromRight (10);

        // GJM status label — fills whatever space remains to the right of kit controls
        if (kitArea.getWidth() > 30)
            gjmStatusLabel.setBounds (kitArea.withSizeKeepingCentre (
                juce::jmin (220, kitArea.getWidth()), ctrlH));
    }

    // =========================================================
    // TOP TRIANGLE PAD ROW  (padRowH, full width)
    // =========================================================
    const int topPadRowY = strip.getY();
    strip.removeFromTop (padRowH);



    strip.removeFromTop (kGap);

    // =========================================================
    // SAMPLE CARD + LEVEL METER + GLOBAL LOOP COLUMN  (kCardH, centred)
    // =========================================================
    {
        constexpr int kMeterW       = 68; // two-channel segmented meter width
        constexpr int kMeterGap     = 4;  // gap between meter and card
        constexpr int kGlobalColW   = 224; // width of the slot launcher (4x4 grid)
        constexpr int kGlobalColGap = 6;  // gap between card and column

        auto cardStrip = strip.removeFromTop (dynamicCardH);
        int  totalW    = getWidth() - kHMargin * 2;
        if (totalW < 100) totalW = 100;

        // Reserve space for meter (left of card) + GlobalLoopColumn (right of card)
        const int cardW = juce::jmax (100, totalW - kMeterW - kMeterGap
                                               - kGlobalColW - kGlobalColGap);

        // Centre the combined block in the available width
        const int combinedW = kMeterW + kMeterGap + cardW + kGlobalColGap + kGlobalColW;
        const int startX    = kHMargin + (totalW - combinedW) / 2;

        levelMeter.setBounds    (startX, cardStrip.getY(), kMeterW, dynamicCardH);
        sampleCard.setBounds    (startX + kMeterW + kMeterGap,
                                  cardStrip.getY(), cardW, dynamicCardH);
        slotLauncher.setBounds  (startX + kMeterW + kMeterGap + cardW + kGlobalColGap,
                                 cardStrip.getY(),
                                 kGlobalColW, dynamicCardH);
        globalLoopColumn.setBounds (slotLauncher.getBounds());   // hidden, bounds kept sane

        // Fullscreen FFT visualizer overlays exactly the SampleCard area —
        // pad rows above/below and the global loop column stay visible.
        fftVisualizer.setBounds (sampleCard.getBounds());
    }

    strip.removeFromTop (kGap);

    // =========================================================
    // BOTTOM TRIANGLE PAD ROW  (padRowH, full width)
    // =========================================================
    const int bottomPadRowBottom = strip.getY() + padRowH;
    strip.removeFromTop (padRowH);

    // =========================================================
    // PAD GRID  — transparent component, spans both pad rows
    //             (middle section passes mouse events through)
    // =========================================================
    {
        const int padGridTop = topPadRowY;
        const int padGridH   = bottomPadRowBottom - padGridTop;
        padGrid.setRowHeight (padRowH);
        padGrid.setBounds    (0, padGridTop, getWidth(), padGridH);
    }

    // Floating Edit Card sits above the hex grid; never overwrite an active
    // animation's interpolated bounds while it is running.
    if (hexViewMode && hexEditOverlayOpen)
    {
        sampleCard.setVisible (true);
        if (! hexEditAnimator.isAnimating (&sampleCard))
            sampleCard.setBounds (getHexEditCardBounds());
        sampleCard.toFront (false);
    }

    // =========================================================
    // Layout diagnostics
    // =========================================================
    static bool printed = false;
    if (!printed)
    {
        printed = true;
        const int total = kTopBarH + kGlobCtrlH + padRowH + kGap + dynamicCardH + kGap + padRowH;
    }

    isResizing = false;
}

//==============================================================================
void MainComponent::buttonClicked(juce::Button* button)
{
    if (button == &menuButton)
    {
        showSettingsMenu();
    }
    else if (button == &resetButton)
    {
        performPanicReset();
    }

    else if (button == &testToneButton)
    {
        toggleSineWave();
    }
    else if (button == &exitFullscreenButton)
    {
        applyFullscreen (false);
    }
    else if (button == &sampleCard.getAddButton())
    {
        auto* previewComp = new ::AudioPreviewComponent(formatManager);
        previewComp->setMasterVolumeRef(masterVolumeGain);
        activePreviewComp = previewComp;
        previewComp->onDestroy = [this] { activePreviewComp = nullptr; };
        
        // Use last saved directory or default
        juce::File startingDirectory = configManager->getLastDirectory();
        
        fileChooser = std::make_unique<juce::FileChooser>(
            "Select sample",
            startingDirectory,
            "*.wav;*.aiff;*.mp3"
        );
        
        fileChooser->launchAsync(
            juce::FileBrowserComponent::openMode,
            [this](const juce::FileChooser& fc)
            {
                auto results = fc.getResults();
                if (results.size() > 0)
                {
                    auto file = results[0];
                    
                    // Save the directory for next time
                    configManager->saveLastDirectory(file.getParentDirectory());
                    
                    // Set current folder and scan for audio files
                    currentFolder = file.getParentDirectory();
                    scanCurrentFolderForAudioFiles();
                    
                    // Find and set current file index
                    for (int i = 0; i < folderAudioFiles.size(); ++i)
                    {
                        if (folderAudioFiles[i] == file)
                        {
                            currentFileIndex = i;
                            break;
                        }
                    }
                    
                    // Step 1 — save outgoing state before loading new file
                    saveOutgoingSampleState();

                    // + button = intentional new load: pitch always resets to 0.
                    sampleCard.setPitchOffset(0);
                    {
                        juce::ScopedLock lock(pad().sampleLock);
                        if (!pad().samples.isEmpty())
                            pad().samples[0]->pitchOffset = 0;
                    }
                    for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
                        if (auto* snd = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
                            snd->pitchOffsetAtomic.store(0);
                    if (configManager != nullptr)
                        configManager->savePitchOffset(0);

                    // Reset zoom immediately so user sees full waveform as soon as file loads
                    sampleCard.restoreZoomAndScroll(1.0, 0.0f);
                    if (configManager != nullptr) { configManager->saveZoomLevel(1.0f); configManager->saveZoomScrollPosition(0.0f); }

                    loadSampleFileAsync(file, true, /*resetZoom=*/true);
                }
            },
            previewComp
        );
    }
    else if (button == &sampleCard.getPrevButton())
    {
        sampleCard.restoreZoomAndScroll(1.0, 0.0f);
        if (configManager != nullptr) { configManager->saveZoomLevel(1.0f); configManager->saveZoomScrollPosition(0.0f); }
        loadPrevSample();
    }
    else if (button == &sampleCard.getNextButton())
    {
        sampleCard.restoreZoomAndScroll(1.0, 0.0f);
        if (configManager != nullptr) { configManager->saveZoomLevel(1.0f); configManager->saveZoomScrollPosition(0.0f); }
        loadNextSample();
    }
}

void MainComponent::toggleSineWave()
{
    sineWaveActive = !sineWaveActive;
    
    if (sineWaveActive)
    {
        sineWavePhase = 0.0;
        testToneButton.setButtonText("Stop tone");
        testToneButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
        testToneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
    }
    else
    {
        testToneButton.setButtonText("Test tone");
        testToneButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        testToneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
    }
    
    // TEMPORARY TEST: Trigger the light manually
    midiActivityLight.triggerActivity();
}

void MainComponent::changeListenerCallback(juce::ChangeBroadcaster* source)
{
    if (source == &hexEditAnimator)
    {
        // Close animation finished: collapse back to pure Hex Performance View.
        if (hexViewMode && ! hexEditOverlayOpen
            && ! hexEditAnimator.isAnimating (&sampleCard))
        {
            sampleCard.setVisible (false);
            sampleCard.setAlpha (1.0f);
            sampleCard.setHexOverlayMode (false);
            padGrid.setHexEditOverlayActive (false);
            padGrid.repaint();
        }
        return;
    }

    if (source == &deviceManager)
    {
        updateDeviceInfo();
        
        // Save audio settings whenever they change
        saveAudioSettings();
        
    }
}

//==============================================================================
void MainComponent::showAudioDeviceSettings()
{
    auto* selector = new juce::AudioDeviceSelectorComponent(
        deviceManager,
        0, 256, 0, 8, true, true, false, false
    );
    
    selector->setSize(500, 400);
    
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(selector);
    options.dialogTitle = "Audio Device Settings";
    options.dialogBackgroundColour = juce::Colours::lightgrey;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    
    options.launchAsync();
    updateDeviceInfo();
}

void MainComponent::updateDeviceInfo()
{



    // MIDI restore retry: the saved device may only become enumerable after
    // app startup, so try on each 500 ms tick while armed.
    maybeRestoreMidiDevice();

    // Auto-detect the two drum boards by their fixed USB names and keep them
    // open across unplug/replug. Message-thread only; no audio-thread work.
    updateAutoMidiInputs();

    // Periodic autosave: survives a hard power-off, not just a clean quit.
    // Only writes when something is dirty; a kit is a few KB of XML.
    {
        // getMillisecondCounter() is time since boot, not since app start —
        // arm the interval on the first tick or the first save would fire
        // immediately on launch.
        const juce::uint32 nowMs = juce::Time::getMillisecondCounter();
        if (lastAutosaveMs == 0)
            lastAutosaveMs = nowMs;

        const bool dirty = kitIsDirty || gjmManager.isDirty || gjmManager.anyBankDirty();
        if (dirty && nowMs - lastAutosaveMs >= 30000)
        {
            lastAutosaveMs = nowMs;
            autosaveCurrentSetup();
        }
    }

    // ── Deferred diagnostic prints (written by audio thread, printed here on message thread) ─
    {
        const juce::int64 latUs = pad().lastMidiLatencyUs.exchange(-1, std::memory_order_relaxed);
        if (latUs >= 0)
        {
            const double sr = pad().getSampleRate();
            auto* device = deviceManager.getCurrentAudioDevice();
            const double periodMs = (device != nullptr && sr > 0.0)
                ? (double) device->getCurrentBufferSizeSamples() / sr * 1000.0
                : 0.0;
            printf ("[LATENCY] MIDI->audio: %.1f us  (period %.2f ms)\n",
                    (double) latUs, periodMs);
            fflush (stdout);
        }
    }
    {
        const juce::int64 eqMs = pad().eqResetElapsedMs.exchange(-1, std::memory_order_relaxed);
        if (eqMs >= 0)
        {
        }
    }

    // Update CPU usage only if changed significantly
    double newCPU = deviceManager.getCpuUsage() * 100.0;
    if (std::abs(newCPU - lastCPU) > 0.01)  // Only update if changed significantly
    {
        cpuUsageLabel.setText(juce::String::formatted("CPU: %.2f%%", newCPU), 
                              juce::dontSendNotification);
        lastCPU = newCPU;
    }
    
    // Only update device info occasionally or when changed
    cpuUpdateCounter++;
    if (cpuUpdateCounter % 10 == 0)  // Every 5 seconds (500ms * 10)
    {
        juce::String info;
        
        if (auto* currentDevice = deviceManager.getCurrentAudioDevice())
        {
            // One compact line: this label now lives in the top bar.
            auto activeInputs  = currentDevice->getActiveInputChannels();
            auto activeOutputs = currentDevice->getActiveOutputChannels();
            info << currentDevice->getName()
                 << "  \u00B7  " << juce::String (currentDevice->getCurrentSampleRate() / 1000.0, 1) << " kHz"
                 << "  \u00B7  " << juce::String (currentDevice->getCurrentBufferSizeSamples()) << " smp"
                 << "  \u00B7  " << juce::String (activeInputs.countNumberOfSetBits()) << " in"
                 << "  \u00B7  " << juce::String (activeOutputs.countNumberOfSetBits()) << " out";
        }
        else
        {
            info = "No audio device selected";
        }
        
        audioDeviceInfoLabel.setText(info, juce::dontSendNotification);
        
        juce::String midiInfo = "MIDI: ";
        midiInfo << "R:" << (autoMidiConnected[0] ? "OK" : "--")
                 << "  L:" << (autoMidiConnected[1] ? "OK" : "--")
                 << "  K:" << (autoMidiConnected[2] ? "OK" : "--");
        if (midiInput != nullptr && currentMidiDeviceName.isNotEmpty())
            midiInfo << "  +" << currentMidiDeviceName;

        midiDeviceInfoLabel.setText(midiInfo, juce::dontSendNotification);

        // Put the same status into the native window title bar, e.g.
        //   Jaiba Sampler  |  48.0 kHz  128 smp  |  MIDI: R:OK L:OK K:--  |  CPU: 1.3%
        {
            juce::String title ("Jaiba Sampler");
            if (auto* dev = deviceManager.getCurrentAudioDevice())
                title << "  |  " << juce::String (dev->getCurrentSampleRate() / 1000.0, 1) << " kHz"
                      << "  " << juce::String (dev->getCurrentBufferSizeSamples()) << " smp";
            title << "  |  " << midiInfo
                  << "  |  CPU: " << juce::String (lastCPU, 1) << "%";

            const double cpuTempC = readCpuTemperatureC();
            if (cpuTempC > 0.0)
                title << "  " << juce::String (cpuTempC, 0) << juce::String::charToString ((juce::juce_wchar) 0x00B0) << "C";
            if (auto* dw = findParentComponentOfClass<juce::DocumentWindow>())
                dw->setName (title);
        }

        // Reset counter to avoid overflow
        if (cpuUpdateCounter >= 1000) cpuUpdateCounter = 0;
    }
}

//==============================================================================
// CPU package temperature (Linux): x86_pkg_temp thermal zone, falling back to
// the coretemp hwmon sensor. Returns -1 when no sensor is available.
static double readCpuTemperatureC()
{
#if JUCE_LINUX
    for (int i = 0; i < 32; ++i)
    {
        const juce::File zone ("/sys/class/thermal/thermal_zone" + juce::String (i));
        if (! zone.isDirectory())
            continue;

        if (zone.getChildFile ("type").loadFileAsString().trim() == "x86_pkg_temp")
        {
            const double milli = zone.getChildFile ("temp").loadFileAsString().getDoubleValue();
            if (milli > 0.0)
                return milli / 1000.0;
        }
    }

    for (int i = 0; i < 32; ++i)
    {
        const juce::File hwmon ("/sys/class/hwmon/hwmon" + juce::String (i));
        if (! hwmon.isDirectory())
            continue;

        if (hwmon.getChildFile ("name").loadFileAsString().trim() == "coretemp")
        {
            const double milli = hwmon.getChildFile ("temp1_input").loadFileAsString().getDoubleValue();
            if (milli > 0.0)
                return milli / 1000.0;
        }
    }
#endif
    return -1.0;
}

//==============================================================================
void MainComponent::saveAudioSettings()
{
    if (configManager == nullptr)
        return;

    // Persist the FULL device manager state (output + input device, active channel
    // bitmasks, buffer size, sample rate).  createStateXml() captures everything
    // the AudioDeviceSelectorComponent can configure, so no information is lost.
    auto xml = deviceManager.createStateXml();
    if (xml != nullptr)
    {
        const juce::String xmlText = xml->toString();
        configManager->saveAudioDeviceStateXml (xmlText);
        printf ("[AUDIO] Full device state saved (%d bytes)\n", xmlText.length());
        fflush (stdout);
    }
}

void MainComponent::loadAudioSettings()
{
    if (configManager == nullptr)
        return;

    const juce::String xmlText = configManager->getAudioDeviceStateXml();
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    deviceManager.getAudioDeviceSetup (setup);

    bool usedSaved = false;
    if (xmlText.isNotEmpty())
    {
        auto xml = juce::XmlDocument::parse (xmlText);
        usedSaved = (xml != nullptr);
    }

    if (usedSaved)
    {
        printf ("[AUDIO] Device state restored — output: %s  input: %s  buf: %d  SR: %.0f\n",
                setup.outputDeviceName.toRawUTF8(),
                setup.inputDeviceName.toRawUTF8(),
                setup.bufferSize,
                setup.sampleRate);
    }
    else
    {
        printf ("[AUDIO] No saved audio device state — using system default\n");
    }
    fflush (stdout);
}

//==============================================================================
void MainComponent::loadSampleFile(const juce::File& file)
{
    // Auto-clear the slice state when a different sample is loaded.
    if (sliceSourcePad >= 0 && file != sliceSourceFile)
    {
        sliceSourcePad  = -1;
        sliceCount      = 0;
        sliceSourceFile = juce::File{};
    }
    autoClearScaleStateForFile (file);

    // For single-sample mode, clear existing samples before loading new one
    // This ensures only one sample is active at a time (consistent with Prev/Next navigation)
    {
        juce::ScopedLock lock(pad().sampleLock);
        pad().samples.clear();
        pad().selectedSampleIndex = 0;
    }

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));

    if (reader != nullptr)
    {
        auto* sample = new MappedSample();
        sample->file = file;
        sample->name = file.getFileName();

        // IMPORTANT: Use the current MIDI note from the card as the root note.
        // Fall back to a valid note when the card shows "-- off" (-1).
        sample->rootNote = juce::jlimit (0, 127, sampleCard.getMidiNote() >= 0 ? sampleCard.getMidiNote() : 60);

        // For single-note mode, all notes are the same
        sample->lowNote = sample->rootNote;
        sample->highNote = sample->rootNote;

        // Cache the audio data in memory
        sample->sampleRate = reader->sampleRate;
        sample->numChannels = reader->numChannels;
        sample->lengthInSamples = reader->lengthInSamples;

        auto buffer = std::make_shared<juce::AudioBuffer<float>>(
            (int)reader->numChannels,
            (int)reader->lengthInSamples
        );

        reader->read(buffer.get(), 0, (int)reader->lengthInSamples, 0, true, true);
        sample->audioData = std::move(buffer);

        {
            juce::ScopedLock lock(pad().sampleLock);
            pad().samples.add(sample);
        }

        updateSamplerSounds();
        sampleCard.setSampleName(file.getFileName());
        sampleCard.setWaveform(file);  // Set the waveform

        // Calculate duration
        double durationInSeconds = reader->lengthInSamples / reader->sampleRate;
        sampleCard.setDuration(durationInSeconds);
        
    }
}

//==============================================================================
// Add all other method implementations here (showMidiDeviceSettings, 
// handleIncomingMidiMessage, SampleListModel methods, sliderValueChanged,
// updateMappingUI, showMappingInterface, addSampleToMap, removeSelectedSample,
// clearAllSamples, updateSamplerSounds, etc.)

void MainComponent::updateMidiDeviceList()
{
    midiInputNames.clear();
    
    auto devices = juce::MidiInput::getAvailableDevices();
    
    for (auto& device : devices)
    {
        // The two drum boards are auto-detected by their fixed USB names and
        // held open permanently; offering them here would open a port twice.
        if (device.name.startsWithIgnoreCase ("Jaiba "))
            continue;

        midiInputNames.add(device.name);
    }
    
}

void MainComponent::showMidiDeviceSettings()
{

    updateMidiDeviceList();

    auto* selector = new ::MidiSelectorComponent(*this, midiInputNames);
    selector->setSize(400, 200);

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(selector);
    options.dialogTitle = "MIDI Input Settings";
    options.dialogBackgroundColour = juce::Colours::lightgrey;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    
    // IMPORTANT FIX: Don't try to capture the return value of launchAsync()
    // Instead, let the dialog manage itself and just track it with a weak reference
    options.launchAsync();
    
    // We can't store the dialog pointer here because launchAsync returns immediately
    // and the dialog is created asynchronously. Instead, we'll rely on the dialog
    // to clean itself up.
    
}


void MainComponent::handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message)
{
    // Drop high-frequency background messages immediately — zero work, zero latency.
    if (message.isMidiClock() || message.isActiveSense())
        return;

    // Trigger MIDI activity LED — writes an atomic flag + schedules async repaint.
    // Safe to call from any thread. No blocking I/O.
    midiActivityLight.triggerActivity();

    // Knob hub ("Jaiba Knobs"): fixed CC map. Handle it only for that input so
    // a generic controller on the manual MIDI port cannot move these controls.
    if (message.isController())
    {
        if (source != nullptr
            && autoMidiInputs[2] != nullptr
            && source == autoMidiInputs[2].get())
        {
            handleKnobControlChange(message.getControllerNumber(),
                                    message.getControllerValue());
            return;
        }
        // Other controllers keep the existing pass-through to the collector.
    }

    // Stamp high-resolution tick for MIDI-to-audio latency measurement.
    // Audio thread reads this in getNextAudioBlock() and prints the delta once.
    if (message.isNoteOn())
        pad().midiNoteOnTicks.store(juce::Time::getHighResolutionTicks(), std::memory_order_relaxed);

    // MIDI Learn: intercept note-on before channel filter.
    // IMPORTANT: dispatch to message thread — handleMidiLearn must NOT run on the MIDI
    // callback thread (it calls updateSamplerSounds which acquires the synthesizer lock,
    // and saveCurrentSampleState which flushes disk I/O — both would block here for seconds).
    if (isLearningMode && message.isNoteOn())
    {
        const int learnedNote    = message.getNoteNumber();
        const int learnedChannel = message.getChannel();
        midiCollector.addMessageToQueue(message);
        juce::MessageManager::callAsync ([this, learnedNote, learnedChannel]
                                         { handleMidiLearn (learnedNote, learnedChannel); });
        return;
    }

    // Dedicated Looper MIDI channel: handled before kit/global pad routing and
    // never forwarded to PadManager::findPadForMidiNote().
    if (message.getChannel() == looperMidiChannel)
    {
        handleLooperMidiMessage (message);
        return;
    }

    // MNFreeze intercept: check ALL pads — any pad with MNFreeze enabled and a matching
    // MIDI note/channel will toggle its freeze loop, regardless of which pad is selected.
    // Runs on the MIDI callback thread using relaxed atomics only — no blocking I/O.
    if (message.isNoteOn())
    {
        const int note    = message.getNoteNumber();
        const int channel = message.getChannel();

        for (int padIdx = 0; padIdx < 16; ++padIdx)
        {
            auto& mf = padMnFreeze[padIdx];
            if (!mf.enabled.load(std::memory_order_relaxed)) continue;
            if (!padManager.hasEngine(padIdx))                continue;

            const int padNote = mf.note.load(std::memory_order_relaxed);
            const int padCh   = mf.ch  .load(std::memory_order_relaxed);

            if (note == padNote && (padCh == 0 || channel == padCh))
            {
                // Toggle this pad's freeze state atomically.
                const bool wasActive = mf.isActive.load(std::memory_order_relaxed);
                mf.isActive.store(!wasActive, std::memory_order_relaxed);
                const bool nowActive  = !wasActive;
                const float velocity  = message.getFloatVelocity();

                juce::MessageManager::callAsync([this, padIdx, nowActive, velocity]
                {
                    activateMnFreezeForPad(padIdx, nowActive, velocity);
                });

                // Note consumed by MNFreeze — do not pass to the sampler.
                return;
            }
        }
    }

    // Global loop pad MIDI routing — checked before bank-pad routing.
    // Each global pad has its own midiNote/midiChannel in padManager.globalSettings[].
    if (message.isNoteOn() || message.isNoteOff())
    {
        const int note    = message.getNoteNumber();
        const int channel = message.getChannel();

        for (int g = 0; g < PadManager::kNumGlobalPads; ++g)
        {
            const auto& gs = padManager.globalSettings[g];
            if (gs.midiNote >= 0 && gs.midiChannel >= 0
                && gs.midiNote == note && (gs.midiChannel == 0 || gs.midiChannel == channel))
            {
                if (message.isNoteOn() && padManager.hasGlobalEngine(g))
                {
                    // Inject noteOn directly — global engines don't go through midiCollector
                    padManager.getGlobalEngine(g).getSynthesiser().noteOn(
                        channel, note, message.getFloatVelocity());
                    juce::MessageManager::callAsync([this, g] {
                        globalLoopColumn.triggerFlash(g);
                    });
                }
                else if (message.isNoteOff() && padManager.hasGlobalEngine(g))
                {
                    padManager.getGlobalEngine(g).getSynthesiser().noteOff(
                        channel, note, message.getFloatVelocity(), true);
                }
                return;  // consumed by global pad
            }
        }
    }

    // Routing filter: a NOTE-ON must be accepted by at least one kit pad
    // (matching note + channel; a pad channel of 0 accepts any channel).
    // This used to be keyed to the *currently displayed* pad's channel, so
    // selecting a Ch-3 pad silently muted the Ch-1 drum controller. Note-offs
    // and aftertouch always pass through so a pad edit mid-hold can't leave a
    // stuck note.
    if (padSelectionSource == PadSelectionSource::Bank && message.isNoteOn())
    {
        if (padManager.findPadForMidiNote(message.getNoteNumber(), message.getChannel()) < 0)
            return;
    }

    // Add to lock-free FIFO — audio thread drains this each block.
    // This is the ONLY operation that affects audio latency in this path.
    midiCollector.addMessageToQueue(message);

    // Light up the pad for the duration of the MIDI note.
    // triggerStart on noteOn, triggerEnd on noteOff — no timer involved.
    {
                const int flashPad = padManager.findPadForMidiNote(
            message.getNoteNumber(), message.getChannel());
        if (flashPad >= 0)
        {
            if (message.isNoteOn())
            {
                juce::MessageManager::callAsync([this, flashPad]()
                    { padGrid.triggerStart(flashPad); });
            }
            else if (message.isNoteOff())
                juce::MessageManager::callAsync([this, flashPad]()
                    { padGrid.triggerEnd(flashPad); });
        }
    }

    // One-shot tail detection: note-off ignored by audio engine while 1Shot is ON.
    // Timer and UI updates must run on the message thread — use callAsync.
    if (message.isNoteOff() && sampleCard.isOneShotEnabled() && !isOneShotTailPlaying)
    {
        isOneShotTailPlaying = true;
        juce::MessageManager::callAsync([this]
        {
            sampleCard.setOneShotTailActive(true);
            oneShotTailTimer.startTimer(200);  // MUST be called from message thread
        });
    }
}


void MainComponent::sliderValueChanged(juce::Slider* slider)
{
    if (pad().selectedSampleIndex >= 0 && pad().selectedSampleIndex < pad().samples.size())
    {
        auto* sample = pad().samples[pad().selectedSampleIndex];

        if (slider == &lowNoteSlider)
        {
            int newLow = (int)lowNoteSlider.getValue();
            // Manual bounds checking to avoid macro conflict
            if (newLow < 0) newLow = 0;
            if (newLow > 127) newLow = 127;
            
            if (newLow <= sample->highNote)
            {
                sample->lowNote = newLow;
            }
            else
            {
                lowNoteSlider.setValue(sample->lowNote);
            }
        }
        else if (slider == &highNoteSlider)
        {
            int newHigh = (int)highNoteSlider.getValue();
            if (newHigh >= sample->lowNote)
            {
                sample->highNote = newHigh;
            }
            else
            {
                highNoteSlider.setValue(sample->highNote);
            }
        }
        else if (slider == &rootNoteSlider)
        {
            sample->rootNote = (int)rootNoteSlider.getValue();
        }
        
        // Update sampler with new mapping
        updateSamplerSounds();
        sampleListBox.updateContent();
    }
}

void MainComponent::updateMappingUI()
{
    if (pad().selectedSampleIndex >= 0 && pad().selectedSampleIndex < pad().samples.size())
    {
        auto* sample = pad().samples[pad().selectedSampleIndex];

        lowNoteSlider.setValue(sample->lowNote, juce::dontSendNotification);
        highNoteSlider.setValue(sample->highNote, juce::dontSendNotification);
        rootNoteSlider.setValue(sample->rootNote, juce::dontSendNotification);
        
        lowNoteSlider.setEnabled(true);
        highNoteSlider.setEnabled(true);
        rootNoteSlider.setEnabled(true);
    }
    else
    {
        lowNoteSlider.setEnabled(false);
        highNoteSlider.setEnabled(false);
        rootNoteSlider.setEnabled(false);
    }
}

// Also make sure you have these methods implemented (they might be missing too):

void MainComponent::showMappingInterface()
{

    // Use the separated UI component
    auto* mappingUI = new ::MappingComponent(*this);
    
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(mappingUI);
    options.dialogTitle = "Sample Mapping";
    options.dialogBackgroundColour = juce::Colours::lightgrey;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    
    options.launchAsync();
    
}

void MainComponent::addSampleToMap()
{
    fileChooser = std::make_unique<juce::FileChooser>(
        "Select sample files",
        currentFolder.exists() ? currentFolder : juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        formatManager.getWildcardForAllFormats()
    );
    
    fileChooser->launchAsync(juce::FileBrowserComponent::openMode | 
                             juce::FileBrowserComponent::canSelectMultipleItems,
                             [this](const juce::FileChooser& fc)
    {
        auto results = fc.getResults();
        for (auto& file : results)
        {
            loadSampleFile(file);
        }
        sampleListBox.updateContent();
        updateMappingUI();
    });
}

void MainComponent::removeSelectedSample()
{
    if (pad().selectedSampleIndex >= 0 && pad().selectedSampleIndex < pad().samples.size())
    {
        juce::String sampleName = pad().samples[pad().selectedSampleIndex]->name;
        pad().samples.remove(pad().selectedSampleIndex);
        pad().selectedSampleIndex = -1;
        updateSamplerSounds();
        sampleListBox.updateContent();
        updateMappingUI();

    }
}

void MainComponent::clearAllSamples()
{
    pad().samples.clear();
    pad().selectedSampleIndex = -1;
    pad().getSynthesiser().clearSounds();
    sampleListBox.updateContent();
    updateMappingUI();
    sampleCard.clearWaveform();  // Clear the waveform
    sampleCard.setSampleName("No sample loaded");
    sampleCard.setDuration(0.0);

}

void MainComponent::preloadPadEngineAsync(int padIdx, juce::File file, PadSettings settings)
{
    const int token = ++padPreloadToken[padIdx];

    // Run on a background thread so disk I/O never blocks the message thread.
    backgroundThreads.addJob([this, padIdx, file, settings, token]()
    {

        std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
        if (reader == nullptr)
        {
            return;
        }

        auto* sample = new MappedSample();
        sample->file            = file;
        sample->name            = file.getFileName();
        // A pad whose MIDI note was cleared (midiNote = -1) still has a loaded
        // sample that must stay tappable on screen: fall back to a valid note the
        // same way loadSampleFileAsync does, instead of storing an invalid -1.
        const int rootNote = juce::jlimit (0, 127, settings.midiNote >= 0 ? settings.midiNote : 60);
        sample->rootNote        = rootNote;
        sample->lowNote         = rootNote;
        sample->highNote        = rootNote;
        sample->sampleRate      = reader->sampleRate;
        sample->numChannels     = reader->numChannels;
        sample->lengthInSamples = reader->lengthInSamples;
        sample->attack          = 0.01;
        sample->release         = 0.1;
        sample->startPointSeconds = settings.startPointSeconds;
        sample->endPointSeconds   = settings.endPointSeconds;
        sample->pitchOffset       = settings.pitchCents + settings.basePitchOffset * 100;

        auto buffer = std::make_shared<juce::AudioBuffer<float>>(
            (int)reader->numChannels, (int)reader->lengthInSamples);
        if (!reader->read(buffer.get(), 0, (int)reader->lengthInSamples, 0, true, true))
        {
            delete sample;
            return;
        }
        sample->audioData = std::move(buffer);

        // Pre-compute waveform peaks for instant display on pad switch.
        const int    peakNumCh    = (int)reader->numChannels;
        const juce::int64 peakNS = reader->lengthInSamples;
        const double peakSR      = reader->sampleRate;

        auto peaks = std::make_unique<WaveformPeakBin[]>(kWaveformPeakBins);
        {
            const float* L = sample->audioData->getReadPointer(0);
            const float* R = (peakNumCh > 1) ? sample->audioData->getReadPointer(1) : L;
            for (int bin = 0; bin < kWaveformPeakBins; ++bin)
            {
                const juce::int64 sS = (juce::int64)((double)bin       / kWaveformPeakBins * peakNS);
                const juce::int64 sE = juce::jmin((juce::int64)((double)(bin+1) / kWaveformPeakBins * peakNS), peakNS);
                WaveformPeakBin& pb = peaks[bin];
                pb.minL = pb.minR = 1.0f; pb.maxL = pb.maxR = -1.0f;
                for (juce::int64 s = sS; s < sE; ++s)
                {
                    pb.minL = juce::jmin(pb.minL, L[s]); pb.maxL = juce::jmax(pb.maxL, L[s]);
                    pb.minR = juce::jmin(pb.minR, R[s]); pb.maxR = juce::jmax(pb.maxR, R[s]);
                }
            }
        }


        juce::MessageManager::callAsync(
            [this, padIdx, sample, settings, file, token,
             peaks = std::move(peaks), peakNumCh, peakNS, peakSR]() mutable
        {
            // A newer preload/load/bank switch superseded this one — don't resurrect old audio.
            if (token != padPreloadToken[padIdx]) return;
            if (juce::File (padManager.padSettings[padIdx].sampleFilePath) != file) return;

            PadAudioEngine& engine = padManager.getEngine(padIdx);

            // Hard-stop any existing audio in that engine slot.
            engine.muteOutput.store(true);
            engine.clearActiveSoundFlags();
            engine.forceStopAllVoices();
            engine.clearSoundsAndVoices();
            engine.allNotesOff(0, false);

            // Install audio buffer.
            {
                juce::ScopedLock lock(engine.sampleLock);
                engine.samples.clear();
                engine.selectedSampleIndex = 0;
                engine.samples.add(sample);
            }

            // Store peak cache for instant waveform display on pad switch.
            engine.storePeakCache(peaks.get(), kWaveformPeakBins, peakNumCh, peakNS, peakSR);

            // Create LoopingSamplerSound so MIDI notes trigger this pad.
            class DummyAudioReader : public juce::AudioFormatReader
            {
            public:
                DummyAudioReader(double sr, unsigned int ch)
                    : juce::AudioFormatReader(nullptr, "Dummy")
                { sampleRate=sr; numChannels=ch; lengthInSamples=1; bitsPerSample=32; usesFloatingPointData=true; }
                bool readSamples(int* const* dest, int numDest, int startOff,
                                 juce::int64, int num) override
                {
                    for (int ch=0;ch<numDest;++ch)
                        if(dest[ch]) memset(reinterpret_cast<float*>(dest[ch])+startOff,0,(size_t)num*sizeof(float));
                    return true;
                }
            };
            DummyAudioReader dummyReader(sample->sampleRate, (unsigned int)sample->numChannels);

            const juce::int64 bufTotal = (juce::int64)sample->audioData->getNumSamples();
            juce::int64 startSmp = 0, endSmp = juce::jmax((juce::int64)1, bufTotal - 1);
            if (sample->startPointSeconds > 0.0 && sample->sampleRate > 0)
                startSmp = juce::jlimit((juce::int64)0, endSmp-1, (juce::int64)(sample->startPointSeconds * sample->sampleRate));
            if (sample->endPointSeconds > 0.0 && sample->sampleRate > 0)
                endSmp = juce::jlimit(startSmp+1, bufTotal-1, (juce::int64)(sample->endPointSeconds * sample->sampleRate));

            juce::BigInteger noteRange;
            noteRange.setRange(0, 128, false);
            noteRange.setBit(sample->rootNote);

            auto* sound = new LoopingSamplerSound(
                sample->name, dummyReader, noteRange,
                sample->rootNote, sample->attack, sample->release, 10.0);
            sound->fullAudioData = sample->audioData;
            sound->startSampleAtomic.store(startSmp);
            sound->endSampleAtomic.store(endSmp);
            sound->loopEnabled.store(settings.loopEnabled);
            sound->pitchOffsetAtomic.store(sample->pitchOffset);
            sound->oneShotEnabled.store(settings.oneShotEnabled);
            sound->baseTuningRatioAtomic.store((float)(settings.baseTuningHz / 440.0));
            sound->customAdsrEnabled.store(settings.adsrEnabled);
            sound->customAdsrAttackMs.store(settings.adsrAttackMs);
            sound->customAdsrDecayMs.store(settings.adsrDecayMs);
            sound->customAdsrSustain.store(settings.adsrSustain);
            sound->customAdsrReleaseMs.store(settings.adsrReleaseMs);
            sound->reverseEnabled.store(settings.reverseEnabled);
            sound->bounceEnabled.store(settings.bounceEnabled);
            engine.getSynthesiser().addSound(sound);

            engine.loopEnabled.store(settings.loopEnabled);
            engine.volumeGain.store(settings.volumeLevel);

            // Restore the kit's EQ / pad gain / normalize for this pre-loaded pad so a
            // MIDI trigger sounds right without having to select the pad first.
            applyAudioSettingsToEngine(engine, settings);

            engine.muteOutput.store(false);

            // The sequencer may have been waiting on exactly this buffer.
            retrySeqTrackCapture (padIdx);

            // Update grid label with filename (in case it wasn't set yet).
            padGrid.setPadSampleName(padIdx, file.getFileName());

        });
    });
}

void MainComponent::preloadGlobalPadEngineAsync(int globalPadIdx, juce::File file, PadSettings settings)
{
    const int token = ++globalPreloadToken[globalPadIdx];

    backgroundThreads.addJob([this, globalPadIdx, file, settings, token]()
    {
        std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
        if (reader == nullptr)
            return;

        auto* sample = new MappedSample();
        sample->file            = file;
        sample->name            = file.getFileName();
        sample->rootNote        = juce::jlimit(0, 127, settings.midiNote >= 0 ? settings.midiNote : 60);
        sample->lowNote         = sample->rootNote;
        sample->highNote        = sample->rootNote;
        sample->sampleRate      = reader->sampleRate;
        sample->numChannels     = reader->numChannels;
        sample->lengthInSamples = reader->lengthInSamples;
        sample->attack          = 0.01;
        sample->release         = 0.1;
        sample->startPointSeconds = settings.startPointSeconds;
        sample->endPointSeconds   = settings.endPointSeconds;
        sample->pitchOffset       = settings.pitchCents + settings.basePitchOffset * 100;

        auto buffer = std::make_shared<juce::AudioBuffer<float>>(
            (int)reader->numChannels, (int)reader->lengthInSamples);
        if (!reader->read(buffer.get(), 0, (int)reader->lengthInSamples, 0, true, true))
        {
            delete sample;
            return;
        }
        sample->audioData = std::move(buffer);

        const int         peakNumCh = (int)reader->numChannels;
        const juce::int64 peakNS   = reader->lengthInSamples;
        const double      peakSR   = reader->sampleRate;

        auto peaks = std::make_unique<WaveformPeakBin[]>(kWaveformPeakBins);
        {
            const float* L = sample->audioData->getReadPointer(0);
            const float* R = (peakNumCh > 1) ? sample->audioData->getReadPointer(1) : L;
            for (int bin = 0; bin < kWaveformPeakBins; ++bin)
            {
                const juce::int64 sS = (juce::int64)((double)bin       / kWaveformPeakBins * peakNS);
                const juce::int64 sE = juce::jmin((juce::int64)((double)(bin+1) / kWaveformPeakBins * peakNS), peakNS);
                WaveformPeakBin& pb = peaks[bin];
                pb.minL = pb.minR = 1.0f; pb.maxL = pb.maxR = -1.0f;
                for (juce::int64 s = sS; s < sE; ++s)
                {
                    pb.minL = juce::jmin(pb.minL, L[s]); pb.maxL = juce::jmax(pb.maxL, L[s]);
                    pb.minR = juce::jmin(pb.minR, R[s]); pb.maxR = juce::jmax(pb.maxR, R[s]);
                }
            }
        }

        juce::MessageManager::callAsync(
            [this, globalPadIdx, sample, settings, file, token,
             peaks = std::move(peaks), peakNumCh, peakNS, peakSR]() mutable
        {
            if (token != globalPreloadToken[globalPadIdx]) return;
            if (juce::File (padManager.globalSettings[globalPadIdx].sampleFilePath) != file) return;

            PadAudioEngine& engine = padManager.getGlobalEngine(globalPadIdx);

            engine.muteOutput.store(true);
            engine.clearActiveSoundFlags();
            engine.forceStopAllVoices();
            engine.clearSoundsAndVoices();
            engine.allNotesOff(0, false);

            {
                juce::ScopedLock lock(engine.sampleLock);
                engine.samples.clear();
                engine.selectedSampleIndex = 0;
                engine.samples.add(sample);
            }

            engine.storePeakCache(peaks.get(), kWaveformPeakBins, peakNumCh, peakNS, peakSR);

            class DummyAudioReader : public juce::AudioFormatReader
            {
            public:
                DummyAudioReader(double sr, unsigned int ch)
                    : juce::AudioFormatReader(nullptr, "Dummy")
                { sampleRate=sr; numChannels=ch; lengthInSamples=1; bitsPerSample=32; usesFloatingPointData=true; }
                bool readSamples(int* const* dest, int numDest, int startOff,
                                 juce::int64, int num) override
                {
                    for (int ch=0;ch<numDest;++ch)
                        if(dest[ch]) memset(reinterpret_cast<float*>(dest[ch])+startOff,0,(size_t)num*sizeof(float));
                    return true;
                }
            };
            DummyAudioReader dummyReader(sample->sampleRate, (unsigned int)sample->numChannels);

            const juce::int64 bufTotal = (juce::int64)sample->audioData->getNumSamples();
            juce::int64 startSmp = 0, endSmp = juce::jmax((juce::int64)1, bufTotal - 1);
            if (sample->startPointSeconds > 0.0 && sample->sampleRate > 0)
                startSmp = juce::jlimit((juce::int64)0, endSmp-1, (juce::int64)(sample->startPointSeconds * sample->sampleRate));
            if (sample->endPointSeconds > 0.0 && sample->sampleRate > 0)
                endSmp = juce::jlimit(startSmp+1, bufTotal-1, (juce::int64)(sample->endPointSeconds * sample->sampleRate));

            juce::BigInteger noteRange;
            noteRange.setRange(0, 128, false);
            noteRange.setBit(sample->rootNote);

            auto* sound = new LoopingSamplerSound(
                sample->name, dummyReader, noteRange,
                sample->rootNote, sample->attack, sample->release, 10.0);
            sound->fullAudioData = sample->audioData;
            sound->startSampleAtomic.store(startSmp);
            sound->endSampleAtomic.store(endSmp);
            sound->loopEnabled.store(settings.loopEnabled);
            sound->pitchOffsetAtomic.store(sample->pitchOffset);
            sound->oneShotEnabled.store(settings.oneShotEnabled);
            sound->baseTuningRatioAtomic.store((float)(settings.baseTuningHz / 440.0));
            sound->customAdsrEnabled.store(settings.adsrEnabled);
            sound->customAdsrAttackMs.store(settings.adsrAttackMs);
            sound->customAdsrDecayMs.store(settings.adsrDecayMs);
            sound->customAdsrSustain.store(settings.adsrSustain);
            sound->customAdsrReleaseMs.store(settings.adsrReleaseMs);
            sound->reverseEnabled.store(settings.reverseEnabled);
            sound->bounceEnabled.store(settings.bounceEnabled);
            engine.getSynthesiser().addSound(sound);

            engine.loopEnabled.store(settings.loopEnabled);
            engine.volumeGain.store(settings.volumeLevel);

            // Restore this G pad's saved EQ / pad gain / normalize.
            applyAudioSettingsToEngine(engine, settings);

            engine.muteOutput.store(false);

            // Update the column state now that audio is ready.
            globalLoopColumn.setSlotName (globalPadIdx, file.getFileName());
            globalLoopColumn.setSlotState (globalPadIdx, GlobalLoopColumn::SlotState::Loaded);

            DBG ("[G-PAD] preloadGlobalPadEngineAsync done: G" + juce::String(globalPadIdx + 1)
                 + " = " + file.getFileName());

            // If this G pad is currently selected, refresh the waveform display.
            if (padSelectionSource == PadSelectionSource::Global
                && selectedGlobalPadIndex == globalPadIdx)
            {
                selectGlobalPad(globalPadIdx);
            }
        });
    });
}

void MainComponent::updateSamplerSounds()
{
    pad().getSynthesiser().clearSounds();

    for (auto* sample : pad().samples)
    {
        if (sample == nullptr || sample->audioData == nullptr) 
            continue;
        
        // Tiny silent reader — only needed to satisfy SamplerSound's constructor.
        // LoopingSamplerVoice reads from sound->fullAudioData (the full original buffer) instead.
        class DummyAudioReader : public juce::AudioFormatReader
        {
        public:
            DummyAudioReader(double sr, unsigned int ch)
                : juce::AudioFormatReader(nullptr, "Dummy")
            {
                sampleRate            = sr;
                numChannels           = ch;
                lengthInSamples       = 1;
                bitsPerSample         = 32;
                usesFloatingPointData = true;
            }
            bool readSamples(int* const* dest, int numDest, int startOff,
                             juce::int64 /*startInFile*/, int num) override
            {
                for (int ch = 0; ch < numDest; ++ch)
                    if (dest[ch] != nullptr)
                        memset(reinterpret_cast<float*>(dest[ch]) + startOff, 0,
                               (size_t)num * sizeof(float));
                return true;
            }
        };
        DummyAudioReader dummyReader(sample->sampleRate, (unsigned int)sample->numChannels);

        // Compute start/end absolute sample positions for atomic real-time updates.
        const juce::int64 bufTotal = (juce::int64)sample->audioData->getNumSamples();
        juce::int64 startSample = 0;
        juce::int64 endSample   = juce::jmax((juce::int64)1, bufTotal - 1); // leave 1 guard sample

        if (sample->startPointSeconds > 0.0 && sample->sampleRate > 0)
        {
            startSample = (juce::int64)(sample->startPointSeconds * sample->sampleRate);
            startSample = juce::jlimit((juce::int64)0, endSample - 1, startSample);
        }
        if (sample->endPointSeconds > 0.0 && sample->sampleRate > 0)
        {
            endSample = (juce::int64)(sample->endPointSeconds * sample->sampleRate);
            endSample = juce::jlimit(startSample + 1, bufTotal - 1, endSample);
        }

        juce::BigInteger noteRange;
        noteRange.setRange(0, 128, false);
        if (sampleCard.isKeysEnabled())
        {
            // Chromatic keyboard mode: answer ±12 semitones around the root note
            // so the piano keyboard can play the sample pitched up and down.
            const int lo = juce::jmax (0, sample->rootNote - 12);
            const int hi = juce::jmin (127, sample->rootNote + 12);
            noteRange.setRange (lo, hi + 1, true);
        }
        else
        {
            noteRange.setBit (sample->rootNote);
        }


        // midiRootNote = rootNote (no offset baked in).
        // The voice applies pitchOffsetAtomic per block so it can update in real-time.
        auto* sound = new LoopingSamplerSound(
            sample->name,
            dummyReader,
            noteRange,
            sample->rootNote,
            sample->attack,
            sample->release,
            10.0
        );
        sound->fullAudioData = sample->audioData;       // shared_ptr copy — keeps buffer alive
        sound->startSampleAtomic.store(startSample);
        sound->endSampleAtomic.store(endSample);
        sound->loopEnabled.store(pad().loopEnabled.load());
        sound->pitchOffsetAtomic.store(sample->pitchOffset);
        sound->oneShotEnabled.store(sampleCard.isOneShotEnabled());
        sound->baseTuningRatioAtomic.store((float)(sampleCard.getBaseTuningHz() / 440.0));
        sound->customAdsrEnabled.store(sampleCard.isAdsrEnabled());
        sound->customAdsrAttackMs.store(sampleCard.getAdsrAttackMs());
        sound->customAdsrDecayMs.store(sampleCard.getAdsrDecayMs());
        sound->customAdsrSustain.store(sampleCard.getAdsrSustain());
        sound->customAdsrReleaseMs.store(sampleCard.getAdsrReleaseMs());
        sound->reverseEnabled.store(sampleCard.isReverseEnabled());
        sound->bounceEnabled.store(sampleCard.isBounceEnabled());

        pad().getSynthesiser().addSound(sound);

    }

}

//==============================================================================
// Kit save / load (.jai bank kit files)

void MainComponent::showKitMenu()
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Session");
    menu.addItem (5, "New Session");
    menu.addItem (3, gjmManager.isUntitled ? "Save Session..." : "Save Session");
    menu.addItem (6, "Save Session As...");
    menu.addItem (4, "Load Session...");
    menu.addSeparator();
    menu.addSectionHeader ("Current Bank Kit");
    const bool bankHasKitFile = gjmManager.banks[gjmManager.activeBank].kitFilePath.isNotEmpty();
    menu.addItem (1, bankHasKitFile ? "Save Bank Kit" : "Save Bank Kit...");
    menu.addItem (9, "Save Bank Kit As...");
    menu.addItem (2, "Load Bank Kit...");
    menu.addItem (7, "Clear Bank Kit...");
    menu.addItem (8, "Dump Pads to WAV...");

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&kitButton),
        [this] (int result)
        {
            if      (result == 5) newKitAction();
            else if (result == 3) saveSessionAction (false);
            else if (result == 6) saveSessionAction (true);
            else if (result == 4) loadSessionAction();
            else if (result == 1) saveBankKitAction (false);
            else if (result == 9) saveBankKitAction (true);
            else if (result == 2) loadBankKitAction();
            else if (result == 7) clearBankKitAction();
            else if (result == 8) dumpPadSamplesAction();
        });
}

// Serialises the current pad map + sequencer pattern. Does not touch the
// "current kit" identity, so it can also be used for background autosaves.
bool MainComponent::writeKitXmlToFile (const juce::File& file)
{
    // Flush current SampleCard state so norm/EQ/gain changes made since the
    // last change-event (especially deferred async norm scans) are captured.
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    auto root = std::make_unique<juce::XmlElement> ("JaibaKit");
    root->setAttribute ("version",     1);
    root->setAttribute ("appVersion",  juce::String (ProjectInfo::versionString));
    root->setAttribute ("savedDate",   juce::Time::getCurrentTime().toString (true, true));

    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        auto* padEl = root->createNewChildElement ("Pad");
        padEl->setAttribute ("index", i);
        padManager.padSettings[i].saveToXml (*padEl);
    }

    // Per-bank step pattern travels with the kit.
    {
        auto& activeB = gjmManager.banks[gjmManager.activeBank];
        activeB.sequence = seqPattern;

        auto* seqEl = root->createNewChildElement ("Sequencer");
        seqPattern.saveToXml (*seqEl);
    }

    // Per-bank Looper library + unsaved working loop metadata.
    gjmManager.banks[gjmManager.activeBank].looper.saveToXml (*root);

    return root->writeTo (file);
}

void MainComponent::saveKitToFile (const juce::File& file)
{
    if (! writeKitXmlToFile (file))
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon,
            "Save Failed",
            "Could not write to:\n" + file.getFullPathName(),
            "OK", nullptr);
        return;
    }

    currentKitFile = file;
    kitIsDirty = false;
    gjmManager.banks[gjmManager.activeBank].isDirty = false;
    configManager->saveLastKitPath (file.getFullPathName());

    kitNameLabel.setText(file.getFileNameWithoutExtension(), juce::dontSendNotification);
    kitNameLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
    kitNameLabel.setColour(juce::Label::textColourId,       juce::Colour(0xFF00E676));
    if (! quietSave)
        sampleCard.showTrimToast ("Kit saved: " + file.getFileName(), false);
}

void MainComponent::loadKitFromFile (const juce::File& file)
{
    for (auto& t : padPreloadToken) ++t;
    for (auto& t : globalPreloadToken) ++t;

    clearSpreadState();

    auto xml = juce::XmlDocument::parse (file);
    if (xml == nullptr || (xml->getTagName() != "JaibaKit" && xml->getTagName() != "JaivaKit"))
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon,
            "Load Failed",
            "Not a valid .jai kit file:\n" + file.getFullPathName(),
            "OK", nullptr);
        return;
    }

    // Parse all pad settings from XML.  Looper library/temp metadata for the
    // active bank also lives in this kit file.
    auto& activeLooperBank = gjmManager.banks[gjmManager.activeBank].looper;
    activeLooperBank.reset();

    for (auto* padEl : xml->getChildIterator())
    {
        const juce::String tag = padEl->getTagName();
        if (tag == "Looper")
        {
            activeLooperBank.loadFromXml (*padEl);
            continue;
        }
        if (tag != "Pad") continue;
        const int idx = padEl->getIntAttribute ("index", -1);
        if (idx < 0 || idx >= PadManager::kMaxPads) continue;
        padManager.padSettings[idx].padIndex = idx;
        padManager.padSettings[idx].loadFromXml (*padEl);
    }

    // The sequencer is session-global: loading a kit only swaps pads, so it never
    // touches the active slot's pattern here.

    // Sync per-pad MNFreeze atomics from freshly-loaded PadSettings so the MIDI
    // intercept loop works correctly for all pads, not just the selected one.
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        auto& mf       = padMnFreeze[i];
        const auto& ps = padManager.padSettings[i];
        mf.enabled.store(ps.mnFreezeEnabled, std::memory_order_relaxed);
        mf.note   .store(ps.midiNote,        std::memory_order_relaxed);
        mf.ch     .store(ps.midiChannel,     std::memory_order_relaxed);
        // isActive always starts false after a kit load — no freeze survives a load.
        mf.isActive.store(false, std::memory_order_relaxed);
    }

    // Update grid name labels for all pads
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        const auto& ps = padManager.padSettings[i];
        padGrid.setPadSampleName (i, ps.sampleFilePath.isEmpty()
                                       ? juce::String{}
                                       : juce::File (ps.sampleFilePath).getFileName());
    }

    if (padSelectionSource == PadSelectionSource::Global)
    {
        // A G pad is currently displayed in the SampleCard.  Loading a bank kit must NOT
        // call loadSampleFileAsync — its callAsync tail fires saveCurrentSampleState() →
        // captureSampleCardToPadSettings() → captureGlobalPadFromSampleCard(), which would
        // overwrite the G pad's settings with whichever kit pad happens to be in
        // padManager.selectedPadIndex.  Instead, preload all kit engines in the background
        // and keep the SampleCard showing the G pad unchanged.
        for (int i = 0; i < PadManager::kMaxPads; ++i)
        {
            const auto& ps = padManager.padSettings[i];
            if (!ps.sampleFilePath.isEmpty())
            {
                juce::File f (ps.sampleFilePath);
                if (f.existsAsFile())
                    preloadPadEngineAsync (i, f, ps);
            }
        }
        // Refresh the G pad display so any SampleCard controls that depend on kit state
        // (e.g. MnFreeze) are kept in sync.
        selectGlobalPad (selectedGlobalPadIndex);
    }
    else
    {
        // Load the currently selected kit pad into the UI (with all settings restored)
        const int curPad = padManager.selectedPadIndex;
        const auto& curPs = padManager.padSettings[curPad];
        if (!curPs.sampleFilePath.isEmpty())
        {
            juce::File f (curPs.sampleFilePath);
            if (f.existsAsFile())
            {
                // Reset folder navigation so Prev/Next scans the correct folder after kit load.
                currentFolder = f.getParentDirectory();
                {
                    juce::ScopedWriteLock wlock (folderLock);
                    folderAudioFiles.clear();
                }
                currentFileIndex = -1;

                sampleCard.restoreZoomAndScroll (1.0, 0.0f);
                loadSampleFileAsync (f, /*autoPlay=*/false, true, false, padSettingsToSnapshot (curPs));
            }
            else
            {
                sampleCard.setEmptyState (true);
            }
        }
        else
        {
            sampleCard.setEmptyState (true);
        }

        // Preload audio for all other pads in the background
        for (int i = 0; i < PadManager::kMaxPads; ++i)
        {
            if (i == curPad) continue;
            const auto& ps = padManager.padSettings[i];
            if (!ps.sampleFilePath.isEmpty())
            {
                juce::File f (ps.sampleFilePath);
                if (f.existsAsFile())
                    preloadPadEngineAsync (i, f, ps);
            }
        }
    }

    currentKitFile = file;
    kitIsDirty = false;

    // Sync the loaded kit into the active GJM bank slot
    {
        auto& activeB = gjmManager.banks[gjmManager.activeBank];
        activeB.kitFilePath = file.getFullPathName();
        activeB.displayName = file.getFileNameWithoutExtension();
        for (int i = 0; i < PadManager::kMaxPads; ++i)
            activeB.pads[i] = padManager.padSettings[i];
        activeB.sequence = seqPattern;
        activeB.isReady = true;
        activeB.isDirty = false;   // just loaded straight from disk
    }

    sampleCard.showTrimToast ("Kit loaded: " + file.getFileName(), false);
    sampleCard.refreshSequencer();   // show the freshly-loaded pattern on the Seq tab
    seqPattern.mode = seqPattern.safeRestoreMode();
    applyActiveTempo();              // the kit's own tempo may have changed
    refreshSeqTempoUI();
    applyClickSettings();            // ...and its meter, which lives in the pattern
    publishSeqPattern();
    sampleCard.refreshSequencer();
    applySeqMode();

    // Refresh the bank label (kit name may have just changed).
    updateGjmUI();

    // Restore this bank's temp/named working loop parked (not auto-playing).
    if (isLooperTransportIdle())
        requestBankLoopLoad (gjmManager.activeBank);

    // Remember it for the next launch. Loading a standalone kit supersedes any
    // previously loaded session, otherwise the session would win on restart.
    configManager->saveLastKitPath (file.getFullPathName());
    configManager->saveLastSessionPath (juce::String());
}

void MainComponent::newKitAction()
{
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    if (!gjmManager.isDirty && !kitIsDirty && !gjmManager.anyBankDirty())
    {
        clearAllPadsForNewKit();
        return;
    }

    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("New Session")
            .withMessage ("You have unsaved changes.\n"
                          "Save the session before starting a new one?")
            .withButton ("Save Session")
            .withButton ("Don't Save")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r == 0 || r == 3)  // Cancel or dismissed
                return;

            if (r == 2)  // Don't Save — clear immediately
            {
                clearAllPadsForNewKit();
                return;
            }

            // r == 1 — Save first, then clear
            saveSessionAction (false);
            // clearAllPadsForNewKit() is NOT called here because saveSessionAction
            // opens an async file dialog; the user flow is: save completes → user
            // manually clicks New Session again if they still want to clear.
        });
}

void MainComponent::clearAllPadsForNewKit()
{
    for (auto& t : padPreloadToken) ++t;
    for (auto& t : globalPreloadToken) ++t;

    clearSpreadState();

    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        // Skip pads that have nothing loaded.
        if (padManager.getSettings(i).sampleFilePath.isEmpty() && !padManager.hasEngine(i))
            continue;

        auto& engine = padManager.getEngine (i);
        engine.muteOutput.store (true);
        engine.clearActiveSoundFlags();
        engine.forceStopAllVoices();
        engine.clearSoundsAndVoices();
        engine.allNotesOff (0, false);
        {
            juce::ScopedLock lock (engine.sampleLock);
            engine.samples.clear();
            engine.selectedSampleIndex = 0;
        }
        engine.clearPeakCache();
        engine.muteOutput.store (false);

        padManager.getSettings(i).resetToDefaults();
        padGrid.setPadSampleName (i, {});
    }

    // Reset selected pad UI.
    sampleCard.updateUIFromSettings (padManager.getSettings (padManager.selectedPadIndex));
    sampleCard.setEmptyState (true);
    currentFolder = juce::File{};
    {
        juce::ScopedWriteLock wlock (folderLock);
        folderAudioFiles.clear();
    }
    currentFileIndex = -1;

    // Clear MNFreeze state for all pads.
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        padMnFreeze[i].isActive.store (false, std::memory_order_relaxed);
        padMnFreeze[i].enabled .store (false, std::memory_order_relaxed);
    }

    // Reset session identity — start fresh untitled session
    currentKitFile = juce::File{};
    kitIsDirty = false;
    gjmManager.reset();
    seqPattern = gjmManager.sequenceSlots[gjmManager.activeSlot];
    sampleCard.refreshSequencer();
    applyActiveTempo();
    refreshSeqTempoUI();
    stopSequencer();
    publishSeqPattern();
    applySeqOptions();
    updateGjmUI();

    sampleCard.showTrimToast ("New session started", false);
    printf ("[KIT] All pads cleared — new kit ready\n");
    fflush (stdout);
}

void MainComponent::clearBankKitAction()
{
    const int          bank1    = gjmManager.activeBank + 1;
    const juce::String bankName = gjmManager.activeBankName();

    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Clear Bank Kit")
            .withMessage ("Clear the kit in Bank " + juce::String (bank1)
                          + " (" + bankName + ")?\n\n"
                          "All 16 pads in this bank will be emptied and reset to defaults.\n"
                          "Other banks, the global loop pads and the session are not affected,\n"
                          "and no files are deleted from disk.\n\n"
                          "Are you sure? This cannot be undone.")
            .withButton ("Clear Bank Kit")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r != 1) return;    // 0 = dismissed, 2 = Cancel
            clearCurrentBankKit();
        });
}

void MainComponent::clearCurrentBankKit()
{
    for (auto& t : padPreloadToken) ++t;
    for (auto& t : globalPreloadToken) ++t;

    const int bank1 = gjmManager.activeBank + 1;
    clearSpreadState();

    // Stop and empty every kit-pad engine, then reset its settings to defaults.
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        if (padManager.hasEngine (i))
            clearEngineAudio (padManager.getEngine (i));

        padManager.padSettings[i].resetToDefaults();
        padMnFreeze[i].isActive.store (false, std::memory_order_relaxed);
        padMnFreeze[i].enabled .store (false, std::memory_order_relaxed);
        padGrid.setPadSampleName (i, {});
    }

    // Drop this bank's kit association so the clear survives a session save/load.
    // The .jai file on disk is left untouched and can be reloaded with "Load Bank Kit...".
    auto& bank = gjmManager.banks[gjmManager.activeBank];
    bank.kitFilePath.clear();
    bank.displayName.clear();
    bank.isReady = true;
    for (int i = 0; i < PadManager::kMaxPads; ++i)
        bank.pads[i] = padManager.padSettings[i];

    // The sequencer is session-global: clearing a bank only clears its pads, so it
    // must not wipe the active slot's pattern.
    stopSequencer();
    bank.sequence = SeqPattern{};   // legacy per-bank cache (deprecated)
    sampleCard.refreshSequencer();
    applyClickSettings();
    applyActiveTempo();             // a Kit-tempo bank falls back to the pattern's 120
    publishSeqPattern();

    // Reset folder navigation so Prev/Next won't walk the cleared sample's folder.
    currentFolder = juce::File{};
    {
        juce::ScopedWriteLock wlock (folderLock);
        folderAudioFiles.clear();
    }
    currentFileIndex = -1;

    // Refresh whatever the SampleCard is showing.  A displayed global pad must not be
    // clobbered by the bank clear, so re-display it instead of the kit pad.
    if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex >= 0)
    {
        selectGlobalPad (selectedGlobalPadIndex);
    }
    else
    {
        sampleCard.updateUIFromSettings (padManager.getSettings (padManager.selectedPadIndex));
        sampleCard.setEmptyState (true);
    }

    // The in-memory session now differs from what is on disk.  The bank itself is
    // empty, so it has no kit content left to be "dirty" — the session flag carries it.
    bank.isDirty        = false;
    gjmManager.isDirty  = true;
    kitIsDirty          = true;
    updateGjmUI();

    sampleCard.showTrimToast ("Bank " + juce::String (bank1)
                              + " kit and sequence cleared", false);
    printf ("[KIT] Bank %d kit cleared\n", bank1);
    fflush (stdout);
}

void MainComponent::clearEngineAudio (PadAudioEngine& engine)
{
    engine.muteOutput.store (true);
    engine.clearActiveSoundFlags();
    engine.forceStopAllVoices();
    engine.clearSoundsAndVoices();
    engine.allNotesOff (0, false);
    {
        juce::ScopedLock lock (engine.sampleLock);
        engine.samples.clear();
        engine.selectedSampleIndex = 0;
    }
    engine.clearPeakCache();
    engine.muteOutput.store (false);
}

void MainComponent::dumpPadSamplesAction()
{
    // Make sure the selected pad's latest UI settings are in its PadSettings.
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    struct Item
    {
        int    padIdx = -1;
        std::shared_ptr<juce::AudioBuffer<float>> audio;
        double sampleRate = 44100.0;
        double startSec   = 0.0;
        double endSec     = -1.0;
        int    totalCents = 0;
        juce::String baseName;
    };

    std::vector<Item> items;
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        const auto& ps = padManager.padSettings[i];
        if (ps.sampleFilePath.isEmpty() || ! padManager.hasEngine (i)) continue;

        auto& eng = padManager.getEngine (i);
        auto audio = eng.getSelectedAudioData();
        if (audio == nullptr || audio->getNumSamples() == 0) continue;

        Item it;
        it.padIdx     = i;
        it.audio      = std::move (audio);
        it.sampleRate = eng.getSelectedSampleRate() > 0.0 ? eng.getSelectedSampleRate() : 44100.0;
        it.startSec   = ps.startPointSeconds;
        it.endSec     = ps.endPointSeconds;
        it.totalCents = ps.pitchCents + ps.basePitchOffset * 100;
        it.baseName   = juce::File (ps.sampleFilePath).getFileNameWithoutExtension();
        items.push_back (std::move (it));
    }

    if (items.empty())
    {
        sampleCard.showTrimToast ("No pad samples to dump", true);
        return;
    }

    const juce::File startDir = configManager->getLastDirectory().exists()
        ? configManager->getLastDirectory()
        : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    dumpFolderChooser = std::make_unique<juce::FileChooser> (
        "Choose a folder for the dumped pad samples", startDir);

    dumpFolderChooser->launchAsync (
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this, items] (const juce::FileChooser& fc)
        {
            auto folder = fc.getResult();
            if (folder == juce::File{}) return;
            if (! folder.isDirectory()) folder = folder.getParentDirectory();
            if (! folder.isDirectory()) return;

            configManager->saveLastDirectory (folder);

            juce::Component::SafePointer<MainComponent> safeThis (this);
            backgroundThreads.addJob ([safeThis, items, folder]() mutable
            {
                int done   = 0;
                int failed = 0;

                for (const auto& it : items)
                {
                    const int numCh  = it.audio->getNumChannels();
                    const int srcLen = it.audio->getNumSamples();
                    if (numCh <= 0 || srcLen <= 0) { ++failed; continue; }

                    const int startSmp = juce::jlimit (0, srcLen,
                                                       (int) std::floor (it.startSec * it.sampleRate));
                    int endSmp = srcLen;
                    if (it.endSec > 0.0)
                        endSmp = juce::jlimit (startSmp + 1, srcLen,
                                               (int) std::floor (it.endSec * it.sampleRate));
                    const int regionLen = juce::jmax (1, endSmp - startSmp);

                    double ratio = std::pow (2.0, (double) it.totalCents / 1200.0);
                    if (! (ratio > 0.0)) ratio = 1.0;
                    const int outLen = juce::jmax (1, (int) std::ceil ((double) regionLen / ratio));

                    juce::AudioBuffer<float> out (numCh, outLen);
                    for (int ch = 0; ch < numCh; ++ch)
                    {
                        const float* src = it.audio->getReadPointer (ch);
                        float* dst = out.getWritePointer (ch);
                        for (int s = 0; s < outLen; ++s)
                        {
                            const double pos = (double) startSmp + (double) s * ratio;
                            const int i0 = (int) std::floor (pos);
                            const double frac = pos - (double) i0;
                            const int i1 = i0 + 1;
                            const float v0 = (i0 >= startSmp && i0 < endSmp) ? src[i0] : 0.0f;
                            const float v1 = (i1 >= startSmp && i1 < endSmp) ? src[i1] : 0.0f;
                            dst[s] = v0 + (float) frac * (v1 - v0);
                        }
                    }

                    juce::String safeBase = juce::File::createLegalFileName (it.baseName);
                    if (safeBase.isEmpty()) safeBase = "sample";
                    const juce::String fileName =
                        "pad" + juce::String (it.padIdx + 1).paddedLeft ('0', 2)
                        + "_" + safeBase + ".wav";
                    const auto outFile = folder.getChildFile (fileName);

                    juce::WavAudioFormat wavFormat;
                    auto outStream = std::unique_ptr<juce::FileOutputStream> (outFile.createOutputStream());
                    if (outStream == nullptr) { ++failed; continue; }

                    auto* writer = wavFormat.createWriterFor (outStream.get(), it.sampleRate,
                                                              (unsigned int) numCh, 24, {}, 0);
                    if (writer == nullptr) { ++failed; continue; }

                    outStream.release();   // writer owns the stream now
                    std::unique_ptr<juce::AudioFormatWriter> w (writer);
                    const bool ok = w->writeFromAudioSampleBuffer (out, 0, outLen);
                    if (ok) ++done;
                    else { ++failed; outFile.deleteFile(); }
                }

                juce::MessageManager::callAsync ([safeThis, folder, done, failed]()
                {
                    if (auto* self = safeThis.getComponent())
                    {
                        juce::String msg = "Dumped " + juce::String (done)
                                         + " pad samples to " + folder.getFileName();
                        if (failed > 0)
                            msg += " (" + juce::String (failed) + " failed)";
                        self->sampleCard.showTrimToast (msg, failed > 0);
                    }
                });
            });
        });
}

void MainComponent::navigateKit (int direction)
{
    if (!currentKitFile.existsAsFile()) return;

    const juce::File folder = currentKitFile.getParentDirectory();
    juce::Array<juce::File> kits;
    folder.findChildFiles (kits, juce::File::findFiles, false, "*.jai");
    kits.sort();

    if (kits.isEmpty()) return;

    int current = -1;
    for (int i = 0; i < kits.size(); ++i)
        if (kits[i] == currentKitFile) { current = i; break; }

    // Wrap around: if kit was renamed/moved since load, current == -1 → start at 0 or last
    int next = 0;
    if (current >= 0)
        next = (current + direction + kits.size()) % kits.size();
    else
        next = (direction > 0) ? 0 : kits.size() - 1;

    if (kits[next] == currentKitFile) return;   // only one .jai in folder

    configManager->saveLastKitFolder (folder.getFullPathName());
    loadKitFromFile (kits[next]);
}

//==============================================================================
// GJM — Global Jaiba Map implementation
//==============================================================================

void MainComponent::loadGjmFromFile (const juce::File& file)
{
    if (!gjmManager.loadManifest (file))
    {
        sampleCard.showTrimToast ("Invalid .gjm file", true);
        return;
    }
    // loadManifest() sets isUntitled=false, isDirty=false, isLoaded=true
    // Remember it so the whole setup comes back on the next launch.
    configManager->saveLastSessionPath (file.getFullPathName());

    // Disable bank nav while the background parse job runs
    globalControlsBar.setMaxBank (GjmManager::kNumBanks);
    globalControlsBar.setBankIndex (1);
    globalControlsBar.setNavEnabled (false);
    gjmParsing.store (true);

    gjmStatusLabel.setText ("Loading session...", juce::dontSendNotification);
    gjmStatusLabel.setColour (juce::Label::backgroundColourId, juce::Colour (0xFF001C1C));
    gjmStatusLabel.setColour (juce::Label::textColourId,       juce::Colour (0xFF00E676));

    // Parse all 16 bank kit files in a single background job (sequential XML reads, ~20-80ms total).
    // When done, callAsync fires finishGjmLoad() on the message thread.
    backgroundThreads.addJob ([this]()
    {
        gjmManager.parseAllBanks();   // thread-safe: only this job writes to banks[].pads
        juce::MessageManager::callAsync ([this]() { finishGjmLoad(); });
    });
}

void MainComponent::finishGjmLoad()
{
    gjmParsing.store (false);
    globalControlsBar.setNavEnabled (true);

    // Global loop pads (G1-G5) are superseded by the sequence slots: don't restore
    // or preload them.  Their engines stay null so they can't render or be triggered.
    // (Full removal of the dormant loop-pad code happens with the per-bank looper.)

    // Load the active sequence slot, migrating the legacy per-bank sequencer once.
    {
        auto hasContent = [] (const SeqPattern& p) -> bool
        {
            for (const auto& t : p.tracks)
                if (! t.hits.empty() || ! t.blocks.empty() || t.sound.hasSound) return true;
            return false;
        };

        // One-time migration: if no slot has content yet, adopt the first bank that
        // still carries a legacy .jai <Sequencer> into slot 0.
        bool anySlotContent = false;
        for (const auto& s : gjmManager.sequenceSlots)
            if (hasContent (s)) { anySlotContent = true; break; }

        if (! anySlotContent)
        {
            for (int b = 0; b < GjmManager::kNumBanks; ++b)
            {
                if (hasContent (gjmManager.banks[b].sequence))
                {
                    gjmManager.sequenceSlots[0] = gjmManager.banks[b].sequence;
                    gjmManager.slotSourceBank[0] = b;
                    break;
                }
            }
        }

        seqPattern = gjmManager.sequenceSlots[gjmManager.activeSlot];
        seqPattern.mode = seqPattern.safeRestoreMode();
    }

    refreshSlotLauncher();

    // Session transport/mix options travel with the .gjm (click sync, Seq level).
    applySeqOptions();

    // activeBank is already 0 from loadManifest() — do NOT set it here.
    // Setting it before switchGjmBank(0) would make activeBank == bankIdx inside
    // switchGjmBank, causing the outgoing-save guard to fire and overwrite bank 0's
    // freshly-parsed data with the empty startup padSettings.
    switchGjmBank (0);

    const int n = gjmManager.numBanksWithFiles();
    sampleCard.showTrimToast ("GJM loaded: " + gjmManager.gjmFile.getFileNameWithoutExtension()
                              + "  (" + juce::String (n) + " banks)", false);
}

void MainComponent::saveGjmToFile (const juce::File& file)
{
    // gjmManager.isUntitled is true at the start of every session (loadLastSession()
    // always calls gjmManager.reset()), so banks[1..15] are at their reset defaults
    // (kitFilePath empty, isReady=false) even if the user is saving over an EXISTING
    // .gjm file that has 16 banks worth of kit references. Without this hydration
    // step, saveManifest() below would write an empty kitPath for every bank except
    // the active one — severing the manifest's links to the other banks' .jai files
    // (which remain untouched on disk but become unreachable on the next Load
    // Session, appearing as "erased" config). Loading the existing manifest first
    // populates banks[].kitFilePath/displayName for all banks so they round-trip
    // unchanged; only the active bank is then overwritten below with the current
    // in-memory pad settings.
    if (gjmManager.isUntitled && file.existsAsFile())
        gjmManager.loadManifest (file);

    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    // Loop pads are superseded by slots: leave globalPads at their defaults so no
    // stale <GlobalLoopPads> section is written.

    // Flush active bank's in-memory pads into gjmManager before writing
    {
        auto& activeB = gjmManager.banks[gjmManager.activeBank];
        for (int i = 0; i < PadManager::kMaxPads; ++i)
            activeB.pads[i] = padManager.padSettings[i];
        activeB.isReady = true;
    }

    // The sequencer belongs to the session now: save the active slot's live pattern.
    gjmManager.sequenceSlots[gjmManager.activeSlot] = seqPattern;

    // For each bank that has samples and no kit file path yet, auto-generate one
    for (int b = 0; b < GjmManager::kNumBanks; ++b)
    {
        auto& bank = gjmManager.banks[b];
        if (!bank.isReady) continue;

        bool hasSamples = false;
        for (auto& ps : bank.pads)
            if (!ps.sampleFilePath.isEmpty()) { hasSamples = true; break; }
        if (!hasSamples) continue;

        if (bank.kitFilePath.isEmpty())
        {
            // Use user-set display name if it's not a placeholder, otherwise auto-number
            const bool hasCustomName = bank.displayName.isNotEmpty()
                && bank.displayName != ("Bank " + juce::String (b + 1));

            juce::String kitFilename = hasCustomName
                ? (bank.displayName + "_kit.jai")
                : juce::String::formatted ("kit-%03d.jai", b + 1);

            bank.kitFilePath = file.getParentDirectory()
                                   .getChildFile (kitFilename)
                                   .getFullPathName();
            bank.displayName = juce::File (bank.kitFilePath).getFileNameWithoutExtension();
        }

        gjmManager.saveBankKit (b, file);
    }

    if (gjmManager.saveManifest (file))
    {
        gjmManager.gjmFile    = file;
        gjmManager.isUntitled = false;
        gjmManager.isDirty    = false;
        kitIsDirty = false;

        // Saving the session also writes every bank's .jai, so no bank is dirty now.
        for (auto& b : gjmManager.banks)
            b.isDirty = false;

        configManager->saveLastKitFolder (file.getParentDirectory().getFullPathName());
        configManager->saveLastSessionPath (file.getFullPathName());
        if (! quietSave)
            sampleCard.showTrimToast ("Session saved: " + file.getFileName(), false);
        updateGjmUI();
    }
    else
    {
        sampleCard.showTrimToast ("Failed to save session", true);
    }
}

void MainComponent::toggleCardMaximized ()
{
    if (! cardMaximized && hexViewMode)
        setHexViewMode (false);

    cardMaximized = ! cardMaximized;
    maximizeButton.setButtonText (cardMaximized ? "Restore" : "Max");
    sampleCard.setLooperMaxView (cardMaximized);
    resized();
    repaint();   // repaint the whole strip, not just the moved controls' dirty rects
}

void MainComponent::setHexViewMode (bool shouldShowHex)
{
    if (shouldShowHex && cardMaximized)
    {
        cardMaximized = false;
        maximizeButton.setButtonText ("Max");
        sampleCard.setLooperMaxView (false);
    }

    if (! shouldShowHex)
    {
        // Leaving Hex View always collapses the Edit Card immediately and
        // restores the normal Studio layout.
        hexEditAnimator.cancelAnimation (&sampleCard, false);
        hexEditOverlayOpen = false;
        editPadButton.setToggleState (false, juce::dontSendNotification);
        padGrid.setHexEditOverlayActive (false);
        sampleCard.setHexOverlayMode (false);
        sampleCard.setAlpha (1.0f);
    }

    hexViewMode = shouldShowHex;
    hexViewButton.setToggleState (hexViewMode, juce::dontSendNotification);
    hexViewButton.setButtonText (hexViewMode ? "Row View" : "Hex View");
    editPadButton.setVisible (hexViewMode);

    if (hexViewMode && vizMode)
    {
        vizMode = false;
        vizToggleButton.setToggleState (false, juce::dontSendNotification);
        fftVisualizer.setVisible (false);
        fftVisualizer.stopVisualizer();
    }

    padGrid.setHexMode (hexViewMode);

    // Pure Hex Performance View keeps sampleCard hidden unless Edit is ON.
    const bool showEditOverlay = hexViewMode && hexEditOverlayOpen;
    sampleCard.setVisible ((! hexViewMode && ! vizMode) || showEditOverlay);
    fftVisualizer.setVisible (! hexViewMode && vizMode);
    levelMeter.setVisible (! hexViewMode);
    slotLauncher.setVisible (! hexViewMode);

    if (showEditOverlay)
        sampleCard.toFront (false);

    resized();
    repaint();
}

juce::Rectangle<int> MainComponent::getHexEditCardBounds() const
{
    auto area = padGrid.getBounds();
    if (area.isEmpty())
        area = getLocalBounds();

    const int maxW = juce::jmax (80, juce::jmin (900, area.getWidth() - 24));
    const int maxH = juce::jmax (80, juce::jmin (620, area.getHeight() - 24));

    int w = juce::jmin (maxW, juce::jmax (320, juce::roundToInt (area.getWidth()  * 0.72f)));
    int h = juce::jmin (maxH, juce::jmax (260, juce::roundToInt (area.getHeight() * 0.72f)));

    return area.withSizeKeepingCentre (w, h);
}

juce::Rectangle<int> MainComponent::getHexEditBloomBounds() const
{
    const auto finalB = getHexEditCardBounds();
    const int w = juce::jmax (80, finalB.getWidth()  / 7);
    const int h = juce::jmax (60, finalB.getHeight() / 5);

    juce::Point<float> centre = finalB.getCentre().toFloat();
    if (padGrid.getSelectedPadIndex() >= 0)
        centre = padGrid.getHexPadCentre (padGrid.getSelectedPadIndex())
               + padGrid.getPosition().toFloat();

    return juce::Rectangle<int> (
        juce::roundToInt (centre.x - (float) w * 0.5f),
        juce::roundToInt (centre.y - (float) h * 0.5f),
        w, h);
}

void MainComponent::setHexEditOverlay (bool open)
{
    if (! hexViewMode)
    {
        editPadButton.setToggleState (false, juce::dontSendNotification);
        return;
    }

    if (open)
    {
        if (hexEditOverlayOpen)
            return;

        // No selected pad -> fall back to pad 1 so the card always has content.
        if (padGrid.getSelectedPadIndex() < 0)
            padGrid.selectPad (0);

        hexEditOverlayOpen = true;
        editPadButton.setToggleState (true, juce::dontSendNotification);
        padGrid.setHexEditOverlayActive (true);

        sampleCard.setHexOverlayMode (true);
        sampleCard.setVisible (true);
        sampleCard.toFront (false);

        const auto finalBounds = getHexEditCardBounds();
        const auto bloomBounds = getHexEditBloomBounds();

        hexEditAnimator.cancelAnimation (&sampleCard, false);
        sampleCard.setAlpha (0.0f);
        sampleCard.setBounds (bloomBounds);
        hexEditAnimator.animateComponent (&sampleCard, finalBounds, 1.0f, 160,
                                          false, 0.0, 1.0);
    }
    else
    {
        if (! hexEditOverlayOpen && ! hexEditAnimator.isAnimating (&sampleCard))
        {
            editPadButton.setToggleState (false, juce::dontSendNotification);
            padGrid.setHexEditOverlayActive (false);
            return;
        }

        hexEditOverlayOpen = false;
        editPadButton.setToggleState (false, juce::dontSendNotification);

        // Collapse back toward the selected hexagon; the animator's completion
        // callback hides sampleCard and clears the dim layer.
        const auto collapseBounds = getHexEditBloomBounds();
        hexEditAnimator.cancelAnimation (&sampleCard, false);
        hexEditAnimator.animateComponent (&sampleCard, collapseBounds, 0.0f, 140,
                                          false, 0.0, 1.0);
    }

    repaint();
}

void MainComponent::switchGjmBank (int bankIdx)
{
    for (auto& t : padPreloadToken) ++t;
    for (auto& t : globalPreloadToken) ++t;

    if (bankIdx < 0 || bankIdx >= GjmManager::kNumBanks) return;
    if (!gjmManager.isLoaded) return;

    clearSpreadState();

    // Safety fallback: if the bank somehow wasn't pre-parsed (e.g. file added after load),
    // parse it synchronously now (fast XML only, <5ms).
    gjmManager.ensureBankReady (bankIdx);

    // Save outgoing bank's current state back to gjmManager — but ONLY when actually
    // switching to a different bank. On initial load, activeBank == bankIdx == 0, and
    // skipping this prevents empty startup padSettings from overwriting the freshly-parsed
    // bank 0 data.
    if (gjmManager.activeBank != bankIdx)
    {
        // When a G pad is selected, captureSampleCardToPadSettings routes to
        // captureGlobalPadFromSampleCard which reads the SampleCard — but the
        // SampleCard may still hold stale kit-pad MIDI values from the previous
        // operation (before the G pad was displayed).  Use saveGlobalPadStateFromEngine
        // instead, which reads the engine for audio data and the SampleCard only when
        // this G pad is the one actually shown.
        if (padSelectionSource == PadSelectionSource::Bank)
        {
            captureSampleCardToPadSettings (padManager.selectedPadIndex);
        }
        else
        {
            saveGlobalPadStateFromEngine (selectedGlobalPadIndex);
            // kit pad settings in padManager.padSettings are already up-to-date
            // (captureSampleCardToPadSettings was called when the kit pad was last deselected)
        }
        auto& outgoing = gjmManager.banks[gjmManager.activeBank];
        for (int i = 0; i < PadManager::kMaxPads; ++i)
            outgoing.pads[i] = padManager.padSettings[i];
        outgoing.isReady = true;
    }

    // Swap padManager settings with the target bank's cached pads
    gjmManager.activeBank = bankIdx;
    const auto& incoming = gjmManager.banks[bankIdx];
    for (int i = 0; i < PadManager::kMaxPads; ++i)
        padManager.padSettings[i] = incoming.pads[i];

    // The sequencer is session-global now: bank switch swaps pads only, and the
    // active slot's pattern stays put.  Just refresh the Seq tab + engine.
    sampleCard.refreshSequencer();
    applySeqMode();

    // The new bank may follow a different tempo source (D4/D9) and its own meter.
    applyActiveTempo();
    refreshSeqTempoUI();
    applyClickSettings();
    publishSeqPattern();   // the pool plays the new bank's pattern

    // Looper: a playing/recording loop keeps running across bank switches.
    // Once the transport is stopped, swap to the new bank's active loop (its
    // temp loop if it has one, otherwise its selected named loop).
    if (isLooperTransportIdle())
        requestBankLoopLoad (bankIdx);

    // Sync MNFreeze atomics so MIDI intercept reflects the new bank instantly
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        auto& mf       = padMnFreeze[i];
        const auto& ps = padManager.padSettings[i];
        mf.enabled.store (ps.mnFreezeEnabled, std::memory_order_relaxed);
        mf.note   .store (ps.midiNote,        std::memory_order_relaxed);
        mf.ch     .store (ps.midiChannel,     std::memory_order_relaxed);
        mf.isActive.store (false,             std::memory_order_relaxed);
    }

    // Clear audio engines for pads that have no sample in the incoming bank.
    // Without this, MIDI events would still trigger playback from the previous bank's
    // loaded audio data — the engine holds sound even when the padSettings are swapped.
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        if (padManager.padSettings[i].sampleFilePath.isEmpty() && padManager.hasEngine (i))
        {
            auto& engine = padManager.getEngine (i);
            engine.muteOutput.store (true);
            engine.clearActiveSoundFlags();
            engine.forceStopAllVoices();
            engine.clearSoundsAndVoices();
            engine.allNotesOff (0, false);
            {
                juce::ScopedLock lock (engine.sampleLock);
                engine.samples.clear();
                engine.selectedSampleIndex = 0;
            }
            engine.clearPeakCache();
            engine.muteOutput.store (false);
        }
    }

    // Update grid name labels for all 16 pads
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        const auto& ps = padManager.padSettings[i];
        padGrid.setPadSampleName (i, ps.sampleFilePath.isEmpty()
                                       ? juce::String{}
                                       : juce::File (ps.sampleFilePath).getFileName());
    }

    const bool gPadSelected = (padSelectionSource == PadSelectionSource::Global);
    const int  savedGIdx    = gPadSelected ? selectedGlobalPadIndex : -1;

    // When a G pad is selected: re-display it immediately (before any loadSampleFileAsync
    // callAsync fires) and pre-warm all kit pad engines in the background, then return early.
    // The previous deferred-callAsync approach caused a race: loadSampleFileAsync's own
    // callAsync modified the SampleCard between the bank-switch and the deferred
    // selectGlobalPad, so the G pad display read stale SampleCard state.
    if (gPadSelected && savedGIdx >= 0)
    {
        // Pre-warm kit pad engines first (non-blocking background jobs) so MIDI
        // triggers respond instantly after the bank switch.
        for (int i = 0; i < PadManager::kMaxPads; ++i)
        {
            const auto& ps = padManager.padSettings[i];
            if (!ps.sampleFilePath.isEmpty())
            {
                juce::File f (ps.sampleFilePath);
                if (f.existsAsFile())
                    preloadPadEngineAsync (i, f, ps);
            }
        }

        // Now redisplay the G pad from clean globalSettings state.
        // globalSettings[savedGIdx] was saved by saveGlobalPadStateFromEngine above,
        // so it is authoritative and not contaminated by SampleCard display state.
        selectGlobalPad (savedGIdx);
        updateGjmUI();
        DBG ("[GJM] Switched to bank " + juce::String (bankIdx + 1) + ": " + incoming.displayName + " (G pad retained)");
        return;
    }

    // Kit pad selected path: load the selected kit pad's audio into the SampleCard.
    const int  curPad = padManager.selectedPadIndex;
    const auto& curPs = padManager.padSettings[curPad];
    if (!curPs.sampleFilePath.isEmpty())
    {
        juce::File f (curPs.sampleFilePath);
        if (f.existsAsFile())
        {
            currentFolder = f.getParentDirectory();
            { juce::ScopedWriteLock wlock (folderLock); folderAudioFiles.clear(); }
            currentFileIndex = -1;
            sampleCard.restoreZoomAndScroll (1.0, 0.0f);
            loadSampleFileAsync (f, /*autoPlay=*/false, true, false, padSettingsToSnapshot (curPs));
        }
        else
        {
            sampleCard.setEmptyState (true);
        }
    }
    else
    {
        sampleCard.setEmptyState (true);
    }

    // Pre-warm audio for all other pads in the new bank (background, non-blocking)
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        if (i == curPad) continue;
        const auto& ps = padManager.padSettings[i];
        if (!ps.sampleFilePath.isEmpty())
        {
            juce::File f (ps.sampleFilePath);
            if (f.existsAsFile())
                preloadPadEngineAsync (i, f, ps);
        }
    }

    updateGjmUI();
    DBG ("[GJM] Switched to bank " + juce::String (bankIdx + 1) + ": " + incoming.displayName);
}

void MainComponent::updateGjmUI()
{
    const int  bank1     = gjmManager.activeBank + 1;
    const bool untitled  = gjmManager.isUntitled;
    const bool dirty     = gjmManager.isDirty;

    // Kit button always labelled "Session"
    kitButton.setButtonText ("Session");

    // Session name in kitNameLabel
    const juce::String sessionName = untitled
        ? (dirty ? "Untitled*" : "New Session")
        : gjmManager.gjmFile.getFileNameWithoutExtension() + (dirty ? "*" : "");

    kitNameLabel.setText (sessionName, juce::dontSendNotification);
    kitNameLabel.setColour (juce::Label::backgroundColourId, juce::Colour (0xFF00E676));
    kitNameLabel.setColour (juce::Label::textColourId,       juce::Colour (0xFF021A1A));

    // GJM status label
    juce::String statusText = "Bank " + juce::String (bank1) + " / "
                            + juce::String (GjmManager::kNumBanks);
    if (!untitled)
        statusText = gjmManager.gjmFile.getFileNameWithoutExtension() + "  " + statusText;

    gjmStatusLabel.setText (statusText, juce::dontSendNotification);
    gjmStatusLabel.setColour (juce::Label::backgroundColourId,
        untitled ? juce::Colour (0xFF001C1C) : juce::Colour (0xFF001C1C));
    gjmStatusLabel.setColour (juce::Label::textColourId,
        untitled ? juce::Colour (0xA6F5F9F8) : juce::Colour (0xFF00E676));

    // Bank nav controls — label reads "Bank N : <kit name>" where the suffix is:
    //   • the kit's name, when this bank is backed by a named .jai kit
    //   • "no_name", when the bank only lives in the session and holds samples
    //   • "empty", when the bank holds no samples at all
    globalControlsBar.setBankSuffix (activeBankNameSuffix());
    globalControlsBar.setBankIndex (bank1);
    globalControlsBar.setMaxBank (GjmManager::kNumBanks);
    globalControlsBar.setNavEnabled (!gjmParsing.load());
}

// Works out the kit-name suffix shown between the bank Down/Up buttons.
// "Sounds" are read from padManager.padSettings because that array is the LIVE
// working set for the active bank (gjmManager.banks[] is only refreshed on
// bank switch / save, so it can be stale for the bank currently on screen).
juce::String MainComponent::activeBankNameSuffix() const
{
    const int  bank1 = gjmManager.activeBank + 1;
    const auto& bank = gjmManager.banks[gjmManager.activeBank];

    bool hasSounds = false;
    for (int i = 0; i < PadManager::kMaxPads; ++i)
        if (padManager.padSettings[i].sampleFilePath.isNotEmpty()) { hasSounds = true; break; }

    if (!hasSounds)
        return bank.isDirty ? juce::String ("empty*") : juce::String ("empty");

    juce::String kitName = bank.displayName;

    // Placeholders that mean "this bank has no real kit name yet":
    //   "Bank N"  — manifest entry with no stored name
    //   "kit-00N" — auto-generated by saveGjmToFile() for a session-only bank
    const juce::String placeholder = "Bank " + juce::String (bank1);
    const juce::String autoKitName = "kit-" + juce::String (bank1).paddedLeft ('0', 3);
    if (kitName == placeholder || kitName == autoKitName)
        kitName.clear();

    juce::String suffix = kitName.isNotEmpty() ? kitName : juce::String ("no_name");

    // Unsaved edits to this bank's kit get an asterisk, e.g. "Bank 1 : Kick*".
    if (bank.isDirty)
        suffix += "*";

    return suffix;
}

// Flags the active bank's kit as having unsaved edits and refreshes the bank
// label so the asterisk ("Bank 1 : Kick*") appears.  Deliberately does NOT set
// gjmManager.isDirty: editing pad settings changes the bank's .jai, not the
// session manifest, so "Save Bank Kit" is enough to clear it.  Cheap when already
// dirty, so it is safe to call from high-frequency listeners (slider drags).
void MainComponent::markKitDirty()
{
    auto& bank = gjmManager.banks[gjmManager.activeBank];
    const bool wasDirty = bank.isDirty;

    bank.isDirty = true;
    kitIsDirty   = true;

    if (!wasDirty)
        updateGjmUI();
}

void MainComponent::saveSessionAction (bool forceDialog)
{
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    if (gjmManager.isUntitled || forceDialog || !gjmManager.gjmFile.existsAsFile())
    {
        // First save or "Save As" — ask the user to pick a location
        const juce::String savedFolder = configManager->getLastKitFolder();
        const juce::File startDir = savedFolder.isNotEmpty() && juce::File(savedFolder).isDirectory()
                                        ? juce::File(savedFolder)
                                        : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

        gjmFileChooser = std::make_unique<juce::FileChooser> (
            "Save Session", startDir, "*.gjm");

        gjmFileChooser->launchAsync (
            juce::FileBrowserComponent::saveMode |
            juce::FileBrowserComponent::canSelectFiles,
            [this] (const juce::FileChooser& fc)
            {
                auto chosen = fc.getResult();
                if (chosen == juce::File{}) return;  // user cancelled
                if (chosen.getFileExtension().toLowerCase() != ".gjm")
                    chosen = chosen.withFileExtension ("gjm");
                configManager->saveLastKitFolder (chosen.getParentDirectory().getFullPathName());
                saveGjmToFile (chosen);
            });
    }
    else
    {
        // Named session — save directly, no dialog
        saveGjmToFile (gjmManager.gjmFile);
    }
}

void MainComponent::loadSessionAction()
{
    const juce::String savedFolder = configManager->getLastKitFolder();
    const juce::File startDir = savedFolder.isNotEmpty() && juce::File(savedFolder).isDirectory()
                                    ? juce::File(savedFolder)
                                    : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    gjmFileChooser = std::make_unique<juce::FileChooser> (
        "Load Session", startDir, "*.gjm");

    gjmFileChooser->launchAsync (
        juce::FileBrowserComponent::openMode |
        juce::FileBrowserComponent::canSelectFiles,
        [this] (const juce::FileChooser& fc)
        {
            auto chosen = fc.getResult();
            if (chosen == juce::File{} || !chosen.existsAsFile()) return;
            configManager->saveLastKitFolder (chosen.getParentDirectory().getFullPathName());
            loadGjmFromFile (chosen);
        });
}

void MainComponent::saveBankKitAction (bool forceDialog)
{
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    // Flush into active GJM bank before saving
    auto& activeB = gjmManager.banks[gjmManager.activeBank];
    for (int i = 0; i < PadManager::kMaxPads; ++i)
        activeB.pads[i] = padManager.padSettings[i];
    activeB.isReady = true;

    // A named bank kit is overwritten in place — no dialog.  "Save Bank Kit As..."
    // (forceDialog=true) always asks for a location, like "Save Session As...".
    if (!forceDialog && activeB.kitFilePath.isNotEmpty())
    {
        juce::File existing (activeB.kitFilePath);
        if (existing.existsAsFile())
        {
            saveKitToFile (existing);
            if (!gjmManager.isUntitled && gjmManager.gjmFile.existsAsFile())
                gjmManager.saveManifest (gjmManager.gjmFile);
            updateGjmUI();
            return;
        }
        // File vanished (moved/deleted) — fall through to the chooser.
    }

    const juce::String savedFolder = configManager->getLastKitFolder();
    const juce::File startDir = savedFolder.isNotEmpty() && juce::File(savedFolder).isDirectory()
                                    ? juce::File(savedFolder)
                                    : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    kitFileChooser = std::make_unique<juce::FileChooser> (
        forceDialog ? "Save Bank Kit As" : "Save Bank Kit", startDir, "*.jai");

    kitFileChooser->launchAsync (
        juce::FileBrowserComponent::saveMode |
        juce::FileBrowserComponent::canSelectFiles,
        [this] (const juce::FileChooser& fc)
        {
            auto chosen = fc.getResult();
            if (chosen == juce::File{}) return;
            if (chosen.getFileExtension().toLowerCase() != ".jai")
                chosen = chosen.withFileExtension ("jai");

            configManager->saveLastKitFolder (chosen.getParentDirectory().getFullPathName());

            // Store kit path in current bank
            gjmManager.banks[gjmManager.activeBank].kitFilePath = chosen.getFullPathName();
            gjmManager.banks[gjmManager.activeBank].displayName = chosen.getFileNameWithoutExtension();

            saveKitToFile (chosen);

            // If session is saved, also update the manifest to record the new kit path
            if (!gjmManager.isUntitled && gjmManager.gjmFile.existsAsFile())
                gjmManager.saveManifest (gjmManager.gjmFile);

            updateGjmUI();
        });
}

void MainComponent::loadBankKitAction()
{
    const juce::String savedFolder = configManager->getLastKitFolder();
    const juce::File startDir = savedFolder.isNotEmpty() && juce::File(savedFolder).isDirectory()
                                    ? juce::File(savedFolder)
                                    : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    kitFileChooser = std::make_unique<juce::FileChooser> (
        "Load Bank Kit", startDir, "*.jai");

    kitFileChooser->launchAsync (
        juce::FileBrowserComponent::openMode |
        juce::FileBrowserComponent::canSelectFiles,
        [this] (const juce::FileChooser& fc)
        {
            auto chosen = fc.getResult();
            if (chosen == juce::File{} || !chosen.existsAsFile()) return;
            configManager->saveLastKitFolder (chosen.getParentDirectory().getFullPathName());

            loadKitFromFile (chosen);
            gjmManager.isDirty = false;  // loading a saved kit is not a dirty action
            updateGjmUI();
        });
}

MainComponent::TrimSettingsSnapshot MainComponent::padSettingsToSnapshot (const PadSettings& ps) const
{
    TrimSettingsSnapshot snap;
    snap.valid                    = true;
    snap.pitchCents               = ps.pitchCents;
    snap.basePitchOffset          = ps.basePitchOffset;
    snap.centerPitchCents         = ps.centerPitchCents;
    snap.tuneApplied              = ps.tuneApplied;
    snap.pitchManual              = ps.pitchManual;
    snap.baseTuningHz             = ps.baseTuningHz;
    snap.pitchStepCents           = ps.pitchStepCents;
    snap.detectedNoteName         = ps.detectedNoteName;
    snap.detectedFreqHz           = ps.detectedFreqHz;
    snap.loopEnabled              = ps.loopEnabled;
    snap.oneShotEnabled           = ps.oneShotEnabled;
    snap.reverseEnabled           = ps.reverseEnabled;
    snap.bounceEnabled            = ps.bounceEnabled;
    snap.volumeLevel              = ps.volumeLevel;
    snap.metronomeVolume          = ps.metronomeVolume;
    snap.normEnabled              = ps.normEnabled;
    snap.normTargetDb             = ps.normTargetDb;
    snap.adsrEnabled              = ps.adsrEnabled;
    snap.adsrAttackMs             = ps.adsrAttackMs;
    snap.adsrDecayMs              = ps.adsrDecayMs;
    snap.adsrSustain              = ps.adsrSustain;
    snap.adsrReleaseMs            = ps.adsrReleaseMs;
    snap.eqEnabled                = ps.eqEnabled;
    snap.eq1Freq  = ps.eq1Freq;  snap.eq1Gain = ps.eq1Gain; snap.eq1Q = ps.eq1Q; snap.eq1Mode = ps.eq1Mode;
    snap.eq2Freq  = ps.eq2Freq;  snap.eq2Gain = ps.eq2Gain; snap.eq2Q = ps.eq2Q; snap.eq2Mode = ps.eq2Mode;
    snap.eq3Freq  = ps.eq3Freq;  snap.eq3Gain = ps.eq3Gain; snap.eq3Q = ps.eq3Q; snap.eq3Mode = ps.eq3Mode;
    snap.padGain                   = ps.padGain;
    snap.transientDetectionEnabled = ps.transientDetectionEnabled;
    snap.transientThreshold        = ps.transientThreshold;
    snap.gridSnapEnabled           = ps.gridSnapEnabled;
    snap.gridResolutionIndex       = ps.gridResolutionIndex;
    snap.midiNote                  = ps.midiNote;
    snap.midiChannel               = ps.midiChannel;
    snap.startPointSeconds         = ps.startPointSeconds;
    snap.endPointSeconds           = ps.endPointSeconds;
    return snap;
}

//==============================================================================
// Pushes the audio-side state of `ps` into `engine`:
//   • EQ band modes + coefficients
//   • pad gain
//   • normalize gain — recomputed from the loaded audio because PadSettings only
//     stores the target dB, not the resulting gain
// Call this whenever a pad's sound is (re)installed or a pad becomes the active
// one.  Kit/session loads restore PadSettings, but the audio engine holds its own
// copies; without this the engine keeps the previous pad's EQ/norm and a saved
// EQ/norm only becomes audible after the user toggles the button.
void MainComponent::applyAudioSettingsToEngine (PadAudioEngine& engine, const PadSettings& ps)
{
    engine.eqActive.store (ps.eqEnabled);
    engine.eqFilterModes[0] = ps.eq1Mode;
    engine.eqFilterModes[1] = ps.eq2Mode;
    engine.eqFilterModes[2] = ps.eq3Mode;
    engine.padGain.store (juce::jlimit (0.0f, 2.0f, ps.padGain));

    const double sr = engine.getSampleRate() > 0.0 ? engine.getSampleRate() : 44100.0;
    PadAudioEngine::EqCoeffDoubleBuffer::Coeffs newCoeffs[3];
    newCoeffs[0] = engine.computeEqCoeffs (ps.eq1Freq, ps.eq1Gain, ps.eq1Q, ps.eq1Mode, sr);
    newCoeffs[1] = engine.computeEqCoeffs (ps.eq2Freq, ps.eq2Gain, ps.eq2Q, ps.eq2Mode, sr);
    newCoeffs[2] = engine.computeEqCoeffs (ps.eq3Freq, ps.eq3Gain, ps.eq3Q, ps.eq3Mode, sr);
    engine.eqCoeffDB.writeFromUI (newCoeffs);

    // Only scan the audio when normalization is actually on — the peak scan walks
    // the whole start..end range and preloading can touch all 16 pads.
    engine.normGain.store (ps.normEnabled ? engine.computeNormGainFromAudio (ps.normTargetDb)
                                          : 1.0f);
}

//==============================================================================
// New UI functionality implementations
void MainComponent::applyUiTheme (UiTheme theme)
{
    uiTheme = theme;
    Theme::current = theme;

    // Capture every neutral (grey/white) label colour once, so switching back
    // to the dark theme restores the originals. Coloured labels are untouched.
    if (themedLabels.empty())
    {
        std::function<void (juce::Component&)> collect = [&] (juce::Component& c)
        {
            if (auto* label = dynamic_cast<juce::Label*> (&c))
            {
                const auto colour = label->findColour (juce::Label::textColourId);
                if (colour.getRed() == colour.getGreen() && colour.getGreen() == colour.getBlue())
                    themedLabels.push_back ({ label, colour });
            }
            for (auto* child : c.getChildren())
                collect (*child);
        };
        collect (*this);
    }

    sampleCard.refreshScrollbarColours();

    for (auto& entry : themedLabels)
        if (entry.first != nullptr)
            entry.first->setColour (juce::Label::textColourId,
                                    theme != UiTheme::Dark ? Theme::text() : entry.second);

    std::function<void (juce::Component&)> repaintTree = [&] (juce::Component& c)
    {
        c.repaint();
        for (auto* child : c.getChildren())
            repaintTree (*child);
    };
    repaintTree (*this);

    if (configManager != nullptr)
    {
        configManager->getPropertiesFile()->setValue ("uiTheme", themeName (theme));
        configManager->flush();
    }
}

void MainComponent::showSettingsMenu()
{
    // Buffer size submenu — shows current size and lets user pick from common values.
    // Smaller = lower latency but higher CPU load risk.
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    deviceManager.getAudioDeviceSetup(setup);
    const int currentBuf = setup.bufferSize;

    juce::PopupMenu bufferMenu;
    const int bufSizes[] = { 64, 96, 128, 256, 512 };
    // IDs 10–14 reserved for buffer sizes
    for (int i = 0; i < 5; ++i)
    {
        const int sz    = bufSizes[i];
        const double ms = (double)sz / (setup.sampleRate > 0 ? setup.sampleRate : 44100.0) * 1000.0;
        juce::String label = juce::String(sz) + " samples  (" + juce::String(ms, 1) + " ms)";
        if (sz == 64)  label += "  [very tight — may drop out]";
        if (sz == 96)  label += "  [low latency]";
        if (sz == 128) label += "  [recommended]";
        if (sz == currentBuf) label = "* " + label;  // mark active size
        bufferMenu.addItem(10 + i, label);
    }

    const bool fullscreenOn = fullscreenActive_;

    juce::PopupMenu displayMenu;
    displayMenu.addItem (30, "Re-fit to screen");
    displayMenu.addItem (31, "Windowed (show OS bar)");
    displayMenu.addSeparator();
    displayMenu.addItem (32, "Fullscreen (hide OS bar)", true, fullscreenOn);

    // Looper MIDI channel (1–16) + Knob-hub mode (Pad / Looper).
    // IDs 40–55 are channels 1–16; ID 56 toggles the Knob hub mode.
    juce::PopupMenu looperMidiMenu;
    for (int ch = 1; ch <= 16; ++ch)
    {
        juce::String label = "Channel " + juce::String (ch);
        if (ch == looperMidiChannel) label = "* " + label;
        looperMidiMenu.addItem (39 + ch, label);
    }
    looperMidiMenu.addSeparator();
    looperMidiMenu.addItem (56, "Knob Hub: Looper Mode", true, knobHubLooperMode);
    const bool afterOverdub = looperEngine.getAfterRecordMode (0)
                              == LooperEngine::AfterRecordMode::Overdub;
    looperMidiMenu.addItem (57, "After Loop Rec: Overdub", true, afterOverdub);

    juce::PopupMenu menu;
    menu.addItem(1, "Audio Settings");
    menu.addItem(2, "MIDI Settings");
    menu.addSeparator();
    menu.addSubMenu("Looper MIDI", looperMidiMenu);
    menu.addSeparator();
    menu.addSubMenu("Buffer Size", bufferMenu);
    menu.addSeparator();
    menu.addSubMenu("Display", displayMenu);

    menu.showMenuAsync(juce::PopupMenu::Options()
                       .withTargetComponent(&menuButton)
                       .withMinimumWidth(200),
                       [this](int result)
                       {
                           if (result == 1)
                           {
                               showAudioDeviceSettings();
                           }
                           else if (result == 2)
                           {
                               showMidiDeviceSettings();
                           }
                           else if (result == 30)
                           {
                               refitWindowToScreen();
                           }
                           else if (result == 31)
                           {
                               insetWindow();
                           }
                           else if (result == 32)
                           {
                               toggleFullscreen();
                           }
                           else if (result >= 40 && result <= 55)
                           {
                               looperMidiChannelChanged (result - 39);
                               sampleCard.showTrimToast (
                                   "Looper MIDI channel: " + juce::String (looperMidiChannel), false);
                           }
                           else if (result == 56)
                           {
                               looperKnobModeChanged (! knobHubLooperMode);
                               sampleCard.showTrimToast (
                                   knobHubLooperMode ? "Knob hub: Looper Mode"
                                                     : "Knob hub: Pad Mode", false);
                           }
                           else if (result == 57)
                           {
                               const bool next = looperEngine.getAfterRecordMode (0)
                                                 != LooperEngine::AfterRecordMode::Overdub;
                               const auto mode = next
                                   ? LooperEngine::AfterRecordMode::Overdub
                                   : LooperEngine::AfterRecordMode::Play;
                               for (int t = 0; t < looperEngine.getNumTracks(); ++t)
                                   looperEngine.setAfterRecordMode (t, mode);
                               if (configManager != nullptr)
                                   configManager->saveLooperAfterOverdub (next);
                               sampleCard.showTrimToast (
                                   next ? "After Loop Rec: Overdub"
                                        : "After Loop Rec: Play", false);
                           }
                           else if (result >= 10 && result <= 14)
                           {
                               const int newBufSizes[] = { 64, 96, 128, 256, 512 };
                               const int newSize = newBufSizes[result - 10];
                               juce::AudioDeviceManager::AudioDeviceSetup s;
                               deviceManager.getAudioDeviceSetup(s);
                               if (s.bufferSize != newSize)
                               {
                                   s.bufferSize = newSize;
                                   juce::String err = deviceManager.setAudioDeviceSetup(s, true);
                                   if (err.isEmpty())
                                   {
                                       saveAudioSettings();
                                       const double ms = (double)newSize / (s.sampleRate > 0 ? s.sampleRate : 44100.0) * 1000.0;
                                   }
                                   else
                                   {
                                   }
                               }
                           }
                       });
}

//==============================================================================
// Window / display re-fit — recovers the native title bar (CPU status + window
// buttons) and the OS top panel after an HDMI resolution change that the window
// manager did not propagate to the app's cached bounds.
void MainComponent::applyFullscreen (bool on)
{
#if JUCE_LINUX
    fullscreenActive_ = on;
    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
        jaibaSetX11Fullscreen (window->getPeer()->getNativeHandle(), on);
#else
    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
    {
        window->setFullScreen (on);
        fullscreenActive_ = window->isFullScreen();
    }
#endif

    // Show/hide the floating exit button immediately; resized() re-positions it.
    exitFullscreenButton.setVisible (fullscreenActive_);
    if (fullscreenActive_)
        exitFullscreenButton.toFront (false);
}

void MainComponent::refitWindowToScreen()
{
    if (fullscreenActive_)
        applyFullscreen (false);

    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
    {
        auto& displays = juce::Desktop::getInstance().getDisplays();
        auto* display = displays.getDisplayForRect (window->getScreenBounds());
        if (display == nullptr)
            display = displays.getPrimaryDisplay();

        if (display != nullptr)
        {
            const auto area = display->userArea;
            window->setBounds (area.getX(), area.getY(),
                               area.getWidth(), area.getHeight());
        }
    }
}

void MainComponent::insetWindow()
{
    if (fullscreenActive_)
        applyFullscreen (false);

    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
    {
        auto& displays = juce::Desktop::getInstance().getDisplays();
        auto* display = displays.getDisplayForRect (window->getScreenBounds());
        if (display == nullptr)
            display = displays.getPrimaryDisplay();

        if (display != nullptr)
        {
            const auto area = display->userArea;
            // Leave a margin so the OS top panel and the native title bar
            // (CPU status + window buttons) both stay visible.
            constexpr int margin = 24;
            const int w = juce::jmax (320, area.getWidth()  - margin * 2);
            const int h = juce::jmax (240, area.getHeight() - margin * 2);
            window->setBounds (area.getX() + margin, area.getY() + margin, w, h);
        }
    }
}

void MainComponent::toggleFullscreen()
{
    applyFullscreen (! fullscreenActive_);
}

void MainComponent::scanCurrentFolderForAudioFiles()
{
    if (isScanning.exchange(true))  // If already scanning, return
        return;
    
    backgroundThreads.addJob([this]() {
        juce::Array<juce::File> newFiles;
        
        if (currentFolder.exists())
        {
            juce::Array<juce::File> allFiles;
            currentFolder.findChildFiles(allFiles, juce::File::findFiles, false);
            
            // Filter for audio files
            for (auto& file : allFiles)
            {
                if (formatManager.findFormatForFileExtension(file.getFileExtension()) != nullptr)
                {
                    newFiles.add(file);
                }
            }
            
            newFiles.sort();
        }
        
        // Update UI on message thread
        juce::MessageManager::callAsync([this, newFiles]() {
            // Capture current file before lock so we can find it in the new list
            juce::File currentFile;
            {
                juce::ScopedLock lock(pad().sampleLock);
                if (!pad().samples.isEmpty())
                    currentFile = pad().samples[0]->file;
            }

            {
                juce::ScopedWriteLock lock(folderLock);
                folderAudioFiles = newFiles;
            }
            isScanning = false;

            // Set currentFileIndex to point at the currently loaded sample
            if (currentFile.existsAsFile())
            {
                for (int i = 0; i < folderAudioFiles.size(); ++i)
                {
                    if (folderAudioFiles[i] == currentFile)
                    {
                        currentFileIndex = i;
                        break;
                    }
                }
            }


            // Fire any pending lazy-navigation action (set by loadNextSample/loadPrevSample
            // when the folder hadn't been scanned yet).
            if (postScanAction)
            {
                auto action = std::move(postScanAction);
                postScanAction = nullptr;
                action();
            }
        });
    });
}

void MainComponent::navigateToFile(int index)
{
    if (folderAudioFiles.isEmpty() || index < 0 || index >= folderAudioFiles.size())
        return;

    // Fix 1 — Increment generation: any previously queued job that has not yet started
    // will see a mismatched generation and abort immediately without loading.
    const int myGeneration = navigationGeneration.fetch_add(1) + 1;

    // Record navigation start time for latency measurement
    navStartTimeMs = static_cast<juce::int64>(juce::Time::getMillisecondCounter());

    // Step 1 — Save current sample state to disk BEFORE anything changes.
    // Must be synchronous here so the card still holds the true values.
    saveOutgoingSampleState();

    // Stop transient detection timer so it restarts cleanly after the new load.
    transientDetectionTimer.stopTimer();

    currentFileIndex = index;
    auto file = folderAudioFiles[index];

    // Step 2 — Show loading indicator immediately (before background thread starts).
    sampleCard.showLoadingState();

    // Pitch is NOT touched during Next/Prev — it stays exactly as the user left it.

    // Steps 3-7 happen inside loadSampleFileAsync on the background thread.
    // addJob() returns immediately — the message thread is NOT blocked.
    backgroundThreads.addJob([this, file, myGeneration]() {
        // Fix 1 — Stale job check: if a newer navigation has been triggered since this
        // job was queued, discard it immediately without reading any audio data.
        if (myGeneration != navigationGeneration.load())
        {
            return;
        }
        loadSampleFileAsync(file, true, false, /*deferTransients=*/true,
                            TrimSettingsSnapshot{}, /*preserveManualPitch=*/true);
    });
}

void MainComponent::loadSampleFileAsync(const juce::File& file, bool autoPlay, bool resetZoom, bool deferTransients, TrimSettingsSnapshot trimSnapshot, bool preserveManualPitch)
{
    // Auto-clear the slice state when a different sample is loaded.
    if (sliceSourcePad >= 0 && file != sliceSourceFile)
    {
        sliceSourcePad  = -1;
        sliceCount      = 0;
        sliceSourceFile = juce::File{};
    }
    autoClearScaleStateForFile (file);

    // ── Background thread: read audio data ────────────────────────────────────────
    const juce::int64 tBgStart = (juce::int64)juce::Time::getMillisecondCounter();

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));

    if (reader == nullptr)
    {
        return;
    }


    auto* sample = new MappedSample();
    sample->file   = file;
    sample->name   = file.getFileName();
    // A pad whose MIDI note is cleared (card shows "-- off") still needs a valid
    // trigger note so it stays tappable on screen: fall back to 60 like the other
    // load paths instead of storing an invalid -1.
    const int currentNote = juce::jlimit (0, 127, sampleCard.getMidiNote() >= 0 ? sampleCard.getMidiNote() : 60);
    sample->rootNote = currentNote;
    sample->lowNote  = currentNote;
    sample->highNote = currentNote;
    sample->sampleRate      = reader->sampleRate;
    sample->numChannels     = reader->numChannels;
    sample->lengthInSamples = reader->lengthInSamples;
    sample->attack  = 0.01;
    sample->release = 0.1;

    auto buffer = std::make_shared<juce::AudioBuffer<float>>(
        (int)reader->numChannels, (int)reader->lengthInSamples);

    if (!reader->read(buffer.get(), 0, (int)reader->lengthInSamples, 0, true, true))
    {
        delete sample;
        return;
    }
    sample->audioData = std::move(buffer);


    // ── Pre-compute waveform peaks on background thread ───────────────────────────
    // This eliminates all disk I/O from WaveformComponent::paint() — the bottleneck
    // that was causing the 7-second message-thread freeze on every sample load.
    const juce::int64 tPeakStart = (juce::int64)juce::Time::getMillisecondCounter();
    const int    peakNumCh  = (int)reader->numChannels;
    const juce::int64 peakNSamples = reader->lengthInSamples;
    const double peakSR     = reader->sampleRate;

    auto peaks = std::make_unique<WaveformPeakBin[]>(kWaveformPeakBins);
    {
        const float* left  = sample->audioData->getReadPointer(0);
        const float* right = (peakNumCh > 1) ? sample->audioData->getReadPointer(1) : left;
        for (int bin = 0; bin < kWaveformPeakBins; ++bin)
        {
            const juce::int64 sStart = (juce::int64)((double)bin       / kWaveformPeakBins * peakNSamples);
            const juce::int64 sEnd   = (juce::int64)((double)(bin + 1) / kWaveformPeakBins * peakNSamples);
            const juce::int64 safeEnd = juce::jmin(sEnd, peakNSamples);

            WaveformPeakBin& pb = peaks[bin];
            pb.minL = pb.minR = 1.0f;
            pb.maxL = pb.maxR = -1.0f;

            for (juce::int64 s = sStart; s < safeEnd; ++s)
            {
                pb.minL = juce::jmin(pb.minL, left[s]);
                pb.maxL = juce::jmax(pb.maxL, left[s]);
                pb.minR = juce::jmin(pb.minR, right[s]);
                pb.maxR = juce::jmax(pb.maxR, right[s]);
            }
        }
    }

    // ── Message thread: stop audio, restore state, rebuild sampler ────────────────
    juce::MessageManager::callAsync([this, sample, file, autoPlay, resetZoom, deferTransients,
                                      preserveManualPitch,
                                      peaks = std::move(peaks), peakNumCh, peakNSamples, peakSR,
                                      tBgStart, trimSnapshot]() mutable {

        const juce::int64 tMsgStart = (juce::int64)juce::Time::getMillisecondCounter();

        // Cancel any in-flight preload for this pad so it can't overwrite this load.
        ++padPreloadToken[padManager.selectedPadIndex];
        if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex >= 0)
            ++globalPreloadToken[selectedGlobalPadIndex];

        // Capture this BEFORE setWaveform() resets the tune/centre/manual flags.
        // A manually pitched (untuned) pad keeps its pitch across Prev/Next
        // browsing.  Tuned pads, scale-generated pads and an explicit load (+)
        // start the new sample from its natural pitch instead.
        const bool keepManualPitch = ! trimSnapshot.valid
                                  && preserveManualPitch
                                  && sampleCard.isPitchManual()
                                  && ! sampleCard.isTuneApplied()
                                  && sampleCard.getBasePitchOffset() == 0;

        // ── Step 2: Stop all audio completely ─────────────────────────────────────
        pad().muteOutput.store(true);   // audio thread bails immediately

        // Stop any one-shot tail poll (new sample cancels the old tail)
        if (isOneShotTailPlaying)
        {
            isOneShotTailPlaying = false;
            oneShotTailTimer.stopTimer();
            sampleCard.setOneShotTailActive(false);
        }

        // Clear freeze/loop/oneshot flags so stopNote() fires correctly
        pad().clearActiveSoundFlags();
        // Force-stop every voice: releases currentlyPlayingSound ref-count directly
        pad().forceStopAllVoices();
        pad().clearSoundsAndVoices();
        pad().allNotesOff(0, false);

        // ── Step 4: Install new sample ────────────────────────────────────────────
        {
            juce::ScopedLock lock(pad().sampleLock);
            pad().samples.clear();
            pad().selectedSampleIndex = 0;
            pad().samples.add(sample);
        }

        // Cache peaks in engine immediately — needed for instant pad-switch display and
        // for the SampleCard delivery below (must happen before std::move of peaks).
        pad().storePeakCache(peaks.get(), kWaveformPeakBins, peakNumCh, peakNSamples, peakSR);

        // ── Guard: when a global pad is selected, skip all SampleCard UI updates ────
        // Audio is correctly installed in the kit-pad engine above.
        // Updating the SampleCard here would overwrite the global pad's display.
        if (padSelectionSource == PadSelectionSource::Global)
        {
            const auto& ps = padManager.padSettings[padManager.selectedPadIndex];
            sample->rootNote  = trimSnapshot.valid ? trimSnapshot.midiNote
                                                   : (ps.midiNote >= 0 ? ps.midiNote : 60);
            sample->lowNote   = sample->rootNote;
            sample->highNote  = sample->rootNote;
            sample->pitchOffset = trimSnapshot.valid
                ? (trimSnapshot.pitchCents + trimSnapshot.basePitchOffset * 100)
                : ps.pitchCents;
            sample->startPointSeconds = trimSnapshot.valid ? trimSnapshot.startPointSeconds
                                                           : ps.startPointSeconds;
            sample->endPointSeconds   = trimSnapshot.valid ? trimSnapshot.endPointSeconds
                                                           : ps.endPointSeconds;
            pad().loopEnabled.store (trimSnapshot.valid ? trimSnapshot.loopEnabled : ps.loopEnabled);
            pad().volumeGain.store  (trimSnapshot.valid ? trimSnapshot.volumeLevel  : ps.volumeLevel);
            updateSamplerSounds();
            pad().muteOutput.store(false);
            return;
        }

        // ── Step 3: Reset card to neutral state ───────────────────────────────────
        sampleCard.resetStartPoint();
        sampleCard.resetEndPoint();
        sampleCard.setLoopEnabled(false);
        sampleCard.resetFreeze();
        sampleCard.resetBounce();

        sampleCard.setSampleName(file.getFileName());
        sampleCard.setEmptyState(false);  // Clear "No sample loaded" overlay now that audio is ready

        // Deliver pre-computed peaks BEFORE setWaveform() so the very first repaint
        // uses the peak data — zero disk I/O in paint() from this point forward.
        sampleCard.setWaveformPeaks(std::move(peaks), peakNumCh, peakNSamples, peakSR);

        // Pass sample metadata already read on the background thread — this avoids
        // a second createReaderFor() call on the message thread (was the 7s freeze for MP3).
        // During navigation (deferTransients=true) skip the blocking detectTransients()
        // call — the deferred timer will run it 800ms after navigation stops.
        sampleCard.setWaveform(file, /*skipTransients=*/deferTransients,
                               /*knownTotalSamples=*/peakNSamples,
                               /*knownSampleRate=*/peakSR);
        sampleCard.setDuration(sample->lengthInSamples / sample->sampleRate);

        // ── Steps 5-7: Restore per-sample state ──────────────────────────────────
        // Start/end always reset to 0 / full-length (trim changes sample length).
        // For trim loads, all other settings come from the TrimSettingsSnapshot.
        // For normal loads, settings come from ConfigurationManager (per-sample key).
        double effectiveStart = 0.0;
        double effectiveEnd   = -1.0;   // -1 = full sample length
        // Seed from the pad's persisted volume so new samples inherit the pad level.
        // ConfigManager per-sample state and trim/kit snapshots will override this below.
        float  effectiveVol   = padManager.getSettings(padManager.selectedPadIndex).volumeLevel;
        bool   effectiveLoop  = false;


        // Helper lambda — applies ADSR/EQ/Norm state from fields (avoids code duplication)
        auto applyAdsrState = [&](bool adsrEn, float atk, float dcy, float sus, float rel)
        {
            sampleCard.setAdsrParams(adsrEn, atk, dcy, sus, rel, /*notifyListeners=*/false);
        };

        auto applyEqState = [&](bool eqEn,
                                float f1, float g1, float q1, int m1,
                                float f2, float g2, float q2, int m2,
                                float f3, float g3, float q3, int m3)
        {
            sampleCard.setEqParams(eqEn, f1,g1,q1, f2,g2,q2, f3,g3,q3, /*notifyListeners=*/false);
            pad().eqFilterModes[0] = m1; pad().eqFilterModes[1] = m2; pad().eqFilterModes[2] = m3;
            sampleCard.setEqFilterModes(m1, m2, m3, /*notify=*/false);
            pad().eqActive.store(eqEn);
            const double sr = pad().getSampleRate() > 0.0 ? pad().getSampleRate() : 44100.0;
            PadAudioEngine::EqCoeffDoubleBuffer::Coeffs newCoeffs[3];
            newCoeffs[0] = pad().computeEqCoeffs(f1, g1, q1, m1, sr);
            newCoeffs[1] = pad().computeEqCoeffs(f2, g2, q2, m2, sr);
            newCoeffs[2] = pad().computeEqCoeffs(f3, g3, q3, m3, sr);
            pad().eqCoeffDB.writeFromUI(newCoeffs);
            pad().resetEqState();  // safe: muteOutput=true here
        };

        auto applyNormState = [&](bool normEn, float targetDb)
        {
            sampleCard.setNormParams(normEn, targetDb, /*notifyListeners=*/false);
            if (normEn)
            {
                const float gain   = pad().computeNormGainFromAudio(targetDb);
                pad().normGain.store(gain);
                const float gainDb = (gain > 0.0f) ? 20.0f * std::log10(gain) : 0.0f;
                sampleCard.setNormGainDisplay(gainDb);
            }
            else
            {
                pad().normGain.store(1.0f);
            }
        };

        auto applyPadGain = [&](float gain)
        {
            sampleCard.setEqGain(gain, /*notify=*/false);
            pad().padGain.store(juce::jlimit(0.0f, 2.0f, gain));
        };

        auto applyFxState = [&]()
        {
            const auto& ps = padManager.padSettings[padManager.selectedPadIndex];
            sampleCard.setFxParams(ps.fxDelayEnabled, ps.fxDelayTimeSec, ps.fxDelayFeedback, ps.fxDelayMix,
                                   ps.fxReverbEnabled, ps.fxReverbSize, ps.fxReverbDamping, ps.fxReverbMix);
            auto& eng = pad();
            eng.fxDelayEnabled.store  (ps.fxDelayEnabled);
            eng.fxDelayTimeSec.store  (ps.fxDelayTimeSec);
            eng.fxDelayFeedback.store (ps.fxDelayFeedback);
            eng.fxDelayMix.store      (ps.fxDelayMix);
            eng.fxReverbEnabled.store (ps.fxReverbEnabled);
            eng.fxReverbSize.store    (ps.fxReverbSize);
            eng.fxReverbDamping.store (ps.fxReverbDamping);
            eng.fxReverbMix.store     (ps.fxReverbMix);
            eng.pan.store             (ps.pan);
            sampleCard.setPan (ps.pan, /*notify=*/false);
            sampleCard.setKeysEnabled (ps.keysEnabled, /*notify=*/false);
            if (!pad().samples.isEmpty())
                sampleCard.setKeyboardCenterNote (pad().samples[0]->rootNote);
        };

        if (trimSnapshot.valid)
        {
            // ── TRIM LOAD / KIT LOAD: restore all settings from snapshot ──────────
            // Start/end: kit loads restore saved values; trim loads leave at defaults
            // (0.0 / -1.0) because the trimmed file's content IS the old start..end region.
            effectiveStart = trimSnapshot.startPointSeconds;
            effectiveEnd   = trimSnapshot.endPointSeconds;

            effectiveVol  = trimSnapshot.volumeLevel;
            effectiveLoop = trimSnapshot.loopEnabled;

            // MIDI routing — silent (no listener, no updateSamplerSounds rebuild)
            sampleCard.setMidiNote   (trimSnapshot.midiNote,    /*notify=*/false);
            sampleCard.setMidiChannel(trimSnapshot.midiChannel, /*notify=*/false);

            // Pitch
            sampleCard.setPitchOffset(trimSnapshot.pitchCents);
            sampleCard.setBasePitchOffset(trimSnapshot.basePitchOffset);
            sampleCard.setCenterPitchOffset(trimSnapshot.centerPitchCents);
            sampleCard.setTuneAppliedState(trimSnapshot.tuneApplied);
            sampleCard.setPitchManualState(trimSnapshot.pitchManual);
            sampleCard.setDetectedNoteName(trimSnapshot.detectedNoteName, trimSnapshot.detectedFreqHz);
            sampleCard.setBaseTuningHz(trimSnapshot.baseTuningHz);
            sampleCard.setPitchStepCents(trimSnapshot.pitchStepCents);

            // Playback modes (quiet setters — no listener fired)
            sampleCard.setOneShotEnabled(trimSnapshot.oneShotEnabled);
            sampleCard.setReverseEnabled(trimSnapshot.reverseEnabled);
            sampleCard.setBounceEnabled(trimSnapshot.bounceEnabled);

            // Transient
            sampleCard.setTransientDetectionEnabled(trimSnapshot.transientDetectionEnabled);
            sampleCard.setTransientThreshold((double)trimSnapshot.transientThreshold);

            // Grid
            sampleCard.setGridSnapEnabled(trimSnapshot.gridSnapEnabled);
            sampleCard.setGridResolutionIndex(trimSnapshot.gridResolutionIndex);

            // ADSR
            applyAdsrState(trimSnapshot.adsrEnabled, trimSnapshot.adsrAttackMs,
                           trimSnapshot.adsrDecayMs, trimSnapshot.adsrSustain, trimSnapshot.adsrReleaseMs);

            // EQ
            applyEqState(trimSnapshot.eqEnabled,
                         trimSnapshot.eq1Freq, trimSnapshot.eq1Gain, trimSnapshot.eq1Q, trimSnapshot.eq1Mode,
                         trimSnapshot.eq2Freq, trimSnapshot.eq2Gain, trimSnapshot.eq2Q, trimSnapshot.eq2Mode,
                         trimSnapshot.eq3Freq, trimSnapshot.eq3Gain, trimSnapshot.eq3Q, trimSnapshot.eq3Mode);

            // Normalize (recomputed on trimmed audio — peak may differ from original)
            applyNormState(trimSnapshot.normEnabled, trimSnapshot.normTargetDb);

            // Pad gain
            applyPadGain(trimSnapshot.padGain);

            // Metronome level for this pad (Rec tab).  The atomic is what the audio
            // thread reads for the beep, so a kit/bank load must refresh it too.
            sampleCard.setMetronomeVolume(trimSnapshot.metronomeVolume);
            metronomeVolume.store (juce::jlimit (0.0f, 1.0f, trimSnapshot.metronomeVolume),
                                   std::memory_order_relaxed);

        }
        else if (configManager != nullptr)
        {
            if (! keepManualPitch)
                sampleCard.setPitchOffset(0);
            sampleCard.setCenterPitchOffset(0);
            sampleCard.setTuneAppliedState(false);
            sampleCard.setPitchManualState(keepManualPitch);

            // ── NORMAL LOAD: restore from per-sample config key ───────────────────
            auto state = configManager->getSampleState(file);
            if (state.exists)
            {
                effectiveStart = state.startPoint;
                effectiveEnd   = state.endPoint;
                // Volume is intentionally NOT restored from per-sample state.
                // Volume is a pad-level setting: it stays at whatever the pad knob
                // is set to, regardless of which sample file is loaded.
                effectiveLoop  = state.loopEnabled;
                sampleCard.setTransientThreshold(state.transientThreshold);
                sampleCard.setDetectedNoteName(state.detectedNoteName, state.detectedFreqHz);
                sampleCard.setBasePitchOffset(state.basePitchOffset);
                sampleCard.setTuneAppliedState(state.basePitchOffset != 0
                                               || state.detectedNoteName.isNotEmpty());
                applyAdsrState(state.adsrEnabled, state.adsrAttackMs, state.adsrDecayMs,
                               state.adsrSustain, state.adsrReleaseMs);
                applyEqState(state.eqEnabled,
                             state.eq1Freq, state.eq1Gain, state.eq1Q, state.eq1Mode,
                             state.eq2Freq, state.eq2Gain, state.eq2Q, state.eq2Mode,
                             state.eq3Freq, state.eq3Gain, state.eq3Q, state.eq3Mode);
                applyNormState(state.normEnabled, state.normTargetDb);
                applyPadGain(1.0f);  // ConfigurationManager SampleState has no padGain — default to unity
            }
            else
            {
                // New file — reset all to defaults
                sampleCard.setTransientThreshold(4.0);
                sampleCard.setDetectedNoteName("", 0.0);
                sampleCard.setBasePitchOffset(0);
                applyEqState(false, 100.0f,0.0f,1.0f,2, 500.0f,0.0f,1.0f,2, 8000.0f,0.0f,1.0f,2);
                applyNormState(false, -6.0f);
                applyPadGain(1.0f);
            }
        }

        // Per-pad FX (delay/reverb) is a pad-level setting: restore it from the
        // pad's own settings regardless of which sample-load path ran above.
        applyFxState();

        // MIDI routing: resolve rootNote AFTER all restore blocks so kit-loaded
        // and trim-preserved MIDI notes are correctly reflected.  Fall back to a
        // valid note when the pad has no MIDI assignment (card shows "-- off"),
        // otherwise the pad would be untriggerable on screen.
        sample->rootNote = juce::jlimit (0, 127, sampleCard.getMidiNote() >= 0 ? sampleCard.getMidiNote() : 60);
        sample->lowNote  = sample->rootNote;
        sample->highNote = sample->rootNote;

        // Pitch: total = global user offset + per-sample base (from Tune).
        // For trim loads, both were restored from the snapshot above.
        sample->pitchOffset = sampleCard.getPitchOffset() + sampleCard.getBasePitchOffset() * 100;

        sample->startPointSeconds = effectiveStart;
        sample->endPointSeconds   = effectiveEnd;

        // Apply start marker (always 0 for trim loads)
        if (effectiveStart > 0.0)
            sampleCard.setStartPoint(effectiveStart);
        // else already reset above

        // Apply end marker (always full for trim loads)
        if (effectiveEnd > 0.0)
            sampleCard.setEndPoint(effectiveEnd);
        // else already reset above (full length)

        // Apply volume
        pad().volumeGain.store(effectiveVol);
        sampleCard.setVolume(effectiveVol);

        // Apply loop
        pad().loopEnabled.store(effectiveLoop);
        sampleCard.setLoopEnabled(effectiveLoop);

        // Freeze is ALWAYS off — never persisted, reset already done above

        // ── Build sampler sounds with fully resolved state ─────────────────────────
        updateSamplerSounds();

        // Propagate current one-shot state to the freshly built sound(s).
        {
            const bool oneShot = sampleCard.isOneShotEnabled();
            for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
                if (auto* s = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
                    s->oneShotEnabled.store(oneShot);
        }

        // Propagate current reverse state to the freshly built sound(s).
        {
            const bool rev = sampleCard.isReverseEnabled();
            for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
                if (auto* s = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
                    s->reverseEnabled.store(rev);
        }

        // ── STEP 7: Pre-warm CPU cache for sample start position ────────────────
        // Touch the first and last 2048 frames of each loaded buffer while muteOutput=true.
        // This brings the audio data into L2/L3 cache so the first noteOn has minimal
        // cache-miss latency — the difference between "tight" and "sluggish" drum feel.
        {
            juce::ScopedLock lock(pad().sampleLock);
            for (auto* s : pad().samples)
            {
                if (s->audioData != nullptr && s->audioData->getNumSamples() > 0)
                {
                    const int numCh      = s->audioData->getNumChannels();
                    const int numFrames  = s->audioData->getNumSamples();
                    const int warmFrames = juce::jmin(2048, numFrames);
                    volatile float sink  = 0.0f;  // volatile prevents the compiler from optimising away reads

                    // Touch start region (most likely play position)
                    for (int ch = 0; ch < numCh; ++ch)
                    {
                        const float* p = s->audioData->getReadPointer(ch);
                        for (int i = 0; i < warmFrames; i += 16)  // stride 16 = one cache line (64 bytes / 4)
                            sink += p[i];
                    }
                    // Touch end region (used by reverse + bounce modes)
                    for (int ch = 0; ch < numCh; ++ch)
                    {
                        const float* p = s->audioData->getReadPointer(ch);
                        for (int i = numFrames - warmFrames; i < numFrames; i += 16)
                            sink += p[i];
                    }
                    (void)sink;  // suppress "unused variable" warning
                }
            }
        }

        pad().muteOutput.store(false);

        // ── Timing: print ms from button press to audio ready ─────────────────────
        if (deferTransients && navStartTimeMs > 0)
        {
            const juce::int64 elapsed =
                static_cast<juce::int64>(juce::Time::getMillisecondCounter()) - navStartTimeMs;
        }

        sampleCard.setMidiNote(sample->rootNote);
        // Do NOT call setPitchOffset here — pitch display was not changed during load

        // Zoom: reset for new sample (+button), restore saved zoom for Prev/Next/startup
        if (resetZoom)
        {
            // + button load: setWaveform() already reset zoom to 1.0 — just save
            if (configManager != nullptr)
            {
                configManager->saveZoomLevel(1.0f);
                configManager->saveZoomScrollPosition(0.0f);
            }
        }
        else
        {
            // Navigation or startup: restore previously saved zoom and scroll
            const float savedZoom   = configManager != nullptr ? configManager->getZoomLevel() : 1.0f;
            const float savedScroll = configManager != nullptr ? configManager->getZoomScrollPosition() : 0.0f;
            globalZoomLevel = (double) savedZoom;
            if (savedZoom > 1.001f)
            {
                sampleCard.restoreZoomAndScroll((double)savedZoom, savedScroll);
            }
        }

        if (deferTransients)
        {
            // Detect transients after navigation stops (800ms debounce).
            transientDetectionTimer.startTimer(800);
        }
        // No disk save — kit must be saved explicitly by the user.
        captureSampleCardToPadSettings(padManager.selectedPadIndex);

        // Mark the bank's kit dirty only for user-initiated loads (autoPlay=true).
        // Kit/session restores (autoPlay=false) and pad-switch loads must not mark dirty.
        if (autoPlay)
            markKitDirty();

        // Part 2H — update the pad grid name for the currently selected pad.
        padManager.padSettings[padManager.selectedPadIndex].sampleFilePath =
            file.getFullPathName();
        padGrid.setPadSampleName(padManager.selectedPadIndex, file.getFileName());

        // If this load is the borrowed pad during a track edit, push the new
        // sample into the track immediately so the playing sequence updates.
        if (trackEditIndex >= 0 && padManager.selectedPadIndex == trackEditIndex)
            refreshTrackEditSound ();

        // Optional preview note
        if (autoPlay)
        {
            juce::MessageManager::callAsync([this, sample]() {
                pad().getSynthesiser().noteOn(1, sample->rootNote, 0.8f);
                juce::Timer::callAfterDelay(800, [this, sample]() {
                    pad().getSynthesiser().noteOff(1, sample->rootNote, 0.0f, true);
                });
            });
        }
    });
}

// Convenience overload — forwards to the full form with an all-defaults snapshot.
// Defined out-of-line so TrimSettingsSnapshot's default member initializers are
// usable (the class is complete here, unlike at the in-class declaration).
void MainComponent::loadSampleFileAsync(const juce::File& file, bool autoPlay,
                                        bool resetZoom, bool deferTransients)
{
    loadSampleFileAsync(file, autoPlay, resetZoom, deferTransients, TrimSettingsSnapshot{}, false);
}

void MainComponent::loadNextSample()
{
    if (folderAudioFiles.isEmpty())
    {
        // Folder not scanned yet — trigger lazy scan and navigate when done
        if (currentFolder.exists() && !isScanning)
        {
            postScanAction = [this]() { loadNextSample(); };
            scanCurrentFolderForAudioFiles();
        }
        return;
    }

    // Fix 2 — Debounce: update the index immediately (so rapid presses accumulate
    // correctly), but only start the actual file load after 50ms of no new presses.
    if (currentFileIndex < 0)
        currentFileIndex = 0;
    else
        currentFileIndex = (currentFileIndex + 1) % folderAudioFiles.size();

    if (navDebounceTimer.isTimerRunning())
    {
    }
    navDebounceTimer.startTimer(50);  // restart; fires once presses stop
}

void MainComponent::loadPrevSample()
{
    if (folderAudioFiles.isEmpty())
    {
        // Folder not scanned yet — trigger lazy scan and navigate when done
        if (currentFolder.exists() && !isScanning)
        {
            postScanAction = [this]() { loadPrevSample(); };
            scanCurrentFolderForAudioFiles();
        }
        return;
    }

    // Fix 2 — Debounce: update the index immediately (so rapid presses accumulate
    // correctly), but only start the actual file load after 50ms of no new presses.
    if (currentFileIndex < 0)
        currentFileIndex = folderAudioFiles.size() - 1;
    else
        currentFileIndex = (currentFileIndex - 1 + folderAudioFiles.size()) % folderAudioFiles.size();

    if (navDebounceTimer.isTimerRunning())
    {
    }
    navDebounceTimer.startTimer(50);  // restart; fires once presses stop
}

void MainComponent::fireDebounceNavigation()
{
    // Called by NavDebounceTimer 50ms after the last Prev/Next press.
    // currentFileIndex has already been updated to the final target by loadNext/PrevSample().
    if (!folderAudioFiles.isEmpty() && currentFileIndex >= 0 && currentFileIndex < folderAudioFiles.size())
        navigateToFile(currentFileIndex);
}

//==============================================================================
// SampleCard::Listener implementation
void MainComponent::midiNoteChanged(int newNote)
{
    const double t0 = juce::Time::getMillisecondCounterHiRes();

    if (newNote >= 0)
    {
        // Valid note — update sample mapping and rebuild sounds.
        if (pad().selectedSampleIndex >= 0 && pad().selectedSampleIndex < (int)pad().samples.size())
        {
            auto* sample = pad().samples[pad().selectedSampleIndex];
            sample->rootNote = newNote;
            sample->lowNote  = newNote;
            sample->highNote = newNote;
            // LoopingSamplerSound stores the trigger noteRange — must rebuild to change it.
            updateSamplerSounds();
        }
    }
    else
    {
        // Disabled (-1) — clear sounds so no MIDI note triggers this pad.
        pad().muteOutput.store(true);
        pad().clearActiveSoundFlags();
        pad().forceStopAllVoices();
        pad().clearSoundsAndVoices();
        pad().muteOutput.store(false);
    }

    // Keep in-memory pad settings in sync — no disk write.
    padManager.padSettings[padManager.selectedPadIndex].midiNote    = newNote;
    padManager.padSettings[padManager.selectedPadIndex].midiChannel = sampleCard.getMidiChannel();

    // Sync per-pad MIDI note atomic for MNFreeze intercept.
    padMnFreeze[padManager.selectedPadIndex].note.store(newNote, std::memory_order_relaxed);

    markKitDirty();
}

void MainComponent::midiChannelChanged(int newChannel)
{

    // The actual filtering happens in handleIncomingMidiMessage
    // No need to update samples, but we might want to stop currently playing notes
    // when changing channels to avoid stuck notes
    if (newChannel != sampleCard.getMidiChannel())
    {
        // Stop all notes when changing channels to avoid confusion
        pad().getSynthesiser().allNotesOff(1, false);
    }

    // Keep in-memory pad settings in sync — no disk write.
    padManager.padSettings[padManager.selectedPadIndex].midiNote    = sampleCard.getMidiNote();
    padManager.padSettings[padManager.selectedPadIndex].midiChannel = newChannel;

    // Sync per-pad channel atomic for MNFreeze intercept.
    padMnFreeze[padManager.selectedPadIndex].ch.store(newChannel, std::memory_order_relaxed);

    markKitDirty();
}

void MainComponent::learningModeChanged(bool isLearning)
{
    isLearningMode = isLearning;
}

void MainComponent::pitchOffsetChanged(int userPitchOffsetCents)
{
    const juce::int64 t0 = juce::Time::getMillisecondCounter();

    // userPitchOffsetCents: user relative offset in CENTS (not semitones).
    // basePitchOffset: whole semitones from Tune auto-correction → multiply ×100 to get cents.
    const int totalCents = userPitchOffsetCents + sampleCard.getBasePitchOffset() * 100;

    // Update the in-memory sample struct with the TOTAL offset
    {
        juce::ScopedLock lock(pad().sampleLock);
        if (pad().selectedSampleIndex >= 0 && pad().selectedSampleIndex < pad().samples.size())
            pad().samples[pad().selectedSampleIndex]->pitchOffset = totalCents;
    }

    // Push TOTAL (in cents) to all live sounds atomically — no rebuild, no note cutoff.
    // Audio thread reads pitchOffsetAtomic once per block; 10ms IIR ramp smoothes the transition.
    for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
            sound->pitchOffsetAtomic.store(totalCents);

    // Keep in-memory pad settings in sync — no disk write.
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();

    juce::ignoreUnused(t0);
}

void MainComponent::volumeChanged(float volume)
{
    pad().volumeGain.store(volume);
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::startPointChanged(double startPointSeconds)
{
    const juce::int64 t0 = juce::Time::getMillisecondCounter();

    double sampleRate = 0.0;
    {
        juce::ScopedLock lock(pad().sampleLock);
        if (!pad().samples.isEmpty())
        {
            pad().samples[0]->startPointSeconds = startPointSeconds;
            sampleRate = pad().samples[0]->sampleRate;
        }
    }

    // Push new start position to all live sounds atomically — no rebuild, no note cutoff.
    if (sampleRate > 0.0)
    {
        const juce::int64 newStart = (juce::int64)(startPointSeconds * sampleRate);
        for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        {
            if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
            {
                // Keep start below end — clamp to endSampleAtomic - 1
                const juce::int64 curEnd = sound->endSampleAtomic.load();
                sound->startSampleAtomic.store(juce::jmin(newStart, curEnd - 1));
            }
        }
    }

    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();

    const juce::int64 elapsed = juce::Time::getMillisecondCounter() - t0;
}

void MainComponent::endPointChanged(double endPointSeconds)
{
    const juce::int64 t0 = juce::Time::getMillisecondCounter();

    double sampleRate     = 0.0;
    juce::int64 bufLen    = 0;
    {
        juce::ScopedLock lock(pad().sampleLock);
        if (!pad().samples.isEmpty())
        {
            pad().samples[0]->endPointSeconds = endPointSeconds;
            sampleRate = pad().samples[0]->sampleRate;
            if (pad().samples[0]->audioData != nullptr)
                bufLen = pad().samples[0]->audioData->getNumSamples();
        }
    }

    // Push new end position to all live sounds atomically — no rebuild, no note cutoff.
    if (sampleRate > 0.0 && bufLen > 0)
    {
        juce::int64 newEnd = (endPointSeconds > 0.0)
                                 ? (juce::int64)(endPointSeconds * sampleRate)
                                 : bufLen;
        newEnd = juce::jmin(newEnd, bufLen);

        for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        {
            if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
            {
                // Keep end above start — clamp to startSampleAtomic + 1
                const juce::int64 curStart = sound->startSampleAtomic.load();
                sound->endSampleAtomic.store(juce::jmax(newEnd, curStart + 1));
            }
        }
    }

    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();

    const juce::int64 elapsed = juce::Time::getMillisecondCounter() - t0;
}

void MainComponent::loopEnabledChanged(bool isLooping)
{
    pad().loopEnabled.store(isLooping);

    // Update the flag on all currently loaded sounds — no rebuild needed
    for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
            sound->loopEnabled.store(isLooping);

    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::gridSnapChanged(bool isEnabled)
{
    if (configManager != nullptr)
        configManager->saveGridSnapEnabled(isEnabled);
    markKitDirty();
}

void MainComponent::gridResolutionChanged(int index)
{
    if (configManager != nullptr)
    {
        configManager->saveGridResolutionIndex(index);
        // FIX 2: also save as milliseconds under key 'gridResolution'
        const double ms = sampleCard.getGridInterval() * 1000.0;
        configManager->saveGridResolutionMs(ms);
    }
    markKitDirty();
}

void MainComponent::detectedNoteChanged(const juce::String& noteName, double freqHz)
{
    // Deliberately NOT dirty-marking: this fires automatically from transient
    // detection, not from a user edit.
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
}

void MainComponent::transientDetectionEnabledChanged(bool enabled)
{
    if (configManager != nullptr)
        configManager->saveTransientDetectionEnabled(enabled);
    markKitDirty();
}

void MainComponent::pitchStepCentsChanged(int cents)
{
    if (configManager != nullptr)
        configManager->savePitchStepCents(cents);
    markKitDirty();
}

void MainComponent::adsrParamsChanged(bool enabled, float attackMs, float decayMs, float sustain, float releaseMs)
{
    auto t0 = juce::Time::getMillisecondCounterHiRes();
    // Propagate to all live sounds atomically — takes effect within one audio block.
    for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
        {
            sound->customAdsrEnabled.store(enabled);
            sound->customAdsrAttackMs.store(attackMs);
            sound->customAdsrDecayMs.store(decayMs);
            sound->customAdsrSustain.store(sustain);
            sound->customAdsrReleaseMs.store(releaseMs);
        }
    double elapsed = juce::Time::getMillisecondCounterHiRes() - t0;
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::activeTabChanged(int tabIndex)
{
    monitorUseLooperInput.store (tabIndex == 5, std::memory_order_relaxed);

    if (configManager != nullptr)
        configManager->saveActiveTab(tabIndex);
}

// computeEqCoeffs, processFftOnWorkerThread, getSpectrumSnapshot moved to PadAudioEngine.h.

void MainComponent::eqParamsChanged(bool enabled,
                                     float f1, float g1, float q1,
                                     float f2, float g2, float q2,
                                     float f3, float g3, float q3)
{
    const juce::int64 t0 = juce::Time::getMillisecondCounter();

    pad().eqActive.store(enabled);

    // OPT 2: Compute all 3 bands on the UI thread, write to double buffer in one shot.
    const double sr = pad().getSampleRate() > 0.0 ? pad().getSampleRate() : 44100.0;
    PadAudioEngine::EqCoeffDoubleBuffer::Coeffs newCoeffs[3];
    newCoeffs[0] = pad().computeEqCoeffs(f1, g1, q1, pad().eqFilterModes[0], sr);
    newCoeffs[1] = pad().computeEqCoeffs(f2, g2, q2, pad().eqFilterModes[1], sr);
    newCoeffs[2] = pad().computeEqCoeffs(f3, g3, q3, pad().eqFilterModes[2], sr);

    const juce::int64 tCoeffs = juce::Time::getMillisecondCounter();
    pad().eqCoeffDB.writeFromUI(newCoeffs);
    const juce::int64 tWrite = juce::Time::getMillisecondCounter();

    // FIX 7: resetEqState() is ONLY safe when muteOutput=true (audio thread not running).
    // resetEqState() is intentionally NOT called here.

    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::eqFilterModesChanged(int mode1, int mode2, int mode3)
{
    const auto t0 = juce::Time::getMillisecondCounter();

    pad().eqFilterModes[0] = mode1;
    pad().eqFilterModes[1] = mode2;
    pad().eqFilterModes[2] = mode3;

    // Compute all 3 bands on UI thread, write to double buffer atomically.
    // Audio thread picks up new coefficients on the very next callback — no rebuild, no note cutoff.
    const double sr = pad().getSampleRate() > 0.0 ? pad().getSampleRate() : 44100.0;
    PadAudioEngine::EqCoeffDoubleBuffer::Coeffs newCoeffs[3];
    newCoeffs[0] = pad().computeEqCoeffs(sampleCard.getEqBandFreq(0), sampleCard.getEqBandGain(0), sampleCard.getEqBandQ(0), mode1, sr);
    newCoeffs[1] = pad().computeEqCoeffs(sampleCard.getEqBandFreq(1), sampleCard.getEqBandGain(1), sampleCard.getEqBandQ(1), mode2, sr);
    newCoeffs[2] = pad().computeEqCoeffs(sampleCard.getEqBandFreq(2), sampleCard.getEqBandGain(2), sampleCard.getEqBandQ(2), mode3, sr);
    pad().eqCoeffDB.writeFromUI(newCoeffs);

    const auto tCoeffs = juce::Time::getMillisecondCounter();

    // FIX 7: Do NOT call resetEqState() here — same data race issue as eqParamsChanged.
    // Filter state decays naturally through the biquad equation.

    // NO updateSamplerSounds() — coefficients written atomically above.

    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::fxParamsChanged()
{
    auto& eng = pad();
    eng.fxDelayEnabled.store  (sampleCard.isFxDelayEnabled());
    eng.fxDelayTimeSec.store  (sampleCard.getFxDelayTimeSec());
    eng.fxDelayFeedback.store (sampleCard.getFxDelayFeedback());
    eng.fxDelayMix.store      (sampleCard.getFxDelayMix());
    eng.fxReverbEnabled.store (sampleCard.isFxReverbEnabled());
    eng.fxReverbSize.store    (sampleCard.getFxReverbSize());
    eng.fxReverbDamping.store (sampleCard.getFxReverbDamping());
    eng.fxReverbMix.store     (sampleCard.getFxReverbMix());

    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::keysEnabledChanged(bool enabled)
{
    // Rebuild the sound so it answers the ±12 semitone range instead of a single
    // note.  The keyboard's label centre is set on load / tune / reset, so it is
    // left untouched here (toggling Keys must not drop the tuned note label).
    updateSamplerSounds();

    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

// computeNormGainFromAudio is defined in PadAudioEngine.h and forwarded
// via the inline wrapper in MainComponent.h.

void MainComponent::normChanged(bool enabled, float targetDb)
{
    if (!enabled)
    {
        pad().normGain.store(1.0f);
        sampleCard.setNormGainDisplay(0.0f);
        captureSampleCardToPadSettings(padManager.selectedPadIndex);
        markKitDirty();
        return;
    }

    // For enabled: check how many samples need scanning to decide sync vs async.
    int scanSamples = 0;
    {
        juce::ScopedLock lock(pad().sampleLock);
        if (pad().selectedSampleIndex >= 0 && pad().selectedSampleIndex < pad().samples.size())
            if (const auto* s = pad().samples[pad().selectedSampleIndex]; s != nullptr && s->audioData != nullptr)
                scanSamples = s->audioData->getNumSamples();
    }

    constexpr int kBgScanThreshold = 100000;

    if (scanSamples <= kBgScanThreshold || scanSamples == 0)
    {
        const float gain   = pad().computeNormGainFromAudio(targetDb);
        pad().normGain.store(gain);
        const float gainDb = (gain > 0.0f) ? 20.0f * std::log10(gain) : 0.0f;
        sampleCard.setNormGainDisplay(gainDb);
        captureSampleCardToPadSettings(padManager.selectedPadIndex);
        markKitDirty();
    }
    else
    {
        // Large sample — run peak scan on background thread.
        sampleCard.setNormGainDisplay(0.0f);

        const float capturedTarget = targetDb;
        backgroundThreads.addJob([this, capturedTarget]()
        {
            const float gain   = pad().computeNormGainFromAudio(capturedTarget);
            const float gainDb = (gain > 0.0f) ? 20.0f * std::log10(gain) : 0.0f;

            juce::MessageManager::callAsync([this, gain, gainDb]()
            {
                pad().normGain.store(gain);
                sampleCard.setNormGainDisplay(gainDb);
                captureSampleCardToPadSettings(padManager.selectedPadIndex);
                markKitDirty();
            });
        });
    }
}

void MainComponent::padGainChanged(float gain)
{
    const float g = juce::jlimit(0.0f, 2.0f, gain);
    pad().padGain.store(g);
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::panChanged(float pan)
{
    const float p = juce::jlimit(-1.0f, 1.0f, pan);
    pad().pan.store(p);
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    markKitDirty();
}

void MainComponent::oneShotEnabledChanged(bool enabled)
{
    // Propagate to all live sounds atomically — no rebuild needed.
    for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
            sound->oneShotEnabled.store(enabled);

    // If oneshot is being turned off, cancel any running tail poll.
    if (!enabled && isOneShotTailPlaying)
    {
        isOneShotTailPlaying = false;
        oneShotTailTimer.stopTimer();
        sampleCard.setOneShotTailActive(false);
    }

    if (configManager != nullptr)
        configManager->saveOneShotEnabled(enabled);

    // OneShot was only ever pushed to the live sounds, never into padSettings, so
    // it was stale for anything reading the settings (a kit save, a sequencer
    // capture).  The funnel writes it and refreshes the sequencer tracks.
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    markKitDirty();
}

void MainComponent::reverseEnabledChanged(bool enabled)
{
    // Before updating the sound flag, mirror the current playback position so
    // the audio continues from the same perceptual location but in the new direction.
    // Formula: mirrored = (sEnd - 1) - (currentPos - sStart)
    for (int si = 0; si < pad().getSynthesiser().getNumSounds(); ++si)
    {
        if (auto* snd = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(si).get()))
        {
            const juce::int64 sStart = snd->startSampleAtomic.load();
            const juce::int64 sEnd   = snd->endSampleAtomic.load();

            for (int vi = 0; vi < pad().getSynthesiser().getNumVoices(); ++vi)
            {
                if (auto* voice = dynamic_cast<LoopingSamplerVoice*>(pad().getSynthesiser().getVoice(vi)))
                {
                    const juce::int64 pos = voice->playheadPositionAtomic.load();
                    if (pos >= sStart && pos < sEnd)
                    {
                        juce::int64 mirrored = (sEnd - 1) - (pos - sStart);
                        mirrored = juce::jlimit(sStart, sEnd - 1, mirrored);
                        voice->pendingSeekAtomic.store(mirrored);
                    }
                }
            }

            snd->reverseEnabled.store(enabled);
        }
    }

    if (configManager != nullptr)
        configManager->saveReverseEnabled(enabled);

    markKitDirty();
}

void MainComponent::bounceEnabledChanged(bool enabled)
{
    // Propagate to all live sounds atomically — no rebuild needed.
    for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
            sound->bounceEnabled.store(enabled);

    if (configManager != nullptr)
        configManager->saveBounceEnabled(enabled);

    markKitDirty();
}


void MainComponent::mnFreezeEnabledChanged(bool enabled)
{
    const int pi = padManager.selectedPadIndex;
    auto& mf = padMnFreeze[pi];

    // Sync per-pad atomics so the MIDI callback thread can read them lock-free.
    mf.enabled.store(enabled, std::memory_order_relaxed);
    mf.note.store(sampleCard.getMidiNote(),    std::memory_order_relaxed);
    mf.ch  .store(sampleCard.getMidiChannel(), std::memory_order_relaxed);

    // If mode is being turned OFF while this pad's freeze is active, kill it.
    if (!enabled && mf.isActive.load(std::memory_order_relaxed))
    {
        mf.isActive.store(false, std::memory_order_relaxed);
        activateMnFreezeForPad(pi, false, 0.0f);
    }

    captureSampleCardToPadSettings(pi);
    markKitDirty();
}

void MainComponent::chokeGroupChanged(int group)
{
    const int pi = padManager.selectedPadIndex;
    if (pi < 0 || pi >= PadManager::kMaxPads) return;

    padManager.padSettings[pi].chokeGroup = group;
    refreshSeqTracksFromPad (pi);   // linked tracks adopt the pad's choke group too
    publishSeqPattern();            // re-publish so the pool sees the new groups
    markKitDirty();
}

void MainComponent::checkOneShotTailDone()
{
    // Called every 200ms while a one-shot tail is playing.
    // Stop polling once no voice is active.
    bool anyActive = pad().isAnyVoiceActive();

    if (!anyActive)
    {
        isOneShotTailPlaying = false;
        oneShotTailTimer.stopTimer();
        // Tell SampleCard to stop pulsing and restore steady ON state.
        juce::MessageManager::callAsync([this] { sampleCard.setOneShotTailActive(false); });
    }
}

//==============================================================================
// Navigation optimizations — deferred save and transient detection

void MainComponent::flushNavigationSave()
{
    // In-memory only — capture current state so it's ready for kit save.
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
}

void MainComponent::runDeferredTransientDetection()
{
    // Opt 3: Called once, 800ms after the last Prev/Next press.
    // Runs detectTransients() on the message thread (file I/O) for the sample
    // that is now current.  At this point the user has stopped navigating so
    // a brief message-thread stall is acceptable.
    sampleCard.runTransientDetection();
}

//==============================================================================
void MainComponent::performPanicReset()
{

    // Flash bright red for 200ms then restore dark red
    resetButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFFD9534F));
    resetButton.repaint();
    juce::Timer::callAfterDelay(200, [this]
    {
        resetButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFFD9534F));
        resetButton.repaint();
    });

    // 0. Stop any active input capture, standalone metro, and seq click.
    if (inputRecordActive.load (std::memory_order_relaxed))
        cancelInputRecording();
    metronomeStandalone.store(false, std::memory_order_relaxed);
    recSongBeatPos.store     (0.0,   std::memory_order_relaxed);
    recLastBeat = -1;
    sampleCard.setRecordingActive (false);

    // 1. Silence audio thread immediately — it will bail on the next block
    pad().muteOutput.store(true);

    // 2. Clear per-sound states so stopNote() and forceStop() work correctly
    pad().clearActiveSoundFlags();

    // 3. Force-stop all voices (releases currentlyPlayingSound refcount)
    pad().forceStopAllVoices();

    // 4. Belt-and-suspenders: MIDI all-notes-off on every channel
    for (int ch = 1; ch <= 16; ++ch)
        pad().getSynthesiser().allNotesOff(ch, false);

    // 5. Stop file browser preview player if open
    if (activePreviewComp != nullptr)
        activePreviewComp->stopPreview();

    // 7. Stop one-shot tail poll and pulse animation
    if (isOneShotTailPlaying)
    {
        isOneShotTailPlaying = false;
        oneShotTailTimer.stopTimer();
        sampleCard.setOneShotTailActive(false);
    }

    // 8. Stop test tone (sine wave)
    if (sineWaveActive)
    {
        sineWaveActive = false;
        testToneButton.setButtonText("Test tone");
    }

    // 9. Re-propagate Loop and OneShot UI states back to sounds so new notes work correctly.
    //    Freeze is intentionally left off — freeze requires an active voice to be meaningful.
    bool loopOn    = sampleCard.isLoopEnabled();
    bool oneShotOn = sampleCard.isOneShotEnabled();
    bool bounceOn  = sampleCard.isBounceEnabled();
    for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        if (auto* s = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
        {
            s->loopEnabled.store(loopOn);
            s->oneShotEnabled.store(oneShotOn);
            s->bounceEnabled.store(bounceOn);
        }

    // 10. Re-enable audio — engine is now idle and ready for new MIDI triggers
    pad().muteOutput.store(false);

}

void MainComponent::performTrimAsync()
{
    // ── Step 1a: snapshot all current SampleCard settings (before any write) ──
    // Start/end points are intentionally NOT captured — the trimmed file has a
    // different length so they reset to 0.0 / full-length after load.
    TrimSettingsSnapshot snap;
    snap.valid                   = true;
    snap.pitchCents              = sampleCard.getPitchOffset();
    snap.basePitchOffset         = sampleCard.getBasePitchOffset();
    snap.centerPitchCents        = sampleCard.getCenterPitchOffset();
    snap.tuneApplied             = sampleCard.isTuneApplied();
    snap.pitchManual             = sampleCard.isPitchManual();
    snap.baseTuningHz            = sampleCard.getBaseTuningHz();
    snap.pitchStepCents          = sampleCard.getPitchStepCents();
    snap.detectedNoteName        = sampleCard.getDetectedNoteName();
    snap.detectedFreqHz          = sampleCard.getDetectedFreqHz();
    snap.loopEnabled             = sampleCard.isLoopEnabled();
    snap.oneShotEnabled          = sampleCard.isOneShotEnabled();
    snap.reverseEnabled          = sampleCard.isReverseEnabled();
    snap.bounceEnabled           = sampleCard.isBounceEnabled();
    snap.volumeLevel             = sampleCard.getVolume();
    snap.normEnabled             = sampleCard.isNormEnabled();
    snap.normTargetDb            = sampleCard.getNormTargetDb();
    snap.adsrEnabled             = sampleCard.isAdsrEnabled();
    snap.adsrAttackMs            = sampleCard.getAdsrAttackMs();
    snap.adsrDecayMs             = sampleCard.getAdsrDecayMs();
    snap.adsrSustain             = sampleCard.getAdsrSustain();
    snap.adsrReleaseMs           = sampleCard.getAdsrReleaseMs();
    snap.eqEnabled               = sampleCard.isEqEnabled();
    snap.eq1Freq = sampleCard.getEqBandFreq(0); snap.eq1Gain = sampleCard.getEqBandGain(0);
    snap.eq1Q    = sampleCard.getEqBandQ(0);    snap.eq1Mode = sampleCard.getEqFilterMode(0);
    snap.eq2Freq = sampleCard.getEqBandFreq(1); snap.eq2Gain = sampleCard.getEqBandGain(1);
    snap.eq2Q    = sampleCard.getEqBandQ(1);    snap.eq2Mode = sampleCard.getEqFilterMode(1);
    snap.eq3Freq = sampleCard.getEqBandFreq(2); snap.eq3Gain = sampleCard.getEqBandGain(2);
    snap.eq3Q    = sampleCard.getEqBandQ(2);    snap.eq3Mode = sampleCard.getEqFilterMode(2);
    snap.padGain = sampleCard.getEqGain();
    snap.transientDetectionEnabled = sampleCard.isTransientDetectionEnabled();
    snap.transientThreshold        = (float)sampleCard.getTransientThreshold();
    snap.gridSnapEnabled           = sampleCard.isGridSnapEnabled();
    snap.gridResolutionIndex       = sampleCard.getGridResolutionIndex();
    snap.midiNote                  = sampleCard.getMidiNote();
    snap.midiChannel               = sampleCard.getMidiChannel();


    // ── Step 1b: capture sample data under lock ─────────────────────────────
    juce::File   sourceFile;
    std::shared_ptr<juce::AudioBuffer<float>> audioData;
    double startSec = 0.0, endSec = 0.0, capSampleRate = 44100.0;
    int    capChannels = 1, numTotalSamples = 0;

    {
        juce::ScopedLock lock(pad().sampleLock);
        if (pad().samples.isEmpty() || pad().selectedSampleIndex < 0 ||
            pad().selectedSampleIndex >= (int)pad().samples.size() ||
            pad().samples[pad().selectedSampleIndex] == nullptr ||
            !pad().samples[pad().selectedSampleIndex]->isValid())
        {
            sampleCard.setTrimInProgress(false);
            return;
        }
        auto* s        = pad().samples[pad().selectedSampleIndex];
        sourceFile     = s->file;
        audioData      = s->audioData;
        startSec       = s->startPointSeconds;
        capSampleRate  = s->sampleRate;
        capChannels    = s->numChannels;
        numTotalSamples = audioData->getNumSamples();
        endSec = (s->endPointSeconds < 0.0)
                 ? (double)numTotalSamples / capSampleRate
                 : s->endPointSeconds;
    }

    const double totalDuration = (double)numTotalSamples / capSampleRate;
    const double duration      = endSec - startSec;

    // ── Step 2: edge-case validation ────────────────────────────────────────
    if (startSec <= 0.001 && endSec >= totalDuration - 0.001)
    {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon, "No Trim Needed",
            "Start and End markers cover the full sample. Move markers to trim a region.");
        sampleCard.setTrimInProgress(false);
        return;
    }
    if (duration < 0.1)
    {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon, "Trim Region Too Short",
            "Trim region is too short - minimum 100ms.");
        sampleCard.setTrimInProgress(false);
        return;
    }

    // ── Step 3: confirmation dialog (non-blocking) ──────────────────────────
    const juce::int64 origFileSize  = sourceFile.getSize();
    const double      capStartSec   = startSec;
    const double      capEndSec     = endSec;
    auto              capAudio      = audioData;

    auto* w = new juce::AlertWindow(
        "Trim Sample",
        "Are you sure you want to trim?\n\n"
        "This will save a new file with only the audio between the Start and End markers. "
        "The original file will not be modified.",
        juce::AlertWindow::QuestionIcon);
    w->addButton("Yes, Trim", 1);
    w->addButton("Cancel",    0);

    w->enterModalState(true,
        juce::ModalCallbackFunction::create(
            [this, sourceFile, capAudio, capStartSec, capEndSec,
             capSampleRate, capChannels, origFileSize, snap](int result) mutable
            {
                if (result == 0)
                {
                    sampleCard.setTrimInProgress(false);
                    return;
                }

                // ── Step 4: generate unique output filename ──────────────────
                auto parent   = sourceFile.getParentDirectory();
                auto baseName = sourceFile.getFileNameWithoutExtension();
                juce::File outFile;
                int suffix = 1;
                while (suffix < 1000)
                {
                    outFile = parent.getChildFile(
                        baseName + juce::String::formatted("-%03d", suffix) + ".wav");
                    if (!outFile.existsAsFile()) break;
                    ++suffix;
                }
                if (suffix >= 1000)
                {
                    sampleCard.showTrimToast("Trim failed - could not find a unique filename.", true);
                    sampleCard.setTrimInProgress(false);
                    return;
                }

                // ── Step 5: compute sample range ─────────────────────────────
                const int totalSmp = capAudio->getNumSamples();
                const juce::int64 startSmp = juce::jlimit((juce::int64)0,
                                                           (juce::int64)totalSmp,
                                                           (juce::int64)(capStartSec * capSampleRate));
                const juce::int64 endSmp   = juce::jlimit(startSmp + 1,
                                                           (juce::int64)totalSmp,
                                                           (juce::int64)(capEndSec * capSampleRate));


                // ── Step 6: write on background thread ───────────────────────
                backgroundThreads.addJob([this, capAudio, startSmp, endSmp,
                                          capSampleRate, capChannels, outFile, origFileSize, snap]() mutable
                {
                    juce::WavAudioFormat wavFormat;
                    auto outStream = std::unique_ptr<juce::FileOutputStream>(
                                         outFile.createOutputStream());
                    if (outStream == nullptr)
                    {
                        juce::MessageManager::callAsync([this] {
                            sampleCard.showTrimToast(
                                "Trim failed - could not write file. Check disk space and permissions.", true);
                            sampleCard.setTrimInProgress(false);
                        });
                        return;
                    }

                    auto* writer = wavFormat.createWriterFor(
                        outStream.get(), capSampleRate,
                        (unsigned int)capChannels, 24, {}, 0);
                    if (writer == nullptr)
                    {
                        juce::MessageManager::callAsync([this] {
                            sampleCard.showTrimToast("Trim failed - could not create WAV writer.", true);
                            sampleCard.setTrimInProgress(false);
                        });
                        return;
                    }
                    outStream.release();  // writer owns the stream now

                    // Write samples in 4096-frame blocks
                    constexpr int kBlock = 4096;
                    juce::int64 pos = startSmp;
                    bool writeOk   = true;
                    while (pos < endSmp && writeOk)
                    {
                        const int n = (int)juce::jmin((juce::int64)kBlock, endSmp - pos);
                        juce::AudioBuffer<float> blk(capChannels, n);
                        for (int ch = 0; ch < capChannels; ++ch)
                            blk.copyFrom(ch, 0, *capAudio, ch, (int)pos, n);
                        writeOk = writer->writeFromAudioSampleBuffer(blk, 0, n);
                        pos += n;
                    }
                    delete writer;  // flushes and closes file

                    // ── Step 7: verify ───────────────────────────────────────
                    if (!writeOk || !outFile.existsAsFile() || outFile.getSize() == 0)
                    {
                        outFile.deleteFile();
                        juce::MessageManager::callAsync([this] {
                            sampleCard.showTrimToast(
                                "Trim failed - could not write file. Check disk space and permissions.", true);
                            sampleCard.setTrimInProgress(false);
                        });
                        return;
                    }

                    // ── Step 8: compute memory-saved string ──────────────────
                    const juce::int64 newSize    = outFile.getSize();
                    const double      savedBytes = (double)(origFileSize - newSize);
                    juce::String savedStr;
                    if (savedBytes > 1024.0 * 1024.0)
                        savedStr = juce::String(savedBytes / (1024.0 * 1024.0), 1) + " MB";
                    else if (savedBytes > 1024.0)
                        savedStr = juce::String(savedBytes / 1024.0, 1) + " KB";
                    else if (savedBytes > 0.0)
                        savedStr = juce::String((int)savedBytes) + " B";


                    // ── Step 9: load result on message thread ────────────────
                    juce::MessageManager::callAsync([this, outFile, savedStr, savedBytes, snap]() mutable
                    {
                        // Insert into folder navigation list
                        {
                            juce::ScopedWriteLock wlock(folderLock);
                            if (!folderAudioFiles.contains(outFile))
                                folderAudioFiles.add(outFile);
                            for (int i = 0; i < folderAudioFiles.size(); ++i)
                                if (folderAudioFiles[i] == outFile)
                                { currentFileIndex = i; break; }
                        }
                        currentFolder = outFile.getParentDirectory();

                        // Load the trimmed file, passing the settings snapshot so all
                        // parameters (pitch, ADSR, EQ, loop, normalize, etc.) are preserved.
                        sampleCard.restoreZoomAndScroll(1.0, 0.0f);
                        loadSampleFileAsync(outFile, /*autoPlay=*/true, /*resetZoom=*/true,
                                            /*deferTransients=*/false, snap);

                        // Show success toast — mention settings preserved
                        juce::String msg = "Trimmed -> " + outFile.getFileName() + " — settings preserved";
                        if (savedBytes > 0.0)
                            msg += " (saved " + savedStr + ")";
                        sampleCard.showTrimToast(msg, /*isError=*/false);
                        sampleCard.setTrimInProgress(false);
                    });
                });
            }),
        /*deleteWhenDismissed=*/true);
}

//==============================================================================
// Sample slicing — split the current pad's sample across pads at its transients.

void MainComponent::sliceSampleAcrossPads ()
{
    const juce::File file = sampleCard.getCurrentAudioFile();
    if (! file.existsAsFile())
    {
        sampleCard.showTrimToast ("No sample loaded to slice", true);
        return;
    }

    // Once sliced, the slice origin is locked until Reset — slicing from a different
    // pad would silently re-map slice 0, so ask the user to reset first.
    const int selected = padManager.selectedPadIndex;
    if (sliceSourcePad >= 0 && selected != sliceSourcePad)
    {
        sampleCard.showTrimToast ("Reset the slice first to use this pad as slice 0", true);
        return;
    }

    const double duration = sampleCard.getOriginalDuration();
    if (duration <= 0.0)
    {
        sampleCard.showTrimToast ("Sample has no duration", true);
        return;
    }

    // Sync the current pad's settings before reading its sample path.
    captureSampleCardToPadSettings (selected);
    const PadSettings srcCopy = padManager.padSettings[selected];

    // Slice boundaries: detected transients (skipping the leading 0 and the tail).
    std::vector<double> bounds { 0.0 };
    for (double t : sampleCard.getTransientPositions())
        if (t > 0.01 && t < duration - 0.01)
            bounds.push_back (t);
    bounds.push_back (duration);

    constexpr int kMaxSlices = PadManager::kMaxPads;

    // Fewer than two usable slices → even-split into 16.
    if ((int) bounds.size() - 1 < 2)
    {
        bounds.clear();
        for (int i = 0; i <= kMaxSlices; ++i)
            bounds.push_back ((double) i / (double) kMaxSlices * duration);
    }

    // Cap to at most 16 slices: keep the first 15 transients + the sample end.
    if ((int) bounds.size() - 1 > kMaxSlices)
    {
        bounds.resize ((size_t) kMaxSlices + 1);
        bounds.back() = duration;
    }

    const int numSlices = (int) bounds.size() - 1;

    auto applySlice = [this, selected, file, bounds, srcCopy, numSlices]()
    {
        // A new slice replaces the arrangement for its target pads; drop any stale
        // scale-spread bookkeeping first so Reset can't later act on old range data.
        clearSpreadState();

        for (int s = 0; s < numSlices; ++s)
        {
            const int padIdx = (selected + s) % PadManager::kMaxPads;
            const PadSettings slot = padManager.padSettings[padIdx];

            // Start from the source pad's sound settings so a slice never inherits
            // stale pitch/tune/FX/EQ/volume from whatever pad it replaces.  Pad slot
            // identity, MIDI routing and UI prefs stay with the slot.
            PadSettings ps = srcCopy;
            ps.padIndex           = padIdx;
            ps.midiNote           = slot.midiNote;
            ps.midiChannel        = slot.midiChannel;
            ps.midiDevice         = slot.midiDevice;
            ps.zoomLevel          = slot.zoomLevel;
            ps.zoomScrollPosition = slot.zoomScrollPosition;
            ps.activeTab          = slot.activeTab;
            ps.savedPatterns      = slot.savedPatterns;

            ps.sampleFilePath    = srcCopy.sampleFilePath;
            ps.startPointSeconds = bounds[(size_t) s];
            ps.endPointSeconds   = bounds[(size_t) s + 1];
            ps.loopEnabled       = false;
            ps.oneShotEnabled    = false;   // gated: plays while held, releases on note-off
            if (s > 0)
                ps.chokeGroup = 0;          // don't let slices choke each other

            padManager.padSettings[padIdx] = ps;
            preloadPadEngineAsync (padIdx, file, ps);
        }

        sliceSourcePad  = selected;
        sliceCount      = numSlices;
        sliceSourceFile = file;

        markKitDirty();
        sampleCard.showTrimToast ("Sliced into " + juce::String (numSlices) + " pads", false);
    };

    // Confirm before replacing other pads that already have samples.  (The source
    // pad itself is expected to change into slice 0, so it doesn't count.)
    int overwriteCount = 0;
    juce::String overwrittenPads;
    for (int s = 1; s < numSlices; ++s)
    {
        const int padIdx = (selected + s) % kMaxSlices;
        if (padManager.padSettings[padIdx].sampleFilePath.isNotEmpty())
        {
            ++overwriteCount;
            if (overwrittenPads.isNotEmpty()) overwrittenPads += ", ";
            overwrittenPads += "Pad " + juce::String (padIdx + 1);
        }
    }

    if (overwriteCount == 0)
    {
        applySlice();
        return;
    }

    juce::Component::SafePointer<MainComponent> safeThis (this);
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Overwrite Pad Samples")
            .withMessage ("Slicing will replace " + juce::String (overwriteCount)
                          + (overwriteCount == 1 ? " pad that already has a sample:\n"
                                                 : " pads that already have samples:\n")
                          + overwrittenPads + "\n\n"
                          "Pad " + juce::String (selected + 1)
                          + " becomes slice 0; these pads receive the remaining slices.\n"
                          "This cannot be undone.")
            .withButton ("Slice")
            .withButton ("Cancel"),
        [safeThis, applySlice] (int r)
        {
            if (r != 1) return;
            if (safeThis.getComponent() == nullptr) return;
            applySlice();
        });
}

//==============================================================================
// Scale spread — throw a musical scale across all 16 pads from one sample.

class ScalePadPickerComponent : public juce::Component
{
public:
    ScalePadPickerComponent (int sourcePad, juce::uint32 padsWithSamples)
    {
        for (int i = 0; i < 16; ++i)
        {
            auto& b = toggles[(size_t) i];
            b.setButtonText ("Pad " + juce::String (i + 1));
            b.setClickingTogglesState (true);

            const bool isSource  = (i == sourcePad);
            const bool hasSample = ((padsWithSamples >> i) & 1u) != 0;
            b.setToggleState (isSource || ! hasSample, juce::dontSendNotification);
            b.setEnabled (! isSource);

            b.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
            b.setColour (juce::TextButton::buttonOnColourId,
                         isSource ? juce::Colour (0xFF00E676) : juce::Colour (0xFF001C1C));
            b.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
            b.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFF021A1A));
            if (isSource)
                b.setTooltip ("Root pad - always included");
            addAndMakeVisible (b);
        }
        setSize (420, 160);
    }

    juce::uint32 getMask() const
    {
        juce::uint32 m = 0;
        for (int i = 0; i < 16; ++i)
            if (toggles[(size_t) i].getToggleState())
                m |= (1u << i);
        return m;
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (2);
        const int cellW = area.getWidth() / 4;
        const int cellH = area.getHeight() / 4;
        for (int i = 0; i < 16; ++i)
        {
            const int col = i % 4;
            const int row = i / 4;
            toggles[(size_t) i].setBounds (area.getX() + col * cellW + 2,
                                           area.getY() + row * cellH + 2,
                                           cellW - 4, cellH - 4);
        }
    }

private:
    std::array<juce::TextButton, 16> toggles;
};

void MainComponent::clearSpreadState()
{
    sliceSourcePad  = -1;
    sliceCount      = 0;
    sliceSourceFile = juce::File{};
    scaleSourcePad  = -1;
    scaleCount      = 0;
    scalePadMask    = 0;
    scaleSourceFile = juce::File{};
}

void MainComponent::autoClearScaleStateForFile (const juce::File& file)
{
    if (scaleSourcePad < 0 || file == scaleSourceFile) return;

    // Only loading a different sample into a pad that belongs to the spread
    // invalidates it.  Loading library samples into the other pads keeps a mixed
    // bank's scale group (and its Reset) intact.
    const int selected = padManager.selectedPadIndex;
    const bool inSpread = (scalePadMask & (1u << selected)) != 0;
    if (inSpread)
    {
        scaleSourcePad  = -1;
        scaleCount      = 0;
        scalePadMask    = 0;
        scaleSourceFile = juce::File{};
    }
}

void MainComponent::shufflePadsAction()
{
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Shuffle Pads")
            .withMessage ("Shuffle all 16 kit pads into a random order?\n\n"
                          "Every pad's sample and sound settings move to a random pad slot.\n"
                          "MIDI routing and pad numbers stay with the slots.\n"
                          "This affects all 16 pads and cannot be undone.")
            .withButton ("Shuffle")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r != 1) return;

            const int selected = padManager.selectedPadIndex;
            for (auto& t : padPreloadToken) ++t;
            for (auto& t : globalPreloadToken) ++t;
            if (padSelectionSource != PadSelectionSource::Global)
                captureSampleCardToPadSettings (selected);

            clearSpreadState();

            std::array<PadSettings, PadManager::kMaxPads> old;
            for (int i = 0; i < PadManager::kMaxPads; ++i)
                old[(size_t) i] = padManager.padSettings[i];

            std::array<int, PadManager::kMaxPads> order {};
            for (int i = 0; i < PadManager::kMaxPads; ++i)
                order[(size_t) i] = i;

            auto& rng = juce::Random::getSystemRandom();
            for (int i = PadManager::kMaxPads - 1; i > 0; --i)
            {
                const int j = rng.nextInt (i + 1);
                std::swap (order[(size_t) i], order[(size_t) j]);
            }

            // Never return the exact same order.
            bool identical = true;
            for (int i = 0; i < PadManager::kMaxPads; ++i)
                if (order[(size_t) i] != i) { identical = false; break; }
            if (identical)
                std::swap (order[0], order[1]);

            for (int i = 0; i < PadManager::kMaxPads; ++i)
            {
                PadSettings ns = old[(size_t) order[(size_t) i]];
                ns.padIndex = i;

                // Slot identity / routing stays with the physical pad.
                ns.midiNote    = old[(size_t) i].midiNote;
                ns.midiChannel = old[(size_t) i].midiChannel;
                ns.midiDevice  = old[(size_t) i].midiDevice;

                // UI-only preferences stay with the slot.
                ns.zoomLevel          = old[(size_t) i].zoomLevel;
                ns.zoomScrollPosition = old[(size_t) i].zoomScrollPosition;
                ns.activeTab          = old[(size_t) i].activeTab;

                padManager.padSettings[i] = ns;
            }

            // Stop every pad, then reload the shuffled contents.
            for (int i = 0; i < PadManager::kMaxPads; ++i)
                if (padManager.hasEngine (i))
                    clearEngineAudio (padManager.getEngine (i));

            const bool gPadSelected = (padSelectionSource == PadSelectionSource::Global
                                       && selectedGlobalPadIndex >= 0);

            for (int i = 0; i < PadManager::kMaxPads; ++i)
            {
                const auto& ps = padManager.padSettings[i];
                padGrid.setPadSampleName (i, ps.sampleFilePath.isEmpty()
                                             ? juce::String{}
                                             : juce::File (ps.sampleFilePath).getFileName());
                if (ps.sampleFilePath.isEmpty()) continue;

                const juce::File f (ps.sampleFilePath);
                if (! f.existsAsFile()) continue;

                if (! gPadSelected && i == selected)
                {
                    currentFolder = f.getParentDirectory();
                    {
                        juce::ScopedWriteLock wlock (folderLock);
                        folderAudioFiles.clear();
                    }
                    currentFileIndex = -1;
                    sampleCard.restoreZoomAndScroll (1.0, 0.0f);
                    loadSampleFileAsync (f, /*autoPlay=*/false, /*resetZoom=*/true,
                                         /*deferTransients=*/false,
                                         padSettingsToSnapshot (ps));
                }
                else
                {
                    preloadPadEngineAsync (i, f, ps);
                }
            }

            if (! gPadSelected)
            {
                const auto& selPs = padManager.padSettings[selected];
                const bool hasSel = selPs.sampleFilePath.isNotEmpty()
                                    && juce::File (selPs.sampleFilePath).existsAsFile();
                if (! hasSel)
                {
                    sampleCard.updateUIFromSettings (selPs);
                    sampleCard.setWaveformFileOnly (juce::File{}, 0, 0);
                    sampleCard.setEmptyState (true);
                    currentFolder = juce::File{};
                    {
                        juce::ScopedWriteLock wlock (folderLock);
                        folderAudioFiles.clear();
                    }
                    currentFileIndex = -1;
                }
            }

            markKitDirty();
            sampleCard.showTrimToast ("Pads shuffled", false);
        });
}

void MainComponent::scaleSampleAcrossPads ()
{
    const int selected = padManager.selectedPadIndex;

    // Once a scale is spread, its root pad is locked until Reset.
    if (scaleSourcePad >= 0 && selected != scaleSourcePad)
    {
        sampleCard.showTrimToast ("Reset the scale first to use this pad as scale 0", true);
        return;
    }

    const juce::File file = sampleCard.getCurrentAudioFile();
    if (! file.existsAsFile())
    {
        sampleCard.showTrimToast ("No sample loaded to scale", true);
        return;
    }
    if (sampleCard.getOriginalDuration() <= 0.0)
    {
        sampleCard.showTrimToast ("Sample has no duration", true);
        return;
    }

    juce::PopupMenu menu;
    menu.addSectionHeader ("Throw scale");
    menu.addItem (1, "Major");
    menu.addItem (2, "Natural Minor");
    menu.addItem (3, "Major Pentatonic");
    menu.addItem (4, "Minor Pentatonic");
    menu.addItem (5, "Chromatic");

    juce::Component::SafePointer<MainComponent> safeThis (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
        [safeThis, selected, file] (int scaleType)
        {
            if (scaleType <= 0) return;

            juce::PopupMenu countMenu;
            countMenu.addSectionHeader ("How many pads to fill?");
            for (int n = 2; n <= PadManager::kMaxPads; ++n)
                countMenu.addItem (n, juce::String (n) + " pads");
            countMenu.addSeparator();
            countMenu.addItem (100, "Choose pads (checkbox)...");

            countMenu.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                [safeThis, scaleType, selected, file] (int choice)
                {
                    if (choice <= 0) return;
                    auto* self = safeThis.getComponent();
                    if (self == nullptr) return;

                    if (choice == 100)
                    {
                        self->showScalePadPicker (scaleType, selected, file);
                        return;
                    }
                    if (choice < 2) return;

                    juce::uint32 mask = 0;
                    for (int s = 0; s < choice; ++s)
                        mask |= (1u << ((selected + s) % PadManager::kMaxPads));
                    self->applyScaleToPads (scaleType, selected, file, mask);
                });
        });
}

void MainComponent::showScalePadPicker (int scaleType, int sourcePad, const juce::File& file)
{
    juce::uint32 padsWithSamples = 0;
    for (int i = 0; i < PadManager::kMaxPads; ++i)
        if (padManager.padSettings[i].sampleFilePath.isNotEmpty())
            padsWithSamples |= (1u << i);

    auto* picker = new ScalePadPickerComponent (sourcePad, padsWithSamples);
    auto* aw = new juce::AlertWindow ("Choose pads to scale",
        "Check the pads that should get the scale. Pad " + juce::String (sourcePad + 1)
        + " is the root and is always included.\n"
        "Empty pads are pre-checked; pads that already have samples stay untouched unless you check them.",
        juce::AlertWindow::NoIcon);
    aw->addCustomComponent (picker);
    aw->addButton ("Scale", 1);
    aw->addButton ("Cancel", 0);

    aw->enterModalState (true, juce::ModalCallbackFunction::create (
        [this, picker, scaleType, sourcePad, file] (int result)
        {
            if (result != 1) return;
            const juce::uint32 mask = picker->getMask();
            if (mask == (1u << sourcePad))
            {
                sampleCard.showTrimToast ("Select at least one other pad to scale", true);
                return;
            }
            applyScaleToPads (scaleType, sourcePad, file, mask);
        }), true);
}

void MainComponent::applyScaleToPads (int scaleType, int sourcePad, const juce::File& file,
                                      juce::uint32 padMask)
{
    if (sourcePad < 0 || sourcePad >= PadManager::kMaxPads) return;
    if (! file.existsAsFile()) return;

    // Guard again in case the selection changed while the picker was open.
    if (scaleSourcePad >= 0 && sourcePad != scaleSourcePad)
    {
        sampleCard.showTrimToast ("Reset the scale first to use this pad as scale 0", true);
        return;
    }

    // Sync the source pad's UI state into its PadSettings before reading it.
    if (sourcePad == padManager.selectedPadIndex)
        captureSampleCardToPadSettings (sourcePad);
    const auto& src = padManager.padSettings[sourcePad];
    if (src.sampleFilePath.isEmpty())
    {
        sampleCard.showTrimToast ("No sample loaded to scale", true);
        return;
    }

    static const int major[]        = { 0, 2, 4, 5, 7, 9, 11 };
    static const int naturalMinor[] = { 0, 2, 3, 5, 7, 8, 10 };
    static const int majorPent[]    = { 0, 2, 4, 7, 9 };
    static const int minorPent[]    = { 0, 3, 5, 7, 10 };
    static const int chromatic[]    = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };

    const int* pattern = major;
    int degreesPerOctave = 7;
    const char* scaleName = "Major";
    switch (scaleType)
    {
        case 2: pattern = naturalMinor; degreesPerOctave = 7;  scaleName = "Natural Minor"; break;
        case 3: pattern = majorPent;    degreesPerOctave = 5;  scaleName = "Major Pentatonic"; break;
        case 4: pattern = minorPent;    degreesPerOctave = 5;  scaleName = "Minor Pentatonic"; break;
        case 5: pattern = chromatic;    degreesPerOctave = 12; scaleName = "Chromatic"; break;
        default: break;
    }

    // Collect the target pads in scale order, starting after the root and wrapping.
    const juce::uint32 mask = (padMask | (1u << sourcePad)) & 0xFFFFu;
    std::vector<int> targets;
    targets.reserve (15);
    for (int s = 1; s < PadManager::kMaxPads; ++s)
    {
        const int idx = (sourcePad + s) % PadManager::kMaxPads;
        if ((mask & (1u << idx)) != 0)
            targets.push_back (idx);
    }

    if (targets.empty())
    {
        sampleCard.showTrimToast ("Select at least one other pad to scale", true);
        return;
    }

    // Root pitch = the source pad's sounding pitch offset (tuned or natural).
    const int rootTotalCents = src.basePitchOffset * 100 + src.pitchCents;

    for (size_t k = 0; k < targets.size(); ++k)
    {
        const int s = (int) k + 1;
        const int degree   = s % degreesPerOctave;
        const int octave   = s / degreesPerOctave;
        const int interval = octave * 12 + pattern[degree];

        const int padIdx = targets[k];
        auto& ps = padManager.padSettings[padIdx];

        ps.sampleFilePath    = src.sampleFilePath;
        ps.startPointSeconds = src.startPointSeconds;
        ps.endPointSeconds   = src.endPointSeconds;
        ps.loopEnabled       = false;
        ps.oneShotEnabled    = false;
        ps.pitchCents        = juce::jlimit (-4800, 4800, rootTotalCents + interval * 100);
        ps.basePitchOffset   = 0;
        ps.centerPitchCents  = ps.pitchCents;
        ps.tuneApplied       = false;
        ps.pitchManual       = false;
        ps.detectedNoteName.clear();
        ps.detectedFreqHz    = 0.0;

        preloadPadEngineAsync (padIdx, file, ps);
    }

    scaleSourcePad  = sourcePad;
    scaleCount      = (int) targets.size() + 1;
    scalePadMask    = mask;
    scaleSourceFile = file;

    markKitDirty();
    sampleCard.showTrimToast (juce::String (scaleName) + " scale across "
                              + juce::String (scaleCount) + " pads", false);
}

void MainComponent::resetSliceAction ()
{
    const bool hadSlice = (sliceSourcePad >= 0);
    const bool hadScale = (scaleSourcePad >= 0);
    if (! hadSlice && ! hadScale)
    {
        sampleCard.showTrimToast ("Nothing to reset", true);
        return;
    }

    const int selectedPad = padManager.selectedPadIndex;
    bool selectedCleared  = false;

    auto clearPadEngine = [this] (int padIdx)
    {
        if (! padManager.hasEngine (padIdx)) return;
        auto& engine = padManager.getEngine (padIdx);
        engine.muteOutput.store (true);
        engine.clearActiveSoundFlags();
        engine.forceStopAllVoices();
        engine.clearSoundsAndVoices();
        engine.allNotesOff (0, false);
        {
            juce::ScopedLock lock (engine.sampleLock);
            engine.samples.clear();
            engine.selectedSampleIndex = 0;
        }
        engine.clearPeakCache();
        engine.muteOutput.store (false);
    };

    if (hadSlice)
    {
        const int count = sliceCount;
        const int start = sliceSourcePad;

        // Restore slice 0 (the source pad) to the full sample.
        {
            auto& ps = padManager.padSettings[start];
            ps.startPointSeconds = 0.0;
            ps.endPointSeconds   = -1.0;   // full file (don't depend on the displayed pad's duration)
            if (ps.sampleFilePath.isNotEmpty())
                preloadPadEngineAsync (start, juce::File (ps.sampleFilePath), ps);
        }

        for (int s = 1; s < count; ++s)
        {
            const int padIdx = (start + s) % PadManager::kMaxPads;
            if (padIdx == selectedPad) selectedCleared = true;
            auto& ps = padManager.padSettings[padIdx];
            ps.sampleFilePath    = juce::String();
            ps.startPointSeconds = 0.0;
            ps.endPointSeconds   = 0.0;
            ps.loopEnabled       = false;
            ps.oneShotEnabled    = false;
            padGrid.setPadSampleName (padIdx, {});
            clearPadEngine (padIdx);
        }

        sliceSourcePad  = -1;
        sliceCount      = 0;
        sliceSourceFile = juce::File{};
    }

    if (hadScale)
    {
        const int start = scaleSourcePad;
        const juce::uint32 mask = scalePadMask;
        for (int padIdx = 0; padIdx < PadManager::kMaxPads; ++padIdx)
        {
            if (padIdx == start) continue;                 // root pad stays
            if ((mask & (1u << padIdx)) == 0) continue;    // not part of the spread
            if (padIdx == selectedPad) selectedCleared = true;

            auto& ps = padManager.padSettings[padIdx];
            ps.sampleFilePath    = juce::String();
            ps.startPointSeconds = 0.0;
            ps.endPointSeconds   = 0.0;
            ps.loopEnabled       = false;
            ps.oneShotEnabled    = false;
            ps.pitchCents        = 0;
            ps.basePitchOffset   = 0;
            ps.centerPitchCents  = 0;
            ps.tuneApplied       = false;
            ps.pitchManual       = false;
            ps.detectedNoteName.clear();
            ps.detectedFreqHz    = 0.0;
            padGrid.setPadSampleName (padIdx, {});
            clearPadEngine (padIdx);
        }
        scaleSourcePad  = -1;
        scaleCount      = 0;
        scalePadMask    = 0;
        scaleSourceFile = juce::File{};
    }

    // If the pad shown in the SampleCard was one of the cleared pads, its UI must
    // follow the cleared engine state.  Leaving the stale waveform/keys up made the
    // pad look loaded while its engine was empty (no keys/MIDI sound).
    if (selectedCleared && padSelectionSource != PadSelectionSource::Global)
    {
        sampleCard.updateUIFromSettings (padManager.padSettings[selectedPad]);
        sampleCard.setWaveformFileOnly (juce::File{}, 0, 0);
        sampleCard.setEmptyState (true);

        currentFolder = juce::File{};
        {
            juce::ScopedWriteLock wlock (folderLock);
            folderAudioFiles.clear();
        }
        currentFileIndex = -1;
    }

    markKitDirty();
    juce::String msg;
    if (hadSlice && hadScale) msg = "Slice + scale reset";
    else if (hadSlice)        msg = "Slice reset";
    else                      msg = "Scale reset";
    sampleCard.showTrimToast (msg, false);
}

//==============================================================================
// Rec tab input recorder

bool MainComponent::isInputSourceAvailable (int sourceId, juce::String* reason)
{
    const auto* src = JaibaInput::find (sourceId);
    if (src == nullptr)
    {
        if (reason != nullptr) *reason = "Unknown input source";
        return false;
    }

    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
    {
        if (reason != nullptr) *reason = "No audio device open";
        return false;
    }

    const auto activeInputs = device->getActiveInputChannels();
    const int  maxInputs    = device->getInputChannelNames().size();

    const auto channelAvailable = [&] (int phys)
    {
        return phys >= 0 && phys < maxInputs && activeInputs[phys];
    };

    if (! channelAvailable (src->channelA)
        || (src->channelB >= 0 && ! channelAvailable (src->channelB)))
    {
        if (reason != nullptr)
            *reason = "Input channel not enabled — select the sound-card inputs in Audio Device Settings";
        return false;
    }

    return true;
}

void MainComponent::inputSourceChanged (int inputSourceId)
{
    recInputSource = JaibaInput::clampId (inputSourceId);

    if (const auto* src = JaibaInput::find (recInputSource))
    {
        inputMonitorChL.store (src->channelA, std::memory_order_relaxed);
        inputMonitorChR.store (src->channelB, std::memory_order_relaxed);
    }

    if (configManager != nullptr)
        configManager->saveRecInputSource (recInputSource);
}

void MainComponent::inputGainChanged (float gainDb)
{
    recInputGainDb = juce::jlimit (-24.0f, 24.0f, gainDb);
    inputGainLinear.store (juce::Decibels::decibelsToGain (recInputGainDb),
                           std::memory_order_relaxed);

    if (configManager != nullptr)
        configManager->saveRecInputGainDb (recInputGainDb);
}

void MainComponent::monitorChanged (bool on)
{
    // Monitor always defaults OFF; shared by the Rec and Loop tab buttons (and
    // force-disabled when entering G-pad transfer mode).
    monitorActive.store (on, std::memory_order_relaxed);
    sampleCard.setRecMonitorOn (on);
}

void MainComponent::monitorRouteChanged (int routeId)
{
    recMonitorRoute = JaibaMonitor::clampId (routeId);
    monitorRouteId.store (recMonitorRoute, std::memory_order_relaxed);
    sampleCard.setRecMonitorRoute (recMonitorRoute);

    if (configManager != nullptr)
        configManager->saveRecMonitorRoute (recMonitorRoute);
}

void MainComponent::monitorVolumeChanged (float volume)
{
    recMonitorVolume = juce::jlimit (0.0f, 1.0f, volume);
    monitorVolume.store (recMonitorVolume, std::memory_order_relaxed);
    sampleCard.setRecMonitorVolume (recMonitorVolume);

    if (configManager != nullptr)
        configManager->saveRecMonitorVolume (recMonitorVolume);
}

//==============================================================================
// Looper tab (single stereo loop track) + per-bank temp/named loop library

juce::File MainComponent::ensureBankLooperKitFile (int bankIdx)
{
    if (bankIdx < 0 || bankIdx >= GjmManager::kNumBanks)
        return {};

    auto& bank = gjmManager.banks[bankIdx];
    if (bank.kitFilePath.isNotEmpty())
        return juce::File (bank.kitFilePath);

    juce::File dir;
    if (! gjmManager.isUntitled
        && gjmManager.gjmFile != juce::File{}
        && gjmManager.gjmFile.getParentDirectory().isDirectory())
    {
        dir = gjmManager.gjmFile.getParentDirectory();
    }
    else if (configManager != nullptr)
    {
        const auto folder = configManager->getLastKitFolder();
        if (folder.isNotEmpty() && juce::File (folder).isDirectory())
            dir = juce::File (folder);
    }

    if (dir == juce::File{} || ! dir.isDirectory())
        dir = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    const juce::String stem = "kit-" + juce::String (bankIdx + 1).paddedLeft ('0', 3);
    juce::File kit = dir.getChildFile (stem + ".jai");
    int suffix = 2;
    while (kit.existsAsFile())
        kit = dir.getChildFile (stem + "-" + juce::String (suffix++) + ".jai");

    bank.kitFilePath = kit.getFullPathName();
    bank.displayName = kit.getFileNameWithoutExtension();

    if (configManager != nullptr)
        configManager->saveLastKitFolder (dir.getFullPathName());

    if (! gjmManager.isUntitled && gjmManager.gjmFile.existsAsFile())
        gjmManager.saveManifest (gjmManager.gjmFile);

    return kit;
}

bool MainComponent::writeBankLooperMetadata (int bankIdx)
{
    if (bankIdx < 0 || bankIdx >= GjmManager::kNumBanks)
        return false;

    auto kitFile = ensureBankLooperKitFile (bankIdx);
    if (kitFile == juce::File{})
        return false;

    auto& bank = gjmManager.banks[bankIdx];

    std::unique_ptr<juce::XmlElement> root;
    if (kitFile.existsAsFile())
    {
        auto parsed = juce::XmlDocument::parse (kitFile);
        if (parsed != nullptr
            && (parsed->hasTagName ("JaibaKit") || parsed->hasTagName ("JaivaKit")))
            root.reset (parsed.release());
    }

    if (root == nullptr)
    {
        // No kit file yet — create a minimal one carrying the current pads so
        // loading the bank later does not lose them.
        root = std::make_unique<juce::XmlElement> ("JaibaKit");
        root->setAttribute ("version", 1);
        root->setAttribute ("savedDate", juce::Time::getCurrentTime().toString (true, true));

        if (bankIdx == gjmManager.activeBank)
        {
            for (int i = 0; i < 16; ++i)
            {
                auto* padEl = root->createNewChildElement ("Pad");
                padEl->setAttribute ("index", i);
                padManager.padSettings[i].saveToXml (*padEl);
            }
            auto* seqEl = root->createNewChildElement ("Sequencer");
            seqPattern.saveToXml (*seqEl);
        }
        else
        {
            for (int i = 0; i < 16; ++i)
            {
                auto* padEl = root->createNewChildElement ("Pad");
                padEl->setAttribute ("index", i);
                bank.pads[i].saveToXml (*padEl);
            }
        }
    }

    for (int i = root->getNumChildElements(); --i >= 0;)
    {
        auto* child = root->getChildElement (i);
        if (child != nullptr && child->getTagName() == "Looper")
            root->removeChildElement (child, true);
    }

    bank.looper.saveToXml (*root);

    const bool ok = root->writeTo (kitFile);
    if (ok && ! gjmManager.isUntitled && gjmManager.gjmFile.existsAsFile())
        gjmManager.saveManifest (gjmManager.gjmFile);

    return ok;
}

void MainComponent::saveLooperTempSnapshot (const juce::AudioBuffer<float>& snapshot,
                                            double sr, int bankIdx, int sourceMode,
                                            double bpm)
{
    std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks> snapshots;
    if (snapshot.getNumSamples() > 0)
        snapshots[0].makeCopyOf (snapshot);
    saveLooperTempSnapshots (snapshots, sr, bankIdx, sourceMode, bpm);
}

void MainComponent::saveLooperTempSnapshots (
    const std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks>& snapshots,
    double sr, int bankIdx, int sourceMode, double bpm)
{
    bankIdx = juce::jlimit (0, GjmManager::kNumBanks - 1, bankIdx);
    if (sr <= 0.0)
        return;

    auto kitFile = ensureBankLooperKitFile (bankIdx);
    if (kitFile == juce::File{})
        return;

    auto loopsDir = kitFile.getParentDirectory().getChildFile ("loops");
    if (! loopsDir.isDirectory())
        loopsDir.createDirectory();

    const juce::String stem = kitFile.getFileNameWithoutExtension();
    LooperClipInfo info;
    info.name       = "Working loop";
    info.sourceMode = sourceMode;
    info.bpm        = bpm;
    info.trackCount = looperEngine.getNumTracks() >= 4 ? 4 : 1;

    std::array<juce::File, LooperEngine::kNumTracks> destFiles;
    std::array<bool, LooperEngine::kNumTracks> hasAudio {};
    int anyTracks = 0;

    for (int t = 0; t < LooperEngine::kNumTracks; ++t)
    {
        const auto& snap = snapshots[(size_t) t];
        destFiles[(size_t) t] = loopsDir.getChildFile (
            stem + "_temp_track-" + juce::String (t + 1) + ".wav");

        hasAudio[(size_t) t] = snap.getNumSamples() > 0 && snap.getNumChannels() > 0;
        if (! hasAudio[(size_t) t])
            continue;

        auto& ti = info.tracks[(size_t) t];
        ti.file       = looperRelativePath (destFiles[(size_t) t], kitFile);
        ti.numSamples = snap.getNumSamples();
        ti.sampleRate = sr;
        ti.bpm        = looperTrackBpm[(size_t) t] > 0.0
                            ? looperTrackBpm[(size_t) t] : bpm;
        ti.volume     = t < looperEngine.getNumTracks() ? looperEngine.getVolume (t) : 1.0f;
        ti.feedback   = t < looperEngine.getNumTracks() ? looperEngine.getFeedback (t) : 1.0f;
        ti.reverse    = t < looperEngine.getNumTracks() && looperEngine.isReverse (t);
        ++anyTracks;
    }

    if (anyTracks > 0)
    {
        info.normaliseLegacyTrack();
        info.trackCount = info.trackCount == 4 ? 4 : 1;
    }

    // Write the WAVs on the background thread; metadata is published back on
    // the message thread by callAsync.  A token drops stale completions.
    const auto legacyTemp = loopsDir.getChildFile (stem + "_temp.wav");
    const int token = ++looperTempSaveToken;
    auto safeThis = juce::Component::SafePointer<MainComponent> (this);

    backgroundThreads.addJob ([safeThis, token, bankIdx, sr, anyTracks,
                               info, snapshots, destFiles, hasAudio, legacyTemp] () mutable
    {
        bool ok = true;
        for (int t = 0; t < LooperEngine::kNumTracks; ++t)
        {
            if (hasAudio[(size_t) t])
            {
                if (! LooperStorage::writeWav (destFiles[(size_t) t],
                                               snapshots[(size_t) t], sr))
                {
                    ok = false;
                    break;
                }
            }
            else if (destFiles[(size_t) t].existsAsFile())
            {
                destFiles[(size_t) t].deleteFile();
            }
        }
        if (legacyTemp.existsAsFile())
            legacyTemp.deleteFile();

        juce::MessageManager::callAsync ([safeThis, token, bankIdx, anyTracks, info, ok]()
        {
            if (safeThis == nullptr)
                return;
            auto* self = safeThis.getComponent();
            if (token != self->looperTempSaveToken)
                return;
            if (! ok)
            {
                self->sampleCard.showTrimToast ("Could not save working loop", true);
                return;
            }

            auto& bank = self->gjmManager.banks[bankIdx];
            if (anyTracks == 0)
            {
                bank.looper.hasTemp = false;
                bank.looper.tempLoop = {};
                if (bank.looper.activeKind == LooperBankState::kActiveTemp)
                    bank.looper.activeKind =
                        (bank.looper.selectedLoop >= 0
                         && bank.looper.selectedLoop < (int) bank.looper.loops.size())
                            ? LooperBankState::kActiveNamed
                            : LooperBankState::kActiveNone;
                if (self->looperLiveBank == bankIdx
                    && self->looperLiveKind == LooperBankState::kActiveTemp)
                {
                    self->looperLiveBank = -1;
                    self->looperLiveKind = 0;
                    self->looperLiveNamedIndex = -1;
                    self->looperEngine.clearAllUndoHistory();
                }
            }
            else
            {
                bank.looper.hasTemp    = true;
                bank.looper.tempLoop   = info;
                bank.looper.activeKind = LooperBankState::kActiveTemp;
                self->looperLiveBank       = bankIdx;
                self->looperLiveKind       = LooperBankState::kActiveTemp;
                self->looperLiveNamedIndex = -1;
            }
            self->writeBankLooperMetadata (bankIdx);
            self->updateLooperUi();
        });
    });
}

void MainComponent::saveLooperTempForTake (const juce::AudioBuffer<float>& snapshot, double sr)
{
    std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks> snapshots;
    if (snapshot.getNumSamples() > 0)
        snapshots[0].makeCopyOf (snapshot);
    saveLooperTempSnapshots (snapshots, sr, looperRecordingBank,
                             looperSourceMode.load (std::memory_order_relaxed),
                             looperDetectedBpm.load (std::memory_order_relaxed));
}

void MainComponent::saveLooperTempForTake (
    const std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks>& snapshots, double sr)
{
    saveLooperTempSnapshots (snapshots, sr, looperRecordingBank,
                             looperSourceMode.load (std::memory_order_relaxed),
                             looperDetectedBpm.load (std::memory_order_relaxed));
}

void MainComponent::saveLooperTempFromEngine (int bankIdx, double bpm)
{
    std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks> snapshots;
    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
        looperEngine.copyLoopStereo (t, snapshots[(size_t) t]);
    saveLooperTempSnapshots (snapshots, looperEngine.getSampleRate(), bankIdx,
                             looperSourceMode.load (std::memory_order_relaxed), bpm);
}

void MainComponent::clearLooperUndoHistory()
{
    looperEngine.clearAllUndoHistory();
    looperUndoStack.clear();
    looperOverdubBaseline.setSize (0, 0);
    looperOverdubBaselineBpm = 0.0;
    looperOverdubBaselineValid = false;
}

void MainComponent::pushLooperUndoBaseline()
{
    // Overdub undo is owned by LooperEngine per track; kept for legacy call sites.
}

void MainComponent::clearLiveLooperInfo()
{
    looperLiveBank       = -1;
    looperLiveKind       = 0;
    looperLiveNamedIndex = -1;
    clearLooperUndoHistory();
}

juce::String MainComponent::looperRelativePath (const juce::File& file, const juce::File& kitFile) const
{
    if (file == juce::File{}) return {};
    if (kitFile == juce::File{}) return file.getFullPathName();
    const auto rel = file.getRelativePathFrom (kitFile.getParentDirectory());
    return rel.startsWith ("..") ? file.getFullPathName() : rel;
}

juce::File MainComponent::looperResolvePath (const juce::String& path, const juce::File& kitFile) const
{
    if (path.isEmpty()) return {};
    juce::File f (path);
    if (juce::File::isAbsolutePath (path)) return f;
    if (kitFile != juce::File{})
        return kitFile.getParentDirectory().getChildFile (path);
    return f;
}

bool MainComponent::isLooperTransportIdle() const noexcept
{
    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        const int st = looperEngine.getState (t);
        const int rq = looperEngine.getRequestedState (t);
        if (st == LooperEngine::Recording || st == LooperEngine::Playing
            || st == LooperEngine::Overdubbing
            || rq == LooperEngine::Recording || rq == LooperEngine::Playing
            || rq == LooperEngine::Overdubbing)
            return false;
    }
    return true;
}

int MainComponent::getLooperMasterTrack() const noexcept
{
    if (looperSelectedTrack >= 0 && looperSelectedTrack < looperEngine.getNumTracks())
    {
        const int st = looperEngine.getState (looperSelectedTrack);
        if (st == LooperEngine::Recording || st == LooperEngine::Playing
            || st == LooperEngine::Overdubbing)
            return looperSelectedTrack;
    }
    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        const int st = looperEngine.getState (t);
        if (st == LooperEngine::Recording || st == LooperEngine::Playing
            || st == LooperEngine::Overdubbing)
            return t;
    }
    return juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                         looperSelectedTrack);
}

void MainComponent::recomputeLooperPeaks (int track)
{
    if (track < 0 || track >= LooperEngine::kNumTracks)
        return;

    const int trackState = looperEngine.getState (track);
    if (trackState == LooperEngine::Recording || trackState == LooperEngine::Overdubbing
        || looperEngine.isClearRequested (track)
        || looperEngine.isReplacementPending (track))
        return; // keep dirty; retry on a later UI tick

    juce::AudioBuffer<float> buf;
    looperEngine.copyLoopStereo (track, buf);
    const int len = buf.getNumSamples();
    const double sr = looperEngine.getSampleRate();
    std::vector<WaveformPeakBin> peaks;

    constexpr int kNumBins = 2048;
    if (len > 0 && sr > 0.0 && buf.getNumChannels() >= 2)
    {
        peaks.assign ((size_t) kNumBins, WaveformPeakBin{});
        const float* l = buf.getReadPointer (0);
        const float* r = buf.getReadPointer (buf.getNumChannels() > 1 ? 1 : 0);
        for (int b = 0; b < kNumBins; ++b)
        {
            const int i0 = (int) ((juce::int64) b * len / kNumBins);
            const int i1 = juce::jmax (i0 + 1, (int) ((juce::int64) (b + 1) * len / kNumBins));
            float mnL = 1.0f, mxL = -1.0f, mnR = 1.0f, mxR = -1.0f;
            for (int i = i0; i < juce::jmin (i1, len); ++i)
            {
                mnL = juce::jmin (mnL, l[i]); mxL = juce::jmax (mxL, l[i]);
                mnR = juce::jmin (mnR, r[i]); mxR = juce::jmax (mxR, r[i]);
            }
            peaks[(size_t) b] = { mnL, mxL, mnR, mxR };
        }
    }

    looperPeakBins[(size_t) track] = std::move (peaks);
    looperPeaksDirty[(size_t) track] = false;

    if (auto* lp = sampleCard.getLooperControlPanel())
        lp->setTrackWaveformPeaks (track, looperPeakBins[(size_t) track],
                                   sr > 0.0 ? (double) len / sr : 0.0);
}

void MainComponent::refreshLooperPeaksIfDirty()
{
    if (looperPeaksDirtyAll)
    {
        for (int t = 0; t < looperEngine.getNumTracks(); ++t)
            looperPeaksDirty[(size_t) t] = true;
        looperPeaksDirtyAll = false;
    }

    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        if (! looperPeaksDirty[(size_t) t])
            continue;

        const int st = looperEngine.getState (t);
        // Do not read the loop buffer while the audio thread owns it (recording
        // or overdub) or while clear/replacement is still pending.
        if (st == LooperEngine::Recording || st == LooperEngine::Overdubbing
            || looperEngine.isClearRequested (t)
            || looperEngine.isReplacementPending (t))
            continue;

        recomputeLooperPeaks (t);
    }
}

void MainComponent::loadBankLoopNow (int bankIdx)
{
    if (bankIdx < 0 || bankIdx >= GjmManager::kNumBanks)
        return;

    if (looperLoadInFlight)
    {
        looperPendingLoadBank = bankIdx;
        return;
    }

    if (! looperEngine.isPrepared()
        || ! isLooperTransportIdle())
    {
        looperPendingLoadBank = bankIdx;
        return;
    }

    gjmManager.ensureBankReady (bankIdx);
    auto& lib = gjmManager.banks[bankIdx].looper;

    const LooperClipInfo* clip = nullptr;
    int kind = 0;
    int namedIndex = -1;

    if (lib.activeKind == LooperBankState::kActiveTemp
        && lib.hasTemp && lib.tempLoop.isValid())
    {
        clip = &lib.tempLoop;
        kind = LooperBankState::kActiveTemp;
    }
    else if (lib.activeKind == LooperBankState::kActiveNamed
             && lib.selectedLoop >= 0
             && lib.selectedLoop < (int) lib.loops.size()
             && lib.loops[(size_t) lib.selectedLoop].isValid())
    {
        namedIndex = lib.selectedLoop;
        clip = &lib.loops[(size_t) namedIndex];
        kind = LooperBankState::kActiveNamed;
    }

    ++looperAnalysisToken;
    looperAnalysisPending = false;
    looperDetectedBpm.store (0.0, std::memory_order_relaxed);
    looperTempSavePending = false;

    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        looperTrackBpm[(size_t) t] = 0.0;
        looperPeaksDirty[(size_t) t] = true;
    }

    if (clip == nullptr)
    {
        // Nothing selected in this bank: clear the parked tracks.  This path is
        // only reached while the transport is idle.
        for (int t = 0; t < looperEngine.getNumTracks(); ++t)
            looperEngine.unloadLoop (t);
        clearLiveLooperInfo();
        looperPeaksDirtyAll = true;
        return;
    }

    auto kitFile = ensureBankLooperKitFile (bankIdx);

    struct LoadedTrack
    {
        juce::AudioBuffer<float> audio;
        double sourceSampleRate = 0.0;
        bool ok = false;
    };
    auto loaded = std::make_shared<std::array<LoadedTrack, LooperEngine::kNumTracks>>();
    const LooperClipInfo clipCopy = *clip;

    looperLoadInFlight = true;
    looperLoadingBank = bankIdx;
    const int token = ++looperLoadToken;
    ++looperTempSaveToken;
    auto safeThis = juce::Component::SafePointer<MainComponent> (this);

    backgroundThreads.addJob ([safeThis, token, bankIdx, kind, namedIndex, clipCopy,
                               loaded, kitFile] () mutable
    {
        // Read WAVs off the message thread.
        for (int t = 0; t < LooperEngine::kNumTracks; ++t)
        {
            auto& dst = (*loaded)[(size_t) t];
            dst.ok = false;
            const auto& ti = clipCopy.tracks[(size_t) t];
            juce::String path = ti.file;
            if (path.isEmpty() && t == 0)
                path = clipCopy.file;
            if (path.isEmpty())
                continue;
            const juce::File file = juce::File::isAbsolutePath (path)
                                        ? juce::File (path)
                                        : kitFile.getParentDirectory().getChildFile (path);
            double fileSR = ti.sampleRate > 0.0 ? ti.sampleRate : clipCopy.sampleRate;
            if (LooperStorage::readWav (file, dst.audio, fileSR))
            {
                dst.sourceSampleRate = fileSR;
                dst.ok = true;
            }
        }

        juce::MessageManager::callAsync ([safeThis, token, bankIdx, kind, namedIndex,
                                          clipCopy, loaded]()
        {
            if (safeThis == nullptr)
                return;
            auto* self = safeThis.getComponent();
            if (token != self->looperLoadToken)
                return;

            self->looperLoadInFlight = false;
            self->looperLoadingBank = -1;

            if (! self->looperEngine.isPrepared() || ! self->isLooperTransportIdle())
            {
                self->looperPendingLoadBank = bankIdx;
                return;
            }

            int loadedTracks = 0;
            for (int t = 0; t < self->looperEngine.getNumTracks(); ++t)
            {
                const auto& src = (*loaded)[(size_t) t];
                const auto& ti = clipCopy.tracks[(size_t) juce::jlimit (
                    0, LooperClipInfo::kMaxTracks - 1, t)];
                if (src.ok && src.audio.getNumSamples() > 0)
                {
                    self->looperEngine.loadLoop (t, src.audio, src.sourceSampleRate);
                    self->looperEngine.setVolume (t, ti.volume);
                    self->looperEngine.setFeedback (t, ti.feedback);
                    self->looperEngine.setReverse (t, ti.reverse);
                    self->looperTrackBpm[(size_t) t] = ti.bpm > 0.0 ? ti.bpm : clipCopy.bpm;
                    self->looperPeaksDirty[(size_t) t] = true;
                    ++loadedTracks;
                }
                else
                {
                    self->looperEngine.unloadLoop (t);
                    self->looperTrackBpm[(size_t) t] = 0.0;
                    self->looperPeaksDirty[(size_t) t] = true;
                }
            }

            if (loadedTracks == 0)
            {
                for (int t = 0; t < self->looperEngine.getNumTracks(); ++t)
                    self->looperEngine.unloadLoop (t);
                self->clearLiveLooperInfo();
                self->looperPeaksDirtyAll = true;
                self->sampleCard.showTrimToast ("Could not load loop files", true);
                self->updateLooperUi();
                return;
            }

            self->clearLooperUndoHistory();
            self->looperLiveBank       = bankIdx;
            self->looperLiveKind       = kind;
            self->looperLiveNamedIndex = namedIndex;

            double bpm = clipCopy.bpm;
            const double loopSeconds = clipCopy.numSamples > 0 && clipCopy.sampleRate > 0.0
                                           ? (double) clipCopy.numSamples / clipCopy.sampleRate : 0.0;
            bpm = LoopTempo::snapBpmToLoopLength (bpm, loopSeconds);

            if (bpm > 0.0 && std::abs (bpm - clipCopy.bpm) > 1e-9
                && bankIdx >= 0 && bankIdx < GjmManager::kNumBanks)
            {
                auto& lib2 = self->gjmManager.banks[bankIdx].looper;
                if (kind == LooperBankState::kActiveTemp)
                    lib2.tempLoop.bpm = bpm;
                else if (namedIndex >= 0 && namedIndex < (int) lib2.loops.size())
                    lib2.loops[(size_t) namedIndex].bpm = bpm;
                self->writeBankLooperMetadata (bankIdx);
            }

            self->looperDetectedBpm.store (bpm > 0.0 ? bpm : 0.0, std::memory_order_relaxed);
            for (int t = 0; t < self->looperEngine.getNumTracks(); ++t)
                if (self->looperTrackBpm[(size_t) t] <= 0.0)
                    self->looperTrackBpm[(size_t) t] =
                        self->looperDetectedBpm.load (std::memory_order_relaxed);
            if (bpm > 0.0)
                self->applyLooperTempo (bpm);

            for (int t = 0; t < self->looperEngine.getNumTracks(); ++t)
                self->looperLastRevision[(size_t) t] =
                    (int) self->looperEngine.getTakeRevision (t);
            self->looperPeaksDirtyAll = true;
            self->updateLooperUi();
        });
    });
}

void MainComponent::requestBankLoopLoad (int bankIdx)
{
    looperPendingLoadBank = bankIdx;
    processPendingLooperLoad();
}

void MainComponent::processPendingLooperLoad()
{
    if (looperPendingLoadBank < 0)
        return;
    if (looperLoadInFlight)
        return;
    if (! looperEngine.isPrepared() || ! isLooperTransportIdle())
        return;

    const int bankIdx = looperPendingLoadBank;
    looperPendingLoadBank = -1;
    loadBankLoopNow (bankIdx);
}

void MainComponent::looperStartRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    const int req   = looperEngine.getRequestedState (track);
    const int state = looperEngine.getState (track);
    if (req == LooperEngine::Recording || state == LooperEngine::Recording)
    {
        looperEngine.stopRecording (track);
        updateLooperUi();
        return;
    }

    const int mode = looperSourceMode.load (std::memory_order_relaxed);
    int validateSourceId = -1;
    if (mode == LooperSourceMode::kRecInput)
        validateSourceId = recInputSource;
    else if (LooperSourceMode::isDirectInput (mode))
        validateSourceId = LooperSourceMode::directInputId (mode);

    if (validateSourceId >= 0)
    {
        juce::String reason;
        if (! isInputSourceAvailable (validateSourceId, &reason))
        {
            sampleCard.showTrimToast (reason, true);
            return;
        }
    }

    ++looperAnalysisToken;
    looperAnalysisPending = false;
    looperDetectedBpm.store (0.0, std::memory_order_relaxed);
    looperTrackBpm[(size_t) track] = 0.0;

    looperPendingLoadBank = -1;
    if (looperLoadInFlight)
    {
        ++looperLoadToken;
        looperLoadInFlight = false;
        looperLoadingBank = -1;
    }
    ++looperTempSaveToken;
    looperRecordingBank   = gjmManager.activeBank;
    looperLiveBank        = gjmManager.activeBank;
    looperLiveKind        = LooperBankState::kActiveTemp;
    looperLiveNamedIndex  = -1;
    looperOverdubActive   = false;
    looperOverdubFinalizePending = false;
    looperStopAfterOverdubFinalize = false;
    looperTempSavePending = false;
    looperPeaksDirty[(size_t) track] = true;

    looperEngine.setTempo (recBpmAtomic.load (std::memory_order_relaxed),
                           juce::jmax (1, seqPattern.sigNum * 4
                                           / juce::jmax (1, seqPattern.sigDen)));
    looperEngine.clearUndoHistory (track);
    looperEngine.setMasterVolume (looperVolume);
    looperEngine.startRecording (track);
    updateLooperUi();
}

void MainComponent::looperStopRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    const int req   = looperEngine.getRequestedState (track);
    const int state = looperEngine.getState (track);

    if (req == LooperEngine::Recording || state == LooperEngine::Recording)
    {
        looperEngine.stopRecording (track);
        updateLooperUi();
        return;
    }

    if (state == LooperEngine::Overdubbing || req == LooperEngine::Overdubbing
        || looperEngine.isOverdubActive (track) || looperEngine.isOverdubRequested (track))
    {
        looperEngine.stopOverdub (track);
        looperEngine.stopPlayback (track);
        looperOverdubActive = false;
        updateLooperUi();
        return;
    }

    if (state == LooperEngine::Playing || req == LooperEngine::Playing)
        looperEngine.stopPlayback (track);

    updateLooperUi();
}

void MainComponent::looperPlayRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    looperPendingLoadBank = -1;
    if (looperLoadInFlight)
    {
        ++looperLoadToken;
        looperLoadInFlight = false;
        looperLoadingBank = -1;
    }
    const int state = looperEngine.getState (track);
    const int req   = looperEngine.getRequestedState (track);
    if ((state == LooperEngine::Idle || state == LooperEngine::Stopped)
        && (req == LooperEngine::Idle || req == LooperEngine::Stopped)
        && looperEngine.getLoopLengthSamples (track) > 0)
    {
        looperEngine.setTempo (recBpmAtomic.load (std::memory_order_relaxed),
                               juce::jmax (1, seqPattern.sigNum * 4
                                               / juce::jmax (1, seqPattern.sigDen)));
        looperEngine.playLoop (track);
    }

    updateLooperUi();
}

void MainComponent::looperOverdubRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    const int req   = looperEngine.getRequestedState (track);
    const int state = looperEngine.getState (track);
    if (req == LooperEngine::Recording || state == LooperEngine::Recording)
        return;

    if (state == LooperEngine::Overdubbing || req == LooperEngine::Overdubbing
        || looperEngine.isOverdubActive (track) || looperEngine.isOverdubRequested (track))
    {
        looperEngine.stopOverdub (track);
        looperOverdubActive = false;
        updateLooperUi();
        return;
    }

    if (looperEngine.getLoopLengthSamples (track) <= 0)
    {
        sampleCard.showTrimToast ("Record or Load a loop first, then Overdub", true);
        return;
    }

    looperPendingLoadBank = -1;
    if (looperLoadInFlight)
    {
        ++looperLoadToken;
        looperLoadInFlight = false;
        looperLoadingBank = -1;
    }
    looperStopAfterOverdubFinalize = false;
    looperOverdubFinalizePending = false;
    looperEngine.setTempo (recBpmAtomic.load (std::memory_order_relaxed),
                           juce::jmax (1, seqPattern.sigNum * 4
                                           / juce::jmax (1, seqPattern.sigDen)));
    looperEngine.setMasterVolume (looperVolume);
    looperEngine.startOverdub (track);
    looperOverdubActive = true;
    updateLooperUi();
}

void MainComponent::looperUndoRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    const int req   = looperEngine.getRequestedState (track);
    const int state = looperEngine.getState (track);
    if (state == LooperEngine::Recording || req == LooperEngine::Recording
        || state == LooperEngine::Overdubbing || req == LooperEngine::Overdubbing
        || looperEngine.isReplacementPending (track))
        return;

    if (! looperEngine.canUndo (track))
        return;

    if (! looperEngine.undoOverdub (track))
    {
        sampleCard.showTrimToast ("Undo is not available right now", true);
        updateLooperUi();
        return;
    }

    ++looperAnalysisToken;
    looperAnalysisPending = false;
    looperPeaksDirty[(size_t) track] = true;
    looperTempSavePending = true;
    updateLooperUi();
}

void MainComponent::looperClearRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);

    looperOverdubActive = false;
    looperOverdubFinalizePending = false;
    looperStopAfterOverdubFinalize = false;
    looperPendingLoadBank = -1;
    ++looperTempSaveToken;

    looperEngine.clearLoop (track);
    looperTrackBpm[(size_t) track] = 0.0;
    looperPeaksDirty[(size_t) track] = true;
    ++looperAnalysisToken;
    looperAnalysisPending = false;

    // The next UI timer tick persists the updated working loop once the audio
    // thread has consumed the clear request and any other track is idle.  A
    // snapshot with no remaining tracks clears the temp metadata and live info.
    looperTempSavePending = true;
}

void MainComponent::looperClearTrackRequested (int track)
{
    looperSelectedTrack = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                        track);
    looperClearRequested();
}

void MainComponent::looperClearAllRequested()
{
    looperOverdubActive = false;
    looperOverdubFinalizePending = false;
    looperStopAfterOverdubFinalize = false;
    looperPendingLoadBank = -1;
    ++looperTempSaveToken;

    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        looperEngine.clearLoop (t);
        looperTrackBpm[(size_t) t] = 0.0;
        looperPeaksDirty[(size_t) t] = true;
    }
    ++looperAnalysisToken;
    looperAnalysisPending = false;
    looperTempSavePending = true;

    sampleCard.showTrimToast ("All tracks cleared", false);
}

void MainComponent::looperTapTempoRequested()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (tapTempoCount > 0
        && (now - tapTempoTimes[(size_t) ((tapTempoCount - 1) % 5)]) > 3000)
        tapTempoCount = 0;

    tapTempoTimes[(size_t) (tapTempoCount % 5)] = now;
    ++tapTempoCount;

    const double bpm = computeTapTempoBpm();
    if (auto* lp = sampleCard.getLooperControlPanel())
    {
        lp->setTapTempoReadout (bpm);
        lp->setBpmReadout (bpm);
    }

    if (bpm > 0.0 && tapTempoCount >= 3)
        confirmTapTempo();
    else
        tapTempoTimer.startTimer (2000);
}

void MainComponent::confirmTapTempo()
{
    tapTempoTimer.stopTimer();
    const double bpm = computeTapTempoBpm();
    if (bpm <= 0.0)
        return;

    tapTempoCount = 0;
    applyLooperTempo (bpm);
    sampleCard.showTrimToast ("Tempo set to "
                                  + juce::String (recBpmAtomic.load (std::memory_order_relaxed), 1)
                                  + " BPM", false);
    updateLooperUi();
}

double MainComponent::computeTapTempoBpm() const noexcept
{
    if (tapTempoCount < 2)
        return 0.0;
    const int n = juce::jmin (tapTempoCount, 5);
    const int intervals = n - 1;
    juce::int64 sum = 0;
    for (int i = 0; i < intervals; ++i)
    {
        const int a = (tapTempoCount - n + i) % 5;
        const int b = (tapTempoCount - n + i + 1) % 5;
        sum += tapTempoTimes[(size_t) b] - tapTempoTimes[(size_t) a];
    }
    if (sum <= 0)
        return 0.0;
    const double avgMs = (double) sum / (double) intervals;
    return juce::jlimit (40.0, 240.0, 60000.0 / avgMs);
}

void MainComponent::looperBpmNudgeRequested (int delta)
{
    if (delta == 0)
        return;
    const double current = recBpmAtomic.load (std::memory_order_relaxed);
    const double bpm = juce::jlimit (40.0, 240.0, current + (double) delta);
    if (std::abs (bpm - current) > 1e-6)
    {
        applyLooperTempo (bpm);
        sampleCard.showTrimToast ("Tempo set to " + juce::String (bpm, 1) + " BPM", false);
    }
    updateLooperUi();
}

void MainComponent::looperVolumeChanged (float volume)
{
    looperVolume = juce::jlimit (0.0f, 1.0f, volume);
    looperEngine.setMasterVolume (looperVolume);
    sampleCard.setLooperVolume (looperVolume);

    if (configManager != nullptr)
        configManager->saveLooperVolume (looperVolume);
}

void MainComponent::looperSourceChanged (int mode)
{
    looperSourceMode.store (LooperSourceMode::clampMode (mode),
                            std::memory_order_relaxed);

    if (configManager != nullptr)
        configManager->saveLooperSourceMode (looperSourceMode.load (std::memory_order_relaxed));

    updateLooperUi();
}

void MainComponent::looperLoopSelected (int kind, int index)
{
    auto& lib = gjmManager.banks[gjmManager.activeBank].looper;

    if (kind == LooperBankState::kActiveTemp)
    {
        if (! lib.hasTemp)
            return;
        lib.activeKind = LooperBankState::kActiveTemp;
    }
    else if (kind == LooperBankState::kActiveNamed)
    {
        if (index < 0 || index >= (int) lib.loops.size())
            return;
        lib.selectedLoop = index;
        lib.activeKind   = LooperBankState::kActiveNamed;
    }
    else
    {
        return;
    }

    writeBankLooperMetadata (gjmManager.activeBank);

    if (isLooperTransportIdle())
        requestBankLoopLoad (gjmManager.activeBank);
    else
        looperPendingLoadBank = gjmManager.activeBank;

    updateLooperUi();
}

void MainComponent::looperStoreRequested()
{
    promptStoreLoop();
}

void MainComponent::looperLoadRequested (int kind, int index)
{
    looperLoopSelected (kind, index);
}

void MainComponent::looperDeleteRequested (int kind, int index)
{
    promptDeleteLoop (kind, index);
}

void MainComponent::promptStoreLoop()
{
    if (looperLiveKind != LooperBankState::kActiveTemp
        || looperLiveBank < 0 || looperLiveBank >= GjmManager::kNumBanks)
    {
        sampleCard.showTrimToast ("Record a new loop first, then Store it", true);
        return;
    }

    const int originBank = looperLiveBank;
    const auto& srcLib = gjmManager.banks[originBank].looper;
    const juce::String defaultName =
        "Loop " + juce::String ((int) srcLib.loops.size() + 1);

    juce::StringArray bankNames;
    for (int b = 0; b < GjmManager::kNumBanks; ++b)
    {
        const auto& bk = gjmManager.banks[b];
        const juce::String nm = bk.displayName.isNotEmpty()
                                    ? bk.displayName
                                    : "Bank " + juce::String (b + 1);
        bankNames.add ("Bank " + juce::String (b + 1) + ": " + nm);
    }

    auto* aw = new juce::AlertWindow (
        "Store loop",
        "Name this loop and choose the destination bank:",
        juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor ("name", defaultName, "Name:");
    aw->addComboBox ("bank", bankNames, "Store in:");
    if (auto* combo = aw->getComboBoxComponent ("bank"))
        combo->setSelectedItemIndex (originBank, juce::dontSendNotification);
    aw->addButton ("Store", 1);
    aw->addButton ("Cancel", 0);

    auto safeThis = juce::Component::SafePointer<MainComponent> (this);
    aw->enterModalState (true, juce::ModalCallbackFunction::create (
        [safeThis, aw] (int result)
        {
            if (result != 1 || safeThis == nullptr)
                return;

            const juce::String name = aw->getTextEditorContents ("name").trim();
            int targetBank = 0;
            if (auto* combo = aw->getComboBoxComponent ("bank"))
                targetBank = combo->getSelectedItemIndex();
            if (name.isEmpty())
                return;

            safeThis->storeCurrentLoop (name, targetBank);
        }), true);
}

void MainComponent::storeCurrentLoop (const juce::String& name, int targetBank)
{
    targetBank = juce::jlimit (0, GjmManager::kNumBanks - 1, targetBank);

    if (looperLiveKind != LooperBankState::kActiveTemp
        || looperLiveBank < 0 || looperLiveBank >= GjmManager::kNumBanks)
        return;

    auto& srcBank = gjmManager.banks[looperLiveBank];
    if (! srcBank.looper.hasTemp)
        return;

    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        const int st = looperEngine.getState (t);
        if (st == LooperEngine::Recording || st == LooperEngine::Overdubbing)
        {
            sampleCard.showTrimToast ("Stop recording/overdubbing before storing", true);
            return;
        }
    }

    ++looperTempSaveToken;
    std::array<juce::AudioBuffer<float>, LooperEngine::kNumTracks> snapshots;
    bool anyAudio = false;
    for (int t = 0; t < LooperEngine::kNumTracks; ++t)
    {
        if (t < looperEngine.getNumTracks())
            looperEngine.copyLoopStereo (t, snapshots[(size_t) t]);
        if (snapshots[(size_t) t].getNumSamples() > 0)
            anyAudio = true;
    }
    if (! anyAudio)
        return;

    auto kitFile = ensureBankLooperKitFile (targetBank);
    if (kitFile == juce::File{})
        return;

    auto loopsDir = kitFile.getParentDirectory().getChildFile ("loops");
    if (! loopsDir.isDirectory())
        loopsDir.createDirectory();

    juce::String safeName = name.toLowerCase()
                                .retainCharacters ("abcdefghijklmnopqrstuvwxyz0123456789-_ ");
    safeName = safeName.trim().replaceCharacter (' ', '_');
    if (safeName.isEmpty())
        safeName = "loop";

    const juce::String stem = kitFile.getFileNameWithoutExtension();
    const double sr = looperEngine.getSampleRate();

    int trackCount = 1;
    for (int t = 1; t < LooperEngine::kNumTracks; ++t)
        if (snapshots[(size_t) t].getNumSamples() > 0)
            trackCount = LooperEngine::kNumTracks;

    int suffix = 1;
    juce::File trackFile;
    do
    {
        trackFile = loopsDir.getChildFile (
            stem + "_loop-" + juce::String (suffix).paddedLeft ('0', 3)
            + "_track-1.wav");
        ++suffix;
    }
    while (trackFile.existsAsFile());
    suffix -= 1;

    LooperClipInfo clip;
    clip.name       = name;
    clip.sourceMode = srcBank.looper.tempLoop.sourceMode;
    clip.bpm        = srcBank.looper.tempLoop.bpm > 0.0
                          ? srcBank.looper.tempLoop.bpm
                          : looperDetectedBpm.load (std::memory_order_relaxed);
    clip.trackCount = trackCount;

    bool anyWritten = false;
    for (int t = 0; t < LooperEngine::kNumTracks; ++t)
    {
        const auto& snap = snapshots[(size_t) t];
        if (snap.getNumSamples() <= 0 || snap.getNumChannels() <= 0)
            continue;

        auto dest = loopsDir.getChildFile (
            stem + "_loop-" + juce::String (suffix).paddedLeft ('0', 3)
            + "_track-" + juce::String (t + 1) + ".wav");
        if (! LooperStorage::writeWav (dest, snap, sr))
        {
            sampleCard.showTrimToast ("Could not store loop", true);
            return;
        }

        auto& ti = clip.tracks[(size_t) t];
        ti.file       = looperRelativePath (dest, kitFile);
        ti.numSamples = snap.getNumSamples();
        ti.sampleRate = sr;
        ti.bpm        = looperTrackBpm[(size_t) t] > 0.0
                            ? looperTrackBpm[(size_t) t] : clip.bpm;
        ti.volume     = looperEngine.getVolume (t);
        ti.feedback   = looperEngine.getFeedback (t);
        ti.reverse    = looperEngine.isReverse (t);
        anyWritten = true;
    }
    if (! anyWritten)
        return;
    clip.normaliseLegacyTrack();
    clip.trackCount = trackCount;

    const int originBank = looperLiveBank;
    const juce::File oldKitFile = ensureBankLooperKitFile (originBank);
    std::vector<juce::File> oldTempFiles;
    for (const auto& ti : srcBank.looper.tempLoop.tracks)
        if (ti.file.isNotEmpty())
            oldTempFiles.push_back (looperResolvePath (ti.file, oldKitFile));
    if (srcBank.looper.tempLoop.file.isNotEmpty())
        oldTempFiles.push_back (looperResolvePath (srcBank.looper.tempLoop.file, oldKitFile));

    int newIndex = -1;
    if (targetBank == originBank)
    {
        srcBank.looper.hasTemp = false;
        srcBank.looper.tempLoop = {};
        srcBank.looper.loops.push_back (clip);
        srcBank.looper.selectedLoop = (int) srcBank.looper.loops.size() - 1;
        srcBank.looper.activeKind = LooperBankState::kActiveNamed;
        newIndex = srcBank.looper.selectedLoop;
        writeBankLooperMetadata (targetBank);
    }
    else
    {
        auto& tgt = gjmManager.banks[targetBank].looper;
        tgt.loops.push_back (clip);
        tgt.selectedLoop = (int) tgt.loops.size() - 1;
        tgt.activeKind = LooperBankState::kActiveNamed;
        newIndex = tgt.selectedLoop;
        writeBankLooperMetadata (targetBank);

        srcBank.looper.hasTemp = false;
        srcBank.looper.tempLoop = {};
        if (srcBank.looper.activeKind == LooperBankState::kActiveTemp)
            srcBank.looper.activeKind =
                (srcBank.looper.selectedLoop >= 0
                 && srcBank.looper.selectedLoop < (int) srcBank.looper.loops.size())
                    ? LooperBankState::kActiveNamed
                    : LooperBankState::kActiveNone;
        writeBankLooperMetadata (originBank);
    }

    for (const auto& f : oldTempFiles)
        if (f.existsAsFile())
            f.deleteFile();

    ++looperAnalysisToken;
    looperAnalysisPending = false;
    looperPendingLoadBank = -1;

    looperLiveBank       = targetBank;
    looperLiveKind       = LooperBankState::kActiveNamed;
    looperLiveNamedIndex = newIndex;
    looperDetectedBpm.store (clip.bpm, std::memory_order_relaxed);

    if (targetBank != gjmManager.activeBank && isLooperTransportIdle())
        looperPendingLoadBank = gjmManager.activeBank;

    updateLooperUi();
}

void MainComponent::promptDeleteLoop (int kind, int index)
{
    if (kind != LooperBankState::kActiveNamed)
        return;

    const int bankIdx = gjmManager.activeBank;
    auto& lib = gjmManager.banks[bankIdx].looper;
    if (index < 0 || index >= (int) lib.loops.size())
        return;

    const juce::String loopName = lib.loops[(size_t) index].name;

    auto* aw = new juce::AlertWindow (
        "Delete loop",
        "Delete \"" + loopName + "\" from Bank "
            + juce::String (bankIdx + 1) + "?\n\nThe audio file will be deleted.",
        juce::MessageBoxIconType::WarningIcon);
    aw->addButton ("Delete", 1);
    aw->addButton ("Cancel", 0);

    auto safeThis = juce::Component::SafePointer<MainComponent> (this);
    aw->enterModalState (true, juce::ModalCallbackFunction::create (
        [safeThis, bankIdx, index] (int result)
        {
            if (result != 1 || safeThis == nullptr)
                return;
            safeThis->deleteNamedLoop (bankIdx, index);
        }), true);
}

void MainComponent::deleteNamedLoop (int bankIdx, int index)
{
    if (bankIdx < 0 || bankIdx >= GjmManager::kNumBanks)
        return;

    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        const int st = looperEngine.getState (t);
        if (st == LooperEngine::Recording || st == LooperEngine::Overdubbing)
        {
            sampleCard.showTrimToast ("Stop recording/overdubbing before deleting", true);
            return;
        }
    }

    auto& lib = gjmManager.banks[bankIdx].looper;
    if (index < 0 || index >= (int) lib.loops.size())
        return;

    ++looperTempSaveToken;
    const auto clip = lib.loops[(size_t) index];
    const bool wasLive = (looperLiveBank == bankIdx
                          && looperLiveKind == LooperBankState::kActiveNamed
                          && looperLiveNamedIndex == index);

    lib.loops.erase (lib.loops.begin() + index);

    if (lib.selectedLoop == index)
        lib.selectedLoop = lib.loops.empty()
                               ? -1
                               : juce::jmin (index, (int) lib.loops.size() - 1);
    else if (lib.selectedLoop > index)
        --lib.selectedLoop;

    if (lib.activeKind == LooperBankState::kActiveNamed && lib.selectedLoop < 0)
        lib.activeKind = lib.hasTemp ? LooperBankState::kActiveTemp
                                     : LooperBankState::kActiveNone;

    if (wasLive)
    {
        ++looperAnalysisToken;
        looperAnalysisPending = false;
        looperDetectedBpm.store (0.0, std::memory_order_relaxed);

        if (isLooperTransportIdle())
        {
            for (int t = 0; t < looperEngine.getNumTracks(); ++t)
                looperEngine.unloadLoop (t);
        }
        else
        {
            // Never pull the loop buffers out from under the audio thread.
            looperEngine.stopAllTracks();
            looperOverdubActive = false;
        }

        clearLiveLooperInfo();
        looperPendingLoadBank = gjmManager.activeBank;
        if (bankIdx == gjmManager.activeBank
            && (lib.hasTemp
                || (lib.activeKind == LooperBankState::kActiveNamed
                    && lib.selectedLoop >= 0)))
            looperPendingLoadBank = bankIdx;
    }

    const auto kitFile = ensureBankLooperKitFile (bankIdx);
    std::vector<juce::File> files;
    for (const auto& ti : clip.tracks)
        if (ti.file.isNotEmpty())
            files.push_back (looperResolvePath (ti.file, kitFile));
    if (clip.file.isNotEmpty())
        files.push_back (looperResolvePath (clip.file, kitFile));
    for (const auto& f : files)
        if (f.existsAsFile())
            f.deleteFile();

    writeBankLooperMetadata (bankIdx);
    updateLooperUi();
}

void MainComponent::applyLooperTempo (double bpm)
{
    bpm = juce::jlimit (40.0, 240.0, bpm);

    if (std::abs (seqPattern.bpm - bpm) > 1e-6)
    {
        seqPattern.bpm = bpm;
        markSessionDirty();
    }

    auto& bank = gjmManager.banks[gjmManager.activeBank];
    if (bank.tempoGroup >= 0
        && bank.tempoGroup < (int) gjmManager.tempoSources.size())
    {
        auto& source = gjmManager.tempoSources[(size_t) bank.tempoGroup];
        if (std::abs (source.bpm - bpm) > 1e-6)
        {
            source.bpm = bpm;
            markSessionDirty();
        }
    }

    recBpmAtomic.store (bpm, std::memory_order_relaxed);
    sampleCard.setMetronomeBpm (bpm);
    publishSeqPattern();
    applyActiveTempo();
    refreshSeqTempoUI();
}

void MainComponent::updateLooperUi()
{
    monitorUseLooperInput.store (sampleCard.getActiveTab() == 5,
                                 std::memory_order_relaxed);

    processPendingLooperLoad();

    const double sr = looperEngine.getSampleRate();
    const int beatsPerBar = juce::jmax (1, seqPattern.sigNum * 4 / juce::jmax (1, seqPattern.sigDen));
    looperEngine.setTempo (recBpmAtomic.load (std::memory_order_relaxed), beatsPerBar);

    // A tempo drop can make a previously-valid fixed bar length exceed the
    // 120 s cap; reset it to Auto with a single warning rather than silently
    // truncating the eventual take.
    {
        bool warned = false;
        for (int t = 0; t < looperEngine.getNumTracks(); ++t)
        {
            const int bars = looperEngine.getLoopLengthBars (t);
            if (bars > 0 && looperEngine.fixedLengthExceedsMax (bars))
            {
                looperEngine.setLoopLengthBars (t, 0);
                warned = true;
            }
        }
        if (warned)
            sampleCard.showTrimToast ("Loop length now exceeds 120 s; reset to Auto", true);
    }

    // Load/save pending replacement only after the audio thread has consumed it.
    if (looperTempSavePending && looperEngine.isPrepared())
    {
        bool pendingReplacement = false;
        for (int t = 0; t < looperEngine.getNumTracks(); ++t)
        {
            if (looperEngine.isReplacementPending (t)
                || looperEngine.isClearRequested (t))
                pendingReplacement = true;
            const int st = looperEngine.getState (t);
            if (st == LooperEngine::Recording || st == LooperEngine::Overdubbing)
                pendingReplacement = true;
        }

        if (! pendingReplacement)
        {
            const int ownerBank = (looperLiveBank >= 0 && looperLiveBank < GjmManager::kNumBanks)
                                      ? looperLiveBank : gjmManager.activeBank;
            saveLooperTempFromEngine (ownerBank, looperDetectedBpm.load (std::memory_order_relaxed));
            looperTempSavePending = false;
            looperPeaksDirtyAll = true;
        }
    }

    // Detect per-track take revisions; schedule temp save + BPM analysis.
    int analyzeTrack = -1;
    for (int t = 0; t < looperEngine.getNumTracks(); ++t)
    {
        const int rev = (int) looperEngine.getTakeRevision (t);
        if (rev == looperLastRevision[(size_t) t])
            continue;
        looperLastRevision[(size_t) t] = rev;
        looperPeaksDirty[(size_t) t] = true;
        const int state = looperEngine.getState (t);
        const int len = looperEngine.getLoopLengthSamples (t);
        if (len > 0 && sr > 0.0 && state != LooperEngine::Recording)
        {
            if (analyzeTrack < 0 || t == looperSelectedTrack)
                analyzeTrack = t;
            looperTempSavePending = true;
        }
    }

    if (looperTempSavePending && looperEngine.isPrepared())
    {
        bool pendingReplacement = false;
        for (int t = 0; t < looperEngine.getNumTracks(); ++t)
        {
            if (looperEngine.isReplacementPending (t)
                || looperEngine.isClearRequested (t))
                pendingReplacement = true;
            const int st = looperEngine.getState (t);
            if (st == LooperEngine::Recording || st == LooperEngine::Overdubbing)
                pendingReplacement = true;
        }
        if (! pendingReplacement)
        {
            const int ownerBank = (looperLiveBank >= 0 && looperLiveBank < GjmManager::kNumBanks)
                                      ? looperLiveBank : gjmManager.activeBank;
            saveLooperTempFromEngine (ownerBank, looperDetectedBpm.load (std::memory_order_relaxed));
            looperTempSavePending = false;
            looperPeaksDirtyAll = true;
        }
    }

    // Recompute selected/all dirty loop waveform peaks on the message thread.
    refreshLooperPeaksIfDirty();

    // Launch one background BPM analysis for the changed/selected track.
    if (analyzeTrack >= 0 && sr > 0.0)
    {
        const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1), analyzeTrack);
        juce::AudioBuffer<float> snap;
        looperEngine.copyLoopStereo (track, snap);
        if (snap.getNumSamples() > 0)
        {
            auto mono = std::make_shared<std::vector<float>>();
            mono->resize ((size_t) snap.getNumSamples(), 0.0f);
            const float* l = snap.getReadPointer (0);
            const float* r = snap.getNumChannels() > 1 ? snap.getReadPointer (1) : l;
            for (int i = 0; i < snap.getNumSamples(); ++i)
                (*mono)[(size_t) i] = 0.5f * (l[i] + r[i]);

            const int ownerBank = (looperLiveBank >= 0 && looperLiveBank < GjmManager::kNumBanks)
                                      ? looperLiveBank : gjmManager.activeBank;
            const int token = ++looperAnalysisToken;
            looperAnalysisPending = true;
            auto safeThis = juce::Component::SafePointer<MainComponent> (this);
            backgroundThreads.addJob ([safeThis, mono, sr, token, track, ownerBank]() mutable
            {
                const double bpm = LoopTempo::snapBpmToLoopLength (
                    LoopTempo::estimateBpm (
                        mono->empty() ? nullptr : mono->data(),
                        (int) mono->size(), sr),
                    (double) mono->size() / sr);

                juce::MessageManager::callAsync ([safeThis, bpm, token, track, ownerBank]()
                {
                    if (safeThis == nullptr) return;
                    auto* self = safeThis.getComponent();
                    if (token != self->looperAnalysisToken) return;

                    self->looperAnalysisPending = false;
                    self->looperDetectedBpm.store (bpm, std::memory_order_relaxed);
                    self->looperTrackBpm[(size_t) track] = bpm;

                    if (bpm > 0.0)
                    {
                        if (ownerBank >= 0 && ownerBank < GjmManager::kNumBanks)
                        {
                            auto& bank = self->gjmManager.banks[ownerBank];
                            if (bank.looper.hasTemp)
                            {
                                bank.looper.tempLoop.bpm = bpm;
                                if (track >= 0 && track < LooperClipInfo::kMaxTracks)
                                    bank.looper.tempLoop.tracks[(size_t) track].bpm = bpm;
                                self->writeBankLooperMetadata (ownerBank);
                            }
                        }
                        self->applyLooperTempo (bpm);
                    }
                    else
                    {
                        self->sampleCard.showTrimToast (
                            "Loop ready - tempo not detected", true);
                    }
                    self->updateLooperUi();
                });
            });
        }
    }

    // Push all track states to the panel.
    const int selected = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                       looperSelectedTrack);
    looperSelectedTrack = selected;

    std::array<LooperTrackUi, LooperControlPanel::kNumTracks> trackUi {};
    for (int t = 0; t < LooperControlPanel::kNumTracks; ++t)
    {
        auto& ui = trackUi[(size_t) t];
        if (t < looperEngine.getNumTracks())
        {
            const int st = looperEngine.getState (t);
            const int len = looperEngine.getLoopLengthSamples (t);
            ui.state = st;
            ui.hasLoop = len > 0;
            ui.seconds = sr > 0.0 ? (double) len / sr : 0.0;
            ui.recSeconds = sr > 0.0 ? (double) looperEngine.getRecordedSamples (t) / sr : 0.0;
            if (st == LooperEngine::Recording)
                ui.progress = juce::jlimit (0.0f, 1.0f,
                    (float) ((double) looperEngine.getRecordedSamples (t)
                             / (looperEngine.getMaxLoopSeconds() * sr)));
            else if ((st == LooperEngine::Playing || st == LooperEngine::Overdubbing) && len > 0)
                ui.progress = juce::jlimit (0.0f, 1.0f,
                    (float) ((double) looperEngine.getPlayheadSamples (t) / (double) len));
            ui.volume = looperEngine.getVolume (t);
            ui.feedback = looperEngine.getFeedback (t);
            ui.reverse = looperEngine.isReverse (t);
            ui.bars = looperEngine.getLoopLengthBars (t);
        }
    }
    if (auto* lp = sampleCard.getLooperControlPanel())
        lp->setTrackUi (trackUi, selected);

    // Push active bank's loop library.
    {
        const int activeBank = gjmManager.activeBank;
        const auto& bank = gjmManager.banks[activeBank];
        const auto& lib  = bank.looper;
        const bool liveIsActive = (looperLiveBank == activeBank);

        std::vector<LooperListItem> items;
        int activeRow = -1;

        if (lib.hasTemp && lib.tempLoop.isValid())
        {
            LooperListItem item;
            item.kind    = LooperBankState::kActiveTemp;
            item.index   = -1;
            item.name    = "Working loop (unsaved)";
            item.seconds = lib.tempLoop.numSamples > 0 && lib.tempLoop.sampleRate > 0.0
                               ? (double) lib.tempLoop.numSamples / lib.tempLoop.sampleRate : 0.0;
            item.bpm     = lib.tempLoop.bpm;
            item.active  = liveIsActive
                           && looperLiveKind == LooperBankState::kActiveTemp;
            item.trackCount = lib.tempLoop.trackCount;
            if (item.active)
                activeRow = (int) items.size();
            items.push_back (item);
        }

        for (int i = 0; i < (int) lib.loops.size(); ++i)
        {
            const auto& c = lib.loops[(size_t) i];
            LooperListItem item;
            item.kind    = LooperBankState::kActiveNamed;
            item.index   = i;
            item.name    = c.name;
            item.seconds = c.numSamples > 0 && c.sampleRate > 0.0
                               ? (double) c.numSamples / c.sampleRate : 0.0;
            item.bpm     = c.bpm;
            item.active  = liveIsActive
                           && looperLiveKind == LooperBankState::kActiveNamed
                           && looperLiveNamedIndex == i;
            item.trackCount = c.trackCount;
            if (item.active)
                activeRow = (int) items.size();
            items.push_back (item);
        }

        const juce::String bankLabel =
            "Bank " + juce::String (activeBank + 1)
            + (bank.displayName.isNotEmpty()
                   ? " - " + bank.displayName
                   : juce::String{});
        const int selState = looperEngine.getState (selected);
        const int selReq = looperEngine.getRequestedState (selected);
        const bool selRecording = selState == LooperEngine::Recording
                                  || selReq == LooperEngine::Recording;
        const bool selOverdubbing = selState == LooperEngine::Overdubbing
                                    || selReq == LooperEngine::Overdubbing
                                    || looperEngine.isOverdubActive (selected);
        bool anyTrackBusy = false;
        for (int t = 0; t < looperEngine.getNumTracks(); ++t)
        {
            const int st = looperEngine.getState (t);
            const int rq = looperEngine.getRequestedState (t);
            if (st == LooperEngine::Recording || st == LooperEngine::Overdubbing
                || rq == LooperEngine::Recording || rq == LooperEngine::Overdubbing)
                anyTrackBusy = true;
        }
        const bool storeEnabled =
            ! anyTrackBusy
            && looperLiveKind == LooperBankState::kActiveTemp
            && looperLiveBank >= 0;
        sampleCard.setLooperLibrary (bankLabel, items, activeRow, storeEnabled);
    }

    if (sr <= 0.0)
        return;

    const int selState = looperEngine.getState (selected);
    const int selReq = looperEngine.getRequestedState (selected);
    const bool recording = selState == LooperEngine::Recording;
    const bool overdubbing = selState == LooperEngine::Overdubbing
                             || selReq == LooperEngine::Overdubbing
                             || looperEngine.isOverdubActive (selected);
    const bool playing = selState == LooperEngine::Playing || selState == LooperEngine::Overdubbing;
    const int loopLen = looperEngine.getLoopLengthSamples (selected);
    const bool hasLoop = loopLen > 0;
    const double recSeconds = (double) looperEngine.getRecordedSamples (selected) / sr;
    const double loopSeconds = (double) loopLen / sr;

    double progress = 0.0;
    if (recording)
        progress = recSeconds / juce::jmax (1.0, looperEngine.getMaxLoopSeconds());
    else if (playing && loopLen > 0)
        progress = (double) looperEngine.getPlayheadSamples (selected) / (double) loopLen;

    const auto* recSrc = JaibaInput::find (recInputSource);
    const juce::String recName = recSrc != nullptr ? juce::String (recSrc->label) : "--";
    const int mode = looperSourceMode.load (std::memory_order_relaxed);

    juce::String inputName;
    if (mode == LooperSourceMode::kSamplerMix)
        inputName = "Sampler mix";
    else if (mode == LooperSourceMode::kBoth)
        inputName = recName + " + Sampler";
    else if (LooperSourceMode::isDirectInput (mode))
    {
        const auto* src = JaibaInput::find (LooperSourceMode::directInputId (mode));
        inputName = src != nullptr ? juce::String (src->label) : "--";
    }
    else
        inputName = recName;

    sampleCard.setLooperStatus (recording, overdubbing, playing, hasLoop,
                                looperAnalysisPending,
                                recSeconds, loopSeconds,
                                looperDetectedBpm.load (std::memory_order_relaxed),
                                progress, inputName);

    const bool undoAvailable = looperEngine.canUndo (selected)
                               && ! recording && ! overdubbing
                               && ! looperEngine.isReplacementPending (selected);
    sampleCard.setLooperUndoAvailable (undoAvailable);

    // Mirror master volume, quantize/count-in and Looper MIDI config into the panel.
    if (auto* lp = sampleCard.getLooperControlPanel())
    {
        lp->setVolume (looperVolume);
        lp->setQuantizeMode (looperQuantizeModePref);
        lp->setQuantizeEnabled (looperEngine.getQuantizeMode() != LooperEngine::QuantizeMode::Off);
        lp->setCountInEnabled (looperEngine.isCountInEnabled());
        lp->setLooperMidiChannel (looperMidiChannel);
        lp->setKnobHubLooperMode (knobHubLooperMode);
    }
}

void MainComponent::looperTrackSelected (int track)
{
    looperSelectedTrack = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1), track);
    updateLooperUi();
}

void MainComponent::looperFeedbackChanged (float feedback)
{
    const int track = juce::jlimit (0, looperEngine.getNumTracks() - 1, looperSelectedTrack);
    looperEngine.setFeedback (track, feedback);
    if (looperLiveBank >= 0 && looperLiveBank < GjmManager::kNumBanks
        && looperLiveKind == LooperBankState::kActiveTemp)
    {
        auto& ti = gjmManager.banks[looperLiveBank].looper.tempLoop.tracks[
            (size_t) juce::jlimit (0, LooperEngine::kNumTracks - 1, track)];
        ti.feedback = feedback;
        writeBankLooperMetadata (looperLiveBank);
    }
}

void MainComponent::looperReverseRequested (bool reverse)
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    looperTrackReverseChanged (track, reverse);
}

void MainComponent::looperDoubleLengthRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    if (looperEngine.doubleLength (track))
    {
        looperTempSavePending = true;
        looperPeaksDirty[(size_t) track] = true;
        updateLooperUi();
    }
    else
    {
        sampleCard.showTrimToast ("Length change is not available right now", true);
        updateLooperUi();
    }
}

void MainComponent::looperHalfLengthRequested()
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);
    if (looperEngine.halfLength (track))
    {
        looperTempSavePending = true;
        looperPeaksDirty[(size_t) track] = true;
        updateLooperUi();
    }
    else
    {
        sampleCard.showTrimToast ("Length change is not available right now", true);
        updateLooperUi();
    }
}

void MainComponent::looperQuantizeChanged (bool enabled)
{
    if (! enabled)
    {
        const int cur = (int) looperEngine.getQuantizeMode();
        if (cur >= 1 && cur <= 3)
            looperQuantizeModePref = cur;
    }
    looperEngine.setQuantizeMode (enabled
                                      ? (LooperEngine::QuantizeMode) looperQuantizeModePref
                                      : LooperEngine::QuantizeMode::Off);
    if (configManager != nullptr)
    {
        configManager->saveLooperQuantize (enabled);
        configManager->saveLooperQuantizeMode (looperQuantizeModePref);
    }
    updateLooperUi();
}

void MainComponent::looperQuantizeModeChanged (int mode)
{
    looperQuantizeModePref = juce::jlimit (1, 3, mode);
    if (looperEngine.getQuantizeMode() != LooperEngine::QuantizeMode::Off)
        looperEngine.setQuantizeMode ((LooperEngine::QuantizeMode) looperQuantizeModePref);
    if (configManager != nullptr)
    {
        configManager->saveLooperQuantizeMode (looperQuantizeModePref);
        configManager->saveLooperQuantize (
            looperEngine.getQuantizeMode() != LooperEngine::QuantizeMode::Off);
    }
    updateLooperUi();
}

void MainComponent::looperCountInChanged (bool enabled)
{
    looperEngine.setCountInEnabled (enabled);
    if (configManager != nullptr)
        configManager->saveLooperCountIn (enabled);
    updateLooperUi();
}

void MainComponent::looperLengthBarsChanged (int bars)
{
    const int track = juce::jlimit (0, juce::jmax (0, looperEngine.getNumTracks() - 1),
                                    looperSelectedTrack);

    // Reject bar lengths that would exceed the 120 s hard cap at the current
    // tempo instead of silently clamping the take to the buffer limit.
    if (bars > 0 && looperEngine.fixedLengthExceedsMax (bars))
    {
        sampleCard.showTrimToast ("Loop length exceeds 120 s at this tempo; kept Auto", true);
        bars = 0;
    }

    looperEngine.setLoopLengthBars (track, bars);
    updateLooperUi();
}

void MainComponent::looperTrackRecordRequested (int track)
{
    looperTrackSelected (track);
    looperStartRequested();
}

void MainComponent::looperTrackOverdubRequested (int track)
{
    looperTrackSelected (track);
    looperOverdubRequested();
}

void MainComponent::looperTrackPlayRequested (int track)
{
    looperTrackSelected (track);
    looperPlayRequested();
}

void MainComponent::looperTrackStopRequested (int track)
{
    looperTrackSelected (track);
    looperStopRequested();
}

void MainComponent::looperTrackVolumeChanged (int track, float volume)
{
    track = juce::jlimit (0, looperEngine.getNumTracks() - 1, track);
    looperEngine.setVolume (track, volume);
    if (looperLiveBank >= 0 && looperLiveBank < GjmManager::kNumBanks
        && looperLiveKind == LooperBankState::kActiveTemp)
    {
        auto& ti = gjmManager.banks[looperLiveBank].looper.tempLoop.tracks[
            (size_t) juce::jlimit (0, LooperEngine::kNumTracks - 1, track)];
        ti.volume = volume;
        writeBankLooperMetadata (looperLiveBank);
    }
}

void MainComponent::looperTrackFeedbackChanged (int track, float feedback)
{
    track = juce::jlimit (0, looperEngine.getNumTracks() - 1, track);
    looperEngine.setFeedback (track, feedback);
    if (looperLiveBank >= 0 && looperLiveBank < GjmManager::kNumBanks
        && looperLiveKind == LooperBankState::kActiveTemp)
    {
        auto& ti = gjmManager.banks[looperLiveBank].looper.tempLoop.tracks[
            (size_t) juce::jlimit (0, LooperEngine::kNumTracks - 1, track)];
        ti.feedback = feedback;
        writeBankLooperMetadata (looperLiveBank);
    }
}

void MainComponent::looperTrackReverseChanged (int track, bool reverse)
{
    track = juce::jlimit (0, looperEngine.getNumTracks() - 1, track);
    looperEngine.setReverse (track, reverse);
    if (looperLiveBank >= 0 && looperLiveBank < GjmManager::kNumBanks
        && looperLiveKind == LooperBankState::kActiveTemp)
    {
        auto& ti = gjmManager.banks[looperLiveBank].looper.tempLoop.tracks[
            (size_t) juce::jlimit (0, LooperEngine::kNumTracks - 1, track)];
        ti.reverse = reverse;
        writeBankLooperMetadata (looperLiveBank);
    }
}

void MainComponent::looperTrackDoubleRequested (int track)
{
    looperTrackSelected (track);
    looperDoubleLengthRequested();
}

void MainComponent::looperTrackHalfRequested (int track)
{
    looperTrackSelected (track);
    looperHalfLengthRequested();
}

void MainComponent::looperMidiChannelChanged (int channel)
{
    looperMidiChannel = juce::jlimit (1, 16, channel);
    if (configManager != nullptr)
        configManager->saveLooperMidiChannel (looperMidiChannel);

    // Warn when the chosen Looper channel collides with a pad assignment.  Omni
    // (0) pads are always a collision; learn still wins over looper routing.
    bool collision = false;
    for (int i = 0; i < PadManager::kMaxPads && ! collision; ++i)
    {
        const int ch = padManager.padSettings[i].midiChannel;
        if (ch == looperMidiChannel || ch == 0)
            collision = true;
    }
    for (int g = 0; g < PadManager::kNumGlobalPads && ! collision; ++g)
    {
        const int ch = padManager.globalSettings[g].midiChannel;
        if (ch == looperMidiChannel || ch == 0)
            collision = true;
    }
    if (collision)
        sampleCard.showTrimToast ("Looper CH " + juce::String (looperMidiChannel)
                                      + " is used by a pad (or omni) - pad Learn still wins",
                                  true);

    updateLooperUi();
}

void MainComponent::looperKnobModeChanged (bool looperMode)
{
    knobHubLooperMode = looperMode;
    if (configManager != nullptr)
        configManager->saveLooperKnobMode (knobHubLooperMode);
    updateLooperUi();
}

void MainComponent::handleLooperMidiMessage (const juce::MidiMessage& message)
{
    if (message.isMidiClock() || message.isActiveSense())
        return;

    auto safeThis = juce::Component::SafePointer<MainComponent> (this);

    if (message.isNoteOn())
    {
        const int note = message.getNoteNumber();
        juce::MessageManager::callAsync ([safeThis, note]()
        {
            if (safeThis == nullptr) return;
            auto* self = safeThis.getComponent();
            if (note >= 36 && note <= 39)
            {
                const int track = note - 36;
                self->looperTrackSelected (track);
                self->looperStartRequested();
            }
            else if (note >= 40 && note <= 43)
            {
                self->looperTrackSelected (note - 40);
                self->looperOverdubRequested();
            }
            else if (note >= 44 && note <= 47)
            {
                self->looperTrackSelected (note - 44);
                self->looperPlayRequested();
            }
            else if (note >= 48 && note <= 51)
            {
                self->looperTrackSelected (note - 48);
                self->looperStopRequested();
            }
            else if (note == 52) self->looperUndoRequested();
            else if (note == 53) self->looperClearRequested();
            else if (note == 54)
                self->looperReverseRequested (! self->looperEngine.isReverse (self->looperSelectedTrack));
            else if (note == 55) self->looperDoubleLengthRequested();
            else if (note == 56) self->looperHalfLengthRequested();
        });
        return;
    }

    if (message.isController())
    {
        const int cc = message.getControllerNumber();
        const int value = message.getControllerValue();
        juce::MessageManager::callAsync ([safeThis, cc, value]()
        {
            if (safeThis == nullptr) return;
            auto* self = safeThis.getComponent();
            if (cc >= 22 && cc <= 25)
            {
                const int track = cc - 22;
                self->looperEngine.setVolume (track, value / 127.0f);
                self->looperTrackVolumeChanged (track, value / 127.0f);
            }
            else if (cc == 26)
            {
                self->looperFeedbackChanged (value / 127.0f);
            }
            else if (cc == 27)
            {
                // Loop Speed is reserved for the optional resampling speed control.
            }
            else if (cc == 28)
            {
                self->looperVolumeChanged (value / 127.0f);
            }
        });
    }
}

void MainComponent::beginRecording (int inputSourceId)
{
    // RecControlPanel disables Record as soon as it is clicked; reset that state
    // first so a rejection or a cancelled drop-pad dialog leaves the tab usable.
    sampleCard.setRecordingActive (false);

    if (inputFinalizePending)
    {
        sampleCard.setRecStatus ("Saving previous take...");
        sampleCard.showTrimToast ("Still saving the previous recording", true);
        return;
    }

    // The take always lands in the bank pad whose SampleCard/Rec tab is currently
    // displayed.  G-pad transfer mode has no record button, so reject it defensively.
    if (padSelectionSource != PadSelectionSource::Bank)
    {
        sampleCard.setRecStatus ("Select a kit pad");
        sampleCard.showTrimToast ("Recording targets the selected kit pad", true);
        return;
    }

    const int targetPadIndex = padManager.selectedPadIndex;

    // Safety: recording only targets kit pads 1-16 (indices 0-15).
    if (targetPadIndex < 0 || targetPadIndex >= 16)
    {
        sampleCard.setRecStatus ("Invalid target pad");
        sampleCard.showTrimToast ("Recording targets kit pads 1-16 only", true);
        return;
    }

    juce::String reason;
    if (! isInputSourceAvailable (inputSourceId, &reason))
    {
        sampleCard.setRecStatus ("Input unavailable");
        sampleCard.showTrimToast (reason, true);
        return;
    }

    // If the target pad already has a sample, go through the same drop-pad dialog
    // flow before starting the recording.  Recording only starts if the pad is
    // actually dropped (cancelling leaves the capture UI ready).
    if (! padManager.getSettings (targetPadIndex).sampleFilePath.isEmpty())
    {
        dropTargetPadWithCallback (targetPadIndex,
            [this, inputSourceId, targetPadIndex]()
            {
                proceedWithRecording (inputSourceId, targetPadIndex);
            });
        return;
    }

    proceedWithRecording (inputSourceId, targetPadIndex);
}

void MainComponent::proceedWithRecording (int inputSourceId, int targetPadIndex)
{
    const auto* src = JaibaInput::find (inputSourceId);
    if (src == nullptr)
    {
        sampleCard.setRecordingActive (false);
        sampleCard.setRecStatus ("Input unavailable");
        return;
    }

    if (inputRecordActive.load (std::memory_order_relaxed))
        cancelInputRecording();

    auto* device = deviceManager.getCurrentAudioDevice();
    const double outSR = (device != nullptr && device->getCurrentSampleRate() > 0.0)
                             ? device->getCurrentSampleRate()
                             : pad().getSampleRate();
    if (outSR <= 0.0)
    {
        sampleCard.setRecordingActive (false);
        sampleCard.setRecStatus ("Audio device not ready");
        sampleCard.showTrimToast ("Audio device not ready", true);
        return;
    }

    recInputSource = src->id;
    inputRecordChL.store (src->channelA, std::memory_order_relaxed);
    inputRecordChR.store (src->channelB, std::memory_order_relaxed);
    inputMonitorChL.store (src->channelA, std::memory_order_relaxed);
    inputMonitorChR.store (src->channelB, std::memory_order_relaxed);
    inputRecordTargetPad = targetPadIndex;

    // ── Save snapshot of target pad settings ──────────────────────────────────
    captureSampleCardToPadSettings (padManager.selectedPadIndex);
    inputTargetSnap = padSettingsToSnapshot (padManager.getSettings (targetPadIndex));
    inputTargetSnap.startPointSeconds = 0.0;
    inputTargetSnap.endPointSeconds   = -1.0;

    // ── Choose output file path ───────────────────────────────────────────────
    {
        juce::File outDir;
        if (currentKitFile.getFullPathName().isNotEmpty())
            outDir = currentKitFile.getParentDirectory();
        else
        {
            for (int i = 0; i < PadManager::kMaxPads; ++i)
            {
                const auto& ps = padManager.getSettings (i);
                if (ps.sampleFilePath.isNotEmpty())
                {
                    outDir = juce::File (ps.sampleFilePath).getParentDirectory();
                    break;
                }
            }
        }
        if (outDir == juce::File{} || !outDir.isDirectory())
            outDir = juce::File::getSpecialLocation (juce::File::userMusicDirectory);

        for (int suffix = 1; suffix < 1000; ++suffix)
        {
            inputRecordOutputFile = outDir.getChildFile (
                juce::String::formatted ("recording-%03d.wav", suffix));
            if (! inputRecordOutputFile.existsAsFile()) break;
        }
    }

    // ── Open WAV writer — audio thread streams the selected input channels ────
    const unsigned int numRecordChannels = (unsigned int) src->numChannels();
    juce::WavAudioFormat wavFmt;
    auto* outStream = inputRecordOutputFile.createOutputStream().release();
    if (outStream == nullptr)
    {
        sampleCard.setRecordingActive (false);
        sampleCard.setRecStatus ("Could not open output file");
        sampleCard.showTrimToast ("Could not open output file", true);
        return;
    }

    auto* rawWriter = wavFmt.createWriterFor (outStream, outSR, numRecordChannels, 24, {}, 0);
    if (rawWriter == nullptr)
    {
        delete outStream;
        sampleCard.setRecordingActive (false);
        sampleCard.setRecStatus ("Could not create WAV writer");
        sampleCard.showTrimToast ("Could not create WAV writer", true);
        return;
    }

    if (! wavWriterThread.isThreadRunning())
        wavWriterThread.startThread (juce::Thread::Priority::background);

    auto* threadedWriter = new juce::AudioFormatWriter::ThreadedWriter (
        rawWriter, wavWriterThread, 65536);

    liveRecordingWaveform.begin ((int) numRecordChannels, outSR);
    inputRecordWriter.store (threadedWriter, std::memory_order_release);
    inputRecordActive.store (true,           std::memory_order_release);

    printf ("[REC] Input capture started — %s  source=%s  ch=%u  SR=%.0f  target=Pad%d\n",
            inputRecordOutputFile.getFileName().toRawUTF8(),
            src->label, numRecordChannels, outSR, targetPadIndex + 1);
    fflush (stdout);

    sampleCard.setRecordingActive (true, targetPadIndex);
    sampleCard.setRecStatus ("Recording " + juce::String (src->label)
                             + " -> Pad " + juce::String (targetPadIndex + 1));
}

void MainComponent::endRecording()
{
    if (! inputRecordActive.exchange (false, std::memory_order_acq_rel))
    {
        sampleCard.setRecordingActive (false);
        return;
    }

    printf ("[REC] Input capture stopped\n");
    fflush (stdout);

    sampleCard.setRecordingActive (false);
    sampleCard.setRecStatus ("Saving...");
    finalizeInputRecording();
}

void MainComponent::cancelInputRecording()
{
    if (! inputRecordActive.exchange (false, std::memory_order_acq_rel))
    {
        sampleCard.setRecordingActive (false);
        return;
    }

    auto* writer = inputRecordWriter.exchange (nullptr, std::memory_order_acq_rel);
    const juce::File file = inputRecordOutputFile;
    auto safeThis = juce::Component::SafePointer<MainComponent> (this);

    // Wait briefly so the audio thread can finish an in-flight write before the
    // writer is freed (same guard finalizeInputRecording() uses).
    juce::Timer::callAfterDelay (80, [safeThis, writer, file]()
    {
        auto cleanup = [writer, file]() mutable
        {
            delete writer;
            if (file.existsAsFile())
                file.deleteFile();
        };

        if (safeThis == nullptr)
        {
            cleanup();
            return;
        }

        safeThis.getComponent()->backgroundThreads.addJob (cleanup);
    });

    sampleCard.setRecordingActive (false);
    sampleCard.setRecStatus ("Recording cancelled");
    printf ("[REC] Input capture cancelled\n");
    fflush (stdout);
}

void MainComponent::finalizeInputRecording()
{
    auto* writerToClose = inputRecordWriter.exchange (nullptr, std::memory_order_acq_rel);

    const juce::File rawFile   = inputRecordOutputFile;
    const int        targetPad = inputRecordTargetPad;
    auto             targetSnap = inputTargetSnap;
    inputFinalizePending = true;

    auto safeThis = juce::Component::SafePointer<MainComponent> (this);

    // Give the audio thread a moment to finish any in-flight write, then close
    // the writer and load the take on the message thread.
    juce::Timer::callAfterDelay (80, [safeThis, writerToClose, rawFile, targetPad, targetSnap]()
    {
        if (safeThis == nullptr)
        {
            delete writerToClose;
            return;
        }

        auto* self = safeThis.getComponent();
        self->backgroundThreads.addJob ([safeThis, writerToClose, rawFile, targetPad, targetSnap]()
        {
            delete writerToClose;

            if (! rawFile.existsAsFile() || rawFile.getSize() < 200)
            {
                juce::MessageManager::callAsync ([safeThis]()
                {
                    if (safeThis == nullptr) return;
                    auto* self = safeThis.getComponent();
                    self->inputFinalizePending = false;
                    self->sampleCard.setRecStatus ("Record failed");
                    self->sampleCard.showTrimToast ("Record failed — no audio captured", true);
                });
                return;
            }

            juce::MessageManager::callAsync ([safeThis, rawFile, targetPad, targetSnap]()
            {
                if (safeThis == nullptr) return;
                auto* self = safeThis.getComponent();

                self->inputFinalizePending = false;

                // Safety: only kit pads 0-15 are valid recording targets.
                if (targetPad < 0 || targetPad >= 16)
                    return;

                self->captureSampleCardToPadSettings (self->padManager.selectedPadIndex);
                self->saveOutgoingSampleState();

                // Switch engine and visual grid selection to the target bank pad.
                self->padSelectionSource = PadSelectionSource::Bank;
                self->globalLoopColumn.clearSelection();
                self->padManager.selectPad (targetPad);
                self->padGrid.selectPadQuiet (targetPad);
                self->sampleCard.setRecCurrentPad (targetPad);

                // Reset folder navigation so Prev/Next browses the recorded file's folder.
                self->currentFolder = rawFile.getParentDirectory();
                {
                    juce::ScopedWriteLock wlock (self->folderLock);
                    self->folderAudioFiles.clear();
                }
                self->currentFileIndex = -1;

                self->sampleCard.restoreZoomAndScroll (1.0, 0.0f);
                self->loadSampleFileAsync (rawFile, /*autoPlay=*/true, /*resetZoom=*/true,
                                           /*deferTransients=*/false, targetSnap);

                self->padGrid.setPadSampleName (targetPad, rawFile.getFileName());
                self->sampleCard.showTrimToast ("Recorded -> " + rawFile.getFileName(), false);
                self->sampleCard.setRecStatus ("Recorded -> " + rawFile.getFileName());
            });
        });
    });
}

void MainComponent::metronomeStandaloneChanged (bool on, double bpm)
{
    // Only log the on/off transition: the tempo can now be dragged, which would
    // otherwise print on every mouse move.
    if (metronomeStandalone.load (std::memory_order_relaxed) != on)
        printf ("[METRO] Standalone metronome: %s  BPM=%.1f\n", on ? "ON" : "OFF", bpm);

    metronomeStandalone.store (on, std::memory_order_relaxed);
    recBpmAtomic.store (bpm, std::memory_order_relaxed);

    // Tempo belongs to the active sequence slot (session-global) now.
    if (std::abs (seqPattern.bpm - bpm) > 1e-6)
    {
        seqPattern.bpm = bpm;
        markSessionDirty();
    }

    // Keep the Rec and Seq tabs' Metro buttons in agreement.
    sampleCard.setMetronomeState (on, metronomeVolume.load (std::memory_order_relaxed));
    // ...and their tempo displays (a tap on either tab lands here).
    sampleCard.setMetronomeBpm (bpm);

    if (!on)
    {
        recSongBeatPos.store (0.0, std::memory_order_relaxed);
        recLastBeat = -1;
    }
}

void MainComponent::metronomeVolumeChanged (float vol)
{
    const float v = juce::jlimit (0.0f, 1.0f, vol);
    metronomeVolume.store (v, std::memory_order_relaxed);

    // Keep the Rec and Seq tabs' volume sliders in agreement.
    sampleCard.setMetronomeState (metronomeStandalone.load (std::memory_order_relaxed), v);

    // Persist the level on the pad currently shown in the Rec tab.  PadSettings is
    // what gets written to the kit (.jai) and to the session (.gjm), so nothing
    // extra is needed in the save paths.
    if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex >= 0)
    {
        auto& gs = padManager.globalSettings[selectedGlobalPadIndex];
        if (gs.metronomeVolume != v)
        {
            gs.metronomeVolume = v;
            gjmManager.isDirty = true;   // global pads live in the session manifest
            updateGjmUI();
        }
    }
    else
    {
        auto& ps = padManager.padSettings[padManager.selectedPadIndex];
        if (ps.metronomeVolume != v)
        {
            ps.metronomeVolume = v;
            markKitDirty();
        }
    }
}

//==============================================================================
// Session tempo sources ("songs", D4/D9)
//
// A session owns a list of named tempos; every bank points at one.  All banks on
// the default entry = one global tempo; several banks on the same entry = a song
// with a tied tempo; a bank on "Kit" uses its own SeqPattern::bpm.
//==============================================================================

// BPM for the active bank.  The kit-tempo case takes seqPattern (the live copy)
// because banks[activeBank].sequence can be one edit behind it.
double MainComponent::activeBankTempo() const
{
    return gjmManager.tempoForBank (gjmManager.activeBank, seqPattern.bpm);
}

// Slots own their tempo now: the live clock follows the ACTIVE SLOT's bpm.
// Never while a take is armed — a recording must not have its tempo shift
// underneath it.
void MainComponent::applyActiveTempo()
{
    if (inputRecordActive.load (std::memory_order_relaxed))
        return;

    const double bpm = seqPattern.bpm;
    recBpmAtomic.store (bpm, std::memory_order_relaxed);
    sampleCard.setMetronomeBpm (bpm);
}

void MainComponent::markSessionDirty()
{
    if (gjmManager.isDirty)
        return;

    gjmManager.isDirty = true;
    updateGjmUI();
}

void MainComponent::refreshSeqTempoUI()
{
    juce::StringArray names;
    for (const auto& s : gjmManager.tempoSources)
        names.add (s.name);

    const int  group  = gjmManager.banks[gjmManager.activeBank].tempoGroup;
    const bool locked = inputRecordActive.load (std::memory_order_relaxed);

    sampleCard.setSeqTempoInfo (names, group, locked);
}

void MainComponent::setActiveBankTempoGroup (int group)
{
    // Clamp to something valid: "Kit" or a real source index.
    if (group != TempoSourceDefaults::kKitTempo
        && (group < 0 || group >= (int) gjmManager.tempoSources.size()))
        group = TempoSourceDefaults::kDefaultIndex;

    auto& bank = gjmManager.banks[gjmManager.activeBank];
    if (bank.tempoGroup == group)
    {
        refreshSeqTempoUI();
        return;
    }

    bank.tempoGroup = group;
    markSessionDirty();
    applyActiveTempo();     // the click follows the new source immediately
    refreshSeqTempoUI();
}

juce::String MainComponent::nextSongName() const
{
    for (int n = 1; n <= 999; ++n)
    {
        const juce::String candidate = "Song " + juce::String (n);

        bool used = false;
        for (const auto& s : gjmManager.tempoSources)
            if (s.name == candidate) { used = true; break; }

        if (!used) return candidate;
    }
    return "Song 1";
}

void MainComponent::addTempoSource (const juce::String& name)
{
    TempoSource src;
    src.name = name.isNotEmpty() ? name : nextSongName();
    src.bpm  = activeBankTempo();   // a new song starts at the current tempo

    gjmManager.tempoSources.push_back (src);
    gjmManager.banks[gjmManager.activeBank].tempoGroup =
        (int) gjmManager.tempoSources.size() - 1;

    markSessionDirty();
    refreshSeqTempoUI();
    sampleCard.showTrimToast ("New song: " + src.name, false);
}

void MainComponent::promptForNewSong()
{
    auto* aw = new juce::AlertWindow ("New song",
                                      "Name this song's tempo:",
                                      juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor ("name", nextSongName(), "Name:");
    aw->addButton ("Create", 1);
    aw->addButton ("Cancel", 0);

    // deleteWhenDismissed: the callback runs before the window is destroyed, so
    // reading the text editor inside it is safe.
    aw->enterModalState (true, juce::ModalCallbackFunction::create (
        [this, aw] (int result)
        {
            if (result == 1)
                addTempoSource (aw->getTextEditorContents ("name").trim());
        }), true);
}

void MainComponent::promptRenameSong()
{
    const int g = gjmManager.banks[gjmManager.activeBank].tempoGroup;

    if (g == TempoSourceDefaults::kKitTempo)
    {
        sampleCard.showTrimToast ("This bank uses its kit tempo", true);
        return;
    }
    if (g < 0 || g >= (int) gjmManager.tempoSources.size())
        return;

    auto* aw = new juce::AlertWindow ("Rename song",
                                      "Song name:",
                                      juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor ("name", gjmManager.tempoSources[(size_t) g].name, "Name:");
    aw->addButton ("Rename", 1);
    aw->addButton ("Cancel", 0);

    aw->enterModalState (true, juce::ModalCallbackFunction::create (
        [this, aw, g] (int result)
        {
            if (result != 1) return;

            const juce::String name = aw->getTextEditorContents ("name").trim();
            if (name.isEmpty()) return;
            if (g < 0 || g >= (int) gjmManager.tempoSources.size()) return;

            gjmManager.tempoSources[(size_t) g].name = name;
            markSessionDirty();
            refreshSeqTempoUI();
        }), true);
}

void MainComponent::promptDeleteSong()
{
    const int g = gjmManager.banks[gjmManager.activeBank].tempoGroup;

    if (g == TempoSourceDefaults::kKitTempo)
    {
        sampleCard.showTrimToast ("This bank uses its kit tempo", true);
        return;
    }
    if (g < 0 || g >= (int) gjmManager.tempoSources.size())
        return;

    if (g == TempoSourceDefaults::kDefaultIndex)
    {
        sampleCard.showTrimToast ("The default song can't be deleted - rename it instead", true);
        return;
    }

    const juce::String name = gjmManager.tempoSources[(size_t) g].name;

    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Delete song")
            .withMessage ("Delete \"" + name + "\"?\n\n"
                          "Banks using it fall back to the default song.")
            .withButton ("Delete")
            .withButton ("Cancel"),
        [this, g] (int r)
        {
            if (r != 1) return;

            // Reassign banks using it to the default, then close the gap in the
            // indices (any bank pointing past the erased entry shifts down one).
            for (auto& b : gjmManager.banks)
            {
                if      (b.tempoGroup == g) b.tempoGroup = TempoSourceDefaults::kDefaultIndex;
                else if (b.tempoGroup >  g) b.tempoGroup -= 1;
            }
            gjmManager.tempoSources.erase (gjmManager.tempoSources.begin() + g);

            markSessionDirty();
            applyActiveTempo();
            refreshSeqTempoUI();
        });
}

//==============================================================================
// Live capture (Record mode, Phase 3c)
//==============================================================================

// Single-producer / single-consumer ring.  The audio thread only ever writes the
// tail index, the message thread only ever writes the head, and both are release/
// acquire paired -- no locks, no allocation, and a full ring drops events rather
// than blocking the audio thread.
void MainComponent::pushSeqCapture (const SeqCaptureEvent& e) noexcept
{
    const int w    = captureWrite.load (std::memory_order_relaxed);
    const int next = (w + 1) % kCaptureCapacity;

    if (next == captureRead.load (std::memory_order_acquire))
        return;

    captureRing[(size_t) w] = e;
    captureWrite.store (next, std::memory_order_release);
}

bool MainComponent::popSeqCapture (SeqCaptureEvent& out) noexcept
{
    const int r = captureRead.load (std::memory_order_relaxed);

    if (r == captureWrite.load (std::memory_order_acquire))
        return false;

    out = captureRing[(size_t) r];
    captureRead.store ((r + 1) % kCaptureCapacity, std::memory_order_release);
    return true;
}

void MainComponent::drainSeqCapture()
{
    SeqCaptureEvent ev;
    bool changed = false;

    while (popSeqCapture (ev))
    {
        const int pad = padManager.findPadForMidiNote (ev.note, ev.channel);
        if (pad < 0 || pad >= SeqPattern::kTracks) continue;   // not a kit pad

        const int tick = seqPattern.snapTick (ev.tick);

        if (SequencerCapture::addOrUpdateHit (seqPattern.tracks[(size_t) pad].hits, tick,
                                              juce::jlimit (SequencerVelocity::kMin, 1.0f,
                                                            ev.velocity),
                                              ev.gate))
            changed = true;
    }

    if (changed)
    {
        // Remember which bank this slot's groove was performed from.
        gjmManager.slotSourceBank[(size_t) gjmManager.activeSlot] = gjmManager.activeBank;
        markSessionDirty();          // the sequencer lives in the session now
        publishSeqPattern();
        sampleCard.repaintSeqGrid();   // show the captured hits without a full rebuild
    }
}

// Record mode is the arm: entering it starts the transport (there is no timeline
// otherwise) and turns on the drain timer; leaving it flushes whatever is queued.
void MainComponent::applySeqMode()
{
    const bool rec = seqPattern.mode == SeqMode::Record && ! seqPattern.locked;

    seqRecording.store (rec, std::memory_order_relaxed);

    if (rec == seqRecordingActive) return;   // only act on an actual transition
    seqRecordingActive = rec;

    if (rec)
    {
        const int countIn = seqPattern.countInBars;
        if (countIn > 0 && ! seqEngine.isPlaying())
        {
            // Count-in: turn the click on, wait the bars, then start recording.
            metronomeStandaloneChanged (true, seqPattern.bpm);
            sampleCard.showTrimToast ("Count-in: " + juce::String (countIn) + " bar(s)...", false);

            const double bpm       = juce::jlimit (20.0, 300.0, seqPattern.bpm);
            const double beatsPerBar = (double) seqPattern.sigNum * 4.0 / (double) juce::jmax (1, seqPattern.sigDen);
            const int    totalBeats = countIn * (int) beatsPerBar;
            const double beatMs     = 60000.0 / bpm;
            const int    delayMs    = (int) std::llround ((double) totalBeats * beatMs);

            sampleCard.setSeqCountInActive (true, totalBeats, beatMs);

            juce::Timer::callAfterDelay (delayMs, [this]()
            {
                if (! seqRecordingActive) return;   // recording was cancelled mid-count-in
                beginSequencerRecording();
            });
        }
        else
        {
            beginSequencerRecording();
        }
    }
    else
    {
        captureTimer.stopTimer();
        drainSeqCapture();
    }
}

void MainComponent::beginSequencerRecording()
{
    sampleCard.setSeqCountInActive (false);   // stop the count-in blink
    captureTimer.startTimerHz (30);

    if (! seqEngine.isPlaying())
        startSequencer();

    sampleCard.showTrimToast ("Record armed - playing pads now writes steps", false);
}

//==============================================================================
// Sequencer playback pool (D7)
//
// The audio thread reads an immutable snapshot published here, so pattern edits
// never block it.  Track sounds live in resident engines outside the bank swap.
//==============================================================================

// Give a track its sound if the pad can supply it yet.
//
// This has to be retryable.  A track's sound is captured from the pad's DECODED
// buffer, and after a kit load those buffers arrive on a background thread well
// after the pattern itself has been swapped in -- so the first attempt fails and
// the track is silent until something retries.  That was the bug: a freshly loaded
// kit's sequence did not sound until the pads happened to be triggered.
bool MainComponent::ensureSeqTrackSound (int trackIdx)
{
    if (trackIdx < 0 || trackIdx >= SeqPattern::kTracks) return false;

    auto& tr = seqPattern.tracks[(size_t) trackIdx];

    if (tr.sound.audio != nullptr) return false;   // already has its audio
    if (! tr.sound.hasSound && tr.hits.empty()) return false;   // track not in use

    // Never captured (or the capture failed): take the pad's sound wholesale.
    if (! tr.sound.hasSound)
        return captureTrackFromPad (trackIdx);

    const juce::String trPath = tr.sound.settings.sampleFilePath;

    // Captured, or restored from a kit with a stored path but no buffer: share the
    // pad's decoded buffer when it is the SAME file, which avoids re-reading disk.
    auto& padEngine = padManager.getEngine (trackIdx);
    auto  audio     = padEngine.getSelectedAudioData();

    if (padManager.padSettings[trackIdx].sampleFilePath == trPath)
    {
        // Same file as the pad.  If the pad's buffer is not decoded yet, retrySeqTrackCapture
        // will pick this track up as soon as it is.
        if (audio == nullptr)
            return false;

        tr.sound.audio      = std::move (audio);
        tr.sound.sampleRate = padEngine.getSelectedSampleRate();
        seqEngine.setTrackSound (trackIdx, tr.sound);
        return true;
    }

    // The pad holds a different sample (or none): the track owns its sound, so
    // decode its stored file from disk instead of borrowing the pad's buffer.
    decodeTrackSoundFromFile (trackIdx);
    return false;
}

// A detached track (pad holds a different sample, or none) still has its own
// stored sample path.  Decode it off the message thread and install it when done.
void MainComponent::decodeTrackSoundFromFile (int trackIdx)
{
    if (trackIdx < 0 || trackIdx >= SeqPattern::kTracks) return;
    if (seqTrackDecoding[(size_t) trackIdx]) return;   // already decoding

    const juce::String path = seqPattern.tracks[(size_t) trackIdx].sound.settings.sampleFilePath;
    if (path.isEmpty()) return;
    const juce::File file (path);
    if (! file.existsAsFile()) return;

    seqTrackDecoding[(size_t) trackIdx] = true;

    backgroundThreads.addJob ([this, trackIdx, file]
    {
        std::shared_ptr<juce::AudioBuffer<float>> buf;
        double sr = 44100.0;

        std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));
        if (reader != nullptr)
        {
            auto b = std::make_shared<juce::AudioBuffer<float>> (
                         (int) reader->numChannels, (int) reader->lengthInSamples);
            if (reader->read (b.get(), 0, (int) reader->lengthInSamples, 0, true, true))
            {
                buf = std::move (b);
                sr  = reader->sampleRate;
            }
        }

        juce::MessageManager::callAsync ([this, trackIdx, buf, sr]
        {
            seqTrackDecoding[(size_t) trackIdx] = false;

            auto& t = seqPattern.tracks[(size_t) trackIdx];
            if (buf == nullptr || t.sound.audio != nullptr) return;   // failed, or another path won

            t.sound.audio      = buf;
            t.sound.sampleRate = sr;
            seqEngine.setTrackSound (trackIdx, t.sound);
            sampleCard.refreshSequencer();
            publishSeqPattern();
        });
    });
}

// A pad's sample has just been decoded: any track waiting on it can start now.
void MainComponent::retrySeqTrackCapture (int padIdx)
{
    if (padIdx < 0 || padIdx >= SeqPattern::kTracks) return;

    if (ensureSeqTrackSound (padIdx))
    {
        sampleCard.refreshSequencer();
        publishSeqPattern();
    }
}

void MainComponent::publishSeqPattern()
{
    // Every publish is also a retry: a track whose pad was not decoded yet when it
    // was first used picks its sound up as soon as the pad can supply it.
    for (int t = 0; t < SeqPattern::kTracks; ++t)
        ensureSeqTrackSound (t);

    // Copy the live pattern into an immutable snapshot for the audio thread, and
    // push the per-track mixer levels alongside it.
    seqEngine.setPattern (std::make_shared<SeqPattern> (seqPattern));

    for (int t = 0; t < SeqPattern::kTracks; ++t)
    {
        seqEngine.setTrackVolume (t, seqPattern.tracks[(size_t) t].volume);
        seqEngine.setTrackPan    (t, seqPattern.tracks[(size_t) t].pan);
    }
}

// Snapshot a pad's sound (path + settings + a SHARED reference to its decoded
// buffer) into a track, so the pattern keeps playing what it was recorded with.
bool MainComponent::captureTrackFromPad (int trackIdx)
{
    if (trackIdx < 0 || trackIdx >= SeqPattern::kTracks) return false;

    auto& tr        = seqPattern.tracks[(size_t) trackIdx];
    auto& padEngine = padManager.getEngine (trackIdx);
    const auto& ps  = padManager.padSettings[trackIdx];

    auto audio = padEngine.getSelectedAudioData();
    if (audio == nullptr || ps.sampleFilePath.isEmpty())
        return false;

    tr.sound.hasSound   = true;
    tr.sound.linked     = false;   // capture = independent snapshot; no auto-follow
    tr.sound.sourcePad  = trackIdx;
    tr.sound.settings   = ps;
    tr.sound.sampleRate = padEngine.getSelectedSampleRate();

    // This is a *sound* snapshot: drop the per-pad UI/routing data so a kit file
    // never duplicates saved patterns, MIDI routing, zoom or the active tab.
    tr.sound.settings.savedPatterns.clear();
    tr.sound.settings.midiDevice.clear();
    tr.sound.settings.zoomLevel          = 1.0;
    tr.sound.settings.zoomScrollPosition = 0.0f;
    tr.sound.settings.activeTab          = 0;
    tr.sound.settings.sampleFilePath     = ps.sampleFilePath;

    tr.sound.audio = std::move (audio);

    seqEngine.setTrackSound (trackIdx, tr.sound);
    return true;
}

// A stored track sound has no buffer after a session load.  Adopt the pad's
// decoded buffer when it is the same file — that avoids re-reading disk, and the
// pads are preloaded anyway whenever a bank becomes active.
void MainComponent::reconcileTrackSounds()
{
    for (int t = 0; t < SeqPattern::kTracks; ++t)
    {
        auto& tr = seqPattern.tracks[(size_t) t];

        // Already captured in this session: just make sure the pool has it.
        if (tr.sound.hasSound && tr.sound.audio != nullptr)
        {
            seqEngine.setTrackSound (t, tr.sound);
            continue;
        }

        // Otherwise try to get it now -- including a track whose first capture
        // failed because its pad had not been decoded yet.
        ensureSeqTrackSound (t);
    }
}

void MainComponent::setActiveSlot (int slotIdx)
{
    if (! gjmManager.isLoaded) return;
    slotIdx = juce::jlimit (0, GjmManager::kNumSlots - 1, slotIdx);
    if (slotIdx == gjmManager.activeSlot) return;

    // Persist the outgoing slot's live pattern, then load the new one.
    gjmManager.sequenceSlots[gjmManager.activeSlot] = seqPattern;
    gjmManager.activeSlot = slotIdx;

    seqPattern = gjmManager.sequenceSlots[slotIdx];
    seqPattern.mode = seqPattern.safeRestoreMode();

    sampleCard.refreshSequencer();
    applyActiveTempo();          // the slot owns its tempo
    applySeqMode();
    publishSeqPattern();
    markSessionDirty();
    refreshSlotLauncher();
}

void MainComponent::triggerSlot (int slotIdx)
{
    if (! gjmManager.isLoaded) return;
    slotIdx = juce::jlimit (0, GjmManager::kNumSlots - 1, slotIdx);

    // Persist the outgoing slot's live pattern, then load the triggered one.
    if (slotIdx != gjmManager.activeSlot)
    {
        gjmManager.sequenceSlots[gjmManager.activeSlot] = seqPattern;
        gjmManager.activeSlot = slotIdx;
        seqPattern = gjmManager.sequenceSlots[slotIdx];
        seqPattern.mode = seqPattern.safeRestoreMode();
    }

    sampleCard.refreshSequencer();
    applyActiveTempo();          // the slot owns its tempo
    applySeqMode();

    if (layeredMode)
    {
        // Layer: toggle this slot in the playing set, then merge all playing slots.
        slotPlaying[(size_t) slotIdx] = ! slotPlaying[(size_t) slotIdx];

        bool anyPlaying = false;
        for (auto s : slotPlaying) if (s) { anyPlaying = true; break; }
        if (! anyPlaying)
        {
            stopSequencer();
        }
        else
        {
            rebuildLayeredPattern();
            if (! seqEngine.isPlaying())
                seqEngine.start();
        }
    }
    else
    {
        // Single: this is the only slot playing.
        for (auto& s : slotPlaying) s = false;
        slotPlaying[(size_t) slotIdx] = true;

        const bool wasPlaying = seqEngine.isPlaying();

        if (nextBarTrigger.load (std::memory_order_relaxed) && wasPlaying)
        {
            // Switch at the next bar: keep the current groove until the boundary, then
            // cut to the queued one.  The track sounds re-install now (they're shared
            // resident engines), so the last bar briefly plays the old pattern's hits
            // through the new sounds -- an acceptable trade-off for now.
            reconcileTrackSounds ();

            for (int t = 0; t < SeqPattern::kTracks; ++t)
            {
                seqEngine.setTrackVolume (t, seqPattern.tracks[(size_t) t].volume);
                seqEngine.setTrackPan    (t, seqPattern.tracks[(size_t) t].pan);
            }
            seqEngine.queuePattern (std::make_shared<SeqPattern> (seqPattern));
        }
        else
        {
            publishSeqPattern();
            startSequencer();
        }
    }

    markSessionDirty();
    refreshSlotLauncher();
}

void MainComponent::rebuildLayeredPattern ()
{
    // Merge every playing slot's hits into the active slot's pattern.  Track sounds
    // come from the active slot (all slots usually share the current bank's pads).
    auto merged = std::make_shared<SeqPattern> (seqPattern);

    for (int i = 0; i < GjmManager::kNumSlots; ++i)
    {
        if (! slotPlaying[(size_t) i] || i == gjmManager.activeSlot) continue;
        const auto& src = gjmManager.sequenceSlots[(size_t) i];
        for (int t = 0; t < SeqPattern::kTracks; ++t)
            for (const auto& h : src.tracks[(size_t) t].hits)
                merged->tracks[(size_t) t].hits.push_back (h);
    }

    for (auto& tr : merged->tracks)
        std::sort (tr.hits.begin(), tr.hits.end(),
                   [] (const SeqHit& a, const SeqHit& b) { return a.tick < b.tick; });

    reconcileTrackSounds();          // install the active slot's sounds into the pool
    seqEngine.setPattern (merged);
    for (int t = 0; t < SeqPattern::kTracks; ++t)
    {
        seqEngine.setTrackVolume (t, seqPattern.tracks[(size_t) t].volume);
        seqEngine.setTrackPan    (t, seqPattern.tracks[(size_t) t].pan);
    }
}

void MainComponent::syncSongOrderToLauncher ()
{
    std::vector<int> order;
    order.reserve (gjmManager.song.size());
    for (const auto& e : gjmManager.song)
        order.push_back (e.slot);
    slotLauncher.setSongOrder (order);
}

void MainComponent::refreshSlotLauncher ()
{
    auto hasContent = [] (const SeqPattern& p) -> bool
    {
        for (const auto& t : p.tracks)
            if (! t.hits.empty() || ! t.blocks.empty() || t.sound.hasSound) return true;
        return false;
    };

    for (int i = 0; i < GjmManager::kNumSlots; ++i)
    {
        const bool filled = hasContent (gjmManager.sequenceSlots[(size_t) i]);
        const bool playing = slotPlaying[(size_t) i] && seqEngine.isPlaying();
        const bool active  = (i == gjmManager.activeSlot) && ! playing;

        slotLauncher.setSlotState (i, playing ? SlotLauncher::SlotState::Playing
                                     : (active ? SlotLauncher::SlotState::Active
                                               : (filled ? SlotLauncher::SlotState::Filled
                                                         : SlotLauncher::SlotState::Empty)));
    }

    syncSongOrderToLauncher();
}

void MainComponent::toggleSlotInSong (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= GjmManager::kNumSlots) return;

    for (int i = 0; i < (int) gjmManager.song.size(); ++i)
    {
        if (gjmManager.song[(size_t) i].slot == slotIdx)
        {
            gjmManager.song.erase (gjmManager.song.begin() + i);
            markSessionDirty();
            refreshSlotLauncher();
            return;
        }
    }

    gjmManager.song.push_back ({ slotIdx, 1 });   // v1: one loop per entry
    markSessionDirty();
    refreshSlotLauncher();
}

void MainComponent::duplicateActiveSlot ()
{
    if (! gjmManager.isLoaded) return;

    auto hasContent = [] (const SeqPattern& p) -> bool
    {
        for (const auto& t : p.tracks)
            if (! t.hits.empty() || ! t.blocks.empty() || t.sound.hasSound) return true;
        return false;
    };

    // Persist the current live pattern back to the active slot first.
    gjmManager.sequenceSlots[(size_t) gjmManager.activeSlot] = seqPattern;

    // Find the next empty slot, wrapping.
    int target = -1;
    for (int d = 1; d < GjmManager::kNumSlots; ++d)
    {
        const int idx = (gjmManager.activeSlot + d) % GjmManager::kNumSlots;
        if (! hasContent (gjmManager.sequenceSlots[(size_t) idx]))
        {
            target = idx;
            break;
        }
    }

    if (target < 0)
    {
        sampleCard.showTrimToast ("No empty slot to duplicate into", true);
        return;
    }

    gjmManager.sequenceSlots[(size_t) target] = gjmManager.sequenceSlots[(size_t) gjmManager.activeSlot];
    gjmManager.slotSourceBank[(size_t) target] = gjmManager.slotSourceBank[(size_t) gjmManager.activeSlot];
    gjmManager.activeSlot = target;
    seqPattern = gjmManager.sequenceSlots[(size_t) target];

    sampleCard.refreshSequencer();
    refreshSlotLauncher();
    markSessionDirty();

    sampleCard.showTrimToast ("Duplicated slot " + juce::String (gjmManager.activeSlot + 1), false);
}

void MainComponent::pushSeqUndo ()
{
    // Keep the stack bounded to the last 20 snapshots.
    seqUndoStack.push_back (seqPattern);
    if ((int) seqUndoStack.size() > 20)
        seqUndoStack.erase (seqUndoStack.begin());
}

void MainComponent::undoSeq ()
{
    if (seqUndoStack.empty())
    {
        sampleCard.showTrimToast ("Nothing to undo", true);
        return;
    }

    seqPattern = seqUndoStack.back();
    seqUndoStack.pop_back();
    seqPattern.mode = seqPattern.safeRestoreMode();

    gjmManager.sequenceSlots[(size_t) gjmManager.activeSlot] = seqPattern;

    sampleCard.refreshSequencer();
    applyActiveTempo();
    applySeqMode();
    applyClickSettings();
    publishSeqPattern();
    markSessionDirty();

    sampleCard.showTrimToast ("Undone", false);
}

void MainComponent::playSong ()
{
    if (gjmManager.song.empty()) return;

    songModeActive = true;
    songIndex      = 0;
    lastSwapCount  = seqEngine.swapCountValue();

    adoptSongSlot (0);                                  // Seq tab + sounds for entry 0
    seqEngine.setPattern (std::make_shared<SeqPattern> (seqPattern));
    queueNextSongEntry (1, gjmManager.song[(size_t) 0].loops);   // swap to entry 1 at the loop boundary
    seqEngine.start();
    sampleCard.setSeqTransport (true);
    songTimer.startTimerHz (250);
    slotLauncher.setSongPlaying (true);
    refreshSlotLauncher();
}

void MainComponent::adoptSongSlot (int entryIdx)
{
    if (entryIdx < 0 || entryIdx >= (int) gjmManager.song.size()) return;
    const int slot = gjmManager.song[(size_t) entryIdx].slot;

    if (slot != gjmManager.activeSlot)
    {
        gjmManager.sequenceSlots[(size_t) gjmManager.activeSlot] = seqPattern;
        gjmManager.activeSlot = slot;
        seqPattern = gjmManager.sequenceSlots[(size_t) slot];
        seqPattern.mode = seqPattern.safeRestoreMode();
    }

    sampleCard.refreshSequencer();
    applyActiveTempo();          // the entry's slot owns its tempo
    reconcileTrackSounds();      // re-install the entry's sounds into the pool

    for (int t = 0; t < SeqPattern::kTracks; ++t)
    {
        seqEngine.setTrackVolume (t, seqPattern.tracks[(size_t) t].volume);
        seqEngine.setTrackPan    (t, seqPattern.tracks[(size_t) t].pan);
    }
}

void MainComponent::queueNextSongEntry (int nextIdx, int currentLoops)
{
    if (gjmManager.song.empty()) return;
    if (nextIdx >= (int) gjmManager.song.size()) nextIdx = 0;   // the song loops

    const int slot = gjmManager.song[(size_t) nextIdx].slot;
    seqEngine.queueLoopPattern (std::make_shared<SeqPattern> (gjmManager.sequenceSlots[(size_t) slot]),
                                juce::jmax (1, currentLoops));
}

void MainComponent::songTimerCallback ()
{
    if (! songModeActive || gjmManager.song.empty() || ! seqEngine.isPlaying())
    {
        songTimer.stopTimer();
        return;
    }

    const int swaps = seqEngine.swapCountValue();
    if (swaps > lastSwapCount)
    {
        lastSwapCount = swaps;
        songIndex++;
        if (songIndex >= (int) gjmManager.song.size())
            songIndex = 0;                       // the song loops as a whole

        adoptSongSlot (songIndex);               // switch sounds (pattern already swapped in the engine)
        queueNextSongEntry (songIndex + 1, gjmManager.song[(size_t) songIndex].loops);
        refreshSlotLauncher();
    }
}

void MainComponent::startSequencer()
{
    reconcileTrackSounds();
    publishSeqPattern();

    // With sync on and the click already running, drop the pattern in on the next
    // beat rather than starting mid-click (the audio thread completes the start).
    const bool clickRunning = metronomeStandalone.load (std::memory_order_relaxed);

    if (syncClickToSeq.load (std::memory_order_relaxed) && clickRunning)
    {
        seqStartPending.store (true, std::memory_order_release);
        sampleCard.setSeqTransport (true);   // Stop stays available to cancel
        sampleCard.showTrimToast ("Seq: waiting for the click...", false);
        return;
    }

    seqEngine.start();
    sampleCard.setSeqTransport (true);
    refreshSlotLauncher();

    sampleCard.showTrimToast ("Seq: playing", false);
}

void MainComponent::stopSequencer()
{
    seqStartPending.store (false, std::memory_order_release);
    seqEngine.stop();
    sampleCard.setSeqTransport (false);
    songTimer.stopTimer();
    songModeActive = false;
    slotLauncher.setSongPlaying (false);
    for (auto& s : slotPlaying) s = false;
    refreshSlotLauncher();
}

// Session click-sync + the sequencer's own master level + click accent grouping.
void MainComponent::applySeqOptions()
{
    syncClickToSeq.store (gjmManager.syncClickToSeq, std::memory_order_relaxed);
    seqEngine.setMasterVolume (gjmManager.seqMasterVolume);
    sampleCard.setSeqOptions (gjmManager.syncClickToSeq, gjmManager.seqMasterVolume);

    applyClickSettings();
}

// The active pattern's signature drives both the grid's bar length and the click's
// accent grouping, so it is pushed out wherever the pattern changes.
void MainComponent::applyClickSettings()
{
    clickBeatsPerBar.store (seqPattern.sigNum, std::memory_order_relaxed);
    clickDenominator.store (seqPattern.sigDen, std::memory_order_relaxed);
    sampleCard.setSeqTimeSig (seqPattern.sigNum, seqPattern.sigDen);
}

// Changing the signature only re-derives the bar length: hits are stored in ticks
// and are never re-quantised or dropped, so switching back to the original
// signature restores the pattern exactly, hits past the shorter loop included.
// Erase the recorded steps but keep the musical setup (tempo, bars, signature,
// snap, track levels, captured sounds).  If the transport was running it goes back
// to the top and plays again, so a bad take can be scrapped and retaken in one
// click without losing the groove you set up.
// The Control panel's OneShot / Loop toggles are the user's statement of how a
// sample should be played, so a sequencer track captured from that pad follows
// them live -- otherwise a track would keep behaving the way it was configured
// when it was first recorded.
void MainComponent::refreshSeqTracksFromPad (int padIndex)
{
    if (padIndex < 0 || padIndex >= SeqPattern::kTracks) return;

    const auto& ps     = padManager.padSettings[padIndex];
    const auto  padFile = ps.sampleFilePath;

    for (int t = 0; t < SeqPattern::kTracks; ++t)
    {
        auto& tr = seqPattern.tracks[(size_t) t];
        if (! tr.sound.hasSound) continue;

        // Detached tracks own their sound: the pad no longer reaches them.
        if (! tr.sound.linked) continue;

        // Usually the track's own pad.  Matching the file as well keeps this
        // working after a kit reload, where the stored source pad may be stale.
        const bool fromThisPad = (tr.sound.sourcePad == padIndex)
                              || (padFile.isNotEmpty()
                                  && tr.sound.settings.sampleFilePath == padFile);

        if (! fromThisPad) continue;

        // The track's SHAPE follows the pad it came from (Loop, OneShot, trim,
        // pitch, envelope, EQ, gain), but its sample identity does not: the track
        // keeps the file it was captured with, so swapping the pad's sample can
        // never silently re-point a captured track at a different sound.
        const juce::String ownFile = tr.sound.settings.sampleFilePath;
        tr.sound.settings = ps;
        tr.sound.settings.sampleFilePath = ownFile;
        tr.sound.settings.savedPatterns.clear();
        tr.sound.settings.midiDevice.clear();
        tr.sound.settings.zoomLevel          = 1.0;
        tr.sound.settings.zoomScrollPosition = 0.0f;
        tr.sound.settings.activeTab          = 0;

        seqEngine.updateTrackFromPad (t, ps);
    }
}

// Row-header menu on a track: detach/re-link, re-capture from the pad, load a
// sample of its own, or clear it.
void MainComponent::handleSeqTrackAction (int trackIdx, SeqTrackAction action)
{
    if (trackIdx < 0 || trackIdx >= SeqPattern::kTracks) return;

    auto& tr = seqPattern.tracks[(size_t) trackIdx];

    switch (action)
    {
        case SeqTrackAction::ToggleLink:
        {
            if (tr.sound.linked)
            {
                // Detaching changes nothing about the sound: the track simply stops
                // following the pad from here on.
                tr.sound.linked = false;
                sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                          + " detached - it now owns its sound", false);
                break;
            }

            // Re-linking is a PULL: the pad's sound is copied into the track and the
            // pad itself is never written to.  It must re-capture the buffer as well
            // as the settings -- otherwise a track that had loaded its own sample
            // would show the pad's name while still playing its own audio, with its
            // trim computed from the pad's settings against the wrong buffer.
            if (! captureTrackFromPad (trackIdx))
            {
                sampleCard.showTrimToast ("Pad " + juce::String (trackIdx + 1)
                                          + " has nothing loaded - track stays detached",
                                          true);
                return;
            }

            tr.sound.linked = true;
            sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                      + " re-linked - it follows pad "
                                      + juce::String (trackIdx + 1) + " again", false);
            break;
        }

        case SeqTrackAction::UpdateFromPad:
        {
            // Explicit re-capture, for when the pad has been re-sampled.
            if (! captureTrackFromPad (trackIdx))
            {
                sampleCard.showTrimToast ("Nothing loaded on pad "
                                          + juce::String (trackIdx + 1), true);
                return;
            }
            sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                      + " updated from its pad", false);
            break;
        }

        case SeqTrackAction::LoadSample:
            loadSampleIntoTrack (trackIdx);
            return;   // the chooser reports its own result

        case SeqTrackAction::PushToPad:
            pushTrackToPad (trackIdx, trackIdx);   // track N <-> pad N
            return;

        case SeqTrackAction::EditInCard:
            enterTrackEdit (trackIdx);
            return;

        case SeqTrackAction::ClearTrack:
        {
            pushSeqUndo();
            tr.hits.clear();
            tr.sound = SeqSound{};
            tr.sound.sourcePad = trackIdx;
            seqEngine.clearTrackSound (trackIdx);
            sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1) + " cleared",
                                      false);
            break;
        }

        case SeqTrackAction::EraseHits:
        {
            pushSeqUndo();
            // Drop this track's recorded steps but keep its sound.
            tr.hits.clear();
            sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                      + " steps erased (sound kept)", false);
            break;
        }

        case SeqTrackAction::ToggleLoop:
        case SeqTrackAction::ToggleOneShot:
        {
            // These edit the track's OWN sound, so the track must own it.
            tr.sound.linked = false;
            tr.sound.hasSound = tr.sound.hasSound || tr.sound.audio != nullptr;

            if (action == SeqTrackAction::ToggleLoop)
                tr.sound.settings.loopEnabled = ! tr.sound.settings.loopEnabled;
            else
                tr.sound.settings.oneShotEnabled = ! tr.sound.settings.oneShotEnabled;

            seqEngine.updateTrackFromPad (trackIdx, tr.sound.settings);
            break;
        }
    }

    sampleCard.refreshSequencer();
    publishSeqPattern();
    markKitDirty();
}

// Load a sample straight into a track, independent of any pad.  Detaches as a
// matter of course: a track holding its own file no longer corresponds to a pad.
void MainComponent::loadSampleIntoTrack (int trackIdx)
{
    if (trackIdx < 0 || trackIdx >= SeqPattern::kTracks) return;

    auto chooser = std::make_shared<juce::FileChooser> ("Load a sample into track "
                                                        + juce::String (trackIdx + 1),
                                                        juce::File{},
                                                        formatManager.getWildcardForAllFormats());

    chooser->launchAsync (juce::FileBrowserComponent::openMode
                              | juce::FileBrowserComponent::canSelectFiles,
        [this, trackIdx, chooser] (const juce::FileChooser& fc)
        {
            const auto file = fc.getResult();
            if (file == juce::File{} || ! file.existsAsFile()) return;

            // Decode off the message thread: a long file would stall the UI.
            backgroundThreads.addJob ([this, trackIdx, file]
            {
                std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));
                if (reader == nullptr) return;

                auto buf = std::make_shared<juce::AudioBuffer<float>> (
                               (int) reader->numChannels, (int) reader->lengthInSamples);

                if (! reader->read (buf.get(), 0, (int) reader->lengthInSamples, 0, true, true))
                    return;

                const double sr = reader->sampleRate;

                juce::MessageManager::callAsync ([this, trackIdx, file, buf, sr]
                {
                    auto& tr = seqPattern.tracks[(size_t) trackIdx];

                    tr.sound = SeqSound{};
                    tr.sound.hasSound   = true;
                    tr.sound.linked     = false;          // owns its sound from now on
                    tr.sound.sourcePad  = trackIdx;
                    tr.sound.sampleRate = sr;
                    tr.sound.audio      = buf;
                    tr.sound.settings.padIndex = trackIdx;
                    tr.sound.settings.sampleFilePath = file.getFullPathName();
                    tr.sound.settings.volumeLevel    = 1.0f;
                    tr.sound.settings.oneShotEnabled = true;   // hear the whole sample
                    tr.sound.settings.loopEnabled    = false;

                    seqEngine.setTrackSound (trackIdx, tr.sound);
                    sampleCard.refreshSequencer();
                    publishSeqPattern();
                    markKitDirty();

                    sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                              + ": " + file.getFileName(), false);
                });
            });
        });
}

// The other direction: put a track's own sound into its pad, so the Control panel
// (which edits the selected pad) can trim, loop and EQ it, then detach again to
// freeze the result.  Destructive to the pad, so it always confirms.
void MainComponent::pushTrackToPad (int trackIdx, int padIdx)
{
    if (trackIdx < 0 || trackIdx >= SeqPattern::kTracks) return;
    if (padIdx < 0 || padIdx >= PadManager::kMaxPads) return;

    const auto& tr = seqPattern.tracks[(size_t) trackIdx];
    const auto  ps = tr.sound.settings;
    const juce::File file (ps.sampleFilePath);

    if (! tr.sound.hasSound || ps.sampleFilePath.isEmpty() || ! file.existsAsFile())
    {
        sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                  + " has no sample file to push", true);
        return;
    }

    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Edit track " + juce::String (trackIdx + 1)
                        + " in pad " + juce::String (padIdx + 1))
            .withMessage ("Load this track's sound into pad " + juce::String (padIdx + 1)
                          + "?\n\n"
                          "The pad's current sound is replaced.  The track is then linked "
                          "to the pad, so your edits come back to it -- detach again when "
                          "you are done to freeze the result.")
            .withButton ("Load into pad")
            .withButton ("Cancel"),
        [this, trackIdx, padIdx, file, ps] (int r)
        {
            if (r != 1) return;

            // Reuse the app's normal pad-loading path: settings first, then the
            // engine, then the SampleCard display so the Control panel can edit it.
            padManager.padSettings[padIdx] = ps;
            padManager.padSettings[padIdx].padIndex = padIdx;
            padManager.selectPad (padIdx);

            preloadPadEngineAsync (padIdx, file, padManager.padSettings[padIdx]);
            loadSampleFileAsync (file, /*autoPlay=*/false, /*resetZoom=*/true,
                                 /*deferTransients=*/false,
                                 padSettingsToSnapshot (padManager.padSettings[padIdx]));

            // Linked, so the edits made on the pad flow straight back to the track.
            seqPattern.tracks[(size_t) trackIdx].sound.linked = true;

            refreshSeqTempoUI ();          // keep the Seq tab's views consistent
            sampleCard.refreshSequencer();
            markKitDirty();

            sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                      + " is now editable in pad " + juce::String (padIdx + 1)
                                      + " - detach when done", false);
        });
}

//==============================================================================
// Track edit (borrow-pad).  The matching pad N is borrowed as a temporary edit
// instance; its original settings are saved first, so no pad is ever lost.
// Apply commits the card back to the track and restores the pad; Cancel just
// restores the pad.

void MainComponent::enterTrackEdit (int trackIdx)
{
    if (trackIdx < 0 || trackIdx >= SeqPattern::kTracks) return;

    auto& tr = seqPattern.tracks[(size_t) trackIdx];
    if (! tr.sound.hasSound || tr.sound.settings.sampleFilePath.isEmpty())
    {
        sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1)
                                  + " has no sample to edit", true);
        return;
    }

    // Already editing another track?  Abandon that edit first (restores its pad).
    if (trackEditIndex >= 0)
        cancelTrackEdit();

    // Save the borrowed pad and the track's original sound so both can be
    // restored afterwards (the pad on Apply/Cancel, the track on Cancel).
    trackEditPadBackup   = padManager.padSettings[trackIdx];
    trackEditTrackBackup = tr.sound;
    trackEditIndex       = trackIdx;

    // Load the track's sound into the matching pad (the temporary instance).
    auto ps = tr.sound.settings;
    ps.padIndex = trackIdx;
    padManager.padSettings[trackIdx] = ps;

    padSelectionSource = PadSelectionSource::Bank;
    globalLoopColumn.clearSelection();
    padManager.selectPad (trackIdx);

    // Mark the borrowed pad visually: purple selection + red blinking border so it
    // is obvious this pad is temporarily occupied as the track-edit instance.
    padGrid.selectPadQuiet (trackIdx);
    padGrid.setTrackEditPad (trackIdx);

    const juce::File file (ps.sampleFilePath);
    preloadPadEngineAsync (trackIdx, file, ps);
    loadSampleFileAsync (file, /*autoPlay=*/false, /*resetZoom=*/true,
                         /*deferTransients=*/false, padSettingsToSnapshot (ps));

    // Point Prev/Next at the track sample's folder so the sample can be swapped
    // in-place while editing (same lazy-scan behaviour as pad switching).
    currentFolder = file.getParentDirectory();
    {
        juce::ScopedWriteLock wlock (folderLock);
        folderAudioFiles.clear();
    }
    currentFileIndex = -1;

    // Linked for the duration of the edit, so card edits flow back to the track.
    tr.sound.linked = true;

    sampleCard.setTrackEditMode (true, trackIdx);
    refreshSeqTempoUI ();
    sampleCard.refreshSequencer ();
    markKitDirty ();
}

void MainComponent::applyTrackEdit ()
{
    if (trackEditIndex < 0) return;
    const int trackIdx = trackEditIndex;

    // Capture the card's final state into the borrowed pad settings.
    captureSampleCardToPadSettings (trackIdx);

    auto& tr        = seqPattern.tracks[(size_t) trackIdx];
    auto& padEngine = padManager.getEngine (trackIdx);

    tr.sound.settings   = padManager.padSettings[trackIdx];
    tr.sound.settings.savedPatterns.clear();
    tr.sound.settings.midiDevice.clear();
    tr.sound.settings.zoomLevel          = 1.0;
    tr.sound.settings.zoomScrollPosition = 0.0f;
    tr.sound.settings.activeTab          = 0;
    tr.sound.sampleRate = padEngine.getSelectedSampleRate();
    tr.sound.audio      = padEngine.getSelectedAudioData();
    tr.sound.hasSound   = (tr.sound.audio != nullptr);
    tr.sound.linked     = false;

    seqEngine.setTrackSound (trackIdx, tr.sound);

    sampleCard.setTrackEditMode (false, 0);
    restoreBorrowedTrackPad ();

    sampleCard.refreshSequencer ();
    publishSeqPattern ();
    markKitDirty ();

    sampleCard.showTrimToast ("Track " + juce::String (trackIdx + 1) + " updated", false);
}

void MainComponent::cancelTrackEdit ()
{
    if (trackEditIndex < 0) return;
    const int t = trackEditIndex;

    // Undo any live sound changes made during the edit (shape and/or sample).
    seqPattern.tracks[(size_t) t].sound = trackEditTrackBackup;
    if (trackEditTrackBackup.hasSound && trackEditTrackBackup.audio != nullptr)
        seqEngine.setTrackSound (t, trackEditTrackBackup);
    else
        seqEngine.clearTrackSound (t);

    sampleCard.setTrackEditMode (false, 0);
    restoreBorrowedTrackPad ();

    sampleCard.refreshSequencer ();
    publishSeqPattern ();
    markKitDirty ();
}

void MainComponent::restoreBorrowedTrackPad ()
{
    if (trackEditIndex < 0) return;
    const int padIdx = trackEditIndex;
    trackEditIndex   = -1;

    const auto backup = trackEditPadBackup;
    padManager.padSettings[padIdx] = backup;
    padManager.padSettings[padIdx].padIndex = padIdx;

    padSelectionSource = PadSelectionSource::Bank;
    globalLoopColumn.clearSelection();
    padManager.selectPad (padIdx);

    // Stop the red blink and keep the restored pad selected.
    padGrid.clearTrackEditPad ();
    padGrid.selectPadQuiet (padIdx);

    if (backup.sampleFilePath.isNotEmpty())
    {
        const juce::File file (backup.sampleFilePath);
        preloadPadEngineAsync (padIdx, file, backup);
        loadSampleFileAsync (file, /*autoPlay=*/false, /*resetZoom=*/true,
                             /*deferTransients=*/false, padSettingsToSnapshot (backup));
    }
    else
    {
        // The borrowed pad was empty: clear its engine and show the empty state.
        auto& engine = padManager.getEngine (padIdx);
        engine.muteOutput.store (true);
        engine.clearActiveSoundFlags ();
        engine.forceStopAllVoices ();
        engine.clearSoundsAndVoices ();
        engine.allNotesOff (0, false);
        {
            juce::ScopedLock lock (engine.sampleLock);
            engine.samples.clear ();
            engine.selectedSampleIndex = 0;
        }
        engine.clearPeakCache ();
        engine.muteOutput.store (false);
        padGrid.setPadSampleName (padIdx, {});
        sampleCard.updateUIFromSettings (backup);
        sampleCard.setEmptyState (true);
    }
}

// Called while a track edit is in progress, right after the borrowed pad's sample
// changed (Prev/Next or a new file).  Re-captures the pad's new audio + settings
// into the track and re-publishes, so the playing sequence reflects the new sample
// immediately.  Cancel restores the original via trackEditTrackBackup.
void MainComponent::refreshTrackEditSound ()
{
    if (trackEditIndex < 0) return;
    const int t = trackEditIndex;

    if (captureTrackFromPad (t))
    {
        // Keep the edit session open (captureTrackFromPad detaches by default).
        seqPattern.tracks[(size_t) t].sound.linked = true;

        sampleCard.refreshSequencer ();
        publishSeqPattern ();
        markKitDirty ();
    }
}

void MainComponent::eraseSequencerHitsAction()
{
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Erase recording")
            .withMessage ("Erase every recorded step?\n\n"
                          "Tempo, bars, time signature, track levels and the captured "
                          "sounds are all kept - only the steps go.")
            .withButton ("Erase")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r == 1) eraseSequencerHits();
        });
}

void MainComponent::eraseSequencerHits()
{
    pushSeqUndo();
    const bool wasPlaying = seqEngine.isPlaying();

    stopSequencer();          // rewind to the top...
    seqPattern.clearHits();

    sampleCard.refreshSequencer();
    publishSeqPattern();
    markKitDirty();

    if (wasPlaying)
        startSequencer();     // ...and straight back into a fresh take

    sampleCard.showTrimToast ("Steps erased - tempo, bars and signature kept", false);
}

// Wipe the pattern back to a blank slate: no steps, 1 bar of 4/4, snap 1/16 and
// 120 BPM.  Destructive, so it always confirms first.
void MainComponent::clearSequencerAction()
{
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Reset sequencer")
            .withMessage ("Remove every step from all 16 tracks AND reset the setup?\n\n"
                          "Snap returns to 1/16, Bars to 1, the signature to 4/4 and "
                          "the tempo to 120 BPM.  This cannot be undone.\n\n"
                          "(Use Erase instead to keep the setup and only drop the steps.)")
            .withButton ("Clear")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r == 1) clearSequencer();
        });
}

void MainComponent::clearSequencer()
{
    pushSeqUndo();
    stopSequencer();

    // A default-constructed pattern IS the cleared state: no hits, no captured
    // sounds, volumes/mutes back to default, snap 1/16, 1 bar, 4/4, 120 BPM.
    seqPattern = SeqPattern{};
    seqPattern.mode = SeqMode::Arrange;

    sampleCard.refreshSequencer();
    applyClickSettings();
    publishSeqPattern();
    markKitDirty();

    // "= 120" goes through the normal tempo path, so whatever source this bank
    // follows is what changes -- identical to dragging the BPM readout.
    metronomeStandaloneChanged (metronomeStandalone.load (std::memory_order_relaxed), 120.0);

    sampleCard.showTrimToast ("Sequencer cleared - 1 bar, 4/4, 120 BPM", false);
}

// "Start from the pads": wipe every track's blocks, steps and sound, then
// re-capture each track from its pad (if that pad has a sample).  Keeps tempo,
// bars and signature -- it resets the arrangement, not the musical setup.
void MainComponent::resetTracksFromPadsAction()
{
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::AlertWindow::QuestionIcon)
            .withTitle ("Start from pads")
            .withMessage ("Clear all 16 tracks (blocks, steps and sounds) and "
                          "re-capture each track's sound from its pad?\n\n"
                          "Pads with no sample loaded stay empty.  Tempo, bars and "
                          "the time signature are kept.")
            .withButton ("From pads")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r == 1) resetTracksFromPads();
        });
}

void MainComponent::resetTracksFromPads()
{
    pushSeqUndo();
    stopSequencer();

    for (int t = 0; t < SeqPattern::kTracks; ++t)
    {
        auto& tr = seqPattern.tracks[(size_t) t];
        tr.blocks.clear();
        tr.hits.clear();
        tr.sound = SeqSound{};
        tr.sound.sourcePad = t;
        seqEngine.clearTrackSound (t);
    }

    // Re-capture from any pad that has a decoded sample.
    for (int t = 0; t < SeqPattern::kTracks; ++t)
        captureTrackFromPad (t);

    sampleCard.refreshSequencer();
    publishSeqPattern();
    markKitDirty();

    sampleCard.showTrimToast ("Tracks reset - sounds re-captured from loaded pads", false);
}

void MainComponent::setClickTimeSig (int num, int den)
{
    num = juce::jlimit (1, 32, num);
    den = den > 0 ? den : 4;

    if (seqPattern.sigNum == num && seqPattern.sigDen == den) return;

    seqPattern.sigNum = num;
    seqPattern.sigDen = den;

    sampleCard.refreshSequencer();   // re-lays out the columns, bar lines and ruler
    applyClickSettings();
    publishSeqPattern();
    markKitDirty();                  // the signature is part of the kit's sequence

    sampleCard.showTrimToast ("Sig " + juce::String (num) + "/" + juce::String (den)
                              + " - " + juce::String (seqPattern.stepsPerBar())
                              + " steps/bar", false);
}

void MainComponent::setSeqSyncEnabled (bool on)
{
    syncClickToSeq.store (on, std::memory_order_relaxed);

    if (gjmManager.syncClickToSeq == on) return;

    gjmManager.syncClickToSeq = on;
    markSessionDirty();
}

void MainComponent::setSeqMasterVolume (float volume)
{
    volume = juce::jlimit (0.0f, 1.0f, volume);
    seqEngine.setMasterVolume (volume);

    if (std::abs (gjmManager.seqMasterVolume - volume) < 1e-4f) return;

    gjmManager.seqMasterVolume = volume;
    markSessionDirty();
}

void MainComponent::executeDropPad(int padIdx)
{
    // Flush current pad state before any changes.
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    // Stop and clear the target engine.
    auto& engine = padManager.getEngine (padIdx);
    engine.muteOutput.store (true);
    engine.clearActiveSoundFlags();
    engine.forceStopAllVoices();
    engine.clearSoundsAndVoices();
    engine.allNotesOff (0, false);
    {
        juce::ScopedLock lock (engine.sampleLock);
        engine.samples.clear();
        engine.selectedSampleIndex = 0;
    }
    engine.clearPeakCache();
    engine.muteOutput.store (false);

    // Reset sample-data fields to factory defaults so a subsequent sample load
    // doesn't inherit stale start/end/pitch/ADSR/EQ from the old pad.
    // MIDI note/channel are NOT reset — see PadSettings::resetToDefaults().
    auto& settings = padManager.getSettings (padIdx);
    settings.resetToDefaults();

    // Update the pad grid label.
    padGrid.setPadSampleName (padIdx, {});

    // If the target pad is currently selected, reset the SampleCard UI to defaults too.
    if (padIdx == padManager.selectedPadIndex)
    {
        sampleCard.updateUIFromSettings (settings);
        sampleCard.setEmptyState (true);
        currentFolder = juce::File{};
        {
            juce::ScopedWriteLock wlock (folderLock);
            folderAudioFiles.clear();
        }
        currentFileIndex = -1;
    }

    sampleCard.showTrimToast ("Pad " + juce::String (padIdx + 1) + " cleared", false);
    printf ("[DROP] Pad %d cleared — MIDI note %d / ch %d preserved\n",
            padIdx + 1, settings.midiNote, settings.midiChannel);
    fflush (stdout);

    // This pad may have been the bank's last sound — refresh the bank label.
    updateGjmUI();
}

void MainComponent::dropTargetPadWithCallback (int padIndex, std::function<void()> onDropComplete)
{
    // Stop any active input capture first (the take is discarded when the user
    // explicitly drops the target pad).
    if (inputRecordActive.load (std::memory_order_relaxed))
        cancelInputRecording();

    const int padIdx = padIndex;
    auto& settings   = padManager.getSettings (padIdx);

    if (settings.sampleFilePath.isEmpty())
    {
        sampleCard.showTrimToast ("Pad " + juce::String (padIdx + 1) + " is already empty", false);
        return;
    }

    const juce::File sampleFile (settings.sampleFilePath);
    const bool fileOnDisk = sampleFile.existsAsFile();

    // Helper: find the next available auto-name "rec-pattern-NNN.wav" in dir.
    auto findNextAutoName = [](const juce::File& dir) -> juce::File
    {
        for (int n = 1; n <= 999; ++n)
        {
            juce::File candidate = dir.getChildFile (
                "rec-pattern-" + juce::String (n).paddedLeft ('0', 3) + ".wav");
            if (!candidate.existsAsFile())
                return candidate;
        }
        return {};
    };

    // Helper: build a safe custom name, avoiding collisions.
    auto buildCustomName = [](const juce::File& dir, const juce::String& base) -> juce::File
    {
        juce::File f = dir.getChildFile (base + "-rec-pattern.wav");
        if (!f.existsAsFile()) return f;
        for (int n = 2; n <= 999; ++n)
        {
            f = dir.getChildFile (base + "-rec-pattern-" + juce::String (n) + ".wav");
            if (!f.existsAsFile()) return f;
        }
        return {};
    };

    // ── Dialog 1: Drop Pad / Delete / Keep / Cancel ───────────────────────────
    auto* d1 = new juce::AlertWindow (
        "Drop Pad: " + sampleFile.getFileName(),
        "What do you want to do with the sample file?",
        juce::AlertWindow::QuestionIcon);
    d1->addButton ("Drop Pad",   3);   // clear pad immediately, file untouched
    d1->addButton ("Delete file", 1);
    d1->addButton ("Keep file",   2);
    d1->addButton ("Cancel",      0);

    d1->enterModalState (true,
        juce::ModalCallbackFunction::create (
            [this, padIdx, sampleFile, fileOnDisk, findNextAutoName, buildCustomName,
             onDropComplete](int r1)
            {
                if (r1 == 0)   // Cancel — leave pad unchanged
                    return;

                if (r1 == 3)   // Drop Pad only — file left completely untouched on disk
                {
                    executeDropPad (padIdx);
                    if (onDropComplete) onDropComplete();
                    return;
                }

                if (r1 == 1)   // Delete file from disk, then drop
                {
                    if (fileOnDisk)
                        sampleFile.deleteFile();
                    executeDropPad (padIdx);
                    if (onDropComplete) onDropComplete();
                    return;
                }

                // Keep file (r1 == 2) -> ask about renaming
                const juce::File dir = sampleFile.getParentDirectory();

                // ── Dialog 2: Rename? ────────────────────────────────────────
                auto* d2 = new juce::AlertWindow (
                    "Keep File",
                    "Do you want to rename the file?\n\n"
                    "Yes  -> enter a custom name (saved as <name>-rec-pattern.wav)\n"
                    "No   -> auto-name as rec-pattern-001.wav",
                    juce::AlertWindow::QuestionIcon);
                d2->addButton ("Yes - rename",   1);
                d2->addButton ("No - auto-name", 2);
                d2->addButton ("Cancel",         0);

                d2->enterModalState (true,
                    juce::ModalCallbackFunction::create (
                        [this, padIdx, sampleFile, dir, fileOnDisk,
                         findNextAutoName, buildCustomName, onDropComplete](int r2)
                        {
                            if (r2 == 0)  // Cancel — abort entirely
                                return;

                            // After a successful rename: offer reload (normal context) or just
                            // drop (recording context — no "Reload pad" option offered).
                            auto askReloadOrDrop = [this, padIdx, onDropComplete](const juce::File& dest)
                            {
                                const bool recordingCtx = (bool)onDropComplete;
                                auto* d = new juce::AlertWindow (
                                    "File Renamed",
                                    "Renamed to: " + dest.getFileName() + "\n\n"
                                    + (recordingCtx
                                       ? "Drop the pad and start recording?"
                                       : "Do you want to reload the pad with the renamed file,\n"
                                         "or drop the pad?"),
                                    juce::AlertWindow::QuestionIcon);
                                if (!recordingCtx)
                                    d->addButton ("Reload pad", 1);
                                d->addButton (recordingCtx ? "Drop and record" : "Drop pad", 2);
                                d->addButton ("Cancel", 0);
                                d->enterModalState (true,
                                    juce::ModalCallbackFunction::create (
                                        [this, padIdx, dest, onDropComplete](int rd)
                                        {
                                            if (rd == 0)  // Cancel
                                                return;

                                            if (rd == 1)  // Reload pad (normal context only)
                                            {
                                                if (padIdx != padManager.selectedPadIndex)
                                                {
                                                    captureSampleCardToPadSettings (padManager.selectedPadIndex);
                                                    padManager.selectPad (padIdx);
                                                    padGrid.selectPadQuiet (padIdx);
                                                }
                                                currentFolder = dest.getParentDirectory();
                                                {
                                                    juce::ScopedWriteLock wlock (folderLock);
                                                    folderAudioFiles.clear();
                                                }
                                                currentFileIndex = -1;
                                                loadSampleFileAsync (dest, true, false);
                                            }
                                            else  // Drop pad (+ fire recording callback if set)
                                            {
                                                executeDropPad (padIdx);
                                                if (onDropComplete) onDropComplete();
                                            }
                                        }),
                                    true);
                            };

                            if (r2 == 2)  // Auto-name
                            {
                                if (fileOnDisk)
                                {
                                    juce::File dest = findNextAutoName (dir);
                                    if (dest != juce::File{} && sampleFile.moveFileTo (dest))
                                    {
                                        askReloadOrDrop (dest);
                                        return;
                                    }
                                }
                                executeDropPad (padIdx);
                                if (onDropComplete) onDropComplete();
                                return;
                            }

                            // Yes — custom name (r2 == 1)
                            // ── Dialog 3: Enter name ────────────────────────
                            auto* d3 = new juce::AlertWindow (
                                "Rename File",
                                "Enter a name (file will be saved as <name>-rec-pattern.wav):",
                                juce::AlertWindow::NoIcon);
                            d3->addTextEditor ("name",
                                sampleFile.getFileNameWithoutExtension(), "Name:");
                            d3->addButton ("OK",     1,
                                juce::KeyPress (juce::KeyPress::returnKey));
                            d3->addButton ("Cancel", 0,
                                juce::KeyPress (juce::KeyPress::escapeKey));

                            d3->enterModalState (true,
                                juce::ModalCallbackFunction::create (
                                    [this, padIdx, d3, sampleFile, dir,
                                     fileOnDisk, findNextAutoName, buildCustomName,
                                     askReloadOrDrop, onDropComplete](int r3)
                                    {
                                        juce::String customName;
                                        if (r3 == 1)
                                            customName = d3->getTextEditorContents ("name").trim();
                                        delete d3;

                                        if (r3 == 0)  // Cancel — abort entirely
                                            return;

                                        if (fileOnDisk)
                                        {
                                            juce::File dest;
                                            if (customName.isNotEmpty())
                                                dest = buildCustomName (dir, customName);
                                            else
                                                dest = findNextAutoName (dir);  // fallback

                                            if (dest != juce::File{} && sampleFile.moveFileTo (dest))
                                            {
                                                askReloadOrDrop (dest);
                                                return;
                                            }
                                        }
                                        executeDropPad (padIdx);
                                        if (onDropComplete) onDropComplete();
                                    }),
                                true);
                        }),
                    true);
            }),
        true);
}

void MainComponent::dropTargetPad (int padIndex)
{
    dropTargetPadWithCallback (padIndex, {});
}

bool MainComponent::keyPressed(const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        performPanicReset();
        return true;  // consumed
    }
    if (key == juce::KeyPress ('z', juce::ModifierKeys::commandModifier, 0)
        || key == juce::KeyPress ('z', juce::ModifierKeys::ctrlModifier, 0))
    {
        undoSeq();
        return true;  // consumed
    }
    return false;
}

void MainComponent::mouseDoubleClick(const juce::MouseEvent& e)
{
    if (e.eventComponent == &masterVolumeKnob)
    {
        // JUCE resets the knob value via setDoubleClickReturnValue.
        // Flash the value label briefly white to confirm the reset.
        masterVolValueLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0x88F5F9F8));
        masterVolValueLabel.repaint();
        juce::Timer::callAfterDelay(150, [safeThis = juce::Component::SafePointer<MainComponent>(this)]()
        {
            if (auto* p = safeThis.getComponent())
            {
                p->masterVolValueLabel.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
                p->masterVolValueLabel.repaint();
            }
        });
    }
}

void MainComponent::freezeChanged(bool isFrozen)
{
    const juce::int64 t0 = juce::Time::getMillisecondCounter();

    if (isFrozen)
    {
        // Freeze ON — purely atomic: mark sounds frozen + ensure loop flag is set.
        // No sound rebuild, no disk write, no blocking operations.
        for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
        {
            if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
            {
                sound->freezeActive.store(true);
                sound->loopEnabled.store(true);  // freeze always loops
            }
        }

        // If no voice is currently playing, inject a phantom note to start the loop.
        // With freezeActive=true, stopNote is a no-op so the phantom loop runs until freeze is released.
        if (!pad().isAnyVoiceActive() && !pad().samples.isEmpty() && pad().samples[0]->isValid())
            pad().getSynthesiser().noteOn(1, pad().samples[0]->rootNote, 0.8f);

        const juce::int64 elapsed = juce::Time::getMillisecondCounter() - t0;
    }
    else
    {
        // Freeze OFF — kill frozen voice without a full updateSamplerSounds() rebuild.
        //
        // The old sequence called clearSounds() + updateSamplerSounds() which allocated new
        // LoopingSamplerSound objects and re-added them. This was unnecessary: forceStop()
        // already releases the voice's currentlyPlayingSound refcount, leaving the existing
        // sounds in the sampler intact and ready for new MIDI notes.
        //
        // New sequence: atomic flag clears + forceStop + allNotesOff + loop restore.
        // No heap allocations, no disk writes, all steps complete in microseconds.

        // Step 1: Silence audio thread immediately — non-blocking atomic store.
        pad().muteOutput.store(true);

        // Step 2: Clear freezeActive on all sounds so stopNote() works normally from now on.
        for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
            if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
                sound->freezeActive.store(false);

        // Step 3: Force-stop all voices — directly releases currentlyPlayingSound refcount.
        // Safe: muteOutput=true guarantees the audio thread is not inside renderNextBlock.
        pad().forceStopAllVoices();

        // Step 4: Belt-and-suspenders JUCE voice-state reset (no tail-off).
        pad().getSynthesiser().allNotesOff(0, false);

        // Step 5: Restore loop state on existing sounds (sounds stay in sampler — no rebuild needed).
        const bool loopOn = sampleCard.isLoopEnabled();
        pad().loopEnabled.store(loopOn);
        for (int i = 0; i < pad().getSynthesiser().getNumSounds(); ++i)
            if (auto* sound = dynamic_cast<LoopingSamplerSound*>(pad().getSynthesiser().getSound(i).get()))
                sound->loopEnabled.store(loopOn);

        // Step 6: Resume audio output.
        pad().muteOutput.store(false);

        const juce::int64 elapsed = juce::Time::getMillisecondCounter() - t0;
    }
}

void MainComponent::activateMnFreezeForPad(int padIdx, bool nowActive, float velocity)
{
    // Message thread only. Activates or deactivates MNFreeze on an arbitrary pad engine
    // so freeze loops continue running regardless of which pad is selected in the UI.
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());

    if (!padManager.hasEngine(padIdx)) return;

    auto& engine = padManager.getEngine(padIdx);
    auto& mf     = padMnFreeze[padIdx];
    const bool isSelected = (padIdx == padManager.selectedPadIndex);

    if (nowActive)
    {
        // Save pre-freeze state (message thread — no race).
        mf.preVol  = engine.volumeGain.load();
        mf.preLoop = padManager.getSettings(padIdx).loopEnabled;

        // Scale volume by velocity × pad knob level.
        const float knobVol = padManager.getSettings(padIdx).volumeLevel;
        engine.volumeGain.store(juce::jlimit(0.0f, 1.0f, velocity * knobVol));

        // Enable freeze+loop on all sounds in this engine.
        for (int i = 0; i < engine.getSynthesiser().getNumSounds(); ++i)
            if (auto* snd = dynamic_cast<LoopingSamplerSound*>(engine.getSynthesiser().getSound(i).get()))
            {
                snd->freezeActive.store(true);
                snd->loopEnabled.store(true);
            }

        // Inject phantom noteOn if no voice is currently playing.
        if (!engine.isAnyVoiceActive() && !engine.samples.isEmpty() && engine.samples[0]->isValid())
        {
            const int noteToPlay = mf.note.load(std::memory_order_relaxed);
            engine.getSynthesiser().noteOn(1, noteToPlay, 0.8f);
        }

        padGrid.setMidiFreezeLocked(padIdx, true);

        // If the selected pad is the one being frozen, sync the sampleCard UI.
        if (isSelected)
        {
            sampleCard.setLoopButtonStateQuiet(true);
            sampleCard.setFreezeButtonStateQuiet(true);
        }
    }
    else
    {
        // Step 1: Silence audio thread immediately.
        engine.muteOutput.store(true);

        // Step 2: Clear freezeActive so stopNote() works normally.
        for (int i = 0; i < engine.getSynthesiser().getNumSounds(); ++i)
            if (auto* snd = dynamic_cast<LoopingSamplerSound*>(engine.getSynthesiser().getSound(i).get()))
                snd->freezeActive.store(false);

        // Step 3: Force-stop all voices.
        engine.forceStopAllVoices();

        // Step 4: Belt-and-suspenders JUCE voice-state reset.
        engine.getSynthesiser().allNotesOff(0, false);

        // Step 5: Restore loop state that was active before freeze.
        const bool loopOn = mf.preLoop;
        engine.loopEnabled.store(loopOn);
        for (int i = 0; i < engine.getSynthesiser().getNumSounds(); ++i)
            if (auto* snd = dynamic_cast<LoopingSamplerSound*>(engine.getSynthesiser().getSound(i).get()))
                snd->loopEnabled.store(loopOn);

        // Step 6: Restore volume.
        engine.volumeGain.store(mf.preVol);

        // Step 7: Resume audio output.
        engine.muteOutput.store(false);

        padGrid.setMidiFreezeLocked(padIdx, false);

        // If selected, sync sampleCard UI back to saved loop state.
        if (isSelected)
        {
            sampleCard.setLoopButtonStateQuiet(loopOn);
            sampleCard.setFreezeButtonStateQuiet(false);
        }
    }
}

void MainComponent::handleMidiLearn(int noteNumber, int channel)
{
    // Runs on the message thread (dispatched via callAsync in handleIncomingMidiMessage).
    // ALL work here is message-thread-safe.
    const double t0 = juce::Time::getMillisecondCounterHiRes();

    if (!isLearningMode)
        return;

    // Optional collision warning: these notes are reserved on the dedicated
    // Looper MIDI channel.  Learn still wins (priority is intentional).
    if (channel == looperMidiChannel && noteNumber >= 36 && noteNumber <= 56)
        sampleCard.showTrimToast ("Note is reserved for Looper MIDI on channel "
                                      + juce::String (looperMidiChannel), true);

    // Apply the learned channel too.  The routing gate and the per-pad MIDI gate
    // both match on note AND channel, so a sensor on a non-default channel would
    // otherwise be learned with the wrong channel and never re-trigger this pad.
    sampleCard.setMidiChannel (channel, /*notify=*/true);

    // Reassignment rule: whichever pad has its Learn button active keeps the new
    // note.  If another pad already owns this note, that pad loses the assignment
    // so the same sensor can move to a new pad without leaving a duplicate behind.
    const int targetPad = padManager.selectedPadIndex;
    bool reassigned = false;

    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        if (i == targetPad)
            continue;

        auto& ps = padManager.padSettings[i];
        if (ps.midiNote != noteNumber)
            continue;

        // Same note on a different (non-omni) channel is a different assignment.
        if (ps.midiChannel != 0 && ps.midiChannel != channel)
            continue;

        // Clear the MIDI routing assignment (note + channel).
        ps.midiNote    = -1;
        ps.midiChannel = -1;

        // Stop any note this pad is currently holding (it no longer owns this
        // note), but KEEP its sample + sounds so it stays tappable on screen.
        // The per-pad MIDI gate in PadManager::renderNextBlock stops it from
        // answering the stolen note over MIDI.
        if (padManager.hasEngine(i))
            padManager.getEngine(i).forceStopAllVoices();

        // MNFreeze intercept keys off the same note — detach it too.
        padMnFreeze[i].note.store(-1, std::memory_order_relaxed);
        padMnFreeze[i].ch  .store(-1, std::memory_order_relaxed);

        reassigned = true;
    }

    if (reassigned)
        markKitDirty();

    // setMidiNoteFromLearn:
    //   1. Updates the card note display
    //   2. Fires midiNoteChanged listener → updates sample->rootNote + calls updateSamplerSounds()
    //      (exactly one rebuild — do NOT call updateSamplerSounds() again below)
    //   3. Deactivates learn mode and fires learningModeChanged(false)
    sampleCard.setMidiNoteFromLearn(noteNumber);

    // updateSamplerSounds() was already called inside midiNoteChanged listener above.
    // Pad settings are captured inside midiNoteChanged.
}

//==============================================================================
// Session persistence methods
void MainComponent::loadLastSession()
{
    // Audio settings are restored by JUCE's device manager; MIDI below; then
    // the last kit/session is reloaded a moment after construction so the
    // pad map and samples survive a restart.

    // ── Restore MIDI device ────────────────────────────────────────────────────────
    // getAvailableDevices() can be empty this early in construction, so if the
    // saved device isn't found yet we arm a retry (maybeRestoreMidiDevice, run on
    // the 500 ms timer) instead of giving up. (The two Jaiba boards need no
    // restore at all — they are auto-detected by name on the same timer.)
    juce::String savedDevice = configManager->getMidiDevice();
    if (savedDevice.isNotEmpty() && ! savedDevice.startsWithIgnoreCase ("Jaiba "))
    {
        midiRestoreName = savedDevice;
        midiRestoreAttempts = 0;
        maybeRestoreMidiDevice();   // immediate first attempt
    }

    // Start with an empty untitled in-memory session — 16 banks, no files, no disk writes.
    gjmManager.reset();
    seqPattern = gjmManager.sequenceSlots[gjmManager.activeSlot];
    sampleCard.refreshSequencer();
    applyActiveTempo();
    refreshSeqTempoUI();
    stopSequencer();
    publishSeqPattern();
    applySeqOptions();
    globalControlsBar.setBankIndex (1);
    globalControlsBar.setMaxBank (GjmManager::kNumBanks);
    updateGjmUI();

    padGrid.selectPad(0);

    // ── Restore FFT visualizer sensitivity (defaults to 1.0 if never saved) ─────────
    fftVisualizer.setSensitivity(configManager->getVizSensitivity());

    // Reload the last saved setup after construction finishes: loadKitFromFile/
    // loadGjmFromFile touch the UI and start background preload jobs, which is
    // not safe from inside the constructor's initial setup.
    juce::Component::SafePointer<MainComponent> safeThis (this);
    juce::Timer::callAfterDelay (700, [safeThis]() mutable
    {
        if (safeThis != nullptr)
            safeThis->restoreLastSavedSetup();
    });
}

void MainComponent::saveOutgoingSampleState()
{
    // In-memory only — capture outgoing pad state so pad switching is instant.
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
}

void MainComponent::saveCurrentSampleState()
{
    // In-memory only — no disk writes during runtime.
    // State is only written to disk when the user explicitly saves a kit.
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
    kitIsDirty          = true;
    gjmManager.isDirty  = true;
    updateGjmUI();
}

void MainComponent::selectGlobalPad (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= PadManager::kNumGlobalPads) return;

    // Selecting a G pad switches the Rec tab into transfer mode, which has no
    // Stop button — cancel any active input capture first.
    if (inputRecordActive.load (std::memory_order_relaxed))
        cancelInputRecording();

    // Save outgoing state before switching source.
    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    // Deselect current kit pad — restore to Loaded/Empty color without firing onPadSelected.
    padGrid.clearSelection();

    padSelectionSource      = PadSelectionSource::Global;
    selectedGlobalPadIndex  = slotIdx;
    globalLoopColumn.selectSlot (slotIdx);

    auto& gs = padManager.globalSettings[slotIdx];

    // Show in SampleCard — read from the global engine if audio is loaded.
    auto& engine = padManager.getGlobalEngine (slotIdx);

    // Always update MIDI/settings display from globalSettings — even for empty engines.
    // Without this, MIDI labels from the previously selected kit pad persist in the SampleCard.
    sampleCard.updateUIFromSettings (gs);
    baseTuningLabel.setHz (gs.baseTuningHz);

    // Metronome beep level follows the displayed G pad too.
    metronomeVolume.store (juce::jlimit (0.0f, 1.0f, gs.metronomeVolume),
                           std::memory_order_relaxed);

    if (engine.hasSampleLoaded())
    {
        sampleCard.setEmptyState (false);

        sampleCard.setWaveformFileOnly (juce::File (gs.sampleFilePath),
                                        engine.getPeakNumSamples(),
                                        engine.getPeakSampleRate());
        sampleCard.setAudioPeaksFromBuffer (engine.getPeakBins(),
                                             engine.getPeakNumBins(),
                                             engine.getPeakNumCh(),
                                             engine.getPeakNumSamples(),
                                             engine.getPeakSampleRate());
        sampleCard.setStartPoint (gs.startPointSeconds);
        if (gs.endPointSeconds > 0.0)
            sampleCard.setEndPoint (gs.endPointSeconds);
        sampleCard.restoreZoomAndScroll (gs.zoomLevel, gs.zoomScrollPosition);

        // Push EQ + pad gain + normalize to engine
        applyAudioSettingsToEngine (engine, gs);
    }
    else
    {
        sampleCard.setEmptyState (true);
    }

    // Switch Rec tab to G-pad transfer mode.
    sampleCard.setRecGlobalPadMode(true, slotIdx);
}

void MainComponent::toggleGlobalPadPlayback (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= PadManager::kNumGlobalPads) return;

    auto& gs     = padManager.globalSettings[slotIdx];
    auto& engine = padManager.getGlobalEngine (slotIdx);

    if (!engine.hasSampleLoaded()) return;

    if (globalPadPlaying[slotIdx])
    {
        // Stop — MNFreeze-style: mute → clear freeze → force-stop → restore loop state.
        globalPadPlaying[slotIdx] = false;
        engine.muteOutput.store (true);

        for (int i = 0; i < engine.getSynthesiser().getNumSounds(); ++i)
            if (auto* snd = dynamic_cast<LoopingSamplerSound*> (engine.getSynthesiser().getSound (i).get()))
                snd->freezeActive.store (false);

        engine.forceStopAllVoices();
        engine.allNotesOff (0, false);

        // Restore the loop state that was configured in the pad settings.
        const bool loopOn = gs.loopEnabled;
        engine.loopEnabled.store (loopOn);
        for (int i = 0; i < engine.getSynthesiser().getNumSounds(); ++i)
            if (auto* snd = dynamic_cast<LoopingSamplerSound*> (engine.getSynthesiser().getSound (i).get()))
                snd->loopEnabled.store (loopOn);

        engine.muteOutput.store (false);
        globalLoopColumn.setSlotPlaying (slotIdx, false);

        // Sync SampleCard loop/freeze buttons when this G pad is currently displayed.
        if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex == slotIdx)
        {
            sampleCard.setLoopButtonStateQuiet (gs.loopEnabled);
            sampleCard.setFreezeButtonStateQuiet (false);
        }
    }
    else
    {
        // Start — MNFreeze-style: set freeze+loop on sounds, inject noteOn if silent.
        globalPadPlaying[slotIdx] = true;

        for (int i = 0; i < engine.getSynthesiser().getNumSounds(); ++i)
            if (auto* snd = dynamic_cast<LoopingSamplerSound*> (engine.getSynthesiser().getSound (i).get()))
            {
                snd->freezeActive.store (true);
                snd->loopEnabled.store (true);
            }
        engine.loopEnabled.store (true);

        // Inject a phantom noteOn if no voice is currently active.
        // MUST use the sample's rootNote, not gs.midiNote — the LoopingSamplerSound's
        // noteRange has only the rootNote bit set, so a noteOn on any other number
        // finds no matching sound and produces silence.
        if (!engine.isAnyVoiceActive())
        {
            int note = 60;
            {
                juce::ScopedLock lock (engine.sampleLock);
                if (engine.selectedSampleIndex >= 0 &&
                    engine.selectedSampleIndex < engine.samples.size())
                    note = juce::jlimit (0, 127,
                        engine.samples[engine.selectedSampleIndex]->rootNote);
            }
            engine.getSynthesiser().noteOn (1, note, 0.8f);
        }

        globalLoopColumn.setSlotPlaying (slotIdx, true);

        // Sync SampleCard loop/freeze buttons when this G pad is currently displayed.
        if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex == slotIdx)
        {
            sampleCard.setLoopButtonStateQuiet (true);
            sampleCard.setFreezeButtonStateQuiet (true);
        }
    }
}

void MainComponent::captureGlobalPadFromSampleCard (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= PadManager::kNumGlobalPads) return;
    auto& gs     = padManager.globalSettings[slotIdx];
    auto& engine = padManager.getGlobalEngine (slotIdx);

    // Sample file path
    {
        juce::ScopedLock lock (engine.sampleLock);
        if (engine.selectedSampleIndex >= 0 &&
            engine.selectedSampleIndex < engine.samples.size())
        {
            gs.sampleFilePath = engine.samples[engine.selectedSampleIndex]->file.getFullPathName();
        }
    }

    gs.pitchCents      = sampleCard.getPitchOffset();
    gs.basePitchOffset = sampleCard.getBasePitchOffset();
    gs.centerPitchCents = sampleCard.getCenterPitchOffset();
    gs.tuneApplied      = sampleCard.isTuneApplied();
    gs.pitchManual      = sampleCard.isPitchManual();
    gs.baseTuningHz    = sampleCard.getBaseTuningHz();

    gs.loopEnabled    = sampleCard.isLoopEnabled();
    gs.oneShotEnabled = sampleCard.isOneShotEnabled();
    gs.reverseEnabled = sampleCard.isReverseEnabled();
    gs.bounceEnabled  = sampleCard.isBounceEnabled();

    gs.volumeLevel  = sampleCard.getVolume();
    gs.metronomeVolume = sampleCard.getMetronomeVolume();
    gs.normEnabled  = sampleCard.isNormEnabled();
    gs.normTargetDb = sampleCard.getNormTargetDb();

    gs.adsrEnabled   = sampleCard.isAdsrEnabled();
    gs.adsrAttackMs  = sampleCard.getAdsrAttackMs();
    gs.adsrDecayMs   = sampleCard.getAdsrDecayMs();
    gs.adsrSustain   = sampleCard.getAdsrSustain();
    gs.adsrReleaseMs = sampleCard.getAdsrReleaseMs();

    gs.padGain   = sampleCard.getEqGain();
    gs.eqEnabled = sampleCard.isEqEnabled();
    gs.eq1Freq   = sampleCard.getEqBandFreq(0); gs.eq1Gain = sampleCard.getEqBandGain(0);
    gs.eq1Q      = sampleCard.getEqBandQ(0);    gs.eq1Mode = engine.eqFilterModes[0];
    gs.eq2Freq   = sampleCard.getEqBandFreq(1); gs.eq2Gain = sampleCard.getEqBandGain(1);
    gs.eq2Q      = sampleCard.getEqBandQ(1);    gs.eq2Mode = engine.eqFilterModes[1];
    gs.eq3Freq   = sampleCard.getEqBandFreq(2); gs.eq3Gain = sampleCard.getEqBandGain(2);
    gs.eq3Q      = sampleCard.getEqBandQ(2);    gs.eq3Mode = engine.eqFilterModes[2];

    // Markers
    {
        juce::ScopedLock lock (engine.sampleLock);
        if (engine.selectedSampleIndex >= 0 &&
            engine.selectedSampleIndex < engine.samples.size())
        {
            gs.startPointSeconds = engine.samples[engine.selectedSampleIndex]->startPointSeconds;
            gs.endPointSeconds   = engine.samples[engine.selectedSampleIndex]->endPointSeconds;
        }
    }

    gs.midiNote    = sampleCard.getMidiNote();
    gs.midiChannel = sampleCard.getMidiChannel();
    gs.activeTab   = sampleCard.getActiveTabIndex();

    // Update column label
    globalLoopColumn.setSlotName (slotIdx,
        gs.sampleFilePath.isEmpty()
            ? juce::String{}
            : juce::File (gs.sampleFilePath).getFileName());
}

void MainComponent::saveGlobalPadStateFromEngine (int slotIdx)
{
    // Saves globalSettings[slotIdx] in a way that is safe to call even when a different
    // pad is displayed in the SampleCard.
    //
    // The key difference from captureGlobalPadFromSampleCard:
    //   - Audio state (sample path, markers) is always read from the engine — authoritative.
    //   - SampleCard state (pitch, ADSR, EQ, MIDI, etc.) is read ONLY when this G pad is
    //     the one currently shown.  When a different pad is shown, the existing values in
    //     globalSettings[slotIdx] are left untouched — they were set correctly the last
    //     time this G pad was displayed.
    if (slotIdx < 0 || slotIdx >= PadManager::kNumGlobalPads) return;

    auto& gs     = padManager.globalSettings[slotIdx];
    auto& engine = padManager.getGlobalEngine (slotIdx);

    // Always read audio / sample path from the engine — it is authoritative.
    {
        juce::ScopedLock lock (engine.sampleLock);
        if (engine.selectedSampleIndex >= 0 &&
            engine.selectedSampleIndex < engine.samples.size())
        {
            gs.sampleFilePath    = engine.samples[engine.selectedSampleIndex]->file.getFullPathName();
            gs.startPointSeconds = engine.samples[engine.selectedSampleIndex]->startPointSeconds;
            gs.endPointSeconds   = engine.samples[engine.selectedSampleIndex]->endPointSeconds;
        }
    }

    // Read SampleCard values only when this G pad is the one currently displayed.
    // If a kit pad or a different G pad is shown, the SampleCard holds stale/foreign data
    // and reading it would corrupt this G pad's settings (particularly midiNote/midiChannel).
    if (padSelectionSource == PadSelectionSource::Global && selectedGlobalPadIndex == slotIdx)
    {
        captureGlobalPadFromSampleCard (slotIdx);
    }
}

void MainComponent::updateGlobalPadVisuals()
{
    for (int g = 0; g < PadManager::kNumGlobalPads; ++g)
    {
        const auto& gs = padManager.globalSettings[g];
        if (gs.sampleFilePath.isEmpty())
        {
            globalLoopColumn.setSlotName  (g, {});
            globalLoopColumn.setSlotState (g, GlobalLoopColumn::SlotState::Empty);
        }
        else
        {
            globalLoopColumn.setSlotName  (g, juce::File(gs.sampleFilePath).getFileName());
            globalLoopColumn.setSlotPlaying (g, globalPadPlaying[g]);
        }
    }
}

void MainComponent::transferKitPadToGlobal(int kitPadIdx, int globalPadIdx)
{
    if (kitPadIdx < 0 || kitPadIdx >= PadManager::kMaxPads) return;
    if (globalPadIdx < 0 || globalPadIdx >= PadManager::kNumGlobalPads) return;

    auto& srcEngine   = padManager.getEngine(kitPadIdx);
    auto& dstEngine   = padManager.getGlobalEngine(globalPadIdx);
    auto& srcSettings = padManager.padSettings[kitPadIdx];
    auto& dstSettings = padManager.globalSettings[globalPadIdx];

    // Read source sample under lock.
    std::shared_ptr<juce::AudioBuffer<float>> srcAudio;
    double srcSampleRate  = 0.0;
    int    srcNumChannels = 0;
    int    srcRootNote    = 60;
    double srcStartSec    = 0.0, srcEndSec = -1.0;
    juce::File srcFile;
    {
        juce::ScopedLock lock(srcEngine.sampleLock);
        if (srcEngine.samples.size() == 0 || srcEngine.selectedSampleIndex < 0)
        {
            juce::MessageManager::callAsync([this, kitPadIdx] {
                sampleCard.showTrimToast("Kit Pad " + juce::String(kitPadIdx + 1) + " has no sample", true);
            });
            return;
        }
        const auto* smp = srcEngine.samples[srcEngine.selectedSampleIndex];
        srcAudio       = smp->audioData;
        srcSampleRate  = smp->sampleRate;
        srcNumChannels = smp->numChannels;
        srcRootNote    = smp->rootNote;
        srcStartSec    = smp->startPointSeconds;
        srcEndSec      = smp->endPointSeconds;
        srcFile        = smp->file;
    }

    if (!srcAudio || srcAudio->getNumSamples() == 0)
    {
        sampleCard.showTrimToast("Kit Pad " + juce::String(kitPadIdx + 1) + " has no audio", true);
        return;
    }

    // Stop any playing loop on the destination global pad.
    if (globalPadPlaying[globalPadIdx])
    {
        globalPadPlaying[globalPadIdx] = false;
        dstEngine.muteOutput.store(true);
        dstEngine.clearActiveSoundFlags();
        dstEngine.forceStopAllVoices();
        dstEngine.allNotesOff(0, false);
        dstEngine.muteOutput.store(false);
        globalLoopColumn.setSlotPlaying(globalPadIdx, false);
    }

    // Copy playback settings from source kit pad, but preserve the global pad's own
    // MIDI assignment. Global pads have independent MIDI routing; inheriting the kit
    // pad's midiNote would cause them to intercept that note away from the kit pad.
    const int savedMidiNote    = dstSettings.midiNote;
    const int savedMidiChannel = dstSettings.midiChannel;
    dstSettings              = srcSettings;
    dstSettings.padIndex     = PadManager::kMaxPads + globalPadIdx;
    dstSettings.sampleFilePath = srcFile.getFullPathName();
    dstSettings.midiNote    = savedMidiNote;
    dstSettings.midiChannel = savedMidiChannel;

    // Install copied sample in destination engine.
    dstEngine.muteOutput.store(true);
    dstEngine.clearActiveSoundFlags();
    dstEngine.forceStopAllVoices();
    dstEngine.clearSoundsAndVoices();

    {
        juce::ScopedLock lock(dstEngine.sampleLock);
        dstEngine.samples.clear();
        dstEngine.selectedSampleIndex = -1;

        auto* copy          = new PadAudioEngine::MappedSample();
        copy->file          = srcFile;
        copy->name          = srcFile.getFileNameWithoutExtension();
        copy->rootNote      = srcRootNote;
        copy->lowNote       = srcRootNote;
        copy->highNote      = srcRootNote;
        copy->audioData     = srcAudio;           // shared_ptr — safe, read-only
        copy->sampleRate    = srcSampleRate;
        copy->numChannels   = srcNumChannels;
        copy->lengthInSamples = srcAudio->getNumSamples();
        copy->startPointSeconds = srcStartSec;
        copy->endPointSeconds   = srcEndSec;
        dstEngine.samples.add(copy);
        dstEngine.selectedSampleIndex = 0;
    }

    // Build the LoopingSamplerSound for the destination engine.
    {
        juce::ScopedLock lock(dstEngine.sampleLock);
        const auto* smp = dstEngine.samples[0];

        class DummyAudioReader : public juce::AudioFormatReader
        {
        public:
            DummyAudioReader(double sr, unsigned int ch)
                : juce::AudioFormatReader(nullptr, "Dummy")
            { sampleRate = sr; numChannels = ch; lengthInSamples = 1; bitsPerSample = 32; usesFloatingPointData = true; }
            bool readSamples(int* const* dest, int numDest, int startOff,
                             juce::int64, int num) override
            {
                for (int ch = 0; ch < numDest; ++ch)
                    if (dest[ch]) memset(reinterpret_cast<float*>(dest[ch]) + startOff, 0, (size_t)num * sizeof(float));
                return true;
            }
        };
        DummyAudioReader dummyReader(smp->sampleRate, (unsigned int)smp->numChannels);

        const juce::int64 bufTotal  = (juce::int64)smp->audioData->getNumSamples();
        juce::int64 startSmp = 0;
        juce::int64 endSmp   = juce::jmax((juce::int64)1, bufTotal - 1);
        if (smp->startPointSeconds > 0.0 && smp->sampleRate > 0)
            startSmp = juce::jlimit((juce::int64)0, endSmp - 1, (juce::int64)(smp->startPointSeconds * smp->sampleRate));
        if (smp->endPointSeconds > 0.0 && smp->sampleRate > 0)
            endSmp = juce::jlimit(startSmp + 1, bufTotal - 1, (juce::int64)(smp->endPointSeconds * smp->sampleRate));

        juce::BigInteger noteRange;
        noteRange.setRange(0, 128, false);
        noteRange.setBit(juce::jlimit(0, 127, smp->rootNote));

        auto* sound = new LoopingSamplerSound(
            smp->name, dummyReader, noteRange,
            smp->rootNote, smp->attack, smp->release, 10.0);
        sound->fullAudioData = smp->audioData;
        sound->startSampleAtomic.store(startSmp);
        sound->endSampleAtomic.store(endSmp);
        sound->loopEnabled.store(dstSettings.loopEnabled);
        sound->pitchOffsetAtomic.store(dstSettings.pitchCents);
        sound->oneShotEnabled.store(dstSettings.oneShotEnabled);
        sound->reverseEnabled.store(dstSettings.reverseEnabled);
        sound->bounceEnabled.store(dstSettings.bounceEnabled);
        sound->customAdsrEnabled.store(dstSettings.adsrEnabled);
        sound->customAdsrAttackMs.store(dstSettings.adsrAttackMs);
        sound->customAdsrDecayMs.store(dstSettings.adsrDecayMs);
        sound->customAdsrSustain.store(dstSettings.adsrSustain);
        sound->customAdsrReleaseMs.store(dstSettings.adsrReleaseMs);
        dstEngine.getSynthesiser().addSound(sound);
    }
    dstEngine.muteOutput.store(false);

    // Mirror peak cache so waveform shows without disk I/O.
    dstEngine.storePeakCache(srcEngine.getPeakBins(),
                              srcEngine.getPeakNumBins(),
                              srcEngine.getPeakNumCh(),
                              srcEngine.getPeakNumSamples(),
                              srcEngine.getPeakSampleRate());

    // Update G pad column visual.
    globalLoopColumn.setSlotName(globalPadIdx, srcFile.getFileName());

    // If this G pad is currently selected, refresh the SampleCard waveform.
    if (padSelectionSource == PadSelectionSource::Global
        && selectedGlobalPadIndex == globalPadIdx)
    {
        sampleCard.setEmptyState(false);
        sampleCard.updateUIFromSettings(dstSettings);
        sampleCard.setWaveformFileOnly(srcFile,
                                        dstEngine.getPeakNumSamples(),
                                        dstEngine.getPeakSampleRate());
        sampleCard.setAudioPeaksFromBuffer(dstEngine.getPeakBins(),
                                            dstEngine.getPeakNumBins(),
                                            dstEngine.getPeakNumCh(),
                                            dstEngine.getPeakNumSamples(),
                                            dstEngine.getPeakSampleRate());
        sampleCard.setStartPoint(srcStartSec);
        if (srcEndSec > 0.0) sampleCard.setEndPoint(srcEndSec);
    }

    sampleCard.showTrimToast("Transferred Pad " + juce::String(kitPadIdx + 1)
                              + " -> G" + juce::String(globalPadIdx + 1));

    // Drop the source kit pad — its sample now lives in the G pad engine.
    // This mirrors switchGjmBank's empty-pad clearing logic.
    srcEngine.muteOutput.store (true);
    srcEngine.clearActiveSoundFlags();
    srcEngine.forceStopAllVoices();
    srcEngine.clearSoundsAndVoices();
    srcEngine.allNotesOff (0, false);
    {
        juce::ScopedLock lock (srcEngine.sampleLock);
        srcEngine.samples.clear();
        srcEngine.selectedSampleIndex = 0;
    }
    srcEngine.clearPeakCache();
    srcEngine.muteOutput.store (false);

    padManager.padSettings[kitPadIdx].sampleFilePath = {};
    padGrid.setPadSampleName (kitPadIdx, {});

    // If this kit pad is currently displayed in the SampleCard, show empty state.
    if (padSelectionSource == PadSelectionSource::Bank
        && padManager.selectedPadIndex == kitPadIdx)
    {
        sampleCard.setEmptyState (true);
    }

    // The source pad may have been the bank's last sound — refresh the bank label.
    updateGjmUI();
}

void MainComponent::dropGlobalPad(int globalPadIdx)
{
    if (globalPadIdx < 0 || globalPadIdx >= PadManager::kNumGlobalPads) return;

    auto& engine = padManager.getGlobalEngine(globalPadIdx);

    // Stop playback if running.
    if (globalPadPlaying[globalPadIdx])
    {
        globalPadPlaying[globalPadIdx] = false;
        engine.muteOutput.store(true);
        engine.clearActiveSoundFlags();
        engine.forceStopAllVoices();
        engine.allNotesOff(0, false);
        engine.muteOutput.store(false);
        globalLoopColumn.setSlotPlaying(globalPadIdx, false);
    }

    // Clear audio engine.
    engine.muteOutput.store(true);
    engine.clearActiveSoundFlags();
    engine.forceStopAllVoices();
    engine.clearSoundsAndVoices();
    {
        juce::ScopedLock lock(engine.sampleLock);
        engine.samples.clear();
        engine.selectedSampleIndex = -1;
    }
    engine.clearPeakCache();
    engine.muteOutput.store(false);

    // Reset settings — disable MIDI routing so the empty G pad does not
    // accidentally fire on the default midiNote=60 from PadSettings{}.
    padManager.globalSettings[globalPadIdx] = PadSettings{};
    padManager.globalSettings[globalPadIdx].padIndex     = PadManager::kMaxPads + globalPadIdx;
    padManager.globalSettings[globalPadIdx].midiNote     = -1;
    padManager.globalSettings[globalPadIdx].midiChannel  = -1;

    // Update column visual.
    globalLoopColumn.setSlotName (globalPadIdx, {});
    globalLoopColumn.setSlotState(globalPadIdx, GlobalLoopColumn::SlotState::Empty);

    // If this G pad is currently selected, show empty state.
    if (padSelectionSource == PadSelectionSource::Global
        && selectedGlobalPadIndex == globalPadIdx)
    {
        sampleCard.setEmptyState(true);
    }
}

void MainComponent::captureSampleCardToPadSettings(int padIdx)
{
    // If a global loop pad is currently selected in the SampleCard, capture to that instead.
    if (padSelectionSource == PadSelectionSource::Global)
    {
        if (selectedGlobalPadIndex >= 0 && selectedGlobalPadIndex < PadManager::kNumGlobalPads)
            captureGlobalPadFromSampleCard (selectedGlobalPadIndex);
        return;
    }

    if (padIdx < 0 || padIdx >= PadManager::kMaxPads) return;
    auto& ps = padManager.getSettings(padIdx);
    auto& engine = padManager.getEngine(padIdx);

    // Sample file path
    {
        juce::ScopedLock lock(engine.sampleLock);
        if (engine.selectedSampleIndex >= 0 &&
            engine.selectedSampleIndex < engine.samples.size())
        {
            ps.sampleFilePath = engine.samples[engine.selectedSampleIndex]->file.getFullPathName();
        }
    }

    // Pitch
    ps.pitchCents      = sampleCard.getPitchOffset();
    ps.basePitchOffset = sampleCard.getBasePitchOffset();
    ps.centerPitchCents = sampleCard.getCenterPitchOffset();
    ps.tuneApplied      = sampleCard.isTuneApplied();
    ps.pitchManual      = sampleCard.isPitchManual();
    ps.baseTuningHz    = sampleCard.getBaseTuningHz();
    ps.pitchStepCents  = 100; // getGridInterval()-style — use existing SampleCard if needed

    // Detected note (may be empty for unpitched material)
    ps.detectedNoteName = sampleCard.getDetectedNoteName();
    ps.detectedFreqHz   = sampleCard.getDetectedFreqHz();

    // Playback modes
    ps.loopEnabled    = sampleCard.isLoopEnabled();
    ps.oneShotEnabled = sampleCard.isOneShotEnabled();
    ps.reverseEnabled = sampleCard.isReverseEnabled();
    ps.bounceEnabled  = sampleCard.isBounceEnabled();
    ps.mnFreezeEnabled = sampleCard.isMnFreezeEnabled();

    // Volume + normalize
    ps.volumeLevel  = sampleCard.getVolume();
    ps.metronomeVolume = sampleCard.getMetronomeVolume();
    ps.normEnabled  = sampleCard.isNormEnabled();
    ps.normTargetDb = sampleCard.getNormTargetDb();

    // ADSR
    ps.adsrEnabled   = sampleCard.isAdsrEnabled();
    ps.adsrAttackMs  = sampleCard.getAdsrAttackMs();
    ps.adsrDecayMs   = sampleCard.getAdsrDecayMs();
    ps.adsrSustain   = sampleCard.getAdsrSustain();
    ps.adsrReleaseMs = sampleCard.getAdsrReleaseMs();

    // EQ
    ps.padGain   = sampleCard.getEqGain();
    ps.pan       = sampleCard.getPan();
    ps.keysEnabled = sampleCard.isKeysEnabled();
    ps.eqEnabled = sampleCard.isEqEnabled();
    ps.eq1Freq   = sampleCard.getEqBandFreq(0); ps.eq1Gain = sampleCard.getEqBandGain(0);
    ps.eq1Q      = sampleCard.getEqBandQ(0);    ps.eq1Mode = engine.eqFilterModes[0];
    ps.eq2Freq   = sampleCard.getEqBandFreq(1); ps.eq2Gain = sampleCard.getEqBandGain(1);
    ps.eq2Q      = sampleCard.getEqBandQ(1);    ps.eq2Mode = engine.eqFilterModes[1];
    ps.eq3Freq   = sampleCard.getEqBandFreq(2); ps.eq3Gain = sampleCard.getEqBandGain(2);
    ps.eq3Q      = sampleCard.getEqBandQ(2);    ps.eq3Mode = engine.eqFilterModes[2];

    // FX (delay + reverb)
    ps.fxDelayEnabled  = sampleCard.isFxDelayEnabled();
    ps.fxDelayTimeSec  = sampleCard.getFxDelayTimeSec();
    ps.fxDelayFeedback = sampleCard.getFxDelayFeedback();
    ps.fxDelayMix      = sampleCard.getFxDelayMix();
    ps.fxReverbEnabled = sampleCard.isFxReverbEnabled();
    ps.fxReverbSize    = sampleCard.getFxReverbSize();
    ps.fxReverbDamping = sampleCard.getFxReverbDamping();
    ps.fxReverbMix     = sampleCard.getFxReverbMix();

    // Markers
    {
        juce::ScopedLock lock(engine.sampleLock);
        if (engine.selectedSampleIndex >= 0 &&
            engine.selectedSampleIndex < engine.samples.size())
        {
            ps.startPointSeconds = engine.samples[engine.selectedSampleIndex]->startPointSeconds;
            ps.endPointSeconds   = engine.samples[engine.selectedSampleIndex]->endPointSeconds;
        }
    }

    // Transient detection
    ps.transientDetectionEnabled = sampleCard.isTransientDetectionEnabled();
    ps.transientThreshold        = (float)sampleCard.getTransientThreshold();

    // Grid snap
    ps.gridSnapEnabled     = sampleCard.isGridSnapEnabled();
    ps.gridResolutionIndex = sampleCard.getGridResolutionIndex();

    // MIDI routing
    ps.midiNote    = sampleCard.getMidiNote();
    ps.midiChannel = sampleCard.getMidiChannel();

    // Active tab
    ps.activeTab = sampleCard.getActiveTabIndex();

    // Anything captured into the sequencer from this pad follows it, so Loop,
    // OneShot and the start/end trim reach the tracks without re-recording.
    refreshSeqTracksFromPad (padIdx);
}

void MainComponent::saveCurrentSession()
{
    // No-op — runtime state is only written to disk when the user saves a kit explicitly.
    captureSampleCardToPadSettings(padManager.selectedPadIndex);
}

bool MainComponent::hasAnySamplesLoaded() const
{
    // Check the active pad first.
    {
        juce::ScopedLock lock(pad().sampleLock);
        if (!pad().samples.isEmpty())
            return true;
    }

    // Check all other pads' in-memory settings for a saved file path.
    for (int i = 0; i < PadManager::kMaxPads; ++i)
    {
        if (i == padManager.selectedPadIndex) continue;
        if (padManager.padSettings[i].sampleFilePath.isNotEmpty())
            return true;
    }

    return false;
}

void MainComponent::requestQuit()
{
    // Persist the whole setup before exiting. The old "Save Session?" prompt
    // lost pad/MIDI-learn edits whenever the user closed without saving; the
    // instrument now comes back exactly as it was. (A crash/power cut is
    // covered by the 30 s periodic autosave in updateDeviceInfo.)
    captureSampleCardToPadSettings (padManager.selectedPadIndex);
    autosaveCurrentSetup();

    juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

bool MainComponent::isValidMidiDevice(const juce::String& deviceName)
{
    auto devices = juce::MidiInput::getAvailableDevices();
    for (auto& device : devices)
    {
        if (device.name == deviceName)
            return true;
    }
    return false;
}

void MainComponent::midiDeviceChanged(const juce::String& newDevice)
{
    // A manual selection (or disable) supersedes any pending auto-restore.
    midiRestoreName.clear();
    midiRestoreAttempts = 0;
    currentMidiDeviceName = newDevice;
    saveCurrentSession();
    // Persist the MIDI device across restarts (saveCurrentSession() is a
    // disk no-op by design). Also covers "MIDI disabled" (empty name).
    configManager->saveMidiDevice(newDevice);
}

// Tries to open the saved MIDI device if it has become available. Called from
// the 500 ms timer (via updateDeviceInfo) while midiRestoreName is armed, so a
// device whose enumeration lags app startup still gets reconnected.
void MainComponent::maybeRestoreMidiDevice()
{
    if (midiInput != nullptr || midiRestoreName.isEmpty())
        return;

    // Jaiba boards are auto-detected; a stale manual selection pointing at one
    // must not open a second handle on the same port.
    if (midiRestoreName.startsWithIgnoreCase ("Jaiba "))
    {
        midiRestoreName.clear();
        return;
    }

    if (++midiRestoreAttempts > 40)   // ~20 s of 500 ms ticks, then give up
    {
        midiRestoreName.clear();
        return;
    }

    auto devices = juce::MidiInput::getAvailableDevices();
    for (auto& device : devices)
    {
        if (device.name == midiRestoreName)
        {
            midiInput = juce::MidiInput::openDevice(device.identifier, this);
            if (midiInput != nullptr)
            {
                midiInput->start();
                currentMidiDeviceName = midiRestoreName;
                midiRestoreName.clear();
            }
            return;
        }
    }
}

//==============================================================================
// Dual-board MIDI + setup persistence
//==============================================================================
juce::String MainComponent::autoMidiNamePrefix (int slot)
{
    if (slot == 0) return "Jaiba Right";
    if (slot == 1) return "Jaiba Left";
    return "Jaiba Knobs";
}

// Keeps both drum boards open. Their USB product strings are fixed in firmware
// ("Jaiba Right" / "Jaiba Left"), so a name match is enough — no ALSA client
// id is stored anywhere, and replug/reconnect just works on the next tick.
// Both inputs feed the existing single midiCollector, so no extra buffering
// and no added latency.
void MainComponent::updateAutoMidiInputs()
{
    auto devices = juce::MidiInput::getAvailableDevices();

    for (int slot = 0; slot < kNumAutoMidiInputs; ++slot)
    {
        const auto prefix = autoMidiNamePrefix (slot);

        const juce::MidiDeviceInfo* match = nullptr;
        for (auto& d : devices)
            if (d.name.startsWithIgnoreCase (prefix)) { match = &d; break; }

        if (autoMidiInputs[slot] != nullptr)
        {
            if (match == nullptr)
            {
                // Board went away (powered off / unplugged). Close it so the
                // next tick can reopen as soon as it enumerates again.
                autoMidiInputs[slot]->stop();
                autoMidiInputs[slot].reset();
                autoMidiConnected[slot] = false;
                DBG ("Auto MIDI: " + prefix + " disconnected");

                // The note-off for a held sensor pad died with the board. Panic
                // the drums only for the two sensor slots; losing the knob hub
                // must not silence the sensors.
                if (slot < 2)
                {
                    padManager.stopAllPads();
                    padManager.stopAllGlobalPads();
                }
            }
        }
        else if (match != nullptr)
        {
            juce::ScopedLock lock (midiLock);
            autoMidiInputs[slot] = juce::MidiInput::openDevice (match->identifier, this);
            if (autoMidiInputs[slot] != nullptr)
            {
                autoMidiInputs[slot]->start();
                autoMidiConnected[slot] = true;
                DBG ("Auto MIDI: " + prefix + " connected as " + match->name);
            }
        }
    }
}

//==============================================================================
// Knob hub fixed control map
//==============================================================================
// The ESP32 UI assigns one of its fixed controls to a knob; the hub sends that
// control's CC. The sampler owns the mapping from CC to parameter/action:
//
//   CC 20/52   selected pad pitch (14-bit: 20 = MSB, 52 = LSB)
//   CC 7       master volume
//   CC 22      selected pad volume
//   CC 23      filter cutoff (EQ band 1 frequency)
//   CC 24      resonance (EQ band 1 Q)
//   CC 25      attack (ADSR, selected pad)
//   CC 26      release (ADSR, selected pad)
//   CC 27      panic
//
// Only the hub's input is routed here, so a generic controller on the manual
// MIDI port cannot move these controls.
void MainComponent::handleKnobControlChange(int cc, int value)
{
    value = juce::jlimit(0, 127, value);

    // Hub mode toggle: CC 120 switches the whole hub between Pad Mode and
    // Looper Mode; existing Pad Mode mappings remain untouched.
    if (cc == 120)
    {
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this)]
        {
            if (safe == nullptr) return;
            auto* self = safe.getComponent();
            self->looperKnobModeChanged (! self->knobHubLooperMode);
        });
        return;
    }

    if (knobHubLooperMode)
    {
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this), cc, value]
        {
            if (safe == nullptr) return;
            auto* self = safe.getComponent();
            const int track = juce::jlimit (0, juce::jmax (0, self->looperEngine.getNumTracks() - 1),
                                            self->looperSelectedTrack);
            switch (cc)
            {
                case 20:  // pitch MSB (same as Pad Mode)
                    self->pitch14Msb_.store (value, std::memory_order_relaxed);
                    break;
                case 52:  // pitch LSB -> 14-bit pitch (same as Pad Mode)
                {
                    const int msb = self->pitch14Msb_.load (std::memory_order_relaxed);
                    self->applyKnobPitch14 ((msb << 7) | value);
                    break;
                }
                case 22:  // selected track volume
                    self->looperEngine.setVolume (track, value / 127.0f);
                    self->looperTrackVolumeChanged (track, value / 127.0f);
                    break;
                case 23:  // selected track feedback
                    self->looperFeedbackChanged (value / 127.0f);
                    break;
                case 24:  // master loop volume
                    self->looperVolumeChanged (value / 127.0f);
                    break;
                case 25:  // shared metronome volume
                    self->metronomeVolumeChanged (value / 127.0f);
                    break;
                case 26:  // shared monitor volume
                    self->monitorVolumeChanged (value / 127.0f);
                    break;
                case 27:  // reserved Loop Speed (not implemented as resampling)
                    break;
                case 7:   // keep master volume available in Looper Mode
                    self->masterVolumeKnob.setValue (value / 127.0, juce::sendNotificationSync);
                    break;
                default:
                    break;
            }
            self->updateLooperUi();
        });
        return;
    }

    if (cc == 20)
    {
        pitch14Msb_.store(value, std::memory_order_relaxed);
        return;
    }

    if (cc == 52)
    {
        const int msb = pitch14Msb_.load(std::memory_order_relaxed);
        const int fourteenBit = (msb << 7) | value;
        juce::MessageManager::callAsync([this, fourteenBit]
        {
            applyKnobPitch14(fourteenBit);
        });
        return;
    }

    if (cc == 7 || (cc >= 22 && cc <= 27))
    {
        juce::MessageManager::callAsync([this, cc, value]
        {
            applyKnobControl(cc, value);
        });
    }
}

void MainComponent::applyKnobPitch14(int value)
{
    // 0..16383 with centre 8192 maps to the SampleCard's -4800..+4800 cents.
    constexpr int centre = 8192;
    constexpr int halfRange = 8191;
    const int cents = juce::jlimit(-4800, 4800,
        (int)(((juce::int64)value - centre) * 4800 / halfRange));

    sampleCard.setPitchOffsetFromMidi(cents);
}

void MainComponent::applyEqBand(int band, float freq, float gainDb, float q)
{
    if (band < 0 || band > 2) return;

    float freqs[3] = { sampleCard.getEqBandFreq(0),
                       sampleCard.getEqBandFreq(1),
                       sampleCard.getEqBandFreq(2) };
    float gains[3] = { sampleCard.getEqBandGain(0),
                       sampleCard.getEqBandGain(1),
                       sampleCard.getEqBandGain(2) };
    float qs[3]    = { sampleCard.getEqBandQ(0),
                       sampleCard.getEqBandQ(1),
                       sampleCard.getEqBandQ(2) };

    freqs[band] = freq;
    gains[band] = gainDb;
    qs[band]    = q;

    // Enabling the EQ makes the knob audible even on a pad whose EQ was off.
    sampleCard.setEqParams(true,
                           freqs[0], gains[0], qs[0],
                           freqs[1], gains[1], qs[1],
                           freqs[2], gains[2], qs[2]);
}

void MainComponent::applyKnobControl(int cc, int value)
{
    switch (cc)
    {
        case 7:   // master volume
            masterVolumeKnob.setValue(value / 127.0, juce::sendNotificationSync);
            break;

        case 22:  // selected pad volume
            sampleCard.setVolumeFromMidi(value / 127.0f);
            break;

        case 23:  // filter cutoff — 20 Hz .. 20 kHz, logarithmic
        {
            const float freq = 20.0f * std::pow(1000.0f, value / 127.0f);
            applyEqBand(0, freq, sampleCard.getEqBandGain(0),
                        sampleCard.getEqBandQ(0));
            break;
        }

        case 24:  // resonance — 0.5 .. 10
        {
            const float q = 0.5f + (value / 127.0f) * 9.5f;
            applyEqBand(0, sampleCard.getEqBandFreq(0),
                        sampleCard.getEqBandGain(0), q);
            break;
        }

        case 25:  // attack — 0 .. 2000 ms
            sampleCard.setAdsrParams(true,
                                     (value / 127.0f) * 2000.0f,
                                     sampleCard.getAdsrDecayMs(),
                                     sampleCard.getAdsrSustain(),
                                     sampleCard.getAdsrReleaseMs());
            break;

        case 26:  // release — 0 .. 5000 ms
            sampleCard.setAdsrParams(true,
                                     sampleCard.getAdsrAttackMs(),
                                     sampleCard.getAdsrDecayMs(),
                                     sampleCard.getAdsrSustain(),
                                     (value / 127.0f) * 5000.0f);
            break;

        case 27:  // panic
            padManager.stopAllPads();
            padManager.stopAllGlobalPads();
            looperEngine.stopAllTracks();
            looperEngine.resetOverdubStates();
            looperOverdubActive = false;
            if (auto* device = deviceManager.getCurrentAudioDevice())
                midiCollector.reset(device->getCurrentSampleRate());
            break;

        default:
            break;
    }
}

juce::File MainComponent::getAutosaveFile() const
{
    // Sibling of JaibaSampler.settings, so it follows the same per-user folder.
    const auto dir = configManager->getPropertiesFile()->getFile().getParentDirectory();
    return dir.getChildFile ("last-session.jai");
}

// Writes the current pad map/kit/session in place. Called on quit and every
// 30 s while dirty, so a power cut loses at most half a minute of edits.
void MainComponent::autosaveCurrentSetup()
{
    // A sample change mutes/rebuilds the engine; capturing now would persist a
    // half-applied state. The next tick/quit will pick it up.
    if (pad().muteOutput.load (std::memory_order_relaxed))
        return;

    captureSampleCardToPadSettings (padManager.selectedPadIndex);

    const bool sessionNamed = !gjmManager.isUntitled && gjmManager.gjmFile.existsAsFile();
    const bool kitNamed     = currentKitFile.existsAsFile();
    const bool dirty        = kitIsDirty || gjmManager.isDirty || gjmManager.anyBankDirty();

    // Nothing has been edited since the last load/save — leave the files alone.
    if (! dirty)
        return;

    juce::File target;
    bool isSession = false;

    if (sessionNamed)          { target = gjmManager.gjmFile; isSession = true; }
    else if (kitNamed)         { target = currentKitFile; }
    else                       { target = getAutosaveFile(); }

    DBG ("Autosave -> " + target.getFullPathName());

    // Keep one previous good copy in case a write is interrupted.
    if (target.existsAsFile())
        target.copyFileTo (target.getSiblingFile (target.getFileName() + ".bak"));

    // Suppress the "saved" toast for background saves.
    struct QuietScope { bool& f; explicit QuietScope (bool& b) : f (b) { f = true; }
                        ~QuietScope() { f = false; } } quiet (quietSave);

    if (isSession)
    {
        saveGjmToFile (target);
    }
    else if (kitNamed)
    {
        saveKitToFile (target);
    }
    else
    {
        if (writeKitXmlToFile (target))
        {
            configManager->saveLastKitPath (target.getFullPathName());
            kitIsDirty = false;
            gjmManager.banks[gjmManager.activeBank].isDirty = false;
        }
    }
}

// Restores the last setup: a named session (all banks) first, then a single
// kit, then nothing (first run).
void MainComponent::restoreLastSavedSetup()
{
    const juce::File session (configManager->getLastSessionPath());
    DBG ("Startup restore: session=" + session.getFullPathName()
         + " kit=" + configManager->getLastKitPath());
    if (session.existsAsFile())
    {
        loadGjmFromFile (session);
        // Always open on the sample view regardless of the tab saved in the session.
        sampleCard.setActiveTabQuiet (0);

        // Restore the global zoom preference saved at the end of the last session.
        const float savedZoom   = configManager->getZoomLevel();
        const float savedScroll = configManager->getZoomScrollPosition();
        if (savedZoom > 1.001f)
        {
            globalZoomLevel = (double) savedZoom;
            sampleCard.restoreZoomAndScroll ((double) savedZoom, savedScroll);
        }
        return;
    }

    const juce::File kit (configManager->getLastKitPath());
    if (kit.existsAsFile())
    {
        loadKitFromFile (kit);
        sampleCard.setActiveTabQuiet (0);
    }
}



