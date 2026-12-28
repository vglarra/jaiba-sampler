#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

//==============================================================================
// Lightweight BPM estimator for free-form recorded loops.
//
// Builds a 5 ms-hop frame-energy envelope, turns it into an onset-strength
// signal (positive energy changes), and finds the strongest normalised
// autocorrelation lag in the 40-240 BPM range, preferring 70-180 BPM and a
// distinct faster peak when it is nearly as strong as the best one.
// Returns 0.0 when the loop has too little rhythmic content to estimate.
//==============================================================================
namespace LoopTempo
{
    inline double estimateBpm (const float* mono, int numSamples, double sampleRate)
    {
        if (mono == nullptr || numSamples <= 0 || sampleRate <= 0.0)
            return 0.0;

        const double targetFrameRate = 200.0;
        const int hop = std::max (1, (int) std::round (sampleRate / targetFrameRate));
        const int numFrames = numSamples / hop;
        if (numFrames < 40)
            return 0.0;

        const double frameRate = sampleRate / (double) hop;

        // RMS energy per frame.
        std::vector<double> energy ((size_t) numFrames, 0.0);
        double energySum = 0.0;

        for (int f = 0; f < numFrames; ++f)
        {
            const float* frame = mono + (size_t) f * (size_t) hop;
            double sumSq = 0.0;
            for (int i = 0; i < hop; ++i)
                sumSq += (double) frame[i] * (double) frame[i];

            const double rms = std::sqrt (sumSq / (double) hop);
            energy[(size_t) f] = rms;
            energySum += rms;
        }

        if (energySum < 1.0e-7)
            return 0.0;

        // Ignore very quiet loops (noise floor) so random noise cannot fake a
        // tempo and overwrite the active tempo.
        if (energySum / (double) numFrames < 1.5e-3)
            return 0.0;

        // Reject very steady material (e.g. a sustained tone/pad) that has no
        // meaningful onset pattern, otherwise frame-grid ripple can fake a BPM.
        {
            const double meanEnergy = energySum / (double) numFrames;
            double deviationSum = 0.0;
            for (double e : energy)
                deviationSum += std::abs (e - meanEnergy);

            if (deviationSum / energySum < 0.08)
                return 0.0;
        }

        // Onset strength = positive difference of the log-compressed envelope.
        std::vector<double> onset ((size_t) numFrames, 0.0);
        double prev = std::log (1.0 + 1000.0 * energy[0]);
        double onsetSum = 0.0;

        for (int f = 1; f < numFrames; ++f)
        {
            const double e = std::log (1.0 + 1000.0 * energy[(size_t) f]);
            const double diff = e - prev;
            prev = e;
            if (diff > 0.0)
            {
                onset[(size_t) f] = diff;
                onsetSum += diff;
            }
        }

        if (onsetSum < 1.0e-6)
            return 0.0;

        // Remove the mean so autocorrelation measures rhythm, not overall level.
        const double mean = onsetSum / (double) numFrames;
        for (auto& v : onset)
            v -= mean;

        const int minLag = std::max (2, (int) std::floor (frameRate * 60.0 / 240.0));
        const int maxLag = std::min (numFrames / 2,
                                     (int) std::ceil (frameRate * 60.0 / 40.0));
        if (maxLag <= minLag)
            return 0.0;

        auto correlation = [&] (int lag) -> double
        {
            double xy = 0.0, xx = 0.0, yy = 0.0;
            for (int i = lag; i < numFrames; ++i)
            {
                const double x = onset[(size_t) i];
                const double y = onset[(size_t) (i - lag)];
                xy += x * y;
                xx += x * x;
                yy += y * y;
            }

            if (xx < 1.0e-12 || yy < 1.0e-12)
                return 0.0;
            return xy / std::sqrt (xx * yy);
        };

        std::vector<double> scores ((size_t) (maxLag + 1), 0.0);
        double bestScore = -1.0;
        int bestLag = -1;

        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            double score = correlation (lag);
            const double bpm = frameRate * 60.0 / (double) lag;

            // Avoid latching onto sub-harmonics (60 instead of 180 etc.) while
            // still accepting musically common half/double-time ambiguity.
            if (bpm < 70.0 || bpm > 180.0)
                score *= 0.85;
            else
                score *= 1.0 + 0.18 * ((bpm - 70.0) / 110.0);

            scores[(size_t) lag] = score;

            if (score > bestScore)
            {
                bestScore = score;
                bestLag = lag;
            }
        }

        if (bestLag < 0 || bestScore < 0.15)
            return 0.0;

        // If a faster musical lag is a distinct autocorrelation peak with almost
        // the same strength as the best one, prefer it (avoids reporting 60 BPM
        // for a 180 BPM phrase, or 80 for 160).
        for (int lag = minLag + 1; lag < maxLag && lag < bestLag; ++lag)
        {
            const double bpm = frameRate * 60.0 / (double) lag;
            if (bpm < 70.0 || bpm > 180.0)
                continue;

            const bool isPeak = scores[(size_t) lag] >= scores[(size_t) (lag - 1)]
                                && scores[(size_t) lag] >= scores[(size_t) (lag + 1)];
            if (isPeak && scores[(size_t) lag] >= bestScore * 0.92)
            {
                bestLag = lag;
                bestScore = scores[(size_t) lag];
                break;
            }
        }

        // Parabolic refinement around the winning lag.
        double refinedLag = (double) bestLag;
        if (bestLag > minLag && bestLag < maxLag)
        {
            const double s0 = correlation (bestLag - 1);
            const double s1 = bestScore;
            const double s2 = correlation (bestLag + 1);
            const double denom = s0 - 2.0 * s1 + s2;
            if (std::abs (denom) > 1.0e-12)
                refinedLag += std::clamp (0.5 * (s0 - s2) / denom, -0.5, 0.5);
        }

        if (refinedLag <= 0.0)
            return 0.0;

        const double bpm = frameRate * 60.0 / refinedLag;
        if (bpm < 40.0 || bpm > 240.0)
            return 0.0;

        return bpm;
    }

    // Loop phrases are typically a whole number of beats/bars.  The onset
    // autocorrelation can be a percent or so off (e.g. 132.06 BPM for a 3.682 s
    // 8-beat loop), which makes the beat grid not fit the loop: the last beat
    // arrives early and mutates into a flam when the loop wraps.  Snap the BPM
    // to the nearest whole-beat count over the actual loop duration so the
    // click grid and loop downbeat stay aligned on every pass.  Only accept the
    // snap when it is a modest correction (≤ 10%), to avoid stretching
    // deliberately odd-length phrases.
    inline double snapBpmToLoopLength (double bpm, double loopSeconds)
    {
        if (bpm <= 0.0 || loopSeconds <= 0.0)
            return bpm;

        const double rawBeats = loopSeconds * bpm / 60.0;
        if (rawBeats < 0.5)
            return bpm;

        const double beats   = std::max (1.0, std::round (rawBeats));
        const double snapped = beats * 60.0 / loopSeconds;

        if (snapped < 40.0 || snapped > 240.0)
            return bpm;

        if (std::abs (snapped - bpm) > bpm * 0.10)
            return bpm;

        return snapped;
    }
}
