#include "VocalEdits.h"
#include "core/Command.h"
#include "core/ProjectJson.h"
#include "core/VocalTiming.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace northlight;
using namespace northlight::core;
using test::ms;
using test::timingRate;

TEST_CASE("An edit with no retimed note has the identity as its timing", "[core][vocaltiming]")
{
    auto edit = test::timingPhrase();
    edit.notes[0].target += 100.0f;
    const VocalTiming timing(edit, timingRate);
    CHECK(timing.isIdentity());
    CHECK(timing.played(1234.5) == 1234.5);
    CHECK(timing.recorded(1234.5) == 1234.5);
    CHECK(VocalTiming(VocalEdit{}, timingRate).isIdentity());
}

TEST_CASE("A retimed note is no longer as recorded", "[core][vocaltiming]")
{
    VocalNote n;
    CHECK(n.isIdentity());
    n.endShift = 1;
    CHECK(n.isRetimed());
    CHECK_FALSE(n.isIdentity());
    auto edit = test::timingPhrase();
    CHECK_FALSE(edit.changesSound());
    edit.notes[3].startShift = edit.notes[3].endShift = -10;
    CHECK(edit.changesSound());
}

TEST_CASE("A moved note takes its breath along and the silence absorbs the move", "[core][vocaltiming]")
{
    auto edit = test::timingPhrase();
    edit.notes[3].startShift = edit.notes[3].endShift = ms(100);
    const VocalTiming timing(edit, timingRate);
    const auto playedMs = [&timing](double at) { return timing.played(at * 48.0) / 48.0; };
    CHECK(playedMs(2000) == 2000.0); // the note before stays
    CHECK(playedMs(2125) == 2125.0); // and so does the start of the silence
    CHECK(playedMs(2400) == Catch::Approx(2450.0));
    CHECK(playedMs(2675) == 2775.0); // the silence's end, the breath and the note move
    CHECK(playedMs(2850) == 2950.0);
    CHECK(playedMs(3250) == 3350.0);
    CHECK(playedMs(3525) == 3625.0);
    CHECK(playedMs(4000) == 4000.0); // the media ends where it did
}

TEST_CASE("A stretched note keeps the speed of its ends", "[core][vocaltiming]")
{
    auto edit = test::timingPhrase();
    edit.notes[3].endShift = ms(200); // its middle of 400 ms plays over 600 ms
    const VocalTiming timing(edit, timingRate);
    const auto playedMs = [&timing](double at) { return timing.played(at * 48.0) / 48.0; };
    CHECK(playedMs(3060) == 3060.0);
    CHECK(playedMs(3260) == Catch::Approx(3360.0));
    CHECK(playedMs(3460) == 3660.0);
    CHECK(playedMs(3500) == 3700.0);
}

TEST_CASE("A note keeps the speed of an end only where it meets unvoiced sound", "[core][vocaltiming]")
{
    const auto edit = test::timingPhrase();
    CHECK(vocaltiming::middleOf(edit, 0, timingRate) == VocalRange{ms(560), ms(1000)});
    CHECK(vocaltiming::middleOf(edit, 1, timingRate) == VocalRange{ms(1000), ms(1460)});
    CHECK(vocaltiming::middleOf(edit, 2, timingRate) == VocalRange{ms(1660), ms(2060)});
    auto shortNote = edit;
    shortNote.notes[3].end = shortNote.notes[3].start + ms(90); // a third at each end at most
    CHECK(vocaltiming::middleOf(shortNote, 3, timingRate) == VocalRange{ms(3030), ms(3060)});
}

TEST_CASE("The longest silence between two notes is the part that gives", "[core][vocaltiming]")
{
    auto edit = test::timingPhrase();
    CHECK(vocaltiming::gapBefore(edit, 0, timingRate).flex == VocalRange{0, ms(450)});
    CHECK_FALSE(vocaltiming::gapBefore(edit, 1, timingRate).flexible()); // they join
    CHECK_FALSE(vocaltiming::gapBefore(edit, 2, timingRate).flexible()); // only a consonant
    CHECK(vocaltiming::gapBefore(edit, 3, timingRate).flex == VocalRange{ms(2100), ms(2700)});
    CHECK(vocaltiming::gapBefore(edit, 4, timingRate).flex == VocalRange{ms(3500), ms(4000)});
    // Under 60 ms it is part of the consonant (a stop's closure).
    edit.segments[2].kind = VocalSegmentKind::silence;
    CHECK(vocaltiming::gapBefore(edit, 2, timingRate).flexible());
    edit.segments[2].end = edit.segments[2].start + ms(59);
    CHECK_FALSE(vocaltiming::gapBefore(edit, 2, timingRate).flexible());
}

TEST_CASE("Marking a silence as a breath after a move keeps the notes where they are", "[core][vocaltiming]")
{
    auto edit = test::timingPhrase();
    edit.notes[3].startShift = edit.notes[3].endShift = ms(100);
    edit.segments[3].kind = VocalSegmentKind::breath;
    const VocalTiming timing(edit, timingRate);
    CHECK(timing.played(static_cast<double>(ms(2100))) == static_cast<double>(ms(2100)));
    CHECK(timing.played(static_cast<double>(ms(3000))) == static_cast<double>(ms(3100)));
}

TEST_CASE("Timing stays increasing whatever a file holds", "[core][vocaltiming]")
{
    auto edit = test::timingPhrase();
    edit.notes[0].startShift = ms(900);
    edit.notes[1].endShift = -ms(5000);
    edit.notes[2].startShift = ms(100000);
    edit.notes[3].endShift = -ms(2000);
    const VocalTiming timing(edit, timingRate);
    REQUIRE_FALSE(timing.points().empty());
    for (size_t i = 1; i < timing.points().size(); ++i)
    {
        CHECK(timing.points()[i].recorded > timing.points()[i - 1].recorded);
        CHECK(timing.points()[i].played > timing.points()[i - 1].played);
    }
}

TEST_CASE("Note timing survives apply, undo, redo and a save", "[core][vocaltiming]")
{
    Project p;
    p.nextId = 100; // clear of the phrase's own ids
    Track t;
    t.id = p.allocateId();
    AudioClip c;
    c.id = p.allocateId();
    c.length = ms(4000);
    c.vocal = test::timingPhrase();
    t.clips.push_back(c);
    p.tracks.push_back(t);

    auto edit = c.vocal;
    edit.notes[3].startShift = -ms(20);
    edit.notes[3].endShift = ms(35);
    UndoStack undo;
    undo.execute(p, std::make_unique<SetVocalEdit>(t.id, c.id, edit, "Stretch note"));
    const auto stored = [&p]() -> const VocalEdit& { return p.tracks[0].clips[0].vocal; };
    CHECK(stored() == edit);
    undo.undo(p);
    CHECK(stored() == c.vocal);
    undo.redo(p);
    CHECK(stored() == edit);

    const auto back = projectFromJson(projectToJson(p));
    REQUIRE(back.has_value());
    CHECK(back->tracks[0].clips[0].vocal == edit);
}

TEST_CASE("Reading the timing forwards gives what looking each position up does", "[core][vocaltiming]")
{
    auto edit = test::timingPhrase();
    edit.notes[0].startShift = -test::ms(100);
    edit.notes[2].endShift = test::ms(150);
    edit.notes[3].startShift = edit.notes[3].endShift = -test::ms(80);
    for (const auto& timing : {VocalTiming(edit, test::timingRate), VocalTiming()})
    {
        VocalTimingReader reader(timing);
        int wrong = 0;
        for (int channel = 0; channel < 2; ++channel) // forwards, back to the start, forwards
            for (double at = -5000.0; at < 200000.0; at += 37.5)
                wrong += reader.recorded(at) != timing.recorded(at);
        for (double at = 200000.0; at > -5000.0; at -= 1234.0)
            wrong += reader.recorded(at) != timing.recorded(at);
        CHECK(wrong == 0);
    }
}

TEST_CASE("Only retimed notes write their timing, and a file without it opens", "[core][vocaltiming]")
{
    Project p;
    Track t;
    t.id = p.allocateId();
    AudioClip c;
    c.id = p.allocateId();
    c.vocal = test::timingPhrase();
    t.clips.push_back(c);
    p.tracks.push_back(t);
    const auto text = projectToJson(p);
    CHECK(text.find("startShift") == std::string::npos);
    CHECK(text.find("endShift") == std::string::npos);
    const auto back = projectFromJson(text);
    REQUIRE(back.has_value());
    CHECK_FALSE(back->tracks[0].clips[0].vocal.notes[0].isRetimed());
}

TEST_CASE("Without a silence between two notes the breath gives", "[core][vocaltiming]")
{
    auto edit = test::breathyPhrase();
    auto gap = vocaltiming::gapBefore(edit, 3, timingRate);
    CHECK(gap.breath);
    CHECK(gap.flex == VocalRange{ms(2100), ms(3000)});
    edit.notes[3].startShift = edit.notes[3].endShift = -ms(200);
    const VocalTiming timing(edit, timingRate);
    const auto playedMs = [&timing](double at) { return timing.played(at * 48.0) / 48.0; };
    CHECK(playedMs(2125) == 2125.0); // its ends keep their speed
    CHECK(playedMs(2550) == Catch::Approx(2450.0));
    CHECK(playedMs(2975) == 2775.0);
    CHECK(playedMs(3000) == 2800.0);

    // A silence is taken first, however much longer the breath beside it.
    edit = test::timingPhrase();
    edit.segments[3].end = edit.segments[4].start = ms(2160);
    gap = vocaltiming::gapBefore(edit, 3, timingRate);
    CHECK_FALSE(gap.breath);
    CHECK(gap.flex == VocalRange{ms(2100), ms(2160)});

    // Under 100 ms a breath is too short to stretch well, and links its notes.
    edit.segments[2].kind = VocalSegmentKind::breath;
    CHECK(vocaltiming::gapBefore(edit, 2, timingRate).breath);
    edit.segments[2].start += 1;
    CHECK_FALSE(vocaltiming::gapBefore(edit, 2, timingRate).flexible());

    // At the ends of the media a breath goes along with its note.
    edit.segments.front().kind = edit.segments.back().kind = VocalSegmentKind::breath;
    CHECK_FALSE(vocaltiming::gapBefore(edit, 0, timingRate).flexible());
    CHECK_FALSE(vocaltiming::gapBefore(edit, 4, timingRate).flexible());
}
