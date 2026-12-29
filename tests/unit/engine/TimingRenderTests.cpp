#include "SyntheticSinger.h"
#include "core/Command.h"
#include "core/VocalTiming.h"
#include "engine/AudioEngine.h"
#include "engine/Stretch.h"
#include "engine/pitch/Correction.h"
#include "engine/pitch/VocalOps.h"
#include "engine/pitch/VocalRender.h"
#include "engine/pitch/VocalService.h"
#include "engine/rt/RealtimeGuard.h"
#include "plugins/BuiltIns.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <random>

using namespace northlight;
using namespace northlight::engine;
using namespace northlight::engine::pitch;

namespace
{
constexpr double rate = 48000.0;
using Samples = std::vector<float>;

constexpr std::int64_t ms(double milliseconds)
{
    return static_cast<std::int64_t>(milliseconds * 48.0);
}

// "s" and a vowel, a pause, "s" and a higher vowel, a pause, over quiet room tone.
struct Sung
{
    Samples audio;
    PitchAnalysis analysis;
    core::VocalEdit edit; // ids 1, 2 ... in order
};
const Sung& sung()
{
    static const Sung instance = []
    {
        Sung v;
        northlight::testing::Singer singer(rate);
        singer.rest(0.5).s(0.1).vowel(0.6, 220.0f).rest(0.5).s(0.1).vowel(0.6, 262.0f).rest(0.6);
        v.audio = singer.audio();
        std::mt19937 random(3);
        std::normal_distribution<float> tone(0.0f, 0.0005f);
        for (auto& x : v.audio)
            x += tone(random);
        v.analysis = analyse({v.audio}, rate);
        v.edit = v.analysis.initialEdit();
        core::Id id = 1;
        for (auto& n : v.edit.notes)
            n.id = id++;
        return v;
    }();
    return instance;
}

std::vector<RenderedSpan> spansOf(const Samples& audio, const PitchAnalysis& a, const core::VocalEdit& edit)
{
    std::vector<RenderedSpan> spans;
    const auto shift = shiftCurve(a, edit);
    for (const auto& plan : planSpans(a, edit, 1))
        spans.push_back(renderSpan({audio}, a, edit, shift, plan));
    return spans;
}
Samples render(const core::VocalEdit& edit)
{
    auto out = sung().audio;
    for (const auto& s : spansOf(out, sung().analysis, edit))
        std::copy(s.channels[0].begin(), s.channels[0].end(), out.begin() + s.start);
    return out;
}

double levelDb(const Samples& x, std::int64_t from, std::int64_t to)
{
    double sum = 1.0e-20;
    for (auto i = from; i < to; ++i)
        sum += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
    return 10.0 * std::log10(sum / static_cast<double>(to - from));
}

// The largest bend from one sample to the next, which a click makes large.
float roughness(const Samples& x, std::int64_t from, std::int64_t to)
{
    float worst = 0.0f;
    for (auto i = from + 1; i + 1 < to; ++i)
        worst = std::max(worst,
                         std::abs(x[static_cast<size_t>(i - 1)] - 2.0f * x[static_cast<size_t>(i)] +
                                  x[static_cast<size_t>(i + 1)]));
    return worst;
}

class OneFileLoader final : public MediaLoader
{
public:
    std::shared_ptr<AudioSource> load(const std::string&, double sampleRate, std::string&) override
    {
        return std::make_shared<MemoryAudioSource>(std::vector<Samples>{sung().audio}, sampleRate);
    }
};

Samples readAll(const AudioSource& source)
{
    Samples out(static_cast<size_t>(source.lengthSamples()));
    rt::ScopedRealtimeSection section;
    for (size_t at = 0; at < out.size(); at += 512)
        source.read(0,
                    static_cast<std::int64_t>(at),
                    out.data() + at,
                    static_cast<int>(std::min<size_t>(512, out.size() - at)));
    return out;
}
} // namespace

TEST_CASE("The timing test's voice is heard as two separate notes", "[engine][vocaltiming]")
{
    const auto& v = sung();
    REQUIRE(v.edit.notes.size() == 2);
    REQUIRE(core::vocaltiming::gapBefore(v.edit, 1, rate).flexible());
}

TEST_CASE("A moved word is the recording at its new place, consonant and all", "[engine][vocaltiming]")
{
    const auto& v = sung();
    for (const auto by : {ms(-120), ms(1), ms(150)})
    {
        auto edit = v.edit;
        REQUIRE(moveNotes(edit, rate, {2}, by) == by);
        const auto out = render(edit);
        REQUIRE(out.size() == v.audio.size());
        const auto& note = v.edit.notes[1];
        const auto before = core::vocaltiming::gapBefore(v.edit, 1, rate).flex;
        const auto after = core::vocaltiming::gapBefore(v.edit, 2, rate).flex;
        std::int64_t moved = 0, changed = 0;
        for (auto i = before.end - ms(25); i < after.start + ms(25); ++i)
            moved += out[static_cast<size_t>(i + by)] != v.audio[static_cast<size_t>(i)];
        for (std::int64_t i = 0; i < before.start + ms(25); ++i)
            changed += out[static_cast<size_t>(i)] != v.audio[static_cast<size_t>(i)];
        for (auto i = after.end - ms(25); i < v.analysis.length; ++i)
            changed += out[static_cast<size_t>(i)] != v.audio[static_cast<size_t>(i)];
        INFO("moved by " << by);
        CHECK(note.start > before.end); // the "s" is inside what was compared
        CHECK(moved == 0);
        CHECK(changed == 0);
    }
}

TEST_CASE("The silences around a moved word keep their level and do not click", "[engine][vocaltiming]")
{
    const auto& v = sung();
    const auto silence = core::vocaltiming::gapBefore(v.edit, 1, rate).flex;
    const auto from = silence.start + ms(25), to = silence.end - ms(25);
    const auto level = levelDb(v.audio, from, to);
    const auto bend = roughness(v.audio, from, to);
    for (const auto by : {ms(-300), ms(-1), ms(1), ms(30), ms(300)})
    {
        auto edit = v.edit;
        REQUIRE(moveNotes(edit, rate, {2}, by) == by);
        const auto out = render(edit);
        INFO("moved by " << by);
        CHECK(std::abs(levelDb(out, from, to + by) - level) < 1.0);
        for (auto at = from; at + ms(20) <= to + by; at += ms(10)) // no dip or bump at a splice
            CHECK(std::abs(levelDb(out, at, at + ms(20)) - level) < 2.5);
        CHECK(roughness(out, from - ms(5), to + by + ms(5)) < 1.5f * bend);
    }
}

TEST_CASE("A stretched note keeps its pitch, level and edges", "[engine][vocaltiming]")
{
    const auto& v = sung();
    const auto middle = core::vocaltiming::middleOf(v.edit, 1, rate);
    for (const int percent : {50, 75, 125, 150, 200})
    {
        auto edit = v.edit;
        const auto by = middle.length() * percent / 100 - middle.length();
        const auto got = setNoteEdge(edit, rate, 2, NoteEdge::end, by);
        INFO("at " << percent << "%, end moved by " << got);
        REQUIRE(got == by);
        const auto out = render(edit);
        const auto heard = analyse({out}, rate);
        REQUIRE(heard.notes.size() == 2);
        const auto& was = v.edit.notes[1];
        CHECK(std::abs(heard.notes[1].centre - was.centre) < 5.0f);
        CHECK(std::abs(heard.notes[1].start - was.start) <= ms(10));
        CHECK(std::abs(heard.notes[1].end - (was.end + by)) <= ms(10));
        CHECK(std::abs(levelDb(out, middle.start, middle.end + by) -
                       levelDb(v.audio, middle.start, middle.end)) < 0.5);
        CHECK(roughness(out, was.start - ms(20), was.end + by + ms(20)) <
              1.5f * roughness(v.audio, was.start - ms(20), was.end + ms(20)));
        // The "s" before it did not change.
        std::int64_t changed = 0;
        for (std::int64_t i = 0; i < was.start - ms(6); ++i)
            changed += out[static_cast<size_t>(i)] != v.audio[static_cast<size_t>(i)];
        CHECK(changed == 0);
    }
}

TEST_CASE("A stretched note keeps its formants", "[engine][vocaltiming]")
{
    const auto& v = sung();
    const auto middle = core::vocaltiming::middleOf(v.edit, 1, rate);
    // The level of each harmonic of the 262 Hz vowel, which is its spectral envelope.
    const auto harmonic = [](const Samples& x, std::int64_t from, std::int64_t to, int k)
    {
        double re = 0.0, im = 0.0, weight = 0.0;
        for (auto i = from; i < to; ++i)
        {
            const double turn = 2.0 * 3.14159265358979 * static_cast<double>(i - from);
            const double w = 0.5 - 0.5 * std::cos(turn / static_cast<double>(to - from));
            re += w * x[static_cast<size_t>(i)] * std::cos(turn * k * 262.0 / rate);
            im += w * x[static_cast<size_t>(i)] * std::sin(turn * k * 262.0 / rate);
            weight += w;
        }
        return 20.0 * std::log10(std::hypot(re, im) / weight + 1.0e-9);
    };
    for (const int percent : {50, 75, 150, 200})
    {
        auto edit = v.edit;
        const auto by = middle.length() * percent / 100 - middle.length();
        REQUIRE(setNoteEdge(edit, rate, 2, NoteEdge::end, by) == by);
        const auto out = render(edit);
        double sum = 0.0;
        for (int k = 1; k <= 11; ++k) // through the third formant, 2600 Hz
            sum += std::abs(harmonic(out, middle.start, middle.end + by, k) -
                            harmonic(v.audio, middle.start, middle.end, k));
        INFO("at " << percent << "%");
        CHECK(sum / 11.0 < 1.5);
    }
}

TEST_CASE("A note both raised and stretched is both", "[engine][vocaltiming]")
{
    const auto& v = sung();
    auto edit = v.edit;
    edit.notes[1].target += 200.0f;
    REQUIRE(setNoteEdge(edit, rate, 2, NoteEdge::end, ms(200)) == ms(200));
    const auto heard = analyse({render(edit)}, rate);
    REQUIRE(heard.notes.size() == 2);
    CHECK(std::abs(heard.notes[1].centre - (v.edit.notes[1].centre + 200.0f)) < 8.0f);
    CHECK(std::abs(heard.notes[1].end - (v.edit.notes[1].end + ms(200))) <= ms(10));
    CHECK(std::abs(heard.notes[0].centre - v.edit.notes[0].centre) < 1.0f);
}

TEST_CASE("A muted note stays muted where it moved to", "[engine][vocaltiming]")
{
    const auto& v = sung();
    auto edit = v.edit;
    edit.notes[1].muted = true;
    REQUIRE(moveNotes(edit, rate, {2}, ms(100)) == ms(100));
    const auto out = render(edit);
    const auto& n = v.edit.notes[1];
    CHECK(levelDb(out, n.start + ms(115), n.end + ms(85)) < -100.0);
}

TEST_CASE("Retimed spans meet without overlapping, and one word leaves the other's alone",
          "[engine][vocaltiming]")
{
    const auto& v = sung();
    auto edit = v.edit;
    moveNotes(edit, rate, {1}, ms(-60));
    moveNotes(edit, rate, {2}, ms(80));
    const auto plans = planSpans(v.analysis, edit, 1);
    REQUIRE(plans.size() == 5); // silence, word, silence, word, silence
    for (size_t i = 1; i < plans.size(); ++i)
        CHECK(plans[i].start == plans[i - 1].end);
    moveNotes(edit, rate, {2}, ms(20));
    const auto next = planSpans(v.analysis, edit, 1);
    REQUIRE(next.size() == 5);
    CHECK(next[0].key == plans[0].key);
    CHECK(next[1].key == plans[1].key);
    CHECK(next[2].key != plans[2].key);
    CHECK(next[3].key != plans[3].key);
}

TEST_CASE("A word moved off the start of the media leaves silence before it", "[engine][vocaltiming]")
{
    // The media starts and ends on the word itself.
    const auto& v = sung();
    const auto& n = v.edit.notes[0];
    const Samples word(v.audio.begin() + n.start, v.audio.begin() + n.end);
    const auto a = analyse({word}, rate);
    auto edit = a.initialEdit();
    REQUIRE(edit.notes.size() == 1);
    edit.notes[0].id = 1;
    REQUIRE(setNoteEdge(edit, rate, 1, NoteEdge::start, ms(100)) == ms(100));
    const auto spans = spansOf(word, a, edit);
    REQUIRE(spans.size() == 1);
    CHECK(spans[0].start == 0);
    CHECK(spans[0].length() == static_cast<std::int64_t>(word.size()));
    CHECK(std::all_of(spans[0].channels[0].begin(),
                      spans[0].channels[0].begin() + ms(90),
                      [](float x) { return x == 0.0f; }));
}

TEST_CASE("Timing a file could not have come by still renders inside the media", "[engine][vocaltiming]")
{
    const auto& v = sung();
    auto edit = v.edit;
    edit.notes[0].startShift = ms(1.0e9);
    edit.notes[0].endShift = -ms(1.0e9);
    edit.notes[1].startShift = -ms(700);
    edit.notes[1].endShift = ms(1.0e7);
    for (const auto& s : spansOf(v.audio, v.analysis, edit))
    {
        CHECK(s.start >= 0);
        CHECK(s.start + s.length() <= v.analysis.length);
        for (const float x : s.channels[0])
            if (!std::isfinite(x))
                FAIL("not a number");
    }
}

TEST_CASE("A breath between two words stretches to make room, and only the breath", "[engine][vocaltiming]")
{
    northlight::testing::Singer singer(rate);
    singer.rest(0.3).vowel(0.6, 220.0f).breath(0.4, -34.0f).vowel(0.6, 262.0f).rest(0.3);
    const auto& audio = singer.audio();
    const auto a = analyse({audio}, rate);
    auto original = a.initialEdit();
    REQUIRE(original.notes.size() == 2);
    original.notes[0].id = 1;
    original.notes[1].id = 2;
    const auto gap = core::vocaltiming::gapBefore(original, 1, rate);
    REQUIRE(gap.breath);
    const auto play = [&](const core::VocalEdit& edit)
    {
        auto out = audio;
        for (const auto& s : spansOf(audio, a, edit))
            std::copy(s.channels[0].begin(), s.channels[0].end(), out.begin() + s.start);
        return out;
    };
    const auto from = gap.flex.start + ms(40), to = gap.flex.end - ms(40);
    for (const auto by : {ms(-200), ms(-1), ms(1), ms(200)})
    {
        auto edit = original;
        REQUIRE(moveNotes(edit, rate, {2}, by) == by);
        const auto plans = planSpans(a, edit, 1);
        REQUIRE(plans.size() == 3); // breath, word, silence
        CHECK(plans[0].part == SpanPlan::Part::breath);
        CHECK(plans[1].start == plans[0].end);
        const auto out = play(edit);
        INFO("moved by " << by);
        // Up to the breath's own ends everything is the recording.
        std::int64_t changed = 0, moved = 0;
        for (std::int64_t i = 0; i < gap.flex.start + ms(15); ++i)
            changed += out[static_cast<size_t>(i)] != audio[static_cast<size_t>(i)];
        for (auto i = gap.flex.end - ms(15); i < original.notes[1].end; ++i)
            moved += out[static_cast<size_t>(i + by)] != audio[static_cast<size_t>(i)];
        CHECK(changed == 0);
        CHECK(moved == 0);
        CHECK(std::abs(levelDb(out, from, to + by) - levelDb(audio, from, to)) < 2.0);
        CHECK(roughness(out, gap.flex.start, gap.flex.end + by) <
              1.5f * roughness(audio, gap.flex.start, gap.flex.end));
    }
    // Its own gain goes with it.
    auto muted = original;
    REQUIRE(moveNotes(muted, rate, {2}, ms(150)) == ms(150));
    for (auto& s : muted.segments)
        s.muted = s.kind == core::VocalSegmentKind::breath;
    CHECK(levelDb(play(muted), from + ms(20), to + ms(130)) < -80.0);
}

TEST_CASE("Both channels of a stereo vocal stretch together", "[engine][vocaltiming]")
{
    const auto& v = sung();
    Samples right = v.audio;
    for (auto& x : right)
        x *= 0.5f;
    auto edit = v.edit;
    setNoteEdge(edit, rate, 2, NoteEdge::end, ms(200));
    const auto shift = shiftCurve(v.analysis, edit);
    double worst = 0.0;
    for (const auto& plan : planSpans(v.analysis, edit, 1))
    {
        const auto s = renderSpan({v.audio, right}, v.analysis, edit, shift, plan);
        REQUIRE(s.channels.size() == 2);
        for (size_t i = 0; i < s.channels[0].size(); ++i)
            worst = std::max(worst, std::abs(0.5 * s.channels[0][i] - s.channels[1][i]));
    }
    CHECK(worst < 1.0e-4);
}

TEST_CASE("While new timing renders, the clip plays its whole last render", "[engine][vocaltiming]")
{
    const auto& v = sung();
    OneFileLoader loader;
    VocalService service(loader), offline(loader, true);
    service.analysis("voice", rate);
    service.waitUntilIdle();
    offline.analysis("voice", rate);
    const auto base = std::make_shared<MemoryAudioSource>(std::vector<Samples>{v.audio}, rate);
    core::AudioClip clip;
    clip.id = 5;
    clip.mediaPath = "voice";
    clip.length = v.analysis.length;

    // Each edit in turn, through timing, more timing, pitch alone and back again: at any
    // moment what plays is one edit's sound, whole.
    std::vector<core::VocalEdit> edits(5, v.edit);
    moveNotes(edits[0], rate, {2}, ms(100));
    moveNotes(edits[1], rate, {1, 2}, ms(-80));
    edits[2].notes[0].target += 100.0f;
    setNoteEdge(edits[3], rate, 1, NoteEdge::end, ms(120));
    edits[4] = edits[0];
    Samples last = v.audio;
    for (const auto& edit : edits)
    {
        clip.vocal = edit;
        const auto wanted = readAll(*offline.sourceFor(clip, rate, base));
        const auto pending = readAll(*service.sourceFor(clip, rate, base));
        CHECK((pending == last || pending == wanted));
        service.waitUntilIdle();
        last = readAll(*service.sourceFor(clip, rate, base));
        CHECK(last == wanted); // as a bounce renders it
    }
}

TEST_CASE("A stretched clip plays its timing edits as a bounce renders them",
          "[engine][vocaltiming][stretch]")
{
    const auto& v = sung();
    OneFileLoader loader;
    const auto base = std::make_shared<MemoryAudioSource>(std::vector<Samples>{v.audio}, rate);
    const auto play = [&](bool offline)
    {
        VocalService vocal(loader, offline);
        StretchService stretch(loader, offline);
        vocal.analysis("voice", rate);
        vocal.waitUntilIdle();
        core::AudioClip clip;
        clip.id = 5;
        clip.mediaPath = "voice";
        clip.stretch = 1.25;
        clip.length = v.analysis.length * 5 / 4;
        clip.vocal = v.edit;
        moveNotes(clip.vocal, rate, {1}, ms(-60));
        setNoteEdge(clip.vocal, rate, 2, NoteEdge::end, ms(200));
        vocal.sourceFor(clip, rate, base);
        vocal.waitUntilIdle();
        const auto edited = vocal.sourceFor(clip, rate, base);
        // Held while it renders, as a clip holds it: the service drops what nothing plays.
        const auto stretched = stretch.sourceFor(clip, rate, edited);
        stretch.waitUntilIdle();
        return readAll(*stretched);
    };
    const auto bounced = play(true);
    CHECK(levelDb(bounced, 0, static_cast<std::int64_t>(bounced.size())) > -40.0);
    CHECK((play(false) == bounced)); // in brackets: a failure should not print every sample
}

TEST_CASE("Reading an edited clip whole waits for its renders", "[engine][vocaltiming]")
{
    const auto& v = sung();
    OneFileLoader loader;
    VocalService service(loader), offline(loader, true);
    const auto base = std::make_shared<MemoryAudioSource>(std::vector<Samples>{v.audio}, rate);
    core::AudioClip clip;
    clip.id = 5;
    clip.mediaPath = "voice";
    clip.length = v.analysis.length;
    CHECK(service.finishedSourceFor(clip, rate, base) == base); // no edit
    CHECK(service.finishedSourceFor(clip, rate, nullptr) == nullptr);
    clip.vocal = v.edit;
    moveNotes(clip.vocal, rate, {2}, ms(100));
    // At once, with not even the analysis made.
    const auto heard = readAll(*service.finishedSourceFor(clip, rate, base));
    CHECK((heard == readAll(*offline.finishedSourceFor(clip, rate, base))));
    CHECK((heard == render(clip.vocal)));
}

TEST_CASE("Chord-aware correction looks for chords where a note plays", "[engine][vocaltiming][pitch]")
{
    // A C under the first second of the timeline, an F under the second, a G after it.
    core::Project p;
    core::Track chords;
    chords.id = 1;
    core::MidiClip midi;
    midi.id = 2;
    midi.length = ms(4000);
    for (int i = 0; i < 3; ++i)
    {
        core::MidiNote n;
        n.id = static_cast<core::Id>(10 + i);
        n.note = 60 + std::array{0, 5, 7}[static_cast<size_t>(i)];
        n.start = ms(1000.0 * i);
        n.length = ms(1000);
        midi.notes.push_back(n);
    }
    chords.midiClips.push_back(midi);
    p.tracks.push_back(chords);
    core::AudioClip clip;
    clip.length = ms(4000);
    clip.vocal.analysisVersion = 1;
    core::VocalNote note;
    note.id = 20;
    note.start = ms(700);
    note.end = ms(1000);
    clip.vocal.notes.push_back(note);
    constexpr std::uint16_t c = 1u << 0, f = 1u << 5, g = 1u << 7;
    CHECK(chordTonesUnder(p, 9, clip) == std::vector<std::uint16_t>{c});
    clip.vocal.notes[0].startShift = clip.vocal.notes[0].endShift = ms(300);
    CHECK(chordTonesUnder(p, 9, clip) == std::vector<std::uint16_t>{f});
    clip.stretch = 2.0; // 1.0 to 1.3 s of the source play at 2.0 to 2.6 s
    CHECK(chordTonesUnder(p, 9, clip) == std::vector<std::uint16_t>{g});
}

TEST_CASE("Splitting a retimed clip changes nothing it plays", "[engine][vocaltiming]")
{
    const auto& v = sung();
    OneFileLoader loader;
    const plugins::BuiltInFactory builtIns;
    const auto play = [&](bool split, double stretched)
    {
        VocalService vocal(loader, true);
        StretchService stretch(loader, true);
        AudioEngine engine(loader, builtIns, 0);
        engine.setClipSourceHook(
            [&vocal](const core::AudioClip& c, double r, std::shared_ptr<const AudioSource> base)
            { return vocal.sourceFor(c, r, std::move(base)); });
        engine.setStretchHook(
            [&stretch](const core::AudioClip& c, double r, std::shared_ptr<const AudioSource> base)
            { return stretch.sourceFor(c, r, base); });
        engine.prepare(rate, 256);
        vocal.analysis("voice", rate);
        core::Project p;
        core::Track t;
        t.id = p.allocateId();
        core::AudioClip clip;
        clip.id = p.allocateId();
        clip.mediaPath = "voice";
        clip.stretch = stretched;
        clip.length = static_cast<std::int64_t>(static_cast<double>(v.analysis.length) * stretched);
        clip.vocal = v.edit;
        moveNotes(clip.vocal, rate, {2}, ms(100));
        t.clips.push_back(clip);
        p.tracks.push_back(t);
        p.nextId = 100;
        if (split) // in the middle of the word that moved
            core::SplitClip(t.id, clip.id, v.edit.notes[1].start + ms(300)).apply(p);
        engine.setProject(p);
        engine.play();
        Samples left(256), right(256), out;
        float* outputs[2] = {left.data(), right.data()};
        while (engine.position() < clip.length)
        {
            engine.process(outputs, 2, 256);
            out.insert(out.end(), left.begin(), left.end());
        }
        return out;
    };
    const auto whole = play(false, 1.0);
    CHECK(play(true, 1.0) == whole);

    // Through the clip's own stretch the word plays late by the move, stretched too.
    const auto slow = analyse({play(false, 1.25)}, rate);
    REQUIRE(slow.notes.size() == 2);
    const auto expected = static_cast<double>(v.edit.notes[1].start + ms(100)) * 1.25;
    CHECK(std::abs(static_cast<double>(slow.notes[1].start) - expected) < static_cast<double>(ms(15)));
    CHECK(std::abs(slow.notes[1].centre - v.edit.notes[1].centre) < 6.0f);
}
