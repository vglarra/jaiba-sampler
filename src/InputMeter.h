#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <cmath>

//==============================================================================
// Compact stereo dBFS input meter for the Rec tab.
//
// The audio thread writes linear peak values (post-gain) into two atomics each
// block; this component samples them at 30 Hz and draws horizontal L/R bars,
// peak-hold markers, a 0 dB line and a numeric peak readout in dBFS.
//==============================================================================
class InputDbMeter : public juce::Component,
                     private juce::Timer
{
public:
    InputDbMeter()  { startTimerHz (30); }
    ~InputDbMeter() override { stopTimer(); }

    void setSources (const std::atomic<float>* l, const std::atomic<float>* r)
    {
        srcL = l;
        srcR = r;
    }

    void timerCallback() override
    {
        if (srcL == nullptr || ! isShowing())
            return;

        const float lv = srcL->load (std::memory_order_relaxed);
        const float rv = srcR != nullptr ? srcR->load (std::memory_order_relaxed) : lv;

        smooth (stateL, juce::Decibels::gainToDecibels (lv, -100.0f));
        smooth (stateR, juce::Decibels::gainToDecibels (rv, -100.0f));
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();

        g.setColour (juce::Colour (0xFF141414));
        g.fillRoundedRectangle (b, 3.0f);
        g.setColour (juce::Colour (0xFF3A3A3A));
        g.drawRoundedRectangle (b.reduced (0.5f), 3.0f, 1.0f);

        const float readoutW = juce::jmin (58.0f, b.getWidth() * 0.38f);
        const float labelW   = 9.0f;
        const float padX     = 3.0f;
        const float barX     = b.getX() + padX + labelW;
        const float barW     = juce::jmax (10.0f, b.getWidth() - readoutW - (barX - b.getX()) - padX);

        const float top  = b.getY() + 2.0f;
        const float gap  = 2.0f;
        const float barH = juce::jmax (3.0f, (b.getHeight() - 4.0f - gap) * 0.5f);

        drawBar (g, barX, top,                 barW, barH, stateL);
        drawBar (g, barX, top + barH + gap,    barW, barH, stateR);

        const auto font = juce::Font (juce::FontOptions (7.0f, juce::Font::bold));
        g.setFont (font);
        g.setColour (juce::Colour (0xFF8A8A8A));
        g.drawText ("L", (int) (b.getX() + padX), (int) top,
                    (int) labelW, (int) barH, juce::Justification::centredLeft, false);
        g.drawText ("R", (int) (b.getX() + padX), (int) (top + barH + gap),
                    (int) labelW, (int) barH, juce::Justification::centredLeft, false);

        const float peak    = juce::jmax (stateL.peakDb, stateR.peakDb);
        const bool  clipping = peak > 0.0f;

        juce::String txt;
        if (peak <= -99.0f)
            txt = "-inf";
        else
            txt = (peak > 0.05f ? "+" : "") + juce::String (peak, 1) + " dB";

        g.setColour (clipping ? juce::Colour (0xFFFF5252) : juce::Colour (0xFFCECECE));
        g.setFont (juce::Font (juce::FontOptions (9.0f, juce::Font::bold)));
        g.drawText (txt, (int) (b.getRight() - readoutW - 2.0f), (int) b.getY(),
                    (int) readoutW, (int) b.getHeight(),
                    juce::Justification::centredRight, false);
    }

private:
    struct ChannelState
    {
        float displayDb = -100.0f;
        float peakDb    = -100.0f;
        int   holdTicks = 0;
    };

    const std::atomic<float>* srcL = nullptr;
    const std::atomic<float>* srcR = nullptr;
    ChannelState stateL, stateR;

    static constexpr float kMinDb = -60.0f;
    static constexpr float kMaxDb =  12.0f;

    static float dbToNorm (float db) noexcept
    {
        return juce::jlimit (0.0f, 1.0f, (db - kMinDb) / (kMaxDb - kMinDb));
    }

    static void smooth (ChannelState& s, float db) noexcept
    {
        db = juce::jlimit (-100.0f, 24.0f, db);

        // Fast attack, slow decay.
        if (db >= s.displayDb)
            s.displayDb = db;
        else
            s.displayDb = juce::jmax (db, s.displayDb - 1.5f);

        // Peak hold for ~1.5 s at 30 fps, then decay.
        if (db > s.peakDb)
        {
            s.peakDb    = db;
            s.holdTicks = 45;
        }
        else if (s.holdTicks > 0)
        {
            --s.holdTicks;
        }
        else
        {
            s.peakDb = juce::jmax (db, s.peakDb - 1.0f);
        }

        if (s.peakDb < -99.0f)
            s.peakDb = -100.0f;
    }

    static void drawBar (juce::Graphics& g, float x, float y, float w, float h,
                         const ChannelState& s)
    {
        g.setColour (juce::Colour (0xFF242424));
        g.fillRoundedRectangle (x, y, w, h, 1.5f);

        const float frac = dbToNorm (s.displayDb);
        if (frac > 0.0f)
        {
            juce::ColourGradient grad (juce::Colour (0xFF2ECC71), x, 0.0f,
                                       juce::Colour (0xFFE74C3C), x + w, 0.0f, false);
            grad.addColour (0.55, juce::Colour (0xFF2ECC71));
            grad.addColour (0.70, juce::Colour (0xFFF1C40F));
            grad.addColour (0.83, juce::Colour (0xFFF39C12));
            grad.addColour (1.0,  juce::Colour (0xFFE74C3C));
            g.setGradientFill (grad);
            g.fillRoundedRectangle (x, y, w * frac, h, 1.5f);
        }

        // 0 dBFS reference line.
        const float zeroX = x + w * dbToNorm (0.0f);
        g.setColour (juce::Colour (0x88FFFFFF));
        g.fillRect (zeroX, y, 1.0f, h);

        // Peak-hold marker.
        if (s.peakDb > -99.0f)
        {
            const float px = x + w * dbToNorm (s.peakDb);
            g.setColour (juce::Colour (0xFFFFE066));
            g.fillRect (px - 1.0f, y, 2.0f, h);
        }
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (InputDbMeter)
};
