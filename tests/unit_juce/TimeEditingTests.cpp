// The Time tool's rules (docs/design/screens/timing-edits.md, "The Time tool").

#include "VocalEdits.h"
#include "ui/audioeditor/TimeEditing.h"

#include <catch2/catch_test_macros.hpp>

using namespace northlight;
using namespace northlight::ui;
using core::SamplePosition;
using engine::pitch::NoteEdge;
using test::ms;
using test::timingRate;

TEST_CASE("A note's edges are 6 px inside it, and a quarter of a short note", "[ui][vocaltiming]")
{
    CHECK(timeedit::edgeAt(100.0f, 100.0f, 200.0f) == NoteEdge::start);
    CHECK(timeedit::edgeAt(105.0f, 100.0f, 200.0f) == NoteEdge::start);
    CHECK_FALSE(timeedit::edgeAt(107.0f, 100.0f, 200.0f));
    CHECK(timeedit::edgeAt(195.0f, 100.0f, 200.0f) == NoteEdge::end);
    CHECK_FALSE(timeedit::edgeAt(99.0f, 100.0f, 200.0f));
    CHECK_FALSE(timeedit::edgeAt(201.0f, 100.0f, 200.0f));
    CHECK(timeedit::edgeAt(101.0f, 100.0f, 108.0f) == NoteEdge::start);
    CHECK_FALSE(timeedit::edgeAt(104.0f, 100.0f, 108.0f)); // its middle still moves it
    CHECK(timeedit::edgeAt(107.0f, 100.0f, 108.0f) == NoteEdge::end);
}

TEST_CASE("Linked edges light together", "[ui][vocaltiming]")
{
    using Edges = std::vector<timeedit::Edge>;
    const auto edit = test::timingPhrase();
    const auto with = [&](core::Id note, NoteEdge edge)
    { return timeedit::edgesWith(edit, timingRate, {note, edge}); };
    CHECK(with(1, NoteEdge::start) == Edges{{1, NoteEdge::start}});
    CHECK(with(1, NoteEdge::end) == Edges{{1, NoteEdge::end}, {2, NoteEdge::start}});
    CHECK(with(3, NoteEdge::start) == Edges{{3, NoteEdge::start}, {2, NoteEdge::end}}); // a consonant
    CHECK(with(3, NoteEdge::end) == Edges{{3, NoteEdge::end}});                         // a silence
    CHECK(with(4, NoteEdge::end) == Edges{{4, NoteEdge::end}});
}

TEST_CASE("A time drag that stops says why", "[ui][vocaltiming]")
{
    auto edit = test::timingPhrase();
    engine::pitch::setNoteEdge(edit, timingRate, 4, NoteEdge::end, ms(3000));
    CHECK(timeedit::limitText(edit, timingRate, 4) == "Longest");
    engine::pitch::setNoteEdge(edit, timingRate, 4, NoteEdge::end, -ms(3000));
    CHECK(timeedit::limitText(edit, timingRate, 4) == "Shortest");
    edit = test::timingPhrase();
    engine::pitch::moveNotes(edit, timingRate, {4}, -ms(3000));
    CHECK(timeedit::limitText(edit, timingRate, 4) == "No room");
}

TEST_CASE("A dragged edge snaps to a grid line within 6 px", "[ui][vocaltiming]")
{
    const core::TempoMap map; // 120 BPM at 48 kHz: a beat is 24000 samples
    CHECK(timeedit::gridNear(map, 24000 + 590, 4, 100.0) == 24000);
    CHECK(timeedit::gridNear(map, 24000 - 590, 4, 100.0) == 24000);
    CHECK_FALSE(timeedit::gridNear(map, 24000 + 610, 4, 100.0));
}

TEST_CASE("Snapping starts to the grid puts every selected note on its own line", "[ui][vocaltiming]")
{
    const auto toGrid = [](SamplePosition at) { return (at + ms(125)) / ms(250) * ms(250); };
    auto edit = test::timingPhrase();
    edit.notes[0].start = ms(480); // of notes 1 to 4 the first and third are off
    timeedit::snapStarts(edit, timingRate, {1, 2, 3, 4}, toGrid);
    CHECK(edit.notes[0].startShift == ms(20));
    CHECK(edit.notes[0].endShift == 0); // note 2 was on its line already
    CHECK(edit.notes[1].startShift == 0);
    CHECK(edit.notes[2].startShift == -ms(100));
    CHECK(edit.notes[2].endShift == -ms(100)); // nothing holds its end: it moved whole
    CHECK_FALSE(edit.notes[3].isRetimed());

    const auto once = edit;
    timeedit::snapStarts(edit, timingRate, {1, 2, 3, 4}, toGrid);
    CHECK(edit == once);
}

TEST_CASE("Setting a length keeps each note's start", "[ui][vocaltiming]")
{
    auto edit = test::timingPhrase();
    engine::pitch::moveNotes(edit, timingRate, {4}, ms(20));
    timeedit::setLengths(edit, timingRate, {4}, 1.2);
    CHECK(edit.notes[3].startShift == ms(20));
    CHECK(edit.notes[3].endShift == ms(120));
    // Linked notes: the second is as long as asked from where the first left its start.
    edit = test::timingPhrase();
    timeedit::setLengths(edit, timingRate, {1, 2}, 1.1);
    CHECK(edit.notes[0].endShift == ms(50));
    CHECK(edit.notes[1].startShift == ms(50));
    CHECK(edit.notes[1].endShift == ms(100));
}

TEST_CASE("Milliseconds are signed as they are drawn", "[ui][vocaltiming]")
{
    CHECK(timeedit::signedMs(35.2) == "+35 ms");
    CHECK(timeedit::signedMs(-8.0) == juce::String::fromUTF8("\xe2\x88\x92"
                                                             "8 ms"));
    CHECK(timeedit::signedMs(-0.2) == "0 ms");
}
