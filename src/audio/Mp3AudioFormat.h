#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

// Reads MP3 through minimp3. Seeking lands on the exact sample (minimp3 keeps a frame
// index and pre-decodes the frames before the target), and the encoder delay and
// padding recorded in a LAME/Xing header are trimmed, so sample 0 is the first sample
// the encoder was given and the length is the original length. Read-only.

namespace northlight::audio
{

class Mp3AudioFormat final : public juce::AudioFormat
{
public:
    Mp3AudioFormat();

    juce::Array<int> getPossibleSampleRates() override;
    juce::Array<int> getPossibleBitDepths() override;
    bool canDoStereo() override { return true; }
    bool canDoMono() override { return true; }
    bool isCompressed() override { return true; }

    // Returns nullptr (and deletes the stream if asked) unless the stream holds MP3
    // frames.
    juce::AudioFormatReader* createReaderFor(juce::InputStream* sourceStream,
                                             bool deleteStreamIfOpeningFails) override;

    std::unique_ptr<juce::AudioFormatWriter> createWriterFor(std::unique_ptr<juce::OutputStream>&,
                                                             const juce::AudioFormatWriterOptions&) override
    {
        return nullptr;
    }
};

} // namespace northlight::audio
