# Hex View implementation handoff

Current code reference: `dev` branch, commit `c6eef3d`.  
This is a JUCE/C++ app — there is **no CSS/SCSS/Tailwind/styled-components**. Layout is absolute positioning in C++.

---

## 1. Theme & Tokens

### `src/Theme.h` — full file

```cpp
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// The sampler now uses one unified dark-green theme.  The old UiTheme enum is
// kept only so existing settings files and the theme menu remain readable; all
// values resolve to the same palette.
enum class UiTheme { Dark = 0, Green, Amber, Cyan, White };

struct ThemePalette
{
    juce::Colour background, card, cardBorder, padBackground;
    juce::Colour text, dimText, outline, accent;
    juce::Colour waveBackground, waveBorder, waveRulerBackground, waveRulerText, waveLine, waveLoading;
    juce::Colour traceEdge, traceCentre, crosshair, rulerLabel;
};

struct Theme
{
    static inline UiTheme current = UiTheme::Dark;

    // ── Strict palette tokens ────────────────────────────────────────────────
    static juce::Colour richBlack()       { return juce::Colour (0xFF021A1A); }
    static juce::Colour darkGreen()       { return juce::Colour (0xFF001C1C); }
    static juce::Colour bangladGreen()    { return juce::Colour (0xFF00E676); }
    static juce::Colour antiFlashWhite()  { return juce::Colour (0xFFF5F9F8); }
    static juce::Colour mutedGreen (float alpha = 0.25f)
    {
        return bangladGreen().withAlpha (alpha);
    }
    static juce::Colour warningRed()      { return juce::Colour (0xFFD9534F); }

    // Exclusive pad interaction states (pink/fuchsia RESERVED for pads only).
    static juce::Colour padIdleFill()      { return darkGreen(); }
    static juce::Colour padIdleBorder()    { return mutedGreen (0.25f); }
    static juce::Colour padIdleText()      { return antiFlashWhite().withAlpha (0.75f); }
    static juce::Colour padSelectedFill()  { return juce::Colour (0xFFE86CE6); }
    static juce::Colour padSelectedBorder(){ return antiFlashWhite(); }
    static juce::Colour padSelectedText()  { return richBlack(); }
    static juce::Colour padHitFill()       { return juce::Colour (0xFFFF00FF); }
    static juce::Colour padHitBorder()     { return antiFlashWhite(); }
    static juce::Colour padHitText()       { return antiFlashWhite(); }
    static juce::Colour padTriggeredFill() { return padHitFill(); }

    // The theme is always the unified green skin.
    static bool isTerminal() { return true; }

    static juce::Colour c (juce::uint32 argb) { return juce::Colour (argb); }

    static ThemePalette make (juce::uint32 bg, juce::uint32 card, juce::uint32 border, juce::uint32 pad,
                              juce::uint32 text, juce::uint32 dim, juce::uint32 outline, juce::uint32 accent,
                              juce::uint32 waveBg, juce::uint32 waveBorder, juce::uint32 rulerBg,
                              juce::uint32 rulerText, juce::uint32 waveLine, juce::uint32 waveLoading,
                              juce::uint32 traceEdge, juce::uint32 traceCentre,
                              juce::uint32 crosshair, juce::uint32 rulerLabel)
    {
        ThemePalette p;
        p.background          = c (bg);
        p.card                = c (card);
        p.cardBorder          = c (border);
        p.padBackground       = c (pad);
        p.text                = c (text);
        p.dimText             = c (dim);
        p.outline             = c (outline);
        p.accent              = c (accent);
        p.waveBackground      = c (waveBg);
        p.waveBorder          = c (waveBorder);
        p.waveRulerBackground = c (rulerBg);
        p.waveRulerText       = c (rulerText);
        p.waveLine            = c (waveLine);
        p.waveLoading         = c (waveLoading);
        p.traceEdge           = c (traceEdge);
        p.traceCentre         = c (traceCentre);
        p.crosshair           = c (crosshair);
        p.rulerLabel          = c (rulerLabel);
        return p;
    }

    static const ThemePalette& palette()
    {
        static const ThemePalette unified = make (
            0xFF021A1A, 0xFF001C1C, 0x6600E676, 0xFF021A1A,
            0xFFF5F9F8, 0xA6F5F9F8, 0x6600E676, 0xFF00E676,
            0xFF021A1A, 0x6600E676, 0xFF001C1C, 0xBFF5F9F8,
            0xFF00E676, 0xFF001C1C, 0xFF00E676, 0xFF00E676,
            0xBFF5F9F8, 0xBFF5F9F8);
        return unified;
    }

    static juce::Colour background()          { return palette().background; }
    static juce::Colour card()                { return palette().card; }
    static juce::Colour cardBorder()          { return palette().cardBorder; }
    static juce::Colour padBackground()       { return palette().padBackground; }
    static juce::Colour text()                { return palette().text; }
    static juce::Colour dimText()             { return palette().dimText; }
    static juce::Colour outline()             { return palette().outline; }
    static juce::Colour accent()              { return palette().accent; }

    static juce::Colour phosphor()            { return accent(); }
    static juce::Colour phosphorInactive()    { return darkGreen(); }

    static juce::Colour waveBackground()      { return palette().waveBackground; }
    static juce::Colour waveBorder()          { return palette().waveBorder; }
    static juce::Colour waveRulerBackground() { return palette().waveRulerBackground; }
    static juce::Colour waveRulerText()       { return palette().waveRulerText; }
    static juce::Colour waveLine()            { return palette().waveLine; }
    static juce::Colour waveLoading()         { return palette().waveLoading; }

    static juce::Colour traceEdge()           { return palette().traceEdge; }
    static juce::Colour traceCentre()         { return palette().traceCentre; }
    static juce::Colour crosshair()           { return palette().crosshair; }
    static juce::Colour rulerLabel()          { return palette().rulerLabel; }

    static juce::Colour gridLine (bool major)
    {
        return bangladGreen().withAlpha (major ? 0.40f : 0.25f);
    }

    static juce::Colour tickColour (bool major)
    {
        return major ? antiFlashWhite() : antiFlashWhite().withAlpha (0.50f);
    }
};

//==============================================================================
// Global LookAndFeel defaults so menus, dialogs, combo popups, text editors and
// scrollbars also use the unified dark-green palette.
//==============================================================================
class JaibaLookAndFeel : public juce::LookAndFeel_V4
{
public:
    JaibaLookAndFeel()
    {
        setColour (juce::PopupMenu::backgroundColourId,             Theme::darkGreen());
        setColour (juce::PopupMenu::textColourId,                   Theme::antiFlashWhite());
        setColour (juce::PopupMenu::headerTextColourId,             Theme::antiFlashWhite());
        setColour (juce::PopupMenu::highlightedBackgroundColourId,  Theme::bangladGreen());
        setColour (juce::PopupMenu::highlightedTextColourId,        Theme::richBlack());

        setColour (juce::AlertWindow::backgroundColourId,           Theme::darkGreen());
        setColour (juce::AlertWindow::textColourId,                 Theme::antiFlashWhite());
        setColour (juce::AlertWindow::outlineColourId,              Theme::mutedGreen (0.40f));

        setColour (juce::TextButton::buttonColourId,                Theme::darkGreen());
        setColour (juce::TextButton::buttonOnColourId,              Theme::bangladGreen());
        setColour (juce::TextButton::textColourOffId,               Theme::antiFlashWhite());
        setColour (juce::TextButton::textColourOnId,                Theme::richBlack());

        setColour (juce::ComboBox::backgroundColourId,              Theme::darkGreen());
        setColour (juce::ComboBox::textColourId,                    Theme::antiFlashWhite());
        setColour (juce::ComboBox::outlineColourId,                 Theme::mutedGreen (0.40f));
        setColour (juce::ComboBox::arrowColourId,                   Theme::bangladGreen());
        setColour (juce::ComboBox::buttonColourId,                  Theme::darkGreen());

        setColour (juce::ListBox::backgroundColourId,               Theme::richBlack());
        setColour (juce::ListBox::outlineColourId,                  Theme::mutedGreen (0.40f));
        setColour (juce::ListBox::textColourId,                     Theme::antiFlashWhite());

        setColour (juce::TextEditor::backgroundColourId,            Theme::darkGreen());
        setColour (juce::TextEditor::textColourId,                  Theme::antiFlashWhite());
        setColour (juce::TextEditor::outlineColourId,               Theme::mutedGreen (0.40f));
        setColour (juce::TextEditor::focusedOutlineColourId,        Theme::bangladGreen());
        setColour (juce::TextEditor::highlightColourId,             Theme::bangladGreen().withAlpha (0.35f));
        setColour (juce::TextEditor::highlightedTextColourId,       Theme::antiFlashWhite());
        setColour (juce::CaretComponent::caretColourId,             Theme::antiFlashWhite());

        setColour (juce::ScrollBar::backgroundColourId,             Theme::richBlack());
        setColour (juce::ScrollBar::trackColourId,                  Theme::darkGreen());
        setColour (juce::ScrollBar::thumbColourId,                  Theme::bangladGreen());

        setColour (juce::DocumentWindow::backgroundColourId,        Theme::richBlack());
        setColour (juce::ResizableWindow::backgroundColourId,       Theme::richBlack());
        setColour (juce::TooltipWindow::backgroundColourId,         Theme::darkGreen());
        setColour (juce::TooltipWindow::textColourId,               Theme::antiFlashWhite());
        setColour (juce::TooltipWindow::outlineColourId,            Theme::mutedGreen (0.40f));
    }
};
```

Install once in `src/Main.cpp`:

```cpp
juce::LookAndFeel::setDefaultLookAndFeel (&themeLaf);
...
juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
```

---

## 2. Hex View Component

### `src/HexPadGrid.h` — full file

```cpp
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"
#include <array>
#include <functional>
#include <memory>

//==============================================================================
// Physical 16-tile hex pad layout captured from the Jaiba drum Blender CAD
// (jaiba-drum-hexa-trays / jaiva-hexa-drum-trays-walls-full-script.py).
//
// Geometry is a compact static vector table, not mesh/STL data and not runtime
// SVG parsing, so the hex view adds no per-frame latency.  All dimensions are
// in millimetres from the CAD: 84 mm flat-to-flat pointy-top hexagons; rows are
// spaced 1.5 * circumradius apart; columns are 84 mm apart.
//
// Pad number mapping:
//   Right hemisphere (9 tiles) -> sampler pads 1-9, preserving the existing
//   documented right-board sensor mapping (R02/R03/R08/R05/R07/R06 -> pads
//   1..6) with the three added tiles R00/R01/R04 -> pads 7..9.
//   Left hemisphere (7 tiles)  -> sampler pads 10-16 in L00..L06 order.
//==============================================================================
namespace JaibaHexLayout
{
    struct Tile
    {
        int         padIndex;   // 0-based sampler pad
        const char* tileId;     // CAD reference (R00..R08 / L00..L06)
        float       xMm;
        float       yMm;        // CAD +y up
    };

    inline constexpr float kFlatWidthMm    = 84.0f;
    inline constexpr float kSqrt3          = 1.7320508f;
    inline constexpr float kCircumradiusMm = kFlatWidthMm / kSqrt3;

    // Exact CAD grid (grid_orig in the Blender script), mapped to sampler pads.
    inline constexpr Tile kTiles[16] =
    {
        { 0,  "R02",   0.0f,   36.3730669f },
        { 1,  "R03",  84.0f,   36.3730669f },
        { 2,  "R08",  84.0f, -109.1192007f },
        { 3,  "R05",  42.0f,  -36.3730669f },
        { 4,  "R07",   0.0f, -109.1192007f },
        { 5,  "R06", 126.0f,  -36.3730669f },
        { 6,  "R00",  42.0f,  109.1192007f },
        { 7,  "R01", 126.0f,  109.1192007f },
        { 8,  "R04", 168.0f,   36.3730669f },
        { 9,  "L00", -126.0f, 109.1192007f },
        { 10, "L01",  -42.0f, 109.1192007f },
        { 11, "L02", -168.0f,  36.3730669f },
        { 12, "L03",  -84.0f,  36.3730669f },
        { 13, "L04", -126.0f, -36.3730669f },
        { 14, "L05",  -42.0f, -36.3730669f },
        { 15, "L06",  -84.0f, -109.1192007f },
    };
}

//==============================================================================
// One interactive hexagon pad.
//==============================================================================
class HexPad : public juce::Component
{
public:
    enum class State { Empty, Loaded, Selected, Triggered };

    HexPad (int index, const char* cadId)
        : padIndex (index), tileId (cadId)
    {
        flashTimer.owner = this;
    }

    void setSampleName (const juce::String& name)
    {
        sampleName = name;
        if (currentState != State::Selected)
            currentState = name.isNotEmpty() ? State::Loaded : State::Empty;
        repaint();
    }

    void setState (State s) { currentState = s; repaint(); }
    State getState() const { return currentState; }
    bool hasSampleName() const { return sampleName.isNotEmpty(); }
    int getPadIndex() const { return padIndex; }

    void setMidiFreezeLocked (bool locked) { midiFreezeLocked = locked; repaint(); }
    void setTrackEditActive (bool active) { trackEditActive = active; trackEditBlinkOn = active; repaint(); }
    void setTrackEditBlink (bool on) { trackEditBlinkOn = on; repaint(); }

    void triggerStart()
    {
        flashTimer.stopTimer();
        if (currentState != State::Triggered)
            preFlashState = currentState;
        currentState = State::Triggered;
        repaint();
    }

    void triggerEnd (int minHoldMs = 0)
    {
        if (currentState != State::Triggered)
            return;
        flashTimer.stopTimer();
        if (minHoldMs > 0)
            flashTimer.startTimer (minHoldMs);
        else
            restoreFromFlash();
    }

    void triggerFlash()
    {
        triggerStart();
        flashTimer.startTimer (150);
    }

    std::function<void(int)> onClicked;
    std::function<void(int)> onReleased;

    void mouseEnter (const juce::MouseEvent&) override { isHovered = true; repaint(); }
    void mouseExit  (const juce::MouseEvent&) override { isHovered = false; repaint(); }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (cachedPath.contains (e.position) && onClicked)
            onClicked (padIndex);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        triggerEnd (0);
        if (onReleased)
            onReleased (padIndex);
        (void) e;
    }

    bool hitTest (int x, int y) override
    {
        return cachedPath.contains ((float) x, (float) y);
    }

    void resized() override { updatePath(); }

    void paint (juce::Graphics& g) override
    {
        if (cachedPath.isEmpty())
            return;

        juce::Colour fill;
        switch (currentState)
        {
            case State::Empty:     fill = Theme::richBlack(); break;
            case State::Loaded:    fill = Theme::darkGreen(); break;
            case State::Selected:  fill = Theme::padSelectedFill(); break;
            case State::Triggered: fill = Theme::padHitFill(); break;
        }
        if (isHovered && currentState != State::Triggered)
            fill = fill.brighter (0.12f);

        if (currentState == State::Triggered)
        {
            g.setColour (Theme::padHitFill().withAlpha (0.50f));
            g.strokePath (cachedPath, juce::PathStrokeType (12.0f));
        }

        g.setColour (fill);
        g.fillPath (cachedPath);

        const juce::Colour border = currentState == State::Selected
                                        ? Theme::padSelectedBorder()
                                        : currentState == State::Triggered
                                              ? Theme::padHitBorder()
                                              : Theme::padIdleBorder();
        g.setColour (border);
        g.strokePath (cachedPath, juce::PathStrokeType (
            currentState == State::Triggered ? 3.5f : currentState == State::Selected ? 2.0f : 1.25f));

        const float R = radius;
        const float cx = centreX;
        const float cy = centreY;

        // Activity / freeze dot near the top vertex.
        if (currentState != State::Empty)
        {
            juce::Colour dotColour = currentState == State::Triggered
                                          ? Theme::padHitText()
                                          : midiFreezeLocked
                                                ? Theme::bangladGreen()
                                                : currentState == State::Selected
                                                      ? Theme::padSelectedText()
                                                      : Theme::antiFlashWhite().withAlpha (0.50f);
            const float dotR = midiFreezeLocked ? R * 0.07f : R * 0.045f;
            g.setColour (dotColour);
            g.fillEllipse (cx - dotR, cy - R * 0.73f - dotR, dotR * 2.0f, dotR * 2.0f);
        }

        // Pad number: sampler pad number, 1-based.
        const float numSize = juce::jlimit (11.0f, 30.0f, R * 0.42f);
        g.setColour (currentState == State::Selected ? Theme::padSelectedText()
                                                     : currentState == State::Triggered
                                                           ? Theme::padHitText()
                                                           : Theme::antiFlashWhite());
        g.setFont (juce::Font (juce::FontOptions (numSize, juce::Font::bold)));
        g.drawText (juce::String (padIndex + 1),
                    (int) (cx - R * 0.65f), (int) (cy - R * 0.48f),
                    (int) (R * 1.30f), (int) (R * 0.60f),
                    juce::Justification::centred, false);

        // Sample name (if any) below the number.
        if (currentState != State::Empty && sampleName.isNotEmpty())
        {
            auto dn = sampleName.upToLastOccurrenceOf (".", false, false);
            if (dn.isEmpty())
                dn = sampleName;

            const float nameSize = juce::jlimit (8.0f, 15.0f, R * 0.20f);
            g.setColour (currentState == State::Selected ? Theme::padSelectedText()
                                                         : currentState == State::Triggered
                                                               ? Theme::padHitText()
                                                               : Theme::antiFlashWhite().withAlpha (0.70f));
            g.setFont (juce::Font (juce::FontOptions (nameSize)));
            auto textArea = juce::Rectangle<int> (
                (int) (cx - R * 0.68f), (int) (cy + R * 0.08f),
                (int) (R * 1.36f), (int) (R * 0.62f));
            g.drawFittedText (dn, textArea, juce::Justification::centred, 2);
        }

        if (trackEditActive)
        {
            g.setColour (trackEditBlinkOn ? Theme::bangladGreen()
                                          : Theme::bangladGreen().withAlpha (0.40f));
            g.strokePath (cachedPath, juce::PathStrokeType (3.5f));
        }

        juce::ignoreUnused (tileId);
    }

private:
    void restoreFromFlash()
    {
        flashTimer.stopTimer();
        if (currentState == State::Triggered)
        {
            currentState = preFlashState;
            repaint();
        }
    }

    void updatePath()
    {
        auto b = getLocalBounds().toFloat();
        if (b.getWidth() <= 0.0f || b.getHeight() <= 0.0f)
            return;

        radius  = juce::jmin (b.getWidth(), b.getHeight()) * 0.5f - 1.5f;
        centreX = b.getCentreX();
        centreY = b.getCentreY();
        if (radius <= 1.0f)
            return;

        juce::Path p;
        for (int i = 0; i < 6; ++i)
        {
            const float a = juce::MathConstants<float>::pi / 6.0f
                            + (float) i * juce::MathConstants<float>::pi / 3.0f;
            const float x = centreX + radius * std::cos (a);
            const float y = centreY + radius * std::sin (a);
            if (i == 0) p.startNewSubPath (x, y);
            else        p.lineTo (x, y);
        }
        p.closeSubPath();
        cachedPath = p;
    }

    struct FlashTimer : public juce::Timer
    {
        HexPad* owner = nullptr;
        void timerCallback() override { owner->restoreFromFlash(); }
    } flashTimer;

    int         padIndex = 0;
    const char* tileId = "";
    State       currentState = State::Empty;
    State       preFlashState = State::Empty;
    juce::String sampleName;
    bool        isHovered = false;
    bool        midiFreezeLocked = false;
    bool        trackEditActive = false;
    bool        trackEditBlinkOn = false;
    float       radius = 0.0f;
    float       centreX = 0.0f;
    float       centreY = 0.0f;
    juce::Path  cachedPath;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HexPad)
};

//==============================================================================
// The complete 16-hex physical pad cluster.
//==============================================================================
class HexPadGrid : public juce::Component
{
public:
    HexPadGrid()
    {
        for (const auto& tile : JaibaHexLayout::kTiles)
        {
            auto p = std::make_unique<HexPad> (tile.padIndex, tile.tileId);
            p->onClicked = [this] (int idx) { handlePadClicked (idx); };
            p->onReleased = [this] (int idx) { if (onPadReleased) onPadReleased (idx); };
            addAndMakeVisible (*p);
            pads[(size_t) tile.padIndex] = std::move (p);
        }
        trackEditBlinkTimer.owner = this;
    }

    void setPadSampleName (int idx, const juce::String& name)
    {
        if (auto* p = padAt (idx)) p->setSampleName (name);
    }

    void selectPad (int idx)
    {
        if (selectedIndex >= 0 && selectedIndex != idx)
            if (auto* prev = padAt (selectedIndex))
                prev->setState (prev->hasSampleName() ? HexPad::State::Loaded
                                                      : HexPad::State::Empty);

        selectedIndex = idx;
        if (auto* p = padAt (idx)) p->setState (HexPad::State::Selected);
        if (onPadSelected) onPadSelected (idx);
    }

    void selectPadQuiet (int idx)
    {
        if (selectedIndex >= 0 && selectedIndex != idx)
            if (auto* prev = padAt (selectedIndex))
                prev->setState (prev->hasSampleName() ? HexPad::State::Loaded
                                                      : HexPad::State::Empty);

        selectedIndex = idx;
        if (auto* p = padAt (idx)) p->setState (HexPad::State::Selected);
    }

    void clearSelection()
    {
        if (selectedIndex >= 0)
            if (auto* prev = padAt (selectedIndex))
                prev->setState (prev->getState() == HexPad::State::Empty
                                    ? HexPad::State::Empty : HexPad::State::Loaded);
        selectedIndex = -1;
    }

    void triggerStart (int idx) { if (auto* p = padAt (idx)) p->triggerStart(); }
    void triggerEnd (int idx) { if (auto* p = padAt (idx)) p->triggerEnd (0); }
    void triggerFlash (int idx) { if (auto* p = padAt (idx)) p->triggerFlash(); }

    void setMidiFreezeLocked (int idx, bool locked)
    {
        if (auto* p = padAt (idx)) p->setMidiFreezeLocked (locked);
    }

    void setTrackEditPad (int idx)
    {
        clearTrackEditPad();
        trackEditIndex = idx;
        trackEditBlinkOn = true;
        if (auto* p = padAt (idx))
        {
            p->setTrackEditActive (true);
            p->setTrackEditBlink (true);
        }
        trackEditBlinkTimer.startTimer (400);
    }

    void clearTrackEditPad()
    {
        if (trackEditIndex >= 0)
            if (auto* p = padAt (trackEditIndex))
                p->setTrackEditActive (false);
        trackEditIndex = -1;
        trackEditBlinkTimer.stopTimer();
    }

    int getSelectedPadIndex() const { return selectedIndex; }

    std::function<void(int)> onPadSelected;
    std::function<void(int)> onPadTriggered;
    std::function<void(int)> onPadReleased;

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xFF021A1A));
        g.setColour (juce::Colour (0xFF001C1C));
        g.drawRect (getLocalBounds().reduced (1));

        if (scale > 0.0f)
        {
            const float splitX = originX;
            g.setColour (juce::Colour (0x55001C1C));
            g.drawVerticalLine ((int) splitX, (float) topY, (float) bottomY);

            g.setColour (juce::Colour (0xA6F5F9F8));
            g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
            g.drawText ("LEFT  -  Pads 10-16",
                        (int) (originX - clusterW * 0.5f), 8,
                        (int) (clusterW * 0.5f), 18,
                        juce::Justification::centred, false);
            g.drawText ("RIGHT  -  Pads 1-9",
                        (int) originX, 8,
                        (int) (clusterW * 0.5f), 18,
                        juce::Justification::centred, false);
        }
    }

    void resized() override
    {
        if (getWidth() <= 0 || getHeight() <= 0)
            return;

        float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
        bool first = true;
        for (const auto& tile : JaibaHexLayout::kTiles)
        {
            const float x = tile.xMm;
            const float y = tile.yMm;
            if (first)
            {
                minX = maxX = x;
                minY = maxY = y;
                first = false;
            }
            else
            {
                minX = juce::jmin (minX, x);
                maxX = juce::jmax (maxX, x);
                minY = juce::jmin (minY, y);
                maxY = juce::jmax (maxY, y);
            }
        }

        minX -= JaibaHexLayout::kFlatWidthMm * 0.5f;
        maxX += JaibaHexLayout::kFlatWidthMm * 0.5f;
        minY -= JaibaHexLayout::kCircumradiusMm;
        maxY += JaibaHexLayout::kCircumradiusMm;

        const float marginX = 20.0f;
        const float marginTop = 34.0f;
        const float marginBottom = 18.0f;
        const float availW = juce::jmax (1.0f, (float) getWidth() - marginX * 2.0f);
        const float availH = juce::jmax (1.0f, (float) getHeight() - marginTop - marginBottom);

        scale = juce::jmin (availW / (maxX - minX), availH / (maxY - minY));
        const float centreMmX = (minX + maxX) * 0.5f;
        const float centreMmY = (minY + maxY) * 0.5f;
        originX = (float) getWidth() * 0.5f;
        originY = marginTop + availH * 0.5f;
        topY = originY - (maxY - minY) * 0.5f * scale;
        bottomY = originY + (maxY - minY) * 0.5f * scale;
        clusterW = (maxX - minX) * scale;

        // Fixed 10 px separation between the left and right hemispheres, centered
        // on the seam.  Within each hemisphere the hexagons still touch exactly.
        constexpr float kHemisphereGapPx = 10.0f;
        const float hemisphereShift = kHemisphereGapPx * 0.5f;

        const float radiusPx = JaibaHexLayout::kCircumradiusMm * scale;
        for (const auto& tile : JaibaHexLayout::kTiles)
        {
            auto* p = pads[(size_t) tile.padIndex].get();
            if (p == nullptr)
                continue;
            float cx = originX + (tile.xMm - centreMmX) * scale;
            const float cy = originY - (tile.yMm - centreMmY) * scale; // CAD +y up -> screen +y down
            cx += (tile.padIndex < 9 ? hemisphereShift : -hemisphereShift);
            p->setBounds (juce::roundToInt (cx - radiusPx),
                          juce::roundToInt (cy - radiusPx),
                          juce::roundToInt (radiusPx * 2.0f),
                          juce::roundToInt (radiusPx * 2.0f));
        }
    }

private:
    HexPad* padAt (int idx) const
    {
        if (idx < 0 || idx >= 16)
            return nullptr;
        return pads[(size_t) idx].get();
    }

    void handlePadClicked (int idx)
    {
        if (selectedIndex != idx)
            selectPad (idx);
        else if (auto* p = padAt (idx))
            p->triggerStart();

        if (onPadTriggered)
            onPadTriggered (idx);
    }

    struct TrackEditBlinkTimer : public juce::Timer
    {
        HexPadGrid* owner = nullptr;
        void timerCallback() override
        {
            if (owner == nullptr) return;
            owner->trackEditBlinkOn = ! owner->trackEditBlinkOn;
            if (auto* p = owner->padAt (owner->trackEditIndex))
                p->setTrackEditBlink (owner->trackEditBlinkOn);
        }
    } trackEditBlinkTimer;

private:
    std::array<std::unique_ptr<HexPad>, 16> pads;
    int selectedIndex = -1;
    int trackEditIndex = -1;
    bool trackEditBlinkOn = false;

    float scale = 0.0f;
    float originX = 0.0f;
    float originY = 0.0f;
    float topY = 0.0f;
    float bottomY = 0.0f;
    float clusterW = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HexPadGrid)
};
```

### State variables in Hex View

- `HexPad::currentState` -> `Empty / Loaded / Selected / Triggered`
- `HexPad::preFlashState` -> state restored after note-off
- `HexPadGrid::selectedIndex` -> selected sampler pad
- `HexPadGrid::trackEditIndex` -> borrowed sequencer-edit pad
- There is **no separate `activePad` / `hitPad`**. The hit pad is whichever `HexPad` has `currentState == State::Triggered`; all pads can be triggered independently, while only one is selected.

---

## 3. Pad State Handling

### Enums

Both pad types use the same states:

```cpp
// src/HexPadGrid.h
enum class State { Empty, Loaded, Selected, Triggered };

// src/TrianglePadGrid.h
enum class State { Empty, Loaded, Selected, Triggered };
```

### Click/tap path — Hex View

```text
HexPad::mouseDown()
  -> onClicked(padIndex)
  -> HexPadGrid::handlePadClicked(idx)
       if (selectedIndex != idx) selectPad(idx)
       else                      triggerStart(idx)
       onPadTriggered(idx)

HexPad::mouseUp()
  -> triggerEnd(0)
  -> onReleased(padIndex)
  -> HexPadGrid::onPadReleased
  -> PadGridView::onPadReleased
  -> MainComponent padGrid.onPadReleased
```

### Click/tap path — row view

Identical flow in:

- `TrianglePad::mouseDown()` -> `onClicked`
- `TrianglePadGrid::handlePadClicked(int idx)`
- `TrianglePad::mouseUp()` -> `triggerEnd(0)` + `onReleased`
- `TrianglePadGrid::handlePadReleased(int idx)`

Relevant functions in `src/TrianglePadGrid.h`:

```cpp
void selectPad (int idx);
void selectPadQuiet (int idx);
void clearSelection();
void triggerStart (int idx);
void triggerEnd (int idx, int minHoldMs = 0);
void triggerFlash (int idx);
void handlePadClicked (int idx);
void handlePadReleased (int idx);
```

### MIDI / physical sensor input

The sensor path is in `MainComponent::handleIncomingMidiMessage()` in `src/MainComponent.cpp`:

```cpp
// Queue note for the audio thread
midiCollector.addMessageToQueue(message);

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
    {
        juce::MessageManager::callAsync([this, flashPad]()
            { padGrid.triggerEnd(flashPad); });
    }
}
```

Global loop pads use `globalLoopColumn.triggerFlash(g)` on note-on.

### How MainComponent wires pad triggering to sound

In `MainComponent` constructor:

```cpp
padGrid.onPadTriggered = [this] (int padIndex) { ... engine.getSynthesiser().noteOn(...); };
padGrid.onPadReleased  = [this] (int padIndex) { ... engine.getSynthesiser().noteOff(...); };
padGrid.onPadSelected  = [this] (int padIndex) { ... };
```

See `src/MainComponent.cpp` around the `padGrid.onPadTriggered` / `onPadReleased` / `onPadSelected` lambdas.

### Visual state application

- `HexPad::paint()` switches on `currentState`:
  - `Empty` -> `Theme::richBlack()`
  - `Loaded` -> `Theme::darkGreen()`
  - `Selected` -> `Theme::padSelectedFill()` (`#E86CE6`)
  - `Triggered` -> `Theme::padHitFill()` (`#FF00FF`) + outer glow
- `TrianglePad::paint()` uses the same palette tokens.
- `GlobalLoopColumn` / `SlotLauncher` in `src/GlobalLoopColumn.h` apply the same selected/hit colors to side slot grids.

---

## 4. Main View / Edit Panel Wiring

### `src/PadGridView.h` — full file

```cpp
#pragma once

#include "TrianglePadGrid.h"
#include "HexPadGrid.h"

//==============================================================================
// Drop-in pad view used by MainComponent.  It owns the existing two-row
// rectangular pad grid and the new physical 16-hex layout, exposing the same
// API/callbacks as TrianglePadGrid.  In row mode the rectangular grid behaves
// exactly as before; in hex mode the real CAD arrangement replaces it.
//==============================================================================
class PadGridView : public juce::Component
{
public:
    PadGridView() : rowGrid (85)
    {
        addAndMakeVisible (rowGrid);
        addChildComponent (hexGrid);

        rowGrid.onPadSelected = [this] (int idx)
        {
            if (! hexMode && onPadSelected) onPadSelected (idx);
        };
        rowGrid.onPadTriggered = [this] (int idx)
        {
            if (! hexMode && onPadTriggered) onPadTriggered (idx);
        };
        rowGrid.onPadReleased = [this] (int idx)
        {
            if (! hexMode && onPadReleased) onPadReleased (idx);
        };

        hexGrid.onPadSelected = [this] (int idx)
        {
            if (hexMode && onPadSelected) onPadSelected (idx);
        };
        hexGrid.onPadTriggered = [this] (int idx)
        {
            if (hexMode && onPadTriggered) onPadTriggered (idx);
        };
        hexGrid.onPadReleased = [this] (int idx)
        {
            if (hexMode && onPadReleased) onPadReleased (idx);
        };
    }

    void setHexMode (bool shouldShowHex)
    {
        if (hexMode == shouldShowHex)
            return;

        const int currentSelection = hexMode ? hexGrid.getSelectedPadIndex()
                                             : rowGrid.getSelectedPadIndex();
        hexMode = shouldShowHex;
        rowGrid.setVisible (! hexMode);
        hexGrid.setVisible (hexMode);

        // Carry the highlighted pad across views so both layouts always agree.
        if (currentSelection >= 0)
        {
            if (hexMode) hexGrid.selectPadQuiet (currentSelection);
            else         rowGrid.selectPadQuiet (currentSelection);
        }

        resized();
        repaint();
    }

    bool isHexMode() const { return hexMode; }

    void setRowHeight (int h)
    {
        rowHeight = h;
        rowGrid.setRowHeight (h);
    }

    void setPadSampleName (int idx, const juce::String& name)
    {
        rowGrid.setPadSampleName (idx, name);
        hexGrid.setPadSampleName (idx, name);
    }

    void selectPad (int idx)
    {
        rowGrid.selectPad (idx);
        hexGrid.selectPad (idx);
    }

    void selectPadQuiet (int idx)
    {
        rowGrid.selectPadQuiet (idx);
        hexGrid.selectPadQuiet (idx);
    }

    void clearSelection()
    {
        rowGrid.clearSelection();
        hexGrid.clearSelection();
    }

    void triggerStart (int idx)
    {
        rowGrid.triggerStart (idx);
        hexGrid.triggerStart (idx);
    }

    void triggerEnd (int idx, int minHoldMs = 0)
    {
        rowGrid.triggerEnd (idx, minHoldMs);
        hexGrid.triggerEnd (idx);
    }

    void triggerFlash (int idx)
    {
        rowGrid.triggerFlash (idx);
        hexGrid.triggerFlash (idx);
    }

    void setMidiFreezeLocked (int idx, bool locked)
    {
        rowGrid.setMidiFreezeLocked (idx, locked);
        hexGrid.setMidiFreezeLocked (idx, locked);
    }

    void setTrackEditPad (int idx)
    {
        rowGrid.setTrackEditPad (idx);
        hexGrid.setTrackEditPad (idx);
    }

    void clearTrackEditPad()
    {
        rowGrid.clearTrackEditPad();
        hexGrid.clearTrackEditPad();
    }

    int getSelectedPadIndex() const
    {
        return hexMode ? hexGrid.getSelectedPadIndex()
                       : rowGrid.getSelectedPadIndex();
    }

    std::function<void(int)> onPadSelected;
    std::function<void(int)> onPadTriggered;
    std::function<void(int)> onPadReleased;

    void resized() override
    {
        auto b = getLocalBounds();
        rowGrid.setBounds (b);
        hexGrid.setBounds (b);
    }

private:
    TrianglePadGrid rowGrid;
    HexPadGrid      hexGrid;
    int             rowHeight = 85;
    bool            hexMode = false;
};
```

### MainComponent members — `src/MainComponent.h`

```cpp
#include "PadGridView.h"

PadGridView padGrid;                       // replaces old TrianglePadGrid
SampleCard  sampleCard{formatManager};     // selected pad editor + waveform

juce::TextButton hexViewButton { "Hex View" };
bool             hexViewMode = false;
void             setHexViewMode (bool shouldShowHex);
```

### Toggle wiring — `MainComponent::setHexViewMode()`

```cpp
void MainComponent::setHexViewMode (bool shouldShowHex)
{
    if (shouldShowHex && cardMaximized)
    {
        cardMaximized = false;
        maximizeButton.setButtonText ("Max");
    }

    hexViewMode = shouldShowHex;
    hexViewButton.setToggleState (hexViewMode, juce::dontSendNotification);
    hexViewButton.setButtonText (hexViewMode ? "Row View" : "Hex View");

    if (hexViewMode && vizMode)
    {
        vizMode = false;
        vizToggleButton.setToggleState (false, juce::dontSendNotification);
        fftVisualizer.setVisible (false);
        fftVisualizer.stopVisualizer();
    }

    padGrid.setHexMode (hexViewMode);

    // Hex uses the whole central area; hide the editor/meter/launcher.
    sampleCard.setVisible (! hexViewMode && ! vizMode);
    fftVisualizer.setVisible (! hexViewMode && vizMode);
    levelMeter.setVisible (! hexViewMode);
    slotLauncher.setVisible (! hexViewMode);

    resized();
    repaint();
}
```

`toggleCardMaximized()` exits Hex View before entering maximized editor mode.

### Selected pad data flow

`padGrid.onPadSelected` in `MainComponent` is the hook that loads the selected pad into the editor:

```text
padGrid.onPadSelected(padIndex)
  -> padManager.selectPad(padIndex)
  -> sampleCard.updateUIFromSettings(settings)
  -> applyAudioSettingsToEngine(engine, settings)
  -> sampleCard.setWaveformFileOnly(...)
  -> sampleCard.setAudioPeaksFromBuffer(...)
  -> sampleCard.setStartPoint(...) / setEndPoint(...)
  -> padGrid.setPadSampleName(...)
```

The editor itself is **`SampleCard`** in `src/SampleCard.h`; it renders Controls, ADSR, EQ, Rec, Seq and Loop tabs via:

```cpp
void SampleCard::setActiveTab (int tab);        // 0=Controls, 1=ADSR, 2=EQ, 3=Rec, 4=Seq, 5=Loop
void SampleCard::setActiveTabQuiet (int tab);
void SampleCard::updateUIFromSettings (const PadSettings& s);
int  activeTab = 0;
```

Tab buttons are `controlsTabButton`, `adsrTabButton`, `eqTabButton`, `recTabButton`, `seqTabButton`, `looperTabButton`. The active tab is styled in `TerminalTabButton::paintButton()` using `Theme::phosphor()` / `Theme::antiFlashWhite()` / `Theme::richBlack()`.

### Layout hook for the Hex grid

`MainComponent::resized()` gives the pad grid the full central band spanning both pad rows:

```cpp
padGrid.setRowHeight (padRowH);
padGrid.setBounds (0, padGridTop, getWidth(), padGridH);
```

In Hex mode, `PadGridView` keeps that same bounds and shows `hexGrid` filling the entire component; `sampleCard`, `levelMeter` and `slotLauncher` are hidden.

---

## 5. Layout & Styling Context

- **No CSS/SCSS/Tailwind.** Everything is JUCE C++ absolute layout.
- Geometry constants: `JaibaHexLayout::kFlatWidthMm`, `kCircumradiusMm`, `kTiles[16]` in `src/HexPadGrid.h`.
- Screen-space placement/scaling: `HexPadGrid::resized()`:
  - margins: `marginX = 20`, `marginTop = 34`, `marginBottom = 18`
  - uniform scale to fit the 16-tile cluster
  - pointy-top hexagon path in `HexPad::updatePath()` using angles `pi/6 + i*pi/3`
  - fixed **10 px** horizontal gap between left/right hemispheres (`kHemisphereGapPx`)
- Container/overlay: `PadGridView` owns both `rowGrid` and `hexGrid` and switches visibility.
- Reference vector asset: `src/Resources/jaiba-hex-pad-layout.svg`. It is **not parsed at runtime**; the app uses the compiled `kTiles` table and cached `juce::Path`s for zero extra audio/UI latency.
- Documentation: `docs/HEX_PAD_VIEW.md`, `docs/THEME.md`.
