#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "Sequencer.h"
#include "Theme.h"

//==============================================================================
// Seq tab — step-sequencer shell.
//
// Phase 1 is deliberately silent: it edits and persists the pattern only.  The
// playback engine lands in Phase 2.
//
// Layout:
//   [ toolbar: transport | snap | bars | bpm | mode | lock ]
//   [ fixed row header (150) ][ ruler                        ]
//   [ fixed row header        ][ scrolling 16-row step grid   ]
//==============================================================================
// Thicker horizontal slider used by the sequencer's two level controls, so the
// track and thumb are easy to grab on the touch panel.
struct SeqThickSliderLAF : public JaibaLookAndFeel
{
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h,
                           float sliderPos, float, float,
                           juce::Slider::SliderStyle style, juce::Slider& slider) override
    {
        if (style != juce::Slider::LinearHorizontal)
        {
            juce::LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, sliderPos, 0.0f, 1.0f, style, slider);
            return;
        }

        const float trackH = 12.0f;
        const float cy     = (float) y + (float) h * 0.5f;
        auto track = juce::Rectangle<float> ((float) x + 6.0f, cy - trackH * 0.5f,
                                             (float) w - 12.0f, trackH);

        g.setColour (slider.findColour (juce::Slider::backgroundColourId));
        g.fillRoundedRectangle (track, trackH * 0.5f);

        auto filled = track.withRight (juce::jlimit (track.getX(), track.getRight(), sliderPos));
        g.setColour (slider.findColour (juce::Slider::trackColourId));
        g.fillRoundedRectangle (filled, trackH * 0.5f);

        const float thumbR = juce::jmin (13.0f, (float) h * 0.45f);
        g.setColour (slider.findColour (juce::Slider::thumbColourId));
        g.fillEllipse (sliderPos - thumbR, cy - thumbR, thumbR * 2.0f, thumbR * 2.0f);
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.drawEllipse (sliderPos - thumbR, cy - thumbR, thumbR * 2.0f, thumbR * 2.0f, 1.0f);
    }
};

// The panel is touch-first, so keyboard focus is never useful -- and JUCE paints a
// "blue line rectangle" focus outline around whatever control has focus.  This LAF
// suppresses that outline entirely.
struct SeqNoFocusLAF : public JaibaLookAndFeel
{
    std::unique_ptr<juce::FocusOutline> createFocusOutlineForComponent (juce::Component&) override
    {
        return nullptr;
    }
};

class SeqControlPanel : public juce::Component,
                        private juce::Timer
{
public:
    static constexpr int kRowHDefault = 15;   // used until the first layout pass
    // Rows have no upper bound: they grow to fill a maximised window.  The floor
    // only matters when the window is too short for 16 tracks, which then scrolls.
    static constexpr int kMinRowH     = 13;
    static constexpr int kTouchRowH   = 26;   // minimum touch-friendly track height
    static constexpr int kRulerH   = 16;
    static constexpr int kHeaderW  = 224;
    static constexpr int kStepW    = 26;
    static constexpr int kToolbarH = 40;   // per row; there are two (touch sized, +20%)

    // Grid zoom: a view scale that widens/narrows each step in pixels.  Zooming in
    // gives finer mouse precision for attack/release edits; the snap combo decides
    // how fine the grid subdivisions are.  Zoom is a view preference, not pattern data.
    static constexpr float kMinZoom = 0.5f;
    static constexpr float kMaxZoom = 8.0f;
    float gridZoom = 1.0f;

    /** Current step width in pixels (= kStepW × zoom). */
    int stepW() const { return juce::jmax (4, juce::roundToInt ((float) kStepW * gridZoom)); }
    void setZoom (float z);

    // Row-header column split (within kHeaderW).
    static constexpr int kNumW   = 22;
    static constexpr int kVolW   = 36;
    static constexpr int kPanW   = 34;
    static constexpr int kSoloW  = 26;
    static constexpr int kMuteW  = 26;
    static constexpr int kMenuW  = 26;   // "O" options per-row menu (touch-friendly)

    //==========================================================================
    // Fired whenever the pattern is edited (MainComponent marks the kit dirty).
    std::function<void()> onEdited;

    // Metronome — mirrors the Rec tab's controls.  BPM is supplied by the owner
    // (the bank/global tempo), so this panel never invents one.
    std::function<void (bool)>  onMetronomeToggled;
    std::function<void (float)> onMetronomeVolumeChanged;
    std::function<void (double)> onTempoChanged;   // tap tempo
    std::function<void (float)>  onSwingChanged;   // shuffle amount (0.5 .. 0.75)
    std::function<void (int)>    onCountInChanged; // count-in bars (0/1/2/4)

    // Tempo source ("song") for the current bank — D4/D9.
    struct TempoInfo
    {
        juce::StringArray names;      // one per tempo source, in index order
        int  currentGroup = 0;        // -1 = Kit, else a tempoSources index
        bool locked       = false;    // true while a take is armed
    };
    std::function<void (int)> onTempoSourceChosen;   // -1 = Kit, >= 0 = source index
    std::function<void ()>    onNewSongRequested;
    std::function<void ()>    onRenameSongRequested;
    std::function<void ()>    onDeleteSongRequested;

    // Transport — the pool lives in MainComponent; the panel just drives it.
    std::function<void ()>     onPlayRequested;
    std::function<void ()>     onStopRequested;
    std::function<double ()>   getPlayheadTicks;   // ticks, for the playhead column
    std::function<double ()>   getPlayheadSongTicks;   // song ticks, for the block view

    // Session transport/mix options.
    std::function<void (bool)>  onSyncClickToggled;   // lock the click to the sequencer
    std::function<void (float)> onSeqVolumeChanged;   // master level for the pool
    std::function<void (int, int)> onTimeSigChanged;  // accent grouping (num, den)
    std::function<void (int, SeqTrackAction)> onTrackAction;   // from a row's menu
    std::function<void (int)> onAuditionTrack;                 // preview start
    std::function<void (int)> onAuditionEndTrack;              // preview stop
    std::function<void ()>      onEraseRequested;     // steps only
    std::function<void ()>      onClearRequested;     // steps + settings
    std::function<void ()>      onFromPadsRequested;  // clear tracks + recapture from pads
    std::function<void ()>      onUndoRequested;      // restore the last pattern snapshot

    SeqControlPanel();
    ~SeqControlPanel() override = default;

    /** Pattern to view/edit. May be null (nothing shown). */
    void setPattern (SeqPattern* p);
    /** The 16 live pads, used only as a dim fallback label before a track is captured. */
    void setPadSettings (const PadSettings* p);
    /** Re-read the pattern after an external change (bank switch / kit load). */
    void refresh();

    /** Reflect the global metronome state (kept in sync with the Rec tab). */
    void setMetronomeState (bool on, float volume);
    /** Volume only — leaves the Metro toggle as it is. */
    void setMetronomeVolume (float volume);
    /** Tempo display — the live tempo, shared with the Rec tab. */
    void setMetronomeBpm (double bpm);
    /** Shuffle/swing amount from the pattern. */
    void setSwing (float swing);
    /** Count-in bars from the pattern. */
    void setCountIn (int bars);
    /** Blink the count-in button while the metronome is counting in, showing the
        remaining beats as a countdown (4,3,2,1). */
    void setCountInActive (bool active, int totalBeats = 0, double beatMs = 0.0);
    /** Which tempo source this bank follows, and the names to offer. */
    void setTempoInfo (const TempoInfo& info);
    /** Transport state from the pool: enables/disables Play/Stop and the playhead. */
    void setTransportState (bool nowPlaying);
    /** Session options: click sync + the sequencer's master level. */
    void setSeqOptions (bool syncClick, float seqVolume);
    /** Re-read mode + lock from the pattern and apply them to the controls. */
    void refreshMode();
    /** Row-header context menu: detach/re-link, update, load, clear. */
    void showTrackMenu (int row, int screenX, int screenY);
    /** Repaint just the grid, for live capture writing hits as you play. */
    void repaintGrid()
    {
        gridCanvas.repaint();
        blockCanvas.repaint();
        headerCanvas.repaint();
        ruler.repaint();
    }
    /** Metronome accent grouping. */
    void setTimeSig (int numerator, int denominator);

    void resized() override;
    void paint (juce::Graphics& g) override;

private:
    //==========================================================================
    // A Viewport exposes its scroll offset so the ruler and row header can stay
    // pinned while the grid scrolls.
    class SeqViewport : public juce::Viewport
    {
    public:
        std::function<void (int scrollX, int scrollY)> onScrolled;

        void visibleAreaChanged (const juce::Rectangle<int>& newVisibleArea) override
        {
            if (onScrolled)
                onScrolled (newVisibleArea.getX(), newVisibleArea.getY());
        }
    };

    //==========================================================================
    // The scrolling grid of steps.
    class GridCanvas : public juce::Component,
                       public juce::SettableTooltipClient,
                       private juce::Timer
    {
    public:
        SeqPattern* pattern = nullptr;
        int rowH = kRowHDefault;      // set by SeqControlPanel::resized()
        bool editable = true;         // Arrange mode and unlocked
        float zoom = 1.0f;            // mirrors SeqControlPanel::gridZoom
        std::function<void()> onEdited;
        std::function<void (int)> onAudition;      // press: start previewing
        std::function<void (int)> onAuditionEnd;   // release: stop

        /** Step width in pixels (= kStepW × zoom). */
        int stepW() const { return juce::jmax (4, juce::roundToInt ((float) kStepW * zoom)); }

        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& e) override;
        void mouseDrag (const juce::MouseEvent& e) override;
        void mouseUp (const juce::MouseEvent& e) override;
        void mouseDoubleClick (const juce::MouseEvent& e) override;

        /** Step column under an x position, or -1. */
        int stepAt (int x) const;
        /** Row under a y position, or -1. */
        int rowAt (int y) const;

        /** Playhead in ticks (-1 = hidden).  Repaints only the affected columns. */
        void setPlayheadTicks (double ticks);

        /** Columns to draw: the loop, plus any dimmed columns holding hits that
            were kept when the signature shortened the bar. */
        int visibleSteps() const
        {
            if (pattern == nullptr) return 0;

            return juce::jmax (pattern->totalSteps(),
                               juce::jmin (pattern->displaySteps(),
                                           pattern->totalSteps() + kMaxGhostSteps));
        }

    private:
        int playheadColumn = -1;

        int auditionRow = -1;   // track currently previewing (mouse held)

        // Drag state.  Vertical drag edits velocity; horizontal drag moves one of
        // the note's two edges — the left half moves the attack (note-on), the
        // right half moves the release (note-off).  The hit is tracked by index so
        // it stays stable even while its tick moves.
        int    pressRow      = -1;
        int    pressHitIndex = -1;
        int    pressTick     = -1;    // note-on tick at press
        int    pressEndTick  = 0;     // note-off tick at press
        float  pressVel      = SequencerVelocity::kDefault;
        int    pressX        = 0;
        int    pressY        = 0;
        bool   velDragging   = false;
        bool   edgeDragging  = false;  // horizontal drag active
        bool   dragStartEdge = false;  // true = attack (left half), false = release (right half)

        // Legacy deferred-erase state (unused since the gesture rules changed:
        // a single tap keeps the hit, a double-tap deletes it, a drag edits
        // velocity).  Kept only so timerCallback stays harmless.
        int pendingRemoveRow  = -1;
        int pendingRemoveTick = -1;

        // Double-tap-to-delete tracking (works for touch, which does not always
        // produce JUCE's mouseDoubleClick event).
        int          lastTapRow  = -1;
        int          lastTapTick = -1;
        juce::int64  lastTapMs   = 0;

        void timerCallback() override;
        std::vector<SeqHit>::iterator findHit (int row, int tick);
        std::vector<SeqHit>::iterator hitAt   (int row, int tick);   // tick inside the note's bar
    };

    //==========================================================================
    // Block (arrangement) view: the song timeline, one row per track, where each
    // track holds a list of blocks.  Click empty space to add a block; drag the
    // left half to move it, the right half to change its loop count.  Right-click
    // a block for duplicate / edit-section / delete.  Zoom scales the bars; Snap
    // (Free = off) quantises.
    class BlockCanvas : public juce::Component,
                        public juce::SettableTooltipClient
    {
    public:
        SeqPattern* pattern = nullptr;
        int rowH = kRowHDefault;
        bool editable = true;
        float zoom = 1.0f;
        std::function<void()> onEdited;
        std::function<void (int)> onAudition;
        std::function<void (int)> onAuditionEnd;
        std::function<void (int, int)> onEditBlock;   // row, block index

        int barW() const { return juce::jmax (24, juce::roundToInt (96.0f * zoom)); }
        int ticksPerBar() const { return pattern != nullptr ? juce::jmax (1, pattern->ticksPerBar()) : 3840; }
        int songBars() const
        {
            return pattern != nullptr ? juce::jmax (1, pattern->songLengthTicks() / ticksPerBar()) : 1;
        }
        int songWidth() const { return songBars() * barW(); }

        int rowAt (int y) const
        {
            if (y < 0) return -1;
            const int r = y / juce::jmax (1, rowH);
            return (r >= 0 && r < SeqPattern::kTracks) ? r : -1;
        }

        void setPlayheadBars (double bars)
        {
            const double c = juce::jmax (-1.0, bars);
            if (std::abs (c - playheadBars) < 0.01) return;
            playheadBars = c;
            repaint();
        }

        int blockAt (int row, int x) const
        {
            if (pattern == nullptr || row < 0) return -1;
            const auto& blocks = pattern->tracks[(size_t) row].blocks;
            const int tpb = ticksPerBar();
            const int bw  = barW();
            const int totalTks = pattern->totalTicks();

            for (int i = (int) blocks.size() - 1; i >= 0; --i)   // topmost first
            {
                const auto& b = blocks[(size_t) i];
                const int lengthTks = b.lengthTick > 0 ? b.lengthTick : totalTks;
                const float left  = (float) ((double) b.posTick * (double) bw / (double) tpb);
                const float right = (float) ((double) (b.posTick + lengthTks * b.loopCount)
                                             * (double) bw / (double) tpb);
                if ((float) x >= left && (float) x <= right) return i;
            }
            return -1;
        }

        void paint (juce::Graphics& g) override
        {
            if (pattern == nullptr) return;

            const int bw     = barW();
            const int tpb    = ticksPerBar();
            const int width  = songWidth();
            const int height = SeqPattern::kTracks * rowH;
            const int totalTks = pattern->totalTicks();

            g.fillAll (juce::Colour (0xFF021A1A));

            for (int r = 0; r < SeqPattern::kTracks; ++r)
            {
                const int y = r * rowH;
                g.setColour ((r % 2) ? juce::Colour (0xFF001C1C) : juce::Colour (0xFF021A1A));
                g.fillRect (0, y, width, rowH);

                const auto& tr = pattern->tracks[(size_t) r];
                auto col = juce::Colour (0xFF00E676);
                if (tr.mute) col = col.withSaturation (0.15f);

                for (const auto& b : tr.blocks)
                {
                    const int    lengthTks  = b.lengthTick > 0 ? b.lengthTick : totalTks;
                    const double posBar     = (double) b.posTick / (double) tpb;
                    const double lengthBars = (double) lengthTks / (double) tpb;
                    const double spanBars   = lengthBars * (double) b.loopCount;

                    const float left  = (float) (posBar * (double) bw);
                    const float right = (float) ((posBar + spanBars) * (double) bw);
                    if (right < 0.0f || left > (float) width) continue;

                    const float drawLeft  = juce::jmax (0.0f, left);
                    const float drawRight = juce::jmin ((float) width, right);

                    g.setColour (col.withAlpha (0.26f));
                    g.fillRoundedRectangle (juce::Rectangle<float> (drawLeft + 1.0f, (float) (y + 3),
                                                                    drawRight - drawLeft - 2.0f, (float) (rowH - 6)), 3.0f);
                    g.setColour (col.withAlpha (0.9f));
                    g.drawRoundedRectangle (juce::Rectangle<float> (drawLeft + 1.0f, (float) (y + 3),
                                                                    drawRight - drawLeft - 2.0f, (float) (rowH - 6)), 3.0f, 1.5f);

                    // Loop boundaries inside the block.
                    if (b.loopCount > 1 && lengthBars > 0.0)
                    {
                        g.setColour (col.withAlpha (0.55f));
                        for (int L = 1; L < b.loopCount; ++L)
                        {
                            const float lx = (float) ((posBar + lengthBars * (double) L) * (double) bw);
                            if (lx > drawLeft && lx < drawRight)
                                g.drawVerticalLine ((int) lx, y + 3, y + rowH - 3);
                        }
                    }

                    // Loop count label.
                    if (drawRight - drawLeft > 44.0f)
                    {
                        g.setColour (juce::Colour (0xFF001C1C));
                        g.setFont (juce::Font (juce::FontOptions (9.0f, juce::Font::bold)));
                        g.drawText ("x" + juce::String (b.loopCount),
                                    juce::Rectangle<int> ((int) drawLeft + 4, y + 2, 40, rowH - 4),
                                    juce::Justification::centredLeft, false);
                    }
                }
            }

            // Vertical subdivision grid: bar (bright), beat (medium), and the snap
            // resolution's subdivisions (dim).  This is what shows where a block
            // will land when snapping is on.
            const int subTicks  = juce::jmax (1, pattern->ticksPerStep());
            const int beatTicks = juce::jmax (1, tpb / juce::jmax (1, pattern->sigNum));
            const int songTks   = pattern->songLengthTicks();

            for (int tick = 0; tick <= songTks; tick += subTicks)
            {
                const int x = (int) std::llround ((double) tick * (double) bw / (double) tpb);
                if (x < 0 || x > width) continue;

                if (tick % tpb == 0)           g.setColour (juce::Colour (0x6600E676));   // bar
                else if (tick % beatTicks == 0) g.setColour (juce::Colour (0x4000E676));  // beat
                else                           g.setColour (juce::Colour (0x2600E676));   // subdivision

                g.drawVerticalLine (x, 0.0f, (float) height);
            }

            // Horizontal separators.
            g.setColour (juce::Colour (0x4000E676));
            for (int r = 1; r < SeqPattern::kTracks; ++r)
                g.drawHorizontalLine (r * rowH, 0.0f, (float) width);

            // Playhead at the song position.
            if (playheadBars >= 0.0)
            {
                const int x = (int) (playheadBars * (double) bw);
                g.setColour (juce::Colour (0x3300E676));
                g.fillRect (x, 0, 2, height);
                g.setColour (juce::Colour (0xCC00E676));
                g.drawVerticalLine (x, 0.0f, (float) height);
            }
        }

        void mouseDown (const juce::MouseEvent& e) override
        {
            if (pattern == nullptr) return;
            const int row = rowAt (e.y);
            if (row < 0) return;

            // Preview the track, like the step view does.
            if (! pattern->locked && onAudition)
            {
                auditionRow = row;
                onAudition (row);
            }

            if (! editable) return;

            const int idx = blockAt (row, e.x);

            if (e.mods.isPopupMenu())
            {
                if (idx >= 0) showBlockMenu (row, idx, e);
                return;
            }

            const int tpb = ticksPerBar();
            const int bw  = barW();
            const int totalTks = pattern->totalTicks();

            if (idx >= 0)
            {
                const auto& b = pattern->tracks[(size_t) row].blocks[(size_t) idx];
                const int lengthTks = b.lengthTick > 0 ? b.lengthTick : totalTks;
                const float left  = (float) ((double) b.posTick * (double) bw / (double) tpb);
                const float right = (float) ((double) (b.posTick + lengthTks * b.loopCount)
                                             * (double) bw / (double) tpb);

                dragRow       = row;
                dragBlockIdx  = idx;
                dragLeftEdge  = (float) e.x < (left + right) * 0.5f;
                dragging      = false;
                pressX        = e.x;
                pressPosTick  = b.posTick;
                pressLoopCount = b.loopCount;
            }
            else
            {
                // Add a block (full pattern, one loop) at the clicked position.
                int pos = (int) std::llround ((double) e.x * (double) tpb / (double) bw);
                if (pattern->snap != SeqSnap::Free) pos = pattern->snapTick (pos);
                pos = juce::jmax (0, pos);

                SeqTrackClip nb;
                nb.startTick  = 0;
                nb.lengthTick = 0;      // full pattern
                nb.loopCount  = 1;
                nb.posTick    = pos;
                pattern->tracks[(size_t) row].blocks.push_back (nb);

                repaint();
                if (onEdited) onEdited();
            }
        }

        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (pattern == nullptr || dragRow < 0 || dragBlockIdx < 0 || ! editable) return;

            const int dx = e.x - pressX;
            if (! dragging && std::abs (dx) < 3) return;
            dragging = true;

            const int tpb = ticksPerBar();
            const int bw  = barW();
            const int totalTks = pattern->totalTicks();
            auto& blocks = pattern->tracks[(size_t) dragRow].blocks;
            if (dragBlockIdx >= (int) blocks.size()) return;
            auto& b = blocks[(size_t) dragBlockIdx];
            const int lengthTks = b.lengthTick > 0 ? b.lengthTick : totalTks;

            const double dTicks = (double) dx * (double) tpb / (double) bw;

            if (dragLeftEdge)
            {
                // Move the whole block.
                int pos = pressPosTick + (int) std::llround (dTicks);
                if (pattern->snap != SeqSnap::Free) pos = pattern->snapTick (pos);
                b.posTick = juce::jmax (0, pos);
            }
            else
            {
                // Resize: change the loop count in whole loops.
                const int delta = (int) std::llround (dTicks / (double) lengthTks);
                b.loopCount = juce::jmax (1, pressLoopCount + delta);
            }

            repaint();
            if (onEdited) onEdited();
        }

        void mouseUp (const juce::MouseEvent&) override
        {
            if (auditionRow >= 0)
            {
                if (onAuditionEnd) onAuditionEnd (auditionRow);
                auditionRow = -1;
            }

            // Double-tap to delete (touch-friendly, same gesture as the step view).
            if (! dragging && dragRow >= 0 && dragBlockIdx >= 0)
            {
                const auto now = juce::Time::currentTimeMillis();
                const auto timeout = (juce::int64) juce::jmax (250, juce::MouseEvent::getDoubleClickTimeout());

                const bool doubleTap = (dragRow == lastTapRow
                                        && dragBlockIdx == lastTapBlockIdx
                                        && lastTapMs > 0
                                        && now - lastTapMs < timeout);

                if (doubleTap)
                {
                    deleteBlock (dragRow, dragBlockIdx);
                    lastTapRow      = -1;
                    lastTapBlockIdx = -1;
                    lastTapMs       = 0;
                }
                else
                {
                    lastTapRow      = dragRow;
                    lastTapBlockIdx = dragBlockIdx;
                    lastTapMs       = now;
                }
            }
            else if (dragging)
            {
                lastTapRow      = -1;
                lastTapBlockIdx = -1;
                lastTapMs       = 0;
            }

            dragRow      = -1;
            dragBlockIdx = -1;
            dragging     = false;
            dragLeftEdge = false;
        }

    private:
        double playheadBars = -1.0;
        int    dragRow      = -1;
        int    dragBlockIdx = -1;
        bool   dragLeftEdge = false;
        bool   dragging     = false;
        int    pressX       = 0;
        int    pressPosTick = 0;
        int    pressLoopCount = 1;
        int    auditionRow  = -1;

        // Double-tap-to-delete tracking.
        int         lastTapRow      = -1;
        int         lastTapBlockIdx = -1;
        juce::int64 lastTapMs       = 0;

        void showBlockMenu (int row, int idx, const juce::MouseEvent& e)
        {
            juce::PopupMenu m;
            m.addItem (1, "Duplicate");
            m.addItem (2, "Edit section...");
            m.addSeparator();
            m.addItem (3, "Delete");

            m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (
                                 juce::Rectangle<int> (e.getScreenX(), e.getScreenY(), 1, 1)),
                [this, row, idx] (int r)
                {
                    if (r == 1)      duplicateBlock (row, idx);
                    else if (r == 2) { if (onEditBlock) onEditBlock (row, idx); }
                    else if (r == 3) deleteBlock (row, idx);
                });
        }

        void duplicateBlock (int row, int idx)
        {
            if (pattern == nullptr || row < 0 || idx < 0) return;
            auto& blocks = pattern->tracks[(size_t) row].blocks;
            if (idx >= (int) blocks.size()) return;

            SeqTrackClip copy = blocks[(size_t) idx];
            const int totalTks = pattern->totalTicks();
            const int lengthTks = copy.lengthTick > 0 ? copy.lengthTick : totalTks;
            copy.posTick = copy.posTick + lengthTks * copy.loopCount;   // right after the original
            blocks.insert (blocks.begin() + idx + 1, copy);

            repaint();
            if (onEdited) onEdited();
        }

        void deleteBlock (int row, int idx)
        {
            if (pattern == nullptr || row < 0 || idx < 0) return;
            auto& blocks = pattern->tracks[(size_t) row].blocks;
            if (idx >= (int) blocks.size()) return;

            blocks.erase (blocks.begin() + idx);
            repaint();
            if (onEdited) onEdited();
        }
    };

    //==========================================================================
    // Fixed row header: number, sample name, volume (drag), mute.
    class HeaderCanvas : public juce::Component,
                         public juce::SettableTooltipClient
    {
    public:
        SeqPattern* pattern = nullptr;
        const PadSettings* pads = nullptr;
        int rowH = kRowHDefault;      // kept in step with GridCanvas
        std::function<void()> onEdited;
        std::function<void (int, int, int)> onTrackMenu;   // row, screenX, screenY
        std::function<void (int)> onAudition;
        std::function<void (int)> onAuditionEnd;
        int auditionRow = -1;
        int scrollY = 0;

        void paint (juce::Graphics& g) override;
        void mouseMove (const juce::MouseEvent& e) override;
        void mouseDown (const juce::MouseEvent& e) override;
        void mouseDrag (const juce::MouseEvent& e) override;
        void mouseUp   (const juce::MouseEvent& e) override;
        void mouseDoubleClick (const juce::MouseEvent& e) override;

    private:
        int   dragRow      = -1;
        float dragStartVol = 1.0f;
        float dragStartPan = 0.0f;
        int   dragStartY   = 0;
        bool  dragging     = false;
        bool  panDrag      = false;

        int rowAt (int y) const;
    };

    //==========================================================================
    // Bar / beat ruler above the grid.
    class Ruler : public juce::Component
    {
    public:
        SeqPattern* pattern = nullptr;
        int scrollX = 0;
        float zoom = 1.0f;   // mirrors SeqControlPanel::gridZoom
        bool blockView = false;   // bar labels instead of step/beat ticks

        int stepW() const { return juce::jmax (4, juce::roundToInt ((float) kStepW * zoom)); }
        int barW()  const { return juce::jmax (24, juce::roundToInt (96.0f * zoom)); }

        void paint (juce::Graphics& g) override;
    };

    //==========================================================================
    void rebuild();
    void notifyEdited();

    SeqPattern*       pattern = nullptr;
    const PadSettings* pads   = nullptr;

    juce::TextButton playButton { "Play" };
    juce::TextButton stopButton { "Stop" };
    juce::TextButton recButton  { "Rec" };
    juce::ComboBox   snapBox;
    juce::ComboBox   barsBox;
    /** The BPM readout.  Drag up/down to set the tempo (shift = fine), or
        double-click to snap back to 120 — no tapping required. */
    class TempoLabel : public juce::Label
    {
    public:
        std::function<void (double)> onTempoDragged;
        std::function<void ()>       onTempoReset;

        void setBpm (double b)
        {
            bpm = b;
            setText (juce::String (b, 1) + " BPM", juce::dontSendNotification);
        }

        void mouseMove (const juce::MouseEvent&) override
        {
            setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        }

        void mouseDown (const juce::MouseEvent& e) override
        {
            dragStartBpm = bpm;
            dragStartY   = e.getPosition().y;
            dragging     = false;
        }

        void mouseDrag (const juce::MouseEvent& e) override
        {
            const int dy = dragStartY - e.getPosition().y;

            // Ignore the first pixel or two so a double-click cannot nudge the tempo.
            if (! dragging && std::abs (dy) < 3) return;
            dragging = true;

            const double next = SequencerTempo::bpmFromDrag (dragStartBpm, dy,
                                                             e.mods.isShiftDown());

            if (onTempoDragged) onTempoDragged (next);
        }

        void mouseUp (const juce::MouseEvent&) override { dragging = false; }

        void mouseDoubleClick (const juce::MouseEvent&) override
        {
            if (onTempoReset) onTempoReset();
        }

        /** The value the double-click reset lands on. */
        static constexpr double resetBpm()
        {
            return SequencerTempo::kResetBpm;
        }

    private:
        double bpm          = 120.0;
        double dragStartBpm = 120.0;
        int    dragStartY   = 0;
        bool   dragging     = false;
    };

    // A compact drag label for the shuffle/swing amount (0.5 straight .. 0.75 max).
    class SwingLabel : public juce::Label
    {
    public:
        std::function<void (float)> onSwingDragged;
        std::function<void ()>      onSwingReset;

        void setSwing (float s)
        {
            swing = s;
            setText (juce::String::formatted ("Swg %d%%", juce::roundToInt (swing * 100.0f)),
                     juce::dontSendNotification);
        }

        void mouseMove (const juce::MouseEvent&) override
        {
            setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        }
        void mouseDown (const juce::MouseEvent& e) override
        {
            dragStart = swing;
            dragStartY = e.getPosition().y;
            dragging  = false;
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            const int dy = dragStartY - e.getPosition().y;
            if (! dragging && std::abs (dy) < 3) return;
            dragging = true;

            const float step = e.mods.isShiftDown() ? 0.001f : 0.005f;
            float next = juce::jlimit (0.5f, 0.75f, dragStart + (float) dy * step);
            setSwing (next);                       // update the label live while dragging
            if (onSwingDragged) onSwingDragged (next);
        }
        void mouseUp (const juce::MouseEvent&) override { dragging = false; }
        void mouseDoubleClick (const juce::MouseEvent&) override
        {
            setSwing (0.5f);                       // show the reset immediately
            if (onSwingReset) onSwingReset();
        }

    private:
        float swing      = 0.5f;
        float dragStart  = 0.5f;
        int   dragStartY = 0;
        bool  dragging   = false;
    };

    TempoLabel       bpmLabel;
    SwingLabel       swingLabel;
    juce::ComboBox   tempoCombo;              // tempo source ("song") for this bank
    juce::TextButton songMenuButton { "..." }; // rename / delete the current song
    juce::TextButton modeButton { "Live" };
    juce::TextButton lockButton { "Lock" };
    juce::TextButton countInButton { "Cnt 0" };   // cycle 0 / 1 / 2 / 4 bars
    juce::TextButton viewButton { "Blocks" };   // toggle Step / Block (arrangement) view

    // Session options: click phase sync + the sequencer's master level.
    juce::TextButton syncButton { "Sync" };
    juce::Label      seqVolumeLabel;
    SeqThickSliderLAF thickSliderLaf;
    SeqNoFocusLAF     noFocusLaf;   // suppresses JUCE's blue keyboard-focus outline
    juce::Slider     seqVolumeSlider;

    // Metronome accent grouping.
    juce::ComboBox   sigBox { "Sig" };

    // Two destructive actions, deliberately distinct: Erase keeps the musical
    // setup and only removes the steps; Reset wipes the setup too.
    juce::TextButton eraseButton { "Erase" };
    juce::TextButton clearButton { "Reset" };
    juce::TextButton fromPadsButton { "From Pads" };
    juce::TextButton undoButton { "Undo" };

    // Grid zoom — widen/narrow each step.  Double-click the readout to reset to 1x.
    class ZoomLabel : public juce::Label
    {
    public:
        std::function<void()> onReset;
        void mouseDoubleClick (const juce::MouseEvent&) override { if (onReset) onReset(); }
    };
    juce::TextButton zoomOutButton { "-" };
    juce::TextButton zoomInButton  { "+" };
    ZoomLabel        zoomLabel;

    //==========================================================================
    // Per-block section editor, shown in a dialog: which bars of the pattern a
    // block plays, how many times it loops, and where it sits on the timeline.
    class ClipEditor : public juce::Component
    {
    public:
        SeqPattern* pattern = nullptr;
        int  row = 0;
        int  blockIdx = 0;
        std::function<void()> onChanged;

        juce::Slider startSlider, lengthSlider, loopSlider, posSlider;
        juce::Label   startLabel,  lengthLabel,  loopLabel,  posLabel;

        ClipEditor()
        {
            auto setup = [this] (juce::Slider& s, juce::Label& l, const juce::String& name,
                                 double minV, double maxV, double v)
            {
                l.setText (name, juce::dontSendNotification);
                l.setJustificationType (juce::Justification::centredLeft);
                l.setFont (juce::Font (juce::FontOptions (12.0f)));
                l.setColour (juce::Label::textColourId, juce::Colour (0xFF001C1C));
                addAndMakeVisible (l);

                s.setSliderStyle (juce::Slider::LinearHorizontal);
                s.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 52, 22);
                s.setRange (minV, maxV, 1.0);
                s.setValue (v, juce::dontSendNotification);
                addAndMakeVisible (s);
                s.onValueChange = [this] { commit(); };
            };

            setup (startSlider,  startLabel,  "Start bar",  1.0, 32.0, 1.0);
            setup (lengthSlider, lengthLabel, "Length (bars)", 1.0, 32.0, 2.0);
            setup (loopSlider,   loopLabel,   "Loop count", 1.0, 64.0, 1.0);
            setup (posSlider,    posLabel,    "Position (bar)", 1.0, 64.0, 1.0);
        }

        SeqTrackClip* block()
        {
            if (pattern == nullptr || row < 0 || blockIdx < 0) return nullptr;
            auto& blocks = pattern->tracks[(size_t) row].blocks;
            return (blockIdx < (int) blocks.size()) ? &blocks[(size_t) blockIdx] : nullptr;
        }

        void refresh()
        {
            auto* b = block();
            if (b == nullptr) return;
            const int tpb  = juce::jmax (1, pattern->ticksPerBar());
            const int bars = juce::jmax (1, pattern->bars);

            startSlider.setRange (1.0, (double) bars, 1.0);
            lengthSlider.setRange (1.0, (double) bars, 1.0);
            startSlider.setValue ((double) (b->startTick / tpb) + 1.0, juce::dontSendNotification);
            lengthSlider.setValue ((double) ((b->lengthTick > 0 ? b->lengthTick
                                                               : pattern->totalTicks()) / tpb),
                                   juce::dontSendNotification);
            loopSlider.setValue ((double) b->loopCount, juce::dontSendNotification);
            posSlider.setValue ((double) (b->posTick / tpb) + 1.0, juce::dontSendNotification);
        }

        void commit()
        {
            auto* b = block();
            if (b == nullptr) return;
            const int tpb = juce::jmax (1, pattern->ticksPerBar());

            b->startTick = juce::jlimit (0, pattern->totalTicks() - tpb,
                                         juce::roundToInt (startSlider.getValue() - 1.0) * tpb);
            const int maxLen = juce::jmax (tpb, pattern->totalTicks() - b->startTick);
            b->lengthTick = juce::jlimit (tpb, maxLen,
                                          juce::roundToInt (lengthSlider.getValue()) * tpb);
            b->loopCount  = juce::roundToInt (loopSlider.getValue());
            b->posTick    = juce::roundToInt (posSlider.getValue() - 1.0) * tpb;

            if (onChanged) onChanged();
        }

        void resized() override
        {
            auto b = getLocalBounds().reduced (14, 12);

            auto rowFor = [&b] (juce::Label& l, juce::Slider& s)
            {
                auto r = b.removeFromTop (30);
                l.setBounds (r.removeFromLeft (108));
                s.setBounds (r);
                b.removeFromTop (5);
            };

            rowFor (startLabel,  startSlider);
            rowFor (lengthLabel, lengthSlider);
            rowFor (loopLabel,   loopSlider);
            rowFor (posLabel,    posSlider);
        }
    };

    void showClipEditor (int row, int blockIdx);

    /** The time signatures offered, in menu order. */
    static juce::StringArray timeSigChoices()
    {
        return { "2/4", "3/4", "4/4", "5/4", "6/8", "7/8", "9/8", "12/8" };
    }

    static constexpr int kNewSongId = 1000;

    /** Cap on dimmed overhang columns, so a stray far-off hit cannot make the
        canvas absurdly wide. */
    static constexpr int kMaxGhostSteps = 64;

    // Metronome — same controls as the Rec tab.
    juce::TextButton metronomeButton { "Metro" };
    juce::Slider     metronomeVolumeSlider;
    juce::TextButton tapButton { "Tap" };
    TapTempoState    tap;

    void handleTap();

    SeqViewport  gridViewport;
    GridCanvas   gridCanvas;
    BlockCanvas  blockCanvas;
    HeaderCanvas headerCanvas;
    Ruler        ruler;

    bool blockView = false;   // true = show the block (arrangement) view
    int  countInBars = 0;     // the count-in button's cycle state
    bool countInActive  = false;   // blinking while the count-in runs
    bool countInBlinkOn = false;   // blink phase
    int  countInTotalBeats = 0;
    double countInBeatMs = 0.0;
    int64_t countInStartMs = 0;
    int rowH = kRowHDefault;   // computed in resized() from the space available

    void timerCallback() override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SeqControlPanel)
};

//==============================================================================
// Implementation
//==============================================================================
inline SeqControlPanel::SeqControlPanel()
{
    // No keyboard-focus outlines anywhere in this touch-first panel.
    setLookAndFeel (&noFocusLaf);

    auto styleBtn = [](juce::TextButton& b, juce::Colour on)
    {
        b.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
        b.setColour (juce::TextButton::buttonOnColourId, on);
        b.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
        b.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
    };

    styleBtn (playButton, juce::Colour (0xFF00E676));
    styleBtn (stopButton, juce::Colour (0xFFD9534F));
    styleBtn (recButton,  juce::Colour (0xFFD9534F));

    // Distinct, always-visible colours for the two transport buttons.
    playButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF00E676));
    playButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
    stopButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFFD9534F));
    stopButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));

    // Phase 1 built the shell; playback is live now, recording is Phase 3.
    stopButton.setEnabled (false);   // enabled while playing
    playButton.setTooltip ("Play the pattern");
    stopButton.setTooltip ("Stop the pattern");

    // Rec arms Record mode: playing pads then writes steps into the grid.
    recButton.setClickingTogglesState (true);
    recButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFFD9534F));
    recButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFFF5F9F8));
    recButton.setTooltip ("Arm Record - pads you play are written into the grid");
    recButton.onClick = [this]
    {
        if (pattern == nullptr) return;

        pattern->mode = recButton.getToggleState() ? SeqMode::Record : SeqMode::Arrange;
        refreshMode();
        notifyEdited();
    };

    playButton.onClick   = [this] { if (onPlayRequested) onPlayRequested(); };
    stopButton.onClick   = [this] { if (onStopRequested) onStopRequested(); };

    for (auto* b : { &playButton, &stopButton, &recButton })
        addAndMakeVisible (*b);

    // ---- Grid zoom ----
    styleBtn (zoomOutButton, juce::Colour (0xFF001C1C));
    styleBtn (zoomInButton,  juce::Colour (0xFF001C1C));
    zoomOutButton.setTooltip ("Zoom out (wider view, coarser pixels)");
    zoomInButton .setTooltip ("Zoom in (finer pixels for precise attack/release edits)");
    zoomOutButton.onClick = [this] { setZoom (gridZoom * 0.5f); };
    zoomInButton .onClick = [this] { setZoom (gridZoom * 2.0f); };

    zoomLabel.setJustificationType (juce::Justification::centred);
    zoomLabel.setFont (juce::Font (juce::FontOptions (10.0f, juce::Font::bold)));
    zoomLabel.setColour (juce::Label::backgroundColourId, juce::Colour (0xFF001C1C));
    zoomLabel.setColour (juce::Label::outlineColourId,    juce::Colour (0x6600E676));
    zoomLabel.setColour (juce::Label::textColourId,       juce::Colour (0xFFF5F9F8));
    zoomLabel.setText (juce::String (gridZoom, 1) + "x", juce::dontSendNotification);
    zoomLabel.setTooltip ("Grid zoom — double-click to reset to 1x");
    zoomLabel.onReset = [this] { setZoom (1.0f); };

    addAndMakeVisible (zoomOutButton);
    addAndMakeVisible (zoomInButton);
    addAndMakeVisible (zoomLabel);

    // ---- Snap ----
    snapBox.setTooltip ("Grid resolution");
    snapBox.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
    snapBox.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
    snapBox.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
    snapBox.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xA6F5F9F8));
    for (const auto s : seqSnapOrder())
        snapBox.addItem (seqSnapName (s), (int) s + 1);
    snapBox.onChange = [this]
    {
        if (pattern == nullptr) return;
        pattern->snap = (SeqSnap) juce::jlimit (0, (int) SeqSnap::TwoHundredFiftySixth,
                                                snapBox.getSelectedId() - 1);
        notifyEdited();
        resized();          // step count changed
        gridCanvas.repaint();
        ruler.repaint();
    };
    addAndMakeVisible (snapBox);

    // ---- Bars ----
    barsBox.setTooltip ("Pattern length");
    barsBox.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
    barsBox.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
    barsBox.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
    barsBox.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xA6F5F9F8));
    barsBox.addItem ("1 bar",  1);
    barsBox.addItem ("2 bars", 2);
    barsBox.addItem ("4 bars", 3);
    barsBox.addItem ("8 bars", 4);
    barsBox.onChange = [this]
    {
        if (pattern == nullptr) return;
        static const int kBarCounts[] = { 1, 2, 4, 8 };
        const int id = juce::jlimit (1, 4, barsBox.getSelectedId());
        pattern->bars = kBarCounts[id - 1];
        notifyEdited();
        resized();
        gridCanvas.repaint();
        ruler.repaint();
    };
    addAndMakeVisible (barsBox);

    // ---- BPM (bank tempo — read-only here; it lives with the metronome) ----
    bpmLabel.setJustificationType (juce::Justification::centredLeft);
    bpmLabel.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
    bpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
    bpmLabel.setTooltip ("Drag up/down to set the tempo (shift = fine), "
                         "double-click for 120");
    bpmLabel.onTempoDragged = [this] (double bpm) { if (onTempoChanged) onTempoChanged (bpm); };
    bpmLabel.onTempoReset   = [this]
    {
        if (onTempoChanged) onTempoChanged (TempoLabel::resetBpm());
    };
    addAndMakeVisible (bpmLabel);

    // ---- Swing/shuffle amount ----
    swingLabel.setJustificationType (juce::Justification::centredLeft);
    swingLabel.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
    swingLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
    swingLabel.setTooltip ("Shuffle amount: drag up/down (shift = fine), double-click for straight");
    swingLabel.onSwingDragged = [this] (float s) { if (onSwingChanged) onSwingChanged (s); };
    swingLabel.onSwingReset   = [this] { if (onSwingChanged) onSwingChanged (0.5f); };
    addAndMakeVisible (swingLabel);

    // ---- Tempo source ("song") for this bank ----
    tempoCombo.setTooltip ("Which tempo this bank follows: a song, or its own kit tempo");
    tempoCombo.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
    tempoCombo.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
    tempoCombo.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
    tempoCombo.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xA6F5F9F8));
    tempoCombo.onChange = [this]
    {
        const int id = tempoCombo.getSelectedId();

        if (id == kNewSongId)
        {
            if (onNewSongRequested) onNewSongRequested();
            return;
        }

        const int group = (id == 1) ? TempoSourceDefaults::kKitTempo : (id - 2);
        if (onTempoSourceChosen) onTempoSourceChosen (group);
    };
    addAndMakeVisible (tempoCombo);

    songMenuButton.setTooltip ("Rename or delete this song");
    songMenuButton.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xFF001C1C));
    songMenuButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
    songMenuButton.onClick = [this]
    {
        juce::PopupMenu m;
        m.addItem (1, "Rename song...");
        m.addItem (2, "Delete song...");

        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&songMenuButton),
            [this] (int r)
            {
                if (r == 1)      { if (onRenameSongRequested) onRenameSongRequested(); }
                else if (r == 2) { if (onDeleteSongRequested) onDeleteSongRequested(); }
            });
    };
    addAndMakeVisible (songMenuButton);

    // ---- Mode / Lock ----
    modeButton.setClickingTogglesState (true);
    modeButton.setTooltip ("Live (read-only) / Arrange (editable)");
    styleBtn (modeButton, juce::Colour (0xFF001C1C));
    modeButton.setClickingTogglesState (false);
    modeButton.setTooltip ("Live (plays, grid read-only) -> Record (capture) -> "
                           "Arrange (edit)");
    modeButton.onClick = [this]
    {
        if (pattern == nullptr) return;

        pattern->mode = (SeqMode) (((int) pattern->mode + 1) % 3);
        refreshMode();
        notifyEdited();
    };
    addAndMakeVisible (modeButton);

    lockButton.setClickingTogglesState (true);
    lockButton.setTooltip ("Lock the pattern so a performance cannot edit it");
    styleBtn (lockButton, juce::Colour (0xFF00E676));
    lockButton.onClick = [this]
    {
        if (pattern == nullptr) return;
        pattern->locked = lockButton.getToggleState();
        refreshMode();
        notifyEdited();
    };
    addAndMakeVisible (lockButton);

    // ---- Count-in (0 / 1 / 2 / 4 bars before recording) ----
    countInButton.setTooltip ("Metronome count-in before recording: 0 / 1 / 2 / 4 bars");
    styleBtn (countInButton, juce::Colour (0xFF001C1C));
    countInButton.onClick = [this]
    {
        int next = 0;
        if      (countInBars == 0) next = 1;
        else if (countInBars == 1) next = 2;
        else if (countInBars == 2) next = 4;
        else                       next = 0;
        countInBars = next;
        countInButton.setButtonText ("Cnt " + juce::String (next));
        if (onCountInChanged) onCountInChanged (next);
    };
    addAndMakeVisible (countInButton);

    // ---- Step / Block view toggle ----
    viewButton.setClickingTogglesState (true);
    viewButton.setTooltip ("Toggle the step sequencer and the block (arrangement) view");
    styleBtn (viewButton, juce::Colour (0xFF001C1C));
    viewButton.onClick = [this]
    {
        blockView = viewButton.getToggleState();
        viewButton.setButtonText (blockView ? "Steps" : "Blocks");
        gridViewport.setViewedComponent (blockView ? static_cast<juce::Component*> (&blockCanvas)
                                                   : static_cast<juce::Component*> (&gridCanvas), false);
        resized();
        gridCanvas.repaint();
        blockCanvas.repaint();
        ruler.repaint();
    };
    addAndMakeVisible (viewButton);

    // ---- Metronome (copied from the Rec tab, two-way synced) ----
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
    metronomeVolumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
    metronomeVolumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
    metronomeVolumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
    metronomeVolumeSlider.setLookAndFeel (&thickSliderLaf);
    metronomeVolumeSlider.setTooltip ("Metronome volume");
    metronomeVolumeSlider.onValueChange = [this]
    {
        if (onMetronomeVolumeChanged)
            onMetronomeVolumeChanged ((float) metronomeVolumeSlider.getValue());
    };
    addAndMakeVisible (metronomeVolumeSlider);

    // ---- Click sync: lock the metronome's phase to the sequencer ----
    syncButton.setClickingTogglesState (true);
    syncButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
    syncButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFF00E676));
    syncButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
    syncButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xFF021A1A));
    syncButton.setTooltip ("Lock the metronome's downbeat to the sequencer's "
                           "(off = the click free-runs)");
    syncButton.onClick = [this]
    {
        if (onSyncClickToggled)
            onSyncClickToggled (syncButton.getToggleState());
    };
    addAndMakeVisible (syncButton);

    // ---- Sequencer master level (boxed label, same look as the song box) ----
    seqVolumeLabel.setText ("Seq Vol", juce::dontSendNotification);
    seqVolumeLabel.setJustificationType (juce::Justification::centred);
    seqVolumeLabel.setFont (juce::Font (juce::FontOptions (10.0f)));
    seqVolumeLabel.setColour (juce::Label::backgroundColourId,  juce::Colour (0xFF001C1C));
    seqVolumeLabel.setColour (juce::Label::outlineColourId,     juce::Colour (0x6600E676));
    seqVolumeLabel.setColour (juce::Label::textColourId,        juce::Colour (0xFFF5F9F8));
    seqVolumeLabel.setTooltip ("Sequencer master level (balances Seq against the pads)");
    addAndMakeVisible (seqVolumeLabel);

    seqVolumeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    seqVolumeSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    seqVolumeSlider.setRange (0.0, 1.0, 0.01);
    seqVolumeSlider.setValue (1.0, juce::dontSendNotification);
    seqVolumeSlider.setColour (juce::Slider::backgroundColourId, juce::Colour (0xFF021A1A));
    seqVolumeSlider.setColour (juce::Slider::trackColourId,      juce::Colour (0xFF00E676));
    seqVolumeSlider.setColour (juce::Slider::thumbColourId,      juce::Colour (0xFFF5F9F8));
    seqVolumeSlider.setLookAndFeel (&thickSliderLaf);
    seqVolumeSlider.setTooltip ("Sequencer master level (balances Seq against the pads)");
    seqVolumeSlider.onValueChange = [this]
    {
        if (onSeqVolumeChanged)
            onSeqVolumeChanged ((float) seqVolumeSlider.getValue());
    };
    addAndMakeVisible (seqVolumeSlider);

    // ---- Metronome accent grouping ----
    sigBox.setTooltip ("Time signature - which click is accented as the bar's first beat");
    sigBox.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xFF001C1C));
    sigBox.setColour (juce::ComboBox::textColourId,       juce::Colour (0xFFF5F9F8));
    sigBox.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0x6600E676));
    sigBox.setColour (juce::ComboBox::arrowColourId,      juce::Colour (0xA6F5F9F8));
    {
        const auto choices = timeSigChoices();
        for (int i = 0; i < choices.size(); ++i)
            sigBox.addItem (choices[i], i + 1);
    }
    sigBox.setSelectedId (3, juce::dontSendNotification);   // 4/4
    sigBox.onChange = [this]
    {
        const auto choices = timeSigChoices();
        const int idx = sigBox.getSelectedId() - 1;
        if (idx < 0 || idx >= choices.size()) return;

        const juce::String t = choices[idx];
        if (onTimeSigChanged)
            onTimeSigChanged (t.upToFirstOccurrenceOf ("/", false, false).getIntValue(),
                              t.fromFirstOccurrenceOf ("/", false, false).getIntValue());
    };
    addAndMakeVisible (sigBox);

    eraseButton.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xFF001C1C));
    eraseButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
    eraseButton.setTooltip ("Erase the recorded steps - keeps tempo, bars, signature, "
                            "levels and sounds");
    eraseButton.onClick = [this] { if (onEraseRequested) onEraseRequested(); };
    addAndMakeVisible (eraseButton);

    undoButton.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xFF001C1C));
    undoButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
    undoButton.setTooltip ("Undo the last sequencer edit (Erase / Reset / From Pads / Clear track)");
    undoButton.onClick = [this] { if (onUndoRequested) onUndoRequested(); };
    addAndMakeVisible (undoButton);

    clearButton.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xFFD9534F));
    clearButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
    clearButton.setTooltip ("Reset the whole sequencer: steps gone, 1 bar, 4/4, 120 BPM");
    clearButton.onClick = [this] { if (onClearRequested) onClearRequested(); };
    addAndMakeVisible (clearButton);

    fromPadsButton.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xFF001C1C));
    fromPadsButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
    fromPadsButton.setTooltip ("Start from pads: clear all tracks (blocks, steps and sounds) "
                               "and re-capture each track's sound from its pad.  Keeps tempo, "
                               "bars and signature.");
    fromPadsButton.onClick = [this] { if (onFromPadsRequested) onFromPadsRequested(); };
    addAndMakeVisible (fromPadsButton);

    // ---- Tap tempo (same accumulator as the Rec tab) ----
    tapButton.setButtonText ("Tap");
    tapButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF001C1C));
    tapButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
    tapButton.setTooltip ("Tap tempo — shared with the Rec tab");
    tapButton.onClick = [this] { handleTap(); };
    addAndMakeVisible (tapButton);

    // ---- Grid ----
    gridCanvas.pattern = nullptr;
    gridCanvas.setTooltip ("Click an empty step to add a hit.  Drag up/down = velocity.  "
                           "Drag the left half = attack (note-on), the right half = release "
                           "(note-off).  Double-tap or right-click = delete.");
    gridCanvas.onEdited = [this] { notifyEdited(); };
    gridCanvas.onAudition = [this] (int row) { if (onAuditionTrack) onAuditionTrack (row); };
    gridCanvas.onAuditionEnd = [this] (int row) { if (onAuditionEndTrack) onAuditionEndTrack (row); };

    // ---- Block view ----
    blockCanvas.pattern = nullptr;
    blockCanvas.setTooltip ("Click empty space to add a block.  Drag the left half to move it, "
                            "the right half to change its loop count.  Double-tap or right-click a "
                            "block to delete / duplicate / edit.  Snap (Free = off) quantises, "
                            "zoom resizes bars.");
    blockCanvas.onEdited = [this] { notifyEdited(); resized(); };
    blockCanvas.onAudition = [this] (int row) { if (onAuditionTrack) onAuditionTrack (row); };
    blockCanvas.onAuditionEnd = [this] (int row) { if (onAuditionEndTrack) onAuditionEndTrack (row); };
    blockCanvas.onEditBlock = [this] (int row, int idx) { showClipEditor (row, idx); };

    headerCanvas.onEdited = [this] { notifyEdited(); };
    headerCanvas.setTooltip ("Drag the % up/down for the track level, the L/R cell "
                             "for pan; double-click either to reset");
    headerCanvas.onTrackMenu = [this] (int row, int sx, int sy) { showTrackMenu (row, sx, sy); };
    headerCanvas.onAudition  = [this] (int row) { if (onAuditionTrack) onAuditionTrack (row); };
    headerCanvas.onAuditionEnd = [this] (int row) { if (onAuditionEndTrack) onAuditionEndTrack (row); };

    gridViewport.setViewedComponent (&gridCanvas, false);
    gridViewport.setScrollBarsShown (true, true);
    gridViewport.setScrollBarThickness (28);   // thick, finger-friendly vertical/horizontal bar
    gridViewport.setScrollOnDragEnabled (false);
    gridViewport.onScrolled = [this] (int x, int y)
    {
        ruler.scrollX = x;
        headerCanvas.scrollY = y;
        ruler.repaint();
        headerCanvas.repaint();
    };
    addAndMakeVisible (gridViewport);

    addAndMakeVisible (headerCanvas);
    addAndMakeVisible (ruler);

    // Touch-first UI: no component here should take keyboard focus, otherwise
    // JUCE paints its blue focus outline over the controls.
    setWantsKeyboardFocus (false);
    for (auto* c : getChildren())
        c->setWantsKeyboardFocus (false);
}

//==============================================================================
inline void SeqControlPanel::setPattern (SeqPattern* p)
{
    pattern = p;
    gridCanvas.pattern   = p;
    blockCanvas.pattern  = p;
    headerCanvas.pattern = p;
    ruler.pattern        = p;
    rebuild();
    if (pattern != nullptr)
    {
        swingLabel.setSwing (pattern->swing);
        setCountIn (pattern->countInBars);
    }
}

inline void SeqControlPanel::setPadSettings (const PadSettings* p)
{
    pads = p;
    headerCanvas.pads = p;
    headerCanvas.repaint();
}

inline void SeqControlPanel::refresh()
{
    rebuild();
    if (pattern != nullptr)
    {
        swingLabel.setSwing (pattern->swing);
        setCountIn (pattern->countInBars);
    }
}

inline void SeqControlPanel::setMetronomeState (bool on, float volume)
{
    metronomeButton.setToggleState (on, juce::dontSendNotification);
    metronomeVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double) volume),
                                    juce::dontSendNotification);
}

inline void SeqControlPanel::setMetronomeVolume (float volume)
{
    metronomeVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double) volume),
                                    juce::dontSendNotification);
}

inline void SeqControlPanel::setMetronomeBpm (double bpm)
{
    bpmLabel.setBpm (bpm);
}

inline void SeqControlPanel::setSwing (float swing)
{
    swingLabel.setSwing (swing);
}

inline void SeqControlPanel::setCountIn (int bars)
{
    countInBars = juce::jlimit (0, 4, bars);
    countInButton.setButtonText ("Cnt " + juce::String (countInBars));
}

inline void SeqControlPanel::setCountInActive (bool active, int totalBeats, double beatMs)
{
    countInActive     = active;
    countInBlinkOn    = false;
    countInTotalBeats = totalBeats;
    countInBeatMs     = beatMs;
    countInStartMs    = juce::Time::currentTimeMillis();

    if (active)
    {
        startTimerHz (30);   // smooth countdown + blink
    }
    else
    {
        setCountIn (countInBars);   // restore "Cnt N" text
        countInButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
        countInButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
        bpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        countInButton.repaint();
        bpmLabel.repaint();
        stopTimer();   // the playhead timer is re-armed by setTransportState() when playing
    }
}

inline void SeqControlPanel::setTempoInfo (const TempoInfo& info)
{
    tempoCombo.clear (juce::dontSendNotification);
    tempoCombo.addItem ("Kit", 1);
    for (int i = 0; i < info.names.size(); ++i)
        tempoCombo.addItem (info.names[i], i + 2);
    tempoCombo.addSeparator();
    tempoCombo.addItem ("+ New song...", kNewSongId);

    const int id = (info.currentGroup == TempoSourceDefaults::kKitTempo)
                       ? 1
                       : juce::jlimit (2, info.names.size() + 1, info.currentGroup + 2);
    tempoCombo.setSelectedId (id, juce::dontSendNotification);

    tempoCombo.setEnabled (! info.locked);
    songMenuButton.setEnabled (! info.locked);
}

// Mode + Lock together decide whether the grid can be edited; the per-track
// faders stay live in every mode (D8), so only the pattern controls are gated.
inline void SeqControlPanel::showTrackMenu (int row, int screenX, int screenY)
{
    if (pattern == nullptr || row < 0 || row >= SeqPattern::kTracks) return;

    const auto& tr = pattern->tracks[(size_t) row];

    juce::PopupMenu m;
    m.addSectionHeader ("Track " + juce::String (row + 1)
                        + (tr.sound.name().isEmpty() ? juce::String{}
                                                     : " - " + tr.sound.name()));

    // Re-linking replaces whatever the track is holding with the pad's sound, so
    // say so rather than letting it look like a harmless toggle.
    m.addItem (1, tr.sound.linked ? "Detach from pad (keep this sound)"
                                  : "Re-link to pad (takes the pad's sound)");
    m.addItem (2, "Update from pad");

    if (tr.sound.hasSound)
    {
        m.addItem (5, "Loop", true, tr.sound.settings.loopEnabled);
        m.addItem (6, "One Shot", true, tr.sound.settings.oneShotEnabled);
    }

    m.addSeparator();
    m.addItem (3, "Load sample into track...");
    m.addItem (7, "Edit track in card");
    m.addSeparator();
    m.addItem (8, "Erase steps (keep sound)");
    m.addItem (4, "Clear this track");

    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (
                         juce::Rectangle<int> (screenX, screenY, 1, 1)),
        [this, row] (int r)
        {
            SeqTrackAction a;

            switch (r)
            {
                case 1:  a = SeqTrackAction::ToggleLink;    break;
                case 2:  a = SeqTrackAction::UpdateFromPad; break;
                case 3:  a = SeqTrackAction::LoadSample;    break;
                case 4:  a = SeqTrackAction::ClearTrack;    break;
                case 5:  a = SeqTrackAction::ToggleLoop;    break;
                case 6:  a = SeqTrackAction::ToggleOneShot; break;
                case 7:  a = SeqTrackAction::EditInCard;    break;
                case 8:  a = SeqTrackAction::EraseHits;     break;
                default: return;
            }

            if (onTrackAction) onTrackAction (row, a);
        });
}

//==============================================================================
inline void SeqControlPanel::showClipEditor (int row, int blockIdx)
{
    if (pattern == nullptr || row < 0 || row >= SeqPattern::kTracks) return;
    if (blockIdx < 0 || blockIdx >= (int) pattern->tracks[(size_t) row].blocks.size()) return;

    auto* ed = new ClipEditor();
    ed->pattern  = pattern;
    ed->row      = row;
    ed->blockIdx = blockIdx;
    ed->setSize (380, 190);
    ed->refresh();
    ed->onChanged = [this]
    {
        headerCanvas.repaint();
        gridCanvas.repaint();
        blockCanvas.repaint();
        notifyEdited();                       // mark dirty + republish the pattern
        resized();                            // song length may have changed
    };

    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (ed);
    o.dialogTitle = "Block — Track " + juce::String (row + 1);
    o.dialogBackgroundColour = juce::Colour (0xFFF5F9F8);
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    o.launchAsync();
}

inline void SeqControlPanel::refreshMode()
{
    if (pattern == nullptr) return;

    const bool editable = pattern->isEditable();

    modeButton.setButtonText (seqModeName (pattern->mode));

    juce::Colour modeCol (0xFF001C1C);   // Live
    if (pattern->locked)                       modeCol = juce::Colour (0xFF001C1C);
    else if (pattern->mode == SeqMode::Record) modeCol = juce::Colour (0xFFD9534F);
    else if (pattern->mode == SeqMode::Arrange) modeCol = juce::Colour (0xFF001C1C);

    modeButton.setColour (juce::TextButton::buttonColourId,  modeCol);
    modeButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);

    lockButton.setToggleState (pattern->locked, juce::dontSendNotification);
    recButton .setToggleState (pattern->mode == SeqMode::Record, juce::dontSendNotification);

    snapBox.setEnabled (editable);
    barsBox.setEnabled (editable);
    sigBox .setEnabled (editable);

    gridCanvas.editable  = editable;
    blockCanvas.editable = editable;
    gridCanvas.repaint();
    blockCanvas.repaint();

    modeButton.setTooltip (juce::String (seqModeName (pattern->mode))
                           + (pattern->locked ? " (locked)" : "")
                           + " - click to cycle: Live / Record / Arrange");
}

inline void SeqControlPanel::setTransportState (bool nowPlaying)
{
    playButton.setEnabled (! nowPlaying);
    stopButton.setEnabled (nowPlaying);

    if (nowPlaying)
    {
        startTimerHz (30);   // playhead repaint
    }
    else
    {
        stopTimer();
        gridCanvas.setPlayheadTicks (-1.0);
    }
}

inline void SeqControlPanel::setSeqOptions (bool syncClick, float seqVolume)
{
    syncButton.setToggleState (syncClick, juce::dontSendNotification);
    seqVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double) seqVolume),
                              juce::dontSendNotification);
}

inline void SeqControlPanel::timerCallback()
{
    if (countInActive)
    {
        countInBlinkOn = ! countInBlinkOn;
        if (countInBlinkOn)
        {
            // White flash with a black countdown number.
            countInButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF00E676));
            countInButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFF021A1A));
            bpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        }
        else
        {
            countInButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xFF001C1C));
            countInButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xFFF5F9F8));
            bpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        }

        // Countdown: show the remaining beats (4,3,2,1).
        if (countInBeatMs > 0.0 && countInTotalBeats > 0)
        {
            const int64_t elapsed = juce::Time::currentTimeMillis() - countInStartMs;
            const int   gone    = (int) ((double) elapsed / countInBeatMs);
            const int   remain  = juce::jmax (1, countInTotalBeats - gone);
            countInButton.setButtonText (juce::String (remain));
        }

        countInButton.repaint();
        bpmLabel.repaint();
    }

    if (getPlayheadTicks)
        gridCanvas.setPlayheadTicks (getPlayheadTicks());

    if (getPlayheadSongTicks && pattern != nullptr)
    {
        const int tpb = juce::jmax (1, pattern->ticksPerBar());
        blockCanvas.setPlayheadBars (getPlayheadSongTicks() / (double) tpb);
    }
}

inline void SeqControlPanel::GridCanvas::setPlayheadTicks (double ticks)
{
    const int col = (pattern != nullptr && ticks >= 0.0)
                        ? (int) (ticks / (double) juce::jmax (1, pattern->ticksPerStep()))
                        : -1;

    if (col == playheadColumn) return;

    // Repaint only the columns that change, not the whole grid.
    const int h = getHeight();
    if (playheadColumn >= 0) repaint (playheadColumn * stepW(), 0, stepW(), h);
    playheadColumn = col;
    if (playheadColumn >= 0) repaint (playheadColumn * stepW(), 0, stepW(), h);
}

inline void SeqControlPanel::setTimeSig (int numerator, int denominator)
{
    if (numerator <= 0 || denominator <= 0)
    {
        sigBox.setSelectedId (0, juce::dontSendNotification);
        return;
    }

    const juce::String want = juce::String (numerator) + "/" + juce::String (denominator);
    const auto choices = timeSigChoices();
    const int idx = choices.indexOf (want);

    // A signature outside the list (hand-edited session) still shows as nothing
    // selected, but the accent still follows it.
    sigBox.setSelectedId (idx >= 0 ? idx + 1 : 0, juce::dontSendNotification);
}

inline void SeqControlPanel::handleTap()
{
    tap.addTap (juce::Time::currentTimeMillis());

    // Flash the button orange, like the Rec tab's.
    tapButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF00E676));
    tapButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
    juce::Timer::callAfterDelay (120, [sp = juce::Component::SafePointer<SeqControlPanel>(this)]
    {
        if (sp != nullptr)
            sp->tapButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF001C1C));
            sp->tapButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
    });

    const double bpm = tap.getBpm();
    if (bpm > 0.0)
    {
        const double clamped = juce::jlimit (60.0, 360.0, bpm);
        setMetronomeBpm (clamped);          // immediate feedback
        if (onTempoChanged)
            onTempoChanged (clamped);       // MainComponent applies + echoes back
    }
}

inline void SeqControlPanel::rebuild()
{
    if (pattern != nullptr)
    {
        snapBox.setSelectedId ((int) pattern->snap + 1, juce::dontSendNotification);

        static const int kBarCounts[] = { 1, 2, 4, 8 };
        int barsId = 1;
        for (int i = 0; i < 4; ++i)
            if (kBarCounts[i] == pattern->bars) barsId = i + 1;
        barsBox.setSelectedId (barsId, juce::dontSendNotification);

        // The BPM label is driven by setMetronomeBpm (the live/shared tempo), not
        // by pattern->bpm, so the Rec and Seq tabs can never disagree.

        refreshMode();
    }

    resized();
    gridCanvas.repaint();
    headerCanvas.repaint();
    ruler.repaint();
}

inline void SeqControlPanel::notifyEdited()
{
    if (onEdited)
        onEdited();
}

//==============================================================================
inline void SeqControlPanel::setZoom (float z)
{
    gridZoom = juce::jlimit (kMinZoom, kMaxZoom, z);

    gridCanvas.zoom  = gridZoom;
    blockCanvas.zoom = gridZoom;
    ruler.zoom       = gridZoom;

    zoomLabel.setText (juce::String (gridZoom, 1) + "x", juce::dontSendNotification);

    resized();               // step width changed → recompute content size + scroll
    gridCanvas.repaint();
    blockCanvas.repaint();
    ruler.repaint();
}

//==============================================================================
inline void SeqControlPanel::resized()
{
    auto area = getLocalBounds();

    // Keep the grid and ruler's step width in step with the panel's zoom.
    gridCanvas.zoom  = gridZoom;
    blockCanvas.zoom = gridZoom;
    ruler.zoom       = gridZoom;
    ruler.blockView  = blockView;

    // ---- Row 1: transport + levels ----
    {
        auto bar = area.removeFromTop (kToolbarH);
        playButton.setBounds (bar.removeFromLeft (80).reduced (1));
        stopButton.setBounds (bar.removeFromLeft (78).reduced (1));
        recButton .setBounds (bar.removeFromLeft (70).reduced (1));
        bar.removeFromLeft (8);
        metronomeButton.setBounds (bar.removeFromLeft (76).reduced (1));
        bar.removeFromLeft (2);
        metronomeVolumeSlider.setBounds (bar.removeFromLeft (150).reduced (0, 6));
        bar.removeFromLeft (8);
        syncButton.setBounds (bar.removeFromLeft (50).reduced (1));
        bar.removeFromLeft (8);
        seqVolumeLabel.setBounds (bar.removeFromLeft (52).reduced (0, 5));
        bar.removeFromLeft (4);
        seqVolumeSlider.setBounds (bar.removeFromLeft (150).reduced (0, 6));
        bar.removeFromLeft (8);
        sigBox.setBounds (bar.removeFromLeft (66).reduced (1, 0));
        bar.removeFromRight (4);
        fromPadsButton.setBounds (bar.removeFromRight (84).reduced (1));
        bar.removeFromRight (4);
        clearButton.setBounds (bar.removeFromRight (60).reduced (1));
        bar.removeFromRight (4);
        eraseButton.setBounds (bar.removeFromRight (60).reduced (1));
        bar.removeFromRight (4);
        undoButton.setBounds (bar.removeFromRight (56).reduced (1));
    }

    // Breathing room under the transport row (wider gap than above it).
    area.removeFromTop (10);

    // ---- Row 2: pattern + song ----
    {
        auto bar = area.removeFromTop (kToolbarH);
        snapBox.setBounds (bar.removeFromLeft (84).reduced (1, 0));
        bar.removeFromLeft (4);
        barsBox.setBounds (bar.removeFromLeft (84).reduced (1, 0));
        bar.removeFromLeft (4);
        tapButton.setBounds (bar.removeFromLeft (46).reduced (1));
        bar.removeFromLeft (4);
        bpmLabel.setBounds (bar.removeFromLeft (66));
        bar.removeFromLeft (4);
        swingLabel.setBounds (bar.removeFromLeft (54));
        bar.removeFromLeft (4);
        tempoCombo.setBounds (bar.removeFromLeft (110).reduced (1, 0));
        bar.removeFromLeft (4);
        songMenuButton.setBounds (bar.removeFromLeft (30).reduced (1));
        bar.removeFromLeft (8);
        modeButton.setBounds (bar.removeFromLeft (74).reduced (1));
        bar.removeFromLeft (4);
        lockButton.setBounds (bar.removeFromLeft (52).reduced (1));
        bar.removeFromLeft (4);
        countInButton.setBounds (bar.removeFromLeft (48).reduced (1));
        bar.removeFromLeft (6);
        viewButton.setBounds (bar.removeFromLeft (62).reduced (1));
        bar.removeFromLeft (10);
        zoomLabel    .setBounds (bar.removeFromRight (54).reduced (0, 5));
        bar.removeFromRight (2);
        zoomInButton .setBounds (bar.removeFromRight (30).reduced (1));
        bar.removeFromRight (2);
        zoomOutButton.setBounds (bar.removeFromRight (30).reduced (1));
    }

    area.removeFromTop (4);   // same margin underneath the pattern row

    auto rulerRow = area.removeFromTop (kRulerH);
    ruler.setBounds (rulerRow.withTrimmedLeft (kHeaderW));

    headerCanvas.setBounds (area.removeFromLeft (kHeaderW));
    gridViewport.setBounds (area);

    if (pattern == nullptr)
    {
        gridCanvas.setSize (1, 1);
        return;
    }

    // Fit all 16 tracks into the height available: no vertical scrolling, and the
    // rows grow when the window does.  Reserve the horizontal scrollbar's height
    // when the pattern is wider than the viewport, so its arrival cannot push a
    // vertical scrollbar in as well.
    const int contentW = blockView ? blockCanvas.songWidth()
                                   : juce::jmax (1, gridCanvas.visibleSteps()) * stepW();
    const int sbH      = gridViewport.getScrollBarThickness();
    const int availH   = juce::jmax (1, area.getHeight())
                       - SequencerLayout::scrollbarReserve (contentW, area.getWidth(), sbH);

    // Rows keep a touch-friendly minimum height; if the 16 tracks no longer fit
    // the viewport becomes vertically scrollable (header scrolls in step with it).
    rowH = juce::jmax (kTouchRowH,
                       SequencerLayout::rowHeightFor (availH, SeqPattern::kTracks, kMinRowH));

    gridCanvas.rowH   = rowH;
    blockCanvas.rowH  = rowH;
    headerCanvas.rowH = rowH;

    gridCanvas.setSize  (juce::jmax (1, gridCanvas.visibleSteps()) * stepW(), SeqPattern::kTracks * rowH);
    blockCanvas.setSize (blockCanvas.songWidth(), SeqPattern::kTracks * rowH);
    headerCanvas.repaint();
    gridCanvas.repaint();
    blockCanvas.repaint();
}

inline void SeqControlPanel::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xFF001C1C));
}

//==============================================================================
// GridCanvas
//==============================================================================
inline int SeqControlPanel::GridCanvas::stepAt (int x) const
{
    if (pattern == nullptr || x < 0) return -1;
    const int s = x / stepW();
    return (s >= 0 && s < pattern->totalSteps()) ? s : -1;
}

inline int SeqControlPanel::GridCanvas::rowAt (int y) const
{
    if (y < 0) return -1;
    const int r = y / juce::jmax (1, rowH);
    return (r >= 0 && r < SeqPattern::kTracks) ? r : -1;
}

inline void SeqControlPanel::GridCanvas::paint (juce::Graphics& g)
{
    if (pattern == nullptr) return;

    const int steps  = pattern->totalSteps();
    const int shown  = juce::jmax (steps, visibleSteps());
    const int tps    = juce::jmax (1, pattern->ticksPerStep());
    const int spb    = juce::jmax (1, pattern->stepsPerBar());
    const int sw     = stepW();
    const int width  = shown * sw;
    const int loopW  = steps * sw;
    const int height = SeqPattern::kTracks * rowH;

    g.fillAll (juce::Colour (0xFF021A1A));

    // Row backgrounds (alternating richBlack/darkGreen) + hit cells.
    for (int r = 0; r < SeqPattern::kTracks; ++r)
    {
        const int y = r * rowH;
        g.setColour ((r % 2) ? juce::Colour (0xFF001C1C) : juce::Colour (0xFF021A1A));
        g.fillRect (0, y, loopW, rowH);

        // Dimmed overhang: hits kept here are stored but outside the loop.
        if (shown > steps)
        {
            g.setColour (juce::Colour (0xFF021A1A));
            g.fillRect (loopW, y, width - loopW, rowH);
        }

        const auto& tr = pattern->tracks[r];
        for (const auto& h : tr.hits)
        {
            if (h.tick < 0) continue;

            // A hit is drawn as a bar from its note-on to its note-off.  The gate
            // is stored in ticks; 0 means "one step" (the pre-gate default), so a
            // freshly clicked hit still reads as a single cell.
            const float pxPerTick = (float) sw / (float) tps;
            const int   gateTicks = (h.gate > 0) ? h.gate : tps;
            const float startX    = (float) h.tick * pxPerTick;
            const float endX      = (float) (h.tick + gateTicks) * pxPerTick;

            if (endX <= 0.0f || startX >= (float) width) continue;

            const float v = juce::jlimit (0.0f, 1.0f, h.velocity);
            const float bright = 0.35f + 0.65f * v;
            auto col = juce::Colour (0xFF00E676).withMultipliedBrightness (bright);
            if (tr.mute) col = col.withSaturation (0.15f);

            const float drawStart = juce::jmax (0.0f, startX);
            const float drawEnd   = juce::jmin ((float) width, endX);
            const float barLeft   = drawStart + 1.0f;
            const float barRight  = drawEnd   - 1.0f;
            if (barRight - barLeft < 1.0f) continue;

            const bool insideLoop = startX < (float) loopW;

            if (insideLoop)
            {
                // Bright head = the note-on step; dimmer tail = the held length.
                const float headRight = juce::jmin (barRight,
                                                    drawStart + (float) sw - 1.0f);

                g.setColour (col);
                g.fillRoundedRectangle (juce::Rectangle<float> (barLeft, (float) (y + 1),
                                                                headRight - barLeft, (float) (rowH - 2)),
                                        2.0f);

                if (headRight < barRight)
                {
                    g.setColour (col.withAlpha (0.55f));
                    g.fillRoundedRectangle (juce::Rectangle<float> (headRight, (float) (y + 1),
                                                                    barRight - headRight, (float) (rowH - 2)),
                                            2.0f);
                }
            }
            else
            {
                // Outside the loop: hollow and dim, so it cannot be mistaken for a
                // note that is playing.  Switching the signature back revives it.
                g.setColour (col.withAlpha (0.28f));
                g.fillRoundedRectangle (juce::Rectangle<float> (barLeft, (float) (y + 1),
                                                                barRight - barLeft, (float) (rowH - 2)),
                                        2.0f);
                g.setColour (col.withAlpha (0.70f));
                g.drawRoundedRectangle (juce::Rectangle<float> (barLeft, (float) (y + 1),
                                                                barRight - barLeft, (float) (rowH - 2)),
                                        2.0f, 1.0f);
            }
        }
    }

    // Vertical lines: bar (bright), beat (medium).
    for (int s = 0; s <= shown; ++s)
    {
        const int x = s * sw;
        const bool isBar  = (s % spb) == 0;
        const bool isBeat = (s % juce::jmax (1, spb / 4)) == 0;

        if (s > steps)        g.setColour (juce::Colour (0x4000E676));
        else if (isBar)       g.setColour (juce::Colour (0x6600E676));
        else if (isBeat)      g.setColour (juce::Colour (0x4000E676));
        else                  g.setColour (juce::Colour (0x2600E676));

        g.drawVerticalLine (x, 0.0f, (float) height);
    }

    // The loop end — the boundary those dimmed notes sit beyond.
    if (shown > steps)
    {
        g.setColour (juce::Colour (0xFF00E676));
        g.fillRect (loopW - 1, 0, 2, height);
    }

    // Horizontal row separators.
    g.setColour (juce::Colour (0x4000E676));
    for (int r = 1; r < SeqPattern::kTracks; ++r)
        g.drawHorizontalLine (r * rowH, 0.0f, (float) width);

    // Playhead column (drawn last so it reads over the cells).
    if (playheadColumn >= 0 && playheadColumn < steps)
    {
        const int x = playheadColumn * sw;
        g.setColour (juce::Colour (0x3300E676));
        g.fillRect (x, 0, sw, height);
        g.setColour (juce::Colour (0xCC00E676));
        g.drawVerticalLine (x, 0.0f, (float) height);
    }
}

inline void SeqControlPanel::GridCanvas::mouseDown (const juce::MouseEvent& e)
{
    if (pattern == nullptr) return;

    const int row  = rowAt (e.y);
    const int step = stepAt (e.x);
    if (row < 0 || step < 0) return;

    // Preview the step being touched.  Locked means silent as well as read-only,
    // so a performance cannot be disturbed by a stray click.
    if (! pattern->locked && onAudition)
    {
        auditionRow = row;
        onAudition (row);
    }

    const int tps       = juce::jmax (1, pattern->ticksPerStep());
    const int tick0     = step * tps;
    const int clickTick = (int) std::llround ((double) e.x * (double) tps / (double) stepW());

    auto& hits = pattern->tracks[row].hits;
    auto it = hitAt (row, clickTick);

    if (! editable) return;   // Live mode, or Locked: the pattern is read-only

    if (e.mods.isPopupMenu())
    {
        // Right-click deletes outright -- no deferral, since a double right-click
        // means nothing here.
        if (it != hits.end())
            hits.erase (it);
        repaint();
        if (onEdited) onEdited();
        return;
    }

    if (it != hits.end())
    {
        // Pressing an existing hit arms a velocity drag (vertical) and an
        // attack/release drag (horizontal).  The half of the bar touched decides
        // which edge moves.  It is only erased if the press turns out to be a
        // plain click (see mouseUp).
        const int gateTicks = (it->gate > 0) ? it->gate : tps;
        const int endTick   = it->tick + gateTicks;

        const float pxPerTick = (float) stepW() / (float) tps;
        const float startPx   = (float) it->tick * pxPerTick;
        const float endPx     = (float) endTick  * pxPerTick;

        pressRow      = row;
        pressHitIndex = (int) (it - hits.begin());
        pressTick     = it->tick;
        pressEndTick  = endTick;
        pressVel      = it->velocity;
        pressX        = e.getPosition().x;
        pressY        = e.getPosition().y;
        velDragging   = false;
        edgeDragging  = false;
        dragStartEdge = (float) e.getPosition().x < (startPx + endPx) * 0.5f;
        return;
    }

    hits.push_back ({ tick0, SequencerVelocity::kDefault });
    std::sort (hits.begin(), hits.end(),
               [] (const SeqHit& a, const SeqHit& b) { return a.tick < b.tick; });

    repaint();
    if (onEdited) onEdited();
}

//==============================================================================
inline std::vector<SeqHit>::iterator SeqControlPanel::GridCanvas::findHit (int row, int tick)
{
    auto& hits = pattern->tracks[row].hits;
    return std::find_if (hits.begin(), hits.end(),
                         [tick] (const SeqHit& h) { return h.tick == tick; });
}

// Find the hit whose bar covers `tick` -- a hit's bar runs from its note-on to its
// note-off, so clicking anywhere on a multi-step note selects it (not just the
// first step, which is where the note-on lives).
inline std::vector<SeqHit>::iterator SeqControlPanel::GridCanvas::hitAt (int row, int tick)
{
    auto& hits = pattern->tracks[row].hits;
    const int tps = juce::jmax (1, pattern->ticksPerStep());

    return std::find_if (hits.begin(), hits.end(), [tick, tps] (const SeqHit& h)
    {
        const int gate = (h.gate > 0) ? h.gate : tps;
        return tick >= h.tick && tick < h.tick + gate;
    });
}

inline void SeqControlPanel::GridCanvas::mouseDrag (const juce::MouseEvent& e)
{
    if (pattern == nullptr || pressRow < 0 || ! editable) return;

    const int dy = pressY - e.getPosition().y;
    const int dx = e.getPosition().x - pressX;

    // A few pixels of slack, so the wobble inside a double-click is not a drag.
    if (! velDragging  && std::abs (dy) >= 3) velDragging  = true;
    if (! edgeDragging && std::abs (dx) >= 3) edgeDragging = true;

    if (! velDragging && ! edgeDragging) return;

    // Cancel any pending erase: this press is an edit, not a click.
    pendingRemoveRow = -1;

    auto& hits = pattern->tracks[pressRow].hits;
    if (pressHitIndex < 0 || pressHitIndex >= (int) hits.size()) return;
    auto& hit = hits[(size_t) pressHitIndex];

    if (velDragging)
        hit.velocity = SequencerVelocity::fromDrag (pressVel, dy, e.mods.isShiftDown());

    if (edgeDragging)
    {
        // Horizontal drag moves one edge.  Grid snap rounds the moving edge to a
        // step boundary; Free mode leaves it raw.  The note can never collapse to
        // zero length: it keeps at least one step (grid) / one tick (Free).
        const int    tps        = juce::jmax (1, pattern->ticksPerStep());
        const double deltaSteps = (double) dx / (double) stepW();
        const int    minGate    = (pattern->snap != SeqSnap::Free) ? tps : 1;
        const int    maxGate    = juce::jmax (minGate, pattern->totalTicks());

        if (dragStartEdge)
        {
            // Attack: move the note-on, keep the note-off fixed.
            int start = (int) std::llround ((double) pressTick + deltaSteps * (double) tps);
            if (pattern->snap != SeqSnap::Free)
                start = pattern->snapTick (start);

            start   = juce::jlimit (0, juce::jmax (0, pressEndTick - minGate), start);
            hit.tick = start;
            hit.gate = pressEndTick - start;
        }
        else
        {
            // Release: move the note-off, keep the note-on fixed.
            int end = (int) std::llround ((double) pressEndTick + deltaSteps * (double) tps);
            if (pattern->snap != SeqSnap::Free)
                end = pattern->snapTick (end);

            end      = juce::jlimit (pressTick + minGate, pressTick + maxGate, end);
            hit.gate = end - pressTick;
        }
    }

    repaint();
    if (onEdited) onEdited();
}

inline void SeqControlPanel::GridCanvas::mouseUp (const juce::MouseEvent& e)
{
    juce::ignoreUnused (e);

    // End the preview at the moment the mouse is released.
    if (auditionRow >= 0)
    {
        if (onAuditionEnd) onAuditionEnd (auditionRow);
        auditionRow = -1;
    }

    if (pattern == nullptr || pressRow < 0)
    {
        pressRow = -1;
        return;
    }

    if (! velDragging && ! edgeDragging)
    {
        // A single tap on an existing hit leaves it alone.  A second quick tap on
        // the same cell deletes it; dragging (velocity / attack / release edit) is
        // handled above.
        const auto now = juce::Time::currentTimeMillis();
        const auto timeout = (juce::int64) juce::jmax (250, juce::MouseEvent::getDoubleClickTimeout());

        const bool doubleTap = (pressRow == lastTapRow
                                && pressTick == lastTapTick
                                && lastTapMs > 0
                                && now - lastTapMs < timeout);

        if (doubleTap)
        {
            auto it = findHit (pressRow, pressTick);
            if (it != pattern->tracks[pressRow].hits.end())
            {
                pattern->tracks[pressRow].hits.erase (it);
                repaint();
                if (onEdited) onEdited();
            }
            lastTapRow  = -1;
            lastTapTick = -1;
            lastTapMs   = 0;
        }
        else
        {
            lastTapRow  = pressRow;
            lastTapTick = pressTick;
            lastTapMs   = now;
        }
    }
    else
    {
        // An attack edit moved the note-on, so re-sort by tick to keep the track
        // ordered (the hit was tracked by index during the drag, so this runs on
        // release only, once the drag is over).
        if (edgeDragging && dragStartEdge && pressRow >= 0)
        {
            auto& hs = pattern->tracks[pressRow].hits;
            std::sort (hs.begin(), hs.end(),
                       [] (const SeqHit& a, const SeqHit& b) { return a.tick < b.tick; });
        }

        lastTapRow  = -1;
        lastTapTick = -1;
        lastTapMs   = 0;
    }

    pendingRemoveRow  = -1;
    pendingRemoveTick = -1;

    pressRow      = -1;
    pressHitIndex = -1;
    velDragging   = false;
    edgeDragging  = false;
    dragStartEdge = false;
}

inline void SeqControlPanel::GridCanvas::timerCallback()
{
    stopTimer();

    if (pattern == nullptr || pendingRemoveRow < 0) return;

    auto it = findHit (pendingRemoveRow, pendingRemoveTick);
    if (it != pattern->tracks[pendingRemoveRow].hits.end())
    {
        pattern->tracks[pendingRemoveRow].hits.erase (it);
        repaint();
        if (onEdited) onEdited();
    }

    pendingRemoveRow  = -1;
    pendingRemoveTick = -1;
}

inline void SeqControlPanel::GridCanvas::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (pattern == nullptr || ! editable) return;

    // Desktop double-click: delete the hit.  On touch the same gesture is
    // detected in mouseUp (see above), so whichever arrives first wins.
    stopTimer();
    pendingRemoveRow  = -1;
    pendingRemoveTick = -1;

    const int row  = rowAt (e.y);
    const int step = stepAt (e.x);
    if (row < 0 || step < 0) return;

    const int tps       = juce::jmax (1, pattern->ticksPerStep());
    const int clickTick = (int) std::llround ((double) e.x * (double) tps / (double) stepW());

    auto& hits = pattern->tracks[row].hits;
    auto it = hitAt (row, clickTick);
    if (it == hits.end()) return;

    hits.erase (it);

    repaint();
    if (onEdited) onEdited();
}

//==============================================================================
// HeaderCanvas
//==============================================================================
inline int SeqControlPanel::HeaderCanvas::rowAt (int y) const
{
    const int r = (y + scrollY) / rowH;
    return (r >= 0 && r < SeqPattern::kTracks) ? r : -1;
}

inline void SeqControlPanel::HeaderCanvas::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xFF021A1A));
    if (pattern == nullptr) return;

    const int w = getWidth();
    const auto nameFont = juce::Font (juce::FontOptions (9.5f));
    const auto numFont  = juce::Font (juce::FontOptions (9.5f, juce::Font::bold));

    for (int r = 0; r < SeqPattern::kTracks; ++r)
    {
        const int y = r * rowH - scrollY;
        if (y + rowH < 0 || y > getHeight()) continue;

        const auto& tr = pattern->tracks[r];
        const bool selectedRow = false;

        g.setColour ((r % 2) ? juce::Colour (0xFF001C1C) : juce::Colour (0xFF021A1A));
        g.fillRect (0, y, w, rowH);

        // Number
        g.setColour (juce::Colour (0xFFF5F9F8));
        g.setFont (numFont);
        g.drawText (juce::String (r + 1),
                    juce::Rectangle<int> (0, y, kNumW, rowH),
                    juce::Justification::centred, false);

        // Sample name — captured if present, otherwise the live pad (dimmed).
        juce::String name = tr.sound.name();
        bool captured = tr.sound.hasSound;
        if (name.isEmpty() && pads != nullptr)
            name = pads[r].sampleFilePath.isEmpty()
                       ? juce::String{}
                       : juce::File (pads[r].sampleFilePath).getFileName();

        // Per-track blocks: show a compact count tag so a track with arrangement
        // blocks is obvious at a glance.
        juce::String clipTag;
        const bool hasBlocks = ! tr.blocks.empty();
        if (hasBlocks)
        {
            const int tpb = juce::jmax (1, pattern->ticksPerBar());
            int totalBars = 0;
            for (const auto& b : tr.blocks)
            {
                const int lengthTks = b.lengthTick > 0 ? b.lengthTick : pattern->totalTicks();
                totalBars += lengthTks * b.loopCount / tpb;
            }
            clipTag = "  [x" + juce::String (tr.blocks.size()) + " " + juce::String (totalBars) + "b]";
        }

        const int nameW = w - kNumW - kVolW - kPanW - kSoloW - kMuteW - kMenuW;

        // A captured track owns its sound (independent).  `linked` is the special
        // case: an edit session is currently open against a pad, so flag it.
        const bool editing = captured && tr.sound.linked;

        if (editing)
        {
            g.setColour (juce::Colour (0xFF00E676));
            g.fillRect (kNumW - 3, y + 2, 2, rowH - 4);
        }

        if (hasBlocks)
        {
            g.setColour (juce::Colour (0xFF00E676));   // orange tick for arrangement blocks
            g.fillRect (kNumW - 1, y + 2, 2, rowH - 4);
        }

        g.setColour (editing ? juce::Colour (0xFF00E676)
                             : (captured ? juce::Colour (0xFFF5F9F8) : juce::Colour (0xBFF5F9F8)));
        g.setFont (nameFont);
        g.drawText ((name.isEmpty() ? juce::String ("-") : name) + clipTag,
                    juce::Rectangle<int> (kNumW, y, nameW - 2, rowH),
                    juce::Justification::centredLeft, true);

        // Volume (drag to adjust)
        const int volX = w - kVolW - kPanW - kSoloW - kMuteW - kMenuW;
        g.setColour (juce::Colour (0xFF001C1C));
        g.fillRect (volX + 1, y + 2, kVolW - 4, rowH - 4);
        g.setColour (tr.volume >= 0.999f ? juce::Colour (0xFFF5F9F8) : juce::Colour (0xFF00E676));
        g.setFont (nameFont);
        g.drawText (juce::String (juce::roundToInt (tr.volume * 100.0f)) + "%",
                    juce::Rectangle<int> (volX, y, kVolW, rowH),
                    juce::Justification::centred, false);

        // Pan (drag up/down to adjust; double-click to centre)
        const int panX = w - kPanW - kSoloW - kMuteW - kMenuW;
        g.setColour (juce::Colour (0xFF001C1C));
        g.fillRect (panX + 1, y + 2, kPanW - 4, rowH - 4);
        g.setColour (tr.pan == 0.0f ? juce::Colour (0xFFF5F9F8)
                                    : juce::Colour (0xFF00E676));
        g.setFont (nameFont);
        {
            juce::String panLabel = "C";
            if (tr.pan < 0.0f)      panLabel = "L" + juce::String (juce::roundToInt (-tr.pan * 100.0f));
            else if (tr.pan > 0.0f) panLabel = "R" + juce::String (juce::roundToInt ( tr.pan * 100.0f));

            g.drawText (panLabel, juce::Rectangle<int> (panX, y, kPanW, rowH),
                        juce::Justification::centred, false);
        }

        // Solo
        const int soloX = w - kSoloW - kMuteW - kMenuW;
        g.setColour (tr.solo ? juce::Colour (0xFF00E676) : juce::Colour (0xFF001C1C));
        g.fillRect (soloX + 1, y + 2, kSoloW - 3, rowH - 4);
        g.setColour (tr.solo ? juce::Colour (0xFF021A1A) : juce::Colour (0xFFF5F9F8));
        g.setFont (nameFont);
        g.drawText ("S", juce::Rectangle<int> (soloX, y, kSoloW, rowH),
                    juce::Justification::centred, false);

        // Mute
        const int muteX = w - kMuteW - kMenuW;
        g.setColour (tr.mute ? juce::Colour (0xFF00E676) : juce::Colour (0xFF001C1C));
        g.fillRect (muteX + 1, y + 2, kMuteW - 3, rowH - 4);
        g.setColour (tr.mute ? juce::Colour (0xFF021A1A) : juce::Colour (0xFFF5F9F8));
        g.setFont (nameFont);
        g.drawText ("M", juce::Rectangle<int> (muteX, y, kMuteW, rowH),
                    juce::Justification::centred, false);

        // Per-row options ("O") — opens the track context menu with one tap.
        const int menuX = w - kMenuW;
        g.setColour (juce::Colour (0xFF001C1C));
        g.fillRect (menuX + 1, y + 2, kMenuW - 3, rowH - 4);
        g.setColour (juce::Colour (0xFFF5F9F8));
        g.setFont (nameFont);
        g.drawText ("O", juce::Rectangle<int> (menuX, y, kMenuW, rowH),
                    juce::Justification::centred, false);

        g.setColour (juce::Colour (0x4000E676));
        g.drawHorizontalLine (y + rowH - 1, 0.0f, (float) w);
    }
}

inline void SeqControlPanel::HeaderCanvas::mouseDown (const juce::MouseEvent& e)
{
    if (pattern == nullptr) return;

    const int row = rowAt (e.y);
    if (row < 0) return;

    const int w = getWidth();
    const int volX  = w - kVolW - kPanW - kSoloW - kMuteW - kMenuW;
    const int panX  = w - kPanW - kSoloW - kMuteW - kMenuW;
    const int soloX = w - kSoloW - kMuteW - kMenuW;
    const int muteX = w - kMuteW - kMenuW;
    const int menuX = w - kMenuW;

    // Right-click anywhere on the row: detach, re-link, update, load, clear.
    if (e.mods.isPopupMenu())
    {
        if (onTrackMenu) onTrackMenu (row, e.getScreenX(), e.getScreenY());
        return;
    }

    // Per-row "⋯" button — open the same menu with a single touch.
    if (e.x >= menuX)
    {
        if (onTrackMenu) onTrackMenu (row, e.getScreenX(), e.getScreenY());
        return;
    }

    if (e.x >= muteX)
    {
        pattern->tracks[row].mute = ! pattern->tracks[row].mute;
        repaint();
        if (onEdited) onEdited();
        return;
    }

    if (e.x >= soloX)
    {
        pattern->tracks[row].solo = ! pattern->tracks[row].solo;
        repaint();
        if (onEdited) onEdited();
        return;
    }

    if (e.x >= panX)
    {
        dragRow      = row;
        dragStartPan = pattern->tracks[row].pan;
        dragStartY   = e.getPosition().y;
        panDrag      = true;
        return;
    }

    if (e.x >= volX)
    {
        dragRow      = row;
        dragStartVol = pattern->tracks[row].volume;
        dragStartY   = e.getPosition().y;
        return;
    }

    // Number / name area: preview the track without touching the pattern.
    if (! pattern->locked && onAudition)
    {
        auditionRow = row;
        onAudition (row);
    }
}

inline void SeqControlPanel::HeaderCanvas::mouseMove (const juce::MouseEvent& e)
{
    const int w = getWidth();

    if (e.x >= w - kMenuW)
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    else if (e.x >= w - kMenuW - kMuteW)
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    else if (e.x >= w - kMenuW - kMuteW - kSoloW)
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    else if (e.x >= w - kMenuW - kMuteW - kSoloW - kPanW)
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    else if (e.x >= w - kMenuW - kMuteW - kSoloW - kPanW - kVolW)
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    else
        setMouseCursor (juce::MouseCursor::NormalCursor);
}

inline void SeqControlPanel::HeaderCanvas::mouseDrag (const juce::MouseEvent& e)
{
    if (pattern == nullptr || dragRow < 0) return;

    const int dy = dragStartY - e.getPosition().y;

    // Ignore the first pixel or two, so the wobble inside a double-click cannot
    // drag the level before the reset lands.
    if (! dragging && std::abs (dy) < 3) return;
    dragging = true;

    // Vertical drag.  200 px of travel spans the full range.
    if (panDrag)
    {
        // Up = pan right, down = pan left.
        const float delta = (float) dy / 200.0f;
        pattern->tracks[dragRow].pan = juce::jlimit (-1.0f, 1.0f, dragStartPan + delta);
    }
    else
    {
        const float delta = (float) dy / 200.0f;
        pattern->tracks[dragRow].volume = juce::jlimit (0.0f, 1.0f, dragStartVol + delta);
    }

    repaint();
    if (onEdited) onEdited();
}

inline void SeqControlPanel::HeaderCanvas::mouseUp (const juce::MouseEvent&)
{
    if (auditionRow >= 0)
    {
        if (onAuditionEnd) onAuditionEnd (auditionRow);
        auditionRow = -1;
    }

    dragRow  = -1;
    dragging = false;
    panDrag  = false;
}

inline void SeqControlPanel::HeaderCanvas::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (pattern == nullptr) return;

    const int row = rowAt (e.y);
    if (row < 0) return;

    const int volX  = getWidth() - kVolW - kPanW - kSoloW - kMuteW - kMenuW;
    const int panX  = getWidth() - kPanW - kSoloW - kMuteW - kMenuW;
    const int soloX = getWidth() - kSoloW - kMuteW - kMenuW;

    if (e.x >= panX && e.x < soloX)
        pattern->tracks[row].pan = 0.0f;
    else if (e.x >= volX && e.x < panX)
        pattern->tracks[row].volume = 1.0f;
    else
        return;

    repaint();
    if (onEdited) onEdited();
}

//==============================================================================
// Ruler
//==============================================================================
inline void SeqControlPanel::Ruler::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xFF021A1A));
    if (pattern == nullptr) return;

    const auto font = juce::Font (juce::FontOptions (9.0f, juce::Font::bold));

    if (blockView)
    {
        // Bar labels for the arrangement timeline.
        const int bw = barW();
        const int tpb = juce::jmax (1, pattern->ticksPerBar());
        const int bars = juce::jmax (1, pattern->songLengthTicks() / tpb);

        for (int b = 0; b < bars; ++b)
        {
            const int x = b * bw - scrollX;
            if (x + bw < 0 || x > getWidth()) continue;

            g.setColour (juce::Colour (0xFFF5F9F8));
            g.drawText (juce::String (b + 1),
                        juce::Rectangle<int> (x + 2, 0, bw * 2, kRulerH),
                        juce::Justification::centredLeft, false);
        }

        g.setColour (juce::Colour (0xFF001C1C));
        g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());
        return;
    }

    const int steps = pattern->totalSteps();
    const int shown = juce::jmax (steps, juce::jmin (pattern->displaySteps(),
                                                     steps + kMaxGhostSteps));
    const int spb   = juce::jmax (1, pattern->stepsPerBar());
    const int spBeat = juce::jmax (1, spb / 4);
    const int sw    = stepW();

    // Overhang: stored notes that sit beyond the loop after a signature change.
    if (shown > steps)
    {
        const int x0 = steps * sw - scrollX;
        const int w  = (shown - steps) * sw;

        g.setColour (juce::Colour (0xFF001C1C));
        g.fillRect (x0, 0, w, kRulerH);

        g.setColour (juce::Colour (0xFF00E676));
        g.fillRect (x0 - 1, 0, 2, kRulerH);

        g.setColour (juce::Colour (0xFF00E676));
        g.drawText ("outside loop (" + juce::String (pattern->hitsPastLoop()) + ")",
                    juce::Rectangle<int> (x0 + 4, 0, juce::jmax (1, w - 4), kRulerH),
                    juce::Justification::centredLeft, false);
    }

    for (int s = 0; s < shown; ++s)
    {
        const int x = s * sw - scrollX;
        if (x + sw < 0 || x > getWidth()) continue;

        if (s % spb == 0)
        {
            g.setColour (juce::Colour (0xFFF5F9F8));
            g.drawText (juce::String (s / spb + 1),
                        juce::Rectangle<int> (x + 2, 0, sw * 2, kRulerH),
                        juce::Justification::centredLeft, false);
        }
        else if (s % spBeat == 0)
        {
            g.setColour (juce::Colour (0x6600E676));
            g.fillRect (x, kRulerH - 4, 1, 4);
        }
    }

    g.setColour (juce::Colour (0xFF001C1C));
    g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());
}
