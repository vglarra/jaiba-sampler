#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <vector>
#include "KnobLookAndFeel.h"
#include "PadSettings.h"
#include "WaveformPeakBin.h"
#include "SequencerGrid.h"
#include "InputRecorder.h"
#include "InputMeter.h"
#include "MonitorRouting.h"
#include "LiveWaveform.h"
#include "LooperControlPanel.h"

// Forward declaration — EQDisplay is defined after WaveformViewport, before SampleCard.
class EQDisplay;

// Custom Viewport subclass that exposes visibleAreaChanged so SampleCard can
// track the horizontal scroll position for the zoom indicator.
class WaveformViewport : public juce::Viewport
{
public:
    std::function<void(int scrollX)> onScrollChanged;

    void visibleAreaChanged(const juce::Rectangle<int>& newVisibleArea) override
    {
        if (onScrollChanged)
            onScrollChanged(newVisibleArea.getX());
    }
};

// ===========================================================================
// EQDisplay — parametric EQ display with real-time spectrum overlay.
// Drawn inside the EQ tab of SampleCard.
// Spectrum data is pushed from the audio thread via getSpectrumCallback.
// Band dragging fires onBandChanged; scroll-wheel adjusts Q factor.
// ===========================================================================
class EQDisplay : public juce::Component, public juce::Timer
{
public:
    struct Band
    {
        float freq   = 500.0f;  // Hz
        float gainDb = 0.0f;    // -12..+12
        float q      = 1.0f;    // 0.5..10
    };

    // Wire from MainComponent — fills dest[0..numBins-1] with dB magnitudes.
    // OPT 4: Returns true only when new FFT data is available; false = skip repaint.
    std::function<bool(float* dest, int numBins)> getSpectrumCallback;

    // Fired on every drag / scroll so MainComponent can update filter coefficients.
    std::function<void(int bandIdx, float freq, float gainDb, float q)> onBandChanged;

    // Fired when the user clicks a control point, making it the active band.
    std::function<void(int bandIdx)> onActiveBandChanged;

    // Filter mode per band: 0=LowCut, 1=LowShelf, 2=Bell, 3=Notch, 4=HighShelf, 5=HighCut
    void setFilterMode(int bandIdx, int mode)
    {
        if (bandIdx >= 0 && bandIdx < 3) { filterModes[bandIdx] = mode; repaint(); }
    }
    int getFilterMode(int bandIdx) const
    {
        return (bandIdx >= 0 && bandIdx < 3) ? filterModes[bandIdx] : 2;
    }

    // Active band — the last band the user clicked (shows which band the filter mode button controls)
    void setActiveBand(int band) { activeBand = band; repaint(); }
    int  getActiveBand() const   { return activeBand; }

    // Returns the human-readable name for a filter mode index (0-5).
    static const char* filterModeName(int mode)
    {
        static const char* names[] = { "Low Cut", "Low Shelf", "Bell", "Notch", "High Shelf", "High Cut" };
        return (mode >= 0 && mode < 6) ? names[mode] : "Bell";
    }

    EQDisplay()
    {
        bands[0] = { 100.0f,  0.0f, 1.0f };
        bands[1] = { 500.0f,  0.0f, 1.0f };
        bands[2] = { 8000.0f, 0.0f, 1.0f };
        std::fill(spectrumData, spectrumData + kSpecBins, -120.0f);
    }

    ~EQDisplay() override { stopTimer(); }

    void setEqEnabled(bool e)  { eqEnabled = e;  repaint(); }
    void setSampleRate(double sr) { sampleRate = juce::jmax(sr, 1.0); }

    void setBands(const Band newBands[3])
    {
        for (int i = 0; i < 3; ++i) bands[i] = newBands[i];
        repaint();
    }
    void setBand(int i, const Band& b)
    {
        if (i >= 0 && i < 3) { bands[i] = b; repaint(); }
    }
    const Band* getBands() const { return bands; }

    void startAnimation() { startTimerHz(30); }
    void stopAnimation()  { stopTimer(); }

    // OPT 4: Timer callback — only repaint when new FFT data is actually available (30fps max).
    // During an active drag the spectrum is paused — only the EQ curve needs redrawing,
    // and that happens immediately from mouseDrag via repaint().
    void timerCallback() override
    {
        if (eqIsDragging) return;   // spectrum paused during drag — curve updated via mouseDrag

        if (getSpectrumCallback)
        {
            // getSpectrumCallback returns true only when the FFT worker has produced new data.
            // This prevents unnecessary repaints (saving UI thread CPU) at a steady 30fps cap.
            if (getSpectrumCallback(spectrumData, kSpecBins))
                repaint();
        }
    }

    bool isEqDragging() const { return eqIsDragging; }

    // -----------------------------------------------------------------------
    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds();
        g.fillAll(juce::Colour(0xFF021A1A));
        drawGrid(g, bounds);
        if (getSpectrumCallback) drawSpectrum(g, bounds);
        drawEQCurve(g, bounds);
        drawControlPoints(g, bounds);
        if (draggingBand >= 0) drawTooltip(g, bounds);
        g.setColour(juce::Colour(0xFF001C1C));
        g.drawRect(bounds, 1);
    }

    // -----------------------------------------------------------------------
    void mouseDown(const juce::MouseEvent& e) override
    {
        if (e.getNumberOfClicks() > 1) return;
        draggingBand = findNearestBand(e.x, e.y);
        if (draggingBand >= 0)
        {
            eqIsDragging = true;
            lastDragPixelX = e.x;
            lastDragPixelY = e.y;

            // Set active band and notify SampleCard so the filter mode button can update.
            activeBand = draggingBand;
            if (onActiveBandChanged) onActiveBandChanged(activeBand);

            dragStartX      = (float)e.x;
            dragStartY      = (float)e.y;
            dragStartFreq   = bands[draggingBand].freq;
            dragStartGainDb = bands[draggingBand].gainDb;
        }
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (draggingBand < 0) return;

        // Throttle: skip if the pointer hasn't moved at least 1 pixel since last update.
        // JUCE can fire mouseDrag at 200+ Hz — most events carry identical coordinates.
        if (std::abs(e.x - lastDragPixelX) < 1 && std::abs(e.y - lastDragPixelY) < 1)
            return;
        lastDragPixelX = e.x;
        lastDragPixelY = e.y;

        const float w = (float)getWidth();
        const float h = (float)getHeight();
        float newFreq   = xToFreq((float)e.x, w);
        float newGainDb = yToGain((float)e.y, h);

        // Per-band frequency range
        float minF, maxF;
        switch (draggingBand)
        {
            case 0: minF =  20.0f; maxF =   500.0f; break;
            case 1: minF = 200.0f; maxF =  5000.0f; break;
            case 2: minF =1000.0f; maxF = 20000.0f; break;
            default:minF =  20.0f; maxF = 20000.0f;
        }
        bands[draggingBand].freq   = juce::jlimit(minF, maxF, newFreq);
        bands[draggingBand].gainDb = juce::jlimit(-12.0f, 12.0f, newGainDb);

        if (onBandChanged)
            onBandChanged(draggingBand, bands[draggingBand].freq,
                          bands[draggingBand].gainDb, bands[draggingBand].q);
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        draggingBand   = -1;
        eqIsDragging   = false;
        lastDragPixelX = -9999;
        lastDragPixelY = -9999;
        repaint();  // final repaint including spectrum
    }

    void mouseWheelMove(const juce::MouseEvent& e,
                        const juce::MouseWheelDetails& d) override
    {
        int band = findNearestBand(e.x, e.y);
        if (band < 0) return;
        float factor = d.deltaY > 0 ? 1.15f : (1.0f / 1.15f);
        bands[band].q = juce::jlimit(0.5f, 10.0f, bands[band].q * factor);
        if (onBandChanged)
            onBandChanged(band, bands[band].freq, bands[band].gainDb, bands[band].q);
        repaint();
    }

private:
    // -----------------------------------------------------------------------
    static constexpr int   kSpecBins = 1024;
    static constexpr float kMinHz    = 20.0f;
    static constexpr float kMaxHz    = 20000.0f;
    static constexpr float kEqMinDb  = -12.0f;
    static constexpr float kEqMaxDb  = +12.0f;

    Band   bands[3];
    float  spectrumData[kSpecBins];
    double sampleRate    = 44100.0;
    bool   eqEnabled     = false;
    int    draggingBand  = -1;
    int    activeBand    = -1;  // last band clicked — filter mode button applies to this
    int    filterModes[3] = { 2, 2, 2 };  // per-band: 0=LowCut 1=LowShelf 2=Bell 3=Notch 4=HighShelf 5=HighCut
    float  dragStartX    = 0.0f;
    float  dragStartY    = 0.0f;
    float  dragStartFreq   = 500.0f;
    float  dragStartGainDb = 0.0f;

    // Drag optimisation state.
    // eqIsDragging: true while mouse button is held on a control point.
    //   → timerCallback skips spectrum fetch so FFT updates don't compete with drag repaints.
    // lastDragPixelX/Y: previous mouse position; mouseDrag skips processing if < 1px moved.
    bool eqIsDragging  = false;
    int  lastDragPixelX = -9999;
    int  lastDragPixelY = -9999;

    // -----------------------------------------------------------------------
    // Log-frequency ↔ pixel x  (20 Hz … 20 kHz, full width)
    float freqToX(float freq, float width) const
    {
        return width * std::log10(freq / kMinHz) / std::log10(kMaxHz / kMinHz);
    }
    float xToFreq(float x, float width) const
    {
        float t = juce::jlimit(0.0f, 1.0f, x / juce::jmax(width, 1.0f));
        return kMinHz * std::pow(kMaxHz / kMinHz, t);
    }
    // dB gain ↔ pixel y  (+12 dB at top, -12 dB at bottom)
    float gainToY(float db, float height) const
    {
        float t = 1.0f - (db - kEqMinDb) / (kEqMaxDb - kEqMinDb);
        return height * t;
    }
    float yToGain(float y, float height) const
    {
        float t = 1.0f - y / juce::jmax(height, 1.0f);
        return kEqMinDb + t * (kEqMaxDb - kEqMinDb);
    }

    // Nearest control point within hit radius
    int findNearestBand(int mx, int my) const
    {
        const float w = (float)getWidth(), h = (float)getHeight();
        const float kHitRadius = 18.0f;
        int   best = -1;
        float bestDist = kHitRadius;
        for (int i = 0; i < 3; ++i)
        {
            float cx = freqToX(bands[i].freq, w);
            float cy = gainToY(bands[i].gainDb, h);
            float d  = std::sqrt((mx - cx) * (mx - cx) + (my - cy) * (my - cy));
            if (d < bestDist) { bestDist = d; best = i; }
        }
        return best;
    }

    // -----------------------------------------------------------------------
    // Biquad peaking EQ (Audio EQ Cookbook)
    struct BiqCoeffs { double b0, b1, b2, a1, a2; };

    BiqCoeffs computePeaking(float freq, float gainDb, float q) const
    {
        if (std::abs(gainDb) < 0.001f) return { 1, 0, 0, 0, 0 };
        double A    = std::pow(10.0, gainDb / 40.0);
        double w0   = 2.0 * juce::MathConstants<double>::pi * freq / sampleRate;
        double al   = std::sin(w0) / (2.0 * q);
        double cw   = std::cos(w0);
        double a0   = 1.0 + al / A;
        return { (1.0 + al * A) / a0,
                 (-2.0 * cw)    / a0,
                 (1.0 - al * A) / a0,
                 (-2.0 * cw)    / a0,
                 (1.0 - al / A) / a0 };
    }

    // Compute biquad coefficients for any of the 6 filter types using Audio EQ Cookbook formulas.
    BiqCoeffs computeCoeffsForMode(float freq, float gainDb, float q, int mode) const
    {
        const double w0    = juce::MathConstants<double>::twoPi * (double)freq / sampleRate;
        const double sw    = std::sin(w0);
        const double cw    = std::cos(w0);
        const double alpha = sw / (2.0 * (double)juce::jmax(q, 0.01f));

        switch (mode)
        {
            case 0: // Low Cut — 2nd order highpass
            {
                const double a0 = 1.0 + alpha;
                return { ((1.0 + cw) / 2.0) / a0,
                         (-(1.0 + cw))      / a0,
                         ((1.0 + cw) / 2.0) / a0,
                         (-2.0 * cw)        / a0,
                         (1.0 - alpha)      / a0 };
            }
            case 1: // Low Shelf
            {
                const double A   = std::pow(10.0, gainDb / 40.0);
                const double sqA = std::sqrt(juce::jmax(A, 0.0001));
                const double arg = (A + 1.0 / A) * (1.0 / (double)juce::jmax(q, 0.01f) - 1.0) + 2.0;
                const double al  = sw / 2.0 * std::sqrt(juce::jmax(arg, 0.0));
                const double a0  = (A + 1.0) + (A - 1.0) * cw + 2.0 * sqA * al;
                if (std::abs(a0) < 1e-30) return { 1, 0, 0, 0, 0 };
                return { A * ((A + 1.0) - (A - 1.0) * cw + 2.0 * sqA * al) / a0,
                         2.0 * A * ((A - 1.0) - (A + 1.0) * cw)            / a0,
                         A * ((A + 1.0) - (A - 1.0) * cw - 2.0 * sqA * al) / a0,
                         -2.0 * ((A - 1.0) + (A + 1.0) * cw)               / a0,
                         ((A + 1.0) + (A - 1.0) * cw - 2.0 * sqA * al)    / a0 };
            }
            case 2: // Bell (peaking EQ) — existing formula
                return computePeaking(freq, gainDb, q);
            case 3: // Notch
            {
                const double a0 = 1.0 + alpha;
                return { 1.0          / a0,
                         (-2.0 * cw) / a0,
                         1.0          / a0,
                         (-2.0 * cw) / a0,
                         (1.0 - alpha)/ a0 };
            }
            case 4: // High Shelf
            {
                const double A   = std::pow(10.0, gainDb / 40.0);
                const double sqA = std::sqrt(juce::jmax(A, 0.0001));
                const double arg = (A + 1.0 / A) * (1.0 / (double)juce::jmax(q, 0.01f) - 1.0) + 2.0;
                const double al  = sw / 2.0 * std::sqrt(juce::jmax(arg, 0.0));
                const double a0  = (A + 1.0) - (A - 1.0) * cw + 2.0 * sqA * al;
                if (std::abs(a0) < 1e-30) return { 1, 0, 0, 0, 0 };
                return { A * ((A + 1.0) + (A - 1.0) * cw + 2.0 * sqA * al)  / a0,
                         -2.0 * A * ((A - 1.0) + (A + 1.0) * cw)            / a0,
                         A * ((A + 1.0) + (A - 1.0) * cw - 2.0 * sqA * al) / a0,
                         2.0 * ((A - 1.0) - (A + 1.0) * cw)                 / a0,
                         ((A + 1.0) - (A - 1.0) * cw - 2.0 * sqA * al)     / a0 };
            }
            case 5: // High Cut — 2nd order lowpass
            {
                const double a0 = 1.0 + alpha;
                return { ((1.0 - cw) / 2.0) / a0,
                         (1.0 - cw)          / a0,
                         ((1.0 - cw) / 2.0) / a0,
                         (-2.0 * cw)         / a0,
                         (1.0 - alpha)       / a0 };
            }
            default:
                return computePeaking(freq, gainDb, q);
        }
    }

    // Magnitude response of one biquad in dB at testFreq
    double filterResponseDb(const BiqCoeffs& c, double testFreq) const
    {
        double w   = 2.0 * juce::MathConstants<double>::pi * testFreq / sampleRate;
        double cw  = std::cos(w),  sw  = std::sin(w);
        double c2w = std::cos(2.0 * w), s2w = std::sin(2.0 * w);
        double nr = c.b0 + c.b1 * cw  + c.b2 * c2w;
        double ni =        c.b1 * (-sw) + c.b2 * (-s2w);
        double dr = 1.0  + c.a1 * cw  + c.a2 * c2w;
        double di =        c.a1 * (-sw) + c.a2 * (-s2w);
        double mag2 = (nr * nr + ni * ni) / juce::jmax(dr * dr + di * di, 1e-30);
        return 20.0 * std::log10(std::sqrt(juce::jmax(mag2, 1e-30)));
    }

    // -----------------------------------------------------------------------
    void drawGrid(juce::Graphics& g, juce::Rectangle<int> b) const
    {
        const float w = (float)b.getWidth();
        const float h = (float)b.getHeight();

        // Vertical frequency lines
        g.setColour(juce::Colour(0x6600E676));
        const float vFreqs[] = { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
        for (float f : vFreqs)
            g.drawVerticalLine((int)(b.getX() + freqToX(f, w)), (float)b.getY(), (float)b.getBottom());

        // Horizontal dB lines — 0dB is brighter and thicker as a reference
        const float dbLines[] = { -12.0f, -6.0f, 0.0f, 6.0f, 12.0f };
        for (float db : dbLines)
        {
            float y = (float)(b.getY()) + gainToY(db, h);
            if (db == 0.0f)
            {
                g.setColour(juce::Colour(0xA6F5F9F8));
                g.drawLine((float)b.getX(), y, (float)b.getRight(), y, 1.5f);
            }
            else
            {
                g.setColour(juce::Colour(0xFF001C1C));
                g.drawHorizontalLine((int)y, (float)b.getX(), (float)b.getRight());
            }
        }

        // Frequency labels (bottom)
        g.setColour(juce::Colour(0xFFF5F9F8));
        g.setFont(9.0f);
        const float labelFs[]    = { 100.0f, 1000.0f, 10000.0f };
        const char* labelTexts[] = { "100",  "1k",    "10k" };
        for (int i = 0; i < 3; ++i)
        {
            int x = b.getX() + (int)freqToX(labelFs[i], w);
            g.drawText(labelTexts[i], x - 12, b.getBottom() - 12, 24, 11,
                       juce::Justification::centred);
        }

        // dB labels (left)
        g.setColour(juce::Colour(0xFFF5F9F8));
        const char* dbTexts[] = { "+12", "+6", "0", "-6", "-12" };
        for (int i = 0; i < 5; ++i)
        {
            int y = b.getY() + (int)gainToY(dbLines[i], h);
            g.drawText(dbTexts[i], b.getX() + 1, y - 5, 22, 11, juce::Justification::left);
        }
    }

    void drawSpectrum(juce::Graphics& g, juce::Rectangle<int> b) const
    {
        const float w = (float)b.getWidth();
        const float h = (float)b.getHeight();
        juce::Path fill, stroke;
        bool started = false;

        for (int px = 0; px < (int)w; ++px)
        {
            float freq = xToFreq((float)px, w);
            float nyq  = (float)(sampleRate * 0.5);
            float binf = freq / nyq * (float)(kSpecBins - 1);
            binf = juce::jlimit(0.0f, (float)(kSpecBins - 1), binf);
            int   b0 = (int)binf, b1 = juce::jmin(b0 + 1, kSpecBins - 1);
            float fr  = binf - (float)b0;
            float db  = spectrumData[b0] * (1.0f - fr) + spectrumData[b1] * fr;
            db = juce::jlimit(-80.0f, 6.0f, db);
            // Map dB to y: 0 dB → top, -80 dB → bottom
            float norm = (db + 80.0f) / 86.0f;
            float y    = (float)(b.getBottom()) - norm * h;

            float fx = (float)(b.getX() + px);
            if (!started)
            {
                fill.startNewSubPath(fx, (float)b.getBottom());
                fill.lineTo(fx, y);
                stroke.startNewSubPath(fx, y);
                started = true;
            }
            else
            {
                fill.lineTo(fx, y);
                stroke.lineTo(fx, y);
            }
        }

        if (started)
        {
            fill.lineTo((float)b.getRight(), (float)b.getBottom());
            fill.closeSubPath();
            g.setColour(juce::Colour(0x9900E676));
            g.fillPath(fill);
            g.setColour(juce::Colour(0xFF00E676));
            g.strokePath(stroke, juce::PathStrokeType(1.5f));
        }
    }

    void drawEQCurve(juce::Graphics& g, juce::Rectangle<int> b) const
    {
        const float w = (float)b.getWidth();
        const float h = (float)b.getHeight();

        BiqCoeffs c[3];
        for (int i = 0; i < 3; ++i)
            c[i] = computeCoeffsForMode(bands[i].freq, bands[i].gainDb, bands[i].q, filterModes[i]);

        juce::Path curve;
        bool started = false;

        for (int px = 0; px < (int)w; px += 2)
        {
            float freq = xToFreq((float)px, w);
            if (freq < kMinHz || freq > kMaxHz) continue;

            double totalDb = 0.0;
            for (int i = 0; i < 3; ++i)
                totalDb += filterResponseDb(c[i], (double)freq);

            float y = (float)(b.getY()) + gainToY((float)juce::jlimit(-13.0, 13.0, totalDb), h);
            float fx = (float)(b.getX() + px);

            if (!started) { curve.startNewSubPath(fx, y); started = true; }
            else          { curve.lineTo(fx, y); }
        }

        if (started)
        {
            juce::Colour curveCol = eqEnabled ? juce::Colour(0xFF00E676)
                                              : juce::Colour(0xFF00E676);
            g.setColour(curveCol);
            g.strokePath(curve, juce::PathStrokeType(2.0f));
        }
    }

    void drawControlPoints(juce::Graphics& g, juce::Rectangle<int> b) const
    {
        const float w = (float)b.getWidth();
        const float h = (float)b.getHeight();

        for (int i = 0; i < 3; ++i)
        {
            float cx = (float)b.getX() + freqToX(bands[i].freq, w);
            float cy = (float)b.getY() + gainToY(bands[i].gainDb, h);

            const bool isActive   = (i == activeBand);
            const bool isDragging = (i == draggingBand);
            const float r = isActive ? 10.0f : 8.0f;

            // Shadow
            g.setColour(juce::Colour(0x88021A1A));
            g.fillEllipse(cx - r - 1.0f, cy - r - 1.0f, (r + 1.0f) * 2.0f, (r + 1.0f) * 2.0f);

            // Body — active/selected band is anti-flash-white, others bangladGreen
            juce::Colour col = (isActive || isDragging) ? Theme::antiFlashWhite()
                                                        : Theme::bangladGreen();
            g.setColour(col);
            g.fillEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);

            // Active band ring — bright white outline to show which band filter mode applies to
            if (isActive && !isDragging)
            {
                g.setColour(juce::Colour(0xFF00E676));
                g.drawEllipse(cx - r - 1.5f, cy - r - 1.5f, (r + 1.5f) * 2.0f, (r + 1.5f) * 2.0f, 1.5f);
            }

            // Band number
            g.setColour(juce::Colour(0xFF021A1A));
            g.setFont(9.0f);
            g.drawText(juce::String(i + 1),
                       (int)(cx - 4), (int)(cy - 5), 9, 10,
                       juce::Justification::centred);
        }
    }

    void drawTooltip(juce::Graphics& g, juce::Rectangle<int> b) const
    {
        if (draggingBand < 0) return;
        const float w = (float)b.getWidth(), h = (float)b.getHeight();
        float cx = (float)b.getX() + freqToX(bands[draggingBand].freq, w);
        float cy = (float)b.getY() + gainToY(bands[draggingBand].gainDb, h);

        const float f = bands[draggingBand].freq;
        juce::String freqStr = f >= 1000.0f
            ? juce::String(f / 1000.0f, 1) + "kHz"
            : juce::String((int)f) + "Hz";
        juce::String gainStr = (bands[draggingBand].gainDb >= 0 ? "+" : "")
                             + juce::String(bands[draggingBand].gainDb, 1) + "dB";
        juce::String modeStr = filterModeName(filterModes[draggingBand]);
        juce::String text = freqStr + " / " + gainStr + " [" + modeStr + "]";

        float tx = cx + 10.0f;
        float ty = cy - 18.0f;
        if (tx + 130.0f > (float)b.getRight())  tx = cx - 140.0f;
        if (ty < (float)b.getY())               ty = cy + 5.0f;

        g.setColour(juce::Colour(0xDD021A1A));
        g.fillRoundedRectangle(tx - 2.0f, ty - 2.0f, 132.0f, 16.0f, 3.0f);
        g.setColour(juce::Colour(0xFFF5F9F8));
        g.setFont(10.0f);
        g.drawText(text, (int)tx, (int)ty, 130, 12, juce::Justification::left);
    }
};


// ===========================================================================
// WaveformPeakBin and kWaveformPeakBins are defined in WaveformPeakBin.h
// (included above) so PadAudioEngine can also include it without a circular dep.
// ===========================================================================

//==============================================================================
// SensDragLabel — a compact drag label for transient sensitivity (1.5–10×).
// Drag up/down to adjust; double-click resets to 4.0×.  Mirrors the BPM/swing
// drag labels instead of a rotary knob.
class SensDragLabel : public juce::Label
{
public:
    std::function<void (double)> onSensDragged;    // fires on every drag move (light update)
    std::function<void (double)> onSensReleased;   // fires on release (commit / re-detect)

    void setSens (double s)
    {
        sens = s;
        setText ("Sens " + juce::String (sens, 1) + "x", juce::dontSendNotification);
    }

    // Draw a visible box + border so the drag target is obvious.
    void paint (juce::Graphics& g) override
    {
        g.setColour (juce::Colour (0xFF001C1C));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 3.0f);
        g.setColour (juce::Colour (0xFF00E676));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 3.0f, 1.5f);
        juce::Label::paint (g);
    }

    void mouseMove (const juce::MouseEvent&) override { setMouseCursor (juce::MouseCursor::UpDownResizeCursor); }
    void mouseDown (const juce::MouseEvent& e) override
    {
        dragStart = sens;
        dragStartY = e.getPosition().y;
        dragging = false;
    }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        const int dy = dragStartY - e.getPosition().y;
        if (! dragging && std::abs (dy) < 3) return;
        dragging = true;

        const double step = e.mods.isShiftDown() ? 0.01 : 0.05;
        double next = juce::jlimit (1.5, 10.0, dragStart + (double) dy * step);
        setSens (next);
        if (onSensDragged) onSensDragged (next);   // light: just update the value + label
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        dragging = false;
        if (onSensReleased) onSensReleased (sens);   // commit: re-detect once
    }
    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        setSens (4.0);
        if (onSensDragged)  onSensDragged (4.0);
        if (onSensReleased) onSensReleased (4.0);
    }

private:
    double sens = 4.0;
    double dragStart = 4.0;
    int    dragStartY = 0;
    bool   dragging = false;
};

//==============================================================================
// PianoKeyboard — a fixed-position piano keyboard.  C4 always sits on the same
// key; the visible octave range is moved with < >.  The found/tuned note is
// highlighted.  Key presses report an ABSOLUTE pitch in cents (MIDI note * 100).
class PianoKeyboard : public juce::Component
{
public:
    std::function<void (int, float)> onKeyPressed;    // absolute pitch in cents, velocity
    std::function<void (int)>        onKeyReleased;   // absolute pitch in cents

    static constexpr int kNumKeys = 25;   // 2 octaves + top C (semitone mode)

    void setLowNote (int n) { lowNote = juce::jlimit (0, 127 - kNumKeys + 1, n); releaseAll(); repaint(); }
    int  getLowNote() const { return lowNote; }

    void setHighlightNote (int n) { highlightNote = n; repaint(); }
    int  getHighlightNote() const { return highlightNote; }

    // The note currently selected in Pitch mode — drawn in a distinct colour.
    void setSelectedCents (int c) { selectedCents = c; repaint(); }
    int  getSelectedCents() const { return selectedCents; }

    void nudgeOctave (int dir) { setLowNote (lowNote + dir * 12); }

    void setQuarterTone (bool q) { quarterTone = q; releaseAll(); repaint(); }
    bool isQuarterTone() const { return quarterTone; }

    int keyCents (int k) const { return quarterTone ? (lowNote * 100 + k * 50) : (lowNote + k) * 100; }
    int keyMidi  (int k) const { return (int) std::round (keyCents (k) / 100.0); }

    void mouseDown (const juce::MouseEvent& e) override { press (e); }
    void mouseDrag (const juce::MouseEvent& e) override { press (e); }
    void mouseUp   (const juce::MouseEvent&)   override { releaseAll(); }

    void paint (juce::Graphics& g) override
    {
        if (quarterTone) { paintQuarterTone (g); return; }

        const auto b = getLocalBounds().toFloat();
        const int  numWhite = 2 * 7 + 1;
        const float whiteW = b.getWidth() / (float) numWhite;

        int wi = 0;
        for (int k = 0; k < kNumKeys; ++k)
        {
            const int midi = keyMidi (k);
            if (isBlack (midi % 12)) continue;
            juce::Rectangle<float> r (whiteW * wi, 0.0f, whiteW, b.getHeight());
            const bool hl = (highlightNote >= 0 && midi == highlightNote);
            const bool sel = (selectedCents >= 0 && keyCents (k) == selectedCents);
            g.setColour (active[k] ? juce::Colour (0xFF00E676)
                                   : sel ? juce::Colour (0xFF00E676)
                                   : hl ? juce::Colour (0xFF00E676) : juce::Colour (0xFFF5F9F8));
            g.fillRect (r);
            g.setColour (sel ? juce::Colour (0xFF00E676)
                        : hl ? juce::Colour (0xFF00E676) : juce::Colour (0xA6F5F9F8));
            g.drawRect (r, 1.0f);
            ++wi;
        }

        const float blackH = b.getHeight() * 0.6f;
        wi = 0;
        for (int k = 0; k < kNumKeys; ++k)
        {
            const int midi = keyMidi (k);
            if (! isBlack (midi % 12)) { ++wi; continue; }
            // `wi` is the number of white keys already placed (all to the left),
            // so this black key sits on the boundary at whiteW * wi.
            const float x = whiteW * wi - whiteW * 0.3f;
            juce::Rectangle<float> r (x, 0.0f, whiteW * 0.6f, blackH);
            const bool hl = (highlightNote >= 0 && midi == highlightNote);
            const bool sel = (selectedCents >= 0 && keyCents (k) == selectedCents);
            g.setColour (active[k] ? juce::Colour (0xFF00E676)
                                   : sel ? juce::Colour (0xFF00E676)
                                   : hl ? juce::Colour (0xFF00E676) : juce::Colour (0xFF001C1C));
            g.fillRect (r);
            g.setColour (sel ? juce::Colour (0xFF00E676)
                        : hl ? juce::Colour (0xFF00E676) : juce::Colour (0xFF021A1A));
            g.drawRect (r, 1.0f);
        }

        g.setFont (juce::Font (11.0f, juce::Font::bold));
        wi = 0;
        for (int k = 0; k < kNumKeys; ++k)
        {
            const int midi = keyMidi (k);
            if (isBlack (midi % 12)) continue;
            juce::Rectangle<float> r (whiteW * wi, 0.0f, whiteW, b.getHeight());
            g.setColour (juce::Colour (0x6600E676));
            g.drawText (noteName (midi), r.withY (b.getHeight() - 16.0f).withHeight (14.0f), juce::Justification::centred, false);
            ++wi;
        }
    }

private:
    int  lowNote = 48;        // C3
    int  highlightNote = -1;  // none
    int  selectedCents = -1;  // Pitch-mode selection (absolute cents), -1 = none
    bool quarterTone = false;
    bool active[kNumKeys] {};

    static bool isBlack (int deg) { return deg == 1 || deg == 3 || deg == 6 || deg == 8 || deg == 10; }

    static juce::String noteName (int midi)
    {
        static const char* names[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const int idx = ((midi % 12) + 12) % 12;
        const int octave = midi / 12 - 1;
        return juce::String (names[idx]) + juce::String (octave);
    }

    static int quarterType (int d24)
    {
        d24 = (d24 % 24 + 24) % 24;
        if (d24 == 0 || d24 == 4 || d24 == 8 || d24 == 10 || d24 == 14 || d24 == 18 || d24 == 22) return 0;
        if (d24 == 2 || d24 == 6 || d24 == 12 || d24 == 16 || d24 == 20) return 1;
        return 2;
    }

    void paintQuarterTone (juce::Graphics& g)
    {
        const auto b = getLocalBounds().toFloat();
        const float w = b.getWidth() / (float) kNumKeys;

        for (int k = 0; k < kNumKeys; ++k)
        {
            juce::Rectangle<float> r (w * k, 0.0f, w, b.getHeight());
            const int t = quarterType (lowNote * 2 + k);
            juce::Colour base = (t == 0) ? juce::Colour (0xFFF5F9F8)
                              : (t == 1) ? juce::Colour (0xFF001C1C)
                                         : juce::Colour (0xFF001C1C);
            const bool hl = (highlightNote >= 0 && keyMidi (k) == highlightNote);
            const bool sel = (selectedCents >= 0 && keyCents (k) == selectedCents);
            g.setColour (active[k] ? juce::Colour (0xFF00E676)
                                   : sel ? juce::Colour (0xFF00E676)
                                   : hl ? juce::Colour (0xFF00E676) : base);
            g.fillRect (r);
            g.setColour (sel ? juce::Colour (0xFF00E676)
                        : hl ? juce::Colour (0xFF00E676) : juce::Colour (0x6600E676));
            g.drawRect (r, 1.0f);
        }

        g.setFont (juce::Font (10.0f, juce::Font::bold));
        for (int k = 0; k < kNumKeys; ++k)
        {
            if (quarterType (lowNote * 2 + k) != 0) continue;
            juce::Rectangle<float> r (w * k, 0.0f, w, b.getHeight());
            g.setColour (juce::Colour (0x6600E676));
            g.drawText (noteName (keyMidi (k)), r.withY (b.getHeight() - 15.0f).withHeight (13.0f), juce::Justification::centred, false);
        }
    }

    void press (const juce::MouseEvent& e)
    {
        const int key = keyAt (e.position.x, e.position.y);
        if (key < 0 || key >= kNumKeys || active[key]) return;
        active[key] = true;
        repaint();
        if (onKeyPressed) onKeyPressed (keyCents (key), 1.0f);
    }

    void releaseAll()
    {
        for (int k = 0; k < kNumKeys; ++k)
        {
            if (! active[k]) continue;
            active[k] = false;
            if (onKeyReleased) onKeyReleased (keyCents (k));
        }
        repaint();
    }

    int keyAt (int x, int y)
    {
        if (quarterTone)
        {
            const float w = (float) getWidth() / (float) kNumKeys;
            const int k = (int)((float) x / w);
            return (k >= 0 && k < kNumKeys) ? k : -1;
        }

        const int  numWhite = 2 * 7 + 1;
        const float whiteW  = (float) getWidth() / (float) numWhite;
        const float blackH  = (float) getHeight() * 0.6f;

        if (y < (int) blackH)
        {
            int wi = 0;
            for (int k = 0; k < kNumKeys; ++k)
            {
                if (isBlack (keyMidi (k) % 12))
                {
                    const float bx = whiteW * wi - whiteW * 0.3f;
                    if ((float) x >= bx && (float) x < bx + whiteW * 0.6f) return k;
                }
                else ++wi;
            }
        }

        int wi = 0;
        for (int k = 0; k < kNumKeys; ++k)
        {
            if (isBlack (keyMidi (k) % 12)) continue;
            if ((float) x >= whiteW * wi && (float) x < whiteW * (wi + 1)) return k;
            ++wi;
        }
        return -1;
    }
};





class SampleCard : public juce::Component
{
public:    SampleCard(juce::AudioFormatManager& formatManager)
        : formatManager(formatManager)
    {
        // Top row buttons - font size 14px to match pitch controls
        addButton.setButtonText("+");
        addButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        addButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        addButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
        addButton.setColour(juce::TextButton::textColourOnId,  juce::Colour(0xFF021A1A));
        addButton.setConnectedEdges(juce::TextButton::ConnectedOnLeft | 
juce::TextButton::ConnectedOnRight);
        // Use a custom LookAndFeel to make the + text bold and draw border
        addButton.setLookAndFeel(&boldPlusLaf);
        addAndMakeVisible(addButton);

        // Hex Edit Card header controls (visible only while hosted as overlay).
        hexOverlayTitleLabel.setText ("EDIT PAD", juce::dontSendNotification);
        hexOverlayTitleLabel.setColour (juce::Label::textColourId, juce::Colour (0xFF00E676));
        hexOverlayTitleLabel.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        hexOverlayTitleLabel.setJustificationType (juce::Justification::centredLeft);
        addChildComponent (hexOverlayTitleLabel);

        hexOverlayCloseButton.setButtonText ("Close");
        hexOverlayCloseButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF001C1C));
        hexOverlayCloseButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
        hexOverlayCloseButton.onClick = [this]
        {
            if (onHexOverlayClose) onHexOverlayClose();
        };
        addChildComponent (hexOverlayCloseButton);
        
        // Configure Prev button (top right)
        prevButton.setButtonText("Prev");
        prevButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        prevButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(prevButton);
        
        // Configure Next button (top right)
        nextButton.setButtonText("Next");
        nextButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        nextButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(nextButton);
        
        // Learn button - font size 14px
        learnButton.setButtonText("Learn");
        learnButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        learnButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        learnButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
        learnButton.setColour(juce::TextButton::textColourOnId,  juce::Colour(0xFF021A1A));
        learnButton.onClick = [this] { toggleLearnMode(); };
        addAndMakeVisible(learnButton);

        // Track-edit banner (hidden until a sequencer track is borrowed for editing).
        trackEditLabel.setFont (juce::Font (13.0f, juce::Font::bold));
        trackEditLabel.setColour (juce::Label::textColourId, juce::Colour (0xFF00E676));
        trackEditLabel.setJustificationType (juce::Justification::centredLeft);
        addChildComponent (trackEditLabel);

        trackEditApplyButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF00E676));
        trackEditApplyButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
        trackEditApplyButton.onClick = [this] { if (onTrackEditApply) onTrackEditApply(); };
        addChildComponent (trackEditApplyButton);

        trackEditCancelButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF001C1C));
        trackEditCancelButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
        trackEditCancelButton.onClick = [this] { if (onTrackEditCancel) onTrackEditCancel(); };
        addChildComponent (trackEditCancelButton);
        
        // Configure waveform area with viewport
        waveformComponent = std::make_unique<WaveformComponent>(
            formatManager, currentAudioFile, pitchOffset);
        
        // Create a container for the waveform that can be larger than the viewport
        waveformContainer = std::make_unique<juce::Component>();
        waveformContainer->addAndMakeVisible(waveformComponent.get());
        
        // Set up the viewport
        waveformViewport.setViewedComponent(waveformContainer.get(), false);
        waveformViewport.setScrollBarsShown(true, false); // Show vertical scroll bar? false, show horizontal? true
        waveformViewport.setScrollOnDragEnabled(false); // Disabled so waveform can capture mouse for marker drag
        waveformViewport.setLookAndFeel(&bigScrollbarLAF);
        defaultScrollbarThumb = waveformViewport.getHorizontalScrollBar()
                                    .findColour (juce::ScrollBar::thumbColourId);
        addAndMakeVisible(waveformViewport);
        refreshScrollbarColours();

        // ===== Waveform zoom buttons =====
        for (auto* b : { &waveAmpPlusButton, &waveAmpMinusButton,
                         &waveTimePlusButton, &waveTimeMinusButton,
                         &waveAmpResetButton, &waveTimeResetButton })
        {
            b->setRepeatSpeed (300, 70);   // press-and-hold keeps zooming
            addAndMakeVisible (*b);
        }

        waveAmpPlusButton.onClick  = [this]
        {
            if (waveformComponent) waveformComponent->nudgeWaveAmpZoom (1.25f);
            updateZoomInfo();
        };
        waveAmpMinusButton.onClick = [this]
        {
            if (waveformComponent) waveformComponent->nudgeWaveAmpZoom (0.8f);
            updateZoomInfo();
        };
        waveAmpResetButton.onClick = [this]
        {
            if (waveformComponent) waveformComponent->resetWaveAmpZoom();
            updateZoomInfo();
        };
        waveTimePlusButton.onClick = [this]
        {
            if (waveformComponent && waveformComponent->onZoomChanged)
                waveformComponent->onZoomChanged (1.25, waveformViewport.getViewPositionX()
                                                        + waveformViewport.getWidth() / 2);
        };
        waveTimeMinusButton.onClick = [this]
        {
            if (waveformComponent && waveformComponent->onZoomChanged)
                waveformComponent->onZoomChanged (0.8, waveformViewport.getViewPositionX()
                                                       + waveformViewport.getWidth() / 2);
        };
        waveTimeResetButton.onClick = [this]
        {
            waveformZoomLevel = 1.0;
            if (waveformComponent != nullptr)
                waveformComponent->setZoomLevel (1.0);
            updateWaveformSize (false);   // also resets scroll to 0
            updateZoomInfo();
            if (onZoomStateChanged)
                onZoomStateChanged (1.0, 0.0f);
        };

        // Footer zoom readout (time zoom · amplitude zoom)
        zoomInfoLabel.setJustificationType (juce::Justification::centredLeft);
        zoomInfoLabel.setFont (juce::Font (11.0f, juce::Font::bold));
        zoomInfoLabel.setColour (juce::Label::textColourId, juce::Colour (0xFFF5F9F8));
        zoomInfoLabel.setText ("Zoom 100%  \u00B7  Amp 100%", juce::dontSendNotification);
        addAndMakeVisible (zoomInfoLabel);

        // Keep zoom indicator aligned with scroll position; save scroll state on every change
        waveformViewport.onScrollChanged = [this](int scrollX)
        {
            if (waveformComponent != nullptr)
                waveformComponent->setScrollOffset(scrollX);
            updateZoomInfo();

            if (onZoomStateChanged)
                onZoomStateChanged(waveformZoomLevel, getScrollPositionNormalized());
        };

        // Empty pad overlay — shown when no sample is loaded on this pad
        emptyStateLabel.setText("No sample loaded\nUse Prev / Next to browse",
                                 juce::dontSendNotification);
        emptyStateLabel.setJustificationType(juce::Justification::centred);
        emptyStateLabel.setColour(juce::Label::textColourId,       juce::Colour(0xA6F5F9F8));
        emptyStateLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
        emptyStateLabel.setFont(juce::Font(14.0f));
        emptyStateLabel.setVisible(false);
        addAndMakeVisible(emptyStateLabel);

        // Set up fixed info labels
        topInfoLabel.setJustificationType(juce::Justification::centred);
        topInfoLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        topInfoLabel.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        addAndMakeVisible(topInfoLabel);
        
        bottomInfoLabel.setJustificationType(juce::Justification::centred);
        bottomInfoLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        bottomInfoLabel.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        addAndMakeVisible(bottomInfoLabel);
        
        // MIDI Note display - font size 14px (reduced from 16px)
        midiNoteLabel.setJustificationType(juce::Justification::centred);
        midiNoteLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        midiNoteLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
        midiNoteLabel.setTooltip("MIDI trigger note — double-click to disable");
        midiNoteLabel.addMouseListener(this, false);
        updateMidiNoteDisplay();
        addAndMakeVisible(midiNoteLabel);
        
        // MIDI Channel controls - font size 14px
        channelDownButton.setButtonText("-");
        channelDownButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        channelDownButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        channelDownButton.onClick = [this] { adjustMidiChannel(-1); };
        channelDownButton.setTooltip("Previous MIDI channel");
        addAndMakeVisible(channelDownButton);
        
        midiChannelLabel.setJustificationType(juce::Justification::centred);
        midiChannelLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        midiChannelLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
        midiChannelLabel.setTooltip("MIDI channel — double-click to disable");
        midiChannelLabel.addMouseListener(this, false);
        updateMidiChannelDisplay();
        addAndMakeVisible(midiChannelLabel);
        
        channelUpButton.setButtonText("+");
        channelUpButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        channelUpButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        channelUpButton.onClick = [this] { adjustMidiChannel(1); };
        channelUpButton.setTooltip("Next MIDI channel");
        addAndMakeVisible(channelUpButton);
        
        // Pitch adjustment controls - keep font size 14px (already correct)
        pitchDownButton.setButtonText("Down");
        pitchDownButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        pitchDownButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        // onClick fires on mouseUp — only handle if mouseDown didn't already fire the step.
        pitchDownButton.onClick = [this] { if (!pitchRepeatTimer.suppressNextClick()) adjustPitchDown(); };
        pitchDownButton.setTooltip("Lower pitch (longer duration) — hold for continuous change");
        addAndMakeVisible(pitchDownButton);
        
        pitchLabel.setJustificationType(juce::Justification::centred);
        pitchLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        pitchLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
        pitchLabel.setTooltip("Drag up/down to change pitch (5px = 1 semitone).\nDouble-click to return to the current centre (tuned note, or natural sample).");
        updatePitchDisplay(pitchOffset);
        addAndMakeVisible(pitchLabel);

        // Wire drag callbacks — run the same logic as adjustPitchUp/Down
        pitchLabel.getCurrentPitch = [this] { return pitchOffset; };
        pitchLabel.getPitchStep    = [this] { return currentPitchStepCents; };
        pitchLabel.onPitchReset    = [this] { resetPitchToCenter(); };
        pitchLabel.onPitchDragged  = [this](int newPitch)
        {
            if (newPitch != pitchOffset)
            {
                pitchOffset = newPitch;
                pitchManual = true;
                updatePitchDisplay(pitchOffset);
                listeners.call([this](Listener& l) { l.pitchOffsetChanged(pitchOffset); });
            }
        };
        pitchLabel.onDragFinished  = [this]
        {
            // pitchOffsetChanged already triggers saveCurrentSampleState in MainComponent,
            // but fire it once more on release to ensure the final value is saved.
            listeners.call([this](Listener& l) { l.pitchOffsetChanged(pitchOffset); });
        };
        
        pitchUpButton.setButtonText("Up");
        pitchUpButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
        pitchUpButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        // onClick fires on mouseUp — only handle if mouseDown didn't already fire the step.
        pitchUpButton.onClick = [this] { if (!pitchRepeatTimer.suppressNextClick()) adjustPitchUp(); };
        pitchUpButton.setTooltip("Higher pitch (shorter duration) — hold for continuous change");
        addAndMakeVisible(pitchUpButton);

        // Wire hold-to-repeat: mouseDown fires first step instantly; timer handles subsequent steps.
        pitchRepeatTimer.onUp   = [this] { adjustPitchUp(); };
        pitchRepeatTimer.onDown = [this] { adjustPitchDown(); };
        pitchRepeatTimer.attachToButtons(pitchUpButton, pitchDownButton);

        // Pitch step cycling button — cycles through step sizes: 100¢ / 50¢ / 25¢ / 33¢
        pitchStepButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676));
        pitchStepButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        pitchStepButton.setTooltip("Pitch step size: click to cycle (100=semitone, 50=quarter-tone, 25=eighth-tone, 33=third-tone)");
        pitchStepButton.onClick = [this]
        {
            static const int stepValues[] = { 100, 50, 25, 33 };
            static constexpr int numStepValues = 4;
            int currentIdx = 0;
            for (int i = 0; i < numStepValues; ++i)
                if (stepValues[i] == currentPitchStepCents) { currentIdx = i; break; }
            currentPitchStepCents = stepValues[(currentIdx + 1) % numStepValues];
            updatePitchStepButton();
            updatePitchDisplay(pitchOffset);
            listeners.call([this](Listener& l) { l.pitchStepCentsChanged(currentPitchStepCents); });
        };
        updatePitchStepButton();
        addAndMakeVisible(pitchStepButton);

        pitchStepLabel.setText("Step", juce::dontSendNotification);
        pitchStepLabel.setJustificationType(juce::Justification::centred);
        pitchStepLabel.setFont(juce::Font(10.0f));
        pitchStepLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        addAndMakeVisible(pitchStepLabel);

        stepDescriptionLabel.setText("Western semitone", juce::dontSendNotification);
        stepDescriptionLabel.setJustificationType(juce::Justification::centredRight);
        stepDescriptionLabel.setFont(juce::Font(11.0f));
        stepDescriptionLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(stepDescriptionLabel);

        // Volume knob — neutral gray, same compact style as Master Vol
        // Horizontal slider instead of a knob: same touch target, less height.
        volumeKnob.setLookAndFeel(nullptr);
        volumeKnob.setSliderStyle(juce::Slider::LinearHorizontal);
        volumeKnob.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        volumeKnob.setRange(0.0, 1.0, 0.01);
        volumeKnob.setValue(1.0, juce::dontSendNotification);
        volumeKnob.setTooltip("Volume (drag)");
        volumeKnob.setColour(juce::Slider::backgroundColourId, juce::Colour(0xFF021A1A));
        volumeKnob.setColour(juce::Slider::trackColourId,      juce::Colour(0xFF00E676));
        volumeKnob.setColour(juce::Slider::thumbColourId,      juce::Colour(0xFFF5F9F8));
        volumeKnob.setDoubleClickReturnValue(true, 1.0); // double-click resets to 100%
        volumeKnob.onValueChange = [this] {
            float v = (float)volumeKnob.getValue();
            volValueLabel.setText(juce::String(juce::roundToInt(v * 100)) + "%",
                                  juce::dontSendNotification);
            listeners.call([this, v](Listener& l) { l.volumeChanged(v); });
        };
        volumeKnob.onDragStart = [this] { isVolKnobDragging = true; };
        volumeKnob.onDragEnd   = [this] { isVolKnobDragging = false; };
        volumeKnob.addMouseListener(this, false); // SampleCard::mouseDoubleClick flashes volValueLabel
        addAndMakeVisible(volumeKnob);

        volumeLabel.setText("Vol", juce::dontSendNotification);
        volumeLabel.setJustificationType(juce::Justification::centredRight);
        volumeLabel.setFont(juce::Font(11.0f));
        volumeLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(volumeLabel);

        volValueLabel.setText("100%", juce::dontSendNotification);
        volValueLabel.setJustificationType(juce::Justification::centredLeft);
        volValueLabel.setFont(juce::Font(10.0f));
        volValueLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(volValueLabel);

        // Start point knob — deep red matching the start marker (#CC0000), white indicator
        startKnob.setLookAndFeel(&compactKnobLaf);
        startKnob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        startKnob.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        startKnob.setRange(0.0, 1.0, 0.001);
        startKnob.setValue(0.0, juce::dontSendNotification);
        startKnob.setTooltip("Start point (drag to set sample start)");
        startKnob.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xFF001C1C));
        startKnob.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xFFF5F9F8));
        startKnob.setColour(juce::Slider::thumbColourId, juce::Colour(0xFFF5F9F8));
        startKnob.onValueChange = [this] {
            double seconds = startKnob.getValue() * originalDuration;
            seconds = applyGridSnap(seconds, true);
            float norm = (float)juce::jlimit(0.0, 1.0,
                originalDuration > 0.0 ? seconds / originalDuration : startKnob.getValue());
            startPointNormalized = norm;
            startKnob.setValue(norm, juce::dontSendNotification);
            if (waveformComponent != nullptr)
                waveformComponent->setStartMarker(norm);
            notifyStartPointChanged();
        };
        addAndMakeVisible(startKnob);

        startKnobLabel.setText("Start", juce::dontSendNotification);
        startKnobLabel.setJustificationType(juce::Justification::centredRight);
        startKnobLabel.setFont(juce::Font(11.0f));
        startKnobLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(startKnobLabel);

        // Wire start marker drag → knob + listeners
        waveformComponent->onMarkerDragged = [this](float newNorm) {
            if (gridSnapEnabled && originalDuration > 0.0)
            {
                double seconds = newNorm * originalDuration;
                seconds = applyGridSnap(seconds, true);
                newNorm = (float)juce::jlimit(0.0, 1.0, seconds / originalDuration);
            }
            startPointNormalized = newNorm;
            startKnob.setValue(newNorm, juce::dontSendNotification);
            notifyStartPointChanged();
        };

        // End point knob — cyan matching the end marker (#00AACC), white indicator
        endKnob.setLookAndFeel(&compactKnobLaf);
        endKnob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        endKnob.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        endKnob.setRange(0.0, 1.0, 0.001);
        endKnob.setValue(1.0, juce::dontSendNotification);
        endKnob.setTooltip("End point (drag to set sample end)");
        endKnob.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xFF001C1C));
        endKnob.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xFF00E676));
        endKnob.setColour(juce::Slider::thumbColourId, juce::Colour(0xFF00E676));
        endKnob.onValueChange = [this] {
            double seconds = endKnob.getValue() * originalDuration;
            seconds = applyGridSnap(seconds, false);
            float norm = (float)juce::jlimit(0.0, 1.0,
                originalDuration > 0.0 ? seconds / originalDuration : endKnob.getValue());
            endPointNormalized = norm;
            endKnob.setValue(norm, juce::dontSendNotification);
            if (waveformComponent != nullptr)
                waveformComponent->setEndMarker(norm);
            notifyEndPointChanged();
        };
        addAndMakeVisible(endKnob);

        endKnobLabel.setText("End", juce::dontSendNotification);
        endKnobLabel.setJustificationType(juce::Justification::centredRight);
        endKnobLabel.setFont(juce::Font(11.0f));
        endKnobLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(endKnobLabel);

        // Wire end marker drag → knob + listeners
        waveformComponent->onEndMarkerDragged = [this](float newNorm) {
            if (gridSnapEnabled && originalDuration > 0.0)
            {
                double seconds = newNorm * originalDuration;
                seconds = applyGridSnap(seconds, false);
                newNorm = (float)juce::jlimit(0.0, 1.0, seconds / originalDuration);
            }
            endPointNormalized = newNorm;
            endKnob.setValue(newNorm, juce::dontSendNotification);
            notifyEndPointChanged();
        };

        // Zoom: the marked region is what matters, so every zoom step keeps the
        // start/end markers in view — both of them while they fit, otherwise the
        // view centres on their midpoint instead of on the cursor.
        waveformComponent->onZoomChanged = [this](double factor, int mouseXInComponent)
        {
            juce::ignoreUnused (mouseXInComponent);

            waveformZoomLevel = juce::jlimit(1.0, 100.0, waveformZoomLevel * factor);
            updateWaveformSize(true); // preserve scroll — we set it below

            const int newContainerWidth = waveformContainer->getWidth();
            const int viewportW         = waveformViewport.getWidth();
            const int maxScroll         = juce::jmax (0, newContainerWidth - viewportW);

            if (waveformComponent != nullptr && viewportW > 0)
            {
                const int actualW = waveformComponent->getMarkerPixelWidth();
                constexpr int margin = 14;

                int x0 = 4 + (int) std::round (waveformComponent->getStartMarkerNormalized() * actualW);
                int x1 = 4 + (int) std::round (waveformComponent->getEndMarkerNormalized()   * actualW);
                if (x1 < x0)
                    std::swap (x0, x1);

                juce::ignoreUnused (margin);
                const int target = (x0 + x1) / 2 - viewportW / 2;   // centre the marked region

                waveformViewport.setViewPosition (juce::jlimit (0, maxScroll, target), 0);
            }

            updateZoomInfo();

            if (onZoomStateChanged)
                onZoomStateChanged(waveformZoomLevel, getScrollPositionNormalized());
        };

        // Zoom reset: double-click on waveform area
        waveformComponent->onZoomReset = [this]()
        {
            waveformZoomLevel = 1.0;
            updateWaveformSize(false); // also resets scroll to 0
            updateZoomInfo();
            if (onZoomStateChanged)
                onZoomStateChanged(1.0, 0.0f);
        };

        // Loop toggle button — left of Start knob in pitch row
        loopButton.setButtonText("Loop");
        loopButton.setClickingTogglesState(true);
        loopButton.setToggleState(false, juce::dontSendNotification);
        loopButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        loopButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
        loopButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        loopButton.setColour(juce::TextButton::textColourOnId,  juce::Colour(0xFF021A1A));
        loopButton.onClick = [this] {
            bool isOn = loopButton.getToggleState();
            if (waveformComponent != nullptr)
                waveformComponent->setLoopHighlight(isOn);
            // If Loop is turned OFF while Bounce is ON, turn Bounce OFF too.
            if (!isOn && bounceEnabledState) {
                bounceEnabledState = false;
                bounceButton.setToggleState(false, juce::dontSendNotification);
                listeners.call([](Listener& l) { l.bounceEnabledChanged(false); });
            }
            listeners.call([isOn](Listener& l) { l.loopEnabledChanged(isOn); });
        };
        addAndMakeVisible(loopButton);

        // Freeze button — left of Loop button in pitch row
        // Manual toggle state (setClickingTogglesState false) — we manage isFreezeActive ourselves
        // so the double-tap can override the toggle without any JUCE state fighting us.
        freezeButton.setButtonText("Freeze");
        freezeButton.setClickingTogglesState(false);
        applyFreezeButtonStyle(false);
        // FIX 4: instant visual on mouseDown — button lights up/dims before any audio work.
        freezeButton.addMouseListener(this, false);
        freezeButton.onClick = [this]
        {
            const juce::int64 now = static_cast<juce::int64>(juce::Time::getMillisecondCounter());
            if (lastFreezeTapMs != 0 && (now - lastFreezeTapMs) < 400)
            {
                // Double tap — panic reset: turn off both freeze and loop
                lastFreezeTapMs = 0;
                const bool wasFreeze = isFreezeActive;
                isFreezeActive = false;
                loopWasOnBeforeFreeze = false;

                // Flash white, then restore OFF style after 200 ms
                freezeButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFFF5F9F8));
                freezeButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
                juce::Timer::callAfterDelay(200, [this] { applyFreezeButtonStyle(false); });

                // Turn loop off
                setLoopEnabled(false);
                listeners.call([](Listener& l) { l.loopEnabledChanged(false); });

                // Notify freeze off (only if it was actually on — avoids redundant allNotesOff)
                if (wasFreeze)
                    listeners.call([](Listener& l) { l.freezeChanged(false); });
            }
            else
            {
                lastFreezeTapMs = now;
                toggleFreeze();
            }
        };
        addAndMakeVisible(freezeButton);

        // One Shot button — plays sample fully through regardless of note duration
        oneShotButton.setClickingTogglesState(true);
        oneShotButton.setToggleState(false, juce::dontSendNotification);
        oneShotButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        oneShotButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676)); // warm amber
        oneShotButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        oneShotButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        oneShotButton.setTooltip("One Shot: sample plays fully through regardless of note length. Overrides Loop.");
        oneShotButton.onClick = [this] {
            oneShotEnabled = oneShotButton.getToggleState();
            listeners.call([this](Listener& l) { l.oneShotEnabledChanged(oneShotEnabled); });
        };
        addAndMakeVisible(oneShotButton);

        // Reverse playback button — plays sample backwards from End to Start
        reverseButton.setClickingTogglesState(true);
        reverseButton.setToggleState(false, juce::dontSendNotification);
        reverseButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        reverseButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676)); // bright orange
        reverseButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        reverseButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        reverseButton.setTooltip("Reverse: play sample backwards from End to Start");
        reverseButton.onClick = [this] {
            reverseEnabledState = reverseButton.getToggleState();
            // Mutually exclusive with Bounce: turning Rev ON turns Bnc OFF.
            if (reverseEnabledState && bounceEnabledState) {
                bounceEnabledState = false;
                bounceButton.setToggleState(false, juce::dontSendNotification);
                listeners.call([](Listener& l) { l.bounceEnabledChanged(false); });
            }
            listeners.call([this](Listener& l) { l.reverseEnabledChanged(reverseEnabledState); });
        };
        addAndMakeVisible(reverseButton);

        // Bounce (ping-pong) playback button — mutually exclusive with Rev
        bounceButton.setClickingTogglesState(true);
        bounceButton.setToggleState(false, juce::dontSendNotification);
        bounceButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        bounceButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676)); // bright purple
        bounceButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        bounceButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        bounceButton.setTooltip("Bounce: ping-pong loop between Start and End markers (requires Loop)");
        bounceButton.onClick = [this] {
            bounceEnabledState = bounceButton.getToggleState();
            if (bounceEnabledState) {
                // Mutually exclusive with Rev: turning Bnc ON turns Rev OFF.
                if (reverseEnabledState) {
                    reverseEnabledState = false;
                    reverseButton.setToggleState(false, juce::dontSendNotification);
                    listeners.call([](Listener& l) { l.reverseEnabledChanged(false); });
                }
                // Bounce requires Loop: auto-enable Loop if it isn't already on.
                if (!loopButton.getToggleState()) {
                    loopButton.setToggleState(true, juce::dontSendNotification);
                    if (waveformComponent != nullptr)
                        waveformComponent->setLoopHighlight(true);
                    listeners.call([](Listener& l) { l.loopEnabledChanged(true); });
                }
            }
            listeners.call([this](Listener& l) { l.bounceEnabledChanged(bounceEnabledState); });
        };
        addAndMakeVisible(bounceButton);

        // MNFreeze (MIDI Note Freeze) — toggle: incoming MIDI note toggles freeze+loop on/off.
        // Velocity of the triggering note scales the loop volume.
        mnFreezeButton.setClickingTogglesState(true);
        mnFreezeButton.setToggleState(false, juce::dontSendNotification);
        mnFreezeButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        mnFreezeButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676)); // ice blue — matches freeze active dot
        mnFreezeButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        mnFreezeButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        mnFreezeButton.setTooltip("MIDI Note Freeze: next incoming MIDI note toggles this pad's freeze loop on/off. Note velocity sets loop volume.");
        mnFreezeButton.onClick = [this] {
            mnFreezeEnabled = mnFreezeButton.getToggleState();
            listeners.call([this](Listener& l) { l.mnFreezeEnabledChanged(mnFreezeEnabled); });
        };
        addAndMakeVisible(mnFreezeButton);

        // Choke group — cycle 0 (none) .. 16.  Pads in the same group cut each other.
        chokeButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        chokeButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        chokeButton.setTooltip("Choke group: pads in the same group cut each other (open/closed hat). Cycles 0-16.");
        chokeButton.onClick = [this]
        {
            chokeGroupValue = (chokeGroupValue + 1) % 17;
            chokeButton.setButtonText (chokeGroupValue == 0 ? "Choke 0" : "Choke " + juce::String (chokeGroupValue));
            listeners.call([this](Listener& l) { l.chokeGroupChanged (chokeGroupValue); });
        };
        addAndMakeVisible (chokeButton);

        // Trim button — orange-red to indicate a new-file-creating (irreversible) action
        trimButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676));
        trimButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        trimButton.setTooltip("Write a new WAV file containing only the audio between the Start and End markers");
        trimButton.onClick = [this] {
            if (onTrimRequested)
                onTrimRequested();
        };
        addAndMakeVisible(trimButton);

        // Slice button — splits the current sample across pads at its transients.
        sliceButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676));
        sliceButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        sliceButton.setTooltip("Slice this sample across pads at its detected transients");
        sliceButton.onClick = [this] {
            if (onSliceRequested)
                onSliceRequested();
        };
        addAndMakeVisible(sliceButton);

        // Scale button — throws a musical scale across the 16 pads from this sample.
        scaleButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        scaleButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        scaleButton.setTooltip("Throw a scale across pads from this pad's sample (tuned or natural). Choose scale type and how many pads to fill.");
        scaleButton.onClick = [this] {
            if (onScaleRequested)
                onScaleRequested();
        };
        addAndMakeVisible(scaleButton);

        // Shuffle button — randomises all 16 pad positions (with confirmation).
        shuffleButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        shuffleButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        shuffleButton.setTooltip("Randomly shuffle all 16 pads into a new order (asks before shuffling)");
        shuffleButton.onClick = [this] {
            if (onShuffleRequested)
                onShuffleRequested();
        };
        addAndMakeVisible(shuffleButton);

        // Slice/scale reset — restores the source pad to the full sample and clears
        // the other sliced/scaled pads, so a different pad can become the root.
        sliceResetButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFFD9534F));
        sliceResetButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        sliceResetButton.setTooltip("Reset the spread: restore the source pad and clear the other sliced/scaled pads");
        sliceResetButton.onClick = [this] {
            if (onSliceResetRequested)
                onSliceResetRequested();
        };
        addAndMakeVisible(sliceResetButton);

        // Keys toggle — chromatic keyboard mode for the current pad's sample.
        keysButton.setClickingTogglesState(true);
        keysButton.setToggleState(false, juce::dontSendNotification);
        keysButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        keysButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
        keysButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        keysButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        keysButton.setTooltip("Chromatic keyboard: play this pad's sample across a 2-octave keyboard");
        keysButton.onClick = [this]
        {
            setKeysEnabled (keysButton.getToggleState(), /*notify=*/true);
        };
        addAndMakeVisible(keysButton);

        // Keyboard callbacks: absolute pitch → offset from the sample's note, then
        // play or re-pitch (MainComponent decides).
        keyboard.onKeyPressed = [this](int absCents, float vel)
        {
            const int offset = absCents - keyboardCenterCents;
            if (keysPitchMode)
            {
                // Select pitch: re-pitch the sample to this key, then sound it at
                // the root note (the freshly-set pitch offset does the transposing).
                if (onKeysPitchSelected) onKeysPitchSelected(offset);

                // Remember where we landed: the keyboard centre is now this note,
                // and it gets the "selection" colour so you can see which note
                // you are at.
                keyboardCenterNote  = (int) std::round (absCents / 100.0);
                keyboardCenterCents = absCents;
                keyboard.setSelectedCents (absCents);
                centerPitchOffset   = pitchOffset;   // new centre for pitch-label reset

                if (onKeysNoteOn) onKeysNoteOn(0, vel);
            }
            else
            {
                if (onKeysNoteOn) onKeysNoteOn(offset, vel);
            }
        };
        keyboard.onKeyReleased = [this](int absCents)
        {
            const int offset = absCents - keyboardCenterCents;
            if (onKeysNoteOff) onKeysNoteOff(offset);
        };
        addChildComponent(keyboard);

        // Keys mode controls: Play / Pitch + quarter-tone toggle (shown with the keyboard).
        auto styleKeysMode = [this](juce::TextButton& b, juce::Colour on)
        {
            b.setClickingTogglesState(true);
            b.setToggleState(false, juce::dontSendNotification);
            b.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
            b.setColour(juce::TextButton::buttonOnColourId, on);
            b.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
            b.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        };
        styleKeysMode(keysPlayButton,  juce::Colour(0xFF00E676));
        styleKeysMode(keysPitchButton, juce::Colour(0xFF00E676));
        styleKeysMode(keysQuarterButton, juce::Colour(0xFF00E676));
        keysPlayButton.setToggleState(true, juce::dontSendNotification);   // default = play
        keysPlayButton.setTooltip("Play mode: tapping keys performs the sample");
        keysPitchButton.setTooltip("Pitch mode: tapping a key re-pitches the sample to that note");
        keysQuarterButton.setTooltip("Quarter-tone keyboard (24 notes per octave)");
        keysPlayButton.onClick = [this] {
            keysPitchMode = false;
            keysPlayButton.setToggleState(true, juce::dontSendNotification);
            keysPitchButton.setToggleState(false, juce::dontSendNotification);
        };
        keysPitchButton.onClick = [this] {
            keysPitchMode = true;
            keysPitchButton.setToggleState(true, juce::dontSendNotification);
            keysPlayButton.setToggleState(false, juce::dontSendNotification);
        };
        keysQuarterButton.onClick = [this] {
            keysQuarterTone = keysQuarterButton.getToggleState();
            keyboard.setQuarterTone(keysQuarterTone);
        };

        // Octave navigation.
        styleKeysMode(keysOctDownButton, juce::Colour(0xFF00E676));
        styleKeysMode(keysOctUpButton,   juce::Colour(0xFF00E676));
        keysOctDownButton.setTooltip("Shift the keyboard down one octave");
        keysOctUpButton.setTooltip("Shift the keyboard up one octave");
        keysOctDownButton.onClick = [this] { keyboard.nudgeOctave (-1); };
        keysOctUpButton.onClick   = [this] { keyboard.nudgeOctave (+1); };

        addChildComponent(keysPlayButton);
        addChildComponent(keysPitchButton);
        addChildComponent(keysQuarterButton);
        addChildComponent(keysOctDownButton);
        addChildComponent(keysOctUpButton);

        // Toast label — overlays footer with brief confirmation/error messages (auto-hides after 2s)
        toastLabel.setJustificationType(juce::Justification::centred);
        toastLabel.setFont(juce::Font(11.0f));
        toastLabel.setColour(juce::Label::textColourId,       juce::Colour(0xFFF5F9F8));
        toastLabel.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        toastLabel.setVisible(false);
        addAndMakeVisible(toastLabel);

        // Grid snap toggle — snaps markers to nearest grid division
        gridSnapButton.setClickingTogglesState(true);
        gridSnapButton.setToggleState(false, juce::dontSendNotification);
        gridSnapButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        gridSnapButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
        gridSnapButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        gridSnapButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        gridSnapButton.setTooltip("Snap markers to grid time divisions");
        gridSnapButton.onClick = [this]
        {
            gridSnapEnabled = gridSnapButton.getToggleState();
            updateGridResolutionButtonState();
            if (waveformComponent != nullptr)
                waveformComponent->setGridResolution(gridSnapEnabled, getGridInterval());
            listeners.call([this](Listener& l) { l.gridSnapChanged(gridSnapEnabled); });
        };
        addAndMakeVisible(gridSnapButton);

        // Grid resolution cycling button — to the right of Grid button
        updateGridResolutionButton();  // sets text + colors based on initial state
        gridResolutionButton.setTooltip("Grid resolution — click to cycle: 1ms \xe2\x86\x92 10ms \xe2\x86\x92 50ms \xe2\x86\x92 100ms \xe2\x86\x92 500ms \xe2\x86\x92 1s");
        gridResolutionButton.onClick = [this]
        {
            gridResolutionIndex = (gridResolutionIndex + 1) % numGridResolutions;
            updateGridResolutionButton();
            if (waveformComponent != nullptr)
                waveformComponent->setGridResolution(gridSnapEnabled, getGridInterval());
            listeners.call([this](Listener& l) { l.gridResolutionChanged(gridResolutionIndex); });
        };
        addAndMakeVisible(gridResolutionButton);

        // Tune button — auto pitch detection
        tuneButton.setButtonText("Tune");
        tuneButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        tuneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        tuneButton.setTooltip("Detect fundamental pitch and auto-tune.\nTap again (when tuned) to reset to the natural file sound.");
        tuneButton.onClick = [this] { startTuneOrReset(); };
        addAndMakeVisible(tuneButton);

        // Transient detection toggle — enables/disables the whole transient subsystem
        detectionToggleButton.setClickingTogglesState(true);
        detectionToggleButton.setToggleState(true, juce::dontSendNotification);
        detectionToggleButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        detectionToggleButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
        detectionToggleButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        detectionToggleButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        detectionToggleButton.setTooltip("Enable / disable transient detection");
        detectionToggleButton.onClick = [this]
        {
            transientDetectionEnabled = detectionToggleButton.getToggleState();
            updateTransientControlsState();
            // FIX 3: notify MainComponent so it can save to disk
            listeners.call([this](Listener& l) { l.transientDetectionEnabledChanged(transientDetectionEnabled); });
        };
        addAndMakeVisible(detectionToggleButton);

        // Transient snap buttons — snap start marker to nearest transient (orange-red)
        prevTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
        prevTransientButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        prevTransientButton.setTooltip("Snap start to previous transient");
        prevTransientButton.onClick = [this] { snapToPrevTransient(); };
        addAndMakeVisible(prevTransientButton);

        nextTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
        nextTransientButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        nextTransientButton.setTooltip("Snap start to next transient");
        nextTransientButton.onClick = [this] { snapToNextTransient(); };
        addAndMakeVisible(nextTransientButton);

        // End marker transient snap buttons (cyan-blue)
        prevEndTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
        prevEndTransientButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        prevEndTransientButton.setTooltip("Snap end to previous transient");
        prevEndTransientButton.onClick = [this] { snapEndToPrevTransient(); };
        addAndMakeVisible(prevEndTransientButton);

        nextEndTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
        nextEndTransientButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        nextEndTransientButton.setTooltip("Snap end to next transient");
        nextEndTransientButton.onClick = [this] { snapEndToNextTransient(); };
        addAndMakeVisible(nextEndTransientButton);

        // Sensitivity — drag label (1.5–10×), controls transient detection threshold
        sensDragLabel.setJustificationType(juce::Justification::centredLeft);
        sensDragLabel.setFont(juce::Font(11.0f, juce::Font::bold));
        sensDragLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        sensDragLabel.setTooltip("Transient sensitivity: drag up/down (low=many transients, high=only strong hits). Double-tap = 4.0x");
        sensDragLabel.setSens(transientThreshold);
        sensDragLabel.onSensDragged = [this](double v) {
            transientThreshold = v;   // light: just store the value while dragging
        };
        sensDragLabel.onSensReleased = [this](double v) {
            transientThreshold = v;
            if (currentAudioFile.existsAsFile())
                detectTransients(currentAudioFile);
        };
        addAndMakeVisible(sensDragLabel);

        transientCountLabel.setText("T: 0", juce::dontSendNotification);
        transientCountLabel.setJustificationType(juce::Justification::centred);
        transientCountLabel.setFont(juce::Font(10.0f));
        transientCountLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        addAndMakeVisible(transientCountLabel);

        // ===== TAB BAR =====
        auto setupTab = [](TerminalTabButton& btn, bool active)
        {
            btn.setActive(active);
        };
        setupTab(controlsTabButton, true);
        controlsTabButton.onClick = [this] { setActiveTab(0); };
        addAndMakeVisible(controlsTabButton);

        setupTab(adsrTabButton, false);
        adsrTabButton.onClick = [this] { setActiveTab(1); };
        addAndMakeVisible(adsrTabButton);

        setupTab(eqTabButton, false);
        eqTabButton.onClick = [this] { setActiveTab(2); };
        addAndMakeVisible(eqTabButton);

        setupTab(recTabButton, false);
        recTabButton.onClick = [this] { setActiveTab(3); };
        addAndMakeVisible(recTabButton);

        recContent = std::make_unique<RecControlPanel>(*this);
        recContent->setVisible(false);
        addAndMakeVisible(*recContent);

        // ===== SEQ TAB (per-bank step sequencer — silent shell in Phase 1) =====
        setupTab(seqTabButton, false);
        seqTabButton.onClick = [this] { setActiveTab(4); };
        addAndMakeVisible(seqTabButton);

        // ===== LOOPER TAB (single stereo loop track) =====
        setupTab(looperTabButton, false);
        looperTabButton.onClick = [this] { setActiveTab(5); };
        addAndMakeVisible(looperTabButton);

        looperContent = std::make_unique<LooperControlPanel>();
        looperContent->onLoopRec = [this] { listeners.call([](Listener& l) { l.looperStartRequested(); }); };
        looperContent->onStop    = [this] { listeners.call([](Listener& l) { l.looperStopRequested(); }); };
        looperContent->onPlay    = [this] { listeners.call([](Listener& l) { l.looperPlayRequested(); }); };
        looperContent->onClear   = [this] { listeners.call([](Listener& l) { l.looperClearRequested(); }); };
        looperContent->onVolumeChanged = [this] (float v)
        {
            listeners.call([v](Listener& l) { l.looperVolumeChanged(v); });
        };
        looperContent->onOverdubRequested = [this]
        {
            listeners.call([](Listener& l) { l.looperOverdubRequested(); });
        };
        looperContent->onUndoRequested = [this]
        {
            listeners.call([](Listener& l) { l.looperUndoRequested(); });
        };
        looperContent->onSourceChanged = [this] (int mode)
        {
            listeners.call([mode](Listener& l) { l.looperSourceChanged(mode); });
        };
        looperContent->onStoreRequested = [this]
        {
            listeners.call([](Listener& l) { l.looperStoreRequested(); });
        };
        looperContent->onLoadRequested = [this] (int kind, int index)
        {
            listeners.call([kind, index](Listener& l) { l.looperLoadRequested(kind, index); });
        };
        looperContent->onLoopSelected = [this] (int kind, int index)
        {
            listeners.call([kind, index](Listener& l) { l.looperLoopSelected(kind, index); });
        };
        looperContent->onDeleteRequested = [this] (int kind, int index)
        {
            listeners.call([kind, index](Listener& l) { l.looperDeleteRequested(kind, index); });
        };
        looperContent->onTrackSelected = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperTrackSelected(track); });
        };
        looperContent->onFeedbackChanged = [this] (float feedback)
        {
            listeners.call([feedback](Listener& l) { l.looperFeedbackChanged(feedback); });
        };
        looperContent->onReverseToggled = [this] (bool reverse)
        {
            listeners.call([reverse](Listener& l) { l.looperReverseRequested(reverse); });
        };
        looperContent->onDoubleLength = [this]
        {
            listeners.call([](Listener& l) { l.looperDoubleLengthRequested(); });
        };
        looperContent->onHalfLength = [this]
        {
            listeners.call([](Listener& l) { l.looperHalfLengthRequested(); });
        };
        looperContent->onQuantizeToggled = [this] (bool enabled)
        {
            listeners.call([enabled](Listener& l) { l.looperQuantizeChanged(enabled); });
        };
        looperContent->onQuantizeModeChanged = [this] (int mode)
        {
            listeners.call([mode](Listener& l) { l.looperQuantizeModeChanged(mode); });
        };
        looperContent->onCountInToggled = [this] (bool enabled)
        {
            listeners.call([enabled](Listener& l) { l.looperCountInChanged(enabled); });
        };
        looperContent->onLoopLengthBarsChanged = [this] (int bars)
        {
            listeners.call([bars](Listener& l) { l.looperLengthBarsChanged(bars); });
        };
        looperContent->onTrackRecord = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperTrackRecordRequested(track); });
        };
        looperContent->onTrackOverdub = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperTrackOverdubRequested(track); });
        };
        looperContent->onTrackPlay = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperTrackPlayRequested(track); });
        };
        looperContent->onTrackStop = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperTrackStopRequested(track); });
        };
        looperContent->onTrackVolumeChanged = [this] (int track, float volume)
        {
            listeners.call([track, volume](Listener& l) { l.looperTrackVolumeChanged(track, volume); });
        };
        looperContent->onTrackFeedbackChanged = [this] (int track, float feedback)
        {
            listeners.call([track, feedback](Listener& l) { l.looperTrackFeedbackChanged(track, feedback); });
        };
        looperContent->onTrackReverseToggled = [this] (int track, bool reverse)
        {
            listeners.call([track, reverse](Listener& l) { l.looperTrackReverseChanged(track, reverse); });
        };
        looperContent->onTrackDouble = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperTrackDoubleRequested(track); });
        };
        looperContent->onTrackHalf = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperTrackHalfRequested(track); });
        };
        looperContent->onLooperMidiChannelChanged = [this] (int channel)
        {
            listeners.call([channel](Listener& l) { l.looperMidiChannelChanged(channel); });
        };
        looperContent->onClearTrack = [this] (int track)
        {
            listeners.call([track](Listener& l) { l.looperClearTrackRequested(track); });
        };
        looperContent->onClearAll = [this]
        {
            listeners.call([](Listener& l) { l.looperClearAllRequested(); });
        };
        looperContent->onTapTempo = [this]
        {
            listeners.call([](Listener& l) { l.looperTapTempoRequested(); });
        };
        looperContent->onBpmNudge = [this] (int delta)
        {
            listeners.call([delta](Listener& l) { l.looperBpmNudgeRequested(delta); });
        };
        // Metronome controls on the Loop tab drive the same global metronome
        // as the Rec and Seq tabs.
        looperContent->onMetronomeToggled = [this] (bool on)
        {
            const double bpm = getMetronomeBpm ? getMetronomeBpm() : 120.0;
            listeners.call([on, bpm](Listener& l) { l.metronomeStandaloneChanged(on, bpm); });
        };
        looperContent->onMetronomeVolumeChanged = [this] (float vol)
        {
            listeners.call([vol](Listener& l) { l.metronomeVolumeChanged(vol); });
        };
        // Monitor controls on the Loop tab drive the same global monitor state
        // as the Rec tab.
        looperContent->onMonitorChanged = [this] (bool on)
        {
            listeners.call([on](Listener& l) { l.monitorChanged(on); });
        };
        looperContent->onMonitorRouteChanged = [this] (int id)
        {
            listeners.call([id](Listener& l) { l.monitorRouteChanged(id); });
        };
        looperContent->onMonitorVolumeChanged = [this] (float vol)
        {
            listeners.call([vol](Listener& l) { l.monitorVolumeChanged(vol); });
        };
        looperContent->setVisible(false);
        addAndMakeVisible(*looperContent);

        // Touch-sized < / > to step through the tab pages without hitting a
        // specific (small) tab button.
        for (auto* nav : { &tabPrevButton, &tabNextButton })
        {
            nav->setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
            nav->setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
            addAndMakeVisible(*nav);
        }
        tabPrevButton.onClick = [this] { changeControlsPage(-1); };
        tabNextButton.onClick = [this] { changeControlsPage(+1); };

        seqContent = std::make_unique<SeqControlPanel>();
        seqContent->onEdited = [this] { if (onSequenceEdited) onSequenceEdited(); };
        // Metro controls on the Seq tab drive the same listeners the Rec tab uses,
        // so both tabs control one metronome (kept in sync by MainComponent).
        seqContent->onMetronomeToggled = [this](bool on)
        {
            const double bpm = getMetronomeBpm ? getMetronomeBpm() : 120.0;
            listeners.call([on, bpm](Listener& l) { l.metronomeStandaloneChanged(on, bpm); });
        };
        seqContent->onMetronomeVolumeChanged = [this](float vol)
        {
            listeners.call([vol](Listener& l) { l.metronomeVolumeChanged(vol); });
        };
        // Tap tempo on the Seq tab drives the same tempo the Rec tab uses.
        seqContent->onTempoChanged = [this](double bpm)
        {
            const bool on = getMetronomeOn ? getMetronomeOn() : false;
            listeners.call([on, bpm](Listener& l) { l.metronomeStandaloneChanged(on, bpm); });
        };
        seqContent->onSwingChanged = [this](float swing)
        {
            if (onSwingChanged) onSwingChanged (swing);
        };
        seqContent->onCountInChanged = [this](int bars)
        {
            if (onCountInChanged) onCountInChanged (bars);
        };
        // Tempo source ("song") selection and management on the Seq tab.
        seqContent->onTempoSourceChosen   = [this](int group)
        {
            if (onTempoSourceChosen) onTempoSourceChosen (group);
        };
        seqContent->onNewSongRequested    = [this] { if (onNewSongRequested)    onNewSongRequested(); };
        seqContent->onRenameSongRequested = [this] { if (onRenameSongRequested) onRenameSongRequested(); };
        seqContent->onDeleteSongRequested = [this] { if (onDeleteSongRequested) onDeleteSongRequested(); };

        // Transport — the playback pool lives in MainComponent.
        seqContent->onPlayRequested  = [this] { if (onSeqPlayRequested) onSeqPlayRequested(); };
        seqContent->onStopRequested  = [this] { if (onSeqStopRequested) onSeqStopRequested(); };
        seqContent->getPlayheadTicks = [this]
        {
            return getSeqPlayheadTicks ? getSeqPlayheadTicks() : -1.0;
        };
        seqContent->getPlayheadSongTicks = [this]
        {
            return getSeqPlayheadSongTicks ? getSeqPlayheadSongTicks() : -1.0;
        };
        seqContent->onSyncClickToggled = [this] (bool on)
        {
            if (onSyncClickToggled) onSyncClickToggled (on);
        };
        seqContent->onSeqVolumeChanged = [this] (float v)
        {
            if (onSeqVolumeChanged) onSeqVolumeChanged (v);
        };
        seqContent->onTimeSigChanged = [this] (int num, int den)
        {
            if (onSeqTimeSigChanged) onSeqTimeSigChanged (num, den);
        };
        seqContent->onAuditionTrack = [this] (int track)
        {
            if (onSeqAuditionTrack) onSeqAuditionTrack (track);
        };
        seqContent->onAuditionEndTrack = [this] (int track)
        {
            if (onSeqAuditionEnd) onSeqAuditionEnd (track);
        };
        seqContent->onTrackAction = [this] (int track, SeqTrackAction a)
        {
            if (onSeqTrackAction) onSeqTrackAction (track, a);
        };
        seqContent->onEraseRequested = [this]
        {
            if (onSeqEraseRequested) onSeqEraseRequested();
        };
        seqContent->onClearRequested = [this]
        {
            if (onSeqClearRequested) onSeqClearRequested();
        };
        seqContent->onFromPadsRequested = [this]
        {
            if (onSeqFromPadsRequested) onSeqFromPadsRequested();
        };
        seqContent->onUndoRequested = [this]
        {
            if (onSeqUndoRequested) onSeqUndoRequested();
        };
        seqContent->setVisible(false);
        addAndMakeVisible(*seqContent);

        eqPlaceholderLabel.setText("Coming soon", juce::dontSendNotification);
        eqPlaceholderLabel.setJustificationType(juce::Justification::centred);
        eqPlaceholderLabel.setFont(juce::Font(16.0f, juce::Font::italic));
        eqPlaceholderLabel.setColour(juce::Label::textColourId, juce::Colour(0xA6F5F9F8));
        addAndMakeVisible(eqPlaceholderLabel);
        eqPlaceholderLabel.setVisible(false);

        // ===== ADSR CONTROLS =====
        adsrEnableButton.setClickingTogglesState(true);
        adsrEnableButton.setToggleState(false, juce::dontSendNotification);
        adsrEnableButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        adsrEnableButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676)); // fuchsia ON
        adsrEnableButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        adsrEnableButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        adsrEnableButton.setTooltip("Enable / disable ADSR envelope shaping");
        adsrEnableButton.onClick = [this]
        {
            adsrEnabled = adsrEnableButton.getToggleState();
            updateAdsrControlsState();
            if (waveformComponent != nullptr)
                waveformComponent->setAdsrOverlay(adsrEnabled, adsrAttackMs, adsrDecayMs, adsrSustain, adsrReleaseMs);
            listeners.call([this](Listener& l) { l.adsrParamsChanged(adsrEnabled, adsrAttackMs, adsrDecayMs, adsrSustain, adsrReleaseMs); });
        };
        addAndMakeVisible(adsrEnableButton);
        adsrEnableButton.setVisible(false);

        // ADSR knob helper lambda
        auto initAdsrKnob = [this](juce::Slider& knob, double rangeMin, double rangeMax, double defaultVal,
                                   const char* tooltip)
        {
            knob.setLookAndFeel(&compactKnobLaf);
            knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            knob.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            knob.setRange(rangeMin, rangeMax, 1.0);
            knob.setValue(defaultVal, juce::dontSendNotification);
            knob.setColour(juce::Slider::rotarySliderFillColourId,    juce::Colour(0xFF001C1C));
            knob.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xFF00E676));
            knob.setColour(juce::Slider::thumbColourId,               juce::Colour(0xFFF5F9F8));
            knob.setTooltip(tooltip);
            addAndMakeVisible(knob);
            knob.setVisible(false);
        };
        auto initAdsrLabel = [this](juce::Label& lbl, const char* text)
        {
            lbl.setText(text, juce::dontSendNotification);
            lbl.setJustificationType(juce::Justification::centred);
            lbl.setFont(juce::Font(11.0f));
            lbl.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            addAndMakeVisible(lbl);
            lbl.setVisible(false);
        };
        auto initAdsrValueLabel = [this](juce::Label& lbl, const char* text)
        {
            lbl.setText(text, juce::dontSendNotification);
            lbl.setJustificationType(juce::Justification::centred);
            lbl.setFont(juce::Font(10.0f));
            lbl.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            addAndMakeVisible(lbl);
            lbl.setVisible(false);
        };

        initAdsrKnob(adsrAtkKnob, 0.0, 500.0, 0.0,  "Attack (0-500ms)  |  Shift = fine  |  DblClick = reset");
        initAdsrKnob(adsrDcyKnob, 0.0, 500.0, 0.0,  "Decay (0-500ms)  |  Shift = fine  |  DblClick = reset");
        initAdsrKnob(adsrSusKnob, 0.0, 1.0,   1.0,  "Sustain (0-100%)  |  Shift = fine  |  DblClick = reset");
        initAdsrKnob(adsrRelKnob, 0.0, 2000.0, 0.0, "Release (0-2000ms)  |  Shift = fine  |  DblClick = reset");
        // Sus knob — fine resolution for smooth drag
        adsrSusKnob.setRange(0.0, 1.0, 0.001);

        // Per-knob drag sensitivity: units per pixel (normal drag).
        // Shift key divides by 10 for ultra-fine control.
        // Atk/Dcy: 1 px = 1 ms  → 500 px for full 500 ms range
        // Sus:     1 px = 0.2%  → 500 px for full 0–100% range
        // Rel:     1 px = 2 ms  → 1000 px for full 2000 ms range
        adsrAtkKnob.sensitivityNormal = 1.0;    adsrAtkKnob.defaultValue = 0.0;
        adsrDcyKnob.sensitivityNormal = 1.0;    adsrDcyKnob.defaultValue = 0.0;
        adsrSusKnob.sensitivityNormal = 0.002;  adsrSusKnob.defaultValue = 1.0;
        adsrRelKnob.sensitivityNormal = 2.0;    adsrRelKnob.defaultValue = 0.0;

        initAdsrLabel(adsrAtkLabel, "Atk");
        initAdsrLabel(adsrDcyLabel, "Dcy");
        initAdsrLabel(adsrSusLabel, "Sus");
        initAdsrLabel(adsrRelLabel, "Rel");

        initAdsrValueLabel(adsrAtkValueLabel, "0ms");
        initAdsrValueLabel(adsrDcyValueLabel, "0ms");
        initAdsrValueLabel(adsrSusValueLabel, "100%");
        initAdsrValueLabel(adsrRelValueLabel, "0ms");

        adsrAtkKnob.onValueChange = [this]
        {
            adsrAttackMs = (float)adsrAtkKnob.getValue();
            updateAdsrValueDisplays();
        };
        adsrDcyKnob.onValueChange = [this]
        {
            adsrDecayMs = (float)adsrDcyKnob.getValue();
            updateAdsrValueDisplays();
        };
        adsrSusKnob.onValueChange = [this]
        {
            adsrSustain = (float)adsrSusKnob.getValue();
            updateAdsrValueDisplays();
        };
        adsrRelKnob.onValueChange = [this]
        {
            adsrReleaseMs = (float)adsrRelKnob.getValue();
            updateAdsrValueDisplays();
        };

        // Drag start/end callbacks — set isAdsrKnobDragging flag so MainComponent
        // defers disk save during drag (one write fires 400ms after drag ends).
        // Note: overlay repaints in real time on every value change (no suppression).
        auto wireAdsrDrag = [this](juce::Slider& knob)
        {
            knob.onDragStart = [this] { isAdsrKnobDragging = true; };
            knob.onDragEnd   = [this] { isAdsrKnobDragging = false; };
        };
        wireAdsrDrag(adsrAtkKnob);
        wireAdsrDrag(adsrDcyKnob);
        wireAdsrDrag(adsrSusKnob);
        wireAdsrDrag(adsrRelKnob);

        updateAdsrControlsState();

        // Update pitch button labels with tooltips
        updatePitchButtonLabels();
        
        // Configure sample name label (bottom left)
        sampleNameLabel.setJustificationType(juce::Justification::centredLeft);
        sampleNameLabel.setFont(juce::Font(11.0f, juce::Font::bold));  // Matches pitch indicator
        sampleNameLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        addAndMakeVisible(sampleNameLabel);

        // Configure duration label (bottom right)
        durationLabel.setJustificationType(juce::Justification::centredRight);
        durationLabel.setFont(juce::Font(11.0f, juce::Font::bold));  // Matches other indicators
        durationLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        addAndMakeVisible(durationLabel);

        // ===== EQ CONTROLS =====
        eqEnableButton.setClickingTogglesState(true);
        eqEnableButton.setToggleState(false, juce::dontSendNotification);
        eqEnableButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        eqEnableButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676)); // ice-blue ON
        eqEnableButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        eqEnableButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        eqEnableButton.setTooltip("Enable / bypass the 3-band parametric EQ");
        eqEnableButton.onClick = [this]
        {
            eqEnabled = eqEnableButton.getToggleState();
            if (eqDisplay != nullptr) eqDisplay->setEqEnabled(eqEnabled);
            fireEqParamsChanged();
        };
        addAndMakeVisible(eqEnableButton);
        eqEnableButton.setVisible(false);

        // EQ Display — spectrum + curve + draggable bands
        eqDisplay = std::make_unique<EQDisplay>();
        eqDisplay->setSampleRate(44100.0);
        eqDisplay->setBands(eqBands);
        eqDisplay->onBandChanged = [this](int idx, float freq, float gainDb, float q)
        {
            eqBands[idx].freq   = freq;
            eqBands[idx].gainDb = gainDb;
            eqBands[idx].q      = q;
            eqDisplay->setBand(idx, eqBands[idx]);
            fireEqParamsChanged();
        };

        // Update the filter mode button text when the user clicks a different band.
        eqDisplay->onActiveBandChanged = [this](int bandIdx)
        {
            if (bandIdx >= 0 && bandIdx < 3)
                filterModeButton.setButtonText(EQDisplay::filterModeName(eqFilterModes[bandIdx]));
        };

        addAndMakeVisible(*eqDisplay);
        eqDisplay->setVisible(false);

        // Filter mode selector — cycles through 6 filter types for the active EQ band
        filterModeButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676));
        filterModeButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
        filterModeButton.onClick = [this]
        {
            const int band = (eqDisplay != nullptr) ? eqDisplay->getActiveBand() : -1;
            if (band < 0) return;  // no band selected yet

            // Cycle mode: 0 LowCut → 1 LowShelf → 2 Bell → 3 Notch → 4 HighShelf → 5 HighCut → 0
            eqFilterModes[band] = (eqFilterModes[band] + 1) % 6;
            eqDisplay->setFilterMode(band, eqFilterModes[band]);
            filterModeButton.setButtonText(EQDisplay::filterModeName(eqFilterModes[band]));

            // Notify listeners so MainComponent recomputes audio coefficients and saves state.
            listeners.call([this](Listener& l) {
                l.eqFilterModesChanged(eqFilterModes[0], eqFilterModes[1], eqFilterModes[2]);
            });
        };
        addAndMakeVisible(filterModeButton);
        filterModeButton.setVisible(false);

        // EQ Reset button — resets all bands to flat defaults, leaves EQ on/off and Norm unchanged.
        eqResetButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFFD9534F));
        eqResetButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        eqResetButton.setTooltip("Reset all EQ bands to flat defaults (100/500/8000 Hz, 0dB, Bell)");
        eqResetButton.onClick = [this]
        {
            const juce::int64 t0 = juce::Time::getMillisecondCounter();

            // FIX 5: Visual update is instant — update bands/modes before any audio work.
            eqBands[0] = { 100.0f,  0.0f, 1.0f };
            eqBands[1] = { 500.0f,  0.0f, 1.0f };
            eqBands[2] = { 8000.0f, 0.0f, 1.0f };
            eqFilterModes[0] = eqFilterModes[1] = eqFilterModes[2] = 2; // Bell

            if (eqDisplay != nullptr)
            {
                eqDisplay->setBands(eqBands);
                eqDisplay->setFilterMode(0, 2);
                eqDisplay->setFilterMode(1, 2);
                eqDisplay->setFilterMode(2, 2);
            }
            filterModeButton.setButtonText("Bell");

            const juce::int64 tVis = juce::Time::getMillisecondCounter();

            // Update mode tracking in MainComponent (deferred save via filterModeSaveTimer — no disk I/O).
            listeners.call([](Listener& l) { l.eqFilterModesChanged(2, 2, 2); });

            const juce::int64 tModes = juce::Time::getMillisecondCounter();

            // FIX 1+2: Write pre-computed default coefficients directly — no calculation, no sync save.
            // MainComponent::onEqReset does: eqCoeffDB.writeFromUI(defaultFlatCoeffs) + defer save.
            if (onEqReset) onEqReset();

            const juce::int64 tDone = juce::Time::getMillisecondCounter();

            // Brief white flash to confirm reset was applied.
            eqResetButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFFF5F9F8));
            eqResetButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
            juce::Timer::callAfterDelay(150, [this]
            {
                eqResetButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFFD9534F));
                eqResetButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            });
        };
        addAndMakeVisible(eqResetButton);
        eqResetButton.setVisible(false);

        // ===== PAD GAIN KNOB (EQ tab) =====
        eqGainKnob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        eqGainKnob.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        eqGainKnob.setRange(0.0, 2.0, 0.01);
        eqGainKnob.setValue(1.0, juce::dontSendNotification);
        eqGainKnob.setLookAndFeel(&compactKnobLaf);
        eqGainKnob.setColour(juce::Slider::rotarySliderFillColourId,    juce::Colour(0xFF001C1C));
        eqGainKnob.setColour(juce::Slider::thumbColourId,               juce::Colour(0xFFF5F9F8));
        eqGainKnob.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xFF00E676));
        eqGainKnob.setTooltip("Pad gain — 0.0 = silent, 1.0 = unity (+0 dB), 2.0 = +6 dB");
        eqGainKnob.onValueChange = [this]
        {
            currentEqGain = (float)eqGainKnob.getValue();
            if (waveformComponent != nullptr) waveformComponent->setDisplayGain(currentEqGain);
            listeners.call([this](Listener& l) { l.padGainChanged(currentEqGain); });
        };
        addAndMakeVisible(eqGainKnob);
        eqGainKnob.setVisible(false);

        eqGainLabel.setText("Gain", juce::dontSendNotification);
        eqGainLabel.setFont(juce::Font(11.0f));
        eqGainLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        eqGainLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(eqGainLabel);
        eqGainLabel.setVisible(false);

        // ===== PER-PAD PAN (EQ tab) =====
        panSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        panSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        panSlider.setRange(-1.0, 1.0, 0.01);
        panSlider.setValue(0.0, juce::dontSendNotification);
        panSlider.setColour(juce::Slider::backgroundColourId, juce::Colour(0xFF021A1A));
        panSlider.setColour(juce::Slider::trackColourId, juce::Colour(0xFF00E676));
        panSlider.setColour(juce::Slider::thumbColourId, juce::Colour(0xFFF5F9F8));
        panSlider.setTooltip("Stereo balance: -1 = hard left, 0 = centre, +1 = hard right");
        panSlider.onValueChange = [this]
        {
            listeners.call([this](Listener& l) { l.panChanged((float)panSlider.getValue()); });
        };
        addAndMakeVisible(panSlider);
        panSlider.setVisible(false);

        panLabel.setText("Pan", juce::dontSendNotification);
        panLabel.setFont(juce::Font(10.0f));
        panLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        panLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(panLabel);
        panLabel.setVisible(false);

        // ===== PER-PAD FX (delay + reverb) =====
        {
            auto styleToggle = [](juce::TextButton& b, juce::Colour on)
            {
                b.setClickingTogglesState(true);
                b.setToggleState(false, juce::dontSendNotification);
                b.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
                b.setColour(juce::TextButton::buttonOnColourId, on);
                b.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
                b.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
            };
            auto styleSlider = [](juce::Slider& s)
            {
                s.setSliderStyle(juce::Slider::LinearHorizontal);
                s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
                s.setColour(juce::Slider::backgroundColourId, juce::Colour(0xFF021A1A));
                s.setColour(juce::Slider::trackColourId, juce::Colour(0xFF00E676));
                s.setColour(juce::Slider::thumbColourId, juce::Colour(0xFF00E676));
            };
            auto styleLabel = [](juce::Label& l)
            {
                l.setFont(juce::Font(10.0f));
                l.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
                l.setJustificationType(juce::Justification::centred);
            };

            styleToggle(fxDelayButton,  juce::Colour(0xFF00E676));  // orange
            styleToggle(fxReverbButton, juce::Colour(0xFF00E676));  // violet
            styleSlider(fxDelayTimeSlider);
            styleSlider(fxDelayMixSlider);
            styleSlider(fxReverbSizeSlider);
            styleSlider(fxReverbMixSlider);
            styleLabel(fxDelayTimeLabel);
            styleLabel(fxDelayMixLabel);
            styleLabel(fxReverbSizeLabel);
            styleLabel(fxReverbMixLabel);

            fxDelayButton.setTooltip("Enable / bypass the feedback delay (echo)");
            fxReverbButton.setTooltip("Enable / bypass the room reverb");

            fxDelayTimeSlider.setRange(0.01, 1.0, 0.01);
            fxDelayTimeSlider.setValue(fxDelayTimeSec, juce::dontSendNotification);
            fxDelayMixSlider.setRange(0.0, 1.0, 0.01);
            fxDelayMixSlider.setValue(fxDelayMix, juce::dontSendNotification);
            fxReverbSizeSlider.setRange(0.0, 1.0, 0.01);
            fxReverbSizeSlider.setValue(fxReverbSize, juce::dontSendNotification);
            fxReverbMixSlider.setRange(0.0, 1.0, 0.01);
            fxReverbMixSlider.setValue(fxReverbMix, juce::dontSendNotification);

            auto fireFx = [this] { listeners.call([](Listener& l) { l.fxParamsChanged(); }); };

            fxDelayButton.onClick = [this, fireFx] { fxDelayEnabled = fxDelayButton.getToggleState(); fireFx(); };
            fxReverbButton.onClick = [this, fireFx] { fxReverbEnabled = fxReverbButton.getToggleState(); fireFx(); };
            fxDelayTimeSlider.onValueChange = [this, fireFx] { fxDelayTimeSec = (float)fxDelayTimeSlider.getValue(); fireFx(); };
            fxDelayMixSlider.onValueChange  = [this, fireFx] { fxDelayMix = (float)fxDelayMixSlider.getValue(); fireFx(); };
            fxReverbSizeSlider.onValueChange = [this, fireFx] { fxReverbSize = (float)fxReverbSizeSlider.getValue(); fireFx(); };
            fxReverbMixSlider.onValueChange  = [this, fireFx] { fxReverbMix = (float)fxReverbMixSlider.getValue(); fireFx(); };

            fxDelayTimeLabel.setText("Time", juce::dontSendNotification);
            fxDelayMixLabel.setText("Mix", juce::dontSendNotification);
            fxReverbSizeLabel.setText("Size", juce::dontSendNotification);
            fxReverbMixLabel.setText("Mix", juce::dontSendNotification);

            addAndMakeVisible(fxDelayButton);
            addAndMakeVisible(fxReverbButton);
            addAndMakeVisible(fxDelayTimeSlider);
            addAndMakeVisible(fxDelayMixSlider);
            addAndMakeVisible(fxReverbSizeSlider);
            addAndMakeVisible(fxReverbMixSlider);
            addAndMakeVisible(fxDelayTimeLabel);
            addAndMakeVisible(fxDelayMixLabel);
            addAndMakeVisible(fxReverbSizeLabel);
            addAndMakeVisible(fxReverbMixLabel);

            fxDelayButton.setVisible(false);
            fxReverbButton.setVisible(false);
            fxDelayTimeSlider.setVisible(false);
            fxDelayMixSlider.setVisible(false);
            fxReverbSizeSlider.setVisible(false);
            fxReverbMixSlider.setVisible(false);
            fxDelayTimeLabel.setVisible(false);
            fxDelayMixLabel.setVisible(false);
            fxReverbSizeLabel.setVisible(false);
            fxReverbMixLabel.setVisible(false);
        }

        // ===== NORMALIZE CONTROLS =====
        // Three mutually-exclusive target dB buttons (default: -6 active)
        auto setupNormTargetBtn = [](juce::TextButton& btn)
        {
            btn.setClickingTogglesState(false);
            btn.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            btn.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        };
        setupNormTargetBtn(normTargetMinus12Button);
        setupNormTargetBtn(normTargetMinus6Button);
        setupNormTargetBtn(normTargetZeroButton);
        normTargetMinus12Button.onClick = [this] { setNormTarget(-12.0f); };
        normTargetMinus6Button.onClick  = [this] { setNormTarget(-6.0f);  };
        normTargetZeroButton.onClick    = [this] { setNormTarget(0.0f);   };
        addAndMakeVisible(normTargetMinus12Button); normTargetMinus12Button.setVisible(false);
        addAndMakeVisible(normTargetMinus6Button);  normTargetMinus6Button.setVisible(false);
        addAndMakeVisible(normTargetZeroButton);    normTargetZeroButton.setVisible(false);
        updateNormTargetButtonColors();  // highlight default (-6)

        normButton.setClickingTogglesState(true);
        normButton.setToggleState(false, juce::dontSendNotification);
        normButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
        normButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
        normButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
        normButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
        normButton.onClick = [this]
        {
            normEnabled = normButton.getToggleState();
            if (!normEnabled) { normAppliedGainDb = 0.0f; updateNormGainLabel(); }
            listeners.call([this](Listener& l) { l.normChanged(normEnabled, normTargetDb); });
        };
        addAndMakeVisible(normButton);
        normButton.setVisible(false);

        normGainLabel.setText("", juce::dontSendNotification);
        normGainLabel.setFont(juce::Font(10.0f));
        normGainLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
        normGainLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(normGainLabel);
        normGainLabel.setVisible(false);

        // 60fps playhead animation timer — cheap when idle (position stays at -1, no repaint)
        playheadTimer.startTimer(16);
    }
    
    ~SampleCard() override
    {
        waveformViewport.setLookAndFeel (nullptr);
        // Stop background tune analysis before destruction
        if (tuneThread != nullptr)
        {
            tuneThread->stopThread(2000);
            tuneThread = nullptr;
        }
        volumeKnob.setLookAndFeel(nullptr);
        startKnob.setLookAndFeel(nullptr);
        endKnob.setLookAndFeel(nullptr);
        adsrAtkKnob.setLookAndFeel(nullptr);
        adsrDcyKnob.setLookAndFeel(nullptr);
        adsrSusKnob.setLookAndFeel(nullptr);
        adsrRelKnob.setLookAndFeel(nullptr);
        eqGainKnob.setLookAndFeel(nullptr);
    }

    void resetViewport()
    {
        waveformViewport.setViewPosition(0, 0);
    }

    // Deliver pre-computed peak data to WaveformComponent.
    // Call this BEFORE setWaveform() inside the callAsync lambda so paint() has
    // data ready on the very first repaint — no disk I/O on the message thread.
    void setWaveformPeaks(std::unique_ptr<WaveformPeakBin[]> peaks,
                          int numCh, juce::int64 numSamples, double sampleRate)
    {
        if (waveformComponent != nullptr)
            waveformComponent->setAudioPeaks(std::move(peaks), numCh, numSamples, sampleRate);
    }

    // Deliver cached peak data from a PadAudioEngine (for instant pad switching).
    // Unlike setWaveformPeaks(), this takes a raw pointer + size so the engine can
    // keep its own copy while the WaveformComponent gets a deep copy.
    void setAudioPeaksFromBuffer(const WaveformPeakBin* src, int numBins,
                                 int numCh, juce::int64 numSamples, double sampleRate)
    {
        if (waveformComponent == nullptr || src == nullptr || numBins <= 0) return;
        auto copy = std::make_unique<WaveformPeakBin[]>((size_t)numBins);
        std::memcpy(copy.get(), src, sizeof(WaveformPeakBin) * (size_t)numBins);
        waveformComponent->setAudioPeaks(std::move(copy), numCh, numSamples, sampleRate);
    }

    // Wire the live recording peak source (owned by MainComponent) so the
    // waveform view can draw the take while it is being captured.
    void setLiveWaveformSource (const LiveRecordingWaveform* source)
    {
        if (waveformComponent != nullptr)
            waveformComponent->setLiveWaveformSource (source);
    }

    // Update the waveform display for a new file WITHOUT resetting any UI controls
    // (pitch, loop, ADSR, start/end markers, etc.).  Used when switching pads
    // where the audio is already in RAM — no full setWaveform() reset needed.
    // IMPORTANT: call setAudioPeaksFromBuffer() AFTER this so setFile()'s
    // peaksReady.store(false) is overwritten by the subsequent setAudioPeaks().
    void setWaveformFileOnly(const juce::File& file, juce::int64 knownSamples, double knownSR)
    {
        currentAudioFile = file;
        if (waveformComponent != nullptr)
        {
            // setFile() clears peaksReady — caller must call setAudioPeaksFromBuffer() after this.
            waveformComponent->setFile(file);
        }
        // Set duration so markers and knobs render at the correct scale.
        if (knownSamples > 0 && knownSR > 0.0)
            setDuration((double)knownSamples / knownSR);
        sampleNameLabel.setText(makeSampleDisplayName(file), juce::dontSendNotification);
    }

    // Show "Loading..." in the waveform area immediately on button press — before
    // the background thread finishes reading the file. Cleared by setWaveform().
    void showLoadingState()
    {
        if (waveformComponent != nullptr)
            waveformComponent->setLoading(true);
    }

    // Run transient detection now (called by deferred timer after navigation stops).
    // Safe to call on the message thread — file I/O is proportional to file length.
    void runTransientDetection()
    {
        if (transientDetectionEnabled && currentAudioFile.existsAsFile())
        {
            detectTransients(currentAudioFile);
        }
    }
    
    void resized() override
    {
        auto area = getLocalBounds();
        // Keep the same content budget in both layouts; the chamfered overlay
        // just uses a slightly larger edge inset.  (No extra header row, so the
        // existing tabs stay usable at compact overlay heights.)
        area.reduce (hexOverlayMode ? 12 : 10, hexOverlayMode ? 12 : 10);

        // Track-edit banner: reserve a strip while a track is borrowed for editing.
        if (trackEditing)
        {
            auto banner = area.removeFromTop (34);
            trackEditLabel.setBounds (banner.removeFromLeft (150).reduced (2));
            trackEditCancelButton.setBounds (banner.removeFromRight (76).withSizeKeepingCentre (70, 26));
            trackEditApplyButton.setBounds  (banner.removeFromRight (120).withSizeKeepingCentre (112, 26));
            area.removeFromTop (6);
        }

        // The banner steals 40px of vertical space, so shrink the waveform by the
        // same amount to keep the tab bar + footer anchored where they normally sit.
        const int editBannerH = trackEditing ? 40 : 0;

        // ===== TOP ROW: slightly taller so the volume slider has room =====
        constexpr int kTopBtnH = 24; // same as kBtnH in Controls tab
        auto topRow = area.removeFromTop(30);

        // + button on left (40px wide)
        addButton.setBounds(topRow.removeFromLeft(40).withSizeKeepingCentre(36, kTopBtnH));

        // Leave some space between + button and MIDI controls
        topRow.removeFromLeft(10);

        // Learn button (60px wide)
        learnButton.setBounds(topRow.removeFromLeft(60).withSizeKeepingCentre(56, kTopBtnH));

        // MIDI Note display (100px wide)
        midiNoteLabel.setBounds(topRow.removeFromLeft(100).withSizeKeepingCentre(96, kTopBtnH));

        // Space between note and channel controls
        topRow.removeFromLeft(10);

        // MIDI Channel controls (total 120px: 30 + 60 + 30)
        channelDownButton.setBounds(topRow.removeFromLeft(30).withSizeKeepingCentre(26, kTopBtnH));
        midiChannelLabel.setBounds(topRow.removeFromLeft(60).withSizeKeepingCentre(56, kTopBtnH));
        channelUpButton.setBounds(topRow.removeFromLeft(30).withSizeKeepingCentre(26, kTopBtnH));

        // Gap before Vol knob
        topRow.removeFromLeft(8);

        // Volume: [Vol label] [horizontal slider] [percentage]
        {
            volumeLabel.setBounds (topRow.removeFromLeft (30).withSizeKeepingCentre (28, kTopBtnH));

            const int sliderW = juce::jlimit (120, 190, topRow.getWidth() - 330);
            auto volSliderCol = topRow.removeFromLeft (sliderW);
            volumeKnob.setBounds (volSliderCol.withSizeKeepingCentre (sliderW - 4, 22));

            auto volValueCol = topRow.removeFromLeft (38);
            volValueLabel.setBounds (volValueCol.withSizeKeepingCentre (36, kTopBtnH));
        }

        // Gap after Vol knob area
        topRow.removeFromLeft(6);

        // Prev/Next buttons on right: Next rightmost, Prev to its left (L→R: Prev | Next)
        nextButton.setBounds(topRow.removeFromRight(60).withSizeKeepingCentre(56, kTopBtnH));
        prevButton.setBounds(topRow.removeFromRight(60).withSizeKeepingCentre(56, kTopBtnH));
        // Step description label: fills remaining space on the right, flush left of Prev
        stepDescriptionLabel.setBounds(topRow.removeFromRight(140).withSizeKeepingCentre(136, kTopBtnH));
        stepDescriptionLabel.setVisible (! hexOverlayMode);
        if (hexOverlayMode)
        {
            auto overlaySlot = stepDescriptionLabel.getBounds();
            hexOverlayTitleLabel.setBounds (overlaySlot.removeFromLeft (62).reduced (2, 0));
            hexOverlayCloseButton.setBounds (overlaySlot.removeFromRight (76).reduced (2, 2));
        }
        
        // Add 5px margin between top row and waveform
        area.removeFromTop(5);
        
        // Dynamic waveform height — depends on active tab:
        //
        //  EQ tab  → 50/50 split with the EQ display.
        //    Fixed overhead (no control rows):
        //      top-margin(10) + top-row(24) + gap(5)      = 39
        //      scrollbar(14)                               = 14
        //      gap(5) + tab-bar(24) + tab-gap(4)          = 33
        //      footer(24) + bottom-margin(10)             = 34
        //      ──────────────────────────────────────────   120
        //    Each half = (getHeight() - 120) / 2
        //
        //  Other tabs → waveform fills card, leaving fixed control rows below.
        //    Total overhead = 200px (adds 3 control rows+gaps = 80px)
        constexpr int kMinWaveformH = 80;
        // The Seq tab needs the vertical space for its 16-row grid, and the
        // Looper tab uses the full tab area for loop controls, so the waveform
        // is dropped entirely on those tabs (restored on other tabs).
        const bool seqTabActive = (activeTab == 4);
        const bool hideWaveform = seqTabActive || (activeTab == 5);
        // The ADSR tab gives its knobs more room by shrinking the waveform,
        // EQ splits 50/50, the Seq tab hides the waveform entirely.
        // Rec tab has four control rows (source/transport, metro/tap, meter/gain,
        // monitor), so it reserves more height than the other tabs.
        const int nonWaveOverhead = ((activeTab == 0 || activeTab == 1) ? 258
                                      : (activeTab == 3 ? 274 : 206)) + editBannerH;

        // EQ tab: 50/50 normally, biased towards the graph when expanded.
        const int waveformHeight = (activeTab == 2)
            ? juce::jmax(kMinWaveformH, (int) ((getHeight() - 126 - editBannerH) * (expandedView ? 0.42 : 0.5)))
            : (hideWaveform ? 0 : juce::jmax(kMinWaveformH, getHeight() - nonWaveOverhead));
        
        // ===== CRITICAL FIX #1: Reserve scrollbar space in viewport bounds =====
        // Viewport needs extra height to accommodate scrollbar without squishing content
        auto waveformRect = area.removeFromTop(waveformHeight + (waveformHeight > 0 ? SCROLLBAR_HEIGHT : 0));
        waveformViewport.setBounds(waveformRect);

        // Chromatic keyboard overlay: when Keys mode is on, the piano keyboard
        // covers the lower part of the waveform area so it can be played.
        if (keysEnabled)
        {
            auto kb = waveformRect;
            kb = kb.removeFromBottom (juce::jmax (80, (int)(kb.getHeight() * 0.55)));

            // Mode row (Play / Pitch / 1/4 / < / >) above the keyboard.
            auto modeRow = kb.removeFromTop (24);
            keysPlayButton.setBounds   (modeRow.removeFromLeft (64).reduced (2, 2));
            keysPitchButton.setBounds  (modeRow.removeFromLeft (64).reduced (2, 2));
            modeRow.removeFromLeft (6);
            keysQuarterButton.setBounds (modeRow.removeFromLeft (44).reduced (2, 2));
            modeRow.removeFromLeft (6);
            keysOctUpButton.setBounds   (modeRow.removeFromRight (40).reduced (2, 2));
            modeRow.removeFromRight (4);
            keysOctDownButton.setBounds (modeRow.removeFromRight (40).reduced (2, 2));

            keyboard.setBounds (kb.reduced (0, 2));
            keyboard.toFront (false);
            keysPlayButton.toFront (false);
            keysPitchButton.toFront (false);
            keysQuarterButton.toFront (false);
            keysOctDownButton.toFront (false);
            keysOctUpButton.toFront (false);
        }
        else
        {
            keyboard.setBounds ({});
        }

        // Zoom buttons overlay the waveform box: amplitude +/- on the right,
        // wave-length +/- at the bottom (above the horizontal scrollbar).
        {
            constexpr int bs = 29;              // 20% smaller than 36
            const int gap = bs;                 // invisible button between the pair
            const int bottomY = waveformRect.getBottom() - SCROLLBAR_HEIGHT - bs - 6;

            // Right column: amplitude + / − kept close together, with the R
            // reset beside the pair instead of pushing them apart.
            constexpr int tightGap = 4;
            const int rightX  = waveformRect.getRight() - bs - 6;
            const int pairH   = 2 * bs + tightGap;
            const int pairTop = waveformRect.getCentreY() - pairH / 2;

            waveAmpPlusButton.setBounds  (rightX, pairTop, bs, bs);
            waveAmpMinusButton.setBounds (rightX, pairTop + bs + tightGap, bs, bs);
            waveAmpResetButton.setBounds (rightX - bs - tightGap,
                                          pairTop + (pairH - bs) / 2, bs, bs);

            // Bottom row: wave-length − / + / R.
            const int bx = waveformRect.getX() + 8;
            waveTimeMinusButton.setBounds (bx, bottomY, bs, bs);
            waveTimePlusButton.setBounds  (bx + bs + gap, bottomY, bs, bs);
            waveTimeResetButton.setBounds (bx + 2 * (bs + gap), bottomY, bs, bs);

            const bool show = (waveformHeight > 0);
            for (auto* b : { &waveAmpPlusButton, &waveAmpMinusButton, &waveAmpResetButton,
                             &waveTimePlusButton, &waveTimeMinusButton, &waveTimeResetButton })
                b->setVisible (show);
        }
        emptyStateLabel.setBounds(waveformRect);   // overlays the waveform area
        fixedViewportWidth = waveformRect.getWidth();
        
        // Position fixed info labels within the viewport area
        auto labelArea = waveformRect;
        topInfoLabel.setBounds(labelArea.removeFromTop(20).reduced(2));
        
        // ===== CRITICAL FIX #2: Remove bottomInfoLabel from waveform viewport =====
        // It will now appear in the bottom row with the duration indicator
        // bottomInfoLabel.setBounds(labelArea.removeFromBottom(25).reduced(2));  // REMOVE THIS
        
        // ===== CRITICAL FIX #3: Always show scrollbar (disable when not needed) =====
        // This prevents height changes when scrollbar appears/disappears
        waveformViewport.setScrollBarsShown(false, true); // false for vertical, ALWAYS true for horizontal
        
        // ADD SAFETY CHECK HERE
        if (waveformComponent != nullptr && waveformContainer != nullptr)
        {
            // Update the waveform container and component size
            updateWaveformSize();
            waveformViewport.setViewPosition(0, 0);  // Reset scroll position
        }
        
        // Add 5px margin between waveform and controls
        area.removeFromTop(5);

        // ===== TAB BAR (40px, touch) =====
        {
            auto tabBar = area.removeFromTop(40);
            applyTabStyle(controlsTabButton, activeTab == 0);
            applyTabStyle(adsrTabButton,     activeTab == 1);
            applyTabStyle(eqTabButton,       activeTab == 2);
            applyTabStyle(recTabButton,      activeTab == 3);
            applyTabStyle(seqTabButton,      activeTab == 4);
            applyTabStyle(looperTabButton,   activeTab == 5);
            // Widths trimmed to fit all tabs without colliding with controls
            // docked on the right of the tab bar.
            controlsTabButton.setBounds(tabBar.removeFromLeft(104).reduced(1, 3));
            adsrTabButton.setBounds    (tabBar.removeFromLeft(80).reduced(1, 3));
            eqTabButton.setBounds      (tabBar.removeFromLeft(68).reduced(1, 3));
            recTabButton.setBounds     (tabBar.removeFromLeft(68).reduced(1, 3));
            seqTabButton.setBounds     (tabBar.removeFromLeft(68).reduced(1, 3));
            looperTabButton.setBounds  (tabBar.removeFromLeft(68).reduced(1, 3));
            // Choke group — always visible at the far right of the tab bar.
            chokeButton.setBounds(tabBar.removeFromRight(64).reduced(1, 3));

            // ADSR and EQ on/off buttons share the same right-aligned slot (44px).
            // Only one is ever visible at a time — updateTabVisibility() enforces this.
            auto rightToggleSlot = tabBar.withLeft(tabBar.getRight() - 44);
            adsrEnableButton.setBounds(rightToggleSlot.reduced(1, 3));
            eqEnableButton.setBounds(tabBar.removeFromRight(44).reduced(1, 3));
            // Filter mode selector — left of EQ enable button (~108px), only shown on EQ tab
            filterModeButton.setBounds(tabBar.removeFromRight(108).reduced(1, 3));
            // Normalize controls — left of filter mode button; only shown on EQ tab
            // Layout (right→left removal): gainLabel | Norm | 0 | -6 | -12
            normGainLabel.setBounds           (tabBar.removeFromRight(52).reduced(1, 2));
            // Wide enough for the full "Norm" label at the default button font.
            normButton.setBounds              (tabBar.removeFromRight(58).reduced(1, 2));
            // Normalisation target buttons match the EQ on/off button's size.
            normTargetZeroButton.setBounds    (tabBar.removeFromRight(44).reduced(1, 3));
            normTargetMinus6Button.setBounds  (tabBar.removeFromRight(44).reduced(1, 3));
            normTargetMinus12Button.setBounds (tabBar.removeFromRight(44).reduced(1, 3));
            // EQ Reset — leftmost of the EQ controls group, right-adjacent to -12 button.
            eqResetButton.setBounds           (tabBar.removeFromRight(52).reduced(1, 2));
        }
        area.removeFromTop(4); // gap below tab bar

        // ===== Tab content area — height capped so footer is always at a fixed bottom Y =====
        // Footer is anchored at: getHeight() - 10 (bottom margin) - 24 (footer height).
        // Tab content fills exactly the space between the tab bar and the footer.
        constexpr int kFooterH = 24;
        const int footerY       = getHeight() - 10 - kFooterH;
        auto tabContentArea     = area.withHeight(juce::jmax(0, footerY - area.getY()));

        // Print layout diagnostics once per launch
        static bool diagPrinted = false;
        if (!diagPrinted)
        {
            diagPrinted = true;
            const int wvH = juce::jmax(80, getHeight() - 200) + SCROLLBAR_HEIGHT;
        }

        // ===== TAB CONTENT (routed by active tab; all use tabContentArea) =====
        if (activeTab == 1)
            layoutAdsrTabContent(tabContentArea);
        else if (activeTab == 2)
            layoutEqTabContent(tabContentArea);
        else if (activeTab == 3 && recContent != nullptr)
            recContent->setBounds(tabContentArea);
        else if (activeTab == 4 && seqContent != nullptr)
            seqContent->setBounds(tabContentArea);
        else if (activeTab == 5 && looperContent != nullptr)
            looperContent->setBounds(tabContentArea);

        if (activeTab == 0)
        {
        // Standard button height = tab button height (tab bar 24px, reduced(1,2) = 20px).
        static bool layoutPrinted = false;
        if (!layoutPrinted) {
            DBG("[LAYOUT] Tab button height: 20px — applying to all Controls tab buttons");
            layoutPrinted = true;
        }
        // ===== PAGED CONTROLS (touch) =====
        // < > in the tab bar step through three groups of controls, each drawn
        // at finger size instead of 25 buttons squeezed into three 20px rows.
        constexpr int kBtnH   = 44;
        constexpr int kRowH   = 52;
        constexpr int kColGap = 10;

        auto pageArea = tabContentArea;
        auto row  = pageArea.removeFromTop (kRowH);
        // Second row: page 0 (and the marker/sensitivity page) need more than one
        // row of controls — buttons overflow here instead of being squeezed off.
        auto row2 = pageArea.removeFromTop (kRowH);
        juce::Rectangle<int>* curRow = &row;

        // Carousel layout: < [page buttons] >
        auto nextColumn = row.removeFromRight (60);
        tabPrevButton.setBounds (row.removeFromLeft (60).reduced (2, 4));
        row.removeFromLeft (kColGap);

        auto put = [&] (juce::Component& c, int w)
        {
            if (curRow == &row && row.getWidth() < w + kColGap)
                curRow = &row2;

            c.setBounds (curRow->removeFromLeft (juce::jmin (w, juce::jmax (0, curRow->getWidth())))
                            .reduced (2, 4));
            curRow->removeFromLeft (kColGap);
        };

        pitchStepLabel.setBounds ({});
        transientCountLabel.setBounds ({});


        switch (controlsPage)
        {
            case 0:   // PITCH / TRIM / GRID
            {
                put (pitchDownButton, 62);
                put (pitchLabel, 72);
                put (pitchUpButton, 62);
                put (pitchStepButton, 90);
                put (tuneButton, 110);
                put (trimButton, 110);
                put (sliceButton, 110);
                put (scaleButton, 110);
                put (shuffleButton, 110);
                put (sliceResetButton, 110);
                put (keysButton, 110);
                put (gridSnapButton, 120);
                put (gridResolutionButton, 110);
                break;
            }
            case 1:   // PLAYBACK MODES
            {
                put (freezeButton, 130);
                put (loopButton, 130);
                put (oneShotButton, 130);
                put (reverseButton, 130);
                put (bounceButton, 130);
                put (mnFreezeButton, 150);
                break;
            }
            default:  // MARKERS / SENSITIVITY
            {
                put (detectionToggleButton, 80);
                put (prevTransientButton, 76);
                put (nextTransientButton, 76);

                put (startKnobLabel, 66);
                put (startKnob, 56);
                put (endKnobLabel, 66);
                put (endKnob, 56);
                put (prevEndTransientButton, 76);
                put (nextEndTransientButton, 76);
                put (sensDragLabel, 180);
                break;
            }
        }

        (void) kBtnH;
        (void) nextColumn;  // bounds applied below
        tabNextButton.setBounds (nextColumn.reduced (2, 4));
        } // end if (activeTab == 0)

        updateTabVisibility();
        applyControlsPageVisibility();

        // The carousel arrows live in the Controls row, so hide them elsewhere.
        tabPrevButton.setVisible (activeTab == 0);
        tabNextButton.setVisible (activeTab == 0);

        // ===== Footer — fixed at absolute bottom regardless of active tab =====
        footerBounds = { 10, footerY, getWidth() - 20, kFooterH };
        auto bottomRow = footerBounds;

        const int rowW = bottomRow.getWidth();
        const int pitchIndicatorWidth = static_cast<int>(rowW * 0.22);
        const int durationWidth       = static_cast<int>(rowW * 0.12);
        const int zoomWidth           = 170;
        const int filenameWidth       = rowW - pitchIndicatorWidth - durationWidth - zoomWidth - 8;

        sampleNameLabel.setBounds (bottomRow.removeFromLeft(filenameWidth).reduced(3, 0));
        zoomInfoLabel.setBounds   (bottomRow.removeFromLeft(zoomWidth).reduced(3, 0));
        bottomInfoLabel.setBounds (bottomRow.removeFromRight(pitchIndicatorWidth).reduced(3, 0));
        durationLabel.setBounds   (bottomRow.removeFromRight(durationWidth).reduced(3, 0));
        // remaining 8px is a spacer between filename and duration

        // Toast overlay — covers entire footer; invisible by default, shown on trim result
        toastLabel.setBounds(footerBounds);

        durationLabel.setFont(juce::Font(11.0f));
        bottomInfoLabel.setFont(juce::Font(11.0f, juce::Font::bold));
        bottomInfoLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
    }
    
    // Connected from MainComponent while hosted in the Hex View Edit Card.
    std::function<void()> onHexOverlayClose;

    // Switches SampleCard into the floating chamfered Hex Edit Card skin.
    // Normal Studio View stays completely unchanged when false.
    void setHexOverlayMode (bool active)
    {
        if (hexOverlayMode == active)
            return;
        hexOverlayMode = active;
        hexOverlayTitleLabel.setVisible (active);
        hexOverlayCloseButton.setVisible (active);
        resized();
        repaint();
    }

    bool isHexOverlayMode() const { return hexOverlayMode; }

    void paintOverChildren (juce::Graphics& g) override
    {
        if (! hexOverlayMode)
            return;
        const auto cardPath = makeHexOverlayPath (getLocalBounds().toFloat().reduced (4.0f));
        g.setColour (juce::Colour (0xFF00E676));
        g.strokePath (cardPath, juce::PathStrokeType (2.0f));
    }

    void paint(juce::Graphics& g) override
    {
        if (hexOverlayMode)
        {
            const auto cardPath = makeHexOverlayPath (getLocalBounds().toFloat().reduced (4.0f));

            // Subtle outer glow + chamfered dark-green glass panel.
            g.setColour (juce::Colour (0xFF00E676).withAlpha (0.10f));
            g.strokePath (cardPath, juce::PathStrokeType (12.0f));
            g.setColour (juce::Colour (0xFF00E676).withAlpha (0.18f));
            g.strokePath (cardPath, juce::PathStrokeType (7.0f));
            g.setColour (juce::Colour (0xFF001C1C).withAlpha (0.92f));
            g.fillPath (cardPath);
            g.setColour (juce::Colour (0xFF00E676));
            g.strokePath (cardPath, juce::PathStrokeType (2.0f));

            if (!footerBounds.isEmpty())
            {
                g.saveState();
                g.reduceClipRegion (cardPath);
                g.setColour (juce::Colour (0xFF001C1C).withAlpha (0.96f));
                g.fillRect (footerBounds);
                g.restoreState();
                g.setColour (juce::Colour (0x4000E676));
                g.drawHorizontalLine (footerBounds.getY(),
                                      (float)footerBounds.getX(),
                                      (float)footerBounds.getRight());
            }

            g.setColour (juce::Colour (0x4000E676));
            for (auto* child : getChildren())
                if (child->isVisible() && dynamic_cast<juce::TextButton*> (child) != nullptr)
                    g.drawRect (child->getBounds(), 1);
            return;
        }

        // Draw card background — a glow dark blue while a track is being edited.
        if (trackEditing)
        {
            g.setColour (juce::Colour (0xFF001C1C));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), 8.0f);
            g.setColour (juce::Colour (0xFF00E676));
            g.drawRoundedRectangle (getLocalBounds().toFloat(), 8.0f, 2.0f);
        }
        else
        {
            g.setColour (Theme::card());
            g.fillRoundedRectangle (getLocalBounds().toFloat(), 8.0f);
            g.setColour (Theme::cardBorder());
            g.drawRoundedRectangle (getLocalBounds().toFloat(), 8.0f, 1.5f);
        }

        // Draw footer background — slightly darker than card to visually frame the info row.
        // Clip to the card's rounded rect so bottom corners stay rounded.
        if (!footerBounds.isEmpty())
        {
            g.saveState();
            juce::Path cardClip;
            cardClip.addRoundedRectangle(getLocalBounds().toFloat(), 8.0f);
            g.reduceClipRegion(cardClip);
            g.setColour(juce::Colour(0xFF001C1C));
            g.fillRect(footerBounds);
            g.restoreState();
            // Subtle top separator line
            g.setColour(juce::Colour(0xFF001C1C));
            g.drawHorizontalLine(footerBounds.getY(),
                                 (float)footerBounds.getX(),
                                 (float)footerBounds.getRight());
        }

        // Draw dark outline around every VISIBLE TextButton child.
        // Must skip invisible components — hidden tab controls still exist as children
        // but must not draw their outlines when their tab is not active.
        g.setColour(juce::Colour(0xFF021A1A));
        for (auto* child : getChildren())
            if (child->isVisible() && dynamic_cast<juce::TextButton*>(child) != nullptr)
                g.drawRect(child->getBounds(), 1);
    }
    
    // Public methods
    juce::TextButton& getAddButton() { return addButton; }
    juce::TextButton& getPrevButton() { return prevButton; }
    juce::TextButton& getNextButton() { return nextButton; }
    
    int getMidiNote() const { return currentMidiNote; }
    int getMidiChannel() const { return currentMidiChannel; }
    int getPitchOffset() const { return pitchOffset; }
    int getCenterPitchOffset() const { return centerPitchOffset; }
    void setCenterPitchOffset(int cents) { centerPitchOffset = cents; }
    bool isTuneApplied() const { return tuneApplied; }
    void setTuneAppliedState(bool applied) { tuneApplied = applied; }
    bool isPitchManual() const { return pitchManual; }
    void setPitchManualState(bool manual) { pitchManual = manual; }
    float getVolume() const { return (float)volumeKnob.getValue(); }

    void setVolume(float volume)
    {
        float v = juce::jlimit(0.0f, 1.0f, volume);
        volumeKnob.setValue(v, juce::dontSendNotification);
        volValueLabel.setText(juce::String(juce::roundToInt(v * 100)) + "%",
                              juce::dontSendNotification);
    }

    // MIDI-knob entry point: moves the knob with a notification so
    // MainComponent::volumeChanged() updates the engine + settings.
    // setVolume() above is the quiet restore path used during pad switches.
    void setVolumeFromMidi(float volume)
    {
        volumeKnob.setValue(juce::jlimit(0.0f, 1.0f, volume),
                            juce::sendNotificationSync);
    }

    // Start point — in seconds. Pass 0 to reset to the beginning.
    double getStartPointSeconds() const
    {
        if (originalDuration <= 0.0) return 0.0;
        return startPointNormalized * originalDuration;
    }

    void setStartPoint(double seconds)
    {
        if (originalDuration <= 0.0) return;
        float norm = (float)juce::jlimit(0.0, 1.0, seconds / originalDuration);
        startPointNormalized = norm;
        startKnob.setValue(norm, juce::dontSendNotification);
        if (waveformComponent != nullptr)
            waveformComponent->setStartMarker(norm);
    }

    void resetStartPoint()
    {
        startPointNormalized = 0.0f;
        startKnob.setValue(0.0, juce::dontSendNotification);
        if (waveformComponent != nullptr)
            waveformComponent->setStartMarker(0.0f);
    }

    // End point — in seconds. Pass a value ≥ duration to snap to the very end.
    double getEndPointSeconds() const
    {
        if (originalDuration <= 0.0) return 0.0;
        return endPointNormalized * originalDuration;
    }

    void setEndPoint(double seconds)
    {
        if (originalDuration <= 0.0) return;
        float norm = (float)juce::jlimit(0.0, 1.0, seconds / originalDuration);
        endPointNormalized = norm;
        endKnob.setValue(norm, juce::dontSendNotification);
        if (waveformComponent != nullptr)
            waveformComponent->setEndMarker(norm);
    }

    void resetEndPoint()
    {
        endPointNormalized = 1.0f;
        endKnob.setValue(1.0, juce::dontSendNotification);
        if (waveformComponent != nullptr)
            waveformComponent->setEndMarker(1.0f);
    }

    double getTransientThreshold() const { return transientThreshold; }

    juce::File getCurrentAudioFile() const { return currentAudioFile; }
    const std::vector<double>& getTransientPositions() const { return transientPositionsSeconds; }
    double getOriginalDuration() const { return originalDuration; }

    void setTransientThreshold(double threshold, bool runDetection = true)
    {
        transientThreshold = juce::jlimit(1.5, 10.0, threshold);
        sensDragLabel.setSens(transientThreshold);
        if (runDetection && currentAudioFile.existsAsFile())
            detectTransients(currentAudioFile);
    }

    // Auto-tune detection result — read by persistence, written on detection or restore
    juce::String getDetectedNoteName() const { return detectedNoteName; }
    double       getDetectedFreqHz()   const { return detectedFreqHz; }
    int          getBasePitchOffset()  const { return basePitchOffset; }

    // Quietly restore the hidden base offset on session load — does NOT fire any listener.
    void setBasePitchOffset(int base)
    {
        basePitchOffset = juce::jlimit(-48, 48, base);
    }

    // Restore a previously-detected note (called on session load — does NOT fire the listener).
    void setDetectedNoteName(const juce::String& name, double freqHz)
    {
        detectedNoteName = name;
        detectedFreqHz   = freqHz;
        if (name.isNotEmpty())
        {
            tuneButton.setButtonText(name);
            tuneButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676));
            tuneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));
            // Build bottomInfoLabel text
            juce::String info = name;
            if (freqHz > 0.0)
                info += " - " + juce::String((int)std::round(freqHz)) + " Hz";
            bottomInfoLabel.setText(info, juce::dontSendNotification);
        }
        else
        {
            tuneButton.setButtonText("Tune");
            tuneButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            tuneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            updatePitchDisplay(pitchOffset); // restore normal bottom label
        }
    }

    bool isTransientDetectionEnabled() const { return transientDetectionEnabled; }

    bool isOneShotEnabled() const { return oneShotEnabled; }

    // Quietly restore one-shot state on startup — does NOT fire listener.
    void setOneShotEnabled(bool enabled)
    {
        oneShotEnabled = enabled;
        oneShotButton.setToggleState(enabled, juce::dontSendNotification);
    }

    bool isReverseEnabled() const { return reverseEnabledState; }

    // Quietly restore reverse state on startup — does NOT fire listener.
    void setReverseEnabled(bool enabled)
    {
        reverseEnabledState = enabled;
        reverseButton.setToggleState(enabled, juce::dontSendNotification);
    }

    bool isBounceEnabled() const { return bounceEnabledState; }

    // Quietly restore bounce state on startup — does NOT fire listener.
    void setBounceEnabled(bool enabled)
    {
        bounceEnabledState = enabled;
        bounceButton.setToggleState(enabled, juce::dontSendNotification);
    }

    void resetBounce()
    {
        bounceEnabledState = false;
        bounceButton.setToggleState(false, juce::dontSendNotification);
    }

    bool isMnFreezeEnabled() const { return mnFreezeEnabled; }

    // Quietly restore MNFreeze state — does NOT fire listener.
    void setMnFreezeEnabled(bool enabled)
    {
        mnFreezeEnabled = enabled;
        mnFreezeButton.setToggleState(enabled, juce::dontSendNotification);
    }

    // Quietly restore the choke-group cycle button — does NOT fire listener.
    void setChokeGroup(int group)
    {
        chokeGroupValue = juce::jlimit (0, 16, group);
        chokeButton.setButtonText (chokeGroupValue == 0 ? "Choke 0" : "Choke " + juce::String (chokeGroupValue));
    }

    // Called by MainComponent when a note-off arrives while oneshot is active (tail started),
    // or when all voices have finished (tail ended).  Pulses the button during the tail.
    void setOneShotTailActive(bool active)
    {
        if (active)
        {
            oneShotPulsePhase = 0;
            oneShotPulseTimer.startTimer(350);
        }
        else
        {
            oneShotPulseTimer.stopTimer();
            // Restore full amber if still ON
            if (oneShotEnabled)
            {
                oneShotButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
                oneShotButton.repaint();
            }
        }
    }

    int  getPitchStepCents() const { return currentPitchStepCents; }

    // Quietly restore step size on startup — does NOT fire listener.
    void setPitchStepCents(int cents)
    {
        static const int valid[] = { 100, 50, 25, 33 };
        for (auto v : valid)
            if (v == cents) { currentPitchStepCents = v; updatePitchStepButton(); return; }
    }

    double getBaseTuningHz() const { return baseTuningHz; }

    // Quietly set tuning frequency on startup — does NOT fire a listener.
    void setBaseTuningHz(double hz)
    {
        baseTuningHz = juce::jlimit(400.0, 480.0, hz);
    }

    // Quietly restore transient detection state on startup — does NOT fire listener.
    void setTransientDetectionEnabled(bool enabled)
    {
        transientDetectionEnabled = enabled;
        detectionToggleButton.setToggleState(enabled, juce::dontSendNotification);
        updateTransientControlsState();
    }

    bool isGridSnapEnabled() const { return gridSnapEnabled; }

    int getGridResolutionIndex() const { return gridResolutionIndex; }

    double getGridInterval() const
    {
        static const double vals[] = { 0.001, 0.01, 0.05, 0.1, 0.5, 1.0 };
        return vals[juce::jlimit(0, numGridResolutions - 1, gridResolutionIndex)];
    }

    void setGridResolutionIndex(int index)
    {
        gridResolutionIndex = juce::jlimit(0, numGridResolutions - 1, index);
        userHasSetGridResolution = true; // marks a saved preference — blocks auto-select override
        updateGridResolutionButton();
        if (waveformComponent != nullptr)
            waveformComponent->setGridResolution(gridSnapEnabled, getGridInterval());
    }

    void setGridSnapEnabled(bool enabled)
    {
        gridSnapEnabled = enabled;
        gridSnapButton.setToggleState(enabled, juce::dontSendNotification);
        updateGridResolutionButtonState();
        if (waveformComponent != nullptr)
            waveformComponent->setGridResolution(enabled, getGridInterval());
    }

    bool isLoopEnabled() const { return loopButton.getToggleState(); }

    void setLoopEnabled(bool enabled)
    {
        loopButton.setToggleState(enabled, juce::dontSendNotification);
        if (waveformComponent != nullptr)
            waveformComponent->setLoopHighlight(enabled);
    }

    bool isFreezeEnabled() const { return isFreezeActive; }

    // Quiet UI-only setters used by activateMnFreezeForPad() when the selected pad's
    // visual state needs to match an externally-driven MNFreeze toggle.
    // Do NOT fire listeners — the audio change was already made atomically.
    void setLoopButtonStateQuiet(bool on)
    {
        loopButton.setToggleState(on, juce::dontSendNotification);
        if (waveformComponent != nullptr)
            waveformComponent->setLoopHighlight(on);
    }
    void setFreezeButtonStateQuiet(bool on)
    {
        isFreezeActive = on;
        applyFreezeButtonStyle(on);
    }

    // Called by MainComponent when a new sample is loaded.
    // Always resets freeze (it never persists). Fires freezeChanged(false) only if was active.
    void resetFreeze()
    {
        lastFreezeTapMs = 0;
        loopWasOnBeforeFreeze = false;
        if (isFreezeActive)
        {
            isFreezeActive = false;
            applyFreezeButtonStyle(false);
            listeners.call([](Listener& l) { l.freezeChanged(false); });
        }
    }

    void setPitchOffset(int cents)
    {
        // Constrain to ±4800 cents (±48 semitones × 100)
        if (cents >= -4800 && cents <= 4800 && cents != pitchOffset)
        {
            pitchOffset = cents;
            updatePitchDisplay(pitchOffset);
        }
    }

    // MIDI-knob entry point: same display update, but fires the listener so
    // MainComponent pushes the pitch to the live sounds + settings.
    // setPitchOffset() above is the quiet restore path used on pad switch.
    void setPitchOffsetFromMidi(int cents)
    {
        cents = juce::jlimit(-4800, 4800, cents);
        if (cents == pitchOffset) return;
        pitchOffset = cents;
        pitchManual = true;
        updatePitchDisplay(pitchOffset);
        listeners.call([this](Listener& l) { l.pitchOffsetChanged(pitchOffset); });
    }

    // notify=false: update the UI display only — no listener fired.
    // Use notify=false during pad switch (updateUIFromSettings) to avoid triggering
    // updateSamplerSounds() and allNotesOff() which are not needed when the engine
    // was already preloaded with the correct MIDI note.
    void setMidiNote(int note, bool notify = true)
    {
        // Allow -1 (disabled) in addition to 0-127. updateMidiNoteDisplay() already
        // renders -1 as "-- (off)". Without this, updateUIFromSettings(gPad) with
        // midiNote=-1 silently leaves currentMidiNote at the previous pad's value,
        // causing captureGlobalPadFromSampleCard to write the stale value into the
        // G pad settings when the user switches to another G pad.
        if (note >= -1 && note <= 127 && note != currentMidiNote)
        {
            currentMidiNote = note;
            updateMidiNoteDisplay();

            if (notify)
                listeners.call([this](Listener& l) { l.midiNoteChanged(currentMidiNote); });

        }
    }

    void setMidiChannel(int channel, bool notify = true)
    {
        // Allow -1 (disabled) — same reasoning as setMidiNote above.
        // updateMidiChannelDisplay() already renders -1 as "Ch --".
        if (channel >= -1 && channel <= 16 && channel != currentMidiChannel)
        {
            currentMidiChannel = channel;
            updateMidiChannelDisplay();

            if (notify)
                listeners.call([this](Listener& l) { l.midiChannelChanged(currentMidiChannel); });

        }
    }
    
    void setSampleName(const juce::String& name)
    {
        sampleNameLabel.setText(name, juce::dontSendNotification);
        repaint();
    }

    //==========================================================================
    // Empty pad state — shown when the pad has no sample loaded.
    void setEmptyState(bool isEmpty)
    {
        isEmptyPad = isEmpty;
        emptyStateLabel.setVisible(isEmpty);
        if (isEmpty)
        {
            currentAudioFile = juce::File{};
            if (waveformComponent != nullptr)
                waveformComponent->setFile(juce::File{});
            sampleNameLabel.setText ("Empty pad", juce::dontSendNotification);
            durationLabel.setText   ("",           juce::dontSendNotification);
            bottomInfoLabel.setText ("",           juce::dontSendNotification);
        }
        repaint();
    }

    //==========================================================================
    // Restore all UI controls from a PadSettings snapshot.
    // Called when the user switches to a different pad, silently (no listeners fired
    // for parameter changes that would trigger saves).
    void updateUIFromSettings(const PadSettings& s)
    {
        // Keep the Rec tab's destination label synced to the selected bank pad.
        if (recContent != nullptr && s.padIndex >= 0 && s.padIndex < 16)
            recContent->setBankPadIndex (s.padIndex);

        // Pitch (no listeners — caller is responsible for propagating to audio engine)
        setPitchOffset     (s.pitchCents);
        setBasePitchOffset (s.basePitchOffset);
        centerPitchOffset  = s.centerPitchCents;
        tuneApplied        = s.tuneApplied || (s.detectedNoteName.isNotEmpty() || s.basePitchOffset != 0);
        pitchManual        = s.pitchManual;
        setBaseTuningHz    (s.baseTuningHz);
        setPitchStepCents  (s.pitchStepCents);
        setDetectedNoteName(s.detectedNoteName, s.detectedFreqHz);

        // MIDI routing — silent: engine already has the correct MIDI note from preloading.
        // Firing the listener would call updateSamplerSounds() + allNotesOff() unnecessarily.
        setMidiNote    (s.midiNote,    /*notify=*/false);
        setMidiChannel (s.midiChannel, /*notify=*/false);

        // Playback modes
        setLoopEnabled    (s.loopEnabled);
        setOneShotEnabled (s.oneShotEnabled);
        setReverseEnabled (s.reverseEnabled);
        setBounceEnabled  (s.bounceEnabled);
        setMnFreezeEnabled(s.mnFreezeEnabled);
        setChokeGroup     (s.chokeGroup);

        // Volume
        setVolume (s.volumeLevel);

        // Metronome volume (per-pad; silent so it doesn't echo back as an edit)
        setMetronomeVolume (s.metronomeVolume);

        // Normalize (silent — no listener, no disk write)
        setNormParams (s.normEnabled, s.normTargetDb, /*notifyListeners=*/false);

        // ADSR (silent)
        setAdsrParams (s.adsrEnabled,
                       s.adsrAttackMs, s.adsrDecayMs,
                       s.adsrSustain,  s.adsrReleaseMs,
                       /*notifyListeners=*/false);

        // EQ (silent)
        setEqParams (s.eqEnabled,
                     s.eq1Freq, s.eq1Gain, s.eq1Q,
                     s.eq2Freq, s.eq2Gain, s.eq2Q,
                     s.eq3Freq, s.eq3Gain, s.eq3Q,
                     /*notifyListeners=*/false);
        setEqFilterModes (s.eq1Mode, s.eq2Mode, s.eq3Mode, /*notifyListeners=*/false);
        setEqGain (s.padGain, /*notify=*/false);

        // Transient detection — runDetection=false prevents blocking disk I/O during pad switch;
        // detection runs later when the waveform is actually displayed for this pad.
        setTransientDetectionEnabled (s.transientDetectionEnabled);
        setTransientThreshold        (s.transientThreshold, /*runDetection=*/false);

        // Grid snap
        setGridSnapEnabled     (s.gridSnapEnabled);
        setGridResolutionIndex (s.gridResolutionIndex);

        // Active tab
        setActiveTabQuiet (s.activeTab);
    }

    void setDuration(double seconds)
    {
        originalDuration = seconds;
        
        // Apply current pitch factor to the displayed duration
        double adjustedDuration = seconds / currentPitchFactor;
        durationLabel.setText(juce::String(adjustedDuration, 2) + " s", juce::dontSendNotification);
        
        // Force repaint
        durationLabel.repaint();
    }
    
    void setPitchFactor(double semitones)
    {
        // Convert semitones to pitch factor (2^(semitones/12))
        currentPitchFactor = std::pow(2.0, semitones / 12.0);
        
        // Update duration display based on pitch factor
        // Pitch up = shorter duration, Pitch down = longer duration
        if (originalDuration > 0.0)
        {
            double adjustedDuration = originalDuration / currentPitchFactor;
            durationLabel.setText(juce::String(adjustedDuration, 2) + " s", juce::dontSendNotification);
        }
        
        // Trigger a repaint to show the "stretched" waveform visually
        // Note: We can't actually stretch the thumbnail, but we can indicate pitch change
        // by changing the waveform color or adding an overlay
        repaint();
        if (waveformComponent != nullptr)
            waveformComponent->repaint();
    }
    
    void updatePitchDisplay(int cents)
    {
        // Format pitch display — whole semitones show "N st", fractional show "N¢"
        juce::String displayText;
        if (cents % 100 == 0)
        {
            int semitones = cents / 100;
            if (semitones == 0)
                displayText = "0 st";
            else if (semitones > 0)
                displayText = "+" + juce::String(semitones) + " st";
            else
                displayText = juce::String(semitones) + " st";
        }
        else
        {
            // Microtonal — show in cents
            if (cents > 0)
                displayText = "+" + juce::String(cents) + "c"; // ¢
            else
                displayText = juce::String(cents) + "c";
        }

        pitchLabel.setText(displayText, juce::dontSendNotification);

        // Pitch factor from cents: pow(2, cents/1200)
        double pitchFactor = std::pow(2.0, (double)cents / 1200.0);
        currentPitchFactor = pitchFactor;

        if (waveformComponent != nullptr)
            waveformComponent->setPitchFactor(pitchFactor, cents / 100);

        // Update duration display
        if (originalDuration > 0)
        {
            double adjustedDuration = originalDuration / pitchFactor;
            durationLabel.setText(juce::String(adjustedDuration, 2) + " s", juce::dontSendNotification);
        }

        // Top info label
        if (cents > 0)
            topInfoLabel.setText("COMPRESSED", juce::dontSendNotification);
        else if (cents < 0)
            topInfoLabel.setText("EXPANDED", juce::dontSendNotification);
        else
            topInfoLabel.setText("", juce::dontSendNotification);

        // Bottom info label — shift detected note name when tune result is active
        if (detectedNoteName.isNotEmpty())
        {
            const int nearestMidi = tuneRootMidiNote - basePitchOffset;
            // shiftedMidi = nearestMidi + user_semitones (approximate for note name display)
            const int approxSemitones = cents / 100;
            const int shiftedMidi = juce::jlimit(0, 127, nearestMidi + approxSemitones);
            static const char* noteNames[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
            const juce::String shiftedName = juce::String(noteNames[shiftedMidi % 12])
                                           + juce::String(shiftedMidi / 12 - 1);
            if (cents == 0)
            {
                const int freqInt = detectedFreqHz > 0.0 ? (int)std::round(detectedFreqHz) : 0;
                juce::String info = detectedNoteName;
                if (freqInt > 0)
                    info += " - " + juce::String(freqInt) + " Hz";
                bottomInfoLabel.setText(info, juce::dontSendNotification);
            }
            else
            {
                const double shiftedFreq = detectedFreqHz * pitchFactor;
                const int shiftedFreqInt = shiftedFreq > 0.0 ? (int)std::round(shiftedFreq) : 0;
                juce::String info = shiftedName;
                if (shiftedFreqInt > 0)
                    info += " - " + juce::String(shiftedFreqInt) + " Hz";
                bottomInfoLabel.setText(info, juce::dontSendNotification);
            }
        }
        else
        {
            // No tune result: show generic pitch direction
            if (cents % 100 == 0)
            {
                int s = cents / 100;
                if (s > 0)
                    bottomInfoLabel.setText("PITCH UP: +" + juce::String(s) + " st", juce::dontSendNotification);
                else if (s < 0)
                    bottomInfoLabel.setText("PITCH DOWN: " + juce::String(s) + " st", juce::dontSendNotification);
                else
                    bottomInfoLabel.setText("ORIGINAL WAVE", juce::dontSendNotification);
            }
            else
            {
                if (cents > 0)
                    bottomInfoLabel.setText("PITCH UP: +" + juce::String(cents) + "c", juce::dontSendNotification);
                else if (cents < 0)
                    bottomInfoLabel.setText("PITCH DOWN: " + juce::String(cents) + "c", juce::dontSendNotification);
                else
                    bottomInfoLabel.setText("ORIGINAL WAVE", juce::dontSendNotification);
            }
        }

        topInfoLabel.repaint();
        bottomInfoLabel.repaint();
        durationLabel.repaint();

        updateWaveformSize();
    }
        
    // skipTransients=true during rapid navigation: skip detectTransients() here and
    // let the deferred timer in MainComponent run it 800ms after navigation stops.
    // knownTotalSamples / knownSampleRate — pass values already obtained on the background
    // thread to avoid creating a reader on the message thread (which blocks for ~7s on MP3).
    void setWaveform(const juce::File& audioFile, bool skipTransients = false,
                     juce::int64 knownTotalSamples = 0, double knownSampleRate = 0.0)
    {
        // Reset ADSR silently — notifyListeners=false prevents saveCurrentSampleState() from
        // firing here, which would clobber the PropertiesFile in-memory store with defaults
        // before getSampleState() reads the previously saved values.
        setAdsrParams(false, 0.0f, 0.0f, 1.0f, 0.0f, /*notifyListeners=*/false);
        // Reset EQ filter modes silently — same pattern as ADSR; real values restored by load lambda.
        setEqFilterModes(2, 2, 2, /*notifyListeners=*/false);
        // Reset normalize silently — real values restored by load lambda.
        setNormParams(false, -6.0f, /*notifyListeners=*/false);

        // Reset tune detection state for the new file
        detectedNoteName = "";
        detectedFreqHz   = 0.0;
        basePitchOffset  = 0;
        centerPitchOffset = 0;
        tuneApplied      = false;
        pitchManual      = false;
        tuneButton.setButtonText("Tune");
        tuneButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        tuneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        tuneButton.setEnabled(true);

        // CRITICAL FIX #1: Store file FIRST
        currentAudioFile = audioFile;

        if (audioFile.existsAsFile())
        {
            // Keep the lower-left footer in sync with the loaded file:
            // "filename · parent folder name".
            sampleNameLabel.setText(makeSampleDisplayName(audioFile), juce::dontSendNotification);

            // If sample metadata was already read on the background thread, use it directly —
            // avoids calling createReaderFor() on the message thread (blocks ~7s for MP3).
            const bool haveMetadata = (knownTotalSamples > 0 && knownSampleRate > 0.0);
            if (haveMetadata)
            {
                originalLengthInSamples = knownTotalSamples;
                originalSampleRate      = knownSampleRate;
            }

            // Only create a reader if we don't already have the metadata.
            std::unique_ptr<juce::AudioFormatReader> reader;
            if (!haveMetadata)
                reader.reset(formatManager.createReaderFor(audioFile));

            if (haveMetadata || reader != nullptr)
            {
                if (!haveMetadata)
                {
                    originalLengthInSamples = reader->lengthInSamples;
                    originalSampleRate = reader->sampleRate;
                }
                
                // Keep the zoom configuration when switching pads — only the
                // scroll position resets so the new sample starts at its left.
                if (waveformComponent != nullptr)
                    waveformComponent->setZoomLevel(waveformZoomLevel);
                waveformViewport.setViewPosition(0, 0);
                
                // CRITICAL FIX #3: Force waveform component to invalidate ALL cache
                if (waveformComponent != nullptr)
                {
                    waveformComponent->setFile(audioFile);  // This clears cachedTotalLength, cachedNumChannels
                }
                
                // CRITICAL FIX #4: Update container size AFTER file is set
                updateWaveformSize();
                updateZoomInfo();

                // Reset start/end points when a new file is loaded
                resetStartPoint();
                resetEndPoint();

                // Transient detection: run immediately on normal load (+button / startup).
                // Skip during navigation (skipTransients=true) — deferred timer will run it.
                if (skipTransients)
                {
                    // Clear stale markers from previous sample; show "?" count until timer fires
                    transientPositionsSeconds.clear();
                    transientCountLabel.setText("T: ?", juce::dontSendNotification);
                    if (waveformComponent != nullptr)
                        waveformComponent->setTransients({});
                }
                else if (transientDetectionEnabled)
                    detectTransients(audioFile);
                else
                {
                    // CRA is OFF — clear any stale markers without running detection
                    transientPositionsSeconds.clear();
                    transientCountLabel.setText("T: 0", juce::dontSendNotification);
                    if (waveformComponent != nullptr)
                        waveformComponent->setTransients({});
                }

                // Auto-select grid resolution based on the new sample's duration
                {
                    double sampleDur = (originalSampleRate > 0.0 && originalLengthInSamples > 0)
                                       ? (double)originalLengthInSamples / originalSampleRate
                                       : 0.0;
                    if (sampleDur > 0.0)
                        autoSelectGridResolution(sampleDur);
                }

            }
            else
            {
                
                if (waveformComponent != nullptr)
                    waveformComponent->setFile(juce::File());
            }
        }
        else
        {
            originalLengthInSamples = 0;
            originalSampleRate = 0.0;
            
            if (waveformComponent != nullptr)
                waveformComponent->setFile(juce::File());
            
            repaint();
        }
    }
    
    void clearWaveform()
    {
        repaint();
        if (waveformComponent != nullptr)
            waveformComponent->repaint();
    }
    
    juce::Rectangle<int> getWaveformArea() const 
    { 
        if (waveformComponent != nullptr)
            return waveformComponent->getBounds();
        return juce::Rectangle<int>();
    }

    // Add listener for MIDI note changes
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void midiNoteChanged(int newNote) = 0;
        virtual void midiChannelChanged(int newChannel) = 0;
        virtual void learningModeChanged(bool isLearning) = 0;
        virtual void pitchOffsetChanged(int pitchOffset) = 0;
        virtual void volumeChanged(float volume) = 0;
        virtual void startPointChanged(double startPointSeconds) = 0;
        virtual void endPointChanged(double endPointSeconds) = 0;
        virtual void loopEnabledChanged(bool isLooping) = 0;
        virtual void freezeChanged(bool isFrozen) = 0;
        virtual void gridSnapChanged(bool isEnabled) = 0;
        virtual void gridResolutionChanged(int index) = 0;
        virtual void detectedNoteChanged(const juce::String& noteName, double freqHz) = 0;
        virtual void transientDetectionEnabledChanged(bool enabled) = 0;
        virtual void oneShotEnabledChanged(bool enabled) = 0;
        virtual void reverseEnabledChanged(bool enabled) = 0;
        virtual void bounceEnabledChanged(bool enabled) = 0;
        virtual void mnFreezeEnabledChanged(bool enabled) = 0;
        virtual void chokeGroupChanged(int group) = 0;
        virtual void fxParamsChanged() = 0;
        virtual void keysEnabledChanged(bool enabled) = 0;
        virtual void pitchStepCentsChanged(int cents) = 0;
        virtual void adsrParamsChanged(bool enabled, float attackMs, float decayMs, float sustain, float releaseMs) = 0;
        virtual void activeTabChanged(int tabIndex) = 0;
        virtual void eqParamsChanged(bool enabled,
                                     float f1, float g1, float q1,
                                     float f2, float g2, float q2,
                                     float f3, float g3, float q3) = 0;
        // Called when the filter mode changes for any band (0=LowCut 1=LowShelf 2=Bell 3=Notch 4=HighShelf 5=HighCut)
        virtual void eqFilterModesChanged(int mode1, int mode2, int mode3) = 0;
        // Called when Norm toggle or target dB changes.
        virtual void normChanged(bool enabled, float targetDb) = 0;
        // Called when the EQ tab gain knob changes (0.0 = silent, 1.0 = unity, 2.0 = +6dB)
        virtual void padGainChanged(float gain) = 0;
        // Called when the per-pad pan slider changes (-1 .. +1).
        virtual void panChanged(float pan) = 0;
        // Rec tab — capture the selected sound-card input into a WAV and load
        // the finished take into the currently selected bank pad (the pad this
        // SampleCard/Rec tab belongs to).
        virtual void beginRecording(int inputSourceId) = 0;
        virtual void endRecording() = 0;
        // Rec tab source selector changed (MainComponent persists it).
        virtual void inputSourceChanged(int inputSourceId) = 0;
        // Rec tab input gain changed (dB, −24…+24).
        virtual void inputGainChanged(float gainDb) = 0;
        // Monitor output enable / route / volume.
        virtual void monitorChanged(bool on) = 0;
        virtual void monitorRouteChanged(int routeId) = 0;
        virtual void monitorVolumeChanged(float volume) = 0;
        // Standalone metronome toggle — independent of recording.
        virtual void metronomeStandaloneChanged(bool on, double bpm) = 0;
        // Metronome volume — 0.0 (silent) to 1.0 (full).
        virtual void metronomeVolumeChanged(float vol) = 0;
        // Drop/clear a kit pad (also used by G-pad transfer mode).
        virtual void dropTargetPad(int padIndex) = 0;
        // Looper tab — single stereo loop track.
        virtual void looperStartRequested() = 0;
        virtual void looperStopRequested() = 0;
        virtual void looperPlayRequested() = 0;
        virtual void looperClearRequested() = 0;
        virtual void looperOverdubRequested() = 0;
        virtual void looperUndoRequested() = 0;
        virtual void looperVolumeChanged(float volume) = 0;
        virtual void looperSourceChanged(int mode) = 0;
        virtual void looperStoreRequested() = 0;
        virtual void looperLoadRequested(int kind, int index) = 0;
        virtual void looperLoopSelected(int kind, int index) = 0;
        virtual void looperDeleteRequested(int kind, int index) = 0;

        virtual void looperTrackSelected(int track) = 0;
        virtual void looperFeedbackChanged(float feedback) = 0;
        virtual void looperReverseRequested(bool reverse) = 0;
        virtual void looperDoubleLengthRequested() = 0;
        virtual void looperHalfLengthRequested() = 0;
        virtual void looperQuantizeChanged(bool enabled) = 0;
        virtual void looperQuantizeModeChanged(int mode) = 0;
        virtual void looperCountInChanged(bool enabled) = 0;
        virtual void looperLengthBarsChanged(int bars) = 0;
        virtual void looperTrackRecordRequested(int track) = 0;
        virtual void looperTrackOverdubRequested(int track) = 0;
        virtual void looperTrackPlayRequested(int track) = 0;
        virtual void looperTrackStopRequested(int track) = 0;
        virtual void looperTrackVolumeChanged(int track, float volume) = 0;
        virtual void looperTrackFeedbackChanged(int track, float feedback) = 0;
        virtual void looperTrackReverseChanged(int track, bool reverse) = 0;
        virtual void looperTrackDoubleRequested(int track) = 0;
        virtual void looperTrackHalfRequested(int track) = 0;
        virtual void looperClearTrackRequested(int track) = 0;
        virtual void looperClearAllRequested() = 0;
        virtual void looperTapTempoRequested() = 0;
        virtual void looperBpmNudgeRequested(int delta) = 0;
        virtual void looperMidiChannelChanged(int channel) = 0;
    };
    
    void addListener(Listener* listener)
    {
        listeners.add(listener);
    }
    
    void removeListener(Listener* listener)
    {
        listeners.remove(listener);
    }
    
    // MIDI Learn public methods
    void setLearningMode(bool learning)
    {
        isLearning = learning;
        learnButton.setToggleState(learning, juce::dontSendNotification);
        if (isLearning)
        {
            learnButton.setButtonText("Learning...");
            listeners.call([this](Listener& l) { l.learningModeChanged(true); });
        }
        else
        {
            learnButton.setButtonText("Learn");
            listeners.call([this](Listener& l) { l.learningModeChanged(false); });
        }
    }
    
    bool isInLearningMode() const { return isLearning; }

    // Show/hide the track-edit banner (label + Apply/Cancel).  Called by
    // MainComponent when a sequencer track is borrowed into the card.
    void setTrackEditMode (bool on, int trackNum)
    {
        trackEditing = on;
        trackEditLabel.setVisible (on);
        trackEditApplyButton.setVisible (on);
        trackEditCancelButton.setVisible (on);

        if (on)
            trackEditLabel.setText ("EDITING TRACK " + juce::String (trackNum + 1),
                                    juce::dontSendNotification);

        resized();
        repaint();
    }
    
    void setMidiNoteFromLearn(int note)
    {
        if (isLearning && note != currentMidiNote)
        {
            currentMidiNote = note;
            updateMidiNoteDisplay();
            
            // Notify listeners of the new note
            listeners.call([this](Listener& l) { l.midiNoteChanged(currentMidiNote); });
            
            // Automatically exit learn mode after setting the note
            if (isLearning)
            {
                isLearning = false;
                learnButton.setToggleState(false, juce::dontSendNotification);
                learnButton.setButtonText("Learn");
                listeners.call([this](Listener& l) { l.learningModeChanged(false); });
            }
            
        }
    }

    private:

        // Background thread that runs YIN pitch detection
        class TuneAnalyzerThread : public juce::Thread
        {
        public:
            TuneAnalyzerThread(SampleCard& owner)
                : juce::Thread("TuneAnalyzer"), owner(owner) {}
            void run() override { owner.runTuneAnalysis(); }
        private:
            SampleCard& owner;
            JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TuneAnalyzerThread)
        };

        // Draggable pitch label — click+drag up/down to change semitone offset.
        // 5px of vertical movement = 1 semitone; drag-up = pitch up.
        class DraggablePitchLabel : public juce::Label
        {
        public:
            // Called during drag AND on release with the new absolute pitch value.
            std::function<void(int newPitch)> onPitchDragged;
            // Called once on mouse-up to persist the final value.
            std::function<void()>             onDragFinished;
            // Called on double-click: reset pitch (and tune) to the original sample.
            std::function<void()>             onPitchReset;
            // Provide the current pitch at drag-start.
            std::function<int()>              getCurrentPitch;
            // Provide the current step size in cents (default 100 = 1 semitone).
            std::function<int()>              getPitchStep;

            void mouseEnter(const juce::MouseEvent&) override
            {
                isHovered = true;
                setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
                repaint();
            }

            void mouseExit(const juce::MouseEvent&) override
            {
                isHovered = false;
                setMouseCursor(juce::MouseCursor::NormalCursor);
                repaint();
            }

            void mouseDown(const juce::MouseEvent& e) override
            {
                dragStartY       = e.getScreenPosition().y;
                pitchAtDragStart = getCurrentPitch ? getCurrentPitch() : 0;
                isDragging       = true;
                repaint();
            }

            void mouseDrag(const juce::MouseEvent& e) override
            {
                // drag UP (negative delta-Y on screen) → pitch up
                // Each 5 px = 1 step; step size determined by getPitchStep() in cents
                int deltaY   = dragStartY - e.getScreenPosition().y;
                int stepSize = getPitchStep ? getPitchStep() : 100;
                int newPitch = juce::jlimit(-4800, 4800, pitchAtDragStart + (deltaY / 5) * stepSize);
                if (onPitchDragged)
                    onPitchDragged(newPitch);
            }

            void mouseUp(const juce::MouseEvent& e) override
            {
                // Compute the same final value as mouseDrag so it is consistent
                int deltaY   = dragStartY - e.getScreenPosition().y;
                int stepSize = getPitchStep ? getPitchStep() : 100;
                int newPitch = juce::jlimit(-4800, 4800, pitchAtDragStart + (deltaY / 5) * stepSize);
                if (onPitchDragged)
                    onPitchDragged(newPitch);
                if (onDragFinished)
                    onDragFinished();
                isDragging = false;
                repaint();
            }

            // Double-click resets pitch (and tune) to the original sample with a
            // brief white flash to confirm.
            void mouseDoubleClick(const juce::MouseEvent&) override
            {
                if (onPitchReset) onPitchReset();
                flashActive = true;
                repaint();
                juce::Timer::callAfterDelay(150, [safeThis = juce::Component::SafePointer<DraggablePitchLabel>(this)]()
                {
                    if (auto* p = safeThis.getComponent()) { p->flashActive = false; p->repaint(); }
                });
            }

            // Override paint to add hover/drag highlight glow
            void paint(juce::Graphics& g) override
            {
                juce::Label::paint(g);
                if (flashActive)
                {
                    // Bright white fill flash on double-click reset
                    g.setColour(juce::Colour(0x88F5F9F8));
                    g.fillRect(getLocalBounds().reduced(1));
                }
                else if (isHovered || isDragging)
                {
                    // Subtle white outline glow to signal interactivity
                    g.setColour(juce::Colour(0x44F5F9F8));
                    g.drawRect(getLocalBounds().reduced(1), 1);
                }
            }

        private:
            int  dragStartY       = 0;
            int  pitchAtDragStart = 0;
            bool isHovered        = false;
            bool isDragging       = false;
            bool flashActive      = false;
        };

        // Timer for pulsing the 1Shot button while a one-shot tail is completing.
        class OneShotPulseTimer : public juce::Timer
        {
        public:
            OneShotPulseTimer(SampleCard& owner) : owner(owner) {}
            void timerCallback() override { owner.oneShotPulseTick(); }
        private:
            SampleCard& owner;
        };

        // Scrollbar height constant (Windows default ~14px, macOS ~15px)
        static constexpr int SCROLLBAR_HEIGHT = 24;
        // High-resolution WaveformComponent that renders directly from audio data
        // In SampleCard.h - Replace the WaveformComponent class with this fixed version

        class WaveformComponent : public juce::Component,
                                private juce::Timer
        {
        public:
            WaveformComponent(juce::AudioFormatManager& formatManager,
                            juce::File& currentAudioFile,
                            int& pitchOffsetRef)
                : formatManager(formatManager),
                currentAudioFile(currentAudioFile),
                pitchOffset(pitchOffsetRef)
            {
                setOpaque(true);
                startTimer(100);
            }

            void setFile(const juce::File& newFile)
            {
                // Always clear loading state — even if the file is the same one.
                // The guard below only skips cache invalidation, but the overlay must
                // always disappear when a file (re-)arrives.
                isLoading = false;
                // Hide playhead — new sample hasn't started playing yet
                playheadNormalized = -1.0f;
                prevPlayheadX      = -1;

                if (currentAudioFile != newFile)
                {
                    currentAudioFile = newFile;

                    // Invalidate pre-computed peaks — new peaks arrive via setAudioPeaks()
                    peaksReady.store(false);

                    // Clear legacy reader cache (kept for detectTransients compatibility)
                    cachedReader.reset();
                    cachedTotalLength = 0;
                    cachedNumChannels = 0;
                    lastFile = juce::File();
                }

                repaint();  // Always repaint so the loading overlay is cleared
            }

            // Show a "Loading..." overlay. Cleared automatically when setFile() is called.
            void setLoading(bool loading)
            {
                isLoading = loading;
                repaint();
            }

            void setRecordingOverlay(bool active)
            {
                isRecordingOverlayActive = active;
                lastLiveBins = -1;
                lastLiveSamples = -1;
                repaint();
            }

            void setLiveWaveformSource (const LiveRecordingWaveform* source)
            {
                liveSource = source;
                repaint();
            }

            // Called from SampleCard's 60fps timer while a Rec-tab take is running.
            void updateLiveRecording()
            {
                if (! isRecordingOverlayActive || liveSource == nullptr)
                    return;

                const int bins = liveSource->getCompletedBins();
                const juce::int64 samples = liveSource->getCapturedSamples();
                if (bins != lastLiveBins || samples != lastLiveSamples)
                {
                    lastLiveBins = bins;
                    lastLiveSamples = samples;
                    repaint();
                }
            }

            // ===== CROSSHAIR (touch readout) =====
            bool  crosshairVisible = false;
            float crosshairX = 0.0f;
            float crosshairY = 0.0f;

            void updateCrosshair (const juce::MouseEvent& e)
            {
                crosshairVisible = true;
                crosshairX = (float) e.x;
                crosshairY = (float) e.y;
                repaint();
            }

            void mouseMove  (const juce::MouseEvent& e) override { updateCrosshair (e); }

            void mouseExit  (const juce::MouseEvent&) override
            {
                if (crosshairVisible)
                {
                    crosshairVisible = false;
                    repaint();
                }
            }

            void paint(juce::Graphics& g) override
            {
                auto bounds = getLocalBounds();
                
                // Fill background — light gray
                g.setColour(Theme::waveBackground());
                g.fillRect(bounds);

                // Draw border
                g.setColour(Theme::waveBorder());
                g.drawRect(bounds, 2);

                // Live capture view — replaces the pad waveform while recording.
                if (isRecordingOverlayActive && liveSource != nullptr)
                {
                    paintLiveRecording (g, bounds);
                    return;
                }

                // Loading indicator — shown while background thread reads the new file
                if (isLoading)
                {
                    g.setColour(Theme::waveLoading());
                    g.fillRect(bounds);
                    g.setColour(Theme::waveLine());
                    g.setFont(juce::Font(13.0f, juce::Font::italic));
                    g.drawText("Loading...", bounds, juce::Justification::centred, true);
                    return;
                }

                if (!currentAudioFile.existsAsFile())
                {
                    g.setColour(juce::Colour(0xA6F5F9F8));
                    g.setFont(juce::Font(14.0f, juce::Font::italic));
                    g.drawText("No waveform", bounds, juce::Justification::centred, true);
                    return;
                }

                // Use pre-computed peaks — zero disk I/O on the message thread.
                // Peaks are built on the background thread before callAsync and set via
                // setAudioPeaks(). Until they arrive paint() shows a brief placeholder.
                if (!peaksReady.load())
                {
                    g.setColour(Theme::waveLoading());
                    g.fillRect(bounds);
                    g.setColour(Theme::waveLine());
                    g.setFont(juce::Font(13.0f, juce::Font::italic));
                    g.drawText("Building waveform...", bounds, juce::Justification::centred, true);
                    return;
                }

                // Split inner area: top strip = time ruler, remaining = waveform
                const int rulerHeight = 16;
                auto innerBounds = bounds.reduced(2);
                if (innerBounds.isEmpty())
                    return;

                // Dimensions derived from pre-computed peak metadata (no file read)
                const double originalDuration = (peakSampleRate > 0.0)
                    ? (double)peakTotalSamples / peakSampleRate : 0.0;

                auto rulerBounds    = innerBounds.removeFromTop(rulerHeight);
                auto waveformBounds = innerBounds;

                int renderWidth  = waveformBounds.getWidth();
                int renderHeight = waveformBounds.getHeight();
                int renderTop    = waveformBounds.getY();
                int renderBottom = waveformBounds.getBottom();
                int renderCenter = waveformBounds.getCentreY();

                double totalLength = static_cast<double>(peakTotalSamples);
                int    numChannels = peakNumChannels;

                if (totalLength <= 0 || numChannels <= 0)
                {
                    g.setColour(juce::Colour(0xA6F5F9F8));
                    g.setFont(juce::Font(14.0f, juce::Font::italic));
                    g.drawText("Invalid audio data", bounds, juce::Justification::centred, true);
                    return;
                }
                
                // ===== CRITICAL FIX #2: Calculate samplesPerPixel correctly =====
                double samplesPerPixel;
                double expansionFactor = 1.0;
                
                if (pitchOffset < 0) // Pitch DOWN - EXPANDED view
                {
                    expansionFactor = std::pow(2.0, std::abs(pitchOffset) / 1200.0);
                    expansionFactor = juce::jmin(expansionFactor, 16.0);

                    // renderWidth is already viewportWidth * expansionFactor (set in updateWaveformSize)
                    // so simply divide totalLength by renderWidth to get samples per pixel
                    samplesPerPixel = totalLength / renderWidth;


                }
                else if (pitchOffset > 0) // Pitch UP - COMPRESSED view
                {
                    double compressionFactor = std::pow(2.0, (double)pitchOffset / 1200.0);
                    compressionFactor = juce::jmin(compressionFactor, 16.0);
                    samplesPerPixel = (totalLength / renderWidth) * compressionFactor;
                }
                else // Normal view
                {
                    samplesPerPixel = totalLength / renderWidth;
                }
                
                // ===== DRAW MAIN WAVEFORM =====
                if (numChannels > 1)
                {
                    // STEREO - Draw channels in separate vertical spaces
                    juce::Path leftPath, rightPath;
                    
                    int halfHeight = renderHeight / 2;
                    int leftTop = renderTop;
                    int leftBottom = renderTop + halfHeight;
                    int rightTop = renderTop + halfHeight;
                    int rightBottom = renderBottom;
                    
                    // Use pre-computed peaks — array lookup only, no disk I/O
                    for (int x = 0; x < renderWidth; ++x)
                    {
                        if ((double)x * samplesPerPixel >= totalLength)
                            break;

                        float leftMin, leftMax, rightMin, rightMax;
                        getPeaksForPixel(x, samplesPerPixel, leftMin, leftMax, rightMin, rightMax);

                        // Apply display gain — peaks > 1.0 will be clamped by jlimit (shows clipping)
                        leftMax  *= displayGain * waveAmpZoom; leftMin  *= displayGain * waveAmpZoom;
                        rightMax *= displayGain * waveAmpZoom; rightMin *= displayGain * waveAmpZoom;

                        float xPos = waveformBounds.getX() + x;

                        // Left channel
                        float leftCenterY    = leftTop + halfHeight * 0.5f;
                        float leftHalfHeight = halfHeight * 0.5f;
                        float leftYTop    = juce::jlimit((float)leftTop + 1.0f, (float)leftBottom - 1.0f,
                                                          leftCenterY - leftMax * leftHalfHeight);
                        float leftYBottom = juce::jlimit((float)leftTop + 1.0f, (float)leftBottom - 1.0f,
                                                          leftCenterY - leftMin * leftHalfHeight);
                        leftPath.startNewSubPath(xPos, leftYTop);
                        leftPath.lineTo(xPos, leftYBottom);

                        // Right channel
                        float rightCenterY    = rightTop + halfHeight * 0.5f;
                        float rightHalfHeight = halfHeight * 0.5f;
                        float rightYTop    = juce::jlimit((float)rightTop + 1.0f, (float)rightBottom - 1.0f,
                                                           rightCenterY - rightMax * rightHalfHeight);
                        float rightYBottom = juce::jlimit((float)rightTop + 1.0f, (float)rightBottom - 1.0f,
                                                           rightCenterY - rightMin * rightHalfHeight);
                        rightPath.startNewSubPath(xPos, rightYTop);
                        rightPath.lineTo(xPos, rightYBottom);
                    }
                    
                    // Left channel — dark charcoal gradient, lighter at edges
                    {
                        juce::ColourGradient grad(Theme::traceEdge(), 0.0f, (float)leftTop,
                                                  Theme::traceEdge(), 0.0f, (float)leftBottom, false);
                        grad.addColour(0.5, Theme::traceCentre());
                        g.setGradientFill(grad);
                        g.strokePath(leftPath, juce::PathStrokeType(1.5f));
                    }

                    // Right channel — same gradient in its vertical range
                    {
                        juce::ColourGradient grad(Theme::traceEdge(), 0.0f, (float)rightTop,
                                                  Theme::traceEdge(), 0.0f, (float)rightBottom, false);
                        grad.addColour(0.5, Theme::traceCentre());
                        g.setGradientFill(grad);
                        g.strokePath(rightPath, juce::PathStrokeType(1.5f));
                    }

                    // Channel divider
                    g.setColour(Theme::waveLine());
                    g.drawHorizontalLine(renderTop + halfHeight,
                                        waveformBounds.getX(), waveformBounds.getRight());

                    g.setColour(Theme::waveLine());
                    g.setFont(juce::Font(10.0f));
                    g.drawText("L", waveformBounds.getX() + 5, leftTop + 2, 20, 15,
                            juce::Justification::left);
                    g.drawText("R", waveformBounds.getX() + 5, rightTop + 2, 20, 15,
                            juce::Justification::left);
                }
                else
                {
                    // MONO - draw single waveform using pre-computed peaks
                    juce::Path waveformPath;

                    for (int x = 0; x < renderWidth; ++x)
                    {
                        if ((double)x * samplesPerPixel >= totalLength)
                            break;

                        float minVal, maxVal, dummyR1, dummyR2;
                        getPeaksForPixel(x, samplesPerPixel, minVal, maxVal, dummyR1, dummyR2);

                        // Apply display gain
                        maxVal *= displayGain * waveAmpZoom; minVal *= displayGain * waveAmpZoom;

                        float xPos      = waveformBounds.getX() + x;
                        float centerY   = renderTop + renderHeight * 0.5f;
                        float halfHt    = renderHeight * 0.5f;
                        float yTop      = juce::jlimit((float)renderTop + 1.0f, (float)renderBottom - 1.0f,
                                                        centerY - maxVal * halfHt);
                        float yBottom   = juce::jlimit((float)renderTop + 1.0f, (float)renderBottom - 1.0f,
                                                        centerY - minVal * halfHt);
                        waveformPath.startNewSubPath(xPos, yTop);
                        waveformPath.lineTo(xPos, yBottom);
                    }
                    
                    // Dark charcoal gradient — lighter at top/bottom edges, darkest in center
                    {
                        juce::ColourGradient grad(Theme::traceEdge(), 0.0f, (float)renderTop,
                                                  Theme::traceEdge(), 0.0f, (float)renderBottom, false);
                        grad.addColour(0.5, Theme::traceCentre());
                        g.setGradientFill(grad);
                        g.strokePath(waveformPath, juce::PathStrokeType(1.5f));
                    }
                }
                
                // Draw center line
                g.setColour(Theme::waveLine().withAlpha(0.5f));
                g.drawHorizontalLine(renderCenter, waveformBounds.getX(), waveformBounds.getRight());

                // ===== TIME RULER AND GRID LINES =====
                float actualWaveformWidth = getActualWaveformWidth(renderWidth);

                if (originalDuration > 0.0 && actualWaveformWidth > 0.0f)
                {
                    float pixelsPerSecond = actualWaveformWidth / (float)originalDuration;
                    double majorInterval, minorInterval;
                    getTickIntervals(pixelsPerSecond, majorInterval, minorInterval);

                    // --- Grid lines over waveform — use selected resolution when snap is ON ---
                    double gridMajor, gridMinor;
                    if (gridSnapActive && gridResolutionSeconds > 0.0)
                    {
                        gridMajor = gridResolutionSeconds;
                        gridMinor = gridResolutionSeconds / 2.0;
                    }
                    else
                    {
                        gridMajor = majorInterval;
                        gridMinor = minorInterval;
                    }

                    float majorPx = (gridMajor > 0.0 && originalDuration > 0.0)
                                    ? (float)(gridMajor / originalDuration) * actualWaveformWidth
                                    : 0.0f;
                    float minorPx = majorPx * 0.5f;

                    if (majorPx >= 2.0f)
                    {
                        for (double t = gridMinor; t < originalDuration; t += gridMinor)
                        {
                            int n = (int)std::round(t / gridMinor);
                            bool isMajor = (n % 2 == 0);
                            if (minorPx < 2.0f && !isMajor) continue; // skip minor when too dense
                            float x = waveformBounds.getX() + (float)(t / originalDuration * actualWaveformWidth);
                            if (x >= waveformBounds.getRight()) break;
                            g.setColour(Theme::gridLine(isMajor));
                            g.drawVerticalLine((int)(x + 0.5f), waveformBounds.getY(), waveformBounds.getBottom());
                        }
                    }

                    // --- Ruler background — slightly darker than waveform ---
                    g.setColour(Theme::waveRulerBackground());
                    g.fillRect(rulerBounds);
                    g.setColour(Theme::waveRulerText());
                    g.drawRect(rulerBounds, 1);

                    g.setFont(juce::Font(9.0f));

                    // "0" at origin
                    g.setColour(Theme::rulerLabel());
                    g.drawVerticalLine(rulerBounds.getX(),
                                       rulerBounds.getBottom() - 8, rulerBounds.getBottom() - 1);
                    g.drawText("0", rulerBounds.getX() + 2, rulerBounds.getY(),
                               20, rulerHeight - 2, juce::Justification::centredLeft, false);

                    // Minor and major ticks + labels
                    for (double t = minorInterval; t < originalDuration; t += minorInterval)
                    {
                        int n = (int)std::round(t / minorInterval);
                        bool isMajor = (n % 2 == 0);
                        float x = rulerBounds.getX() + (float)(t / originalDuration * actualWaveformWidth);
                        if (x >= rulerBounds.getRight()) break;

                        g.setColour(Theme::tickColour(isMajor));
                        int tickH = isMajor ? 8 : 4;
                        g.drawVerticalLine((int)(x + 0.5f),
                                           rulerBounds.getBottom() - tickH, rulerBounds.getBottom() - 1);

                        if (isMajor)
                        {
                            double rounded = std::round(t * 1000.0) / 1000.0;
                            juce::String label;
                            if (rounded >= 10.0 || rounded == (double)(int)(rounded + 0.5))
                                label = juce::String((int)(rounded + 0.5));
                            else
                                label = juce::String(rounded, majorInterval < 0.1 ? 2 : 1);

                            g.setColour(Theme::rulerLabel());
                            g.drawText(label, (int)(x + 0.5f) - 15, rulerBounds.getY(),
                                       30, rulerHeight - 4, juce::Justification::centred, false);
                        }
                    }
                }

                // Draw transient positions as small tick marks at waveform top
                if (!transientPositionsNormalized.empty())
                {
                    g.setColour(juce::Colour(0xFF00E676).withAlpha(0.75f));
                    for (float tn : transientPositionsNormalized)
                    {
                        float tx = waveformBounds.getX() + tn * actualWaveformWidth;
                        if (tx >= waveformBounds.getRight()) break;
                        g.drawVerticalLine((int)(tx + 0.5f),
                                           waveformBounds.getY(),
                                           waveformBounds.getY() + 6);
                        // Small downward triangle cap
                        juce::Path tick;
                        tick.addTriangle(tx - 2.5f, (float)waveformBounds.getY(),
                                         tx + 2.5f, (float)waveformBounds.getY(),
                                         tx,         (float)waveformBounds.getY() + 5.0f);
                        g.fillPath(tick);
                    }
                }

                // Draw loop region highlight (semi-transparent overlay between start and end)
                if (loopHighlightEnabled)
                {
                    float hlStartX = waveformBounds.getX() + startMarkerNormalized * actualWaveformWidth;
                    float hlEndX   = waveformBounds.getX() + endMarkerNormalized   * actualWaveformWidth;
                    g.setColour(juce::Colour(0xFF00E676).withAlpha(0.20f)); // rgba(180,255,0,0.20)
                    g.fillRect(juce::Rectangle<float>(hlStartX, (float)waveformBounds.getY(),
                                                      hlEndX - hlStartX, (float)waveformBounds.getHeight()));
                }

                // ===== ADSR ENVELOPE OVERLAY =====
                if (adsrOverlayEnabled && originalDuration > 0.0)
                {
                    float startX  = waveformBounds.getX() + startMarkerNormalized * actualWaveformWidth;
                    float endX    = waveformBounds.getX() + endMarkerNormalized   * actualWaveformWidth;
                    float regionW = endX - startX;
                    if (regionW > 2.0f)
                    {
                        double regionDur = (double)(endMarkerNormalized - startMarkerNormalized) * originalDuration;
                        float yTop    = (float)waveformBounds.getY();
                        float yBottom = (float)waveformBounds.getBottom();
                        float sustY   = yBottom - (yBottom - yTop) * juce::jlimit(0.0f, 1.0f, adsrSustain);

                        float atkFrac  = (regionDur > 0.0) ? juce::jlimit(0.0f, 1.0f, (adsrAttackMs  / 1000.0f) / (float)regionDur) : 0.0f;
                        float dcyFrac  = (regionDur > 0.0) ? juce::jlimit(0.0f, 1.0f - atkFrac, (adsrDecayMs   / 1000.0f) / (float)regionDur) : 0.0f;
                        float relFrac  = (regionDur > 0.0) ? juce::jlimit(0.0f, 1.0f, (adsrReleaseMs / 1000.0f) / (float)regionDur) : 0.0f;

                        float atkX      = startX + atkFrac * regionW;
                        float dcyX      = atkX   + dcyFrac * regionW;
                        float relStartX = juce::jmax(dcyX, endX - relFrac * regionW);

                        juce::Path envPath;
                        envPath.startNewSubPath(startX,    yBottom);
                        envPath.lineTo         (atkX,      yTop);
                        envPath.lineTo         (dcyX,      sustY);
                        envPath.lineTo         (relStartX, sustY);
                        envPath.lineTo         (endX,      yBottom);
                        envPath.closeSubPath();

                        g.setColour(juce::Colour(0xFF00E676).withAlpha(0.25f)); // fuchsia fill
                        g.fillPath(envPath);
                        g.setColour(juce::Colour(0xFF00E676).withAlpha(0.60f)); // fuchsia outline
                        g.strokePath(envPath, juce::PathStrokeType(1.5f));
                    }
                }

                // Draw start point marker — deep red normally, flash orange on transient snap
                // Flash alternates bright/dim each 100ms tick for a pulse effect
                bool flashOn = (markerFlashCountdown > 0) && (markerFlashCountdown % 2 != 0);
                juce::Colour startMarkerColour = flashOn
                    ? juce::Colour(0xFF00E676)
                    : juce::Colour(0xFFF5F9F8);
                float markerX = waveformBounds.getX() + startMarkerNormalized * actualWaveformWidth;
                g.setColour(startMarkerColour.withAlpha(0.9f));
                g.drawLine(markerX, (float)rulerBounds.getY(),
                           markerX, (float)waveformBounds.getBottom(), 2.0f);
                {
                    juce::Path handle;
                    handle.addTriangle(markerX - 5, (float)rulerBounds.getY(),
                                       markerX + 5, (float)rulerBounds.getY(),
                                       markerX,     (float)rulerBounds.getY() + 8);
                    g.fillPath(handle);
                }

                // Draw end point marker — cyan normally, flash orange on transient snap
                bool endFlashOn = (endMarkerFlashCountdown > 0) && (endMarkerFlashCountdown % 2 != 0);
                juce::Colour endMarkerColour = endFlashOn
                    ? juce::Colour(0xFF00E676)  // cyan flash matching end snap buttons
                    : juce::Colour(0xFF00E676); // normal cyan
                float endMarkerX = waveformBounds.getX() + endMarkerNormalized * actualWaveformWidth;
                g.setColour(endMarkerColour.withAlpha(0.9f));
                g.drawLine(endMarkerX, (float)rulerBounds.getY(),
                           endMarkerX, (float)waveformBounds.getBottom(), 2.0f);
                {
                    juce::Path endHandle;
                    endHandle.addTriangle(endMarkerX - 5, (float)waveformBounds.getBottom(),
                                          endMarkerX + 5, (float)waveformBounds.getBottom(),
                                          endMarkerX,     (float)waveformBounds.getBottom() - 8);
                    g.fillPath(endHandle);
                }

                // ===== ZOOM INDICATOR — top-left corner of ruler, tracks visible area =====
                if (zoomLevel > 1.005)
                {
                    juce::String zoomText = juce::String(zoomLevel, 1) + "x";
                    auto indicRect = juce::Rectangle<int>(viewScrollX + 4, rulerBounds.getY() + 1,
                                                          44, rulerHeight - 2);
                    g.setColour(juce::Colour(0xCC001C1C));
                    g.fillRoundedRectangle(indicRect.toFloat(), 2.0f);
                    g.setColour(juce::Colour(0xFF00E676));
                    g.setFont(juce::Font(9.0f, juce::Font::bold));
                    g.drawText(zoomText, indicRect, juce::Justification::centred, false);
                }

                // ===== PLAYHEAD — drawn on top of everything =====
                if (playheadNormalized >= 0.0f && playheadNormalized <= 1.0f)
                {
                    const float phX = waveformBounds.getX() + playheadNormalized * actualWaveformWidth;

                    // Vertical line spanning the full waveform height. Black on
                    // the light "paper" waveform of the Dark theme, but the
                    // terminal themes have a black panel, so use the accent there.
                    g.setColour (Theme::isTerminal() ? Theme::accent()
                                                     : juce::Colour (0xFF021A1A));
                    g.drawLine(phX, (float)waveformBounds.getY(),
                               phX, (float)waveformBounds.getBottom(), 1.5f);

                    // Arrow indicator: directional left/right in bounce mode, downward otherwise.
                    juce::Path phTri;
                    if (playheadBounceMode)
                    {
                        // Directional triangle pointing in the current travel direction.
                        const float ry = (float)rulerBounds.getY() + 1.0f;
                        if (playheadDir >= 0)
                        {
                            // Right-pointing arrow ▶
                            phTri.addTriangle(phX,        ry,
                                              phX,        ry + 8.0f,
                                              phX + 6.0f, ry + 4.0f);
                        }
                        else
                        {
                            // Left-pointing arrow ◀
                            phTri.addTriangle(phX,        ry,
                                              phX,        ry + 8.0f,
                                              phX - 6.0f, ry + 4.0f);
                        }
                    }
                    else
                    {
                        // Default: small downward triangle at the top of the ruler
                        phTri.addTriangle(phX - 3.0f, (float)rulerBounds.getY(),
                                          phX + 3.0f, (float)rulerBounds.getY(),
                                          phX,        (float)rulerBounds.getY() + 6.0f);
                    }
                    g.fillPath(phTri);
                }

                // ===== RECORDING OVERLAY — drawn on top of everything =====
                if (isRecordingOverlayActive)
                {
                    g.setColour(juce::Colour(0x55D9534F));  // semi-transparent red
                    g.fillRect(bounds);
                    g.setColour(juce::Colour(0xFFF5F9F8));
                    g.setFont(juce::Font(16.0f, juce::Font::bold));
                    g.drawText("RECORDING...", bounds, juce::Justification::centred, false);
                }

                // ===== CROSSHAIR READOUT — time + amplitude under the finger =====
                if (crosshairVisible)
                {
                    const auto crossColour = Theme::crosshair();

                    const float cx = juce::jlimit ((float) waveformBounds.getX(),
                                                   (float) waveformBounds.getRight(),
                                                   crosshairX);
                    const float cy = juce::jlimit ((float) waveformBounds.getY(),
                                                   (float) waveformBounds.getBottom(),
                                                   crosshairY);

                    g.setColour (crossColour.withAlpha (0.85f));
                    g.drawLine (cx, (float) waveformBounds.getY(),
                                cx, (float) waveformBounds.getBottom(), 1.0f);
                    g.drawLine ((float) waveformBounds.getX(), cy,
                                (float) waveformBounds.getRight(), cy, 1.0f);

                    double timeSec = 0.0;
                    if (originalDuration > 0.0 && actualWaveformWidth > 0.0f)
                        timeSec = (double) (cx - (float) waveformBounds.getX())
                                / (double) actualWaveformWidth * originalDuration;

                    const float halfHt  = juce::jmax (1.0f, (float) waveformBounds.getHeight() * 0.5f);
                    const float centreY = (float) waveformBounds.getCentreY();
                    const float amp     = juce::jlimit (-1.0f, 1.0f, (centreY - cy) / halfHt);
                    const float db      = juce::Decibels::gainToDecibels (std::abs (amp), -60.0f);

                    juce::String readout;
                    readout << juce::String (timeSec, 3) << " s    "
                            << (db >= 0.0f ? "+" : "") << juce::String (db, 1) << " dB";

                    g.setFont (juce::Font (11.0f, juce::Font::bold));
                    const int tw = (int) std::ceil (g.getCurrentFont().getStringWidthFloat (readout)) + 14;
                    const int bx = (int) juce::jlimit ((float) bounds.getX() + 4.0f,
                                                       (float) bounds.getRight() - (float) tw - 4.0f,
                                                       cx + 10.0f);
                    const int by = (int) juce::jlimit ((float) bounds.getY() + 4.0f,
                                                       (float) bounds.getBottom() - 22.0f,
                                                       cy - 26.0f);

                    const juce::Rectangle<int> box (bx, by, tw, 18);
                    g.setColour (juce::Colour (0xE6021A1A));
                    g.fillRoundedRectangle (box.toFloat(), 3.0f);
                    g.setColour (crossColour);
                    g.drawRoundedRectangle (box.toFloat(), 3.0f, 1.0f);
                    g.drawText (readout, box.reduced (5, 0), juce::Justification::centredLeft, false);
                }
            }

            void setPitchFactor(double factor, int semitones)
            {
                currentPitchFactor = factor;
                currentSemitones = semitones;
                repaint();
            }

            // Set start marker position (0.0 = start, 1.0 = end).
            // Uses dirty-region repaint (only the affected vertical strip) when ADSR overlay
            // is inactive, so the message thread stays free during continuous knob drag.
            // Falls back to full repaint when ADSR overlay is on (its shape spans the region).
            void setStartMarker(float normalized)
            {
                const float newNorm = juce::jlimit(0.0f, endMarkerNormalized - 0.001f, normalized);
                if (newNorm == startMarkerNormalized) return;

                if (adsrOverlayEnabled)
                {
                    startMarkerNormalized = newNorm;
                    repaint();
                    return;
                }

                auto fullBounds  = getLocalBounds();
                auto innerBounds = fullBounds.reduced(2);
                const float actualWidth = getActualWaveformWidth(innerBounds.getWidth());
                const int margin = 3;
                const int oldX = innerBounds.getX() + (int)(startMarkerNormalized * actualWidth);
                const int newX = innerBounds.getX() + (int)(newNorm * actualWidth);
                startMarkerNormalized = newNorm;

                // Union of old and new strips — covers loop-highlight left-edge change too
                const int x1 = juce::jmin(oldX, newX) - margin;
                const int x2 = juce::jmax(oldX, newX) + margin + 2;
                repaint(x1, fullBounds.getY(), x2 - x1, fullBounds.getHeight());
            }

            float getStartMarker() const { return startMarkerNormalized; }

            // Set end marker position (0.0 = start, 1.0 = end).
            // Same dirty-region optimisation as setStartMarker.
            void setEndMarker(float normalized)
            {
                const float newNorm = juce::jlimit(startMarkerNormalized + 0.001f, 1.0f, normalized);
                if (newNorm == endMarkerNormalized) return;

                if (adsrOverlayEnabled)
                {
                    endMarkerNormalized = newNorm;
                    repaint();
                    return;
                }

                auto fullBounds  = getLocalBounds();
                auto innerBounds = fullBounds.reduced(2);
                const float actualWidth = getActualWaveformWidth(innerBounds.getWidth());
                const int margin = 3;
                const int oldX = innerBounds.getX() + (int)(endMarkerNormalized * actualWidth);
                const int newX = innerBounds.getX() + (int)(newNorm * actualWidth);
                endMarkerNormalized = newNorm;

                // Union of old and new strips — covers loop-highlight right-edge change too
                const int x1 = juce::jmin(oldX, newX) - margin;
                const int x2 = juce::jmax(oldX, newX) + margin + 2;
                repaint(x1, fullBounds.getY(), x2 - x1, fullBounds.getHeight());
            }

            float getEndMarker() const { return endMarkerNormalized; }

            void setLoopHighlight(bool enabled)
            {
                loopHighlightEnabled = enabled;
                repaint();
            }

            // Push snap-grid state so paint() draws lines at the chosen resolution.
            void setGridResolution(bool snapActive, double resolutionSec)
            {
                gridSnapActive       = snapActive;
                gridResolutionSeconds = resolutionSec;
                repaint();
            }

            // Transient markers — normalized positions [0,1]
            void setTransients(const std::vector<float>& positions)
            {
                transientPositionsNormalized = positions;
                repaint();
            }

            // Briefly flash the start marker orange to show a transient snap occurred
            void flashStartMarker()
            {
                markerFlashCountdown = 6; // ~600ms at 100ms timer intervals
                repaint();
            }

            // Briefly flash the end marker orange to show a transient snap occurred
            void flashEndMarker()
            {
                endMarkerFlashCountdown = 6;
                repaint();
            }

            void setZoomLevel(double z) { zoomLevel = z; }

            void setScrollOffset(int scrollX) { viewScrollX = scrollX; }

            // Visual gain scaling — multiplies peak values before Y mapping so clipping shows as flat lines.
            void setDisplayGain(float gain) { displayGain = gain; repaint(); }

            // Vertical (amplitude) zoom from the on-screen +/- buttons.
            void nudgeWaveAmpZoom (float factor)
            {
                waveAmpZoom = juce::jlimit (0.1f, 20.0f, waveAmpZoom * factor);
                repaint();
            }

            float getWaveAmpZoom() const { return waveAmpZoom; }

            void resetWaveAmpZoom()
            {
                waveAmpZoom = 1.0f;
                repaint();
            }

            // Set pre-computed peak data (computed on background thread before callAsync).
            // After this call paint() has everything it needs — zero disk I/O on message thread.
            void setAudioPeaks(std::unique_ptr<WaveformPeakBin[]> peaks,
                               int numCh, juce::int64 numSamples, double sampleRate)
            {
                peakBinData      = std::move(peaks);
                peakNumChannels  = numCh;
                peakTotalSamples = numSamples;
                peakSampleRate   = sampleRate;
                peaksReady.store(true);
            }

            // Called by SampleCard's updatePlayhead() before setPlayheadPosition().
            // Stores bounce mode and direction so paint() draws the correct arrow.
            // Triggers a repaint of the playhead strip when direction changes.
            void setPlayheadBounceAndDirection(int dir, bool bounceActive)
            {
                const bool dirChanged    = (dir != playheadDir);
                const bool modeChanged   = (bounceActive != playheadBounceMode);
                playheadDir        = dir;
                playheadBounceMode = bounceActive;
                // Repaint playhead strip so the arrow updates in the current frame.
                if ((dirChanged || modeChanged) && prevPlayheadX >= 0)
                {
                    const int margin = 8; // wider margin to cover the 6px triangle
                    repaint(prevPlayheadX - margin, getLocalBounds().getY(),
                            2 * margin + 2, getLocalBounds().getHeight());
                }
            }

            // Called by SampleCard's 60fps PlayheadTimer.
            // normalizedPos is the audio playback position mapped to [0,1] over the full sample.
            // Pass -1 to hide the playhead (no note playing).
            // Only repaints the thin dirty strip where the playhead moved — not the full waveform.
            void setPlayheadPosition(float normalizedPos)
            {
                if (normalizedPos == playheadNormalized) return;

                auto fullBounds   = getLocalBounds();
                auto innerBounds  = fullBounds.reduced(2);
                innerBounds.removeFromTop(16); // ruler height
                int renderWidth   = innerBounds.getWidth();
                float actualWidth = getActualWaveformWidth(renderWidth);

                const int margin = 3; // px either side of the 1.5px line

                // Erase previous strip
                if (prevPlayheadX >= 0)
                    repaint(prevPlayheadX - margin, fullBounds.getY(),
                            2 * margin + 2, fullBounds.getHeight());

                playheadNormalized = normalizedPos;

                if (normalizedPos >= 0.0f && normalizedPos <= 1.0f)
                {
                    int px = innerBounds.getX() + (int)(normalizedPos * actualWidth);
                    repaint(px - margin, fullBounds.getY(),
                            2 * margin + 2, fullBounds.getHeight());
                    prevPlayheadX = px;
                }
                else
                {
                    prevPlayheadX = -1;
                }
            }

            // ADSR envelope overlay — drawn as semi-transparent fuchsia shape over the waveform.
            // Uses startMarkerNormalized / endMarkerNormalized already stored in this component.
            // Dirty-region repaint: only repaints the start-to-end marker area so the full
            // waveform peak rendering is clipped to that region — fast enough for real-time
            // drag updates without needing to suppress repaints during knob drag.
            void setAdsrOverlay(bool enabled, float atkMs, float dcyMs, float sus, float relMs)
            {
                adsrOverlayEnabled = enabled;
                adsrAttackMs  = atkMs;
                adsrDecayMs   = dcyMs;
                adsrSustain   = sus;
                adsrReleaseMs = relMs;
                // When enabled state changes, do a full repaint to clear/show the shape.
                // During drag (enabled stays true), use dirty region for performance.
                if (enabled && getWidth() > 4)
                {
                    float renderW = (float)(getWidth() - 4);
                    float actualW = getActualWaveformWidth((int)renderW);
                    int x1 = juce::jmax(0,          (int)(2.0f + startMarkerNormalized * actualW) - 4);
                    int x2 = juce::jmin(getWidth(),  (int)(2.0f + endMarkerNormalized   * actualW) + 4);
                    repaint(x1, 0, x2 - x1, getHeight());
                }
                else
                {
                    repaint();  // full repaint when disabling to clear the overlay
                }
            }

            // Callbacks: invoked when user drags either marker
            std::function<void(float)> onMarkerDragged;
            std::function<void(float)> onEndMarkerDragged;

            // Zoom callbacks
            // Exposed so the zoom logic can keep the marked region in view.
            float getStartMarkerNormalized() const { return startMarkerNormalized; }
            float getEndMarkerNormalized()   const { return endMarkerNormalized; }
            int   getMarkerPixelWidth()      const
            {
                auto b = getLocalBounds().reduced (2);
                return getActualWaveformWidth (b.getWidth());
            }

            std::function<void(double factor, int mouseXInComponent)> onZoomChanged;
            std::function<void()> onZoomReset;

            void mouseDown(const juce::MouseEvent& event) override
            {
                    updateCrosshair (event);

                if (event.getNumberOfClicks() > 1)
                    return; // double-click handled by mouseDoubleClick

                // Pick the marker closest to the click position
                auto bounds = getLocalBounds().reduced(2);
                float actualWidth = getActualWaveformWidth(bounds.getWidth());
                float startX = bounds.getX() + startMarkerNormalized * actualWidth;
                float endX   = bounds.getX() + endMarkerNormalized   * actualWidth;
                float dStart = std::abs((float)event.x - startX);
                float dEnd   = std::abs((float)event.x - endX);

                // Only grab a marker when the touch lands near it; everywhere else
                // the drag drives the crosshair readout instead of jumping a marker.
                constexpr float grabRadius = 16.0f;
                currentDragTarget = (juce::jmin (dStart, dEnd) <= grabRadius)
                                        ? ((dStart <= dEnd) ? DragTarget::Start : DragTarget::End)
                                        : DragTarget::None;

                if (currentDragTarget != DragTarget::None)
                    updateMarkerFromMouse(event.x);
            }

            void mouseDrag(const juce::MouseEvent& event) override
            {
                updateCrosshair (event);

                if (currentDragTarget != DragTarget::None)
                    updateMarkerFromMouse(event.x);
            }

            void mouseUp(const juce::MouseEvent& event) override
            {
                currentDragTarget = DragTarget::None;
            }

            void mouseWheelMove(const juce::MouseEvent& event,
                                const juce::MouseWheelDetails& wheel) override
            {
                // Vertical scroll → zoom in/out centered on cursor
                if (wheel.deltaY != 0.0f && onZoomChanged)
                {
                    const double factor = wheel.deltaY > 0.0f ? 1.2 : (1.0 / 1.2);
                    onZoomChanged(factor, event.x);
                }
                // Note: consume event — use scrollbar to pan when zoomed
            }

            void mouseDoubleClick(const juce::MouseEvent&) override
            {
                if (onZoomReset)
                    onZoomReset();
            }

        private:
            // Choose "nice" tick intervals so major ticks are at least 40px apart.
            static void getTickIntervals(float pixelsPerSecond, double& majorOut, double& minorOut)
            {
                static constexpr double niceVals[] = {
                    0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 60.0, 300.0
                };
                majorOut = 300.0;
                for (auto v : niceVals)
                {
                    if (pixelsPerSecond * (float)v >= 40.0f)
                    {
                        majorOut = v;
                        break;
                    }
                }
                minorOut = majorOut / 2.0;
            }

            // Returns the pixel width actually covered by waveform data.
            // For pitch-up the waveform only fills the left portion of renderWidth;
            // for pitch-down/normal the waveform fills the full renderWidth.
            float getActualWaveformWidth(int renderWidth) const
            {
                if (pitchOffset > 0)
                {
                    double compressionFactor = std::pow(2.0, (double)pitchOffset / 1200.0);
                    compressionFactor = juce::jmin(compressionFactor, 16.0);
                    return (float)(renderWidth / compressionFactor);
                }
                return (float)renderWidth;
            }

            void updateMarkerFromMouse(int mouseX)
            {
                auto bounds = getLocalBounds().reduced(2);
                if (bounds.getWidth() <= 0) return;
                float actualWidth = getActualWaveformWidth(bounds.getWidth());
                float rawNorm = (mouseX - bounds.getX()) / actualWidth;

                const float minGap  = 0.001f;
                const int   margin  = 3;

                if (currentDragTarget == DragTarget::Start)
                {
                    float newNorm = juce::jlimit(0.0f, endMarkerNormalized - minGap, rawNorm);
                    if (adsrOverlayEnabled)
                    {
                        startMarkerNormalized = newNorm;
                        repaint();
                    }
                    else
                    {
                        const int oldX = bounds.getX() + (int)(startMarkerNormalized * actualWidth);
                        const int newX = bounds.getX() + (int)(newNorm * actualWidth);
                        startMarkerNormalized = newNorm;
                        const int x1 = juce::jmin(oldX, newX) - margin;
                        const int x2 = juce::jmax(oldX, newX) + margin + 2;
                        repaint(x1, 0, x2 - x1, getHeight());
                    }
                    if (onMarkerDragged)
                        onMarkerDragged(newNorm);
                }
                else if (currentDragTarget == DragTarget::End)
                {
                    float newNorm = juce::jlimit(startMarkerNormalized + minGap, 1.0f, rawNorm);
                    if (adsrOverlayEnabled)
                    {
                        endMarkerNormalized = newNorm;
                        repaint();
                    }
                    else
                    {
                        const int oldX = bounds.getX() + (int)(endMarkerNormalized * actualWidth);
                        const int newX = bounds.getX() + (int)(newNorm * actualWidth);
                        endMarkerNormalized = newNorm;
                        const int x1 = juce::jmin(oldX, newX) - margin;
                        const int x2 = juce::jmax(oldX, newX) + margin + 2;
                        repaint(x1, 0, x2 - x1, getHeight());
                    }
                    if (onEndMarkerDragged)
                        onEndMarkerDragged(newNorm);
                }
            }

            void timerCallback() override
            {
                if (currentAudioFile != lastFile)
                {
                    cachedReader.reset();
                    lastFile = currentAudioFile;
                    repaint();
                }
                if (markerFlashCountdown > 0)
                {
                    --markerFlashCountdown;
                    repaint();
                }
                if (endMarkerFlashCountdown > 0)
                {
                    --endMarkerFlashCountdown;
                    repaint();
                }
            }

            // Draw the live recording (post-gain capture) instead of the pad file.
            // The take grows from left to right over at least kMinVisibleSeconds,
            // then compresses to fit the full recorded duration.
            void paintLiveRecording (juce::Graphics& g, juce::Rectangle<int> bounds)
            {
                const int rulerHeight = 16;
                auto innerBounds = bounds.reduced (2);
                if (innerBounds.isEmpty())
                    return;

                auto rulerBounds    = innerBounds.removeFromTop (rulerHeight);
                auto waveformBounds = innerBounds;
                const int renderWidth  = waveformBounds.getWidth();
                const int renderHeight = waveformBounds.getHeight();
                if (renderWidth <= 0 || renderHeight <= 0)
                    return;

                const int completed = liveSource->getCompletedBins();
                const int numChannels = liveSource->getNumChannels();
                const double sampleRate = liveSource->getSampleRate();
                const juce::int64 recordedSamples = (juce::int64) completed
                                                    * LiveRecordingWaveform::kSamplesPerBin;
                const double recordedDuration = sampleRate > 0.0
                    ? (double) recordedSamples / sampleRate : 0.0;
                const double elapsed = sampleRate > 0.0
                    ? (double) liveSource->getCapturedSamples() / sampleRate : 0.0;
                const double visibleDuration = juce::jmax (
                    LiveRecordingWaveform::kMinVisibleSeconds, recordedDuration);
                const double samplesPerPixel = (visibleDuration * sampleRate)
                                                / (double) renderWidth;

                // Subtle red recording tint over the waveform area.
                g.setColour (juce::Colour (0x1800E676));
                g.fillRect (waveformBounds);

                // Time ruler for the live take.
                g.setColour (Theme::waveRulerBackground());
                g.fillRect (rulerBounds);
                g.setColour (Theme::waveRulerText());
                g.drawRect (rulerBounds, 1);
                g.setFont (juce::Font (9.0f));

                const float pixelsPerSecond = (float) renderWidth / (float) visibleDuration;
                double majorInterval = 1.0, minorInterval = 0.5;
                getTickIntervals (pixelsPerSecond, majorInterval, minorInterval);

                for (double t = 0.0; t <= visibleDuration + 0.0001; t += minorInterval)
                {
                    const int n = (int) std::round (t / minorInterval);
                    const bool isMajor = (n % 2 == 0);
                    const float x = rulerBounds.getX()
                                    + (float) (t / visibleDuration * renderWidth);
                    if (x >= rulerBounds.getRight())
                        break;

                    g.setColour (Theme::tickColour (isMajor));
                    const int tickH = isMajor ? 8 : 4;
                    g.drawVerticalLine ((int) (x + 0.5f),
                                        rulerBounds.getBottom() - tickH,
                                        rulerBounds.getBottom() - 1);

                    if (isMajor)
                    {
                        g.setColour (Theme::rulerLabel());
                        g.drawText (juce::String (t, majorInterval < 0.1 ? 2 : 1),
                                    (int) (x + 0.5f) - 15, rulerBounds.getY(),
                                    30, rulerHeight - 4,
                                    juce::Justification::centred, false);
                    }
                }

                const float ampScale = displayGain * waveAmpZoom;
                const auto* data = liveSource->getBins();
                auto peaksForPixel = [&] (int x, float& minL, float& maxL,
                                          float& minR, float& maxR)
                {
                    const double s0 = (double) x * samplesPerPixel;
                    const double s1 = juce::jmin ((double) recordedSamples,
                                                  (double) (x + 1) * samplesPerPixel);
                    int b0 = (int) std::floor (s0 / (double) LiveRecordingWaveform::kSamplesPerBin);
                    int b1 = (int) std::ceil  (s1 / (double) LiveRecordingWaveform::kSamplesPerBin);
                    b0 = juce::jlimit (0, completed - 1, b0);
                    b1 = juce::jlimit (b0 + 1, completed, b1);

                    minL = minR = 1.0f;
                    maxL = maxR = -1.0f;
                    for (int b = b0; b < b1; ++b)
                    {
                        minL = juce::jmin (minL, data[b].minL);
                        maxL = juce::jmax (maxL, data[b].maxL);
                        minR = juce::jmin (minR, data[b].minR);
                        maxR = juce::jmax (maxR, data[b].maxR);
                    }
                };

                if (completed > 0)
                {
                    const juce::Colour liveColour (0xFF00E676);

                    if (numChannels > 1)
                    {
                        const int halfHeight = renderHeight / 2;
                        const int leftTop = waveformBounds.getY();
                        const int leftBottom = leftTop + halfHeight;
                        const int rightTop = leftBottom;
                        const int rightBottom = waveformBounds.getBottom();

                        juce::Path leftPath, rightPath;
                        for (int x = 0; x < renderWidth; ++x)
                        {
                            if ((double) x * samplesPerPixel >= (double) recordedSamples)
                                break;

                            float minL, maxL, minR, maxR;
                            peaksForPixel (x, minL, maxL, minR, maxR);
                            minL *= ampScale; maxL *= ampScale;
                            minR *= ampScale; maxR *= ampScale;

                            const float xPos = (float) waveformBounds.getX() + (float) x;
                            const float lc  = leftTop + halfHeight * 0.5f;
                            const float lhh = halfHeight * 0.5f;
                            leftPath.startNewSubPath (xPos,
                                juce::jlimit ((float) leftTop + 1.0f, (float) leftBottom - 1.0f,
                                              lc - maxL * lhh));
                            leftPath.lineTo (xPos,
                                juce::jlimit ((float) leftTop + 1.0f, (float) leftBottom - 1.0f,
                                              lc - minL * lhh));

                            const float rc  = rightTop + halfHeight * 0.5f;
                            const float rhh = halfHeight * 0.5f;
                            rightPath.startNewSubPath (xPos,
                                juce::jlimit ((float) rightTop + 1.0f, (float) rightBottom - 1.0f,
                                              rc - maxR * rhh));
                            rightPath.lineTo (xPos,
                                juce::jlimit ((float) rightTop + 1.0f, (float) rightBottom - 1.0f,
                                              rc - minR * rhh));
                        }

                        g.setColour (liveColour);
                        g.strokePath (leftPath,  juce::PathStrokeType (1.5f));
                        g.strokePath (rightPath, juce::PathStrokeType (1.5f));

                        g.setColour (Theme::waveLine());
                        g.drawHorizontalLine (leftBottom, waveformBounds.getX(),
                                              waveformBounds.getRight());
                        g.setFont (juce::Font (10.0f));
                        g.drawText ("L", waveformBounds.getX() + 5, leftTop + 2, 20, 15,
                                    juce::Justification::left);
                        g.drawText ("R", waveformBounds.getX() + 5, rightTop + 2, 20, 15,
                                    juce::Justification::left);
                    }
                    else
                    {
                        juce::Path wave;
                        const float centerY = waveformBounds.getY() + renderHeight * 0.5f;
                        const float halfHt  = renderHeight * 0.5f;
                        for (int x = 0; x < renderWidth; ++x)
                        {
                            if ((double) x * samplesPerPixel >= (double) recordedSamples)
                                break;

                            float minL, maxL, minR, maxR;
                            peaksForPixel (x, minL, maxL, minR, maxR);
                            minL *= ampScale; maxL *= ampScale;

                            const float xPos = (float) waveformBounds.getX() + (float) x;
                            const float yTop = juce::jlimit (
                                (float) waveformBounds.getY() + 1.0f,
                                (float) waveformBounds.getBottom() - 1.0f,
                                centerY - maxL * halfHt);
                            const float yBottom = juce::jlimit (
                                (float) waveformBounds.getY() + 1.0f,
                                (float) waveformBounds.getBottom() - 1.0f,
                                centerY - minL * halfHt);
                            wave.startNewSubPath (xPos, yTop);
                            wave.lineTo (xPos, yBottom);
                        }
                        g.setColour (liveColour);
                        g.strokePath (wave, juce::PathStrokeType (1.5f));
                    }
                }

                // Center line / stereo divider.
                g.setColour (Theme::waveLine().withAlpha (0.5f));
                if (numChannels > 1)
                    g.drawHorizontalLine (waveformBounds.getY() + renderHeight / 2,
                                          waveformBounds.getX(), waveformBounds.getRight());
                else
                    g.drawHorizontalLine (waveformBounds.getCentreY(),
                                          waveformBounds.getX(), waveformBounds.getRight());

                // REC badge + elapsed time, top-right inside the waveform.
                {
                    const juce::String timeText = juce::String (elapsed, 1) + "s";
                    auto badge = juce::Rectangle<int> (
                        juce::jmax (waveformBounds.getX(), waveformBounds.getRight() - 112),
                        waveformBounds.getY() + 6, 104, 18);
                    g.setColour (juce::Colour (0xCC021A1A));
                    g.fillRoundedRectangle (badge.toFloat(), 3.0f);
                    g.setColour (juce::Colour (0xFFD9534F));
                    g.fillEllipse ((float) badge.getX() + 6.0f, (float) badge.getY() + 6.0f,
                                   6.0f, 6.0f);
                    g.setColour (juce::Colours::white);
                    g.setFont (juce::Font (11.0f, juce::Font::bold));
                    g.drawText ("REC  " + timeText, badge.withTrimmedLeft (14),
                                juce::Justification::centredLeft, false);
                }
            }

            juce::AudioFormatManager& formatManager;
            juce::File& currentAudioFile;
            int& pitchOffset;
            double currentPitchFactor = 1.0;
            int currentSemitones = 0;
            juce::File lastFile;
            std::unique_ptr<juce::AudioFormatReader> cachedReader;
            juce::int64 cachedTotalLength = 0;
            int cachedNumChannels = 0;
            float startMarkerNormalized = 0.0f;
            float endMarkerNormalized   = 1.0f;
            bool loopHighlightEnabled   = false;
            bool isLoading              = false;  // true while background thread reads new file
            bool isRecordingOverlayActive = false;  // true while Rec tab is recording
            const LiveRecordingWaveform* liveSource = nullptr;
            int lastLiveBins = -1;
            juce::int64 lastLiveSamples = -1;

            // Grid snap display state
            bool   gridSnapActive        = false;
            double gridResolutionSeconds = 1.0;

            // Transient detection display
            std::vector<float> transientPositionsNormalized;
            int markerFlashCountdown    = 0; // start marker flash countdown (100ms ticks)
            int endMarkerFlashCountdown = 0; // end marker flash countdown

            enum class DragTarget { None, Start, End };
            DragTarget currentDragTarget = DragTarget::None;

            double zoomLevel   = 1.0;  // Current zoom level for indicator display
            int    viewScrollX = 0;    // Viewport scroll offset — updated via setScrollOffset()
            float  displayGain = 1.0f; // Visual gain scaling (set by EQ tab gain knob)
            float  waveAmpZoom = 1.0f; // Extra vertical zoom from the +/- buttons

            // Playhead — written from SampleCard's 60fps timer, read only in paint()
            float playheadNormalized  = -1.0f;  // -1 = hidden
            int   prevPlayheadX       = -1;     // pixel X from last frame, for dirty-region erase
            int   playheadDir         = 1;      // +1=forward, -1=backward (bounce mode only)
            bool  playheadBounceMode  = false;  // true while Bnc is active — draws directional arrow

            // ADSR envelope overlay state
            bool   adsrOverlayEnabled = false;
            float  adsrAttackMs   = 0.0f;
            float  adsrDecayMs    = 0.0f;
            float  adsrSustain    = 1.0f;
            float  adsrReleaseMs  = 0.0f;

            // Pre-computed peak data — set by setAudioPeaks(), used by paint()
            std::unique_ptr<WaveformPeakBin[]> peakBinData;
            std::atomic<bool> peaksReady { false };
            juce::int64 peakTotalSamples = 0;
            int         peakNumChannels  = 0;
            double      peakSampleRate   = 44100.0;

            // Look up min/max for display pixel x at the given samplesPerPixel ratio.
            // Spans one or more bins; returns symmetric values if only one channel stored.
            void getPeaksForPixel(int x, double samplesPerPixel,
                                  float& minL, float& maxL,
                                  float& minR, float& maxR) const noexcept
            {
                const double invTotal = (peakTotalSamples > 0)
                                        ? (double)kWaveformPeakBins / (double)peakTotalSamples
                                        : 0.0;
                const int b0 = juce::jlimit(0, kWaveformPeakBins - 1,
                                             (int)(x * samplesPerPixel * invTotal));
                const int b1 = juce::jlimit(b0 + 1, kWaveformPeakBins,
                                             (int)((x + 1) * samplesPerPixel * invTotal) + 1);
                minL = minR = 1.0f;
                maxL = maxR = -1.0f;
                for (int b = b0; b < b1; ++b)
                {
                    minL = juce::jmin(minL, peakBinData[b].minL);
                    maxL = juce::jmax(maxL, peakBinData[b].maxL);
                    minR = juce::jmin(minR, peakBinData[b].minR);
                    maxR = juce::jmax(maxR, peakBinData[b].maxR);
                }
            }

            JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WaveformComponent)
        };
    
    
    
    void adjustMidiNote(int delta)
    {
        // If currently disabled (-1), first +delta brings it to 0 (re-enable from bottom).
        const int base = (currentMidiNote < 0) ? -1 : currentMidiNote;
        int newNote = base + delta;

        // Constrain to valid MIDI range (0-127)
        if (newNote >= 0 && newNote <= 127)
        {
            currentMidiNote = newNote;
            updateMidiNoteDisplay();
            listeners.call([this](Listener& l) { l.midiNoteChanged(currentMidiNote); });
        }
    }
    
    void adjustMidiChannel(int delta)
    {
        int newChannel = currentMidiChannel + delta;
        
        // Allow channel 0 for "All Channels", then 1-16
        if (delta > 0) // Incrementing
        {
            if (currentMidiChannel == 16)
                newChannel = 0; // Wrap to All Channels
            else if (currentMidiChannel == 0)
                newChannel = 1; // From All to channel 1
        }
        else if (delta < 0) // Decrementing
        {
            if (currentMidiChannel == 1)
                newChannel = 0; // Wrap to All Channels
            else if (currentMidiChannel == 0)
                newChannel = 16; // From All to channel 16
        }
        
        // Ensure valid range
        if (newChannel >= 0 && newChannel <= 16)
        {
            currentMidiChannel = newChannel;
            updateMidiChannelDisplay();
            
            // Notify listeners
            listeners.call([this](Listener& l) { l.midiChannelChanged(currentMidiChannel); });
            
        }
    }
    
    void updateMidiNoteDisplay()
    {
        if (currentMidiNote < 0)
        {
            midiNoteLabel.setText("-- (off)", juce::dontSendNotification);
            midiNoteLabel.setColour(juce::Label::textColourId, juce::Colour(0x6600E676));
        }
        else
        {
            juce::String noteName = juce::MidiMessage::getMidiNoteName(currentMidiNote, true, true, true);
            midiNoteLabel.setText(juce::String(currentMidiNote) + " (" + noteName + ")",
                                  juce::dontSendNotification);
            midiNoteLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        }
    }

    void updateMidiChannelDisplay()
    {
        if (currentMidiChannel < 0)
        {
            midiChannelLabel.setText("Ch --", juce::dontSendNotification);
            midiChannelLabel.setColour(juce::Label::textColourId, juce::Colour(0x6600E676));
        }
        else if (currentMidiChannel == 0)
        {
            midiChannelLabel.setText("Ch All", juce::dontSendNotification);
            midiChannelLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        }
        else
        {
            midiChannelLabel.setText("Ch " + juce::String(currentMidiChannel),
                                     juce::dontSendNotification);
            midiChannelLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
        }
    }
    
    void toggleLearnMode()
    {
        isLearning = !isLearning;
        learnButton.setToggleState(isLearning, juce::dontSendNotification);
        
        if (isLearning)
        {
            learnButton.setButtonText("Learning...");
            // Notify listeners that we're entering learn mode
            listeners.call([this](Listener& l) { l.learningModeChanged(true); });
        }
        else
        {
            learnButton.setButtonText("Learn");
            // Notify listeners that we're exiting learn mode
            listeners.call([this](Listener& l) { l.learningModeChanged(false); });
        }
    }
    
    void notifyStartPointChanged()
    {
        double seconds = (originalDuration > 0.0) ? startPointNormalized * originalDuration : 0.0;
        listeners.call([&](Listener& l) { l.startPointChanged(seconds); });
    }

    void notifyEndPointChanged()
    {
        double seconds = (originalDuration > 0.0) ? endPointNormalized * originalDuration : originalDuration;
        listeners.call([&](Listener& l) { l.endPointChanged(seconds); });
    }

    // Helper method to update pitch button tooltips
    void updatePitchButtonLabels()
    {
        // Update button tooltips to reflect the new behavior
        pitchDownButton.setTooltip("Lower pitch (longer duration)");
        pitchUpButton.setTooltip("Higher pitch (shorter duration)");
    }
    
void adjustPitchDown()
{
    const int newOffset = pitchOffset - currentPitchStepCents;
    if (newOffset >= -4800 && newOffset <= 4800)
    {
        pitchOffset = newOffset;
        pitchManual = true;
        updatePitchDisplay(pitchOffset);
        listeners.call([this](Listener& l) { l.pitchOffsetChanged(pitchOffset); });
    }
}

void adjustPitchUp()
{
    const int newOffset = pitchOffset + currentPitchStepCents;
    if (newOffset >= -4800 && newOffset <= 4800)
    {
        pitchOffset = newOffset;
        pitchManual = true;
        updatePitchDisplay(pitchOffset);
        listeners.call([this](Listener& l) { l.pitchOffsetChanged(pitchOffset); });
    }
}
    
    
    // =========================================================================
    // Transient detection and snapping

    // Analyse the audio file and build the transientPositionsSeconds list.
    // Uses a 512-sample sliding window; marks onset when RMS jumps > 4× previous window.
    // NOTE: duration is computed from the reader — does NOT depend on originalDuration so
    // this is safe to call from setWaveform() before setDuration() has been called.
    void detectTransients(const juce::File& audioFile)
    {
        transientPositionsSeconds.clear();
        if (waveformComponent != nullptr)
            waveformComponent->setTransients({});

        if (!audioFile.existsAsFile())
            return;

        std::unique_ptr<juce::AudioFormatReader> reader(
            formatManager.createReaderFor(audioFile));
        if (reader == nullptr)
            return;

        const double sr           = reader->sampleRate;
        const juce::int64 totalSamples = reader->lengthInSamples;

        // Compute duration directly from the reader — independent of originalDuration
        const double duration = (sr > 0.0 && totalSamples > 0)
                                    ? (double)totalSamples / sr
                                    : 0.0;
        if (duration <= 0.0)
            return;

        const int    windowSize    = 512;
        const double threshold     = transientThreshold;  // controlled by Sens knob
        const double minGapSeconds = 0.02;  // ignore transients closer than 20 ms

        const int numCh = juce::jmin((int)reader->numChannels, 2);

        // Read the whole file ONCE.  The old per-window `reader->read` loop issued
        // thousands of tiny (seek + decode) reads, which is why detection took 10s+.
        // One full decode + an in-memory scan is far faster.
        const juce::int64 cap = (juce::int64) 1 << 30;
        const int totalInt = (int) (totalSamples > cap ? cap : totalSamples);
        juce::AudioBuffer<float> full (numCh, juce::jmax (1, totalInt));
        reader->read (&full, 0, totalInt, 0, true, true);

        const float* ch0 = full.getReadPointer (0);
        const float* ch1 = (numCh > 1) ? full.getReadPointer (1) : ch0;

        double prevRMS        = 0.0;
        double lastTransientT = -1.0;

        for (int pos = 0; pos + windowSize <= totalInt; pos += windowSize)
        {
            double sumSq = 0.0;
            for (int i = 0; i < windowSize; ++i)
            {
                const double v0 = (double) ch0[pos + i];
                const double v1 = (double) ch1[pos + i];
                sumSq += v0 * v0 + v1 * v1;
            }
            const double rms = std::sqrt (sumSq / (double) (windowSize * numCh));

            if (prevRMS > 0.001 && rms > prevRMS * threshold)
            {
                const double t = (double) pos / sr;
                if (t - lastTransientT >= minGapSeconds)
                {
                    transientPositionsSeconds.push_back (t);
                    lastTransientT = t;
                }
            }
            prevRMS = rms;
        }

        const int transientCount = (int)transientPositionsSeconds.size();

        transientCountLabel.setText("T: " + juce::String(transientCount), juce::dontSendNotification);

        // Normalise against the reader-derived duration (not originalDuration)
        if (waveformComponent != nullptr)
        {
            std::vector<float> normalised;
            normalised.reserve(transientPositionsSeconds.size());
            for (double t : transientPositionsSeconds)
                normalised.push_back((float)(t / duration));
            waveformComponent->setTransients(normalised);
        }
    }

    // Move end marker to the nearest transient BEFORE current end (but after start marker).
    void snapEndToPrevTransient()
    {
        if (transientPositionsSeconds.empty() || originalDuration <= 0.0)
            return;

        double currentEnd   = endPointNormalized   * originalDuration;
        double currentStart = startPointNormalized  * originalDuration;
        const double epsilon = 0.005;

        double best = -1.0;
        for (double t : transientPositionsSeconds)
        {
            // Must be before current end AND strictly after start marker
            if (t < currentEnd - epsilon && t > currentStart + epsilon)
                if (t > best) best = t;
        }

        if (best >= 0.0)
        {
            setEndPoint(best);
            notifyEndPointChanged();
            if (waveformComponent != nullptr)
                waveformComponent->flashEndMarker();
        }
        else
        {
            // Nothing valid — flash button briefly to indicate no target
            prevEndTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
            juce::Timer::callAfterDelay(300, [this]
            {
                prevEndTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
            });
        }
    }

    // Move end marker to the nearest transient AFTER current end.
    void snapEndToNextTransient()
    {
        if (transientPositionsSeconds.empty() || originalDuration <= 0.0)
            return;

        double currentEnd = endPointNormalized * originalDuration;
        const double epsilon = 0.005;

        double best = -1.0;
        for (double t : transientPositionsSeconds)
        {
            if (t > currentEnd + epsilon && (best < 0.0 || t < best))
                best = t;
        }

        if (best >= 0.0 && best < originalDuration)
        {
            setEndPoint(best);
            notifyEndPointChanged();
            if (waveformComponent != nullptr)
                waveformComponent->flashEndMarker();
        }
        else
        {
            nextEndTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
            juce::Timer::callAfterDelay(300, [this]
            {
                nextEndTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
            });
        }
    }

    // Move start marker to the nearest transient BEFORE current start.
    void snapToPrevTransient()
    {
        if (transientPositionsSeconds.empty() || originalDuration <= 0.0)
            return;

        double currentStart = startPointNormalized * originalDuration;
        const double epsilon = 0.005;

        double best = -1.0;
        for (double t : transientPositionsSeconds)
            if (t < currentStart - epsilon && t > best)
                best = t;

        if (best >= 0.0)
        {
            setStartPoint(best);
            notifyStartPointChanged();
            if (waveformComponent != nullptr)
                waveformComponent->flashStartMarker();
        }
        else
        {
            prevTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
            juce::Timer::callAfterDelay(300, [this]
            {
                prevTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
            });
        }
    }

    // Move start marker to the nearest transient AFTER current start (but before end marker).
    void snapToNextTransient()
    {
        if (transientPositionsSeconds.empty() || originalDuration <= 0.0)
            return;

        double currentStart = startPointNormalized * originalDuration;
        double currentEnd   = endPointNormalized   * originalDuration;
        const double epsilon = 0.005;

        double best = -1.0;
        for (double t : transientPositionsSeconds)
        {
            // Must be after current start AND strictly before end marker
            if (t > currentStart + epsilon && t < currentEnd - epsilon)
                if (best < 0.0 || t < best) best = t;
        }

        if (best >= 0.0)
        {
            setStartPoint(best);
            notifyStartPointChanged();
            if (waveformComponent != nullptr)
                waveformComponent->flashStartMarker();
        }
        else
        {
            nextTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
            juce::Timer::callAfterDelay(300, [this]
            {
                nextTransientButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF00E676));
            });
        }
    }

/*     void updateWaveformSize()
    {
        if (waveformComponent == nullptr || waveformContainer == nullptr)
            return;
        
        auto viewportBounds = waveformViewport.getLocalBounds();
        int containerWidth = viewportBounds.getWidth();
        
        if (pitchOffset != 0)
        {

            double pitchFactor = std::pow(2.0, pitchOffset / 12.0);
            containerWidth = (int)(viewportBounds.getWidth() * pitchFactor);
            // containerWidth = (int)(viewportBounds.getWidth() / pitchFactor);

        }
        
        // Ensure minimum width
        containerWidth = juce::jmax(containerWidth, viewportBounds.getWidth());   

        // Set container size
        waveformContainer->setBounds(0, 0, containerWidth, viewportBounds.getHeight());
        
        // Set waveform component to fill the container
        waveformComponent->setBounds(waveformContainer->getLocalBounds().reduced(2));

        // Always anchor to left side
        waveformViewport.setViewPosition(0, 0);
    }  */
    
    void updateWaveformSize(bool preserveScroll = false)
    {
        if (waveformComponent == nullptr || waveformContainer == nullptr)
            return;

        auto viewportBounds = waveformViewport.getLocalBounds();
        if (viewportBounds.getWidth() <= 0 || viewportBounds.getHeight() <= 0)
            return;

        // ===== CRITICAL FIX: Account for scrollbar height in container =====
        // Container height = viewport height - scrollbar height (so waveform isn't squished)
        int containerHeight = viewportBounds.getHeight() - SCROLLBAR_HEIGHT;
        containerHeight = juce::jmax(1, containerHeight);  // Ensure positive

        int containerWidth;
        if (pitchOffset < 0) // Pitch DOWN - EXPAND
        {
            double expansionFactor = std::pow(2.0, std::abs(pitchOffset) / 1200.0);
            expansionFactor = juce::jmin(expansionFactor, 16.0);
            containerWidth = (int)(viewportBounds.getWidth() * expansionFactor * waveformZoomLevel);
        }
        else
        {
            containerWidth = (int)(viewportBounds.getWidth() * waveformZoomLevel);
        }

        // Cap maximum width — dynamic to support up to 100x zoom
        const int maxWidth = juce::jmax(11200, (int)(viewportBounds.getWidth() * 110));
        containerWidth = juce::jmin(containerWidth, maxWidth);
        containerWidth = juce::jmax(containerWidth, viewportBounds.getWidth());

        // Set container bounds with adjusted height
        waveformContainer->setBounds(0, 0, containerWidth, containerHeight);
        waveformComponent->setBounds(waveformContainer->getLocalBounds().reduced(2));

        // Pass current zoom level to waveform component for indicator display
        if (waveformComponent != nullptr)
            waveformComponent->setZoomLevel(waveformZoomLevel);

        // ===== CRITICAL FIX #3: Always show scrollbar (true = always visible) =====
        waveformViewport.setScrollBarsShown(false, true);

        // Reset scroll position (unless preserving for zoom centering)
        if (!preserveScroll)
            waveformViewport.setViewPosition(0, 0);
        waveformComponent->repaint();
    }

    // Empty pad overlay
    juce::Label emptyStateLabel;
        bool        isEmptyPad = false;

    // Custom LookAndFeel for the bold + button
        // Transparent waveform zoom button: only a thin outline + the sign, so
        // the waveform stays visible behind it.
        struct WaveZoomButton : public juce::TextButton
        {
            using juce::TextButton::TextButton;

            void paintButton (juce::Graphics& g, bool highlighted, bool down) override
            {
                auto b = getLocalBounds().toFloat().reduced (1.0f);

                auto colour = Theme::isTerminal() ? Theme::accent()
                                                  : juce::Colour (0xFFF5F9F8);
                if (down)         colour = colour.brighter (0.35f);
                if (highlighted)  colour = colour.brighter (0.15f);

                g.setColour (colour.withAlpha (down ? 1.0f : 0.8f));
                g.drawRoundedRectangle (b, 5.0f, 1.5f);

                g.setFont (juce::Font (14.0f, juce::Font::bold));
                g.setColour (colour);
                g.drawText (getButtonText(), b, juce::Justification::centred, false);
            }
        };

        struct BoldPlusButtonLAF : public JaibaLookAndFeel
    {
        juce::Font getTextButtonFont(juce::TextButton&, int) override
        {
            return juce::Font(16.0f, juce::Font::bold);
        }
        void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour&,
                                   bool, bool) override
        {
            auto bounds = button.getLocalBounds().toFloat();
            g.setColour(juce::Colour(0xFF001C1C));  // dark fill
            g.fillRect(bounds);
            g.setColour(juce::Colour(0xFF00E676));  // neon green border
            g.drawRect(bounds, 1.0f);
        }
        void drawButtonText(juce::Graphics& g, juce::TextButton& button, bool, bool) override
        {
            auto bounds = button.getLocalBounds().toFloat();
            g.setColour(juce::Colour(0xFF00E676));  // neon green text
            g.setFont(getTextButtonFont(button, button.getHeight()));
            g.drawText(button.getButtonText(), bounds, juce::Justification::centred);
        }
    };
    BoldPlusButtonLAF boldPlusLaf;

    // UI Components
    juce::TextButton addButton{"+"};
    juce::TextButton prevButton{"Prev"};
    juce::TextButton nextButton{"Next"};
    juce::TextButton learnButton{"Learn"};  // MIDI Learn button

    // Track-edit banner — shown while a sequencer track is borrowed into the card.
    juce::Label      trackEditLabel;
    juce::TextButton trackEditApplyButton  { "Apply to track" };
    juce::TextButton trackEditCancelButton { "Cancel" };
    // Finger-sized horizontal scrollbar for the waveform viewport.
    struct BigScrollbarLAF : public JaibaLookAndFeel
    {
        int getDefaultScrollbarWidth() override { return 22; }
    };
    BigScrollbarLAF bigScrollbarLAF;

    WaveformViewport waveformViewport;
    std::unique_ptr<juce::Component> waveformContainer;
    std::unique_ptr<WaveformComponent> waveformComponent;
    
    // Fixed info labels for waveform display (don't scroll with viewport)
    juce::Label topInfoLabel;      // For compression/stretching percentage
    juce::Label bottomInfoLabel;   // For pitch information
    
    // MIDI Note controls
    juce::Label midiNoteLabel;
    int currentMidiNote = 60;  // Default to Middle C
    
    // MIDI Channel controls
    juce::TextButton channelDownButton{"-"};
    juce::Label midiChannelLabel;
    juce::TextButton channelUpButton{"+"};
    int currentMidiChannel = 1;  // Default to channel 1
    
    juce::Label sampleNameLabel;
    juce::Label durationLabel;
    
    // Pitch adjustment controls
    juce::TextButton pitchDownButton{"Down"};  // Lower pitch = negative cents = longer duration
    DraggablePitchLabel pitchLabel;
    juce::TextButton pitchUpButton{"Up"};      // Higher pitch = positive cents = shorter duration
    int pitchOffset = 0;  // Pitch offset in CENTS (±4800; 100 cents = 1 semitone)
    int centerPitchOffset = 0;  // pitchOffset value at the current centre (tune/pitch-pick)

    // Pitch step size (cycles: 100, 50, 25, 33 cents)
    int currentPitchStepCents = 100;
    juce::TextButton pitchStepButton;
    juce::Label      pitchStepLabel;
    juce::Label      stepDescriptionLabel;  // Musical meaning of current step size, shown left of Prev

    // Base tuning frequency — default A4 = 440.0 Hz; range 400–480 Hz
    double baseTuningHz     = 440.0;

    // Loop / Freeze / OneShot / Reverse / Grid / Tune buttons
    juce::TextButton loopButton;
    juce::TextButton freezeButton { "Freeze" };
    juce::TextButton oneShotButton { "1Shot" };
    bool oneShotEnabled   = false;
    juce::TextButton reverseButton { "Rev" };
    bool reverseEnabledState = false;
    juce::TextButton bounceButton { "Bnc" };
    bool bounceEnabledState = false;
    juce::TextButton mnFreezeButton { "MNFreeze" };
    bool mnFreezeEnabled = false;
    juce::TextButton chokeButton { "Choke 0" };
    int  chokeGroupValue = 0;
    OneShotPulseTimer oneShotPulseTimer { *this };
    int  oneShotPulsePhase = 0;
    juce::TextButton gridSnapButton { "Grid" };
    juce::TextButton gridResolutionButton { "1s" };
    juce::TextButton tuneButton { "Tune" };
    bool gridSnapEnabled = false;
    int  gridResolutionIndex = 5;   // default = 1s (index into the 6-step table)
    bool userHasSetGridResolution = false; // true once user manually clicks or a saved value is restored
    static constexpr int numGridResolutions = 6;

    // Auto-tune / pitch detection state
    juce::String detectedNoteName;               // e.g. "D3" — empty until Tune is run
    double       detectedFreqHz   = 0.0;         // detected fundamental frequency in Hz
    int          basePitchOffset  = 0;           // hidden correction from Tune; user sees 0 st = this note
    std::atomic<bool> isTuneRunning { false };
    // Analysis parameters captured on message thread before background thread starts
    juce::File   tuneFile;
    double       tuneStartSec     = 0.0;
    double       tuneEndSec       = 0.0;
    int          tuneRootMidiNote = 60;
    int          tuneOriginalPitchOffset = 0;
    int          tuneOriginalBasePitchOffset = 0;
    bool         tuneApplied = false;
    bool         pitchManual = false;   // user-pitched; kept across Prev/Next browsing
    std::unique_ptr<TuneAnalyzerThread> tuneThread;

    // Transient detection toggle
    juce::TextButton detectionToggleButton { "Tra" };
    bool transientDetectionEnabled = true;

    // Transient snap buttons — Start marker (left of Start knob)
    juce::TextButton prevTransientButton { "< T" };
    juce::TextButton nextTransientButton { "T >" };

    // Transient snap buttons — End marker (right of End knob)
    juce::TextButton prevEndTransientButton { "< T" };
    juce::TextButton nextEndTransientButton { "T >" };

    // Detected transient positions in seconds (populated on each sample load)
    std::vector<double> transientPositionsSeconds;
    double transientThreshold = 4.0;  // RMS multiplier for detection (1.5–10)

    // Sensitivity drag label (replaces the rotary knob).
    SensDragLabel sensDragLabel;
    juce::Label  transientCountLabel;

    juce::Rectangle<int> footerBounds;  // set in resized(), drawn in paint() as darker background

    // Trim feature
    juce::TextButton trimButton { "Trim" };
    juce::TextButton sliceButton { "Slice" };
    juce::TextButton scaleButton { "Scale" };
    juce::TextButton shuffleButton { "Shuffle" };
    juce::TextButton sliceResetButton { "Reset" };
    juce::TextButton keysButton { "Keys" };
    bool             keysEnabled = false;
    PianoKeyboard    keyboard;
    int              keyboardCenterNote = 60;   // note the sample currently sounds at
    int              keyboardCenterCents = 6000; // same, in absolute cents (quarter-tone aware)
    // Keys mode: Play = tap keys to perform, Pitch = tap a key to re-pitch the sample.
    bool             keysPitchMode   = false;   // false = play, true = select pitch
    bool             keysQuarterTone = false;
    juce::TextButton keysPlayButton  { "Play" };
    juce::TextButton keysPitchButton { "Pitch" };
    juce::TextButton keysQuarterButton { "1/4" };
    juce::TextButton keysOctDownButton { "<" };
    juce::TextButton keysOctUpButton   { ">" };
    juce::Label      toastLabel;   // brief status overlay on the footer (2-second auto-hide)

    // Freeze state — never persisted, always starts false
    bool isFreezeActive          = false;
    bool loopWasOnBeforeFreeze   = false;   // true if loop was ON when freeze was pressed
    juce::int64 lastFreezeTapMs  = 0;       // timestamp of last freeze tap for double-tap detection

    // Compact knob LookAndFeel shared by all three SamplerPad knobs
    CompactKnobLookAndFeel compactKnobLaf;

    // Volume knob
    juce::Slider volumeKnob;
    juce::Label  volumeLabel;
    juce::Label  volValueLabel;   // percentage display to the right of the knob (e.g. "75%")

    // Start point knob
    juce::Slider startKnob;
    juce::Label startKnobLabel;
    float startPointNormalized = 0.0f;

    // End point knob
    juce::Slider endKnob;
    juce::Label endKnobLabel;
    float endPointNormalized = 1.0f;
    
    // Pitch factor tracking for visual feedback
    double currentPitchFactor = 1.0;  // 1.0 = no pitch change
    double originalDuration = 0.0;     // Store original duration
    
    // MIDI Learn state
    bool isLearning = false;

    // Track-edit (borrow-pad) state
    bool trackEditing = false;
    bool hexOverlayMode = false;
    juce::Label hexOverlayTitleLabel;
    juce::TextButton hexOverlayCloseButton { "Close" };
    
    // Audio components
    juce::AudioFormatManager& formatManager;
    
    // Audio file info for resampling
    juce::File currentAudioFile;
    juce::int64 originalLengthInSamples = 0;
    double originalSampleRate = 0.0;
    
    // Listener list
    juce::ListenerList<Listener> listeners;
    int fixedViewportWidth = 700;  // Will be updated in resized()
    bool expandedView = false;
    juce::Colour defaultScrollbarThumb { 0xFF00E676 };  // stock thumb colour
    double waveformZoomLevel = 1.0;

    // ===== REC TAB PANEL =====
    // Self-contained UI for the Rec tab. All controls are owned here.
    // The parent SampleCard passes a reference to itself so the panel can fire Listener calls.
    class RecControlPanel : public juce::Component
    {
    public:
        explicit RecControlPanel(SampleCard& o) : owner(o)
        {
            // ----- Input source -----
            // Delta 1010LT: XLR inputs 1-2 (mic/line), RCA line inputs 3-8.
            sourceLabel.setText("Source", juce::dontSendNotification);
            sourceLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            sourceLabel.setFont(juce::Font(11.0f));
            sourceLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(sourceLabel);

            for (int i = 0; i < JaibaInput::kNumSources; ++i)
                sourceCombo.addItem(JaibaInput::kSources[i].label, JaibaInput::kSources[i].id + 1);
            sourceCombo.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xFF001C1C));
            sourceCombo.setColour(juce::ComboBox::textColourId,       juce::Colour(0xFFF5F9F8));
            sourceCombo.setColour(juce::ComboBox::outlineColourId,    juce::Colour(0x6600E676));
            sourceCombo.setColour(juce::ComboBox::arrowColourId,      juce::Colour(0xFF00E676));
            sourceCombo.setSelectedId(currentSourceId + 1, juce::dontSendNotification);
            sourceCombo.setTooltip("Sound-card input: pick a stereo pair or an "
                                   "individual mono channel (mic = XLR 1-2, RCA = line 3-8)");
            sourceCombo.onChange = [this]
            {
                const int id = getInputSource();
                if (id == currentSourceId)
                    return;

                currentSourceId = id;
                setStatus("Source: " + sourceCombo.getText());
                owner.listeners.call([id](Listener& l) { l.inputSourceChanged(id); });
            };
            addAndMakeVisible(sourceCombo);

            // ----- Input dB meter + gain (row 3) -----
            meterLabel.setText("Input", juce::dontSendNotification);
            meterLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            meterLabel.setFont(juce::Font(11.0f));
            meterLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(meterLabel);

            addAndMakeVisible(inputMeter);

            gainLabel.setText("Gain", juce::dontSendNotification);
            gainLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            gainLabel.setFont(juce::Font(11.0f));
            gainLabel.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(gainLabel);

            gainSlider.setSliderStyle(juce::Slider::LinearHorizontal);
            gainSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            gainSlider.setRange(-24.0, 24.0, 0.5);
            gainSlider.setValue(0.0, juce::dontSendNotification);
            gainSlider.setColour(juce::Slider::backgroundColourId, juce::Colour(0xFF021A1A));
            gainSlider.setColour(juce::Slider::trackColourId,      juce::Colour(0xFF00E676));
            gainSlider.setColour(juce::Slider::thumbColourId,      juce::Colour(0xFF00E676));
            gainSlider.setTooltip("Input gain (digital trim, -24 to +24 dB) applied "
                                  "before the meter and recording");
            gainSlider.onValueChange = [this]
            {
                const float db = (float) gainSlider.getValue();
                updateGainValueLabel(db);
                owner.listeners.call([db](Listener& l) { l.inputGainChanged(db); });
            };
            addAndMakeVisible(gainSlider);

            gainValueLabel.setText("0.0 dB", juce::dontSendNotification);
            gainValueLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            gainValueLabel.setFont(juce::Font(11.0f, juce::Font::bold));
            gainValueLabel.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(gainValueLabel);

            // ----- Monitor output (row 4) -----
            monitorButton.setButtonText("Monitor");
            monitorButton.setClickingTogglesState(true);
            monitorButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
            monitorButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
            monitorButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
            monitorButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
            monitorButton.setTooltip("Monitor the selected input on the chosen output. "
                                     "OFF by default to prevent feedback.");
            monitorButton.onClick = [this]
            {
                const bool on = monitorButton.getToggleState();
                setStatus(on ? "Monitor ON" : "Monitor OFF");
                owner.listeners.call([on](Listener& l) { l.monitorChanged(on); });
            };
            addAndMakeVisible(monitorButton);

            for (int i = 0; i < JaibaMonitor::kNumRoutes; ++i)
                monitorOutCombo.addItem(JaibaMonitor::kRoutes[i].label,
                                        JaibaMonitor::kRoutes[i].id + 1);
            monitorOutCombo.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xFF001C1C));
            monitorOutCombo.setColour(juce::ComboBox::textColourId,       juce::Colour(0xFFF5F9F8));
            monitorOutCombo.setColour(juce::ComboBox::outlineColourId,    juce::Colour(0x6600E676));
            monitorOutCombo.setColour(juce::ComboBox::arrowColourId,      juce::Colour(0xFF00E676));
            monitorOutCombo.setSelectedId(JaibaMonitor::kDefaultRouteId + 1,
                                          juce::dontSendNotification);
            monitorOutCombo.setTooltip("Monitor output destination. "
                                       "Out 1-2 (main) adds to the pad mix; "
                                       "other outputs leave pads on 1-2.");
            monitorOutCombo.onChange = [this]
            {
                const int id = getMonitorRoute();
                owner.listeners.call([id](Listener& l) { l.monitorRouteChanged(id); });
            };
            addAndMakeVisible(monitorOutCombo);

            monitorVolumeLabel.setText("Vol", juce::dontSendNotification);
            monitorVolumeLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            monitorVolumeLabel.setFont(juce::Font(11.0f));
            monitorVolumeLabel.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(monitorVolumeLabel);

            monitorVolumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
            monitorVolumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            monitorVolumeSlider.setRange(0.0, 1.0, 0.01);
            monitorVolumeSlider.setValue(1.0, juce::dontSendNotification);
            monitorVolumeSlider.setColour(juce::Slider::backgroundColourId, juce::Colour(0xFF021A1A));
            monitorVolumeSlider.setColour(juce::Slider::trackColourId,      juce::Colour(0xFF00E676));
            monitorVolumeSlider.setColour(juce::Slider::thumbColourId,      juce::Colour(0xFFF5F9F8));
            monitorVolumeSlider.setTooltip("Monitor output volume (does not affect recording or pads)");
            monitorVolumeSlider.onValueChange = [this]
            {
                const float v = (float) monitorVolumeSlider.getValue();
                updateMonitorVolumeLabel(v);
                owner.listeners.call([v](Listener& l) { l.monitorVolumeChanged(v); });
            };
            addAndMakeVisible(monitorVolumeSlider);

            monitorVolumeValue.setText("100%", juce::dontSendNotification);
            monitorVolumeValue.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            monitorVolumeValue.setFont(juce::Font(11.0f, juce::Font::bold));
            monitorVolumeValue.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(monitorVolumeValue);

            // ----- Tap Tempo -----
            tapButton.setButtonText("Tap");
            tapButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            tapButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            tapButton.onClick = [this] { handleTap(); };
            addAndMakeVisible(tapButton);

            tapBpmLabel.setText("--- BPM", juce::dontSendNotification);
            tapBpmLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            tapBpmLabel.setFont(juce::Font(11.0f, juce::Font::bold));
            tapBpmLabel.setJustificationType(juce::Justification::centred);
            addAndMakeVisible(tapBpmLabel);

            tapLockButton.setButtonText("Lock");
            tapLockButton.setClickingTogglesState(true);
            tapLockButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
            tapLockButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
            tapLockButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
            tapLockButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
            tapLockButton.setEnabled(false);  // enabled once we have a BPM reading
            addAndMakeVisible(tapLockButton);

            tapClearButton.setButtonText("Clr");
            tapClearButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            tapClearButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            tapClearButton.setEnabled(false);
            tapClearButton.onClick = [this]
            {
                tap.clear();
                tapLockButton.setToggleState(false, juce::dontSendNotification);
                tapLockButton.setEnabled(false);
                tapClearButton.setEnabled(false);
                tapBpmLabel.setText("--- BPM", juce::dontSendNotification);
                tapBpmLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
                tapButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF001C1C));
                tapButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            };
            addAndMakeVisible(tapClearButton);

            // ----- Destination pad (recording follows the selected pad) -----
            // The +/- buttons are shown only in G-pad transfer mode, where they
            // pick the kit pad to copy into the selected G pad.
            targetPadLabel.setText("Pad: -", juce::dontSendNotification);
            targetPadLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFF5F9F8));
            targetPadLabel.setFont(juce::Font(11.0f));
            targetPadLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(targetPadLabel);

            styleCompact(targetPadMinusButton, "-");
            targetPadMinusButton.onClick = [this] { adjustTargetPad(-1); };
            targetPadMinusButton.setVisible(false);
            addAndMakeVisible(targetPadMinusButton);

            styleCompact(targetPadPlusButton, "+");
            targetPadPlusButton.onClick = [this] { adjustTargetPad(+1); };
            targetPadPlusButton.setVisible(false);
            addAndMakeVisible(targetPadPlusButton);

            // ----- Metronome -----
            metronomeButton.setButtonText("Metro");
            metronomeButton.setClickingTogglesState(true);
            metronomeButton.setColour(juce::TextButton::buttonColourId,   juce::Colour(0xFF001C1C));
            metronomeButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF00E676));
            metronomeButton.setColour(juce::TextButton::textColourOffId,  juce::Colour(0xFFF5F9F8));
            metronomeButton.setColour(juce::TextButton::textColourOnId,   juce::Colour(0xFF021A1A));
            // Fire metronome listener immediately on every toggle, not just at record time.
            metronomeButton.onClick = [this]
            {
                const bool on  = metronomeButton.getToggleState();
                owner.listeners.call([on, b = currentBpm](Listener& l) { l.metronomeStandaloneChanged(on, b); });
            };
            addAndMakeVisible(metronomeButton);

            // ----- Metronome volume -----
            metronomeVolumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
            metronomeVolumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            metronomeVolumeSlider.setRange(0.0, 1.0, 0.01);
            metronomeVolumeSlider.setValue(0.5, juce::dontSendNotification);
            metronomeVolumeSlider.setColour(juce::Slider::backgroundColourId, juce::Colour(0xFF021A1A));
            metronomeVolumeSlider.setColour(juce::Slider::trackColourId,      juce::Colour(0xFF00E676));
            metronomeVolumeSlider.setColour(juce::Slider::thumbColourId,      juce::Colour(0xFFF5F9F8));
            metronomeVolumeSlider.setTooltip("Metronome volume");
            metronomeVolumeSlider.onValueChange = [this]
            {
                const float vol = (float)metronomeVolumeSlider.getValue();
                owner.listeners.call([vol](Listener& l) { l.metronomeVolumeChanged(vol); });
            };
            addAndMakeVisible(metronomeVolumeSlider);

            // ----- Drop Pad -----
            dropPadButton.setButtonText("Drop Pad");
            dropPadButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            dropPadButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            dropPadButton.onClick = [this]
            {
                if (isGlobalPadMode)
                {
                    if (owner.onDropGlobalPad) owner.onDropGlobalPad(globalPadTarget);
                }
                else
                {
                    const int t = currentTargetPad;
                    owner.listeners.call([t](Listener& l) { l.dropTargetPad(t); });
                }
            };
            addAndMakeVisible(dropPadButton);

            // ----- Transfer (G pad mode only — hidden in normal mode) -----
            transferButton.setButtonText("Load Kit Pad");
            transferButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            transferButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            transferButton.onClick = [this]
            {
                if (owner.onTransferKitPadToGlobal)
                    owner.onTransferKitPadToGlobal(currentTargetPad, globalPadTarget);
            };
            transferButton.setVisible(false);
            addAndMakeVisible(transferButton);

            // ----- Record -----
            recordButton.setButtonText("Record");
            recordButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFFD9534F));
            recordButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            recordButton.setTooltip("Record the selected sound-card input into the target pad");
            recordButton.onClick = [this]
            {
                if (isRecordingActive)
                    return;

                const int source = getInputSource();
                recordButton.setEnabled(false);
                stopButton.setEnabled(true);
                sourceCombo.setEnabled(false);
                targetPadMinusButton.setEnabled(false);
                targetPadPlusButton.setEnabled(false);
                dropPadButton.setEnabled(false);
                setStatus("Recording " + sourceCombo.getText()
                          + " -> Pad " + juce::String(currentTargetPad + 1));
                owner.listeners.call([source](Listener& l) {
                    l.beginRecording(source);
                });
            };
            addAndMakeVisible(recordButton);

            // ----- Stop -----
            stopButton.setButtonText("Stop");
            stopButton.setEnabled(false);
            stopButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            stopButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            stopButton.setTooltip("Stop input recording and load the take into the selected pad");
            stopButton.onClick = [this]
            {
                stopButton.setEnabled(false);
                setStatus("Saving...");
                owner.listeners.call([](Listener& l) { l.endRecording(); });
            };
            addAndMakeVisible(stopButton);

            // ----- Status -----
            statusLabel.setText("Ready", juce::dontSendNotification);
            statusLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF00E676));
            statusLabel.setFont(juce::Font(11.0f, juce::Font::italic));
            statusLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(statusLabel);
        }

        // Sync the destination label to the currently selected bank pad.
        void setBankPadIndex(int padIndex)
        {
            if (padIndex < 0 || padIndex > 15)
                return;

            currentTargetPad = padIndex;
            if (!isGlobalPadMode)
                targetPadLabel.setText("Pad: " + juce::String(currentTargetPad + 1),
                                       juce::dontSendNotification);
        }

        // Called by SampleCard::setRecordingActive — syncs UI state from outside.
        void setRecordingActive(bool recording, int targetPadIndex)
        {
            isRecordingActive = recording;
            recordButton.setEnabled(!recording && !isGlobalPadMode);
            stopButton.setEnabled(recording && !isGlobalPadMode);
            sourceCombo.setEnabled(!recording && !isGlobalPadMode);
            targetPadMinusButton.setEnabled(!recording);
            targetPadPlusButton.setEnabled(!recording);
            dropPadButton.setEnabled(!recording);

            if (recording)
                setStatus("Recording " + sourceCombo.getText()
                          + " -> Pad " + juce::String(targetPadIndex + 1));
            else if (!isGlobalPadMode)
                setStatus("Ready");
        }

        // Public so SampleCard::setRecStatus() can forward here.
        void setStatus(const juce::String& msg)
        {
            statusLabel.setText(msg, juce::dontSendNotification);
        }

        // Rec tab input source (index into JaibaInput::kSources).
        int getInputSource() const
        {
            return JaibaInput::clampId(sourceCombo.getSelectedId() - 1);
        }
        void setInputSource(int sourceId)
        {
            const int id = JaibaInput::clampId(sourceId);
            currentSourceId = id;
            if (sourceCombo.getSelectedId() != id + 1)
                sourceCombo.setSelectedId(id + 1, juce::dontSendNotification);
        }

        // Monitor output enable (always OFF at launch), route and volume.
        void setMonitorOn(bool on)
        {
            monitorButton.setToggleState (on, juce::dontSendNotification);
        }
        bool getMonitorOn() const { return monitorButton.getToggleState(); }

        int getMonitorRoute() const
        {
            return JaibaMonitor::clampId (monitorOutCombo.getSelectedId() - 1);
        }
        void setMonitorRoute(int routeId)
        {
            const int id = JaibaMonitor::clampId (routeId);
            if (monitorOutCombo.getSelectedId() != id + 1)
                monitorOutCombo.setSelectedId (id + 1, juce::dontSendNotification);
        }

        float getMonitorVolume() const { return (float) monitorVolumeSlider.getValue(); }
        void setMonitorVolume(float volume)
        {
            const double v = juce::jlimit (0.0, 1.0, (double) volume);
            monitorVolumeSlider.setValue (v, juce::dontSendNotification);
            updateMonitorVolumeLabel ((float) v);
        }

        // Rec tab input gain (dB, −24…+24).  setInputGain is silent so restoring
        // a saved value never fires inputGainChanged back.
        float getInputGain() const { return (float) gainSlider.getValue(); }
        void setInputGain(float gainDb)
        {
            const double v = juce::jlimit (-24.0, 24.0, (double) gainDb);
            gainSlider.setValue (v, juce::dontSendNotification);
            updateGainValueLabel ((float) v);
        }

        // Audio thread writes linear post-gain peaks into these atomics.
        void setInputMeterSources (const std::atomic<float>* l, const std::atomic<float>* r)
        {
            inputMeter.setSources (l, r);
        }

        bool   isMetronomeOn() const { return metronomeButton.getToggleState(); }
        double getBpm() const { return currentBpm; }

        // Per-pad metronome beep level (0–1).  The programmatic set is silent so
        // restoring a saved value never fires metronomeVolumeChanged back.
        float  getMetronomeVolume() const { return (float)metronomeVolumeSlider.getValue(); }
        void   setMetronomeVolume(float v)
        {
            metronomeVolumeSlider.setValue (juce::jlimit (0.0, 1.0, (double)v),
                                            juce::dontSendNotification);
        }
        // Silent — this tab and the Seq tab are kept in sync by MainComponent.
        void   setMetronomeOn(bool on)
        {
            metronomeButton.setToggleState (on, juce::dontSendNotification);
        }
        // Silent — the Seq tab's tap button and this tab share one tempo.
        void   setBpm(double bpm)
        {
            currentBpm = juce::jlimit (60.0, 360.0, bpm);
            tapBpmLabel.setText (juce::String (currentBpm, 1) + " BPM",
                                 juce::dontSendNotification);
        }

        // Called by MainComponent when a G pad is selected / deselected.
        // In G pad mode: hides the input recorder, shows Transfer; the target
        // selector chooses the kit pad to copy into the selected G pad.
        void setGlobalPadMode(bool enabled, int gPadIdx = -1)
        {
            if (enabled && monitorButton.getToggleState())
            {
                monitorButton.setToggleState(false, juce::dontSendNotification);
                owner.listeners.call([](Listener& l) { l.monitorChanged(false); });
            }

            isGlobalPadMode = enabled;
            globalPadTarget = gPadIdx;

            sourceLabel   .setVisible(!enabled);
            sourceCombo   .setVisible(!enabled);
            recordButton  .setVisible(!enabled);
            stopButton    .setVisible(!enabled);
            targetPadMinusButton.setVisible(enabled);
            targetPadPlusButton .setVisible(enabled);
            meterLabel    .setVisible(!enabled);
            inputMeter    .setVisible(!enabled);
            gainLabel     .setVisible(!enabled);
            gainSlider    .setVisible(!enabled);
            gainValueLabel.setVisible(!enabled);
            monitorButton .setVisible(!enabled);
            monitorOutCombo.setVisible(!enabled);
            monitorVolumeLabel.setVisible(!enabled);
            monitorVolumeSlider.setVisible(!enabled);
            monitorVolumeValue.setVisible(!enabled);
            transferButton.setVisible( enabled);

            sourceCombo.setEnabled(!enabled && !isRecordingActive);
            recordButton.setEnabled(!enabled && !isRecordingActive);
            stopButton.setEnabled(!enabled && isRecordingActive);
            gainSlider.setEnabled(!enabled);
            targetPadMinusButton.setEnabled(!isRecordingActive);
            targetPadPlusButton.setEnabled(!isRecordingActive);
            dropPadButton.setEnabled(!isRecordingActive);

            if (enabled)
            {
                const juce::String gName = "G" + juce::String(gPadIdx + 1);
                // Reset currentTargetPad to a valid kit pad for the selector.
                currentTargetPad = juce::jlimit(0, 15, currentTargetPad);
                targetPadLabel.setText(gName + " <- Pad " + juce::String(currentTargetPad + 1),
                                       juce::dontSendNotification);
                setStatus("Select kit pad to transfer into " + gName);
            }
            else
            {
                targetPadLabel.setText("Pad: " + juce::String(currentTargetPad + 1),
                                       juce::dontSendNotification);
                setStatus("Ready");
            }
        }

        void resized() override
        {
            constexpr int kRowH = 20;
            constexpr int kGap  = 3;
            constexpr int kTransportH = 44; // matches the finger-sized Controls tab buttons
            auto area = getLocalBounds().reduced(2, 1);

            // ---- Row 1: Source | Target pad | Record/Transfer | Stop | Status ----
            // Record/Stop are full finger-sized buttons like the Controls tab.
            auto row1 = area.removeFromTop(kTransportH);
            area.removeFromTop(kGap);

            sourceLabel        .setBounds(row1.removeFromLeft(40));
            row1.removeFromLeft(2);
            sourceCombo        .setBounds(row1.removeFromLeft(170).withSizeKeepingCentre(170, kRowH));
            row1.removeFromLeft(6);
            targetPadLabel      .setBounds(row1.removeFromLeft(72));
            targetPadMinusButton.setBounds(row1.removeFromLeft(24).withSizeKeepingCentre(22, kRowH));
            targetPadPlusButton .setBounds(row1.removeFromLeft(24).withSizeKeepingCentre(22, kRowH));
            row1.removeFromLeft(6);
            // Record and Transfer share the same slot — only one is visible at a time.
            recordButton       .setBounds(row1.removeFromLeft(120).withSizeKeepingCentre(116, kTransportH));
            transferButton     .setBounds(recordButton.getBounds());
            row1.removeFromLeft(4);
            stopButton         .setBounds(row1.removeFromLeft(110).withSizeKeepingCentre(106, kTransportH));
            row1.removeFromLeft(6);
            statusLabel        .setBounds(row1);

            // ---- Row 2: Metronome | Volume | Tap | BPM | Clr | Lock | Drop Pad ----
            auto row2 = area.removeFromTop(kRowH);

            metronomeButton.setBounds(row2.removeFromLeft(54).withSizeKeepingCentre(52, kRowH));
            row2.removeFromLeft(4);
            metronomeVolumeSlider.setBounds(row2.removeFromLeft(64).withSizeKeepingCentre(62, kRowH));
            row2.removeFromLeft(6);
            tapButton.setBounds(row2.removeFromLeft(56).withSizeKeepingCentre(54, kRowH));
            row2.removeFromLeft(4);
            dropPadButton.setBounds(row2.removeFromRight(56).withSizeKeepingCentre(54, kRowH));
            row2.removeFromRight(4);
            tapLockButton.setBounds(row2.removeFromRight(42).withSizeKeepingCentre(40, kRowH));
            tapClearButton.setBounds(row2.removeFromRight(36).withSizeKeepingCentre(34, kRowH));
            row2.removeFromRight(4);
            tapBpmLabel.setBounds(row2);

            // ---- Row 3: Input dB meter | Gain | dB value ----
            area.removeFromTop(kGap);
            auto row3 = area.removeFromTop(kRowH);
            meterLabel.setBounds(row3.removeFromLeft(40));
            row3.removeFromLeft(2);
            gainValueLabel.setBounds(row3.removeFromRight(56));
            gainSlider.setBounds(row3.removeFromRight(100).withSizeKeepingCentre(100, kRowH));
            gainLabel.setBounds(row3.removeFromRight(34));
            row3.removeFromRight(6);
            inputMeter.setBounds(row3);

            // ---- Row 4: Monitor toggle | Monitor output route | volume ----
            area.removeFromTop(kGap);
            auto row4 = area.removeFromTop(kRowH);
            monitorButton.setBounds(row4.removeFromLeft(64).withSizeKeepingCentre(62, kRowH));
            row4.removeFromLeft(4);
            monitorOutCombo.setBounds(row4.removeFromLeft(160).withSizeKeepingCentre(160, kRowH));
            row4.removeFromLeft(8);
            monitorVolumeLabel.setBounds(row4.removeFromLeft(26));
            monitorVolumeSlider.setBounds(row4.removeFromLeft(100).withSizeKeepingCentre(100, kRowH));
            row4.removeFromLeft(4);
            monitorVolumeValue.setBounds(row4.removeFromLeft(44));
        }

    private:
        SampleCard& owner;
        int    currentTargetPad  = 15;
        double currentBpm        = 120.0;
        bool   isGlobalPadMode   = false;
        int    globalPadTarget   = -1;
        int    currentSourceId   = 0;
        bool   isRecordingActive = false;

        juce::Label      sourceLabel;
        juce::ComboBox   sourceCombo;
        juce::Label      meterLabel;
        InputDbMeter     inputMeter;
        juce::Label      gainLabel;
        juce::Slider     gainSlider;
        juce::Label      gainValueLabel;
        juce::TextButton monitorButton;
        juce::ComboBox   monitorOutCombo;
        juce::Label      monitorVolumeLabel;
        juce::Slider     monitorVolumeSlider;
        juce::Label      monitorVolumeValue;
        juce::Label      targetPadLabel;
        juce::TextButton targetPadMinusButton;
        juce::TextButton targetPadPlusButton;
        juce::TextButton metronomeButton;
        juce::Slider     metronomeVolumeSlider;
        juce::TextButton dropPadButton;
        juce::TextButton transferButton;
        juce::TextButton recordButton;
        juce::TextButton stopButton;
        juce::Label      statusLabel;

        void adjustTargetPad(int delta)
        {
            // Only G-pad transfer mode has a selectable kit-pad source.
            if (! isGlobalPadMode)
                return;

            // Kit pads only: 0-15 (displayed as 1-16).
            currentTargetPad = juce::jlimit(0, 15, currentTargetPad + delta);
            if (globalPadTarget >= 0)
            {
                const juce::String gName = "G" + juce::String(globalPadTarget + 1);
                targetPadLabel.setText(gName + " <- Pad " + juce::String(currentTargetPad + 1),
                                       juce::dontSendNotification);
            }
        }

        void updateGainValueLabel(float db)
        {
            if (std::abs (db) < 0.05f)
                db = 0.0f;

            const juce::String sign = db > 0.0f ? "+" : "";
            gainValueLabel.setText (sign + juce::String (db, 1) + " dB",
                                    juce::dontSendNotification);
        }

        void updateMonitorVolumeLabel(float volume)
        {
            monitorVolumeValue.setText (juce::String (juce::roundToInt (volume * 100.0f)) + "%",
                                        juce::dontSendNotification);
        }

        static void styleCompact(juce::TextButton& btn, const juce::String& text)
        {
            btn.setButtonText(text);
            btn.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            btn.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
        }

        // ===== Tap Tempo state =====
        // Logic lives in TapTempoState (Sequencer.h) so the Seq tab taps identically.
        TapTempoState tap;

        // Tap button flashes orange on each tap.
        void flashTapButton()
        {
            tapButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF00E676));
            tapButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFF021A1A));
            juce::Timer::callAfterDelay (120, [sp = juce::Component::SafePointer<RecControlPanel>(this)]
            {
                if (sp != nullptr)
                {
                    sp->tapButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xFF001C1C));
                    sp->tapButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));
                }
            });
        }

        void handleTap()
        {
            if (tapLockButton.getToggleState())
                return;  // BPM is locked — ignore further taps

            tap.addTap (juce::Time::currentTimeMillis());
            flashTapButton();

            const double bpm = tap.getBpm();
            if (bpm > 0.0)
            {
                currentBpm = juce::jlimit (60.0, 360.0, bpm);

                tapBpmLabel.setText (juce::String (currentBpm, 1) + " BPM", juce::dontSendNotification);
                tapBpmLabel.setColour (juce::Label::textColourId, juce::Colour (0xFF00E676));

                tapLockButton.setEnabled (true);
                tapClearButton.setEnabled (true);

                // Notify metronome of new BPM in real time.
                const bool on = metronomeButton.getToggleState();
                owner.listeners.call ([on, bpm = currentBpm](Listener& l)
                    { l.metronomeStandaloneChanged (on, bpm); });
            }
        }

        // Tap tempo UI members (declared after TapState so member init order is safe).
        juce::TextButton tapButton;
        juce::Label      tapBpmLabel;
        juce::TextButton tapLockButton;
        juce::TextButton tapClearButton;
    };

    // Terminal-style tab button: "inverse video" when active (bright phosphor
    // fill + black text), dim phosphor outline when inactive. Colours follow the
    // current theme's phosphor (green for Dark, the accent for terminal skins).
    struct TerminalTabButton : public juce::TextButton
    {
        using juce::TextButton::TextButton;

        bool isActiveTab = false;

        void setActive (bool active) { isActiveTab = active; repaint(); }

        void paintButton (juce::Graphics& g, bool highlighted, bool down) override
        {
            const auto phosphor = Theme::phosphor();
            const auto inactive = Theme::phosphorInactive();
            auto bounds          = getLocalBounds().toFloat().reduced (0.5f);
            const float corner   = 3.0f;

            if (isActiveTab || down)
            {
                g.setColour (phosphor);
                g.fillRoundedRectangle (bounds, corner);
            }
            else
            {
                g.setColour (inactive);
                g.fillRoundedRectangle (bounds, corner);
                g.setColour (phosphor.withAlpha (highlighted ? 0.95f : 0.55f));
                g.drawRoundedRectangle (bounds, corner, 1.0f);
            }

            g.setColour ((isActiveTab || down) ? Theme::richBlack() : Theme::antiFlashWhite());
            g.setFont (juce::Font (juce::FontOptions (14.0f, juce::Font::bold)));
            g.drawText (getButtonText(), getLocalBounds().toFloat().reduced (2.0f, 1.0f),
                        juce::Justification::centred, false);
        }
    };

    // ===== TAB BAR =====
    int activeTab = 0;  // 0=Controls, 1=ADSR, 2=EQ, 3=Rec, 4=Seq, 5=Loop
    int controlsPage = 0;  // 0=Pitch, 1=Play, 2=Markers (< > page the Controls tab)
    static constexpr int kNumControlsPages = 3;
    juce::TextButton tabPrevButton     { "<" };
    juce::TextButton tabNextButton     { ">" };
    TerminalTabButton controlsTabButton { "Controls" };
    TerminalTabButton adsrTabButton     { "ADSR" };
    TerminalTabButton eqTabButton       { "EQ" };
    TerminalTabButton recTabButton      { "Rec" };
    TerminalTabButton seqTabButton      { "Seq" };
    TerminalTabButton looperTabButton   { "Loop" };

    // Waveform zoom buttons (touch): +/- amplitude on the right edge,
    // +/- wave length along the bottom edge.
    WaveZoomButton waveAmpPlusButton  { "+" };
    WaveZoomButton waveAmpMinusButton { "-" };
    WaveZoomButton waveTimePlusButton { "+" };
    WaveZoomButton waveTimeMinusButton{ "-" };
    WaveZoomButton waveAmpResetButton  { "R" };
    WaveZoomButton waveTimeResetButton { "R" };
    juce::Label    zoomInfoLabel;
    juce::Label      eqPlaceholderLabel;
    std::unique_ptr<RecControlPanel> recContent;
    std::unique_ptr<SeqControlPanel> seqContent;
    std::unique_ptr<LooperControlPanel> looperContent;

    // ===== ADSR ENVELOPE CONTROLS =====
    bool   adsrEnabled       = false;
    float  adsrAttackMs      = 0.0f;
    float  adsrDecayMs       = 0.0f;
    float  adsrSustain       = 1.0f;
    float  adsrReleaseMs     = 0.0f;
    bool   isAdsrKnobDragging = false;  // true while any ADSR knob is being dragged
    bool   isVolKnobDragging  = false;  // true while the Vol knob is being dragged

    // Custom rotary knob with linear pixel-delta drag and configurable sensitivity.
    // Overrides JUCE's default rotary drag with predictable ms-per-pixel behaviour.
    // Shift key divides sensitivity by 10 for fine control.
    // Double-click resets to defaultValue.
    class AdsrKnob : public juce::Slider
    {
    public:
        double sensitivityNormal = 1.0;   // units per pixel (ms/px or fraction/px)
        double defaultValue      = 0.0;   // reset value on double-click

        AdsrKnob() : juce::Slider(juce::Slider::RotaryHorizontalVerticalDrag,
                                   juce::Slider::NoTextBox) {}

        void mouseDown(const juce::MouseEvent& e) override
        {
            if (e.mods.isLeftButtonDown())
            {
                dragStartY     = e.getScreenPosition().y;
                dragStartValue = getValue();
                isDraggingNow  = true;
                if (onDragStart) onDragStart();   // notifies SampleCard::isAdsrKnobDragging
            }
        }

        void mouseDrag(const juce::MouseEvent& e) override
        {
            if (isDraggingNow)
            {
                double sens   = e.mods.isShiftDown() ? sensitivityNormal * 0.1 : sensitivityNormal;
                double newVal = juce::jlimit(getMinimum(), getMaximum(),
                                             dragStartValue + (double)(dragStartY - e.getScreenPosition().y) * sens);
                setValue(newVal, juce::sendNotificationSync);
            }
        }

        void mouseUp(const juce::MouseEvent&) override
        {
            if (isDraggingNow)
            {
                isDraggingNow = false;
                if (onDragEnd) onDragEnd();       // notifies SampleCard::isAdsrKnobDragging = false
            }
        }

        void mouseDoubleClick(const juce::MouseEvent&) override
        {
            setValue(defaultValue, juce::sendNotificationSync);
        }

    private:
        int    dragStartY     = 0;
        double dragStartValue = 0.0;
        bool   isDraggingNow  = false;
    };

    juce::TextButton adsrEnableButton { "Env" };
    AdsrKnob         adsrAtkKnob;
    AdsrKnob         adsrDcyKnob;
    AdsrKnob         adsrSusKnob;
    AdsrKnob         adsrRelKnob;
    juce::Label      adsrAtkLabel, adsrDcyLabel, adsrSusLabel, adsrRelLabel;
    juce::Label      adsrAtkValueLabel, adsrDcyValueLabel, adsrSusValueLabel, adsrRelValueLabel;

    // ===== EQ CONTROLS =====
    bool eqEnabled = false;
    EQDisplay::Band eqBands[3] = { {100.0f, 0.0f, 1.0f},
                                   {500.0f, 0.0f, 1.0f},
                                   {8000.0f,0.0f, 1.0f} };
    juce::TextButton          eqEnableButton  { "EQ" };
    juce::TextButton          filterModeButton{ "Bell" };
    juce::TextButton          eqResetButton   { "Reset" };
    int                       eqFilterModes[3] = { 2, 2, 2 };  // per-band mode, saved per-sample
    std::unique_ptr<EQDisplay> eqDisplay;

    // ===== PAD GAIN KNOB (EQ tab) =====
    float        currentEqGain = 1.0f;
    juce::Slider eqGainKnob;
    juce::Label  eqGainLabel;

    // ===== PER-PAD PAN (EQ tab) =====
    juce::Slider panSlider;
    juce::Label  panLabel;

    // ===== PER-PAD FX (delay + reverb) =====
    bool  fxDelayEnabled  = false;
    float fxDelayTimeSec  = 0.25f;
    float fxDelayFeedback = 0.30f;
    float fxDelayMix      = 0.30f;
    bool  fxReverbEnabled = false;
    float fxReverbSize    = 0.50f;
    float fxReverbDamping = 0.50f;
    float fxReverbMix     = 0.30f;

    juce::TextButton fxDelayButton  { "Delay" };
    juce::TextButton fxReverbButton { "Reverb" };
    juce::Slider fxDelayTimeSlider;
    juce::Slider fxDelayMixSlider;
    juce::Slider fxReverbSizeSlider;
    juce::Slider fxReverbMixSlider;
    juce::Label  fxDelayTimeLabel;
    juce::Label  fxDelayMixLabel;
    juce::Label  fxReverbSizeLabel;
    juce::Label  fxReverbMixLabel;

    // ===== NORMALIZE CONTROLS =====
    bool  normEnabled       = false;
    float normTargetDb      = -6.0f;
    float normAppliedGainDb = 0.0f;  // set by MainComponent after peak computation

    juce::TextButton normTargetMinus12Button { "-12" };
    juce::TextButton normTargetMinus6Button  { "-6"  };
    juce::TextButton normTargetZeroButton    { "0"   };
    juce::TextButton normButton              { "Norm" };
    juce::Label      normGainLabel;

    //==============================================================================
    // Transient detection enable/disable

    void updateTransientControlsState()
    {
        const bool on = transientDetectionEnabled;
        const auto grayBg   = juce::Colour(0x6600E676);
        const auto grayText = juce::Colour(0x6600E676);

        // Start snap buttons: orange-red when enabled; gray when disabled
        for (auto* btn : { &prevTransientButton, &nextTransientButton })
        {
            btn->setEnabled(on);
            btn->setColour(juce::TextButton::buttonColourId,
                           on ? juce::Colour(0xFF00E676) : grayBg);
            btn->setColour(juce::TextButton::textColourOffId,
                           on ? juce::Colour(0xFFF5F9F8) : grayText);
        }

        // End snap buttons: cyan-blue when enabled; gray when disabled
        for (auto* btn : { &prevEndTransientButton, &nextEndTransientButton })
        {
            btn->setEnabled(on);
            btn->setColour(juce::TextButton::buttonColourId,
                           on ? juce::Colour(0xFF00E676) : grayBg);
            btn->setColour(juce::TextButton::textColourOffId,
                           on ? juce::Colour(0xFFF5F9F8) : grayText);
        }

        // Sens knob: dark red fill when enabled; gray when disabled
        sensDragLabel.setEnabled(on);
        sensDragLabel.setColour(juce::Label::textColourId,
                                on ? juce::Colour(0xFFF5F9F8) : juce::Colour(0x6600E676));

        // Count label: white when enabled; gray when disabled
        transientCountLabel.setColour(juce::Label::textColourId,
                                      on ? juce::Colour(0xFFF5F9F8) : juce::Colour(0x6600E676));

        repaint();
    }

    //==============================================================================
    // Playhead — 60fps timer reads voice atomic, forwards normalized position to WaveformComponent

    class PlayheadTimer : public juce::Timer
    {
    public:
        PlayheadTimer(SampleCard& o) : owner(o) {}
        void timerCallback() override { owner.updatePlayhead(); }
    private:
        SampleCard& owner;
    };
    PlayheadTimer playheadTimer { *this };

    //==============================================================================
    // Hold-to-repeat timer for the Up/Down pitch buttons.
    // mouseDown fires one step immediately; after 400ms hold, repeats every 100ms;
    // after 1000ms hold, accelerates to every 50ms. mouseUp stops cleanly.
    class PitchRepeatTimer : public juce::Timer, public juce::MouseListener
    {
    public:
        PitchRepeatTimer() = default;

        std::function<void()> onUp;
        std::function<void()> onDown;

        void attachToButtons(juce::Button& upBtn, juce::Button& downBtn)
        {
            upButton   = &upBtn;
            downButton = &downBtn;
            upBtn.addMouseListener(this, false);
            downBtn.addMouseListener(this, false);
        }

        // Returns true (and consumes the flag) when mouseDown already handled the press.
        // Called from onClick to prevent double-fire on mouse release.
        bool suppressNextClick()
        {
            if (suppressClick) { suppressClick = false; return true; }
            return false;
        }

        void mouseDown(const juce::MouseEvent& e) override
        {
            if      (e.eventComponent == upButton)   startHold(1);
            else if (e.eventComponent == downButton) startHold(-1);
        }

        void mouseUp(const juce::MouseEvent& e) override
        {
            if (e.eventComponent == upButton || e.eventComponent == downButton)
                stopHold();
        }

    private:
        juce::Button*  upButton    = nullptr;
        juce::Button*  downButton  = nullptr;
        int            direction   = 0;          // +1=up, -1=down, 0=idle
        juce::int64    holdStartMs = 0;
        juce::int64    lastFireMs  = 0;
        bool           suppressClick = false;

        void startHold(int dir)
        {
            direction    = dir;
            holdStartMs  = (juce::int64)juce::Time::getMillisecondCounter();
            lastFireMs   = holdStartMs;
            suppressClick = true;   // onClick fires on mouseUp — skip it

            // Fire the first step immediately on press (feels instant).
            if (direction > 0 && onUp)   onUp();
            else if (direction < 0 && onDown) onDown();

            startTimer(16);   // poll every 16ms (~60fps) — finer than fastest repeat interval
            updateButtonVisual(dir, true);
        }

        void stopHold()
        {
            stopTimer();
            updateButtonVisual(direction, false);
            direction = 0;
        }

        void timerCallback() override
        {
            if (direction == 0) return;

            const juce::int64 now           = (juce::int64)juce::Time::getMillisecondCounter();
            const juce::int64 heldMs        = now - holdStartMs;
            const juce::int64 sinceLastFire = now - lastFireMs;

            if (heldMs < 150) return;   // Initial hold delay — no repeat yet

            // 150–500ms: slow repeat every 70ms (~14 steps/s).
            // >500ms: fast repeat every 30ms (~33 steps/s) for rapid sweeping.
            const juce::int64 repeatMs = (heldMs < 500) ? 70LL : 30LL;

            if (sinceLastFire >= repeatMs)
            {
                lastFireMs = now;
                if (direction > 0 && onUp)   onUp();
                else if (direction < 0 && onDown) onDown();
            }
        }

        void updateButtonVisual(int dir, bool active)
        {
            auto* btn = (dir > 0) ? upButton : (dir < 0 ? downButton : nullptr);
            if (btn == nullptr) return;
            if (active)
            {
                btn->setColour(juce::TextButton::buttonColourId,  juce::Colour(0xA6F5F9F8));
                btn->setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            }
            else
            {
                btn->setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
                btn->setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));
            }
        }
    };
    PitchRepeatTimer pitchRepeatTimer;

    void updatePlayhead()
    {
        if (waveformComponent == nullptr) return;
        float pos = getPlayheadPosition
                    ? (float)getPlayheadPosition()
                    : -1.0f;
        int dir = (getPlayheadDirection && bounceEnabledState)
                  ? getPlayheadDirection()
                  : 1;
        waveformComponent->setPlayheadBounceAndDirection(dir, bounceEnabledState);
        waveformComponent->setPlayheadPosition(pos);
        waveformComponent->updateLiveRecording();
    }

    //==============================================================================
    // Tab bar helpers

    static void applyTabStyle(TerminalTabButton& btn, bool active)
    {
        btn.setActive(active);
    }

    void setActiveTab(int tab)
    {
        activeTab = juce::jlimit(0, 5, tab);
        resized();
        repaint();  // Force full redraw — clears ghost outlines left by hidden tab components
        listeners.call([this](Listener& l) { l.activeTabChanged(activeTab); });
    }

    // Step through the pages of the Controls tab (only that tab is paged).
    void changeControlsPage(int direction)
    {
        if (direction == 0 || activeTab != 0)
            return;

        controlsPage = (controlsPage + direction + kNumControlsPages) % kNumControlsPages;
        resized();
        repaint();
    }

    // Only the controls that belong to the current Controls page stay visible.
    void applyControlsPageVisibility()
    {
        const bool controlsTab = (activeTab == 0);
        auto show = [controlsTab] (std::initializer_list<juce::Component*> comps, bool onPage)
        {
            for (auto* c : comps)
                if (c != nullptr)
                    c->setVisible (controlsTab && onPage);
        };

        show ({ &pitchDownButton, &pitchLabel, &pitchUpButton, &pitchStepButton,
                &tuneButton, &trimButton, &sliceButton, &scaleButton, &shuffleButton, &sliceResetButton, &keysButton,
                &gridSnapButton, &gridResolutionButton },
              controlsPage == 0);

        show ({ &freezeButton, &loopButton, &oneShotButton, &reverseButton,
                &bounceButton, &mnFreezeButton },
              controlsPage == 1);

        show ({ &detectionToggleButton, &prevTransientButton, &nextTransientButton,
                &startKnobLabel, &startKnob, &endKnobLabel, &endKnob,
                &prevEndTransientButton, &nextEndTransientButton,
                &sensDragLabel },
              controlsPage == 2);
    }

public:
    int getActiveTab() const { return activeTab; }

    // Quiet restore from session — no listener fired.
    void setActiveTabQuiet(int tab)
    {
        activeTab = juce::jlimit(0, 5, tab);
        resized();
        repaint();  // Force full redraw — clears ghost outlines left by hidden tab components
    }

    // Show or hide the Rec tab. Hiding it while active switches back to Controls.
    void setRecTabVisible(bool visible)
    {
        recTabButton.setVisible(visible);
        if (!visible && activeTab == 3)
            setActiveTab(0);
    }

    // Activate/deactivate the waveform recording overlay and sync the panel UI.
    // Call with recording=true when recording starts, false when it stops.
    void setRecordingActive(bool recording, int targetPadIndex = -1)
    {
        if (waveformComponent != nullptr)
            waveformComponent->setRecordingOverlay(recording);
        if (recContent != nullptr)
            recContent->setRecordingActive(recording, targetPadIndex);

        if (recording)
        {
            // Hide the "No sample loaded" label — it sits on top of the waveform
            // component and would cover the red recording overlay.
            emptyStateLabel.setVisible(false);
            // Ensure the Rec tab is shown so the recording panel and overlay are visible.
            // Use quiet variant — no need to persist this automatic switch.
            if (activeTab != 3)
                setActiveTabQuiet(3);
        }
        else if (isEmptyPad)
        {
            // Restore the empty-state label when recording stops on a still-empty pad.
            emptyStateLabel.setVisible(true);
        }
    }

    // Update the Rec tab status label from outside (e.g. after save/load/clear).
    void setRecStatus(const juce::String& msg)
    {
        if (recContent != nullptr)
            recContent->setStatus(msg);
    }

    LooperControlPanel* getLooperControlPanel()
    {
        return looperContent.get();
    }

    void setLooperMaxView (bool maxView)
    {
        if (looperContent != nullptr)
            looperContent->setMaxView (maxView);
    }

    // Looper tab status pushed by MainComponent's UI timer.
    void setLooperStatus (bool recording, bool overdubbing, bool playing, bool hasLoop,
                          bool analyzing, double recSeconds, double loopSeconds,
                          double bpm, double progress, const juce::String& inputName)
    {
        if (looperContent != nullptr)
            looperContent->setStatus (recording, overdubbing, playing, hasLoop, analyzing,
                                      recSeconds, loopSeconds, bpm, progress, inputName);
    }

    void setLooperVolume (float volume)
    {
        if (looperContent != nullptr)
            looperContent->setVolume (volume);
    }

    void setLooperSourceMode (int mode)
    {
        if (looperContent != nullptr)
            looperContent->setSourceMode (mode);
    }

    void setLooperInputMeterSources (const std::atomic<float>* l,
                                     const std::atomic<float>* r)
    {
        if (looperContent != nullptr)
            looperContent->setInputMeterSources (l, r);
    }

    void setLooperUndoAvailable (bool available)
    {
        if (looperContent != nullptr)
            looperContent->setUndoAvailable (available);
    }

    void setLooperLibrary (const juce::String& bankLabel,
                           const std::vector<LooperListItem>& items,
                           int activeRow, bool storeEnabled)
    {
        if (looperContent != nullptr)
            looperContent->setLibrary (bankLabel, items, activeRow, storeEnabled);
    }

    // Sync the Rec tab's destination label to the currently selected bank pad.
    void setRecCurrentPad(int padIndex)
    {
        if (recContent != nullptr)
            recContent->setBankPadIndex (padIndex);
    }

    // Rec tab input source (index into JaibaInput::kSources), restored from config.
    void setRecInputSource(int sourceId)
    {
        if (recContent != nullptr)
            recContent->setInputSource(sourceId);
    }

    // Rec tab input gain in dB, restored from config (silent — no listener call).
    void setRecInputGain(float gainDb)
    {
        if (recContent != nullptr)
            recContent->setInputGain(gainDb);
    }

    // Rec tab monitor controls (route/volume restored from config; monitor
    // enable is always OFF at launch for safety).
    void setRecMonitorOn(bool on)
    {
        if (recContent != nullptr)
            recContent->setMonitorOn(on);
        if (looperContent != nullptr)
            looperContent->setMonitorOn(on);
    }
    void setRecMonitorRoute(int routeId)
    {
        if (recContent != nullptr)
            recContent->setMonitorRoute(routeId);
        if (looperContent != nullptr)
            looperContent->setMonitorRoute(routeId);
    }
    void setRecMonitorVolume(float volume)
    {
        if (recContent != nullptr)
            recContent->setMonitorVolume(volume);
        if (looperContent != nullptr)
            looperContent->setMonitorVolume(volume);
    }

    // Wire the live post-gain input peak atomics into the Rec-tab dB meter.
    void setInputMeterSources (const std::atomic<float>* l, const std::atomic<float>* r)
    {
        if (recContent != nullptr)
            recContent->setInputMeterSources (l, r);
    }

    // Per-pad metronome volume shown in the Rec tab (0–1).  setXxx is silent, so
    // restoring a saved value does not fire metronomeVolumeChanged.
    float getMetronomeVolume() const
    {
        return recContent != nullptr ? recContent->getMetronomeVolume() : 0.5f;
    }
    void setMetronomeVolume(float v)
    {
        if (recContent != nullptr) recContent->setMetronomeVolume(v);
        if (seqContent != nullptr) seqContent->setMetronomeVolume(v);
        if (looperContent != nullptr) looperContent->setMetronomeVolume(v);
    }

    // Push the global metronome state into BOTH tabs (Rec and Seq) so the two
    // controls can never disagree.
    void setMetronomeState (bool on, float vol)
    {
        if (recContent != nullptr)
        {
            recContent->setMetronomeOn (on);
            recContent->setMetronomeVolume (vol);
        }
        if (seqContent != nullptr)
            seqContent->setMetronomeState (on, vol);
        if (looperContent != nullptr)
            looperContent->setMetronomeState (on, vol);
    }

    // Supplied by MainComponent: the tempo to use when the Metro button is
    // toggled from the Seq tab (the bank/global BPM).  Without it the panel
    // would have to invent a tempo and could stomp the Rec tab's setting.
    std::function<double()> getMetronomeBpm;
    // Supplied by MainComponent: whether the metronome is currently running, so a
    // Seq-tab tap re-arms it with the new tempo instead of guessing.
    std::function<bool()>   getMetronomeOn;

    // Push the shared tempo into BOTH tabs' displays (tap tempo on either tab).
    void setMetronomeBpm (double bpm)
    {
        if (recContent != nullptr) recContent->setBpm (bpm);
        if (seqContent != nullptr) seqContent->setMetronomeBpm (bpm);
    }

    // True when MainComponent has compacted the pad rows + bank bar, giving the
    // card extra vertical room; tabs then grow into the freed space.
    void setExpandedView (bool shouldBeExpanded)
    {
        if (expandedView == shouldBeExpanded)
            return;
        expandedView = shouldBeExpanded;
        resized();
        repaint();
    }

    // Redraw the waveform scrollbar in the current theme. Terminal skins get
    // a red thumb; the Dark skin keeps the stock LookAndFeel colour.
    void refreshScrollbarColours()
    {
        auto& sb = waveformViewport.getHorizontalScrollBar();
        sb.setColour (juce::ScrollBar::thumbColourId,
                      Theme::isTerminal() ? juce::Colour (0xFF00E676)
                                          : defaultScrollbarThumb);
        sb.repaint();
    }

    // Current horizontal zoom factor (1.0 = 100%).
    double getWaveformZoomLevel() const { return waveformZoomLevel; }

    // Restore saved zoom level and scroll position after a sample load.
    // Must be called after setWaveform() so the container is already sized.
    void restoreZoomAndScroll(double zoomLevel, float normalizedScroll)
    {
        waveformZoomLevel = juce::jlimit(1.0, 100.0, zoomLevel);
        if (waveformComponent != nullptr)
            waveformComponent->setZoomLevel(waveformZoomLevel);
        updateWaveformSize(true);
        const int containerW = waveformContainer != nullptr ? waveformContainer->getWidth() : 0;
        const int viewportW  = waveformViewport.getWidth();
        const int maxScroll  = juce::jmax(0, containerW - viewportW);
        waveformViewport.setViewPosition((int)(normalizedScroll * (float)maxScroll), 0);
        updateZoomInfo();
    }

    // Fired whenever zoom or scroll changes interactively.
    // Hook this in MainComponent to save zoom state to disk.
    std::function<void(double zoomLevel, float normalizedScroll)> onZoomStateChanged;

    // Wired by MainComponent to return the current playback position normalized [0,1]
    // over the full sample, or -1 if no voice is active.  Read 60 times per second.
    std::function<double()> getPlayheadPosition;
    // Wired by MainComponent to return current bounce direction: +1=forward, -1=backward.
    // Returns 1 when not in bounce mode (or no voice active).
    std::function<int()> getPlayheadDirection;

    // Fired when the user confirms Trim — MainComponent performs the actual file write.
    std::function<void()> onTrimRequested;

    // Fired when the user confirms Slice — MainComponent splits the sample across pads.
    std::function<void()> onSliceRequested;
    std::function<void()> onScaleRequested;
    std::function<void()> onShuffleRequested;

    // Fired when the user confirms Slice Reset — MainComponent restores the pads.
    std::function<void()> onSliceResetRequested;

    // Chromatic keyboard events (cents offset from the pad's root note).
    std::function<void (int, float)> onKeysNoteOn;
    std::function<void (int)>        onKeysNoteOff;
    std::function<void (int)>        onKeysPitchSelected;   // cents offset to re-pitch to

    // Fired when the EQ Reset button is clicked — MainComponent writes pre-computed flat
    // coefficients directly to EqCoeffDoubleBuffer (no computation, no synchronous save).
    std::function<void()> onEqReset;

    // G pad workflow callbacks — wired by MainComponent.
    // onTransferKitPadToGlobal(kitPadIdx, globalPadIdx): copy kit pad audio into G pad slot.
    // onDropGlobalPad(globalPadIdx): clear a G pad slot entirely.
    std::function<void(int kitPadIdx, int globalPadIdx)> onTransferKitPadToGlobal;
    std::function<void(int globalPadIdx)>                onDropGlobalPad;

    // Fired when the Seq tab edits the pattern — MainComponent marks the kit dirty.
    std::function<void()> onSequenceEdited;

    // Track-edit banner buttons.
    std::function<void()> onTrackEditApply;
    std::function<void()> onTrackEditCancel;

    // Seq tab wiring.  `pattern` is MainComponent's live SeqPattern for the active
    // bank; `pads` is the 16 live pads, used only as a dim fallback label before a
    // track has captured its own sound.
    void setSequencerData (SeqPattern* pattern, const PadSettings* pads)
    {
        if (seqContent != nullptr)
        {
            seqContent->setPattern (pattern);
            seqContent->setPadSettings (pads);
        }
    }

    // Re-read the pattern after an external change (bank switch / kit load).
    void refreshSequencer()
    {
        if (seqContent != nullptr)
            seqContent->refresh();
    }

    // ---- Session tempo sources on the Seq tab (D4/D9) ----
    std::function<void(int)> onTempoSourceChosen;    // -1 = Kit, >= 0 = source index
    std::function<void()>    onNewSongRequested;
    std::function<void()>    onRenameSongRequested;
    std::function<void()>    onDeleteSongRequested;
    std::function<void(float)> onSwingChanged;       // shuffle amount (0.5 .. 0.75)
    std::function<void(int)>   onCountInChanged;     // count-in bars (0/1/2/4)

    void setSeqTempoInfo (const juce::StringArray& names, int currentGroup, bool locked)
    {
        if (seqContent != nullptr)
            seqContent->setTempoInfo ({ names, currentGroup, locked });
    }

    void setSeqSwing (float swing)
    {
        if (seqContent != nullptr)
            seqContent->setSwing (swing);
    }

    void setSeqCountIn (int bars)
    {
        if (seqContent != nullptr)
            seqContent->setCountIn (bars);
    }

    void setSeqCountInActive (bool active, int totalBeats = 0, double beatMs = 0.0)
    {
        if (seqContent != nullptr)
            seqContent->setCountInActive (active, totalBeats, beatMs);
    }

    // ---- Sequencer transport (playback pool lives in MainComponent) ----
    std::function<void()>   onSeqPlayRequested;
    std::function<void()>   onSeqStopRequested;
    std::function<double()> getSeqPlayheadTicks;   // ticks, for the playhead column
    std::function<double()> getSeqPlayheadSongTicks;   // song ticks, for the block view

    // Session transport/mix options.
    std::function<void(bool)>  onSyncClickToggled;
    std::function<void(float)> onSeqVolumeChanged;
    std::function<void(int,int)> onSeqTimeSigChanged;
    std::function<void(int, SeqTrackAction)> onSeqTrackAction;
    std::function<void(int)>     onSeqAuditionTrack;
    std::function<void(int)>     onSeqAuditionEnd;
    std::function<void()>        onSeqEraseRequested;
    std::function<void()>        onSeqClearRequested;
    std::function<void()>        onSeqFromPadsRequested;
    std::function<void()>        onSeqUndoRequested;

    void setSeqTransport (bool playing)
    {
        if (seqContent != nullptr) seqContent->setTransportState (playing);
    }

    void setSeqOptions (bool syncClick, float seqVolume)
    {
        if (seqContent != nullptr) seqContent->setSeqOptions (syncClick, seqVolume);
    }

    void setSeqTimeSig (int numerator, int denominator)
    {
        if (seqContent != nullptr) seqContent->setTimeSig (numerator, denominator);
    }

    /** Light repaint for live capture: hits appear without rebuilding the panel. */
    void repaintSeqGrid()
    {
        if (seqContent != nullptr) seqContent->repaintGrid();
    }

    // Switch Rec tab to G-pad transfer mode (or back to normal recording mode).
    // Forwarded to RecControlPanel so MainComponent doesn't need to access the inner class.
    void setRecGlobalPadMode(bool enabled, int gPadIdx = -1)
    {
        if (recContent != nullptr)
            recContent->setGlobalPadMode(enabled, gPadIdx);
    }

    // Called by MainComponent to show/hide the "Trimming..." state.
    void setTrimInProgress(bool inProgress)
    {
        trimButton.setButtonText(inProgress ? "Trimming..." : "Trim");
        trimButton.setEnabled(!inProgress);
    }

    // Show a brief status message overlaid on the footer for 2 seconds, then auto-hide.
    // isError=true uses a dark-red background; false uses a dark-green background.
    void showTrimToast(const juce::String& msg, bool isError = false)
    {
        toastLabel.setText(msg, juce::dontSendNotification);
        toastLabel.setColour(juce::Label::backgroundColourId,
                             isError ? juce::Colour(0xFF021A1A) : juce::Colour(0xFF001C1C));
        toastLabel.setVisible(true);
        juce::Component::SafePointer<SampleCard> safe(this);
        juce::Timer::callAfterDelay(2000, [safe]() mutable {
            if (auto* self = safe.getComponent())
                self->toastLabel.setVisible(false);
        });
    }

private:
    // Lower-left footer sample label: file name plus the name of the folder
    // the sample belongs to (immediate parent only — never the full path).
    static juce::String makeSampleDisplayName (const juce::File& file)
    {
        const auto fileName = file.getFileName();
        if (fileName.isEmpty())
            return {};
        const auto folderName = file.getParentDirectory().getFileName();
        return folderName.isEmpty() ? fileName
                                    : fileName + "  \u00B7  " + folderName;
    }

    static juce::Path makeHexOverlayPath (juce::Rectangle<float> b)
    {
        const float cut = juce::jmin (16.0f, juce::jmin (b.getWidth(), b.getHeight()) * 0.08f);
        juce::Path p;
        p.startNewSubPath (b.getX() + cut, b.getY());
        p.lineTo (b.getRight() - cut, b.getY());
        p.lineTo (b.getRight(), b.getY() + cut);
        p.lineTo (b.getRight(), b.getBottom() - cut);
        p.lineTo (b.getRight() - cut, b.getBottom());
        p.lineTo (b.getX() + cut, b.getBottom());
        p.lineTo (b.getX(), b.getBottom() - cut);
        p.lineTo (b.getX(), b.getY() + cut);
        p.closeSubPath();
        return p;
    }

    // Normalized scroll position [0, 1] — 0 = fully left, 1 = fully right.
    float getScrollPositionNormalized() const
    {
        if (waveformContainer == nullptr) return 0.0f;
        const int containerW = waveformContainer->getWidth();
        const int viewportW  = waveformViewport.getWidth();
        const int maxScroll  = juce::jmax(0, containerW - viewportW);
        if (maxScroll <= 0) return 0.0f;
        return (float)waveformViewport.getViewPositionX() / (float)maxScroll;
    }

    void updateTabVisibility()
    {
        // Controls tab (row 1 + row 2 contents)
        const bool showCtrl = (activeTab == 0);
        for (auto* c : std::initializer_list<juce::Component*>{
            &pitchDownButton, &pitchLabel, &pitchUpButton,
            &pitchStepButton, &pitchStepLabel,
            &tuneButton, &freezeButton, &loopButton, &oneShotButton, &reverseButton, &bounceButton, &mnFreezeButton,
            &gridSnapButton, &gridResolutionButton,
            &detectionToggleButton,
            &prevTransientButton, &nextTransientButton,
            &startKnob, &startKnobLabel,
            &endKnob,   &endKnobLabel,
            &prevEndTransientButton, &nextEndTransientButton,
            &sensDragLabel, &transientCountLabel,
            &trimButton, &sliceButton, &scaleButton, &shuffleButton, &sliceResetButton, &keysButton})
            c->setVisible(showCtrl);

        // Choke group sits in the tab bar but is only meaningful on the Controls tab.
        chokeButton.setVisible(showCtrl);

        // ADSR tab content (knobs only — Env toggle lives in the tab bar)
        const bool showAdsr = (activeTab == 1);
        for (auto* c : std::initializer_list<juce::Component*>{
            &adsrAtkKnob, &adsrAtkLabel, &adsrAtkValueLabel,
            &adsrDcyKnob, &adsrDcyLabel, &adsrDcyValueLabel,
            &adsrSusKnob, &adsrSusLabel, &adsrSusValueLabel,
            &adsrRelKnob, &adsrRelLabel, &adsrRelValueLabel})
            c->setVisible(showAdsr);
        // Env toggle: tab-bar button, visible only when ADSR tab is active
        adsrEnableButton.setVisible(showAdsr);

        // EQ tab
        eqPlaceholderLabel.setVisible(false);  // replaced by eqDisplay
        const bool showEq = (activeTab == 2);
        eqEnableButton.setVisible(showEq);    // only visible on the EQ tab
        filterModeButton.setVisible(showEq);  // same rule as EQ enable button
        eqResetButton.setVisible(showEq);     // same rule
        eqGainKnob.setVisible(showEq);
        eqGainLabel.setVisible(showEq);
        panSlider.setVisible(showEq);
        panLabel.setVisible(showEq);
        fxDelayButton.setVisible(showEq);
        fxReverbButton.setVisible(showEq);
        fxDelayTimeSlider.setVisible(showEq);
        fxDelayMixSlider.setVisible(showEq);
        fxReverbSizeSlider.setVisible(showEq);
        fxReverbMixSlider.setVisible(showEq);
        fxDelayTimeLabel.setVisible(showEq);
        fxDelayMixLabel.setVisible(showEq);
        fxReverbSizeLabel.setVisible(showEq);
        fxReverbMixLabel.setVisible(showEq);
        normTargetMinus12Button.setVisible(showEq);
        normTargetMinus6Button.setVisible(showEq);
        normTargetZeroButton.setVisible(showEq);
        normButton.setVisible(showEq);
        normGainLabel.setVisible(showEq);
        if (eqDisplay != nullptr)
        {
            eqDisplay->setVisible(showEq);
            if (showEq)  eqDisplay->startAnimation();
            else         eqDisplay->stopAnimation();
        }

        // Rec tab content
        if (recContent != nullptr)
            recContent->setVisible(activeTab == 3);

        // Seq tab content
        if (seqContent != nullptr)
            seqContent->setVisible(activeTab == 4);

        // Looper tab content
        if (looperContent != nullptr)
            looperContent->setVisible(activeTab == 5);
    }

    // Footer readout: horizontal (time) and vertical (amplitude) zoom.
    void updateZoomInfo()
    {
        const int z = (int) std::round (waveformZoomLevel * 100.0);
        const int a = (int) std::round ((waveformComponent != nullptr
                                            ? waveformComponent->getWaveAmpZoom()
                                            : 1.0f) * 100.0f);

        zoomInfoLabel.setText ("Zoom " + juce::String (z) + "%  \u00B7  Amp "
                                   + juce::String (a) + "%",
                               juce::dontSendNotification);
    }

    void layoutAdsrTabContent(juce::Rectangle<int>& area)
    {
        // Env toggle button lives in the tab bar row.
        // Names and values sit to the sides of the knobs instead of below them,
        // so the knobs can use the full height of the tab content area.
        // The row fills the whole content area, so the knobs sit flush on the
        // footer line instead of leaving an empty strip underneath.
        const int knobRowH = juce::jmax (48, area.getHeight());
        auto rowB = area.removeFromTop (knobRowH);

        juce::Slider* knobs[] = { &adsrAtkKnob, &adsrDcyKnob, &adsrSusKnob, &adsrRelKnob };
        juce::Label*  vals[]  = { &adsrAtkValueLabel, &adsrDcyValueLabel, &adsrSusValueLabel, &adsrRelValueLabel };
        juce::Label*  lbls[]  = { &adsrAtkLabel, &adsrDcyLabel, &adsrSusLabel, &adsrRelLabel };

        const int colW = juce::jmin (240, juce::jmax (120, rowB.getWidth() / 4));

        for (int i = 0; i < 4; ++i)
        {
            auto col = rowB.removeFromLeft (colW).reduced (4, 2);

            // Name on the left, value on the right, knob in the middle.
            const int sideW = 44;   // narrow side columns leave the knob the full height
            lbls[i]->setBounds (col.removeFromLeft (sideW));
            vals[i]->setBounds (col.removeFromRight (sideW));

            knobs[i]->setBounds (col.reduced (2));
        }

    }

    void layoutEqTabContent(juce::Rectangle<int>& area)
    {
        // Narrow left column: the "Gain" label sits above the knob instead of
        // beside it, so the EQ graph gets the width the label used to take.
        constexpr int labelH = 14;
        const int colW = juce::jlimit (72, 108, area.getHeight() * 3 / 5);
        auto gainCol = area.removeFromLeft (colW);
        area.removeFromLeft (6);   // gap before EQDisplay

        eqGainLabel.setBounds (gainCol.removeFromTop (labelH).reduced (2, 0));
        eqGainKnob.setBounds  (gainCol.removeFromTop (gainCol.getHeight() * 3 / 5).reduced (2));

        // Pan below the gain knob in the same column.
        panLabel.setBounds   (gainCol.removeFromTop (labelH).reduced (2, 0));
        panSlider.setBounds  (gainCol.reduced (0, 2));

        // Bottom strip: delay + reverb.
        constexpr int kFxH = 42;
        auto fxStrip = area.removeFromBottom (kFxH);
        area.removeFromBottom (4);   // gap

        // EQDisplay fills the remaining area.
        if (eqDisplay != nullptr)
            eqDisplay->setBounds(area.reduced(2, 0));
        else
            area.removeFromTop(area.getHeight());

        layoutFxStrip (fxStrip);
    }

    void layoutFxStrip (juce::Rectangle<int> area)
    {
        constexpr int labelH = 13;
        const int half = area.getWidth() / 2;

        auto doGroup = [&](juce::TextButton& toggle,
                           juce::Slider& s1, juce::Label& l1,
                           juce::Slider& s2, juce::Label& l2)
        {
            auto col = area.removeFromLeft (half).reduced (4, 2);
            toggle.setBounds (col.removeFromLeft (62).reduced (2, 6));
            col.removeFromLeft (4);
            auto c1 = col.removeFromLeft (col.getWidth() / 2);
            auto c2 = col;
            l1.setBounds (c1.removeFromTop (labelH));
            s1.setBounds (c1.reduced (0, 2));
            l2.setBounds (c2.removeFromTop (labelH));
            s2.setBounds (c2.reduced (0, 2));
        };

        doGroup (fxDelayButton,  fxDelayTimeSlider,  fxDelayTimeLabel,  fxDelayMixSlider,  fxDelayMixLabel);
        doGroup (fxReverbButton, fxReverbSizeSlider, fxReverbSizeLabel, fxReverbMixSlider, fxReverbMixLabel);
    }

    //==============================================================================
    // ADSR helpers

public:
    // Quietly restore ADSR state (called from per-sample state load — no listener fired).
    // notifyListeners=false for silent restores (setWaveform reset, load lambda).
    // Must be false in setWaveform() to avoid clobbering the PropertiesFile in-memory store
    // BEFORE getSampleState() reads it — the root cause of ADSR not surviving restart.
    void setAdsrParams(bool enabled, float atkMs, float dcyMs, float sus, float relMs,
                       bool notifyListeners = true)
    {
        adsrEnabled   = enabled;
        adsrAttackMs  = atkMs;
        adsrDecayMs   = dcyMs;
        adsrSustain   = sus;
        adsrReleaseMs = relMs;
        adsrEnableButton.setToggleState(enabled, juce::dontSendNotification);
        adsrAtkKnob.setValue(atkMs,  juce::dontSendNotification);
        adsrDcyKnob.setValue(dcyMs,  juce::dontSendNotification);
        adsrSusKnob.setValue(sus,    juce::dontSendNotification);
        adsrRelKnob.setValue(relMs,  juce::dontSendNotification);
        updateAdsrControlsState();
        updateAdsrValueDisplays(notifyListeners);
        if (waveformComponent != nullptr)
            waveformComponent->setAdsrOverlay(enabled, atkMs, dcyMs, sus, relMs);
    }

    void updateAdsrValueDisplays(bool notifyListeners = true)
    {
        adsrAtkValueLabel.setText(juce::String((int)std::round(adsrAttackMs))  + "ms",  juce::dontSendNotification);
        adsrDcyValueLabel.setText(juce::String((int)std::round(adsrDecayMs))   + "ms",  juce::dontSendNotification);
        adsrSusValueLabel.setText(juce::String((int)std::round(adsrSustain * 100.0f)) + "%", juce::dontSendNotification);
        adsrRelValueLabel.setText(juce::String((int)std::round(adsrReleaseMs)) + "ms",  juce::dontSendNotification);
        // Always update the waveform ADSR overlay — setAdsrOverlay uses dirty-region
        // repaint (start-to-end marker region only) so this is fast even during drag.
        if (waveformComponent != nullptr)
            waveformComponent->setAdsrOverlay(adsrEnabled, adsrAttackMs, adsrDecayMs, adsrSustain, adsrReleaseMs);
        if (notifyListeners)
        {
            // Notify so MainComponent propagates values to audio engine and saves to disk.
            // Only fires for real user changes — NOT for silent resets or load restores
            // (where firing would overwrite PropertiesFile with wrong values).
            listeners.call([this](Listener& l)
            {
                l.adsrParamsChanged(adsrEnabled, adsrAttackMs, adsrDecayMs, adsrSustain, adsrReleaseMs);
            });
        }
    }

    void updateAdsrControlsState()
    {
        const bool on = adsrEnabled;
        const juce::Colour activeFill(0xFF001C1C);
        const juce::Colour activeText(0xFFF5F9F8);
        const juce::Colour dimText   (0xA6F5F9F8);

        for (auto* k : {&adsrAtkKnob, &adsrDcyKnob, &adsrSusKnob, &adsrRelKnob})
        {
            k->setEnabled(on);
            k->setColour(juce::Slider::rotarySliderFillColourId, activeFill);
            k->setColour(juce::Slider::rotarySliderOutlineColourId,
                         on ? juce::Colour(0xFF00E676) : juce::Colour(0x4000E676));
            k->setColour(juce::Slider::thumbColourId,
                         on ? juce::Colour(0xFFF5F9F8) : juce::Colour(0xA6F5F9F8));
        }
        for (auto* l : {&adsrAtkLabel,      &adsrDcyLabel,      &adsrSusLabel,      &adsrRelLabel,
                        &adsrAtkValueLabel, &adsrDcyValueLabel, &adsrSusValueLabel, &adsrRelValueLabel})
            l->setColour(juce::Label::textColourId, on ? activeText : dimText);
    }

    // Getters for MainComponent to read current ADSR state
    bool  isAdsrEnabled()    const { return adsrEnabled; }
    float getAdsrAttackMs()  const { return adsrAttackMs; }
    float getAdsrDecayMs()   const { return adsrDecayMs; }
    float getAdsrSustain()   const { return adsrSustain; }
    float getAdsrReleaseMs() const { return adsrReleaseMs; }
    int   getActiveTabIndex() const { return activeTab; }

    // ===== NORMALIZE public API =====
    bool  isNormEnabled()        const { return normEnabled; }
    float getNormTargetDb()      const { return normTargetDb; }
    float getNormAppliedGainDb() const { return normAppliedGainDb; }

    // Called by MainComponent after computing the peak-based gain. Updates display label.
    void setNormGainDisplay(float gainDb)
    {
        normAppliedGainDb = gainDb;
        updateNormGainLabel();
    }

    // Silently restore norm state — notifyListeners=false for load restores.
    void setNormParams(bool enabled, float targetDb, bool notifyListeners = true)
    {
        normEnabled  = enabled;
        normTargetDb = targetDb;
        normButton.setToggleState(enabled, juce::dontSendNotification);
        updateNormTargetButtonColors();
        if (!enabled) { normAppliedGainDb = 0.0f; updateNormGainLabel(); }
        if (notifyListeners)
            listeners.call([this](Listener& l) { l.normChanged(normEnabled, normTargetDb); });
    }

    // ===== EQ public API =====
    float getEqGain() const { return currentEqGain; }

    void setEqGain(float gain, bool notify = true)
    {
        currentEqGain = juce::jlimit(0.0f, 2.0f, gain);
        eqGainKnob.setValue((double)currentEqGain, juce::dontSendNotification);
        if (waveformComponent != nullptr) waveformComponent->setDisplayGain(currentEqGain);
        if (notify)
            listeners.call([this](Listener& l) { l.padGainChanged(currentEqGain); });
    }

    float getPan() const { return (float)panSlider.getValue(); }

    void setPan(float p, bool notify = false)
    {
        panSlider.setValue((double)juce::jlimit(-1.0f, 1.0f, p), juce::dontSendNotification);
        if (notify)
            listeners.call([this](Listener& l) { l.panChanged((float)panSlider.getValue()); });
    }

    bool  isEqEnabled()           const { return eqEnabled; }
    // Returns true while the user is actively dragging a control point in the EQ display.
    // Used by MainComponent::eqParamsChanged() to skip resetEqState() and defer disk saves.
    bool  isEqDisplayDragging()   const { return eqDisplay != nullptr && eqDisplay->isEqDragging(); }
    // Returns true while any ADSR knob is being dragged (mouse button held).
    // Used by MainComponent::adsrParamsChanged() to defer disk saves during drag.
    bool  isAdsrDragging()        const { return isAdsrKnobDragging; }
    // Returns true while the Vol knob is being dragged (reserved for future use).
    bool  isVolDragging()         const { return isVolKnobDragging; }
    float getEqBandFreq(int i)    const { return (i>=0&&i<3) ? eqBands[i].freq   : 500.0f; }
    float getEqBandGain(int i)    const { return (i>=0&&i<3) ? eqBands[i].gainDb : 0.0f;   }
    float getEqBandQ(int i)       const { return (i>=0&&i<3) ? eqBands[i].q      : 1.0f;   }
    int   getEqFilterMode(int i)  const { return (i>=0&&i<3) ? eqFilterModes[i]  : 2;      }

    // FX getters (read by MainComponent::fxParamsChanged).
    bool  isFxDelayEnabled()  const { return fxDelayEnabled;  }
    float getFxDelayTimeSec()  const { return fxDelayTimeSec;  }
    float getFxDelayFeedback() const { return fxDelayFeedback; }
    float getFxDelayMix()      const { return fxDelayMix;      }
    bool  isFxReverbEnabled()  const { return fxReverbEnabled; }
    float getFxReverbSize()    const { return fxReverbSize;    }
    float getFxReverbDamping() const { return fxReverbDamping; }
    float getFxReverbMix()     const { return fxReverbMix;     }

    // Silently restore filter modes (no listener fired) — called from per-sample state load.
    void setEqFilterModes(int m1, int m2, int m3, bool notifyListeners = true)
    {
        eqFilterModes[0] = juce::jlimit(0, 5, m1);
        eqFilterModes[1] = juce::jlimit(0, 5, m2);
        eqFilterModes[2] = juce::jlimit(0, 5, m3);
        if (eqDisplay != nullptr)
        {
            eqDisplay->setFilterMode(0, eqFilterModes[0]);
            eqDisplay->setFilterMode(1, eqFilterModes[1]);
            eqDisplay->setFilterMode(2, eqFilterModes[2]);
            // Update button text for the currently active band (if any)
            const int ab = eqDisplay->getActiveBand();
            if (ab >= 0 && ab < 3)
                filterModeButton.setButtonText(EQDisplay::filterModeName(eqFilterModes[ab]));
        }
        if (notifyListeners)
        {
            listeners.call([this](Listener& l) {
                l.eqFilterModesChanged(eqFilterModes[0], eqFilterModes[1], eqFilterModes[2]);
            });
        }
    }

    // Set EQ sample rate so the frequency-response curve is accurate.
    void setEqSampleRate(double sr)
    {
        if (eqDisplay != nullptr) eqDisplay->setSampleRate(sr);
    }

    // Wire the spectrum data callback from MainComponent → EQDisplay.
    // OPT 4: Callback returns bool (true = new data available).
    void setEqSpectrumCallback(std::function<bool(float*, int)> cb)
    {
        if (eqDisplay != nullptr) eqDisplay->getSpectrumCallback = cb;
    }

    // Quietly restore EQ state (no listener fired) — used by per-sample load.
    void setEqParams(bool enabled,
                     float f1, float g1, float q1,
                     float f2, float g2, float q2,
                     float f3, float g3, float q3,
                     bool notifyListeners = true)
    {
        eqEnabled  = enabled;
        eqBands[0] = { f1, g1, q1 };
        eqBands[1] = { f2, g2, q2 };
        eqBands[2] = { f3, g3, q3 };
        eqEnableButton.setToggleState(enabled, juce::dontSendNotification);
        if (eqDisplay != nullptr)
        {
            eqDisplay->setEqEnabled(enabled);
            eqDisplay->setBands(eqBands);
        }
        if (notifyListeners) fireEqParamsChanged();
    }

    void setFxParams(bool dlyEn, float dlyTime, float dlyFb, float dlyMix,
                     bool revEn, float revSize, float revDamp, float revMix)
    {
        fxDelayEnabled  = dlyEn;
        fxDelayTimeSec  = dlyTime;
        fxDelayFeedback = dlyFb;
        fxDelayMix      = dlyMix;
        fxReverbEnabled = revEn;
        fxReverbSize    = revSize;
        fxReverbDamping = revDamp;
        fxReverbMix     = revMix;

        fxDelayButton.setToggleState (fxDelayEnabled, juce::dontSendNotification);
        fxReverbButton.setToggleState (fxReverbEnabled, juce::dontSendNotification);
        fxDelayTimeSlider.setValue (fxDelayTimeSec, juce::dontSendNotification);
        fxDelayMixSlider.setValue  (fxDelayMix,      juce::dontSendNotification);
        fxReverbSizeSlider.setValue (fxReverbSize,    juce::dontSendNotification);
        fxReverbMixSlider.setValue  (fxReverbMix,     juce::dontSendNotification);
    }

    bool isKeysEnabled() const { return keysEnabled; }

    void setKeysEnabled (bool enabled, bool notify = false)
    {
        keysEnabled = enabled;
        keysButton.setToggleState (enabled, juce::dontSendNotification);
        keyboard.setVisible (enabled);
        keysPlayButton.setVisible (enabled);
        keysPitchButton.setVisible (enabled);
        keysQuarterButton.setVisible (enabled);
        keysOctDownButton.setVisible (enabled);
        keysOctUpButton.setVisible (enabled);
        if (enabled) keyboard.toFront (false);
        resized();   // place the keyboard overlay immediately
        if (notify)
            listeners.call ([this, enabled](Listener& l) { l.keysEnabledChanged (enabled); });
    }

    // Set the note the keyboard is centred on: it is highlighted, and the visible
    // octave window is moved so the note is in view (fixed-position piano layout).
    void setKeyboardCenterNote (int note)
    {
        keyboardCenterNote = note;
        keyboardCenterCents = note * 100;
        keyboard.setHighlightNote (note);
        keyboard.setSelectedCents (-1);   // a fresh tune/load clears the pitch selection
        const int lo = keyboard.getLowNote();
        if (note < lo || note >= lo + PianoKeyboard::kNumKeys)
            keyboard.setLowNote (juce::jlimit (0, 127 - PianoKeyboard::kNumKeys + 1, note - 12));
    }

    int getKeyboardCenterNote() const { return keyboardCenterNote; }

    void nudgeKeyboardOctave (int dir) { keyboard.nudgeOctave (dir); }

private:
    //==============================================================================
    // One-shot pulse animation (called by OneShotPulseTimer when tail is playing)
    void oneShotPulseTick()
    {
        // Alternate between full amber and dimmer amber every tick (~350ms)
        oneShotPulsePhase = (oneShotPulsePhase + 1) % 2;
        juce::Colour c = (oneShotPulsePhase == 0)
                         ? juce::Colour(0xFF00E676)   // full amber
                         : juce::Colour(0xFF001C1C);  // dim amber
        oneShotButton.setColour(juce::TextButton::buttonOnColourId, c);
        oneShotButton.repaint();
    }

    //==============================================================================
    // Normalize helpers

    // Update mutually-exclusive target button highlight.
    void updateNormTargetButtonColors()
    {
        const auto activeColor = juce::Colour(0xFF00E676); // bright yellow
        const auto activeTxt   = juce::Colour(0xFF021A1A);
        const auto inactiveC   = juce::Colour(0xFF001C1C);
        const auto inactiveTxt = juce::Colour(0xFFF5F9F8);

        struct { juce::TextButton* btn; float db; } items[] = {
            { &normTargetMinus12Button, -12.0f },
            { &normTargetMinus6Button,  -6.0f  },
            { &normTargetZeroButton,     0.0f  },
        };
        for (auto& item : items)
        {
            const bool active = (normTargetDb == item.db);
            item.btn->setColour(juce::TextButton::buttonColourId,  active ? activeColor : inactiveC);
            item.btn->setColour(juce::TextButton::textColourOffId, active ? activeTxt   : inactiveTxt);
        }
    }

    // Set a new normalization target and re-trigger computation if Norm is ON.
    void setNormTarget(float targetDb)
    {
        normTargetDb = targetDb;
        updateNormTargetButtonColors();
        if (normEnabled)
            listeners.call([this](Listener& l) { l.normChanged(normEnabled, normTargetDb); });
    }

    // Refresh the gain display label text.
    void updateNormGainLabel()
    {
        if (!normEnabled || normAppliedGainDb == 0.0f)
        {
            normGainLabel.setText("", juce::dontSendNotification);
        }
        else
        {
            juce::String text;
            if (normAppliedGainDb >= 0.0f)
                text = "+" + juce::String(normAppliedGainDb, 1) + "dB";
            else
                text = juce::String(normAppliedGainDb, 1) + "dB";
            normGainLabel.setText(text, juce::dontSendNotification);
        }
    }

    //==============================================================================
    // EQ helpers

    void fireEqParamsChanged()
    {
        listeners.call([this](Listener& l) {
            l.eqParamsChanged(eqEnabled,
                              eqBands[0].freq, eqBands[0].gainDb, eqBands[0].q,
                              eqBands[1].freq, eqBands[1].gainDb, eqBands[1].q,
                              eqBands[2].freq, eqBands[2].gainDb, eqBands[2].q);
        });
    }

    //==============================================================================
    // Grid snap helpers

    // Pixel width actually covered by waveform data (mirrors WaveformComponent::getActualWaveformWidth).
    float computeActualWaveformWidth() const
    {
        if (waveformComponent == nullptr) return 0.0f;
        int rw = waveformComponent->getWidth();
        if (pitchOffset > 0)
        {
            double cf = juce::jmin(std::pow(2.0, (double)pitchOffset / 1200.0), 16.0);
            return (float)(rw / cf);
        }
        return (float)rw;
    }

    // Resolution label string for a given index (0-5).
    static juce::String gridResolutionLabel(int index)
    {
        static const char* labels[] = { "1ms", "10ms", "50ms", "100ms", "500ms", "1s" };
        return (index >= 0 && index < numGridResolutions) ? labels[index] : "?";
    }

    // Refresh the pitch step button text and step description label.
    void updatePitchStepButton()
    {
        juce::String text;
        juce::String description;
        switch (currentPitchStepCents)
        {
            case 100: text = "100c"; description = "Western semitone";           break;
            case 50:  text = "50c";  description = "Arabic / Turkish quarter tone"; break;
            case 25:  text = "25c";  description = "Microtonal eighth tone";     break;
            case 33:  text = "33c";  description = "Experimental third tone";    break;
            default:  text = juce::String(currentPitchStepCents) + "c";
                      description = juce::String(currentPitchStepCents) + "c step"; break;
        }
        pitchStepButton.setButtonText(text);
        stepDescriptionLabel.setText(description, juce::dontSendNotification);
    }

    // Refresh the resolution button text and colors to match current state.
    void updateGridResolutionButton()
    {
        gridResolutionButton.setButtonText(gridResolutionLabel(gridResolutionIndex));
        updateGridResolutionButtonState();
    }

    // Enable/disable + color the resolution button based on gridSnapEnabled.
    void updateGridResolutionButtonState()
    {
        gridResolutionButton.setEnabled(gridSnapEnabled);
        gridResolutionButton.setColour(juce::TextButton::buttonColourId,
            gridSnapEnabled ? juce::Colour(0xFF00E676) : juce::Colour(0xFF001C1C));
        gridResolutionButton.setColour(juce::TextButton::textColourOffId,
            gridSnapEnabled ? juce::Colour(0xFF021A1A) : juce::Colour(0xA6F5F9F8));
    }

    // Choose the best default resolution for a given sample duration and apply it.
    // Called on every sample load; fires the listener so the choice is persisted.
    void autoSelectGridResolution(double durationSeconds)
    {
        // Only auto-select when the user has no saved preference.
        // Once a preference exists (saved to disk and restored via setGridResolutionIndex),
        // the auto-select is skipped so the user's choice is not overridden on each load.
        if (userHasSetGridResolution)
            return;

        int newIndex;
        if      (durationSeconds < 0.5)  newIndex = 1; // 10ms
        else if (durationSeconds < 2.0)  newIndex = 2; // 50ms
        else if (durationSeconds < 5.0)  newIndex = 3; // 100ms
        else if (durationSeconds < 15.0) newIndex = 4; // 500ms
        else                             newIndex = 5; // 1s

        gridResolutionIndex = newIndex;
        updateGridResolutionButton();
        if (waveformComponent != nullptr)
            waveformComponent->setGridResolution(gridSnapEnabled, getGridInterval());
        // Does NOT fire listener — auto-select never saves to disk
    }

    // Snap `seconds` to the nearest grid line if within 10 pixels (requirement 8).
    // Flashes the corresponding marker when a snap occurs (requirement 9).
    // isStart: true = start marker, false = end marker.
    double applyGridSnap(double seconds, bool isStart)
    {
        if (!gridSnapEnabled || originalDuration <= 0.0)
            return seconds;

        double interval = getGridInterval();
        float actualWidth = computeActualWaveformWidth();
        if (actualWidth <= 1.0f)
            return seconds;

        double pixelsPerSecond = actualWidth / originalDuration;
        double thresholdSeconds = 10.0 / pixelsPerSecond;

        // Find nearest grid line
        double nearest = std::round(seconds / interval) * interval;
        nearest = juce::jlimit(0.0, originalDuration, nearest);

        if (std::abs(seconds - nearest) <= thresholdSeconds)
        {
            if (std::abs(seconds - nearest) > 1e-9 && waveformComponent != nullptr)
            {
                if (isStart)
                    waveformComponent->flashStartMarker();
                else
                    waveformComponent->flashEndMarker();
            }
            return nearest;
        }
        return seconds;
    }

    //==============================================================================
    // Freeze helpers

    // FIX 4: instant visual response — mouseDown previews the NEXT toggle state.
    // The button appearance changes on press, not on release (onClick fires on mouseUp).
    void mouseDown(const juce::MouseEvent& e) override
    {
        if (e.eventComponent == &freezeButton)
        {
            // Preview next state: if currently ON flash toward OFF color, and vice-versa.
            // The actual state is committed in onClick → toggleFreeze() which runs on mouseUp.
            const bool nextState = !isFreezeActive;
            applyFreezeButtonStyle(nextState);
        }
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        // If onClick is about to run toggleFreeze() it will call applyFreezeButtonStyle again
        // with the confirmed state — so nothing extra to do here.
        // Guard: restore correct appearance if user dragged away without completing the click.
        if (e.eventComponent == &freezeButton && !e.mouseWasClicked())
            applyFreezeButtonStyle(isFreezeActive);
    }

    // Double-click on vol knob: JUCE resets value via setDoubleClickReturnValue;
    // we add a brief white flash on volValueLabel to confirm the reset.
    // Double-click on MIDI note/channel labels: disable (set to -1 / "off").
    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        if (e.eventComponent == &volumeKnob)
        {
            volValueLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0x88F5F9F8));
            volValueLabel.repaint();
            juce::Timer::callAfterDelay(150, [safeThis = juce::Component::SafePointer<SampleCard>(this)]()
            {
                if (auto* p = safeThis.getComponent())
                {
                    p->volValueLabel.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
                    p->volValueLabel.repaint();
                }
            });
        }
        else if (e.eventComponent == &midiNoteLabel)
        {
            // Double-click → disable MIDI note trigger
            currentMidiNote = -1;
            updateMidiNoteDisplay();
            midiNoteLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0x88F5F9F8));
            midiNoteLabel.repaint();
            juce::Timer::callAfterDelay(150, [safe = juce::Component::SafePointer<SampleCard>(this)]()
            {
                if (auto* p = safe.getComponent())
                {
                    p->midiNoteLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
                    p->midiNoteLabel.repaint();
                }
            });
            listeners.call([](Listener& l) { l.midiNoteChanged(-1); });
        }
        else if (e.eventComponent == &midiChannelLabel)
        {
            // Double-click → disable MIDI channel filter
            currentMidiChannel = -1;
            updateMidiChannelDisplay();
            midiChannelLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0x88F5F9F8));
            midiChannelLabel.repaint();
            juce::Timer::callAfterDelay(150, [safe = juce::Component::SafePointer<SampleCard>(this)]()
            {
                if (auto* p = safe.getComponent())
                {
                    p->midiChannelLabel.setColour(juce::Label::backgroundColourId, juce::Colour(0xFF001C1C));
                    p->midiChannelLabel.repaint();
                }
            });
            listeners.call([](Listener& l) { l.midiChannelChanged(-1); });
        }
    }

    void applyFreezeButtonStyle(bool on)
    {
        if (on)
        {
            freezeButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676)); // ice blue
            freezeButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A)); // dark text
        }
        else
        {
            freezeButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C)); // dark inactive
            freezeButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8)); // off-white text
        }
    }

    //==============================================================================
    // Auto pitch detection (YIN algorithm on background thread)

    // Kick off a background pitch analysis for the current file + marker region.
    // Tune button toggles: tune once, press again to reset the tune (natural sound).
    void startTuneOrReset()
    {
        if (isTuneRunning.load()) return;
        if (tuneApplied)
            resetTune();
        else
            startTuneAnalysis();
    }

    // Double-tap pitch label: return the live pitch to the current centre
    // (tuned note if tuned, selected note if picked in Keys, else natural).
    void resetPitchToCenter()
    {
        setPitchOffsetFromMidi (centerPitchOffset);
        pitchManual = false;
    }

    // Tune toggle reset: clear the tune correction and go back to the natural
    // file sound (no pitch, no base offset, no detected note).
    void resetTune()
    {
        const juce::String oldName = detectedNoteName;

        basePitchOffset  = 0;
        pitchOffset      = 0;
        centerPitchOffset = 0;
        tuneApplied      = false;
        pitchManual      = false;
        detectedNoteName = "";
        detectedFreqHz   = 0.0;
        updatePitchDisplay (0);
        setKeyboardCenterNote (currentMidiNote);

        tuneButton.setButtonText ("Tune");
        tuneButton.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xFF001C1C));
        tuneButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xFFF5F9F8));

        if (oldName.isNotEmpty() && bottomInfoLabel.getText().startsWith (oldName))
            bottomInfoLabel.setText ("", juce::dontSendNotification);

        listeners.call ([this](Listener& l) { l.pitchOffsetChanged (0); });
    }

    void startTuneAnalysis()
    {
        if (isTuneRunning.load()) return;
        if (!currentAudioFile.existsAsFile()) return;

        // Capture analysis params on the message thread
        tuneFile          = currentAudioFile;
        tuneStartSec      = startPointNormalized * originalDuration;
        tuneEndSec        = endPointNormalized   * originalDuration;
        tuneRootMidiNote  = currentMidiNote;

        // Visual: "Analyzing..." state
        isTuneRunning.store(true);
        tuneButton.setEnabled(false);
        tuneButton.setButtonText("...");
        tuneButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
        tuneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));

        // Stop any previous thread
        if (tuneThread != nullptr)
        {
            tuneThread->stopThread(500);
            tuneThread = nullptr;
        }

        tuneThread = std::make_unique<TuneAnalyzerThread>(*this);
        tuneThread->startThread();
    }

    // Runs on the background thread (called by TuneAnalyzerThread::run).
    void runTuneAnalysis()
    {
        std::unique_ptr<juce::AudioFormatReader> reader(
            formatManager.createReaderFor(tuneFile));

        if (reader == nullptr || juce::Thread::currentThreadShouldExit())
        {
            juce::MessageManager::callAsync([this] { onTuneAnalysisComplete(-1.0); });
            return;
        }

        const double sr = reader->sampleRate;
        const juce::int64 totalSamples = reader->lengthInSamples;

        if (sr <= 0.0 || totalSamples <= 0)
        {
            juce::MessageManager::callAsync([this] { onTuneAnalysisComplete(-1.0); });
            return;
        }

        // Derive sample indices for the analysis region
        juce::int64 startSample = (juce::int64)(tuneStartSec * sr);
        juce::int64 endSample   = (tuneEndSec > 0.0 && tuneEndSec < totalSamples / sr)
                                  ? (juce::int64)(tuneEndSec * sr)
                                  : totalSamples;
        startSample = juce::jlimit((juce::int64)0, totalSamples, startSample);
        endSample   = juce::jlimit(startSample + 1, totalSamples, endSample);

        juce::int64 numSamples = endSample - startSample;

        // Limit to 0.5 s for speed; take from start of region
        const juce::int64 maxBuf = (juce::int64)(sr * 0.5);
        numSamples = juce::jmin(numSamples, maxBuf);

        if (numSamples < 512)
        {
            juce::MessageManager::callAsync([this] { onTuneAnalysisComplete(-1.0); });
            return;
        }

        if (juce::Thread::currentThreadShouldExit())
        {
            juce::MessageManager::callAsync([this] { onTuneAnalysisComplete(-1.0); });
            return;
        }

        // Read audio into a multi-channel buffer then mix to mono
        const int numCh = juce::jmin((int)reader->numChannels, 2);
        juce::AudioBuffer<float> buf(numCh, (int)numSamples);
        reader->read(&buf, 0, (int)numSamples, startSample, true, true);

        std::vector<float> mono((size_t)numSamples, 0.0f);
        for (int ch = 0; ch < numCh; ++ch)
        {
            const float* data = buf.getReadPointer(ch);
            for (int i = 0; i < (int)numSamples; ++i)
                mono[(size_t)i] += data[i] / (float)numCh;
        }

        if (juce::Thread::currentThreadShouldExit())
        {
            juce::MessageManager::callAsync([this] { onTuneAnalysisComplete(-1.0); });
            return;
        }

        const double freq = yinDetectPitch(mono.data(), (int)numSamples, sr);

        juce::MessageManager::callAsync([this, freq] { onTuneAnalysisComplete(freq); });
    }

    // Called back on the message thread with the detection result.
    void onTuneAnalysisComplete(double freqHz)
    {
        isTuneRunning.store(false);
        tuneButton.setEnabled(true);

        if (freqHz <= 0.0)
        {
            // No reliable pitch found
            detectedNoteName = "";
            detectedFreqHz   = 0.0;

            tuneButton.setButtonText("Tune");
            tuneButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF001C1C));
            tuneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFF5F9F8));

            bottomInfoLabel.setText("No pitch detected", juce::dontSendNotification);

            listeners.call([this](Listener& l) { l.detectedNoteChanged("", 0.0); });
            return;
        }

        // Map frequency to 440-referenced MIDI note.  The global A4 base is applied
        // at playback via baseTuningRatio (baseHz/440), so the correction here must
        // NOT also reference baseHz or the tuning shift would be applied twice.
        const double exactNote = 69.0 + 12.0 * std::log2(freqHz / 440.0);

        // "Calculate from the current pitch": fold the current pitch offset into the
        // detection, so Tune snaps what you now HEAR (not the raw sample) to the
        // nearest note.  This lets you pre-pitch a stubborn sample to a better
        // central point before snapping.
        const double currentOffsetCents = (double) pitchOffset + (double) basePitchOffset * 100.0;
        const double effectiveNote = exactNote + currentOffsetCents / 100.0;
        int nearestMidi = (int)std::round(effectiveNote);
        nearestMidi = juce::jlimit(0, 127, nearestMidi);

        // Build note name string
        static const char* noteNames[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const int octave  = nearestMidi / 12 - 1;
        const int noteIdx = nearestMidi % 12;
        detectedNoteName = juce::String(noteNames[noteIdx]) + juce::String(octave);
        detectedFreqHz   = freqHz;

        // Snap the sample onto the nearest note WITHOUT touching the pad's MIDI
        // note: encode the whole shift (raw pitch -> nearest note) into the hidden
        // base offset + a small visible cents detune.
        const double shiftSemis = (double) nearestMidi - exactNote;
        const int    baseSemis  = (int) std::round (shiftSemis);
        basePitchOffset = juce::jlimit(-48, 48, baseSemis);
        pitchOffset     = (int) std::round ((shiftSemis - (double) baseSemis) * 100.0);
        updatePitchDisplay(pitchOffset);
        tuneApplied = true;
        pitchManual = false;
        centerPitchOffset = pitchOffset;   // the centred pitch offset for this tune
        setKeyboardCenterNote (nearestMidi);   // highlight the tuned note on the piano
        listeners.call([this](Listener& l) { l.pitchOffsetChanged(pitchOffset); }); // MainComponent adds base

        // Now update bottomInfoLabel with detection result (overrides what updatePitchDisplay left)
        const int freqInt = (int)std::round(freqHz);
        bottomInfoLabel.setText(
            detectedNoteName + " - " + juce::String(freqInt) + " Hz",
            juce::dontSendNotification);

        // Button shows detected note in bright green
        tuneButton.setButtonText(detectedNoteName);
        tuneButton.setColour(juce::TextButton::buttonColourId,  juce::Colour(0xFF00E676));
        tuneButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF021A1A));


        // Notify listeners for persistence
        listeners.call([this](Listener& l) { l.detectedNoteChanged(detectedNoteName, detectedFreqHz); });
    }

    // YIN pitch detection algorithm.
    // Returns fundamental frequency in Hz, or -1.0 if not detected reliably.
    // Range: minFreqHz (C1=27Hz) to maxFreqHz (C8=4186Hz).
    static double yinDetectPitch(const float* mono, int numSamples, double sampleRate,
                                 double minFreqHz = 27.0, double maxFreqHz = 4186.0)
    {
        const int minPeriod = juce::jmax(2, (int)(sampleRate / maxFreqHz));
        const int maxPeriod = juce::jmin(numSamples / 2 - 1, (int)(sampleRate / minFreqHz));

        if (maxPeriod <= minPeriod) return -1.0;

        const int bufLen = numSamples - maxPeriod;  // usable window
        if (bufLen <= 0) return -1.0;

        // Step 1+2: Difference function d[tau] and Cumulative Mean Normalized Difference d'[tau]
        std::vector<double> cmnd((size_t)(maxPeriod + 1), 0.0);
        cmnd[0] = 1.0;
        double runningSum = 0.0;

        for (int tau = 1; tau <= maxPeriod; ++tau)
        {
            double sumSq = 0.0;
            for (int t = 0; t < bufLen; ++t)
            {
                const double diff = (double)mono[t] - (double)mono[t + tau];
                sumSq += diff * diff;
            }
            runningSum += sumSq;
            cmnd[(size_t)tau] = (runningSum > 0.0) ? sumSq * tau / runningSum : 0.0;
        }

        // Step 3: Absolute threshold — find first local minimum below 0.10
        const double absThreshold    = 0.10;
        const double fallbackThresh  = 0.30;
        int bestTau = -1;

        for (int tau = minPeriod; tau <= maxPeriod - 1; ++tau)
        {
            if (cmnd[(size_t)tau] < absThreshold && cmnd[(size_t)tau] <= cmnd[(size_t)(tau + 1)])
            {
                bestTau = tau;
                break;
            }
        }

        // If no absolute threshold minimum: use global minimum (with looser threshold)
        if (bestTau < 0)
        {
            double minVal = 1e9;
            for (int tau = minPeriod; tau <= maxPeriod; ++tau)
            {
                if (cmnd[(size_t)tau] < minVal)
                {
                    minVal = cmnd[(size_t)tau];
                    bestTau = tau;
                }
            }
            if (minVal > fallbackThresh)
                return -1.0;   // no reliable pitch
        }

        // Step 4: Parabolic interpolation for sub-sample accuracy
        double refinedTau = (double)bestTau;
        if (bestTau > minPeriod && bestTau < maxPeriod)
        {
            const double s0 = cmnd[(size_t)(bestTau - 1)];
            const double s1 = cmnd[(size_t) bestTau];
            const double s2 = cmnd[(size_t)(bestTau + 1)];
            const double denom = 2.0 * (2.0 * s1 - s0 - s2);
            if (std::abs(denom) > 1e-9)
                refinedTau = bestTau + (s2 - s0) / denom;
        }

        if (refinedTau <= 0.0) return -1.0;
        return sampleRate / refinedTau;
    }

    void toggleFreeze()
    {
        if (!isFreezeActive)
        {
            // Turning freeze ON
            loopWasOnBeforeFreeze = loopButton.getToggleState();
            isFreezeActive = true;
            applyFreezeButtonStyle(true);

            if (!loopWasOnBeforeFreeze)
            {
                // Loop was off — turn it on silently then notify
                setLoopEnabled(true);
                listeners.call([](Listener& l) { l.loopEnabledChanged(true); });
            }
            listeners.call([](Listener& l) { l.freezeChanged(true); });
        }
        else
        {
            // Turning freeze OFF
            isFreezeActive = false;
            applyFreezeButtonStyle(false);

            if (!loopWasOnBeforeFreeze)
            {
                // Loop was off before freeze — restore that state
                setLoopEnabled(false);
                listeners.call([](Listener& l) { l.loopEnabledChanged(false); });
            }
            // else: loop was already on — leave it on

            listeners.call([](Listener& l) { l.freezeChanged(false); });
        }
    }

};
