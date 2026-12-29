#pragma once

#include "core/Vocal.h"
#include "engine/pitch/PitchAnalysis.h"

#include <vector>

// Edits on a VocalEdit that the audio editor's tools make. Plain functions on the
// model's values; the editor wraps the result in a SetVocalEdit command.

namespace northlight::engine::pitch
{

// The pitch the ear hears over [start, end): the loudness-weighted mean of the
// stable middle (the attack and release left out), as the analysis finds centres.
float centreOver(const PitchAnalysis& analysis, std::int64_t start, std::int64_t end);

// Splits a note at a source sample; the right half gets id 0 (the command gives it
// one) and keeps the note's shift, amounts and timing. False when `at` is within 30 ms of
// either end.
bool splitNote(core::VocalEdit& edit, const PitchAnalysis& analysis, core::Id noteId, std::int64_t at);

// Joins a note with the next one when they join (no gap between them). The outer edges
// keep their timing; the join's own is lost.
bool mergeWithNext(core::VocalEdit& edit, const PitchAnalysis& analysis, core::Id noteId);

// Timing (docs/design/screens/timing-edits.md). Edges linked to the ones moved move with
// them. A move stops at the first limit it meets: a note's middle plays between half and
// twice its recorded length, a silence keeps its shortest length, a breath plays between a
// third and twice its own, and nothing is pushed past the ends of the media.

enum class NoteEdge
{
    start,
    end,
};
// Moves notes in time by `delta` source samples; returns how far they went.
core::SamplePosition moveNotes(core::VocalEdit& edit,
                               double sampleRate,
                               const std::vector<core::Id>& notes,
                               core::SamplePosition delta);
// Puts one edge of a note at `shift` from where it was recorded, stretching the note;
// returns the shift it got.
core::SamplePosition setNoteEdge(
    core::VocalEdit& edit, double sampleRate, core::Id note, NoteEdge edge, core::SamplePosition shift);
// The notes back to when they were sung, as nearly as the notes left where they are allow.
void resetTiming(core::VocalEdit& edit, double sampleRate, const std::vector<core::Id>& notes);

// Every segment of a kind gets this gain (muted = silent).
void setSegments(core::VocalEdit& edit, core::VocalSegmentKind kind, float gainDb, bool muted);

// The notes back to how they were sung (pitch, drift, vibrato; gain and mute kept).
void resetPitch(core::VocalEdit& edit, const std::vector<core::Id>& notes);

// Each note's target on the nearest semitone (100% correction, drift as it is).
void snapToSemitones(core::VocalEdit& edit, const std::vector<core::Id>& notes);

} // namespace northlight::engine::pitch
