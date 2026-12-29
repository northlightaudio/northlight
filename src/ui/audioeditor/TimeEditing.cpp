#include "ui/audioeditor/TimeEditing.h"

#include "core/VocalTiming.h"
#include "ui/timeline/GridLines.h"

#include <algorithm>
#include <cmath>

namespace northlight::ui::timeedit
{

using engine::pitch::NoteEdge;

namespace
{
std::size_t indexOf(const core::VocalEdit& edit, core::Id note) noexcept
{
    const auto it =
        std::find_if(edit.notes.begin(), edit.notes.end(), [note](const auto& n) { return n.id == note; });
    return static_cast<std::size_t>(it - edit.notes.begin());
}

bool isOneOf(const std::vector<core::Id>& ids, core::Id id) noexcept
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}
} // namespace

std::optional<NoteEdge> edgeAt(float x, float x0, float x1) noexcept
{
    const float width = std::min(edgePixels, (x1 - x0) / 4.0f);
    if (x < x0 || x > x1)
        return std::nullopt;
    if (x < x0 + width)
        return NoteEdge::start;
    if (x > x1 - width)
        return NoteEdge::end;
    return std::nullopt;
}

std::vector<Edge> edgesWith(const core::VocalEdit& edit, double sampleRate, Edge edge)
{
    std::vector<Edge> edges{edge};
    const auto i = indexOf(edit, edge.note);
    if (i >= edit.notes.size())
        return edges;
    if (edge.edge == NoteEdge::start && core::vocaltiming::linkedBefore(edit, i, sampleRate))
        edges.push_back({edit.notes[i - 1].id, NoteEdge::end});
    if (edge.edge == NoteEdge::end && core::vocaltiming::linkedBefore(edit, i + 1, sampleRate))
        edges.push_back({edit.notes[i + 1].id, NoteEdge::start});
    return edges;
}

juce::String limitText(const core::VocalEdit& edit, double sampleRate, core::Id note)
{
    const auto i = indexOf(edit, note);
    if (i < edit.notes.size())
    {
        const auto middle = core::vocaltiming::middleOf(edit, i, sampleRate).length();
        const auto longer = edit.notes[i].endShift - edit.notes[i].startShift;
        if (longer <= -core::vocaltiming::mostShorter(middle))
            return "Shortest";
        if (longer >= core::vocaltiming::mostLonger(middle))
            return "Longest";
    }
    return "No room";
}

std::optional<core::SamplePosition>
gridNear(const core::TempoMap& map, core::SamplePosition at, int division, double samplesPerPixel) noexcept
{
    const auto line = snappedToGrid(map, at, division, samplesPerPixel);
    if (std::abs(static_cast<double>(line - at)) > static_cast<double>(snapPixels) * samplesPerPixel)
        return std::nullopt;
    return line;
}

void snapStarts(core::VocalEdit& edit,
                double sampleRate,
                const std::vector<core::Id>& notes,
                const std::function<core::SamplePosition(core::SamplePosition played)>& toGrid)
{
    std::vector<core::SamplePosition> wanted(edit.notes.size(), 0); // the start's shift
    for (std::size_t i = 0; i < edit.notes.size(); ++i)
        if (isOneOf(notes, edit.notes[i].id))
            wanted[i] = toGrid(edit.notes[i].start + edit.notes[i].startShift) - edit.notes[i].start;
    // Last note first: where the next note is linked and has its place already, this one's
    // end stays with it. Again while a note that moved makes room for another.
    bool moved = true;
    for (int pass = 0; pass < 8 && moved; ++pass)
    {
        moved = false;
        for (std::size_t i = edit.notes.size(); i-- > 0;)
        {
            const auto id = edit.notes[i].id;
            const auto shift = edit.notes[i].startShift;
            if (!isOneOf(notes, id) || shift == wanted[i])
                continue;
            if (core::vocaltiming::linkedBefore(edit, i + 1, sampleRate) &&
                isOneOf(notes, edit.notes[i + 1].id))
                engine::pitch::setNoteEdge(edit, sampleRate, id, NoteEdge::start, wanted[i]);
            else
                engine::pitch::moveNotes(edit, sampleRate, {id}, wanted[i] - shift);
            moved = moved || edit.notes[i].startShift != shift;
        }
    }
}

void setLengths(core::VocalEdit& edit, double sampleRate, const std::vector<core::Id>& notes, double ratio)
{
    // First to last: a linked note's start has moved before its own length is set.
    for (std::size_t i = 0; i < edit.notes.size(); ++i)
    {
        const auto& n = edit.notes[i];
        if (!isOneOf(notes, n.id))
            continue;
        const auto longer = std::llround(static_cast<double>(n.length()) * (ratio - 1.0));
        engine::pitch::setNoteEdge(edit, sampleRate, n.id, NoteEdge::end, n.startShift + longer);
    }
}

juce::String signedMs(double milliseconds)
{
    const auto ms = std::lround(milliseconds);
    return (ms > 0   ? juce::String("+")
            : ms < 0 ? juce::String::fromUTF8("\xe2\x88\x92")
                     : juce::String()) +
           juce::String(static_cast<int>(std::abs(ms))) + " ms";
}

} // namespace northlight::ui::timeedit
