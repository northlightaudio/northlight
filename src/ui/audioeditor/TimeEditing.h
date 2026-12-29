#pragma once

#include "core/TempoMap.h"
#include "core/Vocal.h"
#include "engine/pitch/VocalOps.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <optional>
#include <vector>

// The Time tool's rules (docs/design/screens/timing-edits.md, "The Time tool"), as plain
// functions of the vocal edit, so they are tested without the editor.

namespace northlight::ui::timeedit
{

struct Edge
{
    core::Id note = core::invalidId;
    engine::pitch::NoteEdge edge = engine::pitch::NoteEdge::start;
    bool operator==(const Edge&) const = default;
};

// How far from a grid line a dragged edge snaps, and how wide a note's edges are.
inline constexpr float snapPixels = 6.0f, edgePixels = 6.0f;

// The edge of a note drawn from x0 to x1 that x is on: inside the note, and at most a
// quarter of it, so a short note can still be moved.
std::optional<engine::pitch::NoteEdge> edgeAt(float x, float x0, float x1) noexcept;

// The edge and the one that moves with it: the other side of a join or a linked gap.
std::vector<Edge> edgesWith(const core::VocalEdit& edit, double sampleRate, Edge edge);

// Why a note's edge went no further: "Shortest", "Longest", or "No room" when it is not
// the note's own length that stopped it.
juce::String limitText(const core::VocalEdit& edit, double sampleRate, core::Id note);

// The grid line nearest a timeline position when it is within snapPixels, else nothing.
// `division` is a SnapGrids.h code.
std::optional<core::SamplePosition>
gridNear(const core::TempoMap& map, core::SamplePosition at, int division, double samplesPerPixel) noexcept;

// Moves each of these notes so that it starts at toGrid(where its start plays), as nearly
// as the limits allow. Notes linked to each other stretch or shrink to meet.
void snapStarts(core::VocalEdit& edit,
                double sampleRate,
                const std::vector<core::Id>& notes,
                const std::function<core::SamplePosition(core::SamplePosition played)>& toGrid);

// Every note's end where it plays for `ratio` of its recorded length, its start kept.
void setLengths(core::VocalEdit& edit, double sampleRate, const std::vector<core::Id>& notes, double ratio);

// "+35 ms", "−8 ms", "0 ms".
juce::String signedMs(double milliseconds);

} // namespace northlight::ui::timeedit
