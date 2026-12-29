#include "core/VocalTiming.h"

#include <algorithm>

namespace northlight::core
{

namespace
{
SamplePosition samples(double seconds, double sampleRate) noexcept
{
    return static_cast<SamplePosition>(seconds * sampleRate);
}

double
along(SamplePosition from, SamplePosition to, SamplePosition start, SamplePosition end, double at) noexcept
{
    const double offset = at - static_cast<double>(from);
    if (to - from == end - start) // only moved: exact
        return static_cast<double>(start) + offset;
    return static_cast<double>(start) +
           offset * static_cast<double>(end - start) / static_cast<double>(to - from);
}
} // namespace

namespace vocaltiming
{

SamplePosition flexEdge(SamplePosition length, double sampleRate) noexcept
{
    const auto edge = samples(flexEdgeSeconds, sampleRate);
    return length > 2 * edge ? edge : length / 3;
}

SamplePosition mediaEnd(const VocalEdit& edit) noexcept
{
    SamplePosition end = 0;
    if (!edit.notes.empty())
        end = edit.notes.back().end;
    if (!edit.segments.empty())
        end = std::max(end, edit.segments.back().end);
    return end;
}

VocalRange middleOf(const VocalEdit& edit, std::size_t note, double sampleRate) noexcept
{
    const auto& n = edit.notes[note];
    VocalRange middle{n.start, n.end};
    if (note == 0 || edit.notes[note - 1].end != n.start)
        middle.start += std::min(samples(headSeconds, sampleRate), n.length() / 3);
    if (note + 1 >= edit.notes.size() || edit.notes[note + 1].start != n.end)
        middle.end -= std::min(samples(tailSeconds, sampleRate), n.length() / 3);
    return middle;
}

Gap gapBefore(const VocalEdit& edit, std::size_t next, double sampleRate) noexcept
{
    Gap gap;
    const bool first = next == 0, last = next >= edit.notes.size();
    gap.range = {first ? 0 : edit.notes[next - 1].end, last ? mediaEnd(edit) : edit.notes[next].start};
    if (gap.range.length() <= 0)
        return gap;
    VocalRange longest, breath; // of any kind, and of breaths
    bool longestIsBreath = false;
    auto it = std::lower_bound(edit.segments.begin(),
                               edit.segments.end(),
                               gap.range.start,
                               [](const VocalSegment& s, SamplePosition at) { return s.end <= at; });
    for (; it != edit.segments.end() && it->start < gap.range.end; ++it)
    {
        const VocalRange part{std::max(it->start, gap.range.start), std::min(it->end, gap.range.end)};
        if (part.length() > longest.length())
        {
            longest = part;
            longestIsBreath = it->kind == VocalSegmentKind::breath;
        }
        if (it->kind == VocalSegmentKind::silence && part.length() > gap.flex.length())
            gap.flex = part;
        if (it->kind == VocalSegmentKind::breath && part.length() > breath.length())
            breath = part;
    }
    if (gap.flex.length() < samples(shortestSilenceSeconds, sampleRate))
        gap.flex = {};
    if (gap.flexible() || first || last)
        return gap;
    if (breath.length() >= samples(shortestBreathSeconds, sampleRate))
    {
        gap.flex = breath;
        gap.breath = true;
    }
    // Notes that were moved apart before the silence or breath between them was marked as a
    // consonant: the longest part still takes up the difference.
    else if (edit.notes[next - 1].endShift != edit.notes[next].startShift)
    {
        gap.flex = longest.length() > 0 ? longest : gap.range;
        gap.breath = longestIsBreath;
    }
    return gap;
}

bool linkedBefore(const VocalEdit& edit, std::size_t next, double sampleRate) noexcept
{
    return next > 0 && next < edit.notes.size() && !gapBefore(edit, next, sampleRate).flexible();
}

} // namespace vocaltiming

VocalTiming::VocalTiming(const VocalEdit& edit, double sampleRate)
{
    const auto& notes = edit.notes;
    if (!edit.active() ||
        std::none_of(notes.begin(), notes.end(), [](const VocalNote& n) { return n.isRetimed(); }))
        return;
    points_.reserve(notes.size() * 8 + 6);
    for (std::size_t i = 0; i <= notes.size(); ++i)
    {
        const bool first = i == 0, last = i == notes.size();
        const auto gap = vocaltiming::gapBefore(edit, i, sampleRate);
        const auto before = first ? 0 : notes[i - 1].endShift;
        const auto after = last ? 0 : notes[i].startShift;
        if (gap.flexible())
        {
            const auto keep = vocaltiming::flexEdge(gap.flex.length(), sampleRate);
            if (first)
                add(0, 0);
            add(gap.flex.start + keep, before);
            add(gap.flex.end - keep, after);
            if (last)
                add(gap.range.end, 0);
        }
        if (last)
            break;
        const auto& n = notes[i];
        const auto middle = vocaltiming::middleOf(edit, i, sampleRate);
        add(n.start, n.startShift);
        add(middle.start, n.startShift);
        add(middle.end, n.endShift);
        add(n.end, n.endShift);
    }
}

void VocalTiming::add(SamplePosition recorded, SamplePosition shift)
{
    const Point p{recorded, recorded + shift};
    // Always increasing, whatever a file holds.
    if (!points_.empty() && (p.recorded <= points_.back().recorded || p.played <= points_.back().played))
        return;
    points_.push_back(p);
}

double VocalTiming::played(double recorded) const noexcept
{
    if (points_.empty())
        return recorded;
    const auto it =
        std::upper_bound(points_.begin(),
                         points_.end(),
                         recorded,
                         [](double at, const Point& p) { return at < static_cast<double>(p.recorded); });
    if (it == points_.begin())
        return recorded + static_cast<double>(it->played - it->recorded);
    const auto& a = *(it - 1);
    if (it == points_.end())
        return recorded + static_cast<double>(a.played - a.recorded);
    return along(a.recorded, it->recorded, a.played, it->played, recorded);
}

std::size_t VocalTiming::nextAfter(double played) const noexcept
{
    const auto it =
        std::upper_bound(points_.begin(),
                         points_.end(),
                         played,
                         [](double at, const Point& p) { return at < static_cast<double>(p.played); });
    return static_cast<std::size_t>(it - points_.begin());
}

double VocalTiming::recordedBefore(std::size_t next, double played) const noexcept
{
    if (points_.empty())
        return played;
    if (next == 0)
        return played + static_cast<double>(points_[0].recorded - points_[0].played);
    const auto& a = points_[next - 1];
    if (next == points_.size())
        return played + static_cast<double>(a.recorded - a.played);
    return along(a.played, points_[next].played, a.recorded, points_[next].recorded, played);
}

double VocalTiming::recorded(double played) const noexcept
{
    return recordedBefore(nextAfter(played), played);
}

double VocalTimingReader::recorded(double played) noexcept
{
    const auto& points = timing_.points_;
    if (next_ > 0 && played < static_cast<double>(points[next_ - 1].played))
        next_ = timing_.nextAfter(played); // back: the next channel's first column
    while (next_ < points.size() && played >= static_cast<double>(points[next_].played))
        ++next_;
    return timing_.recordedBefore(next_, played);
}

} // namespace northlight::core
