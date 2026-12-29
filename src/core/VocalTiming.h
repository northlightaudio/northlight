#pragma once

#include "core/Model.h"

#include <cstddef>
#include <vector>

// Where a retimed vocal's sound plays (docs/design/screens/timing-edits.md).
//
// Recorded time is a position in the media; played time is where that sound now plays,
// on the same scale and before the clip's own stretch. The edit's notes carry how far
// each of their edges moved; everything else follows from them:
//
//   - a note's first 60 ms and last 40 ms keep their speed where it meets unvoiced
//     sound, and its middle takes the change;
//   - the longest silence between two notes takes up the difference between them, or where
//     there is none the longest breath, and what lies either side of it moves with the
//     nearer note;
//   - with neither the two notes are linked: their facing edges move together.

namespace northlight::core
{

// A stretch of recorded time, in source samples.
struct VocalRange
{
    SamplePosition start = 0, end = 0;
    SamplePosition length() const noexcept { return end - start; }
    bool operator==(const VocalRange&) const = default;
};

namespace vocaltiming
{
inline constexpr double headSeconds = 0.060, tailSeconds = 0.040; // a note's ends that keep their speed
inline constexpr double flexEdgeSeconds = 0.025; // a silence's or breath's ends that move with their notes
// The shortest silence that takes up time, and the shortest it gets: its two ends and
// a 10 ms crossfade between them.
inline constexpr double shortestSilenceSeconds = 0.060;
// The shortest breath that takes up time. It is stretched, so it plays between a third and
// twice its length, and no shorter than a silence.
inline constexpr double shortestBreathSeconds = 0.100;

// How much of a silence or breath of this length moves with the note at each end of it.
SamplePosition flexEdge(SamplePosition length, double sampleRate) noexcept;
// The end of the edit's media: its notes and segments cover all of it.
SamplePosition mediaEnd(const VocalEdit& edit) noexcept;
// The part of a note that stretches.
VocalRange middleOf(const VocalEdit& edit, std::size_t note, double sampleRate) noexcept;

// How much shorter and longer than recorded a middle of this length may play: down to
// half and up to twice. Half is rounded so that a note at the limit can still be split.
constexpr SamplePosition mostShorter(SamplePosition middle) noexcept
{
    return (middle + 1) / 2;
}
constexpr SamplePosition mostLonger(SamplePosition middle) noexcept
{
    return middle;
}

// What lies between two neighbouring notes, or between a note and an end of the media.
struct Gap
{
    VocalRange range;
    VocalRange flex;     // the part that takes up time; empty when there is none
    bool breath = false; // it is a breath: stretched, where a silence is cut or filled
    bool flexible() const noexcept { return flex.length() > 0; }
};
// The gap before note `next` (0 .. the number of notes: the last is after every note).
// The notes either side of a gap that is not flexible are linked.
Gap gapBefore(const VocalEdit& edit, std::size_t next, double sampleRate) noexcept;
// Whether note `next` and the one before it are both there and linked.
bool linkedBefore(const VocalEdit& edit, std::size_t next, double sampleRate) noexcept;
} // namespace vocaltiming

// Converts between recorded and played time: continuous, increasing, and exact in whole
// samples wherever sound is only moved. Past the ends of the media it runs on at normal
// speed. Built once per edit; allocates, so not for the audio thread.
class VocalTiming
{
public:
    VocalTiming() = default; // everything as recorded
    VocalTiming(const VocalEdit& edit, double sampleRate);

    bool isIdentity() const noexcept { return points_.empty(); }
    double played(double recorded) const noexcept;
    double recorded(double played) const noexcept;

    // Where the speed changes; straight lines between.
    struct Point
    {
        SamplePosition recorded = 0, played = 0;
        bool operator==(const Point&) const = default;
    };
    const std::vector<Point>& points() const noexcept { return points_; }

private:
    friend class VocalTimingReader;
    // `next`: the first point that plays after `played`.
    double recordedBefore(std::size_t next, double played) const noexcept;
    std::size_t nextAfter(double played) const noexcept;
    void add(SamplePosition recorded, SamplePosition shift);

    std::vector<Point> points_; // both times strictly increasing
};

// VocalTiming::recorded() for positions that mostly move forwards, as a waveform's columns
// do: it walks the points along with them instead of searching for each. The timing must
// outlive it.
class VocalTimingReader
{
public:
    explicit VocalTimingReader(const VocalTiming& timing) noexcept : timing_(timing) {}
    double recorded(double played) noexcept;

private:
    const VocalTiming& timing_;
    std::size_t next_ = 0;
};

} // namespace northlight::core
