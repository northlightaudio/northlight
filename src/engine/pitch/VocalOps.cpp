#include "engine/pitch/VocalOps.h"

#include "core/VocalTiming.h"

#include <algorithm>
#include <cmath>

namespace northlight::engine::pitch
{

namespace
{
using core::SamplePosition;

// The edges of an edit's notes in order (start, end, start, end ...) between the two
// ends of the media, with how far each neighbouring pair may move apart or together.
// Every timing edit is a move of some of these edges within those limits.
class Edges
{
public:
    Edges(core::VocalEdit& edit, double sampleRate) : edit_(edit)
    {
        const auto shortest =
            static_cast<SamplePosition>(core::vocaltiming::shortestSilenceSeconds * sampleRate);
        const auto count = edit.notes.size();
        limits_.reserve(2 * count + 1);
        for (size_t i = 0; i <= count; ++i)
        {
            const auto gap = core::vocaltiming::gapBefore(edit, i, sampleRate);
            const bool atMediaEnd = i == 0 || i == count;
            const auto length = gap.flex.length();
            if (gap.breath)
                limits_.push_back(
                    {std::min<SamplePosition>(0, std::max(shortest, (length + 2) / 3) - length), length});
            else if (gap.flexible())
                limits_.push_back({std::min<SamplePosition>(0, shortest - length), unlimited});
            else // linked, or a silence past the end of the media that can only grow
                limits_.push_back({0, atMediaEnd ? unlimited : 0});
            if (i == count)
                break;
            const auto middle = core::vocaltiming::middleOf(edit, i, sampleRate).length();
            limits_.push_back(
                {-core::vocaltiming::mostShorter(middle), core::vocaltiming::mostLonger(middle)});
        }
        chosen_.assign(2 * count, false);
    }

    size_t size() const noexcept { return chosen_.size(); }
    SamplePosition& shift(size_t edge) noexcept
    {
        auto& note = edit_.notes[edge / 2];
        return edge % 2 == 0 ? note.startShift : note.endShift;
    }

    void clear() { chosen_.assign(chosen_.size(), false); }
    // An edge to move, and the one linked to it.
    void choose(size_t edge)
    {
        chosen_[edge] = true;
        if (edge > 0 && linked(edge))
            chosen_[edge - 1] = true;
        if (edge + 1 < size() && linked(edge + 1))
            chosen_[edge + 1] = true;
    }
    bool isChosen(size_t edge) const { return chosen_[edge]; }

    // Moves the chosen edges by `delta`, or as far as the limits let them go.
    SamplePosition move(SamplePosition delta)
    {
        SamplePosition least = -unlimited, most = unlimited;
        for (size_t pair = 0; pair < limits_.size(); ++pair)
        {
            const bool left = pair > 0 && chosen_[pair - 1], right = pair < size() && chosen_[pair];
            if (left == right)
                continue;
            const auto apart = distance(pair);
            const auto closer = limits_[pair].least - apart, further = limits_[pair].most - apart;
            least = std::max(least, right ? closer : -further);
            most = std::min(most, right ? further : -closer);
        }
        // A pair already outside its limits may stay as it is.
        delta = std::clamp(delta, std::min<SamplePosition>(least, 0), std::max<SamplePosition>(most, 0));
        for (size_t edge = 0; edge < size(); ++edge)
            if (chosen_[edge])
                shift(edge) += delta;
        return delta;
    }

    bool withinLimits()
    {
        for (size_t pair = 0; pair < limits_.size(); ++pair)
            if (const auto apart = distance(pair); apart < limits_[pair].least || apart > limits_[pair].most)
                return false;
        return true;
    }

private:
    static constexpr SamplePosition unlimited = SamplePosition{1} << 60;
    struct Limits
    {
        SamplePosition least, most;
    };
    // limits_[k] is between edge k - 1 and edge k; the ends of the media never move.
    SamplePosition distance(size_t pair)
    {
        return (pair < size() ? shift(pair) : 0) - (pair > 0 ? shift(pair - 1) : 0);
    }
    bool linked(size_t pair) const { return limits_[pair].least == 0 && limits_[pair].most == 0; }

    core::VocalEdit& edit_;
    std::vector<Limits> limits_;
    std::vector<bool> chosen_;
};

bool isOneOf(const std::vector<core::Id>& ids, core::Id id)
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}
} // namespace

SamplePosition
moveNotes(core::VocalEdit& edit, double sampleRate, const std::vector<core::Id>& notes, SamplePosition delta)
{
    Edges edges(edit, sampleRate);
    bool any = false;
    for (size_t i = 0; i < edit.notes.size(); ++i)
        if (isOneOf(notes, edit.notes[i].id))
        {
            edges.choose(2 * i);
            edges.choose(2 * i + 1);
            any = true;
        }
    return any ? edges.move(delta) : 0;
}

SamplePosition
setNoteEdge(core::VocalEdit& edit, double sampleRate, core::Id note, NoteEdge edge, SamplePosition shift)
{
    Edges edges(edit, sampleRate);
    for (size_t i = 0; i < edit.notes.size(); ++i)
        if (edit.notes[i].id == note)
        {
            const size_t at = 2 * i + (edge == NoteEdge::end ? 1 : 0);
            edges.choose(at);
            edges.move(shift - edges.shift(at));
            return edges.shift(at);
        }
    return 0;
}

void resetTiming(core::VocalEdit& edit, double sampleRate, const std::vector<core::Id>& notes)
{
    const auto before = edit;
    std::vector<size_t> targets;
    {
        Edges edges(edit, sampleRate);
        for (size_t i = 0; i < edit.notes.size(); ++i)
            if (isOneOf(notes, edit.notes[i].id))
            {
                edges.choose(2 * i);
                edges.choose(2 * i + 1);
            }
        for (size_t e = 0; e < edges.size(); ++e)
            if (edges.isChosen(e))
            {
                targets.push_back(e);
                edges.shift(e) = 0;
            }
        if (edges.withinLimits())
            return;
    }
    // A neighbour left where it is stands in the way: each edge goes as far as it can,
    // over and over, since one moving makes room for the next.
    edit = before;
    Edges edges(edit, sampleRate);
    for (bool moved = true; moved;)
    {
        moved = false;
        for (const auto e : targets)
        {
            edges.clear();
            edges.choose(e);
            moved = edges.move(-edges.shift(e)) != 0 || moved;
        }
    }
}

float centreOver(const PitchAnalysis& a, std::int64_t start, std::int64_t end)
{
    if (a.hop <= 0)
        return 0.0f;
    const int f0 = std::clamp(static_cast<int>(start / a.hop), 0, a.frames());
    const int f1 = std::clamp(static_cast<int>(end / a.hop), f0, a.frames());
    const int n = f1 - f0;
    const int trim = n > 20 ? std::max(4, static_cast<int>(n * 0.15)) : 0;
    double sum = 0.0, weights = 0.0, plain = 0.0;
    int count = 0;
    for (int f = f0; f < f1; ++f)
    {
        const float c = a.cents[static_cast<size_t>(f)];
        if (c <= 0.0f)
            continue;
        plain += c;
        ++count;
        if (f < f0 + trim || f >= f1 - trim)
            continue;
        const double w = std::pow(10.0, a.levelDb[static_cast<size_t>(f)] / 20.0);
        sum += w * c;
        weights += w;
    }
    if (weights > 0.0)
        return static_cast<float>(sum / weights);
    return count > 0 ? static_cast<float>(plain / count) : 0.0f;
}

bool splitNote(core::VocalEdit& edit, const PitchAnalysis& analysis, core::Id noteId, std::int64_t at)
{
    auto it = std::find_if(
        edit.notes.begin(), edit.notes.end(), [noteId](const core::VocalNote& n) { return n.id == noteId; });
    if (it == edit.notes.end())
        return false;
    const auto minimum = static_cast<std::int64_t>(0.03 * analysis.sampleRate);
    if (at - it->start < minimum || it->end - at < minimum)
        return false;
    // The new join plays where that moment of the note played, so nothing moves.
    auto joinShift = it->startShift;
    if (it->startShift != it->endShift)
        joinShift = static_cast<SamplePosition>(std::llround(
                        core::VocalTiming(edit, analysis.sampleRate).played(static_cast<double>(at)))) -
                    at;
    const float shift = it->shift();
    core::VocalNote right = *it;
    right.id = 0;
    right.start = at;
    right.startShift = joinShift;
    right.centre = centreOver(analysis, at, it->end);
    right.target = right.centre + shift;
    const auto glide = static_cast<std::int64_t>(0.025 * analysis.sampleRate);
    right.transitionIn = std::min(glide, (right.end - right.start) / 3);
    it->end = at;
    it->endShift = joinShift;
    it->centre = centreOver(analysis, it->start, at);
    it->target = it->centre + shift;
    it->transitionOut = std::min(glide, (it->end - it->start) / 3);
    const auto index = static_cast<size_t>(it - edit.notes.begin());
    edit.notes.insert(it + 1, right);
    if (joinShift != edit.notes[index].startShift || joinShift != edit.notes[index + 1].endShift)
    {
        // Rounded to a whole sample, a note at its limit could leave a half just past it.
        auto& a = edit.notes[index];
        auto& b = edit.notes[index + 1];
        const auto ma = core::vocaltiming::middleOf(edit, index, analysis.sampleRate).length();
        const auto mb = core::vocaltiming::middleOf(edit, index + 1, analysis.sampleRate).length();
        joinShift = std::clamp(joinShift,
                               a.startShift - core::vocaltiming::mostShorter(ma),
                               a.startShift + core::vocaltiming::mostLonger(ma));
        joinShift = std::clamp(joinShift,
                               b.endShift - core::vocaltiming::mostLonger(mb),
                               b.endShift + core::vocaltiming::mostShorter(mb));
        a.endShift = b.startShift = joinShift;
    }
    return true;
}

bool mergeWithNext(core::VocalEdit& edit, const PitchAnalysis& analysis, core::Id noteId)
{
    auto it = std::find_if(
        edit.notes.begin(), edit.notes.end(), [noteId](const core::VocalNote& n) { return n.id == noteId; });
    if (it == edit.notes.end() || it + 1 == edit.notes.end() || it->end != (it + 1)->start)
        return false;
    const auto& next = *(it + 1);
    // The longer note's shift wins: it is the one the user will have set.
    const float shift = it->length() >= next.length() ? it->shift() : next.shift();
    it->end = next.end;
    it->endShift = next.endShift;
    it->transitionOut = next.transitionOut;
    it->gainDb = std::max(it->gainDb, next.gainDb);
    it->muted = it->muted && next.muted;
    it->centre = centreOver(analysis, it->start, it->end);
    it->target = it->centre + shift;
    edit.notes.erase(it + 1);
    // One long note keeps more of its ends at their own speed than two short ones, so a
    // hard squeeze or stretch may now be past the limit.
    const auto index = static_cast<size_t>(it - edit.notes.begin());
    const auto middle = core::vocaltiming::middleOf(edit, index, analysis.sampleRate).length();
    const auto stretch = it->endShift - it->startShift;
    const auto allowed =
        std::clamp(stretch, -core::vocaltiming::mostShorter(middle), core::vocaltiming::mostLonger(middle));
    if (stretch != allowed)
        setNoteEdge(edit, analysis.sampleRate, noteId, NoteEdge::end, it->startShift + allowed);
    return true;
}

void setSegments(core::VocalEdit& edit, core::VocalSegmentKind kind, float gainDb, bool muted)
{
    for (auto& s : edit.segments)
        if (s.kind == kind)
        {
            s.gainDb = gainDb;
            s.muted = muted;
        }
}

void resetPitch(core::VocalEdit& edit, const std::vector<core::Id>& notes)
{
    for (auto& n : edit.notes)
        if (std::find(notes.begin(), notes.end(), n.id) != notes.end())
        {
            n.target = n.centre;
            n.drift = 1.0f;
            n.vibrato = 1.0f;
        }
}

void snapToSemitones(core::VocalEdit& edit, const std::vector<core::Id>& notes)
{
    for (auto& n : edit.notes)
        if (std::find(notes.begin(), notes.end(), n.id) != notes.end())
            n.target = std::round(n.target / 100.0f) * 100.0f;
}

} // namespace northlight::engine::pitch
