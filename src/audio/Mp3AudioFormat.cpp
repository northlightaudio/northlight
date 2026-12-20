#include "audio/Mp3AudioFormat.h"

#include "engine/rt/RealtimeGuard.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// minimp3 is third-party C; compile it here, once, with its warnings silenced (GCC
// already silences it as a SYSTEM include).
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_FLOAT_OUTPUT
#define MINIMP3_NO_STDIO
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#include <minimp3_ex.h>
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace northlight::audio
{

namespace
{
const char* const mp3FormatName = "MP3";

// The decoder and the callbacks it reads the stream through. Heap-allocated so the
// pointers minimp3 keeps stay valid; mp3dec_ex_t also holds a frame of samples.
struct Decoder
{
    explicit Decoder(juce::InputStream& in) : stream(in)
    {
        io.read = &Decoder::readCallback;
        io.read_data = this;
        io.seek = &Decoder::seekCallback;
        io.seek_data = this;
    }
    ~Decoder()
    {
        if (opened)
            mp3dec_ex_close(&dec);
    }
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    static size_t readCallback(void* buffer, size_t size, void* user)
    {
        auto& self = *static_cast<Decoder*>(user);
        const auto bytes = self.stream.read(buffer, static_cast<int>(std::min<size_t>(size, 1u << 30)));
        return bytes > 0 ? static_cast<size_t>(bytes) : 0;
    }
    static int seekCallback(std::uint64_t position, void* user)
    {
        auto& self = *static_cast<Decoder*>(user);
        return self.stream.setPosition(static_cast<juce::int64>(position)) ? 0 : -1;
    }

    juce::InputStream& stream;
    mp3dec_io_t io{};
    mp3dec_ex_t dec{};
    bool opened = false;
};

// Opens the stream as MP3; nullptr unless it holds decodable frames of known length.
std::unique_ptr<Decoder> openDecoder(juce::InputStream& stream)
{
    auto decoder = std::make_unique<Decoder>(stream);
    if (!stream.setPosition(0))
        return nullptr;
    // A quick check for consecutive frame headers before the full open, which scans
    // the file when there is no Xing/LAME header to give the length.
    std::vector<std::uint8_t> probe(MINIMP3_BUF_SIZE);
    if (mp3dec_detect_cb(&decoder->io, probe.data(), probe.size()) != 0)
        return nullptr;
    if (mp3dec_ex_open_cb(&decoder->dec, &decoder->io, MP3D_SEEK_TO_SAMPLE) != 0)
        return nullptr;
    decoder->opened = true;
    const auto& info = decoder->dec.info;
    if (info.channels <= 0 || info.hz <= 0 || decoder->dec.samples == 0)
        return nullptr;
    return decoder;
}

class Mp3Reader final : public juce::AudioFormatReader
{
public:
    Mp3Reader(juce::InputStream* stream, std::unique_ptr<Decoder> decoder)
        : juce::AudioFormatReader(stream, mp3FormatName), decoder_(std::move(decoder))
    {
        const auto& info = decoder_->dec.info;
        sampleRate = static_cast<double>(info.hz);
        numChannels = static_cast<unsigned int>(info.channels);
        bitsPerSample = 32;
        usesFloatingPointData = true;
        // dec.samples counts interleaved samples, with the encoder delay and padding
        // already trimmed.
        lengthInSamples = static_cast<juce::int64>(decoder_->dec.samples / numChannels);
    }

    ~Mp3Reader() override
    {
        // The base class deletes the stream the decoder reads; close the decoder first.
        decoder_.reset();
    }

    bool readSamples(int* const* destChannels,
                     int numDestChannels,
                     int startOffsetInDestBuffer,
                     juce::int64 startSampleInFile,
                     int numSamples) override
    {
        NORTHLIGHT_ASSERT_NOT_REALTIME("Mp3Reader::readSamples");
        clearSamplesBeyondAvailableLength(destChannels,
                                          numDestChannels,
                                          startOffsetInDestBuffer,
                                          startSampleInFile,
                                          numSamples,
                                          lengthInSamples);
        if (numSamples <= 0)
            return true;

        const auto channels = static_cast<int>(numChannels);
        if (startSampleInFile != nextSample_)
        {
            // Exact: minimp3 finds the frame in its index and decodes up to the sample.
            if (mp3dec_ex_seek(&decoder_->dec, static_cast<std::uint64_t>(startSampleInFile) * numChannels) !=
                0)
            {
                nextSample_ = -1;
                return false;
            }
            nextSample_ = startSampleInFile;
        }

        const auto wanted = static_cast<size_t>(numSamples) * static_cast<size_t>(channels);
        if (interleaved_.size() < wanted)
            interleaved_.resize(wanted);
        const auto got = mp3dec_ex_read(&decoder_->dec, interleaved_.data(), wanted);
        const auto frames = static_cast<int>(got / static_cast<size_t>(channels));
        nextSample_ += frames;
        if (got < wanted && decoder_->dec.last_error != 0)
        {
            nextSample_ = -1; // force a seek next time; the decoder state is unknown
            return false;
        }

        for (int ch = 0; ch < numDestChannels; ++ch)
        {
            auto* dest = destChannels[ch];
            if (dest == nullptr)
                continue;
            auto* out = reinterpret_cast<float*>(dest + startOffsetInDestBuffer);
            if (ch < channels)
            {
                const float* in = interleaved_.data() + ch;
                for (int i = 0; i < frames; ++i, in += channels)
                    out[i] = *in;
                std::fill(out + frames, out + numSamples, 0.0f); // past a short read
            }
            else
            {
                std::fill(out, out + numSamples, 0.0f);
            }
        }
        return true;
    }

private:
    std::unique_ptr<Decoder> decoder_;
    std::vector<float> interleaved_;
    juce::int64 nextSample_ = 0; // where the decoder is; -1 after an error
};
} // namespace

Mp3AudioFormat::Mp3AudioFormat() : juce::AudioFormat(mp3FormatName, ".mp3") {}

juce::Array<int> Mp3AudioFormat::getPossibleSampleRates()
{
    return {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
}

juce::Array<int> Mp3AudioFormat::getPossibleBitDepths()
{
    return {32};
}

juce::AudioFormatReader* Mp3AudioFormat::createReaderFor(juce::InputStream* sourceStream,
                                                         bool deleteStreamIfOpeningFails)
{
    NORTHLIGHT_ASSERT_NOT_REALTIME("Mp3AudioFormat::createReaderFor");
    if (sourceStream == nullptr)
        return nullptr;
    if (auto decoder = openDecoder(*sourceStream))
        return new Mp3Reader(sourceStream, std::move(decoder));
    if (deleteStreamIfOpeningFails)
        delete sourceStream;
    return nullptr;
}

} // namespace northlight::audio
