#pragma once

#include <climits>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

//==============================================================================
// Looper WAV persistence helpers.
// Loops are stored as 24-bit stereo WAVs (matching the Rec tab recorder).
//==============================================================================
namespace LooperStorage
{
    inline bool writeWav (const juce::File& file,
                          const juce::AudioBuffer<float>& audio,
                          double sampleRate)
    {
        if (sampleRate <= 0.0 || audio.getNumSamples() <= 0)
            return false;

        if (! file.getParentDirectory().createDirectory())
            if (! file.getParentDirectory().isDirectory())
                return false;

        // JUCE's FileOutputStream appends when the file already exists on POSIX.
        // Loops are overwritten in place (temp updates / overdubs), so truncate
        // explicitly first instead of appending a second WAV.
        if (file.existsAsFile() && ! file.deleteFile())
            return false;

        juce::WavAudioFormat wav;
        auto* outStream = file.createOutputStream().release();
        if (outStream == nullptr)
            return false;

        auto* raw = wav.createWriterFor (outStream, sampleRate,
                                         (unsigned int) juce::jmax (1, audio.getNumChannels()),
                                         24, {}, 0);
        if (raw == nullptr)
        {
            delete outStream;
            return false;
        }

        std::unique_ptr<juce::AudioFormatWriter> writer (raw);
        return writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
    }

    inline bool readWav (const juce::File& file,
                         juce::AudioBuffer<float>& out,
                         double& sampleRate)
    {
        out.setSize (0, 0);
        if (! file.existsAsFile())
            return false;

        juce::WavAudioFormat wav;
        auto* inStream = file.createInputStream().release();
        if (inStream == nullptr)
            return false;

        std::unique_ptr<juce::AudioFormatReader> reader (
            wav.createReaderFor (inStream, true));
        if (reader == nullptr || reader->numChannels <= 0
            || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
            return false;

        const juce::int64 maxLen = (juce::int64) INT_MAX;
        const int len = (int) (reader->lengthInSamples < maxLen
                                   ? reader->lengthInSamples : maxLen);
        sampleRate = reader->sampleRate;

        if (reader->numChannels >= 2)
        {
            out.setSize (2, len);
            reader->read (&out, 0, len, 0, true, true);
        }
        else
        {
            juce::AudioBuffer<float> mono (1, len);
            reader->read (&mono, 0, len, 0, true, false);
            out.setSize (2, len);
            for (int ch = 0; ch < 2; ++ch)
                out.copyFrom (ch, 0, mono, 0, 0, len);
        }

        return true;
    }
}
