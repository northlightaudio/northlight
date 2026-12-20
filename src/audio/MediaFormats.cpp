#include "audio/MediaFormats.h"

#include "audio/Mp3AudioFormat.h"

namespace northlight::audio
{

void registerMediaFormats(juce::AudioFormatManager& formats)
{
    formats.registerBasicFormats();
    // Last, so a stream of unknown type is offered to the formats with real headers
    // first; a file is matched by its extension.
    formats.registerFormat(new Mp3AudioFormat(), false);
}

} // namespace northlight::audio
