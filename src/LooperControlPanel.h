#pragma once

#include <functional>
#include <vector>
#include <juce_gui_basics/juce_gui_basics.h>
#include "InputMeter.h"
#include "InputRecorder.h"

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
            b.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFCECECE));
            b.setColour (juce::TextButton::textColourOnId, juce::Colour (0xFF111111));
        };

        styleButton (loopRecButton, juce::Colour (0xFF8B2500));
        loopRecButton.setButtonText ("Loop Rec");
        loopRecButton.setClickingTogglesState (true);
        loopRecButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFFE84A1A));
        loopRecButton.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFF111111));
        loopRecButton.setTooltip ("Record a new loop; press again to stop recording and start looping");
        loopRecButton.onClick = [this] { if (onLoopRec) onLoopRec(); };
        addAndMakeVisible (loopRecButton);

        styleButton (stopButton, juce::Colour (0xFF4A4A4A));
        stopButton.setButtonText ("Stop");
        stopButton.setTooltip ("Stop recording and auto-loop, or stop loop playback");
        stopButton.onClick = [this] { if (onStop) onStop(); };
        addAndMakeVisible (stopButton);

        styleButton (playButton, juce::Colour (0xFF2F6B4F));
        playButton.setButtonText ("Play");
        playButton.setTooltip ("Play the existing loop");
        playButton.onClick = [this] { if (onPlay) onPlay(); };
        addAndMakeVisible (playButton);

        styleButton (overdubButton, juce::Colour (0xFF4F3F8B));
        overdubButton.setButtonText ("Overdub");
        overdubButton.setClickingTogglesState (true);
        overdubButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF9B5CFF));
        overdubButton.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFF111111));
        overdubButton.setTooltip ("Layer the selected source onto the current loop while it plays; press again to stop overdubbing");
        overdubButton.onClick = [this] { if (onOverdubRequested) onOverdubRequested(); };
        addAndMakeVisible (overdubButton);

        styleButton (clearButton, juce::Colour (0xFF4A2A1A));
        clearButton.setButtonText ("Clear");
        clearButton.setTooltip ("Erase the loop");
        clearButton.onClick = [this] { if (onClear) onClear(); };
        addAndMakeVisible (clearButton);

        auto styleLabel = [this] (juce::Label& l, float size = 12.0f)
        {
            l.setColour (juce::Label::textColourId, juce::Colour (0xFFCECECE));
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
        sourceCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF2A2A2A));
        sourceCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFCECECE));
        sourceCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0xFF4A4A4A));
        sourceCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xFFCECECE));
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
        bpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFF9DC95C));
        bpmLabel.setText ("BPM: --", juce::dontSendNotification);

        styleLabel (lengthLabel);
        lengthLabel.setText ("Loop: --", juce::dontSendNotification);

        styleLabel (volumeLabel);
        volumeLabel.setText ("Loop Vol", juce::dontSendNotification);

        hintLabel.setText ("Loop Rec -> perform -> Loop Rec again: the take loops automatically.",
                           juce::dontSendNotification);
        hintLabel.setTooltip ("Sampler mix records pads + sequencer (metronome and test tone "
                              "are excluded; loop playback is never fed back into a new take).");
        hintLabel.setColour (juce::Label::textColourId, juce::Colour (0xFF888888));
        hintLabel.setFont (juce::Font (11.0f));
        hintLabel.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (hintLabel);

        volumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        volumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange (0.0, 1.0, 0.01);
        volumeSlider.setValue (1.0, juce::dontSendNotification);
        volumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF3A3A3A));
        volumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00CF7F));
        volumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFCECECE));
        volumeSlider.onValueChange = [this]
        {
            updateVolumeLabel();
            if (onVolumeChanged)
                onVolumeChanged ((float) volumeSlider.getValue());
        };
        addAndMakeVisible (volumeSlider);

        volumeValue.setText ("100%", juce::dontSendNotification);
        volumeValue.setColour (juce::Label::textColourId, juce::Colour (0xFFCECECE));
        volumeValue.setFont (juce::Font (11.0f, juce::Font::bold));
        volumeValue.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (volumeValue);

        progressBar.setColour (juce::ProgressBar::backgroundColourId, juce::Colour (0xFF2A2A2A));
        progressBar.setColour (juce::ProgressBar::foregroundColourId, juce::Colour (0xFFE84A1A));
        addAndMakeVisible (progressBar);

        // Per-bank loop library list.
        libraryLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFCECECE));
        libraryLabel.setFont (juce::Font (12.0f));
        libraryLabel.setJustificationType (juce::Justification::centredLeft);
        addAndMakeVisible (libraryLabel);

        styleButton (loadButton, juce::Colour (0xFF2F4F8B));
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

        styleButton (storeButton, juce::Colour (0xFF2F6B4F));
        storeButton.setButtonText ("Store...");
        storeButton.setTooltip ("Store the current unsaved working loop in a bank with a name");
        storeButton.onClick = [this] { if (onStoreRequested) onStoreRequested(); };
        addAndMakeVisible (storeButton);

        styleButton (deleteButton, juce::Colour (0xFF5A2A2A));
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
        loopList.setColour (juce::ListBox::backgroundColourId, juce::Colour (0xFF141414));
        loopList.setColour (juce::ListBox::outlineColourId,    juce::Colour (0xFF333333));
        loopList.setOutlineThickness (1);
        addAndMakeVisible (loopList);

        setStatus (false, false, false, false, false, 0.0, 0.0, 0.0, 0.0, "--");
        setLibrary ("", {}, -1, false);
    }

    std::function<void()> onLoopRec;
    std::function<void()> onStop;
    std::function<void()> onPlay;
    std::function<void()> onOverdubRequested;
    std::function<void()> onClear;
    std::function<void(float)> onVolumeChanged;
    std::function<void(int)> onSourceChanged;
    std::function<void()> onStoreRequested;
    std::function<void(int kind, int index)> onLoadRequested;
    std::function<void(int kind, int index)> onLoopSelected;
    std::function<void(int kind, int index)> onDeleteRequested;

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

        // Row 1: transport + status
        {
            auto row = area.removeFromTop (34);
            loopRecButton.setBounds (row.removeFromLeft (100).reduced (1, 2));
            row.removeFromLeft (6);
            stopButton.setBounds (row.removeFromLeft (90).reduced (1, 2));
            row.removeFromLeft (6);
            playButton.setBounds (row.removeFromLeft (64).reduced (1, 2));
            row.removeFromLeft (6);
            overdubButton.setBounds (row.removeFromLeft (90).reduced (1, 2));
            row.removeFromLeft (6);
            clearButton.setBounds (row.removeFromLeft (64).reduced (1, 2));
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

        // Row 3: volume + hint
        {
            auto row = area.removeFromTop (24);
            volumeLabel.setBounds (row.removeFromLeft (64));
            row.removeFromLeft (4);
            volumeSlider.setBounds (row.removeFromLeft (200).withSizeKeepingCentre (200, 22));
            row.removeFromLeft (4);
            volumeValue.setBounds (row.removeFromLeft (52));
            row.removeFromLeft (12);
            hintLabel.setBounds (row);
        }

        area.removeFromTop (10);

        // Row 4: loop position / record progress bar
        progressBar.setBounds (area.removeFromTop (16));

        area.removeFromTop (8);

        // Row 5: per-bank loop library header + Load/Store/Delete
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
            g.setColour (juce::Colour (0x554A90FF));
            g.fillRoundedRectangle (b.toFloat(), 2.0f);
        }
        else if (e.active)
        {
            g.setColour (juce::Colour (0x332F6B4F));
            g.fillRoundedRectangle (b.toFloat(), 2.0f);
        }

        juce::String text = (e.active ? "> " : "  ") + e.name;
        if (e.seconds > 0.0)
            text += "   " + juce::String (e.seconds, 2) + " s";
        if (e.bpm > 0.0)
            text += "   " + juce::String (e.bpm, 1) + " BPM";

        g.setColour (e.active ? juce::Colour (0xFF00CF7F) : juce::Colour (0xFFCECECE));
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

    juce::TextButton loopRecButton { "Loop Rec" };
    juce::TextButton stopButton    { "Stop" };
    juce::TextButton playButton    { "Play" };
    juce::TextButton overdubButton { "Overdub" };
    juce::TextButton clearButton   { "Clear" };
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
    juce::Slider     volumeSlider;
    double           progressValue = 0.0;
    juce::ProgressBar progressBar { progressValue };
};
