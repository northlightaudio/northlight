#pragma once

#include "core/Model.h"
#include "core/VocalTiming.h"
#include "ui/PaintStats.h"

#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

// The waveform as every timeline view draws it (the arrange view's clips and
// recording takes, the take lanes, the audio editor): one min/max column per
// pixel, the clip's gain and fades applied the way they play (and clamped to
// full scale after them, so a boost reads as louder until it clips), each
// channel in its own lane with an optional centre line.

namespace northlight::ui
{

// A clip's level at a timeline offset into it: its gain through its fades
// (core::fadeShape), as the engine plays it.
inline float clipLevelAt(const core::AudioClip& clip, core::SamplePosition offset) noexcept
{
    float level = clip.gain;
    if (clip.fadeIn > 0 && offset < clip.fadeIn)
        level *= core::fadeShape(static_cast<float>(offset) / static_cast<float>(clip.fadeIn),
                                 core::fadeShapeK(clip.fadeInCurve));
    if (clip.fadeOut > 0 && offset > clip.length - clip.fadeOut)
        level *= core::fadeShape(static_cast<float>(clip.length - offset) / static_cast<float>(clip.fadeOut),
                                 core::fadeShapeK(clip.fadeOutCurve));
    return level;
}

// The part of the media that sounds in a stretch of a clip's source: the same samples,
// or the ones a vocal's timing edits play there (screens/timing-edits.md). At least one
// sample, so that every column draws something.
inline core::VocalRange
mediaUnder(core::VocalTimingReader& timing, core::SamplePosition from, core::SamplePosition to) noexcept
{
    const auto start = std::llround(timing.recorded(static_cast<double>(from)));
    const auto end = std::llround(timing.recorded(static_cast<double>(std::max(to, from + 1))));
    return {start, std::max<core::SamplePosition>(end, start + 1)};
}

struct WaveformStyle
{
    juce::Colour lit;                   // a column that plays
    juce::Colour dim;                   // one that does not (outside the clip, not in the comp)
    std::optional<juce::Colour> centre; // a 1 px line through each channel's middle
    float heightFraction = 0.48f;       // of a channel's lane, either side of the middle, at full scale
};

// One column: the peaks under it and the level they play at.
struct WaveColumn
{
    float minimum = 0.0f, maximum = 0.0f;
    float level = 1.0f;
    bool lit = true;
};

// The columns of one channel, each a soft-edged fill. In Direct2D a fill per column is
// what a wide waveform costs, and one batch of rectangles costs far less, but the first
// batch of each waveform makes Direct2D flush (about 0.5 ms), so only a wide one gains;
// short clips and the strip behind the playhead are quicker a fill at a time
// (docs/ui-performance.md). A batch also has hard edges, so each column in it is a solid
// part on whole device pixels and a pixel at either end as faint as the column covers it,
// batched by how faint: the same look to within 1/16 of its strength. At a fractional
// display scale the two would differ side by side, so there it is always a fill each.
class WaveformBatch
{
public:
    WaveformBatch(juce::Graphics& g, const WaveformStyle& style, int columns);
    void add(int x, float top, float height, bool lit);
    void flush();

private:
    static constexpr int worthBatching = 256; // columns
    static constexpr int levels = 8;          // of coverage; the last is solid
    void addPixels(int x, float y, float height, float cover, bool lit);

    juce::Graphics& g_;
    juce::Colour lit_, dim_;
    float scale_; // device pixels to a unit
    bool batched_;
    std::array<std::array<juce::RectangleList<float>, levels>, 2> pixels_;
};

// Draws `channels` lanes stacked in `area`, the columns [fromX, toX); column(ch, x)
// gives each column's peaks.
template <typename Column>
void paintWaveform(juce::Graphics& g,
                   juce::Rectangle<int> area,
                   int channels,
                   int fromX,
                   int toX,
                   const WaveformStyle& style,
                   Column&& column)
{
    channels = std::max(1, channels);
    fromX = std::max(fromX, area.getX());
    toX = std::min(toX, area.getRight());
    const float laneHeight = static_cast<float>(area.getHeight()) / static_cast<float>(channels);
    const float half = laneHeight * style.heightFraction;
    WaveformBatch batch(g, style, toX - fromX);
    for (int ch = 0; ch < channels; ++ch)
    {
        const float mid = static_cast<float>(area.getY()) + laneHeight * (static_cast<float>(ch) + 0.5f);
        if (style.centre)
        {
            g.setColour(*style.centre);
            g.fillRect(static_cast<float>(area.getX()), mid, static_cast<float>(area.getWidth()), 1.0f);
        }
        for (int x = fromX; x < toX; ++x)
        {
            paintstats::counters().waveColumns++;
            const WaveColumn c = column(ch, x);
            const float top = mid - std::clamp(c.maximum * c.level, -1.0f, 1.0f) * half;
            const float bottom = mid - std::clamp(c.minimum * c.level, -1.0f, 1.0f) * half;
            batch.add(x, std::min(top, bottom), std::max(1.0f, std::abs(bottom - top)), c.lit);
        }
        batch.flush();
    }
}

} // namespace northlight::ui
