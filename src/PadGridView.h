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

    void setHexEditOverlayActive (bool active)
    {
        hexGrid.setEditOverlayActive (active);
    }

    juce::Point<float> getHexPadCentre (int idx) const
    {
        return hexGrid.getPadCentre (idx);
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
