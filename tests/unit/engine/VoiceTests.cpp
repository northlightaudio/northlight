#include "core/Model.h"
#include "engine/AudioEngine.h"
#include "engine/AudioSource.h"
#include "engine/Recording.h"
#include "engine/Snapshot.h"
#include "engine/rt/RealtimeGuard.h"
#include "engine/voice/VoiceTracker.h"
#include "plugins/BuiltIns.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace northlight;
using engine::voice::BeatboxDetector;
using engine::voice::Settings;
using engine::voice::VoiceEvents;
using engine::voice::VoiceTracker;

namespace
{
constexpr double rate = 48000.0;
constexpr double pi = 3.14159265358979323846;

std::int64_t at(double seconds)
{
    return static_cast<std::int64_t>(std::lround(seconds * rate));
}

double hzOf(double note)
{
    return 440.0 * std::exp2((note - 69.0) / 12.0);
}

// A hummed voice: a fundamental and five falling harmonics, with 10 ms edges.
struct Hum
{
    double from = 0.0, to = 0.0; // seconds
    double note = 60.0;          // fractional MIDI note
    float level = 0.2f;
    double vibratoCents = 0.0, vibratoHz = 5.5;
};

std::vector<float> render(const std::vector<Hum>& parts, double seconds)
{
    std::vector<float> out(static_cast<size_t>(at(seconds)), 0.0f);
    double phase = 0.0; // continuous across parts, as a voice gliding note to note
    for (size_t i = 0; i < out.size(); ++i)
    {
        const double t = static_cast<double>(i) / rate;
        for (const auto& p : parts)
        {
            if (t < p.from || t >= p.to)
                continue;
            bool joinedBefore = false, joinedAfter = false;
            for (const auto& q : parts)
            {
                joinedBefore = joinedBefore || q.to == p.from;
                joinedAfter = joinedAfter || q.from == p.to;
            }
            const double edge = std::min(
                {1.0, joinedBefore ? 1.0 : (t - p.from) / 0.01, joinedAfter ? 1.0 : (p.to - t) / 0.01});
            const double cents = p.vibratoCents * std::sin(2.0 * pi * p.vibratoHz * (t - p.from));
            phase += 2.0 * pi * hzOf(p.note + cents / 100.0) / rate;
            double v = 0.0;
            for (int k = 1; k <= 6; ++k)
                v += std::sin(k * phase) / k;
            out[i] += static_cast<float>(0.5 * p.level * edge * v);
        }
    }
    return out;
}

struct Heard
{
    bool on = false;
    int note = 0, velocity = 0;
    std::int64_t decided = 0; // when the detector said so (sample)
    std::int64_t sound = 0;   // when the sound it describes was (decided - lateness)
};

// Runs a tracker over the input in 256-sample blocks.
std::vector<Heard>
listen(const std::vector<float>& input, const Settings& settings, VoiceTracker* tracker = nullptr)
{
    VoiceTracker own;
    if (tracker == nullptr)
    {
        own.prepare(rate);
        tracker = &own;
    }
    std::vector<Heard> heard;
    VoiceEvents events;
    constexpr int block = 256;
    for (size_t start = 0; start < input.size(); start += block)
    {
        const int n = static_cast<int>(std::min<size_t>(block, input.size() - start));
        events.clear();
        tracker->process(input.data() + start, nullptr, n, settings, true, events);
        for (const auto& e : events)
        {
            Heard h;
            h.on = e.event.type == engine::MidiEvent::Type::noteOn;
            h.note = e.event.note;
            h.velocity = e.event.velocity;
            h.decided = static_cast<std::int64_t>(start) + e.event.sampleOffset;
            h.sound = h.decided - e.lateness;
            heard.push_back(h);
        }
    }
    return heard;
}

Settings hum()
{
    Settings s;
    s.mode = core::VoiceMode::hum;
    return s;
}

Settings beatbox()
{
    Settings s;
    s.mode = core::VoiceMode::beatbox;
    return s;
}

std::vector<int> notesOn(const std::vector<Heard>& heard)
{
    std::vector<int> notes;
    for (const auto& h : heard)
        if (h.on)
            notes.push_back(h.note);
    return notes;
}

bool near(std::int64_t sample, double seconds, double toleranceSeconds)
{
    return std::abs(sample - at(seconds)) <= at(toleranceSeconds);
}

// Noise for the drum sounds, the same every run.
struct Noise
{
    std::uint32_t state = 0x1234567u;
    float next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state) / 2147483648.0f - 1.0f;
    }
};

enum class Drum
{
    kick,
    snare,
    hat
};

// A beatboxed hit: a "b" kick (a falling thump with a short lip burst), a "pf"
// snare (mid-band noise over a low body) or a "ts" hat (bright hiss).
void addHit(std::vector<float>& out, Drum drum, double when, float level = 0.5f)
{
    Noise noise;
    engine::voice::Section band[2];
    if (drum == Drum::snare)
    {
        band[0].setHighPass(rate, 900.0);
        band[1].setLowPass(rate, 3500.0);
    }
    else if (drum == Drum::hat)
    {
        band[0].setHighPass(rate, 7000.0);
        band[1].setHighPass(rate, 7000.0);
    }
    else
    {
        band[0].setLowPass(rate, 2500.0);
        band[1].setLowPass(rate, 2500.0);
    }
    const auto begin = static_cast<size_t>(at(when));
    double phase = 0.0;
    for (size_t i = begin; i < std::min(out.size(), begin + static_cast<size_t>(at(0.15))); ++i)
    {
        const double t = static_cast<double>(i - begin) / rate;
        const float n = band[1].process(band[0].process(noise.next()));
        float v = 0.0f;
        switch (drum)
        {
            case Drum::kick:
                phase += 2.0 * pi * (55.0 + 90.0 * std::exp(-t / 0.02)) / rate;
                v = static_cast<float>(std::sin(phase) * std::exp(-t / 0.05)) +
                    0.15f * n * static_cast<float>(std::exp(-t / 0.004));
                break;
            case Drum::snare:
                phase += 2.0 * pi * 190.0 / rate;
                v = 1.6f * n * static_cast<float>(std::exp(-t / 0.04)) +
                    0.15f * static_cast<float>(std::sin(phase) * std::exp(-t / 0.02));
                break;
            case Drum::hat:
                v = 2.0f * n * static_cast<float>(std::exp(-t / 0.03));
                break;
        }
        out[i] += level * v;
    }
}

} // namespace

TEST_CASE("A pitch lands on the nearest note, or the nearest one in the key", "[engine][voice]")
{
    using engine::voice::snapToKey;
    CHECK(snapToKey(60.4f, 0) == 60);
    CHECK(snapToKey(60.6f, 0) == 61);
    core::MusicalKey cMajor{0, core::ScaleKind::major};
    CHECK(snapToKey(61.4f, cMajor.mask()) == 62); // C# is not in C major: D is nearer than C
    CHECK(snapToKey(61.0f, cMajor.mask()) == 60); // a tie goes down
    CHECK(snapToKey(70.6f, cMajor.mask()) == 71);
    CHECK(snapToKey(-3.0f, cMajor.mask()) == 0);
    CHECK(snapToKey(140.0f, 0) == 127);
}

TEST_CASE("The settings come from the track's voice input and the project's key", "[engine][voice]")
{
    core::VoiceInput voice;
    voice.mode = core::VoiceMode::hum;
    voice.sensitivity = 0.0f;
    voice.octave = -1;
    voice.followKey = true;
    const auto keyed = Settings::of(voice, core::MusicalKey{2, core::ScaleKind::minor});
    CHECK(keyed.gateDb == -30.0f);
    CHECK(keyed.octave == -1);
    CHECK(keyed.keyMask == core::MusicalKey{2, core::ScaleKind::minor}.mask());
    CHECK(Settings::of(voice, core::MusicalKey{}).keyMask == 0); // no key set: any note
    voice.followKey = false;
    CHECK(Settings::of(voice, core::MusicalKey{2, core::ScaleKind::minor}).keyMask == 0);
}

TEST_CASE("Humming a steady note plays it from where the voice began until it stops", "[engine][voice]")
{
    const auto input = render({{0.10, 0.60, 57.0}}, 0.9); // A3, 220 Hz
    const auto heard = listen(input, hum());
    REQUIRE(heard.size() == 2);
    CHECK(heard[0].on);
    CHECK(heard[0].note == 57);
    CHECK(heard[0].velocity > 60);
    CHECK(near(heard[0].sound, 0.10, 0.010));
    CHECK(heard[0].decided - heard[0].sound < at(0.050)); // heard live within 50 ms
    CHECK_FALSE(heard[1].on);
    CHECK(heard[1].note == 57);
    CHECK(near(heard[1].sound, 0.60, 0.015));
}

TEST_CASE("Low and high voices are followed across the hummed range", "[engine][voice]")
{
    for (const double note : {38.0, 45.0, 52.0, 67.0, 76.0, 84.0}) // D1 (73 Hz) to C6 (1047 Hz)
    {
        INFO("note " << note);
        const auto heard = listen(render({{0.05, 0.45, note}}, 0.6), hum());
        CHECK(notesOn(heard) == std::vector<int>{static_cast<int>(note)});
    }
}

TEST_CASE("A sung line becomes one note per pitch, each starting where it was sung", "[engine][voice]")
{
    const auto input =
        render({{0.10, 0.35, 57.0}, {0.35, 0.60, 60.0}, {0.60, 0.85, 64.0}, {0.85, 1.10, 62.0}}, 1.3);
    const auto heard = listen(input, hum());
    REQUIRE(notesOn(heard) == std::vector<int>{57, 60, 64, 62});
    // Each change ends the old note where the new one starts.
    REQUIRE(heard.size() == 8);
    const double changes[] = {0.10, 0.35, 0.60, 0.85};
    for (int i = 0; i < 4; ++i)
    {
        INFO("note " << i << " sounds at "
                     << 1000.0 * static_cast<double>(heard[static_cast<size_t>(2 * i)].sound) / rate
                     << " ms");
        CHECK(heard[static_cast<size_t>(2 * i)].on);
        CHECK(near(heard[static_cast<size_t>(2 * i)].sound, changes[i], 0.010));
        if (i > 0)
            CHECK(heard[static_cast<size_t>(2 * i - 1)].sound == heard[static_cast<size_t>(2 * i)].sound);
    }
    CHECK(near(heard.back().sound, 1.10, 0.015));
}

TEST_CASE("Vibrato and a voice a little off the note stay one note", "[engine][voice]")
{
    Hum wobbly{0.05, 1.0, 60.2}; // 20 cents sharp, with 30 cents of vibrato
    wobbly.vibratoCents = 30.0;
    const auto heard = listen(render({wobbly}, 1.2), hum());
    CHECK(notesOn(heard) == std::vector<int>{60});
}

TEST_CASE("Repeated syllables on one pitch make one note each", "[engine][voice]")
{
    SECTION("with silence between them")
    {
        const auto input = render({{0.05, 0.20, 62.0}, {0.25, 0.40, 62.0}, {0.45, 0.60, 62.0}}, 0.8);
        CHECK(notesOn(listen(input, hum())) == std::vector<int>{62, 62, 62});
    }
    SECTION("with only a dip between them (\"da da da\")")
    {
        // The voice drops 26 dB for 30 ms between syllables but stays over the gate.
        std::vector<Hum> parts;
        for (int i = 0; i < 3; ++i)
        {
            const double start = 0.05 + 0.18 * i;
            parts.push_back({start, start + 0.15, 62.0});
            parts.push_back({start + 0.15, start + 0.18, 62.0, 0.01f});
        }
        const auto heard = listen(render(parts, 0.8), hum());
        CHECK(notesOn(heard) == std::vector<int>{62, 62, 62});
    }
}

TEST_CASE("Silence, noise and a voice under the gate play nothing", "[engine][voice]")
{
    CHECK(listen(std::vector<float>(static_cast<size_t>(at(1.0)), 0.0f), hum()).empty());

    Noise noise;
    std::vector<float> hiss(static_cast<size_t>(at(1.0)));
    for (auto& v : hiss)
        v = 0.1f * noise.next();
    CHECK(notesOn(listen(hiss, hum())).empty());

    // About -58 dBFS: under the default gate (-45), over the most sensitive one (-60).
    const auto quiet = render({{0.05, 0.5, 60.0, 0.003f}}, 0.6);
    CHECK(listen(quiet, hum()).empty());
    core::VoiceInput sensitive;
    sensitive.mode = core::VoiceMode::hum;
    sensitive.sensitivity = 1.0f;
    CHECK(notesOn(listen(quiet, Settings::of(sensitive, {}))) == std::vector<int>{60});
}

TEST_CASE("Hummed notes move by octaves and land in the key", "[engine][voice]")
{
    auto s = hum();
    s.octave = 1;
    s.keyMask = core::MusicalKey{0, core::ScaleKind::major}.mask();
    // C#3 sung 40 cents sharp: an octave up and into C major it is D4.
    CHECK(notesOn(listen(render({{0.05, 0.5, 61.4}}, 0.6), s)) == std::vector<int>{74});
    s.octave = -2;
    s.keyMask = 0;
    CHECK(notesOn(listen(render({{0.05, 0.5, 64.0}}, 0.6), s)) == std::vector<int>{40});
}

TEST_CASE("Beatboxed kicks, snares and hats play the drum notes where they were hit",
          "[engine][voice][beatbox]")
{
    std::vector<float> input(static_cast<size_t>(at(1.5)), 0.0f);
    const std::vector<std::pair<Drum, double>> pattern = {{Drum::kick, 0.10},
                                                          {Drum::hat, 0.30},
                                                          {Drum::snare, 0.50},
                                                          {Drum::hat, 0.70},
                                                          {Drum::kick, 0.90},
                                                          {Drum::kick, 1.05},
                                                          {Drum::snare, 1.25}};
    for (const auto& [drum, when] : pattern)
        addHit(input, drum, when);
    const auto heard = listen(input, beatbox());
    REQUIRE(notesOn(heard) == std::vector<int>{36, 42, 38, 42, 36, 36, 38});
    size_t hit = 0;
    for (const auto& h : heard)
    {
        if (!h.on)
            continue;
        INFO("hit " << hit);
        CHECK(near(h.sound, pattern[hit].second, 0.003));
        CHECK(h.decided - h.sound <= at(0.025)); // judged on 20 ms
        ++hit;
    }
    // Each hit is a short note.
    for (size_t i = 0; i + 1 < heard.size(); ++i)
        if (heard[i].on)
        {
            REQUIRE_FALSE(heard[i + 1].on);
            CHECK(heard[i + 1].sound - heard[i].sound == at(BeatboxDetector::lengthSeconds));
        }
}

TEST_CASE("Beatbox notes follow the track's drum notes and louder hits play harder",
          "[engine][voice][beatbox]")
{
    std::vector<float> input(static_cast<size_t>(at(0.8)), 0.0f);
    addHit(input, Drum::kick, 0.1, 0.1f);
    addHit(input, Drum::kick, 0.4, 0.8f);
    auto s = beatbox();
    s.kickNote = 35;
    const auto heard = listen(input, s);
    REQUIRE(notesOn(heard) == std::vector<int>{35, 35});
    CHECK(heard[0].velocity < heard[2].velocity);
}

TEST_CASE("A hit is judged by where its power is and how fast it crosses zero", "[engine][voice][beatbox]")
{
    using Sound = BeatboxDetector::Sound;
    CHECK(BeatboxDetector::classify(0.6f, 0.0f, 300.0f) == Sound::kick);
    CHECK(BeatboxDetector::classify(0.1f, 0.0f, 400.0f) ==
          Sound::kick); // a low thump with little under 150 Hz
    CHECK(BeatboxDetector::classify(0.05f, 0.7f, 15000.0f) == Sound::hat);
    CHECK(BeatboxDetector::classify(0.05f, 0.1f, 4000.0f) == Sound::snare);
}

TEST_CASE("A tracker that stops listening, or changes mode, ends its note at once", "[engine][voice]")
{
    VoiceTracker tracker;
    tracker.prepare(rate);
    const auto input = render({{0.0, 1.0, 60.0}}, 0.3);
    const auto heard = listen(input, hum(), &tracker);
    REQUIRE(notesOn(heard) == std::vector<int>{60});
    CHECK(tracker.soundingNote() == 60);

    VoiceEvents events;
    tracker.process(input.data(), nullptr, 64, hum(), false, events);
    REQUIRE(events.size() == 1);
    CHECK(events[0].event.type == engine::MidiEvent::Type::noteOff);
    CHECK(events[0].event.note == 60);
    CHECK(events[0].event.sampleOffset == 0);
    events.clear();
    tracker.process(input.data(), nullptr, 64, hum(), false, events);
    CHECK(events.empty());

    // Sounding again, then switched to beatbox: the hummed note ends.
    listen(input, hum(), &tracker);
    CHECK(tracker.soundingNote() == 60);
    events.clear();
    tracker.process(input.data(), nullptr, 64, beatbox(), true, events);
    REQUIRE(events.size() >= 1);
    CHECK(events[0].event.type == engine::MidiEvent::Type::noteOff);
    CHECK(tracker.soundingNote() == -1);
}

TEST_CASE("A stereo voice input is heard as the mix of its sides", "[engine][voice]")
{
    const auto input = render({{0.05, 0.4, 64.0}}, 0.5);
    const std::vector<float> silent(input.size(), 0.0f);
    VoiceTracker tracker;
    tracker.prepare(rate);
    VoiceEvents events;
    int ons = 0;
    for (size_t start = 0; start < input.size(); start += 128)
    {
        events.clear();
        const int n = static_cast<int>(std::min<size_t>(128, input.size() - start));
        tracker.process(silent.data() + start, input.data() + start, n, hum(), true, events);
        for (const auto& e : events)
            ons += e.event.type == engine::MidiEvent::Type::noteOn && e.event.note == 64 ? 1 : 0;
    }
    CHECK(ons == 1);
}

// ----- through the engine -------------------------------------------------------------------------

namespace
{
class NoMedia final : public engine::MediaLoader
{
public:
    std::shared_ptr<engine::AudioSource> load(const std::string&, double, std::string& error) override
    {
        error = "no media";
        return nullptr;
    }
};

const plugins::BuiltInFactory builtIns;

// A MIDI track (1) humming from input 0 of a one-input device, playing the MIDI output.
struct VoiceHarness
{
    static constexpr int block = 128;
    NoMedia loader;
    engine::AudioEngine engine{loader, builtIns, 0};
    std::vector<float> left = std::vector<float>(block), right = std::vector<float>(block);
    float* outputs[2] = {left.data(), right.data()};
    core::Project project;

    VoiceHarness()
    {
        engine.prepare(rate, block);
        core::Track t;
        t.id = 1;
        t.kind = core::TrackKind::midi;
        t.inputChannel = 0;
        t.voice.mode = core::VoiceMode::hum;
        t.armed = true;
        t.midiOut = true;
        project.tracks.push_back(t);
        project.nextId = 10;
        engine.setProject(project);
    }
    // Feeds the input through the engine block by block; returns the MIDI output's notes on.
    std::vector<engine::MidiOutEvent> run(const std::vector<float>& input)
    {
        std::vector<engine::MidiOutEvent> out;
        for (size_t start = 0; start + block <= input.size(); start += block)
        {
            const float* inputs[1] = {input.data() + start};
            engine.process(inputs, 1, outputs, 2, block);
            engine::MidiOutEvent e;
            while (engine.popMidiOutput(e))
                out.push_back(e);
        }
        return out;
    }
};
} // namespace

TEST_CASE("An armed voice track plays what it hears live, and only its own voice", "[engine][voice]")
{
    VoiceHarness h;
    // A keyboard plays nothing on a voice track.
    h.engine.pushMidiInput({0, engine::MidiEvent::Type::noteOn, 0, 50, 100}, "");
    const auto out = h.run(render({{0.05, 0.4, 60.0}}, 0.6));
    std::vector<int> ons;
    for (const auto& e : out)
        if (e.event.type == engine::MidiEvent::Type::noteOn)
            ons.push_back(e.event.note);
    CHECK(ons == std::vector<int>{60});

    // Disarmed (monitoring automatic), it no longer listens.
    h.project.tracks[0].armed = false;
    h.engine.setProject(h.project);
    CHECK(h.run(render({{0.05, 0.4, 60.0}}, 0.6)).empty());
    // Monitoring on, it listens unarmed.
    h.project.tracks[0].monitor = core::MonitorMode::on;
    h.engine.setProject(h.project);
    CHECK_FALSE(h.run(render({{0.05, 0.4, 60.0}}, 0.6)).empty());
}

TEST_CASE("Recording a voice track places its notes where they were sung", "[engine][voice][record]")
{
    VoiceHarness h;
    auto session = std::make_unique<engine::RecordSession>(rate, 0.5);
    session->addMidiTrack(1, 480); // the input path: 10 ms
    std::string error;
    REQUIRE(h.engine.startRecording(std::move(session), error));
    // The input arrives 10 ms after it was sung: the voice starts at 0.25 s of
    // the timeline, the input carries it at 0.26 s.
    h.run(render({{0.26, 0.76, 64.0}}, 1.0));
    h.engine.stop();
    std::vector<float> silence(VoiceHarness::block, 0.0f);
    while (!h.engine.hasRecordingToCollect())
        h.run(silence);
    auto finished = h.engine.collectRecording();
    REQUIRE(finished.has_value());
    const auto takes =
        engine::buildMidiTakes(finished->session->capturedMidi(), finished->session->takeSpans(), 0);
    REQUIRE(takes.size() == 1);
    REQUIRE(takes[0].clip.notes.size() == 1);
    const auto& note = takes[0].clip.notes[0];
    CHECK(note.note == 64);
    const auto start = takes[0].clip.start + note.start;
    CHECK(near(start, 0.25, 0.012));
    CHECK(near(start + note.length, 0.75, 0.015));
}

TEST_CASE("Each voice track gets its own source and detector, kept across recompiles", "[engine][voice]")
{
    VoiceHarness h;
    const auto* snapshot = h.engine.snapshotForTest();
    REQUIRE(snapshot != nullptr);
    REQUIRE(snapshot->tracks.size() == 1);
    const auto* detector = snapshot->tracks[0].voice;
    REQUIRE(detector != nullptr);
    CHECK(snapshot->tracks[0].midiSource == h.engine.midiSourceIndex(engine::voiceSourceName(1)));
    CHECK(snapshot->tracks[0].voiceSettings.mode == core::VoiceMode::hum);

    h.project.tracks[0].gain = 0.5f;
    h.engine.setProject(h.project);
    CHECK(h.engine.snapshotForTest()->tracks[0].voice == detector);

    // Voice off: the track takes device MIDI again, and keeps the detector only to end its note.
    h.project.tracks[0].voice.mode = core::VoiceMode::off;
    h.engine.setProject(h.project);
    CHECK(h.engine.snapshotForTest()->tracks[0].midiSource == -1);
    CHECK(h.engine.snapshotForTest()->tracks[0].voiceSettings.mode == core::VoiceMode::off);
}

#if defined(NORTHLIGHT_RT_CHECKS)
namespace
{
std::atomic<int> voiceViolations{0};
void countVoiceViolation(const rt::Violation&) noexcept
{
    voiceViolations.fetch_add(1, std::memory_order_relaxed);
}
} // namespace

TEST_CASE("Listening to a voice does not allocate on the audio thread", "[engine][voice][rt]")
{
    VoiceHarness h;
    const auto voice = render({{0.02, 0.3, 60.0}, {0.3, 0.6, 67.0}}, 0.7);
    std::vector<float> drums(voice.size(), 0.0f);
    addHit(drums, Drum::kick, 0.1);
    addHit(drums, Drum::hat, 0.3);
    const auto previous = rt::setViolationHandler(&countVoiceViolation);
    voiceViolations = 0;
    for (const auto mode : {core::VoiceMode::hum, core::VoiceMode::beatbox})
    {
        h.project.tracks[0].voice.mode = mode;
        h.engine.setProject(h.project); // controller thread, allowed to allocate
        const auto& input = mode == core::VoiceMode::hum ? voice : drums;
        for (size_t start = 0; start + VoiceHarness::block <= input.size(); start += VoiceHarness::block)
        {
            const float* inputs[1] = {input.data() + start};
            rt::ScopedRealtimeSection section;
            h.engine.process(inputs, 1, h.outputs, 2, VoiceHarness::block);
        }
        engine::MidiOutEvent e;
        while (h.engine.popMidiOutput(e))
        {
        }
    }
    rt::setViolationHandler(previous);
    CHECK(voiceViolations == 0);
}
#endif

// ----- converting a recording -----------------------------------------------------------------

TEST_CASE("A sung recording converts to its notes, each where it was sung", "[engine][voice][convert]")
{
    const auto input =
        render({{0.10, 0.35, 57.0}, {0.35, 0.60, 60.0}, {0.60, 0.85, 64.0}, {0.85, 1.10, 62.0}}, 1.3);
    const auto notes = engine::voice::transcribe(
        input.data(), nullptr, static_cast<std::int64_t>(input.size()), rate, hum());
    REQUIRE(notes.size() == 4);
    const int pitches[] = {57, 60, 64, 62};
    const double starts[] = {0.10, 0.35, 0.60, 0.85};
    for (size_t i = 0; i < 4; ++i)
    {
        INFO("note " << i);
        CHECK(notes[i].note == pitches[i]);
        CHECK(near(notes[i].start, starts[i], 0.010));
        CHECK(notes[i].id == core::invalidId);
        CHECK(notes[i].velocity > 0);
        if (i > 0)
            CHECK(notes[i - 1].end() == notes[i].start); // legato
    }
    CHECK(near(notes.back().end(), 1.10, 0.015));
}

TEST_CASE("A beatboxed recording converts to drum hits", "[engine][voice][convert]")
{
    std::vector<float> input(static_cast<size_t>(at(1.0)), 0.0f);
    addHit(input, Drum::kick, 0.1);
    addHit(input, Drum::hat, 0.3);
    addHit(input, Drum::snare, 0.5);
    const auto notes = engine::voice::transcribe(
        input.data(), nullptr, static_cast<std::int64_t>(input.size()), rate, beatbox());
    REQUIRE(notes.size() == 3);
    CHECK(notes[0].note == 36);
    CHECK(notes[1].note == 42);
    CHECK(notes[2].note == 38);
    CHECK(near(notes[1].start, 0.3, 0.003));
    CHECK(notes[1].length == at(BeatboxDetector::lengthSeconds));
}

TEST_CASE("A note still sung at the end of a recording ends with it", "[engine][voice][convert]")
{
    const auto input = render({{0.05, 1.0, 60.0}}, 0.5); // cut off mid-note
    const auto notes = engine::voice::transcribe(
        input.data(), nullptr, static_cast<std::int64_t>(input.size()), rate, hum());
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].end() == static_cast<std::int64_t>(input.size()));
}

TEST_CASE("Converting stops when cancelled, and an empty or silent recording has no notes",
          "[engine][voice][convert]")
{
    const auto input = render({{0.05, 0.4, 60.0}}, 0.5);
    std::atomic<bool> cancel{true};
    CHECK(engine::voice::transcribe(
              input.data(), nullptr, static_cast<std::int64_t>(input.size()), rate, hum(), &cancel)
              .empty());
    CHECK(engine::voice::transcribe(nullptr, nullptr, 1000, rate, hum()).empty());
    const std::vector<float> silence(static_cast<size_t>(at(0.5)), 0.0f);
    CHECK(engine::voice::transcribe(
              silence.data(), nullptr, static_cast<std::int64_t>(silence.size()), rate, beatbox())
              .empty());
    CHECK(engine::voice::transcribe(
              input.data(), nullptr, static_cast<std::int64_t>(input.size()), rate, Settings{})
              .empty()); // mode off
}
