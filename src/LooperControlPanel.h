#pragma once

#include <array>
#include <functional>
#include <vector>
#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"
#include "InputMeter.h"
#include "InputRecorder.h"
#include "MonitorRouting.h"
#include "LoopTrackWaveform.h"

// One row in the Loop tab's per-bank loop library.
struct LooperListItem
{
    int         kind = 0;      // 1 = unsaved temp loop, 2 = named loop
    int         index = -1;    // named loop index (kind == 2)
    juce::String name;
    double      seconds = 0.0;
    double      bpm = 0.0;
    bool        active = false;
    int         trackCount = 1;
};

// Snapshot of one engine track pushed by MainComponent's 50 ms UI timer.
struct LooperTrackUi
{
    int   state = 0;          // 0 Idle, 1 Recording, 2 Playing, 3 Overdubbing, 4 Stopped
    bool  hasLoop = false;
    double seconds = 0.0;
    double recSeconds = 0.0;
    float progress = 0.0f;
    float volume = 1.0f;
    float feedback = 1.0f;
    bool  reverse = false;
    int   bars = 0;
};

namespace LooperSourceMode
{
    inline constexpr int kRecInput   = 0;
    inline constexpr int kSamplerMix = 1;
    inline constexpr int kBoth       = 2;
    inline constexpr int kDefault    = kBoth;
    inline constexpr int kDirectInputBase = 100;

    inline bool isDirectInput (int mode) noexcept { return mode >= kDirectInputBase; }
    inline int directInputId (int mode) noexcept { return mode - kDirectInputBase; }
    inline int makeDirectInput (int sourceId) noexcept { return kDirectInputBase + sourceId; }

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
// Hold-to-confirm button.  Shows a growing ring/fill while the user keeps the
// finger down; fires onConfirmed() only after holdMs of continuous contact.
//==============================================================================
class HoldButton : public juce::TextButton,
                   private juce::Timer
{
public:
    HoldButton() = default;

    std::function<void()> onConfirmed;
    int          holdMs = 500;
    juce::Colour holdColour { 0xFFD9534F };

    void mouseDown (const juce::MouseEvent& e) override
    {
        juce::TextButton::mouseDown (e);
        elapsed = 0;
        progress = 0.0f;
        startTimer (30);
        repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        juce::TextButton::mouseUp (e);
        cancelHold();
    }

    void mouseExit (const juce::MouseEvent& e) override
    {
        juce::TextButton::mouseExit (e);
        cancelHold();
    }

    void timerCallback() override
    {
        elapsed += 30;
        progress = juce::jmin (1.0f, (float) elapsed / (float) juce::jmax (1, holdMs));
        if (elapsed >= holdMs)
        {
            stopTimer();
            elapsed = 0;
            progress = 0.0f;
            repaint();
            if (onConfirmed) onConfirmed();
        }
        else
        {
            repaint();
        }
    }

protected:
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        juce::TextButton::paintButton (g, over, down);
        if (progress > 0.0f)
        {
            const auto b = getLocalBounds().toFloat().reduced (3.0f);
            g.setColour (holdColour.withAlpha (0.9f));
            g.drawRoundedRectangle (b, 4.0f, 2.0f);
            g.setColour (holdColour.withAlpha (0.42f));
            g.fillRoundedRectangle (b.withWidth (b.getWidth() * progress), 4.0f);
        }
    }

private:
    void cancelHold()
    {
        stopTimer();
        elapsed = 0;
        progress = 0.0f;
        repaint();
    }

    int   elapsed = 0;
    float progress = 0.0f;
};

//==============================================================================
// Loop tab UI: compact mode (default) and Max-view mode (4 track strips +
// loop waveform + global bar).  Closed pad waveform remains hidden by SampleCard.
//==============================================================================
class LooperControlPanel : public juce::Component,
                           private juce::ListBoxModel
{
public:
    static constexpr int kNumTracks = 4;

    LooperControlPanel()
    {
        setLookAndFeel (&noFocusLaf);

        auto styleButton = [] (juce::TextButton& b, juce::Colour base)
        {
            b.setColour (juce::TextButton::buttonColourId, base);
            b.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
            b.setColour (juce::TextButton::textColourOnId, juce::Colour (0xFF021A1A));
        };

        // ── Compact track selector ──────────────────────────────────────────
        for (int i = 0; i < kNumTracks; ++i)
        {
            auto& b = trackButtons[(size_t) i];
            b.setButtonText ("Track " + juce::String (i + 1));
            b.setClickingTogglesState (false);
            b.onClick = [this, i] { selectTrack (i, true); };
            addAndMakeVisible (b);
        }

        styleButton (loopRecButton, Theme::darkGreen());
        loopRecButton.setButtonText ("Loop Rec");
        loopRecButton.setClickingTogglesState (true);
        loopRecButton.setColour (juce::TextButton::buttonOnColourId, Theme::warningRed());
        loopRecButton.setColour (juce::TextButton::textColourOnId,  Theme::antiFlashWhite());
        loopRecButton.setTooltip ("Record a new loop on the selected track");
        loopRecButton.onClick = [this] { if (onLoopRec) onLoopRec(); };
        addAndMakeVisible (loopRecButton);

        styleButton (stopButton, juce::Colour (0xFF001C1C));
        stopButton.setButtonText ("Stop");
        stopButton.setTooltip ("Stop recording/overdub/playback on the selected track");
        stopButton.onClick = [this] { if (onStop) onStop(); };
        addAndMakeVisible (stopButton);

        styleButton (playButton, Theme::darkGreen());
        playButton.setButtonText ("Play");
        playButton.setTooltip ("Play the selected track's loop");
        playButton.onClick = [this] { if (onPlay) onPlay(); };
        addAndMakeVisible (playButton);

        styleButton (overdubButton, Theme::darkGreen());
        overdubButton.setButtonText ("Overdub");
        overdubButton.setClickingTogglesState (true);
        overdubButton.setColour (juce::TextButton::buttonOnColourId, Theme::bangladGreen());
        overdubButton.setColour (juce::TextButton::textColourOnId,  Theme::richBlack());
        overdubButton.setTooltip ("Layer input onto the selected track's loop");
        overdubButton.onClick = [this] { if (onOverdubRequested) onOverdubRequested(); };
        addAndMakeVisible (overdubButton);

        styleButton (clearButton, juce::Colour (0xFFD9534F));
        clearButton.setButtonText ("Clear Track 1");
        clearButton.setTooltip ("Erase the selected track's loop");
        clearButton.onClick = [this] { if (onClear) onClear(); };
        addAndMakeVisible (clearButton);

        styleButton (undoButton, juce::Colour (0xFF001C1C));
        undoButton.setButtonText ("Undo");
        undoButton.setTooltip ("Undo the last overdub on the selected track");
        undoButton.onClick = [this] { if (onUndoRequested) onUndoRequested(); };
        addAndMakeVisible (undoButton);

        styleButton (reverseButton, juce::Colour (0xFF001C1C));
        reverseButton.setButtonText ("REV");
        reverseButton.setClickingTogglesState (true);
        reverseButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        reverseButton.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFF021A1A));
        reverseButton.setTooltip ("Reverse playback of the selected track");
        reverseButton.onClick = [this]
        {
            if (onReverseToggled) onReverseToggled (reverseButton.getToggleState());
        };
        addAndMakeVisible (reverseButton);

        styleButton (doubleButton, juce::Colour (0xFF001C1C));
        doubleButton.setButtonText ("x2");
        doubleButton.setTooltip ("Double the selected track loop length");
        doubleButton.onClick = [this] { if (onDoubleLength) onDoubleLength(); };
        addAndMakeVisible (doubleButton);

        styleButton (halfButton, juce::Colour (0xFF001C1C));
        halfButton.setButtonText ("/2");
        halfButton.setTooltip ("Halve the selected track loop length");
        halfButton.onClick = [this] { if (onHalfLength) onHalfLength(); };
        addAndMakeVisible (halfButton);

        auto styleLabel = [this] (juce::Label& l, float size = 12.0f)
        {
            l.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
            l.setFont (juce::Font (juce::FontOptions (size)));
            l.setJustificationType (juce::Justification::centredLeft);
            addAndMakeVisible (l);
        };

        styleLabel (statusLabel, 12.0f);
        statusLabel.setText ("No loop", juce::dontSendNotification);

        styleLabel (sourceLabel);
        sourceLabel.setText ("Source (all)", juce::dontSendNotification);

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
        sourceCombo.onChange = [this]
        {
            const int mode = LooperSourceMode::clampMode (sourceCombo.getSelectedId() - 1);
            if (onSourceChanged) onSourceChanged (mode);
        };
        addAndMakeVisible (sourceCombo);

        styleLabel (inputLabel);
        inputLabel.setText ("Resolved input: --", juce::dontSendNotification);

        addAndMakeVisible (inputMeter);

        styleLabel (bpmLabel);
        bpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        bpmLabel.setText ("BPM: --", juce::dontSendNotification);

        styleLabel (lengthLabel);
        lengthLabel.setText ("Loop: --", juce::dontSendNotification);

        // Loop master volume.
        styleLabel (volumeLabel, 11.0f);
        volumeLabel.setText ("Loop Vol", juce::dontSendNotification);
        volumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        volumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange (0.0, 1.0, 0.01);
        volumeSlider.setValue (1.0, juce::dontSendNotification);
        volumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
        volumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
        volumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
        volumeSlider.onValueChange = [this]
        {
            updateVolumeLabel();
            if (onVolumeChanged) onVolumeChanged ((float) volumeSlider.getValue());
        };
        addAndMakeVisible (volumeSlider);
        styleLabel (volumeValue, 11.0f);
        volumeValue.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        volumeValue.setJustificationType (juce::Justification::centredRight);
        volumeValue.setText ("100%", juce::dontSendNotification);

        // Per-selected-track feedback.
        styleLabel (feedbackLabel, 11.0f);
        feedbackLabel.setText ("Feedback", juce::dontSendNotification);
        feedbackSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        feedbackSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        feedbackSlider.setRange (0.0, 1.0, 0.01);
        feedbackSlider.setValue (1.0, juce::dontSendNotification);
        feedbackSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
        feedbackSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
        feedbackSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
        feedbackSlider.onValueChange = [this]
        {
            updateFeedbackLabel();
            if (onFeedbackChanged) onFeedbackChanged ((float) feedbackSlider.getValue());
        };
        addAndMakeVisible (feedbackSlider);
        styleLabel (feedbackValue, 11.0f);
        feedbackValue.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        feedbackValue.setJustificationType (juce::Justification::centredRight);
        feedbackValue.setText ("100%", juce::dontSendNotification);

        // Quantize toggle + count-in + fixed length.
        styleButton (quantizeButton, juce::Colour (0xFF001C1C));
        quantizeButton.setButtonText ("Qnt");
        quantizeButton.setClickingTogglesState (true);
        quantizeButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        quantizeButton.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFF021A1A));
        quantizeButton.setTooltip ("Quantize transport starts/stops to the beat grid");
        quantizeButton.onClick = [this]
        {
            if (onQuantizeToggled) onQuantizeToggled (quantizeButton.getToggleState());
        };
        addAndMakeVisible (quantizeButton);

        quantizeCombo.addItem ("1 beat", 1);
        quantizeCombo.addItem ("1/4", 2);
        quantizeCombo.addItem ("1/8", 3);
        quantizeCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
        quantizeCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
        quantizeCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
        quantizeCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xFF00E676));
        quantizeCombo.setSelectedId (1, juce::dontSendNotification);
        quantizeCombo.setEnabled (false);
        quantizeCombo.onChange = [this]
        {
            if (onQuantizeModeChanged) onQuantizeModeChanged (quantizeCombo.getSelectedId());
        };
        addAndMakeVisible (quantizeCombo);

        styleButton (countInButton, juce::Colour (0xFF001C1C));
        countInButton.setButtonText ("Cnt");
        countInButton.setClickingTogglesState (true);
        countInButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        countInButton.setColour (juce::TextButton::textColourOnId,  juce::Colour (0xFF021A1A));
        countInButton.setTooltip ("1-bar count-in before Loop Rec");
        countInButton.onClick = [this]
        {
            if (onCountInToggled) onCountInToggled (countInButton.getToggleState());
        };
        addAndMakeVisible (countInButton);

        lenCombo.addItem ("Auto", 1);
        lenCombo.addItem ("1 bar", 2);
        lenCombo.addItem ("2 bars", 3);
        lenCombo.addItem ("4 bars", 4);
        lenCombo.addItem ("8 bars", 5);
        lenCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
        lenCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
        lenCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
        lenCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xFF00E676));
        lenCombo.setSelectedId (1, juce::dontSendNotification);
        lenCombo.onChange = [this]
        {
            const int id = lenCombo.getSelectedId();
            const int bars = id <= 1 ? 0 : (id == 2 ? 1 : id == 3 ? 2 : id == 4 ? 4 : 8);
            if (onLoopLengthBarsChanged) onLoopLengthBarsChanged (bars);
        };
        addAndMakeVisible (lenCombo);

        // Looper MIDI badge + channel selector + mapping readout.
        styleLabel (looperMidiBadge, 11.0f);
        looperMidiBadge.setColour (juce::Label::textColourId, juce::Colour (0xFF00E676));
        looperMidiBadge.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        looperMidiBadge.setText ("Looper MIDI: CH 16 | Notes 36-56 | CC 22-28",
                                 juce::dontSendNotification);

        for (int ch = 1; ch <= 16; ++ch)
            looperMidiChannelCombo.addItem ("CH " + juce::String (ch), ch);
        looperMidiChannelCombo.setSelectedId (16, juce::dontSendNotification);
        looperMidiChannelCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
        looperMidiChannelCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
        looperMidiChannelCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
        looperMidiChannelCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xFF00E676));
        looperMidiChannelCombo.onChange = [this]
        {
            if (onLooperMidiChannelChanged)
                onLooperMidiChannelChanged (looperMidiChannelCombo.getSelectedId());
        };
        addAndMakeVisible (looperMidiChannelCombo);

        // The full MIDI map lives in a compact toggle's tooltip so it no longer
        // consumes a 3-line vertical slot in Max view.
        styleButton (midiMapButton, juce::Colour (0xFF001C1C));
        midiMapButton.setButtonText ("MIDI Map");
        midiMapButton.setTooltip (
            "Looper MIDI map (default)\n"
            "REC 36-39 | OVR 40-43 | PLAY 44-47 | STOP 48-51\n"
            "UNDO 52 | CLEAR 53 | REV 54 | x2 55 | /2 56\n"
            "CC 22-25 Track 1-4 Vol | CC 26 Feedback | CC 27 Speed (reserved) | CC 28 Master Loop Vol");
        addAndMakeVisible (midiMapButton);

        styleLabel (looperMidiMapLabel, 10.0f);
        looperMidiMapLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFB8C9C7));
        looperMidiMapLabel.setFont (juce::Font (juce::FontOptions (10.0f)));
        looperMidiMapLabel.setJustificationType (juce::Justification::topLeft);
        looperMidiMapLabel.setText (
            "Looper MIDI map (default)\n"
            "REC 36-39 | OVR 40-43 | PLAY 44-47 | STOP 48-51\n"
            "UNDO 52 | CLEAR 53 | REV 54 | x2 55 | /2 56\n"
            "CC 22-25 Track 1-4 Vol | CC 26 Feedback | CC 27 Speed (reserved) | CC 28 Master Loop Vol",
            juce::dontSendNotification);

        styleLabel (knobHubModeLabel, 10.0f);
        knobHubModeLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        knobHubModeLabel.setFont (juce::Font (juce::FontOptions (10.0f)));
        knobHubModeLabel.setJustificationType (juce::Justification::centredLeft);
        knobHubModeLabel.setText ("Knob Hub: Pad Mode", juce::dontSendNotification);

        // Full mapping readout is Max-view only.
        looperMidiMapLabel.setVisible (false);

        // Shared metronome.
        metronomeButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
        metronomeButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        metronomeButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
        metronomeButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
        metronomeButton.setClickingTogglesState (true);
        metronomeButton.setButtonText ("Metro");
        metronomeButton.onClick = [this]
        {
            if (onMetronomeToggled) onMetronomeToggled (metronomeButton.getToggleState());
        };
        addAndMakeVisible (metronomeButton);

        // Tap Tempo + 1-BPM nudge (single source of truth: active tempo source).
        styleButton (tapTempoButton, Theme::darkGreen());
        tapTempoButton.setButtonText ("Tap");
        tapTempoButton.setTooltip ("Tap 2-5 times to set the tempo (40-240 BPM)");
        tapTempoButton.onClick = [this] { if (onTapTempo) onTapTempo(); };
        addAndMakeVisible (tapTempoButton);

        styleButton (bpmMinusButton, Theme::darkGreen());
        bpmMinusButton.setButtonText ("-");
        bpmMinusButton.setTooltip ("Tempo -1 BPM");
        bpmMinusButton.onClick = [this] { if (onBpmNudge) onBpmNudge (-1); };
        addAndMakeVisible (bpmMinusButton);

        styleButton (bpmPlusButton, Theme::darkGreen());
        bpmPlusButton.setButtonText ("+");
        bpmPlusButton.setTooltip ("Tempo +1 BPM");
        bpmPlusButton.onClick = [this] { if (onBpmNudge) onBpmNudge (1); };
        addAndMakeVisible (bpmPlusButton);

        metronomeVolumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        metronomeVolumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        metronomeVolumeSlider.setRange (0.0, 1.0, 0.01);
        metronomeVolumeSlider.setValue (0.5, juce::dontSendNotification);
        metronomeVolumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
        metronomeVolumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
        metronomeVolumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
        metronomeVolumeSlider.onValueChange = [this]
        {
            if (onMetronomeVolumeChanged) onMetronomeVolumeChanged ((float) metronomeVolumeSlider.getValue());
        };
        addAndMakeVisible (metronomeVolumeSlider);
        styleLabel (metronomeVolumeValue, 11.0f);
        metronomeVolumeValue.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        metronomeVolumeValue.setJustificationType (juce::Justification::centredRight);
        metronomeVolumeValue.setText ("50%", juce::dontSendNotification);

        // Shared monitor.
        monitorButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
        monitorButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
        monitorButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
        monitorButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
        monitorButton.setClickingTogglesState (true);
        monitorButton.setButtonText ("Monitor");
        monitorButton.onClick = [this]
        {
            if (onMonitorChanged) onMonitorChanged (monitorButton.getToggleState());
        };
        addAndMakeVisible (monitorButton);

        for (const auto& r : JaibaMonitor::kRoutes)
            monitorOutCombo.addItem (r.label, r.id + 1);
        monitorOutCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
        monitorOutCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
        monitorOutCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
        monitorOutCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xFF00E676));
        monitorOutCombo.setSelectedId (JaibaMonitor::kDefaultRouteId + 1, juce::dontSendNotification);
        monitorOutCombo.onChange = [this]
        {
            if (onMonitorRouteChanged) onMonitorRouteChanged (monitorOutCombo.getSelectedId() - 1);
        };
        addAndMakeVisible (monitorOutCombo);

        styleLabel (monitorVolumeLabel, 11.0f);
        monitorVolumeLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        monitorVolumeLabel.setJustificationType (juce::Justification::centredRight);
        monitorVolumeLabel.setText ("Vol", juce::dontSendNotification);

        monitorVolumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        monitorVolumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        monitorVolumeSlider.setRange (0.0, 1.0, 0.01);
        monitorVolumeSlider.setValue (1.0, juce::dontSendNotification);
        monitorVolumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
        monitorVolumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
        monitorVolumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
        monitorVolumeSlider.onValueChange = [this]
        {
            updateMonitorVolumeLabel();
            if (onMonitorVolumeChanged) onMonitorVolumeChanged ((float) monitorVolumeSlider.getValue());
        };
        addAndMakeVisible (monitorVolumeSlider);
        styleLabel (monitorVolumeValue, 11.0f);
        monitorVolumeValue.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        monitorVolumeValue.setJustificationType (juce::Justification::centredRight);
        monitorVolumeValue.setText ("100%", juce::dontSendNotification);

        styleLabel (hintLabel, 11.0f);
        hintLabel.setColour (juce::Label::textColourId, juce::Colour (0xA6F5F9F8));
        hintLabel.setJustificationType (juce::Justification::centredRight);
        hintLabel.setText ("Loop Rec -> perform -> Loop Rec again: the take loops automatically.",
                           juce::dontSendNotification);

        progressBar.setColour (juce::ProgressBar::backgroundColourId, juce::Colour (0xFF001C1C));
        progressBar.setColour (juce::ProgressBar::foregroundColourId, juce::Colour (0xFF00E676));
        addAndMakeVisible (progressBar);

        styleLabel (libraryLabel, 12.0f);
        libraryLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));

        styleButton (loadButton, juce::Colour (0xFF001C1C));
        loadButton.setButtonText ("Load");
        loadButton.onClick = [this]
        {
            const int row = loopList.getSelectedRow();
            if (row >= 0 && row < (int) libraryItems.size())
                if (onLoadRequested) onLoadRequested (libraryItems[(size_t) row].kind,
                                                      libraryItems[(size_t) row].index);
        };
        addAndMakeVisible (loadButton);

        styleButton (storeButton, juce::Colour (0xFF00E676));
        storeButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
        storeButton.setButtonText ("Store...");
        storeButton.onClick = [this] { if (onStoreRequested) onStoreRequested(); };
        addAndMakeVisible (storeButton);

        styleButton (deleteButton, juce::Colour (0xFFD9534F));
        deleteButton.setButtonText ("Delete");
        deleteButton.onClick = [this]
        {
            const int row = loopList.getSelectedRow();
            if (row >= 0 && row < (int) libraryItems.size())
                if (onDeleteRequested) onDeleteRequested (libraryItems[(size_t) row].kind,
                                                          libraryItems[(size_t) row].index);
        };
        addAndMakeVisible (deleteButton);

        loopList.setModel (this);
        loopList.setRowHeight (22);
        loopList.setMultipleSelectionEnabled (false);
        loopList.setColour (juce::ListBox::backgroundColourId, juce::Colour (0xFF021A1A));
        loopList.setColour (juce::ListBox::outlineColourId,    juce::Colour (0xFF001C1C));
        loopList.setOutlineThickness (1);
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

        // ── Max-view track strips ───────────────────────────────────────────
        for (int i = 0; i < kNumTracks; ++i)
        {
            const size_t s = (size_t) i;
            trackRecButtons[s].setButtonText ("REC");
            trackOvrButtons[s].setButtonText ("OVR");
            trackPlayButtons[s].setButtonText ("PLAY");
            trackStopButtons[s].setButtonText ("STOP");
            trackRevButtons[s].setButtonText ("REV");
            trackDoubleButtons[s].setButtonText ("x2");
            trackHalfButtons[s].setButtonText ("/2");

            styleButton (trackRecButtons[s], Theme::warningRed());
            styleButton (trackOvrButtons[s], juce::Colour (0xFFE6B800));
            trackOvrButtons[s].setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
            styleButton (trackPlayButtons[s], Theme::bangladGreen());
            trackPlayButtons[s].setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
            styleButton (trackStopButtons[s], juce::Colour (0xFF001C1C));
            styleButton (trackRevButtons[s], juce::Colour (0xFF001C1C));
            trackRevButtons[s].setClickingTogglesState (true);
            trackRevButtons[s].setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
            trackRevButtons[s].setColour (juce::TextButton::textColourOnId, juce::Colour (0xFF021A1A));
            styleButton (trackDoubleButtons[s], juce::Colour (0xFF001C1C));
            styleButton (trackHalfButtons[s], juce::Colour (0xFF001C1C));

            trackRecButtons[s].onClick = [this, i] { if (onTrackRecord) onTrackRecord (i); };
            trackOvrButtons[s].onClick = [this, i] { if (onTrackOverdub) onTrackOverdub (i); };
            trackPlayButtons[s].onClick = [this, i] { if (onTrackPlay) onTrackPlay (i); };
            trackStopButtons[s].onClick = [this, i] { if (onTrackStop) onTrackStop (i); };
            trackRevButtons[s].onClick = [this, i]
            {
                if (onTrackReverseToggled)
                    onTrackReverseToggled (i, trackRevButtons[(size_t) i].getToggleState());
            };
            trackDoubleButtons[s].onClick = [this, i] { if (onTrackDouble) onTrackDouble (i); };
            trackHalfButtons[s].onClick = [this, i] { if (onTrackHalf) onTrackHalf (i); };

            trackVolumeLabels[s].setText ("Vol", juce::dontSendNotification);
            trackVolumeLabels[s].setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
            trackVolumeLabels[s].setFont (juce::Font (juce::FontOptions (10.0f)));
            trackFeedbackLabels[s].setText ("FB", juce::dontSendNotification);
            trackFeedbackLabels[s].setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
            trackFeedbackLabels[s].setFont (juce::Font (juce::FontOptions (10.0f)));

            trackVolSliders[s].setSliderStyle (juce::Slider::LinearHorizontal);
            trackVolSliders[s].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            trackVolSliders[s].setRange (0.0, 1.0, 0.01);
            trackVolSliders[s].setValue (1.0, juce::dontSendNotification);
            trackVolSliders[s].setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
            trackVolSliders[s].setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
            trackVolSliders[s].setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
            trackVolSliders[s].onValueChange = [this, i]
            {
                if (onTrackVolumeChanged)
                    onTrackVolumeChanged (i, (float) trackVolSliders[(size_t) i].getValue());
            };

            trackFeedbackSliders[s].setSliderStyle (juce::Slider::LinearHorizontal);
            trackFeedbackSliders[s].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            trackFeedbackSliders[s].setRange (0.0, 1.0, 0.01);
            trackFeedbackSliders[s].setValue (1.0, juce::dontSendNotification);
            trackFeedbackSliders[s].setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
            trackFeedbackSliders[s].setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
            trackFeedbackSliders[s].setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
            trackFeedbackSliders[s].onValueChange = [this, i]
            {
                if (onTrackFeedbackChanged)
                    onTrackFeedbackChanged (i, (float) trackFeedbackSliders[(size_t) i].getValue());
            };

            trackInfoLabels[s].setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
            trackInfoLabels[s].setFont (juce::Font (juce::FontOptions (10.0f)));
            trackInfoLabels[s].setJustificationType (juce::Justification::centredLeft);
            trackInfoLabels[s].setText ("No loop", juce::dontSendNotification);

            trackSrcLabels[s].setColour (juce::Label::textColourId, juce::Colour (0xFFB8C9C7));
            trackSrcLabels[s].setFont (juce::Font (juce::FontOptions (9.0f)));
            trackSrcLabels[s].setJustificationType (juce::Justification::centredLeft);
            trackSrcLabels[s].setText ("Src: Input + Sampler", juce::dontSendNotification);

            trackClrButtons[s].setButtonText ("CLR");
            trackClrButtons[s].setColour (juce::TextButton::buttonColourId, Theme::warningRed());
            trackClrButtons[s].setColour (juce::TextButton::textColourOffId, Theme::antiFlashWhite());
            trackClrButtons[s].holdMs = 500;
            trackClrButtons[s].holdColour = Theme::warningRed();
            trackClrButtons[s].onConfirmed = [this, i]
            {
                if (onClearTrack) onClearTrack (i);
            };

            addChildComponent (trackClrButtons[s]);
            addChildComponent (trackSrcLabels[s]);

            addChildComponent (trackRecButtons[s]);
            addChildComponent (trackOvrButtons[s]);
            addChildComponent (trackPlayButtons[s]);
            addChildComponent (trackStopButtons[s]);
            addChildComponent (trackRevButtons[s]);
            addChildComponent (trackDoubleButtons[s]);
            addChildComponent (trackHalfButtons[s]);
            addChildComponent (trackVolumeLabels[s]);
            addChildComponent (trackFeedbackLabels[s]);
            addChildComponent (trackVolSliders[s]);
            addChildComponent (trackFeedbackSliders[s]);
            addChildComponent (trackInfoLabels[s]);
        }

        // Clear All (Max view) with hold-to-confirm.
        clearAllButton.setButtonText ("Clear All (hold)");
        clearAllButton.setColour (juce::TextButton::buttonColourId, Theme::warningRed());
        clearAllButton.setColour (juce::TextButton::textColourOffId, Theme::antiFlashWhite());
        clearAllButton.holdMs = 800;
        clearAllButton.holdColour = Theme::warningRed();
        clearAllButton.onConfirmed = [this] { if (onClearAll) onClearAll(); };
        addChildComponent (clearAllButton);

        // Selected-track context line + persistent touch help.
        styleLabel (contextLabel, 10.0f);
        contextLabel.setColour (juce::Label::textColourId, Theme::bangladGreen());
        contextLabel.setFont (juce::Font (juce::FontOptions (10.0f, juce::Font::bold)));
        contextLabel.setJustificationType (juce::Justification::centredLeft);
        contextLabel.setText ("Editing Track 1 - Source: Input + Sampler - State: EMPTY",
                              juce::dontSendNotification);

        styleLabel (helpLabel, 10.0f);
        helpLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFB8C9C7));
        helpLabel.setFont (juce::Font (juce::FontOptions (10.0f)));
        helpLabel.setJustificationType (juce::Justification::topLeft);
        helpLabel.setText (
            "Touch help: Select a track header. REC records from its Source. Hold CLR to clear that track. Clear All clears everything.",
            juce::dontSendNotification);

        addChildComponent (waveform);
        addChildComponent (waveformLabel);
        waveformLabel.setText ("LOOP WAVEFORM", juce::dontSendNotification);
        waveformLabel.setColour (juce::Label::textColourId, juce::Colour (0xFF00E676));
        waveformLabel.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));

        setMaxView (false);
        setStatus (false, false, false, false, false, 0.0, 0.0, 0.0, 0.0, "--");
        setLibrary ("", {}, -1, false);
    }

    // ── Existing callbacks ──────────────────────────────────────────────────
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

    // New multi-track callbacks.
    std::function<void(int)> onTrackSelected;
    std::function<void(float)> onFeedbackChanged;
    std::function<void(bool)> onReverseToggled;
    std::function<void()> onDoubleLength;
    std::function<void()> onHalfLength;
    std::function<void(bool)> onQuantizeToggled;
    std::function<void(int)> onQuantizeModeChanged;
    std::function<void(bool)> onCountInToggled;
    std::function<void(int)> onLoopLengthBarsChanged;
    std::function<void(int)> onTrackRecord;
    std::function<void(int)> onTrackOverdub;
    std::function<void(int)> onTrackPlay;
    std::function<void(int)> onTrackStop;
    std::function<void(int, float)> onTrackVolumeChanged;
    std::function<void(int, float)> onTrackFeedbackChanged;
    std::function<void(int, bool)> onTrackReverseToggled;
    std::function<void(int)> onTrackDouble;
    std::function<void(int)> onTrackHalf;
    std::function<void(int)> onLooperMidiChannelChanged;
    std::function<void(int)> onClearTrack;
    std::function<void()> onClearAll;
    std::function<void()> onTapTempo;
    std::function<void(int)> onBpmNudge;

    void setLibrary (const juce::String& bankLabel,
                     const std::vector<LooperListItem>& items,
                     int activeRow, bool storeEnabled)
    {
        const bool bankChanged = (bankLabel != lastBankLabel);
        libraryLabel.setText (bankLabel.isNotEmpty()
                                  ? "Bank loops - " + bankLabel
                                  : "Bank loops",
                              juce::dontSendNotification);
        libraryItems = items;
        lastBankLabel = bankLabel;
        storeAvailable = storeEnabled;

        suppressListCallback = true;
        loopList.updateContent();
        if (activeRow >= 0 && activeRow < (int) libraryItems.size())
            loopList.selectRow (activeRow, false, true);
        else if (bankChanged || activeRow < 0)
            loopList.deselectAllRows();
        suppressListCallback = false;

        if (activeRow != lastActiveRow)
            lastActiveRow = activeRow;
        updateLibraryButtons();
        loopList.repaint();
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
        if (std::abs (volumeSlider.getValue() - clamped) > 1.0e-6)
            volumeSlider.setValue (clamped, juce::dontSendNotification);
        updateVolumeLabel();
    }

    void setMetronomeState (bool on, float vol)
    {
        metronomeButton.setToggleState (on, juce::dontSendNotification);
        metronomeVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double) vol),
                                        juce::dontSendNotification);
        metronomeVolumeValue.setText (juce::String (juce::roundToInt (vol * 100.0f)) + "%",
                                      juce::dontSendNotification);
    }

    void setMetronomeVolume (float vol)
    {
        metronomeVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double) vol),
                                        juce::dontSendNotification);
        metronomeVolumeValue.setText (juce::String (juce::roundToInt (vol * 100.0f)) + "%",
                                      juce::dontSendNotification);
    }

    void setTapTempoReadout (double bpm)
    {
        tapTempoButton.setButtonText (bpm > 0.0
                                          ? "TAP " + juce::String (juce::roundToInt (bpm))
                                          : "Tap");
    }

    void setBpmReadout (double bpm)
    {
        bpmLabel.setText (bpm > 0.0 ? "BPM: " + juce::String (bpm, 1) : "BPM: --",
                          juce::dontSendNotification);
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

    // Existing single-track status push (still used by legacy callers).
    void setStatus (bool recording, bool overdubbing, bool playing, bool hasLoop,
                    bool analyzing, double recSeconds, double loopSeconds,
                    double bpm, double progress, const juce::String& inputName)
    {
        isRecordingNow = recording;
        isOverdubbingNow = overdubbing;

        loopRecButton.setEnabled (! overdubbing);
        loopRecButton.setToggleState (recording, juce::dontSendNotification);
        loopRecButton.setButtonText (recording ? "Stop Rec" : "Loop Rec");
        sourceCombo.setEnabled (! recording && ! overdubbing);
        stopButton.setEnabled (recording || playing || overdubbing);
        stopButton.setButtonText (recording ? "Stop Rec" : "Stop");
        playButton.setEnabled (hasLoop && ! recording && ! playing && ! overdubbing);
        playButton.setColour (juce::TextButton::buttonColourId,
                              playing ? Theme::bangladGreen() : Theme::darkGreen());
        playButton.setColour (juce::TextButton::textColourOffId,
                              playing ? Theme::richBlack() : Theme::antiFlashWhite());
        overdubButton.setEnabled (hasLoop && ! recording);
        overdubButton.setToggleState (overdubbing, juce::dontSendNotification);
        overdubButton.setButtonText (overdubbing ? "Stop Ovd" : "Overdub");
        clearButton.setEnabled (hasLoop || recording || overdubbing);

        const bool canTransform = hasLoop && ! recording && ! overdubbing;
        reverseButton.setEnabled (canTransform);
        doubleButton.setEnabled (canTransform);
        halfButton.setEnabled (canTransform);

        updateUndoButton();
        updateLibraryButtons();
        undoButton.setEnabled (undoAvailable && ! recording && ! overdubbing && hasLoop);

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
        setTapTempoReadout (analyzing ? 0.0 : bpm);
        inputLabel.setText ("Resolved input: " + inputName, juce::dontSendNotification);
        currentResolvedInput = inputName;

        // Per-track source tag.  Source is a single global source shared by all
        // four tracks, so every strip shows the same tag.
        const int mode = LooperSourceMode::clampMode (sourceCombo.getSelectedId() - 1);
        if (mode == LooperSourceMode::kRecInput)
            currentSourceTag = "Rec input (" + inputName + ")";
        else if (mode == LooperSourceMode::kSamplerMix)
            currentSourceTag = "Sampler mix";
        else if (mode == LooperSourceMode::kBoth)
            currentSourceTag = "Input + Sampler";
        else
            currentSourceTag = inputName;

        for (int i = 0; i < kNumTracks; ++i)
            trackSrcLabels[(size_t) i].setText ("Src: " + currentSourceTag,
                                                juce::dontSendNotification);

        progressValue = juce::jlimit (0.0, 1.0, progress);
        progressBar.repaint();
        refreshContextLabel();
    }

    // Push all track states + selected track.
    void setTrackUi (const std::array<LooperTrackUi, kNumTracks>& ui, int newSelectedTrack)
    {
        trackUi = ui;
        selectedTrack = juce::jlimit (0, kNumTracks - 1, newSelectedTrack);
        activeTrack = selectedTrack;

        for (int i = 0; i < kNumTracks; ++i)
        {
            const auto& u = trackUi[(size_t) i];
            const bool selected = (i == selectedTrack);
            const bool empty = ! u.hasLoop && u.state != 1 && u.state != 3;

            auto& b = trackButtons[(size_t) i];
            if (selected)
            {
                b.setColour (juce::TextButton::buttonColourId, Theme::padSelectedFill());
                b.setColour (juce::TextButton::buttonOnColourId, Theme::padSelectedFill());
                b.setColour (juce::TextButton::textColourOffId, Theme::padSelectedText());
                b.setColour (juce::TextButton::textColourOnId, Theme::padSelectedText());
                b.setButtonText ("Track " + juce::String (i + 1) + " - SELECTED");
            }
            else
            {
                b.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF0D2A2A));
                b.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF0D2A2A));
                b.setColour (juce::TextButton::textColourOffId, Theme::antiFlashWhite().withAlpha (0.55f));
                b.setColour (juce::TextButton::textColourOnId, Theme::antiFlashWhite().withAlpha (0.55f));
                b.setButtonText ("Track " + juce::String (i + 1));
            }

            auto& rec  = trackRecButtons[(size_t) i];
            auto& ovr  = trackOvrButtons[(size_t) i];
            auto& playB = trackPlayButtons[(size_t) i];
            auto& stopB = trackStopButtons[(size_t) i];
            auto& clr  = trackClrButtons[(size_t) i];

            rec.setColour (juce::TextButton::buttonColourId,
                           u.state == 1 ? Theme::warningRed() : Theme::darkGreen());
            rec.setColour (juce::TextButton::textColourOffId, Theme::antiFlashWhite());
            rec.setButtonText (u.state == 1 ? "STOP REC" : "REC");

            ovr.setColour (juce::TextButton::buttonColourId,
                           u.state == 3 ? Theme::bangladGreen() : Theme::darkGreen());
            ovr.setColour (juce::TextButton::textColourOffId,
                           u.state == 3 ? Theme::richBlack() : Theme::antiFlashWhite());

            playB.setColour (juce::TextButton::buttonColourId,
                             u.state == 2 ? Theme::bangladGreen() : Theme::darkGreen());
            playB.setColour (juce::TextButton::textColourOffId,
                             u.state == 2 ? Theme::richBlack() : Theme::antiFlashWhite());

            stopB.setColour (juce::TextButton::buttonColourId, Theme::darkGreen());
            stopB.setButtonText (u.state == 1 ? "STOP REC" : "STOP");

            // Empty tracks dim everything except REC.
            ovr.setEnabled (! empty && u.state != 1);
            playB.setEnabled (! empty && u.state != 2);
            stopB.setEnabled (! empty || u.state == 1);
            trackRevButtons[(size_t) i].setEnabled (! empty);
            trackDoubleButtons[(size_t) i].setEnabled (! empty);
            trackHalfButtons[(size_t) i].setEnabled (! empty);
            trackVolSliders[(size_t) i].setEnabled (! empty);
            trackFeedbackSliders[(size_t) i].setEnabled (! empty);
            clr.setEnabled (! empty);
            clr.setColour (juce::TextButton::buttonColourId,
                           empty ? Theme::darkGreen() : Theme::warningRed());

            if (std::abs (trackVolSliders[(size_t) i].getValue() - (double) u.volume) > 1.0e-6)
                trackVolSliders[(size_t) i].setValue (u.volume, juce::dontSendNotification);
            if (std::abs (trackFeedbackSliders[(size_t) i].getValue() - (double) u.feedback) > 1.0e-6)
                trackFeedbackSliders[(size_t) i].setValue (u.feedback, juce::dontSendNotification);
            if (trackRevButtons[(size_t) i].getToggleState() != u.reverse)
                trackRevButtons[(size_t) i].setToggleState (u.reverse, juce::dontSendNotification);

            trackInfoLabels[(size_t) i].setText (stateTextFor (u), juce::dontSendNotification);
        }

        // Clear All is dimmed when every track is EMPTY, active red otherwise.
        bool anyHasAudio = false;
        for (const auto& u : trackUi)
            if (u.hasLoop || u.state == 1 || u.state == 3)
                anyHasAudio = true;
        clearAllButton.setEnabled (anyHasAudio);
        clearAllButton.setColour (juce::TextButton::buttonColourId,
                                  anyHasAudio ? Theme::warningRed()
                                              : Theme::warningRed().withAlpha (0.25f));

        // Mirror selected track values into compact controls.
        const auto& sel = trackUi[(size_t) selectedTrack];
        if (std::abs (feedbackSlider.getValue() - (double) sel.feedback) > 1.0e-6)
            feedbackSlider.setValue (sel.feedback, juce::dontSendNotification);
        updateFeedbackLabel();
        if (reverseButton.getToggleState() != sel.reverse)
            reverseButton.setToggleState (sel.reverse, juce::dontSendNotification);
        const int bars = sel.bars;
        const int wantedId = bars == 0 ? 1 : bars == 1 ? 2 : bars == 2 ? 3 : bars == 4 ? 4 : 5;
        if (lenCombo.getSelectedId() != wantedId)
            lenCombo.setSelectedId (wantedId, juce::dontSendNotification);

        refreshContextLabel();
        setWaveformForTrack (selectedTrack);
    }

    void setSelectedTrack (int track)
    {
        selectTrack (track, false);
    }

    void setFeedbackValue (float feedback)
    {
        const double v = juce::jlimit (0.0, 1.0, (double) feedback);
        if (std::abs (feedbackSlider.getValue() - v) > 1.0e-6)
            feedbackSlider.setValue (v, juce::dontSendNotification);
        updateFeedbackLabel();
    }

    void setReverseValue (bool reverse)
    {
        if (reverseButton.getToggleState() != reverse)
            reverseButton.setToggleState (reverse, juce::dontSendNotification);
    }

    void setLoopLengthBars (int bars)
    {
        const int wantedId = bars == 0 ? 1 : bars == 1 ? 2 : bars == 2 ? 3 : bars == 4 ? 4 : 5;
        if (lenCombo.getSelectedId() != wantedId)
            lenCombo.setSelectedId (wantedId, juce::dontSendNotification);
    }

    void setQuantizeEnabled (bool on)
    {
        if (quantizeButton.getToggleState() != on)
            quantizeButton.setToggleState (on, juce::dontSendNotification);
        quantizeCombo.setEnabled (on);
    }

    void setQuantizeMode (int mode)
    {
        mode = juce::jlimit (1, 3, mode);
        if (quantizeCombo.getSelectedId() != mode)
            quantizeCombo.setSelectedId (mode, juce::dontSendNotification);
    }

    void setCountInEnabled (bool on)
    {
        if (countInButton.getToggleState() != on)
            countInButton.setToggleState (on, juce::dontSendNotification);
    }

    void setLooperMidiChannel (int channel)
    {
        channel = juce::jlimit (1, 16, channel);
        if (looperMidiChannelCombo.getSelectedId() != channel)
            looperMidiChannelCombo.setSelectedId (channel, juce::dontSendNotification);
        looperMidiBadge.setText ("Looper MIDI: CH " + juce::String (channel)
                                     + " | Notes 36-56 | CC 22-28",
                                 juce::dontSendNotification);
    }

    void setKnobHubLooperMode (bool looperMode)
    {
        knobHubLooperMode = looperMode;
        refreshKnobHubLabel();
    }

    void setMaxView (bool shouldMax)
    {
        if (maxView == shouldMax)
            return;
        maxView = shouldMax;

        const bool compactVisible = ! maxView;
        for (auto* c : std::initializer_list<juce::Component*>{
                &loopRecButton, &stopButton, &playButton, &overdubButton,
                &clearButton, &undoButton, &reverseButton, &doubleButton, &halfButton,
                &statusLabel, &sourceLabel, &sourceCombo, &inputLabel, &inputMeter,
                &bpmLabel, &lengthLabel, &volumeLabel, &volumeSlider, &volumeValue,
                &feedbackLabel, &feedbackSlider, &feedbackValue, &quantizeButton,
                &quantizeCombo, &countInButton, &lenCombo, &progressBar, &libraryLabel,
                &loadButton, &storeButton, &deleteButton, &loopList})
            c->setVisible (compactVisible);

        // Track buttons are used as headers in both layouts.
        for (int i = 0; i < kNumTracks; ++i)
        {
            const size_t s = (size_t) i;
            for (auto* c : std::initializer_list<juce::Component*>{
                    &trackRecButtons[s], &trackOvrButtons[s], &trackPlayButtons[s],
                    &trackStopButtons[s], &trackRevButtons[s], &trackDoubleButtons[s],
                    &trackHalfButtons[s], &trackVolumeLabels[s], &trackFeedbackLabels[s],
                    &trackVolSliders[s], &trackFeedbackSliders[s], &trackInfoLabels[s],
                    &trackClrButtons[s], &trackSrcLabels[s]})
                c->setVisible (maxView);
        }
        clearAllButton.setVisible (maxView);
        waveform.setVisible (maxView);
        waveformLabel.setVisible (maxView);

        // Context + touch-help lines are visible in both layouts.
        contextLabel.setVisible (true);
        helpLabel.setVisible (true);

        // Looper MIDI badge + channel + knob-hub status are visible in both
        // layouts; the full mapping readout is Max-view only.
        looperMidiBadge.setVisible (true);
        looperMidiChannelCombo.setVisible (true);
        knobHubModeLabel.setVisible (true);
        looperMidiMapLabel.setVisible (false);
        midiMapButton.setVisible (true);

        // In max view, keep metronome/monitor/source/master controls visible in
        // the global bar.
        for (auto* c : std::initializer_list<juce::Component*>{
                &metronomeButton, &metronomeVolumeSlider, &metronomeVolumeValue,
                &monitorButton, &monitorOutCombo, &monitorVolumeLabel,
                &monitorVolumeSlider, &monitorVolumeValue, &hintLabel})
            c->setVisible (true);

        if (! maxView)
        {
            // Source/volume/feedback are compact-row controls in normal view too.
            sourceLabel.setVisible (true); sourceCombo.setVisible (true);
            inputLabel.setVisible (true); inputMeter.setVisible (true);
            bpmLabel.setVisible (true); lengthLabel.setVisible (true);
            volumeLabel.setVisible (true); volumeSlider.setVisible (true); volumeValue.setVisible (true);
            feedbackLabel.setVisible (true); feedbackSlider.setVisible (true); feedbackValue.setVisible (true);
            quantizeButton.setVisible (true); quantizeCombo.setVisible (true);
            countInButton.setVisible (true); lenCombo.setVisible (true);
            libraryLabel.setVisible (true); loadButton.setVisible (true);
            storeButton.setVisible (true); deleteButton.setVisible (true); loopList.setVisible (true);
            progressBar.setVisible (true);
            statusLabel.setVisible (true);
            hintLabel.setVisible (true);
        }
        else
        {
            // Compact-only transport/library rows are hidden in max view.
            for (auto* c : std::initializer_list<juce::Component*>{
                    &sourceLabel, &sourceCombo, &inputLabel, &inputMeter,
                    &bpmLabel, &lengthLabel, &libraryLabel, &loadButton,
                    &storeButton, &deleteButton, &loopList, &progressBar,
                    &statusLabel})
                c->setVisible (false);
            volumeLabel.setVisible (true); volumeSlider.setVisible (true); volumeValue.setVisible (true);
            feedbackLabel.setVisible (true); feedbackSlider.setVisible (true); feedbackValue.setVisible (true);
            quantizeButton.setVisible (true); quantizeCombo.setVisible (true);
            countInButton.setVisible (true); lenCombo.setVisible (true);
        }
        refreshKnobHubLabel();
        resized();
        repaint();
    }

    void setTrackWaveformPeaks (int track, const std::vector<WaveformPeakBin>& peaks, double seconds)
    {
        track = juce::jlimit (0, kNumTracks - 1, track);
        trackPeaks[(size_t) track] = peaks;
        trackDurations[(size_t) track] = seconds;
        if (track == selectedTrack)
            setWaveformForTrack (track);
    }

    void clearAllTrackWaveforms()
    {
        for (auto& p : trackPeaks) p.clear();
        for (auto& d : trackDurations) d = 0.0;
        waveform.clear();
    }

    // ── Standard callbacks / methods ────────────────────────────────────────
    void resized() override
    {
        if (maxView)
        {
            resizedMax();
            return;
        }
        resizedCompact();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Theme::richBlack());
    }

private:
    struct NoFocusLAF : public JaibaLookAndFeel
    {
        std::unique_ptr<juce::FocusOutline> createFocusOutlineForComponent (juce::Component&) override
        {
            return nullptr;
        }
    };

    static juce::Colour trackStateColour (int state)
    {
        switch (state)
        {
            case 1: return Theme::warningRed();
            case 2: return Theme::bangladGreen();
            case 3: return juce::Colour (0xFFE6B800);
            default: return juce::Colour (0xFF2E6FA8);
        }
    }

    static juce::Colour trackStateTextColour (int state)
    {
        return (state == 2 || state == 3) ? juce::Colour (0xFF021A1A)
                                          : Theme::antiFlashWhite();
    }

    void selectTrack (int track, bool notify)
    {
        track = juce::jlimit (0, kNumTracks - 1, track);
        if (selectedTrack != track)
        {
            selectedTrack = track;
            setTrackUi (trackUi, selectedTrack);
        }
        if (notify && onTrackSelected)
            onTrackSelected (selectedTrack);
    }

    void setWaveformForTrack (int track)
    {
        track = juce::jlimit (0, kNumTracks - 1, track);
        waveform.setPeaks (track, trackPeaks[(size_t) track], trackDurations[(size_t) track]);
    }

    void resizedCompact()
    {
        auto area = getLocalBounds().reduced (12, 8);
        if (area.isEmpty()) return;

        // Playback/recording progress bar is at the bottom of the fixed rows.
        // Row 0: track selector (header hit area >= 44 px).
        {
            auto row = area.removeFromTop (44);
            const int w = row.getWidth() / kNumTracks;
            for (int i = 0; i < kNumTracks; ++i)
                trackButtons[(size_t) i].setBounds (row.removeFromLeft (w).reduced (2, 2));
        }
        area.removeFromTop (2);

        // Context + compact help lines.
        contextLabel.setBounds (area.removeFromTop (15));
        area.removeFromTop (1);
        helpLabel.setBounds (area.removeFromTop (14));
        area.removeFromTop (4);

        // Row 1: transport.
        {
            auto row = area.removeFromTop (44);
            loopRecButton.setBounds (row.removeFromLeft (112).reduced (1, 2));
            row.removeFromLeft (4);
            stopButton.setBounds (row.removeFromLeft (72).reduced (1, 2));
            row.removeFromLeft (4);
            playButton.setBounds (row.removeFromLeft (60).reduced (1, 2));
            row.removeFromLeft (4);
            overdubButton.setBounds (row.removeFromLeft (92).reduced (1, 2));
            row.removeFromLeft (4);
            clearButton.setBounds (row.removeFromLeft (92).reduced (1, 2));
            row.removeFromLeft (4);
            undoButton.setBounds (row.removeFromLeft (68).reduced (1, 2));
            row.removeFromLeft (4);
            reverseButton.setBounds (row.removeFromLeft (48).reduced (1, 2));
            row.removeFromLeft (3);
            doubleButton.setBounds (row.removeFromLeft (40).reduced (1, 2));
            row.removeFromLeft (3);
            halfButton.setBounds (row.removeFromLeft (40).reduced (1, 2));
            row.removeFromLeft (8);
            statusLabel.setBounds (row);
        }
        area.removeFromTop (8);

        // Row 2: source / capture / meter / BPM / length.
        {
            auto row = area.removeFromTop (22);
            sourceLabel.setBounds (row.removeFromLeft (72));
            sourceCombo.setBounds (row.removeFromLeft (170).withSizeKeepingCentre (170, 22));
            row.removeFromLeft (8);
            inputLabel.setBounds (row.removeFromLeft (150));
            row.removeFromLeft (12);
            inputMeter.setBounds (row.removeFromLeft (120).withSizeKeepingCentre (120, 20));
            row.removeFromLeft (8);
            bpmLabel.setBounds (row.removeFromLeft (100));
            lengthLabel.setBounds (row);
        }
        area.removeFromTop (6);

        // Row 3: master loop volume + feedback + quantization/length.
        {
            auto row = area.removeFromTop (24);
            volumeLabel.setBounds (row.removeFromLeft (50));
            volumeSlider.setBounds (row.removeFromLeft (140).withSizeKeepingCentre (140, 22));
            volumeValue.setBounds (row.removeFromLeft (38));
            row.removeFromLeft (8);
            feedbackLabel.setBounds (row.removeFromLeft (58));
            feedbackSlider.setBounds (row.removeFromLeft (120).withSizeKeepingCentre (120, 22));
            feedbackValue.setBounds (row.removeFromLeft (38));
            row.removeFromLeft (8);
            quantizeButton.setBounds (row.removeFromLeft (48).reduced (1, 2));
            row.removeFromLeft (3);
            quantizeCombo.setBounds (row.removeFromLeft (72));
            row.removeFromLeft (3);
            countInButton.setBounds (row.removeFromLeft (44).reduced (1, 2));
            row.removeFromLeft (3);
            lenCombo.setBounds (row.removeFromLeft (84));
        }
        area.removeFromTop (4);

        // Row 4: Tap Tempo / BPM nudge / metronome (44 px touch row).
        {
            auto row = area.removeFromTop (44);
            tapTempoButton.setBounds (row.removeFromLeft (80).reduced (1, 1));
            row.removeFromLeft (4);
            bpmMinusButton.setBounds (row.removeFromLeft (40).reduced (1, 1));
            row.removeFromLeft (3);
            bpmPlusButton.setBounds (row.removeFromLeft (40).reduced (1, 1));
            row.removeFromLeft (8);
            metronomeButton.setBounds (row.removeFromLeft (68).reduced (1, 1));
            row.removeFromLeft (4);
            metronomeVolumeSlider.setBounds (row.removeFromLeft (120).withSizeKeepingCentre (120, 22));
            row.removeFromLeft (4);
            metronomeVolumeValue.setBounds (row.removeFromLeft (34));
            row.removeFromLeft (10);
            hintLabel.setBounds (row);
        }
        area.removeFromTop (4);

        // Row 5: monitor.
        {
            auto row = area.removeFromTop (28);
            monitorButton.setBounds (row.removeFromLeft (84).reduced (1, 3));
            row.removeFromLeft (4);
            monitorOutCombo.setBounds (row.removeFromLeft (170).withSizeKeepingCentre (170, 22));
            row.removeFromLeft (4);
            monitorVolumeLabel.setBounds (row.removeFromLeft (26));
            monitorVolumeSlider.setBounds (row.removeFromLeft (120).withSizeKeepingCentre (120, 22));
            row.removeFromLeft (4);
            monitorVolumeValue.setBounds (row.removeFromLeft (42));
        }
        area.removeFromTop (6);

        // Row 6: Looper MIDI badge + channel + knob-hub status.
        {
            auto row = area.removeFromTop (20);
            looperMidiBadge.setBounds (row.removeFromLeft (300));
            row.removeFromLeft (6);
            looperMidiChannelCombo.setBounds (row.removeFromLeft (76));
            row.removeFromLeft (8);
            knobHubModeLabel.setBounds (row);
        }
        area.removeFromTop (4);

        // Row 7: progress.
        progressBar.setBounds (area.removeFromTop (14));
        area.removeFromTop (6);

        // Row 7: library header + list.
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

    void resizedMax()
    {
        auto area = getLocalBounds().reduced (12, 8);
        if (area.isEmpty()) return;

        // Bottom global bar (three rows incl. the Looper MIDI strip).  Clear All
        // and the compact MIDI Map toggle live here so the waveform keeps its room.
        auto globalBar = area.removeFromBottom (106).reduced (4, 2);
        {
            auto row = globalBar.removeFromTop (26);
            volumeLabel.setBounds (row.removeFromLeft (52));
            volumeSlider.setBounds (row.removeFromLeft (150).withSizeKeepingCentre (150, 22));
            volumeValue.setBounds (row.removeFromLeft (40));
            row.removeFromLeft (8);
            feedbackLabel.setBounds (row.removeFromLeft (58));
            feedbackSlider.setBounds (row.removeFromLeft (130).withSizeKeepingCentre (130, 22));
            feedbackValue.setBounds (row.removeFromLeft (40));
            row.removeFromLeft (8);
            quantizeButton.setBounds (row.removeFromLeft (50).reduced (1, 2));
            row.removeFromLeft (3);
            quantizeCombo.setBounds (row.removeFromLeft (76));
            row.removeFromLeft (3);
            countInButton.setBounds (row.removeFromLeft (48).reduced (1, 2));
            row.removeFromLeft (3);
            lenCombo.setBounds (row.removeFromLeft (90));
            row.removeFromLeft (10);
            hintLabel.setBounds (row);
        }
        globalBar.removeFromTop (4);
        {
            auto row = globalBar.removeFromTop (28);
            sourceLabel.setBounds (row.removeFromLeft (46));
            sourceCombo.setBounds (row.removeFromLeft (170).withSizeKeepingCentre (170, 22));
            row.removeFromLeft (8);
            metronomeButton.setBounds (row.removeFromLeft (68).reduced (1, 2));
            row.removeFromLeft (4);
            metronomeVolumeSlider.setBounds (row.removeFromLeft (100).withSizeKeepingCentre (100, 22));
            row.removeFromLeft (3);
            metronomeVolumeValue.setBounds (row.removeFromLeft (36));
            row.removeFromLeft (8);
            monitorButton.setBounds (row.removeFromLeft (74).reduced (1, 2));
            row.removeFromLeft (4);
            monitorOutCombo.setBounds (row.removeFromLeft (120).withSizeKeepingCentre (120, 22));
            row.removeFromLeft (4);
            monitorVolumeLabel.setBounds (row.removeFromLeft (22));
            monitorVolumeSlider.setBounds (row.removeFromLeft (90).withSizeKeepingCentre (90, 22));
            row.removeFromLeft (3);
            monitorVolumeValue.setBounds (row.removeFromLeft (36));
        }
        globalBar.removeFromTop (4);
        {
            auto row = globalBar.removeFromTop (44);
            clearAllButton.setBounds (row.removeFromRight (122).reduced (1, 1));
            looperMidiBadge.setBounds (row.removeFromLeft (200));
            row.removeFromLeft (4);
            looperMidiChannelCombo.setBounds (row.removeFromLeft (66).withSizeKeepingCentre (66, 24));
            row.removeFromLeft (4);
            midiMapButton.setBounds (row.removeFromLeft (80).reduced (1, 1));
            row.removeFromLeft (4);
            tapTempoButton.setBounds (row.removeFromLeft (70).reduced (1, 1));
            row.removeFromLeft (4);
            bpmMinusButton.setBounds (row.removeFromLeft (40).reduced (1, 1));
            row.removeFromLeft (3);
            bpmPlusButton.setBounds (row.removeFromLeft (40).reduced (1, 1));
            row.removeFromLeft (6);
            knobHubModeLabel.setBounds (row);
        }
        area.removeFromBottom (6);

        // Four track strips across the top (interactive rows >= 44 px, Vol/FB
        // merged into one row to keep the strip compact and the waveform tall).
        const int stripH = juce::jlimit (210, 240, area.getHeight() / 2);
        auto stripRow = area.removeFromTop (stripH);
        const int colW = stripRow.getWidth() / kNumTracks;
        for (int i = 0; i < kNumTracks; ++i)
        {
            const size_t s = (size_t) i;
            auto col = stripRow.removeFromLeft (colW).reduced (4, 2);

            trackButtons[s].setBounds (col.removeFromTop (44).reduced (0, 1));
            col.removeFromTop (1);
            trackSrcLabels[s].setBounds (col.removeFromTop (13));
            col.removeFromTop (2);

            auto btnRow = col.removeFromTop (44);
            const int bw = btnRow.getWidth() / 4;
            trackRecButtons[s].setBounds (btnRow.removeFromLeft (bw).reduced (3, 1));
            trackOvrButtons[s].setBounds (btnRow.removeFromLeft (bw).reduced (3, 1));
            trackPlayButtons[s].setBounds (btnRow.removeFromLeft (bw).reduced (3, 1));
            trackStopButtons[s].setBounds (btnRow.removeFromLeft (bw).reduced (3, 1));
            col.removeFromTop (2);

            // Vol / FB merged row (two side-by-side 44 px sliders).
            auto vfRow = col.removeFromTop (44);
            auto leftHalf = vfRow.removeFromLeft (vfRow.getWidth() / 2);
            auto rightHalf = vfRow;
            trackVolumeLabels[s].setBounds (leftHalf.removeFromLeft (24).withSizeKeepingCentre (24, 18));
            trackVolSliders[s].setBounds (leftHalf.withTrimmedTop (2).withTrimmedBottom (2));
            trackFeedbackLabels[s].setBounds (rightHalf.removeFromLeft (24).withSizeKeepingCentre (24, 18));
            trackFeedbackSliders[s].setBounds (rightHalf.withTrimmedTop (2).withTrimmedBottom (2));
            col.removeFromTop (2);

            // REV / x2 / /2 / CLR row (44 px, spaced).
            auto bottomRow = col.removeFromTop (44);
            trackRevButtons[s].setBounds (bottomRow.removeFromLeft (48).reduced (3, 1));
            bottomRow.removeFromLeft (4);
            trackDoubleButtons[s].setBounds (bottomRow.removeFromLeft (38).reduced (3, 1));
            bottomRow.removeFromLeft (4);
            trackHalfButtons[s].setBounds (bottomRow.removeFromLeft (38).reduced (3, 1));
            bottomRow.removeFromLeft (4);
            trackClrButtons[s].setBounds (bottomRow.reduced (3, 1));
            col.removeFromTop (2);

            trackInfoLabels[s].setBounds (col.removeFromTop (16));
        }
        area.removeFromTop (6);

        // Selected-track context line + persistent touch help.
        contextLabel.setBounds (area.removeFromTop (16));
        area.removeFromTop (2);
        helpLabel.setBounds (area.removeFromTop (16));
        area.removeFromTop (6);

        // Waveform gets the remaining middle area.
        waveformLabel.setBounds (area.removeFromTop (16));
        area.removeFromTop (2);
        waveform.setBounds (area);
    }

    void refreshKnobHubLabel()
    {
        if (knobHubLooperMode)
        {
            knobHubModeLabel.setColour (juce::Label::textColourId, juce::Colour (0xFF00E676));
            knobHubModeLabel.setText (maxView
                ? "Knob Hub: Looper Mode - 20/52 Pitch, 7 Master, 22 Track Vol, 23 Feedback, 24 Loop Vol, 25 Metro, 26 Monitor, 27 Speed (reserved)"
                : "Knob Hub: Looper Mode",
                juce::dontSendNotification);
        }
        else
        {
            knobHubModeLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
            knobHubModeLabel.setText ("Knob Hub: Pad Mode", juce::dontSendNotification);
        }
    }

    static juce::String stateTextFor (const LooperTrackUi& u)
    {
        switch (u.state)
        {
            case 1: return "RECORDING " + juce::String (u.recSeconds, 2) + " s";
            case 2: return "PLAYING " + juce::String (u.seconds, 2) + " s";
            case 3: return "OVERDUB " + juce::String (u.seconds, 2) + " s";
            case 4: return u.hasLoop ? "STOPPED " + juce::String (u.seconds, 2) + " s"
                                     : "EMPTY - tap REC";
            default: return u.hasLoop ? "STOPPED " + juce::String (u.seconds, 2) + " s"
                                      : "EMPTY - tap REC";
        }
    }

    void refreshContextLabel()
    {
        const int t = juce::jlimit (0, kNumTracks - 1, selectedTrack);
        const auto& sel = trackUi[(size_t) t];
        contextLabel.setText ("Editing Track " + juce::String (t + 1)
                                  + " - Source: " + currentSourceTag
                                  + " (all tracks) - State: " + stateTextFor (sel),
                              juce::dontSendNotification);

        // Compact-mode clear affordance follows the selected track.
        const bool has = sel.hasLoop || sel.state == 1 || sel.state == 3;
        clearButton.setButtonText ("Clear Track " + juce::String (t + 1));
        clearButton.setEnabled (has);
        clearButton.setColour (juce::TextButton::buttonColourId,
                               has ? Theme::warningRed() : juce::Colour (0xFF1A2E2E));

        helpLabel.setText (maxView
            ? "Touch help: Select a track header. REC records from its Source. Hold CLR to clear that track. Clear All clears everything."
            : "Track " + juce::String (t + 1) + " selected - Clear clears Track " + juce::String (t + 1) + ".",
            juce::dontSendNotification);
    }

    void updateUndoButton()
    {
        // Legacy single-track caller: update once setTrackUi has the real data.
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

    void updateFeedbackLabel()
    {
        feedbackValue.setText (juce::String (juce::roundToInt (feedbackSlider.getValue() * 100.0)) + "%",
                               juce::dontSendNotification);
    }

    void updateMonitorVolumeLabel()
    {
        monitorVolumeValue.setText (juce::String (juce::roundToInt (monitorVolumeSlider.getValue() * 100.0)) + "%",
                                    juce::dontSendNotification);
    }

    // ---- ListBoxModel ----
    int getNumRows() override { return (int) libraryItems.size(); }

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

        juce::String text = (e.active ? "> " : "  ");
        text << "[" << (e.trackCount > 1 ? "4T" : "T1") << "] " << e.name;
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
        if (suppressListCallback) return;
        updateLibraryButtons();
        const int row = loopList.getSelectedRow();
        if (row >= 0 && row < (int) libraryItems.size())
            if (onLoopSelected)
                onLoopSelected (libraryItems[(size_t) row].kind,
                                libraryItems[(size_t) row].index);
    }

    // ---- Controls ----
    NoFocusLAF noFocusLaf;

    std::array<juce::TextButton, kNumTracks> trackButtons;
    juce::TextButton loopRecButton { "Loop Rec" };
    juce::TextButton stopButton    { "Stop" };
    juce::TextButton playButton    { "Play" };
    juce::TextButton overdubButton { "Overdub" };
    juce::TextButton clearButton   { "Clear" };
    juce::TextButton undoButton    { "Undo" };
    juce::TextButton reverseButton { "REV" };
    juce::TextButton doubleButton  { "x2" };
    juce::TextButton halfButton    { "/2" };
    juce::TextButton quantizeButton { "Qnt" };
    juce::ComboBox   quantizeCombo;
    juce::TextButton countInButton  { "Cnt" };
    juce::ComboBox   lenCombo;

    juce::Label      looperMidiBadge;
    juce::ComboBox   looperMidiChannelCombo;
    juce::Label      looperMidiMapLabel;
    juce::TextButton midiMapButton { "MIDI Map" };
    juce::Label      knobHubModeLabel;

    juce::TextButton metronomeButton { "Metro" };
    juce::Slider     metronomeVolumeSlider;
    juce::Label      metronomeVolumeValue;
    juce::TextButton tapTempoButton { "Tap" };
    juce::TextButton bpmMinusButton { "-" };
    juce::TextButton bpmPlusButton  { "+" };
    juce::TextButton monitorButton { "Monitor" };
    juce::ComboBox   monitorOutCombo;
    juce::Label      monitorVolumeLabel;
    juce::Slider     monitorVolumeSlider;
    juce::Label      monitorVolumeValue;

    juce::Label statusLabel;
    juce::Label sourceLabel;
    juce::ComboBox sourceCombo;
    juce::Label inputLabel;
    juce::Label bpmLabel;
    juce::Label lengthLabel;
    juce::Label volumeLabel;
    juce::Slider volumeSlider;
    juce::Label volumeValue;
    juce::Label feedbackLabel;
    juce::Slider feedbackSlider;
    juce::Label feedbackValue;
    juce::Label hintLabel;
    juce::Label libraryLabel;
    InputDbMeter inputMeter;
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
    double           progressValue = 0.0;
    juce::ProgressBar progressBar { progressValue };
    bool             maxView = false;
    bool             knobHubLooperMode = false;
    int              selectedTrack = 0;
    int              activeTrack = 0;
    std::array<LooperTrackUi, kNumTracks> trackUi {};

    std::array<juce::TextButton, kNumTracks> trackRecButtons;
    std::array<juce::TextButton, kNumTracks> trackOvrButtons;
    std::array<juce::TextButton, kNumTracks> trackPlayButtons;
    std::array<juce::TextButton, kNumTracks> trackStopButtons;
    std::array<juce::TextButton, kNumTracks> trackRevButtons;
    std::array<juce::TextButton, kNumTracks> trackDoubleButtons;
    std::array<juce::TextButton, kNumTracks> trackHalfButtons;
    std::array<juce::Label, kNumTracks> trackVolumeLabels;
    std::array<juce::Label, kNumTracks> trackFeedbackLabels;
    std::array<juce::Slider, kNumTracks> trackVolSliders;
    std::array<juce::Slider, kNumTracks> trackFeedbackSliders;
    std::array<juce::Label, kNumTracks> trackInfoLabels;
    std::array<juce::Label, kNumTracks> trackSrcLabels;
    std::array<HoldButton, kNumTracks> trackClrButtons;
    HoldButton clearAllButton;

    juce::Label contextLabel;
    juce::Label helpLabel;
    juce::String currentSourceTag = "Input + Sampler";
    juce::String currentResolvedInput = "--";

    LoopTrackWaveform waveform;
    juce::Label waveformLabel;
    std::array<std::vector<WaveformPeakBin>, kNumTracks> trackPeaks;
    std::array<double, kNumTracks> trackDurations { 0.0, 0.0, 0.0, 0.0 };
};
