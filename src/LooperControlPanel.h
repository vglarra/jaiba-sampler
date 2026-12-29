#pragma once

#include <functional>
#include <vector>
#include <juce_gui_basics/juce_gui_basics.h>
#include "InputMeter.h"
#include "InputRecorder.h"
#include "MonitorRouting.h"

// One row in the Loop tab's per-bank loop library.
struct LooperListItem
{
    int         kind = 0;      // 1 = unsaved temp loop, 2 = named loop
    int         index = -1;    // named loop index (kind == 2)
    juce::String name;
    double      seconds = 0.0;
    double      bpm = 0.0;
    bool        active = false;
};

namespace LooperSourceMode
{
    inline constexpr int kRecInput   = 0;
    inline constexpr int kSamplerMix = 1;
    inline constexpr int kBoth       = 2;
    inline constexpr int kDefault    = kBoth;

    // Direct sound-card input choices: mode = kDirectInputBase + JaibaInput id.
    inline constexpr int kDirectInputBase = 100;

    inline bool isDirectInput (int mode) noexcept
    {
        return mode >= kDirectInputBase;
    }

    inline int directInputId (int mode) noexcept
    {
        return mode - kDirectInputBase;
    }

    inline int makeDirectInput (int sourceId) noexcept
    {
        return kDirectInputBase + sourceId;
    }

    inline int clampMode (int mode) noexcept
    {
        if (mode >= kRecInput && mode <= kBoth)
            return mode;
        if (isDirectInput (mode)
            && JaibaInput::find (directInputId (mode)) != nullptr)
            return mode;
        return kDefault;
    }
}

//==============================================================================
// Looper tab controls.
//
// Single stereo loop track.  Transport/state is owned by MainComponent's
// LooperEngine; this panel only sends requests through callbacks and displays
// status pushed by MainComponent's UI timer.
//==============================================================================
class LooperControlPanel : public juce::Component,
                           private juce::ListBoxModel
{
public:
    LooperControlPanel()
    {
        auto styleButton = [] (juce::TextButton& b, juce::Colour base)
        {
            b.setColour (juce::TextButton::buttonColourId, base);
            b.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
            b.setColour (juce::TextButton::textColourOnId, juce::Colour (0xFF021A1A));
        };

        styleButton (loopRecButton, juce::Colour (0xFFD9534F));
        loopRecButton.setButtonText ("Loop Rec");
        loopRecButton.setClickingTogglesState (true);
        loopRecButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFFD9534F));
        loopRecButton.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFFF5F9F8));
        loopRecButton.setTooltip ("Record a new loop; press again to stop recording and start looping");
        loopRecButton.onClick = [this] { if (onLoopRec) onLoopRec(); };
        addAndMakeVisible (loopRecButton);

        styleButton (stopButton, juce::Colour (0xFF001C1C));
        stopButton.setButtonText ("Stop");
        stopButton.setTooltip ("Stop recording and auto-loop, or stop loop playback");
        stopButton.onClick = [this] { if (onStop) onStop(); };
        addAndMakeVisible (stopButton);

        styleButton (playButton, juce::Colour (0xFF00E676));
        playButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
        playButton.setButtonText ("Play");
        playButton.setTooltip ("Play the existing loop");
        playButton.onClick = [this] { if (onPlay) onPlay(); };
        addAndMakeVisible (playButton);

        styleButton (overdubButton, juce::Colour (0xFF001C1C));
        overdubButton.setButtonText ("Overdub");
        overdubButton.setClickingTogglesState (true);
        overdubButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        overdubButton.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFF021A1A));
        overdubButton.setTooltip ("Layer the selected source onto the current loop while it plays; press again to stop overdubbing");
        overdubButton.onClick = [this] { if (onOverdubRequested) onOverdubRequested(); };
        addAndMakeVisible (overdubButton);

        styleButton (clearButton, juce::Colour (0xFFD9534F));
        clearButton.setButtonText ("Clear");
        clearButton.setTooltip ("Erase the loop");
        clearButton.onClick = [this] { if (onClear) onClear(); };
        addAndMakeVisible (clearButton);

        styleButton (undoButton, juce::Colour (0xFF001C1C));
        undoButton.setButtonText ("Undo");
        undoButton.setTooltip ("Remove the last overdubbed phrase");
        undoButton.onClick = [this] { if (onUndoRequested) onUndoRequested(); };
        addAndMakeVisible (undoButton);

        auto styleLabel = [this] (juce::Label& l, float size = 12.0f)
        {
            l.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
            l.setFont (juce::Font (size));
            l.setJustificationType (juce::Justification::centredLeft);
            addAndMakeVisible (l);
        };

        styleLabel (statusLabel, 12.0f);
        statusLabel.setText ("No loop", juce::dontSendNotification);

        styleLabel (sourceLabel);
        sourceLabel.setText ("Source", juce::dontSendNotification);

        sourceCombo.addItem ("Rec input (Rec tab)", LooperSourceMode::kRecInput + 1);
        sourceCombo.addItem ("Sampler mix",         LooperSourceMode::kSamplerMix + 1);
        sourceCombo.addItem ("Input + Sampler",     LooperSourceMode::kBoth + 1);
        for (const auto& input : JaibaInput::kSources)
            sourceCombo.addItem (input.label,
                                 LooperSourceMode::makeDirectInput (input.id) + 1);
        sourceCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
        sourceCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
        sourceCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
        sourceCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xFF00E676));
        sourceCombo.setSelectedId (LooperSourceMode::kDefault + 1, juce::dontSendNotification);
        sourceCombo.setTooltip ("What the Looper records: the Rec-tab source, the sampler "
                                "pad/sequencer mix, both, or a specific sound-card input "
                                "(mic/RCA).");
        sourceCombo.onChange = [this]
        {
            if (onSourceChanged)
                onSourceChanged (getSourceMode());
        };
        addAndMakeVisible (sourceCombo);

        styleLabel (inputLabel);
        inputLabel.setText ("Capture: --", juce::dontSendNotification);

        // Live stereo dBFS meter for the Looper's selected input source
        // (post input Gain), matching the Rec tab's input meter.
        addAndMakeVisible (inputMeter);

        styleLabel (bpmLabel, 13.0f);
        bpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        bpmLabel.setText ("BPM: --", juce::dontSendNotification);

        styleLabel (lengthLabel);
        lengthLabel.setText ("Loop: --", juce::dontSendNotification);

        styleLabel (volumeLabel);
        volumeLabel.setText ("Loop Vol", juce::dontSendNotification);

        // Shared metronome controls (same state as the Rec and Seq tabs).
        metronomeButton.setButtonText ("Metro");
        metronomeButton.setClickingTogglesState (true);
        metronomeButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
        metronomeButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        metronomeButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
        metronomeButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
        metronomeButton.setTooltip ("Standalone metronome (same control as the Rec tab)");
        metronomeButton.onClick = [this]
        {
            if (onMetronomeToggled)
                onMetronomeToggled (metronomeButton.getToggleState());
        };
        addAndMakeVisible (metronomeButton);

        metronomeVolumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        metronomeVolumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        metronomeVolumeSlider.setRange (0.0, 1.0, 0.01);
        metronomeVolumeSlider.setValue (0.5, juce::dontSendNotification);
        metronomeVolumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF001C1C));
        metronomeVolumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
        metronomeVolumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
        metronomeVolumeSlider.setTooltip ("Metronome volume");
        metronomeVolumeSlider.onValueChange = [this]
        {
            updateMetronomeValueLabel();
            if (onMetronomeVolumeChanged)
                onMetronomeVolumeChanged ((float) metronomeVolumeSlider.getValue());
        };
        addAndMakeVisible (metronomeVolumeSlider);

        metronomeVolumeValue.setText ("50%", juce::dontSendNotification);
        metronomeVolumeValue.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        metronomeVolumeValue.setFont (juce::Font (11.0f, juce::Font::bold));
        metronomeVolumeValue.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (metronomeVolumeValue);

        // Shared input monitoring controls (same state as the Rec tab).
        monitorButton.setButtonText ("Monitor");
        monitorButton.setClickingTogglesState (true);
        monitorButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
        monitorButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        monitorButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
        monitorButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
        monitorButton.setTooltip ("Monitor the selected Loop input on the chosen output. "
                                  "OFF by default to prevent feedback.");
        monitorButton.onClick = [this]
        {
            if (onMonitorChanged)
                onMonitorChanged (monitorButton.getToggleState());
        };
        addAndMakeVisible (monitorButton);

        for (int i = 0; i < JaibaMonitor::kNumRoutes; ++i)
            monitorOutCombo.addItem (JaibaMonitor::kRoutes[i].label,
                                     JaibaMonitor::kRoutes[i].id + 1);
        monitorOutCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
        monitorOutCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
        monitorOutCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
        monitorOutCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xFF00E676));
        monitorOutCombo.setSelectedId (JaibaMonitor::kDefaultRouteId + 1,
                                       juce::dontSendNotification);
        monitorOutCombo.setTooltip ("Monitor output destination. Out 1-2 (main) adds "
                                    "to the pad mix; other outputs leave pads on 1-2.");
        monitorOutCombo.onChange = [this]
        {
            if (onMonitorRouteChanged)
                onMonitorRouteChanged (getMonitorRoute());
        };
        addAndMakeVisible (monitorOutCombo);

        monitorVolumeLabel.setText ("Vol", juce::dontSendNotification);
        monitorVolumeLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        monitorVolumeLabel.setFont (juce::Font (11.0f));
        monitorVolumeLabel.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (monitorVolumeLabel);

        monitorVolumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        monitorVolumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        monitorVolumeSlider.setRange (0.0, 1.0, 0.01);
        monitorVolumeSlider.setValue (1.0, juce::dontSendNotification);
        monitorVolumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF001C1C));
        monitorVolumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
        monitorVolumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
        monitorVolumeSlider.setTooltip ("Monitor output volume (does not affect recording or pads)");
        monitorVolumeSlider.onValueChange = [this]
        {
            updateMonitorVolumeLabel();
            if (onMonitorVolumeChanged)
                onMonitorVolumeChanged ((float) monitorVolumeSlider.getValue());
        };
        addAndMakeVisible (monitorVolumeSlider);

        monitorVolumeValue.setText ("100%", juce::dontSendNotification);
        monitorVolumeValue.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        monitorVolumeValue.setFont (juce::Font (11.0f, juce::Font::bold));
        monitorVolumeValue.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (monitorVolumeValue);

        hintLabel.setText ("Loop Rec -> perform -> Loop Rec again: the take loops automatically.",
                           juce::dontSendNotification);
        hintLabel.setTooltip ("Sampler mix records pads + sequencer (metronome and test tone "
                              "are excluded; loop playback is never fed back into a new take).");
        hintLabel.setColour (juce::Label::textColourId, juce::Colour (0xA6F5F9F8));
        hintLabel.setFont (juce::Font (11.0f));
        hintLabel.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (hintLabel);

        volumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        volumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange (0.0, 1.0, 0.01);
        volumeSlider.setValue (1.0, juce::dontSendNotification);
        volumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF001C1C));
        volumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
        volumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
        volumeSlider.onValueChange = [this]
        {
            updateVolumeLabel();
            if (onVolumeChanged)
                onVolumeChanged ((float) volumeSlider.getValue());
        };
        addAndMakeVisible (volumeSlider);

        volumeValue.setText ("100%", juce::dontSendNotification);
        volumeValue.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        volumeValue.setFont (juce::Font (11.0f, juce::Font::bold));
        volumeValue.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (volumeValue);

        progressBar.setColour (juce::ProgressBar::backgroundColourId, juce::Colour (0xFF001C1C));
        progressBar.setColour (juce::ProgressBar::foregroundColourId, juce::Colour (0xFF00E676));
        addAndMakeVisible (progressBar);

        // Per-bank loop library list.
        libraryLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        libraryLabel.setFont (juce::Font (12.0f));
        libraryLabel.setJustificationType (juce::Justification::centredLeft);
        addAndMakeVisible (libraryLabel);

        styleButton (loadButton, juce::Colour (0xFF001C1C));
        loadButton.setButtonText ("Load");
        loadButton.setTooltip ("Load the selected loop into the live Looper (parked; press Play to hear it)");
        loadButton.onClick = [this]
        {
            const int row = loopList.getSelectedRow();
            if (row >= 0 && row < (int) libraryItems.size())
            {
                const auto& e = libraryItems[(size_t) row];
                if (onLoadRequested)
                    onLoadRequested (e.kind, e.index);
            }
        };
        addAndMakeVisible (loadButton);

        styleButton (storeButton, juce::Colour (0xFF00E676));
        storeButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
        storeButton.setButtonText ("Store...");
        storeButton.setTooltip ("Store the current unsaved working loop in a bank with a name");
        storeButton.onClick = [this] { if (onStoreRequested) onStoreRequested(); };
        addAndMakeVisible (storeButton);

        styleButton (deleteButton, juce::Colour (0xFFD9534F));
        deleteButton.setButtonText ("Delete");
        deleteButton.setTooltip ("Delete the selected named loop from this bank");
        deleteButton.onClick = [this]
        {
            const int row = loopList.getSelectedRow();
            if (row >= 0 && row < (int) libraryItems.size())
            {
                const auto& e = libraryItems[(size_t) row];
                if (e.kind == 2 && onDeleteRequested)
                    onDeleteRequested (e.kind, e.index);
            }
        };
        addAndMakeVisible (deleteButton);

        loopList.setModel (this);
        loopList.setRowHeight (22);
        loopList.setMultipleSelectionEnabled (false);
        loopList.setColour (juce::ListBox::backgroundColourId, juce::Colour (0xFF021A1A));
        loopList.setColour (juce::ListBox::outlineColourId,    juce::Colour (0xFF001C1C));
        loopList.setOutlineThickness (1);
        // Finger-friendly vertical scroller for the stored-loop library.
        if (auto* vp = loopList.getViewport())
        {
            vp->setScrollBarsShown (true, false);
            vp->setScrollBarThickness (24);
            vp->setSingleStepSizes (0, 22);
            vp->setScrollOnDragMode (juce::Viewport::ScrollOnDragMode::all);
            auto& sb = vp->getVerticalScrollBar();
            sb.setColour (juce::ScrollBar::backgroundColourId, juce::Colour (0xFF021A1A));
            sb.setColour (juce::ScrollBar::trackColourId,      juce::Colour (0xFF001C1C));
            sb.setColour (juce::ScrollBar::thumbColourId,      juce::Colour (0xFF00E676));
        }
        addAndMakeVisible (loopList);

        setStatus (false, false, false, false, false, 0.0, 0.0, 0.0, 0.0, "--");
        setLibrary ("", {}, -1, false);
    }

    std::function<void()> onLoopRec;
    std::function<void()> onStop;
    std::function<void()> onPlay;
    std::function<void()> onOverdubRequested;
    std::function<void()> onUndoRequested;
    std::function<void()> onClear;
    std::function<void(float)> onVolumeChanged;
    std::function<void(int)> onSourceChanged;
    std::function<void()> onStoreRequested;
    std::function<void(int kind, int index)> onLoadRequested;
    std::function<void(int kind, int index)> onLoopSelected;
    std::function<void(int kind, int index)> onDeleteRequested;
    std::function<void(bool)> onMetronomeToggled;
    std::function<void(float)> onMetronomeVolumeChanged;
    std::function<void(bool)> onMonitorChanged;
    std::function<void(int)> onMonitorRouteChanged;
    std::function<void(float)> onMonitorVolumeChanged;

    void setLibrary (const juce::String& bankLabel,
                     const std::vector<LooperListItem>& items,
                     int activeRow, bool storeEnabled)
    {
        const bool bankChanged = (bankLabel != lastBankLabel);
        libraryItems = items;

        libraryLabel.setText (bankLabel.isNotEmpty()
                                  ? "Bank loops - " + bankLabel
                                  : "Bank loops",
                              juce::dontSendNotification);
        storeAvailable = storeEnabled;

        suppressListCallback = true;
        loopList.updateContent();
        loopList.repaint();

        const int currentRow = loopList.getSelectedRow();
        if (bankChanged
            || currentRow < 0
            || currentRow >= (int) libraryItems.size()
            || (activeRow >= 0 && activeRow != lastActiveRow))
        {
            if (activeRow >= 0 && activeRow < (int) libraryItems.size())
                loopList.selectRow (activeRow, false, true);
            else
                loopList.deselectAllRows();
        }
        suppressListCallback = false;

        updateLibraryButtons();
        lastBankLabel = bankLabel;
        lastActiveRow = activeRow;
    }

    int getSourceMode() const
    {
        const int id = sourceCombo.getSelectedId();
        return id > 0 ? LooperSourceMode::clampMode (id - 1)
                      : LooperSourceMode::kDefault;
    }

    void setSourceMode (int mode)
    {
        const int wantedId = LooperSourceMode::clampMode (mode) + 1;
        if (sourceCombo.getSelectedId() != wantedId)
            sourceCombo.setSelectedId (wantedId, juce::dontSendNotification);
    }

    void setInputMeterSources (const std::atomic<float>* l,
                               const std::atomic<float>* r)
    {
        inputMeter.setSources (l, r);
    }

    void setVolume (float v)
    {
        const double clamped = juce::jlimit (0.0, 1.0, (double) v);
        volumeSlider.setValue (clamped, juce::dontSendNotification);
        updateVolumeLabel();
    }

    void setMetronomeState (bool on, float vol)
    {
        metronomeButton.setToggleState (on, juce::dontSendNotification);
        setMetronomeVolume (vol);
    }

    void setMetronomeVolume (float vol)
    {
        metronomeVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double) vol),
                                        juce::dontSendNotification);
        updateMetronomeValueLabel();
    }

    void setUndoAvailable (bool available)
    {
        undoAvailable = available;
        updateUndoButton();
    }

    void setMonitorOn (bool on)
    {
        monitorButton.setToggleState (on, juce::dontSendNotification);
    }

    int getMonitorRoute() const
    {
        return JaibaMonitor::clampId (monitorOutCombo.getSelectedId() - 1);
    }

    void setMonitorRoute (int routeId)
    {
        const int id = JaibaMonitor::clampId (routeId);
        if (monitorOutCombo.getSelectedId() != id + 1)
            monitorOutCombo.setSelectedId (id + 1, juce::dontSendNotification);
    }

    void setMonitorVolume (float volume)
    {
        monitorVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double) volume),
                                      juce::dontSendNotification);
        updateMonitorVolumeLabel();
    }

    void setStatus (bool recording, bool overdubbing, bool playing, bool hasLoop,
                    bool analyzing, double recSeconds, double loopSeconds, double bpm,
                    double progress, const juce::String& inputName)
    {
        isRecordingNow = recording;
        isOverdubbingNow = overdubbing;

        // Loop Rec is a toggle: lit / "Stop Rec" while recording; a second press
        // stops the take and starts loop playback.
        loopRecButton.setEnabled (! overdubbing);
        loopRecButton.setToggleState (recording, juce::dontSendNotification);
        loopRecButton.setButtonText (recording ? "Stop Rec" : "Loop Rec");
        sourceCombo.setEnabled (! recording && ! overdubbing);
        stopButton.setEnabled (recording || playing || overdubbing);
        stopButton.setButtonText (recording ? "Stop Rec" : "Stop");
        playButton.setEnabled (hasLoop && ! recording && ! playing && ! overdubbing);
        overdubButton.setEnabled (hasLoop && ! recording);
        overdubButton.setToggleState (overdubbing, juce::dontSendNotification);
        overdubButton.setButtonText (overdubbing ? "Stop Ovd" : "Overdub");
        clearButton.setEnabled (hasLoop || recording || overdubbing);
        updateUndoButton();
        updateLibraryButtons();

        statusLabel.setText (recording ? "Recording loop..."
                             : overdubbing ? "Overdubbing"
                             : playing ? "Looping"
                             : hasLoop ? "Loop stopped"
                                       : "No loop",
                             juce::dontSendNotification);

        lengthLabel.setText (recording
                                 ? "Rec: " + juce::String (recSeconds, 2) + " s"
                                 : hasLoop
                                     ? "Loop: " + juce::String (loopSeconds, 2) + " s"
                                     : "Loop: --",
                             juce::dontSendNotification);

        bpmLabel.setText (analyzing ? "BPM: analyzing..."
                           : bpm > 0.0 ? "BPM: " + juce::String (bpm, 1)
                                       : "BPM: --",
                           juce::dontSendNotification);

        inputLabel.setText ("Capture: " + inputName, juce::dontSendNotification);

        progressValue = juce::jlimit (0.0, 1.0, progress);
        progressBar.repaint();
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (12, 10);
        if (area.isEmpty())
            return;

        // Row 1: finger-sized transport + status (Loop Rec is the primary button)
        {
            auto row = area.removeFromTop (44);
            loopRecButton.setBounds (row.removeFromLeft (130).reduced (1, 2));
            row.removeFromLeft (6);
            stopButton.setBounds (row.removeFromLeft (96).reduced (1, 2));
            row.removeFromLeft (6);
            playButton.setBounds (row.removeFromLeft (72).reduced (1, 2));
            row.removeFromLeft (6);
            overdubButton.setBounds (row.removeFromLeft (110).reduced (1, 2));
            row.removeFromLeft (6);
            clearButton.setBounds (row.removeFromLeft (72).reduced (1, 2));
            row.removeFromLeft (6);
            undoButton.setBounds (row.removeFromLeft (84).reduced (1, 2));
            row.removeFromLeft (10);
            statusLabel.setBounds (row);
        }

        area.removeFromTop (8);

        // Row 2: source mode / capture / input meter / BPM / loop length
        {
            auto row = area.removeFromTop (22);
            sourceLabel.setBounds (row.removeFromLeft (50));
            sourceCombo.setBounds (row.removeFromLeft (190).withSizeKeepingCentre (190, 22));
            row.removeFromLeft (8);
            inputLabel.setBounds (row.removeFromLeft (170));
            row.removeFromLeft (8);
            inputMeter.setBounds (row.removeFromLeft (130).withSizeKeepingCentre (130, 20));
            row.removeFromLeft (8);
            bpmLabel.setBounds (row.removeFromLeft (110));
            lengthLabel.setBounds (row);
        }

        area.removeFromTop (6);

        // Row 3: loop playback volume
        {
            auto row = area.removeFromTop (24);
            volumeLabel.setBounds (row.removeFromLeft (64));
            row.removeFromLeft (4);
            volumeSlider.setBounds (row.removeFromLeft (260).withSizeKeepingCentre (260, 22));
            row.removeFromLeft (4);
            volumeValue.setBounds (row.removeFromLeft (52));
        }

        area.removeFromTop (4);

        // Row 4: shared metronome controls + hint
        {
            auto row = area.removeFromTop (30);
            metronomeButton.setBounds (row.removeFromLeft (80).reduced (1, 3));
            row.removeFromLeft (6);
            metronomeVolumeSlider.setBounds (row.removeFromLeft (200).withSizeKeepingCentre (200, 22));
            row.removeFromLeft (6);
            metronomeVolumeValue.setBounds (row.removeFromLeft (44));
            row.removeFromLeft (12);
            hintLabel.setBounds (row);
        }

        area.removeFromTop (4);

        // Row 5: shared input monitoring controls
        {
            auto row = area.removeFromTop (30);
            monitorButton.setBounds (row.removeFromLeft (92).reduced (1, 3));
            row.removeFromLeft (6);
            monitorOutCombo.setBounds (row.removeFromLeft (180).withSizeKeepingCentre (180, 22));
            row.removeFromLeft (6);
            monitorVolumeLabel.setBounds (row.removeFromLeft (26));
            monitorVolumeSlider.setBounds (row.removeFromLeft (140).withSizeKeepingCentre (140, 22));
            row.removeFromLeft (4);
            monitorVolumeValue.setBounds (row.removeFromLeft (44));
        }

        area.removeFromTop (8);

        // Row 6: loop position / record progress bar
        progressBar.setBounds (area.removeFromTop (16));

        area.removeFromTop (8);

        // Row 7: per-bank loop library header + Load/Store/Delete
        {
            auto row = area.removeFromTop (24);
            deleteButton.setBounds (row.removeFromRight (70).reduced (1, 2));
            row.removeFromRight (4);
            storeButton.setBounds (row.removeFromRight (74).reduced (1, 2));
            row.removeFromRight (4);
            loadButton.setBounds (row.removeFromRight (64).reduced (1, 2));
            row.removeFromRight (8);
            libraryLabel.setBounds (row);
        }

        area.removeFromTop (4);
        loopList.setBounds (area);
    }

private:
    // ---- ListBoxModel (per-bank loop library) ----
    int getNumRows() override
    {
        return (int) libraryItems.size();
    }

    void paintListBoxItem (int rowNumber, juce::Graphics& g,
                           int width, int height, bool rowIsSelected) override
    {
        if (rowNumber < 0 || rowNumber >= (int) libraryItems.size())
            return;

        const auto& e = libraryItems[(size_t) rowNumber];
        auto b = juce::Rectangle<int> (0, 0, width, height).reduced (4, 1);

        if (rowIsSelected)
        {
            g.setColour (juce::Colour (0x5500E676));
            g.fillRoundedRectangle (b.toFloat(), 2.0f);
        }
        else if (e.active)
        {
            g.setColour (juce::Colour (0x33001C1C));
            g.fillRoundedRectangle (b.toFloat(), 2.0f);
        }

        juce::String text = (e.active ? "> " : "  ") + e.name;
        if (e.seconds > 0.0)
            text += "   " + juce::String (e.seconds, 2) + " s";
        if (e.bpm > 0.0)
            text += "   " + juce::String (e.bpm, 1) + " BPM";

        g.setColour (e.active ? juce::Colour (0xFF00E676) : juce::Colour (0xFFF5F9F8));
        g.setFont (juce::Font (12.0f, e.active ? juce::Font::bold : juce::Font::plain));
        g.drawText (text, b.reduced (6, 0), juce::Justification::centredLeft, true);
    }

    void selectedRowsChanged (int) override
    {
        if (suppressListCallback)
            return;

        updateLibraryButtons();

        const int row = loopList.getSelectedRow();
        if (row >= 0 && row < (int) libraryItems.size())
        {
            const auto e = libraryItems[(size_t) row];
            if (onLoopSelected)
                onLoopSelected (e.kind, e.index);
        }
    }

    void updateUndoButton()
    {
        undoButton.setEnabled (undoAvailable && ! isRecordingNow && ! isOverdubbingNow);
    }

    void updateLibraryButtons()
    {
        const int row = loopList.getSelectedRow();
        const bool valid = row >= 0 && row < (int) libraryItems.size();
        const bool busy = isRecordingNow || isOverdubbingNow;
        storeButton.setEnabled (storeAvailable && ! busy);
        loadButton.setEnabled (valid && ! busy);
        deleteButton.setEnabled (valid && ! busy
                                 && libraryItems[(size_t) row].kind == 2);
    }

    void updateVolumeLabel()
    {
        volumeValue.setText (juce::String (juce::roundToInt (volumeSlider.getValue() * 100.0)) + "%",
                             juce::dontSendNotification);
    }

    void updateMetronomeValueLabel()
    {
        metronomeVolumeValue.setText (
            juce::String (juce::roundToInt (metronomeVolumeSlider.getValue() * 100.0)) + "%",
            juce::dontSendNotification);
    }

    void updateMonitorVolumeLabel()
    {
        monitorVolumeValue.setText (
            juce::String (juce::roundToInt (monitorVolumeSlider.getValue() * 100.0)) + "%",
            juce::dontSendNotification);
    }

    juce::TextButton loopRecButton { "Loop Rec" };
    juce::TextButton stopButton    { "Stop" };
    juce::TextButton playButton    { "Play" };
    juce::TextButton overdubButton { "Overdub" };
    juce::TextButton clearButton   { "Clear" };
    juce::TextButton undoButton    { "Undo" };
    juce::TextButton metronomeButton { "Metro" };
    juce::Slider     metronomeVolumeSlider;
    juce::Label      metronomeVolumeValue;
    juce::TextButton monitorButton { "Monitor" };
    juce::ComboBox   monitorOutCombo;
    juce::Label      monitorVolumeLabel;
    juce::Slider     monitorVolumeSlider;
    juce::Label      monitorVolumeValue;
    juce::Label      statusLabel;
    juce::Label      sourceLabel;
    juce::ComboBox   sourceCombo;
    juce::Label      inputLabel;
    juce::Label      bpmLabel;
    juce::Label      lengthLabel;
    juce::Label      volumeLabel;
    juce::Label      volumeValue;
    juce::Label      hintLabel;
    juce::Label      libraryLabel;
    InputDbMeter     inputMeter;
    juce::TextButton loadButton     { "Load" };
    juce::TextButton storeButton    { "Store..." };
    juce::TextButton deleteButton   { "Delete" };
    juce::ListBox    loopList;
    std::vector<LooperListItem> libraryItems;
    juce::String     lastBankLabel;
    int              lastActiveRow = -2;
    bool             suppressListCallback = false;
    bool             isRecordingNow = false;
    bool             isOverdubbingNow = false;
    bool             storeAvailable = false;
    bool             undoAvailable = false;
    juce::Slider     volumeSlider;
    double           progressValue = 0.0;
    juce::ProgressBar progressBar { progressValue };
};
