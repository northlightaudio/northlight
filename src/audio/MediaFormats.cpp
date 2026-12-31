#include "audio/MediaFormats.h"

#include "audio/Mp3AudioFormat.h"

namespace northlight::audio
{

void registerMediaFormats(juce::AudioFormatManager& formats)
{
#if JUCE_MAC
    // JUCE's own list, but with our MP3 ahead of Core Audio, which opens MP3 files too
    // and does not always trim the encoder's delay: a file would start late on a Mac only.
    formats.registerFormat(new juce::WavAudioFormat(), true);
    formats.registerFormat(new juce::AiffAudioFormat(), false);
    formats.registerFormat(new juce::FlacAudioFormat(), false);
    formats.registerFormat(new juce::OggVorbisAudioFormat(), false);
    formats.registerFormat(new Mp3AudioFormat(), false);
    formats.registerFormat(new juce::CoreAudioFormat(), false);
#else
    formats.registerBasicFormats();
    // Last, so a stream of unknown type is offered to the formats with real headers
    // first; a file is matched by its extension.
    formats.registerFormat(new Mp3AudioFormat(), false);
#endif
}

} // namespace northlight::audio
