#include "audio/JuceStreamReader.h"
#include "audio/MediaFormats.h"
#include "audio/Mp3AudioFormat.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace northlight;

// The files are described in data/README.md: clicks every 22050 samples from 22050,
// the right channel's 300 samples later, 3 s at 44.1 kHz.

namespace
{
constexpr std::int64_t clickSpacing = 22050;
constexpr std::int64_t rightOffset = 300;
constexpr std::int64_t originalLength = 3 * 44100;

juce::File media(const char* name)
{
    return juce::File{juce::String(NORTHLIGHT_TEST_DATA_DIR)}.getChildFile(name);
}

juce::AudioFormatManager& formats()
{
    static juce::AudioFormatManager manager;
    static bool registered = false;
    if (!registered)
    {
        audio::registerMediaFormats(manager);
        registered = true;
    }
    return manager;
}

std::unique_ptr<juce::AudioFormatReader> open(const char* name)
{
    return std::unique_ptr<juce::AudioFormatReader>(formats().createReaderFor(media(name)));
}

juce::AudioBuffer<float> readAll(juce::AudioFormatReader& reader)
{
    juce::AudioBuffer<float> buffer(static_cast<int>(reader.numChannels),
                                    static_cast<int>(reader.lengthInSamples));
    REQUIRE(reader.read(&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

// The loudest sample within `radius` of `around`.
std::int64_t
peakNear(const juce::AudioBuffer<float>& buffer, int channel, std::int64_t around, int radius = 1000)
{
    std::int64_t best = -1;
    float bestValue = 0.0f;
    for (auto i = std::max<std::int64_t>(0, around - radius);
         i < std::min<std::int64_t>(buffer.getNumSamples(), around + radius);
         ++i)
    {
        const auto v = std::abs(buffer.getSample(channel, static_cast<int>(i)));
        if (v > bestValue)
        {
            bestValue = v;
            best = i;
        }
    }
    return best;
}
} // namespace

TEST_CASE("MP3 files open through the media formats as MP3", "[audio][mp3]")
{
    for (const char* name : {"clicks-stereo-cbr.mp3", "clicks-mono-vbr.mp3", "clicks-mono-untagged.mp3"})
    {
        CAPTURE(name);
        const auto reader = open(name);
        REQUIRE(reader != nullptr);
        CHECK(reader->getFormatName() == "MP3");
        CHECK(reader->sampleRate == 44100.0);
        CHECK(reader->usesFloatingPointData);
    }
    CHECK(open("clicks-stereo-cbr.mp3")->numChannels == 2);
    CHECK(open("clicks-mono-vbr.mp3")->numChannels == 1);
}

TEST_CASE("MP3 trims the encoder delay and padding so samples land where they were encoded", "[audio][mp3]")
{
    for (const char* name : {"clicks-stereo-cbr.mp3", "clicks-mono-vbr.mp3"})
    {
        CAPTURE(name);
        const auto reader = open(name);
        REQUIRE(reader != nullptr);
        CHECK(reader->lengthInSamples == originalLength);
        const auto all = readAll(*reader);
        for (std::int64_t click = clickSpacing; click < originalLength; click += clickSpacing)
        {
            CAPTURE(click);
            CHECK(std::abs(peakNear(all, 0, click) - click) <= 1);
            if (all.getNumChannels() > 1)
                CHECK(std::abs(peakNear(all, 1, click + rightOffset) - (click + rightOffset)) <= 1);
        }
    }
}

TEST_CASE("MP3 reads after a seek match the same samples read from the start", "[audio][mp3]")
{
    for (const char* name : {"clicks-stereo-cbr.mp3", "clicks-mono-vbr.mp3", "clicks-mono-untagged.mp3"})
    {
        CAPTURE(name);
        const auto sequential = open(name);
        REQUIRE(sequential != nullptr);
        const auto all = readAll(*sequential);
        const int channels = all.getNumChannels();

        const auto seeker = open(name); // one reader, jumping forwards and back
        REQUIRE(seeker != nullptr);
        for (const std::int64_t start : {std::int64_t{70001},
                                         std::int64_t{21000},
                                         std::int64_t{1153},
                                         std::int64_t{0},
                                         std::int64_t{110250},
                                         std::int64_t{44099}})
        {
            CAPTURE(start);
            constexpr int count = 3000;
            juce::AudioBuffer<float> part(channels, count);
            REQUIRE(seeker->read(&part, 0, count, start, true, true));
            float worst = 0.0f;
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < count; ++i)
                    worst = std::max(
                        worst,
                        std::abs(part.getSample(ch, i) - all.getSample(ch, static_cast<int>(start) + i)));
            CHECK(worst < 1.0e-6f);
        }
    }
}

TEST_CASE("MP3 streamed at another rate in overlapping blocks matches one whole read", "[audio][mp3][stream]")
{
    // The resampling stream reader starts each block a few samples before the last
    // one ended, so every block boundary is a small backwards seek in the MP3.
    audio::JuceStreamReader whole(open("clicks-stereo-cbr.mp3"), 48000.0);
    audio::JuceStreamReader blocks(open("clicks-stereo-cbr.mp3"), 48000.0);
    const auto length = whole.lengthSamples();
    REQUIRE(length == blocks.lengthSamples());

    std::vector<float> wholeL(static_cast<size_t>(length)), wholeR(static_cast<size_t>(length));
    float* wholeDest[] = {wholeL.data(), wholeR.data()};
    REQUIRE(whole.read(0, static_cast<int>(length), wholeDest));

    std::vector<float> blockL(static_cast<size_t>(length)), blockR(static_cast<size_t>(length));
    for (std::int64_t start = 0; start < length; start += 509)
    {
        const auto n = static_cast<int>(std::min<std::int64_t>(509, length - start));
        float* dest[] = {blockL.data() + start, blockR.data() + start};
        REQUIRE(blocks.read(start, n, dest));
    }
    float worst = 0.0f;
    for (size_t i = 0; i < wholeL.size(); ++i)
        worst = std::max({worst, std::abs(wholeL[i] - blockL[i]), std::abs(wholeR[i] - blockR[i])});
    CHECK(worst < 1.0e-6f);
}

TEST_CASE("MP3 reads beyond the end are silent", "[audio][mp3]")
{
    const auto reader = open("clicks-mono-vbr.mp3");
    REQUIRE(reader != nullptr);
    juce::AudioBuffer<float> buffer(1, 1000);
    buffer.clear();
    buffer.setSample(0, 999, 1.0f);
    REQUIRE(reader->read(&buffer, 0, 1000, reader->lengthInSamples - 500, true, true));
    for (int i = 500; i < 1000; ++i)
        CHECK(buffer.getSample(0, i) == 0.0f);
}

TEST_CASE("The MP3 format turns down data that is not MP3", "[audio][mp3]")
{
    audio::Mp3AudioFormat format;

    juce::MemoryBlock wav;
    {
        std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::MemoryOutputStream>(wav, false);
        juce::WavAudioFormat wavFormat;
        auto writer = wavFormat.createWriterFor(
            out,
            juce::AudioFormatWriterOptions{}.withSampleRate(44100.0).withNumChannels(1).withBitsPerSample(
                16));
        REQUIRE(writer != nullptr);
        juce::AudioBuffer<float> noise(1, 44100);
        juce::Random random(7);
        for (int i = 0; i < noise.getNumSamples(); ++i)
            noise.setSample(0, i, random.nextFloat() * 2.0f - 1.0f);
        REQUIRE(writer->writeFromAudioSampleBuffer(noise, 0, noise.getNumSamples()));
    }
    std::unique_ptr<juce::AudioFormatReader> reader(
        format.createReaderFor(new juce::MemoryInputStream(wav, true), true));
    CHECK(reader == nullptr);

    std::unique_ptr<juce::AudioFormatReader> empty(
        format.createReaderFor(new juce::MemoryInputStream(nullptr, 0, false), true));
    CHECK(empty == nullptr);
}
