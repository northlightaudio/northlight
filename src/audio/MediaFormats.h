#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

namespace northlight::audio
{

// Registers every format the app reads: JUCE's basic formats (WAV, AIFF, FLAC, Ogg)
// and MP3 through audio/Mp3AudioFormat. Every AudioFormatManager that opens media
// uses this, so playback, waveforms and the browser decode a file the same way.
void registerMediaFormats(juce::AudioFormatManager& formats);

} // namespace northlight::audio
