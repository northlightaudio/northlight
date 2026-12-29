#include "VocalEdits.h"
#include "core/VocalTiming.h"
#include "engine/pitch/VocalOps.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <random>

using namespace northlight;
using namespace northlight::engine::pitch;
using core::SamplePosition;
using test::ms;
using test::timingRate;

namespace
{
// An analysis with a steady pitch over the phrase: what splitting and merging read.
PitchAnalysis steadyAnalysis()
{
    PitchAnalysis a;
    a.sampleRate = timingRate;
    a.length = ms(4000);
    a.hop = 240;
    a.cents.assign(static_cast<size_t>(a.length / a.hop), 6000.0f);
    a.levelDb.assign(a.cents.size(), -20.0f);
    return a;
}

// What every timing edit must leave true.
void checkSound(const core::VocalEdit& edit)
{
    const auto shortest = ms(60);
    for (size_t i = 0; i <= edit.notes.size(); ++i)
    {
        const auto gap = core::vocaltiming::gapBefore(edit, i, timingRate);
        const auto before = i > 0 ? edit.notes[i - 1].endShift : 0;
        const auto after = i < edit.notes.size() ? edit.notes[i].startShift : 0;
        INFO("gap before note " << i);
        const auto length = gap.flex.length(), plays = length + after - before;
        if (gap.breath)
        {
            CHECK(plays >= shortest);
            CHECK(3 * plays >= length);
            CHECK(plays <= 2 * length);
        }
        else if (gap.flexible())
            CHECK(plays >= shortest);
        else if (i == 0 || i == edit.notes.size())
            CHECK(after >= before);
        else
            CHECK(after == before);
        if (i == edit.notes.size())
            break;
        const auto middle = core::vocaltiming::middleOf(edit, i, timingRate).length();
        const auto played = middle + edit.notes[i].endShift - edit.notes[i].startShift;
        CHECK(2 * played + 1 >= middle); // half, to the sample
        CHECK(played <= 2 * middle);
    }
}
} // namespace

TEST_CASE("Moving a note in time moves it whole and leaves the others", "[engine][vocaltiming]")
{
    auto edit = test::timingPhrase();
    CHECK(moveNotes(edit, timingRate, {4}, ms(35)) == ms(35));
    CHECK(edit.notes[3].startShift == ms(35));
    CHECK(edit.notes[3].endShift == ms(35));
    for (size_t i = 0; i < 3; ++i)
        CHECK_FALSE(edit.notes[i].isRetimed());
    CHECK(moveNotes(edit, timingRate, {99}, ms(35)) == 0);
}

TEST_CASE("Moving a note between linked ones stretches its neighbours", "[engine][vocaltiming]")
{
    auto edit = test::timingPhrase();
    CHECK(moveNotes(edit, timingRate, {2}, ms(50)) == ms(50));
    CHECK(edit.notes[0].startShift == 0);
    CHECK(edit.notes[0].endShift == ms(50));
    CHECK(edit.notes[1].startShift == ms(50));
    CHECK(edit.notes[1].endShift == ms(50));
    CHECK(edit.notes[2].startShift == ms(50)); // through the consonant
    CHECK(edit.notes[2].endShift == 0);
    checkSound(edit);
}

TEST_CASE("Selected notes move as one block", "[engine][vocaltiming]")
{
    auto edit = test::timingPhrase();
    CHECK(moveNotes(edit, timingRate, {1, 2, 3}, -ms(80)) == -ms(80));
    for (size_t i = 0; i < 3; ++i)
    {
        CHECK(edit.notes[i].startShift == -ms(80));
        CHECK(edit.notes[i].endShift == -ms(80));
    }
    CHECK_FALSE(edit.notes[3].isRetimed());
}

TEST_CASE("A move stops at the first limit", "[engine][vocaltiming]")
{
    SECTION("a silence keeps 60 ms")
    {
        auto edit = test::timingPhrase();
        CHECK(moveNotes(edit, timingRate, {4}, -ms(2000)) == -ms(540));
        CHECK(moveNotes(edit, timingRate, {4}, -ms(10)) == 0);
        checkSound(edit);
    }
    SECTION("a breath plays between a third and twice its length")
    {
        auto edit = test::breathyPhrase();
        CHECK(moveNotes(edit, timingRate, {4}, -ms(2000)) == -ms(600));
        checkSound(edit);
    }
    SECTION("a short breath keeps 60 ms, and plays at most twice its length")
    {
        auto edit = test::breathyPhrase();
        edit.segments[2].kind = core::VocalSegmentKind::breath; // the 100 ms before note 3
        CHECK(moveNotes(edit, timingRate, {3}, -ms(2000)) == -ms(40));
        checkSound(edit);
        CHECK(moveNotes(edit, timingRate, {3}, ms(2000)) == ms(140));
        checkSound(edit);
    }
    SECTION("a linked neighbour plays at half its length at least")
    {
        auto edit = test::timingPhrase();
        CHECK(moveNotes(edit, timingRate, {2}, ms(2000)) == ms(200)); // half of note 3's 400 ms middle
        checkSound(edit);
    }
    SECTION("nothing is pushed past the end of the media")
    {
        auto edit = test::timingPhrase();
        edit.segments.pop_back(); // the media ends with note 4
        CHECK(moveNotes(edit, timingRate, {4}, ms(100)) == 0);
        CHECK(moveNotes(edit, timingRate, {4}, -ms(100)) == -ms(100));
        checkSound(edit);
    }
}

TEST_CASE("Setting an edge stretches the note between half and twice its middle", "[engine][vocaltiming]")
{
    auto edit = test::timingPhrase();
    CHECK(setNoteEdge(edit, timingRate, 4, NoteEdge::end, ms(120)) == ms(120));
    CHECK(edit.notes[3].startShift == 0);
    CHECK(setNoteEdge(edit, timingRate, 4, NoteEdge::end, ms(3000)) == ms(400));
    CHECK(setNoteEdge(edit, timingRate, 4, NoteEdge::end, -ms(3000)) == -ms(200));
    // At a join both notes give.
    CHECK(setNoteEdge(edit, timingRate, 2, NoteEdge::start, -ms(40)) == -ms(40));
    CHECK(edit.notes[0].endShift == -ms(40));
    CHECK(edit.notes[1].endShift == 0);
    CHECK(setNoteEdge(edit, timingRate, 99, NoteEdge::start, ms(5)) == 0);
    checkSound(edit);
}

TEST_CASE("Resetting timing puts notes back, as far as those left moved allow", "[engine][vocaltiming]")
{
    auto edit = test::timingPhrase();
    moveNotes(edit, timingRate, {4}, ms(100));
    moveNotes(edit, timingRate, {1, 2, 3}, ms(150));
    resetTiming(edit, timingRate, {1, 2, 3, 4});
    CHECK(edit == test::timingPhrase());

    // Note 1 stays 300 ms late, so note 2 cannot start before note 1 has its shortest length.
    REQUIRE(moveNotes(edit, timingRate, {1, 2, 3}, ms(300)) == ms(300));
    resetTiming(edit, timingRate, {2});
    CHECK(edit.notes[0].startShift == ms(300));
    CHECK(edit.notes[1].startShift == ms(80)); // half of note 1's 440 ms middle
    CHECK(edit.notes[1].endShift == 0);
    checkSound(edit);
}

TEST_CASE("Splitting a stretched note does not change how it plays", "[engine][vocaltiming]")
{
    const auto a = steadyAnalysis();
    auto edit = test::timingPhrase();
    setNoteEdge(edit, timingRate, 4, NoteEdge::end, ms(300));
    const core::VocalTiming before(edit, timingRate);
    REQUIRE(splitNote(edit, a, 4, ms(3200)));
    REQUIRE(edit.notes.size() == 5);
    CHECK(edit.notes[3].endShift == edit.notes[4].startShift);
    CHECK(edit.notes[4].endShift == ms(300));
    const core::VocalTiming after(edit, timingRate);
    for (SamplePosition at = 0; at < a.length; at += 97)
        CHECK(std::abs(after.played(static_cast<double>(at)) - before.played(static_cast<double>(at))) <=
              1.0);
    checkSound(edit);

    edit.notes[4].id = 5;
    REQUIRE(mergeWithNext(edit, a, 4));
    CHECK(edit.notes[3].startShift == 0);
    CHECK(edit.notes[3].endShift == ms(300));
    const core::VocalTiming merged(edit, timingRate);
    CHECK(merged.points() == before.points());
}

TEST_CASE("Any run of timing edits keeps the limits, the links and an increasing map",
          "[engine][vocaltiming]")
{
    const auto a = steadyAnalysis();
    std::mt19937 random(11);
    const auto pick = [&random](SamplePosition from, SamplePosition to)
    { return std::uniform_int_distribution<SamplePosition>(from, to)(random); };
    for (int run = 0; run < 60; ++run)
    {
        auto edit = run % 2 == 0 ? test::timingPhrase() : test::breathyPhrase();
        core::Id nextId = 100;
        for (int step = 0; step < 25; ++step)
        {
            const auto& note =
                edit.notes[static_cast<size_t>(pick(0, static_cast<SamplePosition>(edit.notes.size()) - 1))];
            const auto id = note.id;
            const auto other =
                edit.notes[static_cast<size_t>(pick(0, static_cast<SamplePosition>(edit.notes.size()) - 1))]
                    .id;
            const auto by = pick(-ms(700), ms(700));
            switch (pick(0, 5))
            {
                case 0:
                    moveNotes(edit, timingRate, {id}, by);
                    break;
                case 1:
                    moveNotes(edit, timingRate, {id, other}, by);
                    break;
                case 2:
                    setNoteEdge(edit, timingRate, id, pick(0, 1) == 0 ? NoteEdge::start : NoteEdge::end, by);
                    break;
                case 3:
                    splitNote(edit, a, id, pick(note.start, note.end));
                    break;
                case 4:
                    mergeWithNext(edit, a, id);
                    break;
                default:
                    resetTiming(edit, timingRate, {id});
                    break;
            }
            for (auto& n : edit.notes)
                if (n.id == 0)
                    n.id = nextId++;
            INFO("run " << run << ", step " << step);
            checkSound(edit);
            const core::VocalTiming timing(edit, timingRate);
            double last = -1.0e9;
            bool increasing = true, there = true;
            for (SamplePosition at = 0; at <= a.length; at += 331)
            {
                const double played = timing.played(static_cast<double>(at));
                increasing = increasing && played > last;
                there = there && std::abs(timing.recorded(played) - static_cast<double>(at)) < 1.0;
                last = played;
            }
            CHECK(increasing);
            CHECK(there);
            // No point was dropped to keep the map increasing: every edge plays where it says.
            for (const auto& n : edit.notes)
            {
                CHECK(timing.played(static_cast<double>(n.start)) ==
                      static_cast<double>(n.start + n.startShift));
                CHECK(timing.played(static_cast<double>(n.end)) == static_cast<double>(n.end + n.endShift));
            }
        }
    }
}
