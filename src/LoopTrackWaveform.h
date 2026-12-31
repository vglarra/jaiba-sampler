#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"
#include "WaveformPeakBin.h"
#include <vector>
#include <cmath>

//==============================================================================
// Lightweight loop-track waveform.  Peaks are computed on the message thread
// after a take finalises (never in the audio callback) and drawn from a small
// fixed-size bin vector.  Independent of SampleCard::WaveformComponent.
//==============================================================================
class LoopTrackWaveform : public juce::Component
{
public:
    void setPeaks (int trackIndex, const std::vector<WaveformPeakBin>& newPeaks, double seconds)
    {
        trackIndex = juce::jlimit (0, 3, trackIndex);
        peaks = newPeaks;
        duration = seconds;
        hasPeaks = ! peaks.empty();
        repaint();
    }

    void clear()
    {
        peaks.clear();
        duration = 0.0;
        hasPeaks = false;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        g.setColour (Theme::richBlack());
        g.fillRoundedRectangle (b, 4.0f);

        g.setColour (Theme::mutedGreen (0.40f));
        g.drawRoundedRectangle (b.reduced (0.5f), 4.0f, 1.0f);

        const auto plot = b.reduced (12.0f, 10.0f);
        g.setColour (Theme::darkGreen());
        g.fillRect (plot);

        g.setColour (Theme::mutedGreen (0.25f));
        for (int i = 1; i < 8; ++i)
        {
            const float x = plot.getX() + plot.getWidth() * (float) i / 8.0f;
            g.drawVerticalLine ((int) x, plot.getY(), plot.getBottom());
        }
        g.drawHorizontalLine ((int) plot.getCentreY(), plot.getX(), plot.getRight());

        g.setColour (Theme::bangladGreen());
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText ("LOOP TRACK " + juce::String (trackIndex + 1),
                    (int) b.getX() + 12, (int) b.getY() + 8, 200, 18,
                    juce::Justification::centredLeft, false);

        if (! hasPeaks)
        {
            // Empty placeholder: dashed center line + hint.
            g.setColour (Theme::antiFlashWhite().withAlpha (0.35f));
            const float dash[2] = { 6.0f, 4.0f };
            g.drawDashedLine (juce::Line<float> (plot.getX(), plot.getCentreY(),
                                                 plot.getRight(), plot.getCentreY()),
                              dash, 2, 1.0f);
            g.setColour (Theme::antiFlashWhite().withAlpha (0.55f));
            g.setFont (juce::Font (juce::FontOptions (12.0f)));
            g.drawText ("Track " + juce::String (trackIndex + 1)
                            + " waveform (empty - record to see peaks)",
                        (int) plot.getX(), (int) plot.getY(),
                        (int) plot.getWidth(), (int) plot.getHeight(),
                        juce::Justification::centred, false);
            return;
        }

        float maxAbs = 0.0001f;
        for (const auto& p : peaks)
        {
            maxAbs = juce::jmax (maxAbs,
                                 juce::jmax (std::abs (p.minL), std::abs (p.maxL)),
                                 juce::jmax (std::abs (p.minR), std::abs (p.maxR)));
        }
        const float inv = 1.0f / maxAbs;
        const int n = (int) peaks.size();
        const float midY = plot.getCentreY();
        const float halfH = plot.getHeight() * 0.46f;

        g.setColour (Theme::bangladGreen().withAlpha (0.35f));
        for (int i = 0; i < n; ++i)
        {
            const auto& p = peaks[(size_t) i];
            const float lo = juce::jmin (p.minL, p.minR) * inv;
            const float hi = juce::jmax (p.maxL, p.maxR) * inv;
            const float x = plot.getX() + plot.getWidth() * (float) i / (float) juce::jmax (1, n);
            const float y1 = midY - hi * halfH;
            const float y2 = midY - lo * halfH;
            g.fillRect (x, y1, juce::jmax (1.0f, plot.getWidth() / (float) juce::jmax (1, n)), juce::jmax (1.0f, y2 - y1));
        }

        g.setColour (Theme::bangladGreen());
        const juce::String dur = juce::String (duration, 2) + " s";
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        g.drawText (dur, (int) b.getRight() - 94, (int) b.getY() + 8, 82, 18,
                    juce::Justification::centredRight, false);
    }

private:
    int trackIndex = 0;
    double duration = 0.0;
    bool hasPeaks = false;
    std::vector<WaveformPeakBin> peaks;
};
