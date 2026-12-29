#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

//==============================================================================
// GlobalLoopColumn — 5 persistent loop-pad slots that survive bank switching.
//
// Callbacks:
//   onPadSelected(slotIdx)        — single click: edit in SampleCard
//   onPadTogglePlayback(slotIdx)  — double click: start / stop loop
//
// Slot states:
//   Empty           — no sample  (#2A2A2A)
//   Loaded          — sample in RAM, stopped  (#4A4A4A)
//   Playing         — looping continuously  (#006622)
//   SelectedIdle    — selected in SampleCard, stopped  (#441166)
//   SelectedPlaying — selected + playing  (#006622, purple border)
//==============================================================================

class GlobalLoopColumn : public juce::Component
{
public:
    static constexpr int kNumSlots = 5;

    enum class SlotState { Empty, Loaded, Playing, SelectedIdle, SelectedPlaying };

    std::function<void(int)> onPadSelected;
    std::function<void(int)> onPadTogglePlayback;

    //==========================================================================
    GlobalLoopColumn()
    {
        for (int i = 0; i < kNumSlots; ++i)
        {
            slotStates[i]  = SlotState::Empty;
            flashActive[i] = false;
        }
    }

    //==========================================================================
    void setSlotName (int idx, const juce::String& name)
    {
        if (idx < 0 || idx >= kNumSlots) return;
        slotNames[idx] = name;
        repaint();
    }

    void setSlotState (int idx, SlotState s)
    {
        if (idx < 0 || idx >= kNumSlots) return;
        slotStates[idx] = s;
        repaint();
    }

    SlotState getSlotState (int idx) const
    {
        if (idx < 0 || idx >= kNumSlots) return SlotState::Empty;
        return slotStates[idx];
    }

    // Mark a slot as playing/stopped while honouring the selected state.
    void setSlotPlaying (int idx, bool playing)
    {
        if (idx < 0 || idx >= kNumSlots) return;
        const bool sel = (idx == selectedSlot);
        if (playing)
            slotStates[idx] = sel ? SlotState::SelectedPlaying : SlotState::Playing;
        else
            slotStates[idx] = sel ? SlotState::SelectedIdle
                                  : (slotNames[idx].isNotEmpty() ? SlotState::Loaded
                                                                  : SlotState::Empty);
        repaint();
    }

    bool isSlotPlaying (int idx) const
    {
        if (idx < 0 || idx >= kNumSlots) return false;
        return slotStates[idx] == SlotState::Playing
            || slotStates[idx] == SlotState::SelectedPlaying;
    }

    // Highlight the selected slot; deselect any previously selected one.
    void selectSlot (int idx)
    {
        // Restore previous selection to its non-selected state
        if (selectedSlot >= 0 && selectedSlot < kNumSlots)
        {
            auto& s = slotStates[selectedSlot];
            if (s == SlotState::SelectedIdle)
                s = slotNames[selectedSlot].isNotEmpty() ? SlotState::Loaded : SlotState::Empty;
            else if (s == SlotState::SelectedPlaying)
                s = SlotState::Playing;
        }

        selectedSlot = idx;

        if (idx >= 0 && idx < kNumSlots)
        {
            auto& s = slotStates[idx];
            if (s == SlotState::Playing)
                s = SlotState::SelectedPlaying;
            else
                s = SlotState::SelectedIdle;
        }
        repaint();
    }

    void clearSelection()
    {
        selectSlot (-1);
    }

    int getSelectedSlot() const { return selectedSlot; }

    // Briefly flash white to show MIDI trigger.
    void triggerFlash (int idx)
    {
        if (idx < 0 || idx >= kNumSlots) return;
        flashActive[idx] = true;
        repaint();
        juce::Component::SafePointer<GlobalLoopColumn> sp (this);
        juce::Timer::callAfterDelay (120, [sp, idx]()
        {
            if (sp != nullptr) { sp->flashActive[idx] = false; sp->repaint(); }
        });
    }

    //==========================================================================
    void resized() override
    {
        auto area    = getLocalBounds().reduced (2, 2);
        const int H  = area.getHeight();
        const int step = H / kNumSlots;
        const int slotH = step - 2;

        for (int i = 0; i < kNumSlots; ++i)
        {
            int y = area.getY() + i * step;
            slotBounds[i] = { area.getX(), y, area.getWidth(), juce::jmax (24, slotH) };
        }
    }

    void paint (juce::Graphics& g) override
    {
        // Column background
        g.setColour (juce::Colour (0xFF001C1C));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 4.0f);

        for (int i = 0; i < kNumSlots; ++i)
        {
            const auto r = slotBounds[i];
            if (r.isEmpty()) continue;

            // Fill — exclusive idle / selected / hit pad states.
            const bool selected = (i == selectedSlot)
                                  || slotStates[i] == SlotState::SelectedIdle
                                  || slotStates[i] == SlotState::SelectedPlaying;
            const bool playing = slotStates[i] == SlotState::Playing
                                 || slotStates[i] == SlotState::SelectedPlaying;
            juce::Colour bg;
            if (flashActive[i])
                bg = Theme::padHitFill();
            else if (playing)
                bg = Theme::padHitFill();
            else if (selected)
                bg = Theme::padSelectedFill();
            else
                bg = slotStates[i] == SlotState::Loaded ? Theme::darkGreen()
                                                         : Theme::richBlack();

            if (playing)
            {
                juce::Path glow;
                glow.addRoundedRectangle (r.toFloat().reduced (0.5f), 3.0f);
                g.setColour (Theme::padHitFill().withAlpha (0.35f));
                g.strokePath (glow, juce::PathStrokeType (6.0f));
            }

            g.setColour (bg);
            g.fillRoundedRectangle (r.toFloat(), 3.0f);

            g.setColour (playing ? Theme::padHitBorder()
                                 : selected ? Theme::padSelectedBorder()
                                            : Theme::padIdleBorder());
            g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 3.0f,
                                    playing ? 2.5f : selected ? 2.0f : 1.0f);

            const juce::Colour textCol = selected && ! playing ? Theme::padSelectedText()
                                                               : Theme::antiFlashWhite();

            if (!flashActive[i])
            {
                // Slot label "G1"…"G5"
                g.setColour (textCol.withAlpha (selected || playing ? 1.0f : 0.75f));
                g.setFont (juce::Font (8.5f, juce::Font::bold));
                g.drawText ("G" + juce::String (i + 1),
                            r.reduced (3, 2).removeFromTop (11),
                            juce::Justification::centredLeft);

                // Sample name — truncated to fit
                if (slotNames[i].isNotEmpty())
                {
                    g.setColour (textCol.withAlpha (selected || playing ? 1.0f : 0.70f));
                    g.setFont (juce::Font (7.5f));
                    auto nameR = r.reduced (3, 2);
                    nameR.removeFromTop (12);
                    g.drawText (slotNames[i], nameR, juce::Justification::topLeft, true);
                }

                // Green dot = looping
                if (playing)
                {
                    g.setColour (Theme::padHitText());
                    g.fillEllipse ((float)(r.getRight() - 8),
                                   (float)(r.getY()    + 3), 5.0f, 5.0f);
                }
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < kNumSlots; ++i)
        {
            if (!slotBounds[i].contains (e.getPosition())) continue;

            if (e.getNumberOfClicks() >= 2)
            {
                if (onPadTogglePlayback) onPadTogglePlayback (i);
            }
            else
            {
                if (onPadSelected) onPadSelected (i);
            }
            return;
        }
    }

    bool hitTest (int x, int y) override
    {
        for (auto& r : slotBounds)
            if (r.contains (x, y)) return true;
        return false;
    }

private:
    SlotState    slotStates[kNumSlots];
    juce::String slotNames [kNumSlots];
    juce::Rectangle<int> slotBounds[kNumSlots];
    bool         flashActive[kNumSlots];
    int          selectedSlot = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GlobalLoopColumn)
};

//==============================================================================
// SlotLauncher — 16 session-global sequence slots in a 4x4 grid, with a
// Perform/Edit toggle, a Stop button, and an immediate/next-bar trigger toggle.
//
//   Edit    — tap a slot to select it (the Seq tab edits it)
//   Perform — tap a slot to trigger it (switch the groove + tempo live)
//==============================================================================
class SlotLauncher : public juce::Component
{
public:
    static constexpr int kNumSlots = 16;

    enum class SlotState { Empty, Filled, Active, Playing };
    enum class LauncherMode { Edit, Perform, Song };

    std::function<void(int)> onSlotSelected;    // edit mode: tap to edit
    std::function<void(int)> onSlotTriggered;   // perform mode: tap to play
    std::function<void(int)> onSongSlotTapped;  // song mode: tap to add/remove from the song
    std::function<void()>    onStopRequested;
    std::function<void(LauncherMode)> onModeChanged;
    std::function<void(bool)> onNextBarTriggerChanged;  // true = next bar
    std::function<void(bool)> onLayeredChanged;         // true = layer, false = single
    std::function<void()>    onDuplicateRequested;      // copy the active slot to the next empty one

    SlotLauncher()
    {
        for (int i = 0; i < kNumSlots; ++i) { states[i] = SlotState::Empty; names[i] = {}; songOrder[i] = 0; }

        performToggle.setButtonText ("Edit");
        performToggle.setTooltip ("Edit = tap selects; Perform = tap triggers; Song = build a song");
        performToggle.onClick = [this]
        {
            // Cycle Edit -> Perform -> Song -> Edit.
            if      (mode == LauncherMode::Edit)    setMode (LauncherMode::Perform);
            else if (mode == LauncherMode::Perform) setMode (LauncherMode::Song);
            else                                    setMode (LauncherMode::Edit);
            if (onModeChanged) onModeChanged (mode);
        };

        stopButton.setButtonText ("Stop");
        stopButton.setTooltip ("Stop (in Song mode: play/stop the song)");
        stopButton.onClick = [this] { if (onStopRequested) onStopRequested(); };

        timingToggle.setClickingTogglesState (true);
        timingToggle.setButtonText ("Now");
        timingToggle.setTooltip ("Trigger timing: Now = immediate, Next = next bar");
        timingToggle.onClick = [this]
        {
            nextBarTrigger = timingToggle.getToggleState();
            timingToggle.setButtonText (nextBarTrigger ? "Next" : "Now");
            if (onNextBarTriggerChanged) onNextBarTriggerChanged (nextBarTrigger);
        };

        layeredToggle.setClickingTogglesState (true);
        layeredToggle.setButtonText ("Sin");
        layeredToggle.setTooltip ("Sin = triggering switches the groove; Lay = add slots on top");
        layeredToggle.onClick = [this]
        {
            layeredMode = layeredToggle.getToggleState();
            layeredToggle.setButtonText (layeredMode ? "Lay" : "Sin");
            if (onLayeredChanged) onLayeredChanged (layeredMode);
        };

        dupButton.setButtonText ("Dup");
        dupButton.setTooltip ("Duplicate the active slot into the next empty slot");
        dupButton.onClick = [this] { if (onDuplicateRequested) onDuplicateRequested(); };

        addAndMakeVisible (performToggle);
        addAndMakeVisible (stopButton);
        addAndMakeVisible (timingToggle);
        addAndMakeVisible (layeredToggle);
        addAndMakeVisible (dupButton);
    }

    void setMode (LauncherMode m)
    {
        mode = m;
        performToggle.setButtonText (mode == LauncherMode::Edit    ? "Edit"
                                   : mode == LauncherMode::Perform ? "Perform"
                                                                   : "Song");
        updateStopButtonText();
        repaint();
    }

    LauncherMode getMode() const { return mode; }

    // In Song mode the Stop button doubles as Play/Stop; keep its label honest.
    void setSongPlaying (bool playing)
    {
        songPlaying = playing;
        updateStopButtonText();
    }

    void updateStopButtonText()
    {
        if (mode == LauncherMode::Song)
            stopButton.setButtonText (songPlaying ? "Stop" : "Play");
        else
            stopButton.setButtonText ("Stop");
    }

    void setSongOrder (const std::vector<int>& slots)
    {
        for (auto& o : songOrder) o = 0;
        for (int i = 0; i < (int) slots.size(); ++i)
            if (slots[(size_t) i] >= 0 && slots[(size_t) i] < kNumSlots)
                songOrder[(size_t) slots[(size_t) i]] = i + 1;
        repaint();
    }

    void setNextBarTrigger (bool nextBar)
    {
        nextBarTrigger = nextBar;
        timingToggle.setToggleState (nextBar, juce::dontSendNotification);
        timingToggle.setButtonText (nextBar ? "Next" : "Now");
    }

    void setSlotName (int idx, const juce::String& n)
    {
        if (idx < 0 || idx >= kNumSlots) return;
        names[idx] = n;
        repaint();
    }

    void setSlotState (int idx, SlotState s)
    {
        if (idx < 0 || idx >= kNumSlots) return;
        states[idx] = s;
        repaint();
    }

    void setActiveSlot (int idx)   { setSlotState (idx, SlotState::Active); repaint(); }
    void setPlayingSlot (int idx)  { setSlotState (idx, SlotState::Playing); repaint(); }

    //==========================================================================
    void resized() override
    {
        auto area = getLocalBounds().reduced (2, 2);

        auto ctrlRow = area.removeFromTop (24);
        performToggle.setBounds (ctrlRow.removeFromLeft (56).reduced (1));
        stopButton.setBounds  (ctrlRow.removeFromLeft (36).reduced (1));
        timingToggle.setBounds (ctrlRow.removeFromLeft (38).reduced (1));
        layeredToggle.setBounds (ctrlRow.removeFromLeft (36).reduced (1));
        dupButton.setBounds     (ctrlRow.removeFromLeft (32).reduced (1));

        area.removeFromTop (2);

        const int cols = 4, rows = 4;
        const int cellW = area.getWidth()  / cols;
        const int cellH = area.getHeight() / rows;

        for (int i = 0; i < kNumSlots; ++i)
        {
            const int r = i / cols;
            const int c = i % cols;
            slotBounds[i] = juce::Rectangle<int> (area.getX() + c * cellW,
                                                  area.getY() + r * cellH,
                                                  cellW - 2, cellH - 2);
        }
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (juce::Colour (0xFF001C1C));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 4.0f);

        for (int i = 0; i < kNumSlots; ++i)
        {
            const auto r = slotBounds[i];
            if (r.isEmpty()) continue;

            const bool selected = (states[i] == SlotState::Active);
            const bool playing  = (states[i] == SlotState::Playing);
            juce::Colour bg = playing  ? Theme::padHitFill()
                            : selected ? Theme::padSelectedFill()
                            : states[i] == SlotState::Filled ? Theme::darkGreen()
                                                              : Theme::richBlack();
            if (playing)
            {
                juce::Path glow;
                glow.addRoundedRectangle (r.toFloat().reduced (0.5f), 3.0f);
                g.setColour (Theme::padHitFill().withAlpha (0.35f));
                g.strokePath (glow, juce::PathStrokeType (6.0f));
            }
            g.setColour (bg);
            g.fillRoundedRectangle (r.toFloat(), 3.0f);

            g.setColour (playing ? Theme::padHitBorder()
                                 : selected ? Theme::padSelectedBorder()
                                            : Theme::padIdleBorder());
            g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 3.0f,
                                    playing ? 2.5f : selected ? 2.0f : 1.0f);

            g.setColour (selected && ! playing ? Theme::padSelectedText()
                                               : Theme::antiFlashWhite());
            g.setFont (juce::Font (9.0f, juce::Font::bold));
            g.drawText (juce::String (i + 1),
                        r.reduced (3, 2).removeFromTop (12),
                        juce::Justification::centredLeft);

            // Song mode: show the slot's position in the song order.
            if (mode == LauncherMode::Song && songOrder[i] > 0)
            {
                g.setColour (selected && ! playing ? Theme::padSelectedText()
                                                   : Theme::bangladGreen());
                g.setFont (juce::Font (10.0f, juce::Font::bold));
                g.drawText (juce::String (songOrder[i]),
                            r.reduced (3, 2).removeFromBottom (14),
                            juce::Justification::centredRight);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < kNumSlots; ++i)
        {
            if (! slotBounds[i].contains (e.getPosition())) continue;

            if      (mode == LauncherMode::Perform) { if (onSlotTriggered)  onSlotTriggered (i); }
            else if (mode == LauncherMode::Song)    { if (onSongSlotTapped) onSongSlotTapped (i); }
            else                                    { if (onSlotSelected)   onSlotSelected (i); }
            return;
        }
    }

    bool hitTest (int x, int y) override
    {
        for (auto& r : slotBounds)
            if (r.contains (x, y)) return true;
        return true;   // also the toggle/stop row
    }

private:
    LauncherMode            mode           = LauncherMode::Edit;
    bool                    nextBarTrigger = false;
    bool                    layeredMode    = false;
    bool                    songPlaying    = false;
    SlotState               states[kNumSlots];
    juce::String            names[kNumSlots];
    int                     songOrder[kNumSlots];   // 1-based position in the song, 0 = not in it
    juce::Rectangle<int>    slotBounds[kNumSlots];
    juce::TextButton        performToggle { "Edit" };
    juce::TextButton        stopButton    { "Stop" };
    juce::TextButton        timingToggle  { "Now" };
    juce::TextButton        layeredToggle { "Sin" };
    juce::TextButton        dupButton     { "Dup" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SlotLauncher)
};
