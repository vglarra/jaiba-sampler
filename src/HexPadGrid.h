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
    const juce::Path& getCachedPath() const { return cachedPath; }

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

    // Editor overlay state: dims the physical grid while the floating Edit Card
    // is open.  Purely visual; does not affect audio/MIDI paths.
    void setEditOverlayActive (bool active)
    {
        if (editOverlayActive == active)
            return;
        editOverlayActive = active;
        repaint();
    }

    bool isEditOverlayActive() const { return editOverlayActive; }

    // Centre of a pad in this grid's local coordinates (used to bloom the Edit Card).
    juce::Point<float> getPadCentre (int idx) const
    {
        if (auto* p = padAt (idx))
            return p->getBounds().getCentre().toFloat();
        return getLocalBounds().getCentre().toFloat();
    }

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

    // Drawn after the child HexPads so the dim layer actually covers them.
    // Triggered pads are re-drawn on top so live sensor hits remain readable.
    void paintOverChildren (juce::Graphics& g) override
    {
        if (! editOverlayActive)
            return;

        g.setColour (Theme::richBlack().withAlpha (0.55f));
        g.fillRect (getLocalBounds());

        for (const auto& padPtr : pads)
        {
            if (padPtr == nullptr
                || padPtr->getState() != HexPad::State::Triggered
                || padPtr->getCachedPath().isEmpty())
                continue;

            g.saveState();
            g.addTransform (juce::AffineTransform::translation (
                (float) padPtr->getX(), (float) padPtr->getY()));
            const auto& path = padPtr->getCachedPath();
            g.setColour (Theme::padHitFill().withAlpha (0.50f));
            g.strokePath (path, juce::PathStrokeType (12.0f));
            g.setColour (Theme::padHitFill());
            g.fillPath (path);
            g.setColour (Theme::padHitBorder());
            g.strokePath (path, juce::PathStrokeType (3.5f));
            g.restoreState();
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
    bool editOverlayActive = false;

    float scale = 0.0f;
    float originX = 0.0f;
    float originY = 0.0f;
    float topY = 0.0f;
    float bottomY = 0.0f;
    float clusterW = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HexPadGrid)
};
