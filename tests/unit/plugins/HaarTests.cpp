// Haar, the drone synth: its strings' ratios and beats, how they enter and move over a
// long note, its textures, and that it stays quiet, finite and allocation-free.
#include "engine/Midi.h"
#include "engine/rt/RealtimeGuard.h"
#include "plugins/BuiltIns.h"
#include "plugins/Haar.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <memory>
#include <numbers>
#include <vector>

using namespace northlight;
namespace ha = plugins::haar;

namespace
{
constexpr double rate = 48000.0;
constexpr int block = 256;
constexpr double twoPi = 2.0 * std::numbers::pi;

struct Stereo
{
    std::vector<float> left, right;
};

// A Haar with nothing on but the root pair, as sines, in tune, at once and for as long as
// the key is held: a test turns on only what it hears.
std::unique_ptr<engine::InsertProcessor> bare(double sampleRate = rate)
{
    auto p = ha::create();
    p->prepare(sampleRate, block);
    for (const int off : {ha::octave,
                          ha::balance,
                          ha::beat,
                          ha::shape,
                          ha::sub,
                          ha::width,
                          ha::stagger,
                          ha::textureLevel,
                          ha::swell,
                          ha::sway,
                          ha::waver,
                          ha::resonance,
                          ha::keyTrack,
                          ha::drive,
                          ha::velocity,
                          ha::level,
                          ha::shimmer,
                          ha::mix})
        p->setParameter(off, 0.0f);
    p->setParameter(ha::cutoff, 16000.0f);
    p->setParameter(ha::rise, 0.01f);
    p->setParameter(ha::fall, 0.05f);
    return p;
}

using Events = std::function<void(int, engine::MidiEventList&)>;

Stereo run(engine::InsertProcessor& p, double seconds, const Events& events = {}, double sampleRate = rate)
{
    Stereo out;
    std::vector<float> l(block), r(block);
    const int blocks = static_cast<int>(seconds * sampleRate / block);
    for (int b = 0; b < blocks; ++b)
    {
        engine::MidiEventList list(64);
        if (events)
            events(b, list);
        p.processMidi(list, l.data(), r.data(), block);
        out.left.insert(out.left.end(), l.begin(), l.end());
        out.right.insert(out.right.end(), r.begin(), r.end());
    }
    return out;
}

Events hold(int note, int velocity = 100)
{
    return [=](int b, engine::MidiEventList& list)
    {
        if (b == 0)
            list.noteOn(0, static_cast<std::uint8_t>(note), static_cast<std::uint8_t>(velocity));
    };
}

// The amplitude at `hz` over [from, from + length), through a Hann window.
double amplitude(const std::vector<float>& x, double hz, size_t from, size_t length)
{
    double re = 0.0, im = 0.0, sum = 0.0;
    for (size_t i = 0; i < length; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos(twoPi * static_cast<double>(i) / static_cast<double>(length));
        const double phase = twoPi * hz * static_cast<double>(i) / rate;
        re += x[from + i] * w * std::cos(phase);
        im -= x[from + i] * w * std::sin(phase);
        sum += w;
    }
    return 2.0 * std::sqrt(re * re + im * im) / sum;
}

double rms(const std::vector<float>& x, size_t from, size_t length)
{
    double sum = 0.0;
    for (size_t i = from; i < from + length; ++i)
        sum += static_cast<double>(x[i]) * x[i];
    return std::sqrt(sum / static_cast<double>(length));
}

#ifdef NORTHLIGHT_RT_CHECKS
std::atomic<int> violations{0};
void countViolation(const rt::Violation&) noexcept
{
    ++violations;
}
#endif

float peak(const std::vector<float>& x, size_t from = 0)
{
    float top = 0.0f;
    for (size_t i = from; i < x.size(); ++i)
        top = std::max(top, std::abs(x[i]));
    return top;
}
} // namespace

TEST_CASE("Haar's root pair beats at the rate Beat gives, whatever the note", "[plugins][haar]")
{
    for (const int note : {36, 60, 84})
    {
        INFO(note);
        auto p = bare();
        p->setParameter(ha::beat, 2.0f);
        const auto out = run(*p, 4.0, hold(note));
        // The loudness over 3 s in 20 ms steps: two sines 2 Hz apart swell twice a
        // second, so a 2 Hz wave runs through it.
        const size_t step = 960;
        std::vector<double> levels;
        for (size_t at = 24000; at + step < out.left.size() && levels.size() < 150; at += step)
            levels.push_back(rms(out.left, at, step));
        const auto [low, high] = std::minmax_element(levels.begin(), levels.end());
        CHECK(*low < 0.35 * *high);
        const auto at = [&](double hz)
        {
            double re = 0.0, im = 0.0;
            for (size_t i = 0; i < levels.size(); ++i)
            {
                re += levels[i] * std::cos(twoPi * hz * static_cast<double>(i) * 0.02);
                im += levels[i] * std::sin(twoPi * hz * static_cast<double>(i) * 0.02);
            }
            return std::hypot(re, im);
        };
        CHECK(at(2.0) > 4.0 * at(1.0));
        CHECK(at(2.0) > 4.0 * at(3.0));
    }
}

TEST_CASE("Haar's tunings are whole-number ratios over a pair on the root", "[plugins][haar]")
{
    for (int t = 0; t < ha::tuningCount; ++t)
    {
        INFO(t);
        const auto strings = ha::strings(static_cast<float>(t));
        for (int i = 0; i < ha::rootStrings; ++i)
            CHECK(strings[static_cast<size_t>(i)].ratio() == 1.0);
        CHECK(strings[1].beatOffset - strings[0].beatOffset == Catch::Approx(1.0f));
        for (const auto& s : strings)
        {
            CHECK(s.ratio() >= 0.5);
            CHECK(s.ratio() <= 5.0);
        }
    }

    // The Fifth: the strings sound at 1/2, 1, 3/2, 2 and 3, and nothing at 5/4.
    auto p = bare();
    p->setParameter(ha::tuning, 2.0f);
    p->setParameter(ha::balance, 100.0f);
    const auto out = run(*p, 3.0, hold(69));
    const auto level = [&](double hz) { return amplitude(out.left, hz, 48000, 65536); };
    for (const double ratio : {0.5, 1.5, 2.0, 3.0})
    {
        INFO(ratio);
        CHECK(level(440.0 * ratio) > 0.01);
    }
    CHECK(level(550.0) < 1.0e-3);
}

TEST_CASE("Haar's strings enter one after another over the rise", "[plugins][haar]")
{
    const auto third = [](float staggered)
    {
        auto p = bare();
        p->setParameter(ha::tuning, 7.0f); // overtones: the last string is the fifth partial
        p->setParameter(ha::balance, 100.0f);
        p->setParameter(ha::rise, 4.0f);
        p->setParameter(ha::stagger, staggered);
        const auto out = run(*p, 6.0, hold(57));
        const auto early = amplitude(out.left, 1100.0, 72000, 24000); // 1.5 to 2 s
        const auto late = amplitude(out.left, 1100.0, 240000, 24000);
        CHECK(late > 0.01);
        return early / late;
    };
    CHECK(third(0.0f) > 0.3);
    CHECK(third(100.0f) < 0.01);
}

TEST_CASE("A long Haar note keeps moving, and at the pace asked for", "[plugins][haar]")
{
    // How much the loudness changes from one half second to the next, over 30 s. Every
    // string makes whole cycles in a half second, so a steady note reads as steady.
    const auto restlessness = [](float swell, float pace)
    {
        auto p = bare();
        p->setParameter(ha::balance, 100.0f);
        p->setParameter(ha::swell, swell);
        p->setParameter(ha::pace, pace);
        const auto out = run(*p, 32.0, hold(57));
        double change = 0.0, last = 0.0;
        int n = 0;
        for (size_t at = 48000; at + 24000 <= out.left.size(); at += 24000, ++n)
        {
            const double now = rms(out.left, at, 24000);
            if (n > 0)
                change += std::abs(now - last);
            last = now;
        }
        return change / n;
    };
    const double still = restlessness(0.0f, 4.0f);
    const double quick = restlessness(100.0f, 2.0f);
    const double slow = restlessness(100.0f, 40.0f);
    CHECK(slow > 4.0 * still);
    CHECK(quick > 3.0 * slow);
}

TEST_CASE("A Haar note with no beating never starts cancelled", "[plugins][haar]")
{
    auto p = bare();
    for (int note = 40; note < 60; ++note)
    {
        INFO(note);
        const auto out = run(*p,
                             0.5,
                             [note](int b, engine::MidiEventList& list)
                             {
                                 if (b == 0)
                                     list.noteOn(0, static_cast<std::uint8_t>(note), 100);
                                 if (b == 60)
                                     list.noteOff(0, static_cast<std::uint8_t>(note));
                             });
        CHECK(rms(out.left, 4800, 9600) > 0.1);
    }
}

TEST_CASE("Haar's textures ring at the note when focused and spread when not", "[plugins][haar]")
{
    // The texture alone, as no knob mutes the strings: what it adds to the same note
    // (the strings and their random start are the same in both).
    const auto textureOf = [](float kind, float focus)
    {
        std::vector<float> added;
        Stereo outs[2];
        for (int on = 0; on < 2; ++on)
        {
            auto p = bare();
            p->setParameter(ha::tuning, 1.0f);
            p->setParameter(ha::texture, kind);
            p->setParameter(ha::textureLevel, on != 0 ? 100.0f : 0.0f);
            p->setParameter(ha::density, 80.0f);
            p->setParameter(ha::focus, focus);
            p->setParameter(ha::height, 2.0f);
            outs[on] = run(*p, 5.0, hold(57));
        }
        for (size_t i = 0; i < outs[0].left.size(); ++i)
            added.push_back(outs[1].left[i] - outs[0].left[i]);
        return added;
    };
    // Power near the first resonator (880 Hz) against an octave and a half over it.
    const auto contrast = [](const std::vector<float>& x)
    {
        double near = 0.0, away = 0.0;
        for (int i = -4; i <= 4; ++i)
        {
            near += std::pow(amplitude(x, 880.0 * (1.0 + 0.002 * i), 48000, 131072), 2.0);
            away += std::pow(amplitude(x, 2500.0 * (1.0 + 0.002 * i), 48000, 131072), 2.0);
        }
        return near / away;
    };
    for (int kind = 0; kind < ha::textureCount; ++kind)
    {
        INFO(kind);
        const auto focused = textureOf(static_cast<float>(kind), 85.0f);
        const auto broad = textureOf(static_cast<float>(kind), 0.0f);
        CHECK(contrast(focused) > 100.0);
        CHECK(contrast(focused) > 10.0 * contrast(broad));
        // Focus changes the colour, not how loud the texture is (within 9 dB).
        const double loud = rms(focused, 48000, 190000), soft = rms(broad, 48000, 190000);
        CHECK(loud > 0.005);
        CHECK(loud / soft > 0.35);
        CHECK(loud / soft < 2.8);
    }
}

TEST_CASE("Haar falls silent after the fall, and its reverb after the decay", "[plugins][haar]")
{
    const auto released = [](float mix)
    {
        auto p = bare();
        p->setParameter(ha::fall, 1.0f);
        p->setParameter(ha::decay, 1.0f);
        p->setParameter(ha::mix, mix);
        run(*p, 1.0, hold(48));
        return run(*p,
                   6.0,
                   [](int b, engine::MidiEventList& list)
                   {
                       if (b == 0)
                           list.noteOff(0, 48);
                   });
    };
    // Dry: 60 dB over the fall, so 30 dB between a fifth of a second and seven tenths.
    const auto dry = released(0.0f);
    CHECK(20.0 * std::log10(rms(dry.left, 9600, 4800) / rms(dry.left, 33600, 4800)) ==
          Catch::Approx(30.0).margin(0.5));
    CHECK(peak(dry.left, 48000 * 2) == 0.0f);
    // With the reverb the tail outlasts the note, then goes too.
    const auto wet = released(50.0f);
    CHECK(peak(wet.left, 48000) > 1.0e-4f);
    CHECK(peak(wet.left, 48000 * 4) < 1.0e-4f);
    CHECK(peak(wet.right, 48000 * 4) < 1.0e-4f);
}

TEST_CASE("Taking a ninth note on Haar fades the oldest instead of cutting it", "[plugins][haar]")
{
    auto p = bare();
    const auto out = run(*p,
                         3.0,
                         [](int b, engine::MidiEventList& list)
                         {
                             if (b == 0)
                                 for (int n = 0; n < ha::voiceCount; ++n)
                                     list.noteOn(0, static_cast<std::uint8_t>(36 + n), 100);
                             if (b == 280)
                                 list.noteOn(0, 45, 100);
                         });
    // The steepest step between samples while it happens is no more than the chord's own.
    const auto steepest = [&](size_t from, size_t to)
    {
        float top = 0.0f;
        for (size_t i = from + 1; i < to; ++i)
            top = std::max(top, std::abs(out.left[i] - out.left[i - 1]));
        return top;
    };
    const size_t at = 280 * block;
    CHECK(steepest(at - 100, at + 4800) < 1.3f * steepest(24000, at - 100));
    // And the new note sounds.
    const double hz = 440.0 * std::exp2((45 - 69) / 12.0);
    CHECK(amplitude(out.left, hz, 96000, 40000) > 0.05);
}

TEST_CASE("Every Haar preset sounds, stays in range and dies away", "[plugins][haar]")
{
    for (const double sampleRate : {44100.0, 96000.0})
        for (const auto& preset : ha::presets())
        {
            INFO(preset.name << " at " << sampleRate);
            auto p = ha::create();
            p->prepare(sampleRate, block);
            for (size_t i = 0; i < preset.values.size(); ++i)
                p->setParameter(static_cast<int>(i), preset.values[i]);
            const auto chord = run(
                *p,
                24.0,
                [](int b, engine::MidiEventList& list)
                {
                    if (b == 0)
                        for (const int n : {48, 55, 60})
                            list.noteOn(0, static_cast<std::uint8_t>(n), 100);
                },
                sampleRate);
            const bool finite =
                std::all_of(chord.left.begin(), chord.left.end(), [](float v) { return std::isfinite(v); });
            CHECK(finite);
            const auto half = chord.left.size() / 2;
            CHECK(rms(chord.left, half, half) > 0.02);
            CHECK(std::max(peak(chord.left), peak(chord.right)) < 1.0f);
            // Both sides carry it.
            const double balance = rms(chord.left, half, half) / rms(chord.right, half, half);
            CHECK(balance > 0.6);
            CHECK(balance < 1.7);
        }
}

#ifdef NORTHLIGHT_RT_CHECKS
TEST_CASE("Haar does not allocate on the audio thread", "[plugins][haar][rt]")
{
    auto p = ha::create();
    p->prepare(rate, block);
    std::vector<float> l(block), r(block);
    engine::MidiEventList on(64), off(64), none(1);
    for (int n = 0; n < 12; ++n)
    {
        on.noteOn(n * 10, static_cast<std::uint8_t>(40 + n), 100);
        off.noteOff(n * 10, static_cast<std::uint8_t>(40 + n));
    }
    violations = 0;
    const auto previous = rt::setViolationHandler(&countViolation);
    {
        rt::ScopedRealtimeSection realtime;
        for (int kind = 0; kind < ha::textureCount; ++kind)
        {
            p->setParameter(ha::texture, static_cast<float>(kind));
            p->processMidi(on, l.data(), r.data(), block);
            for (int b = 0; b < 40; ++b)
                p->processMidi(none, l.data(), r.data(), block);
            p->processMidi(off, l.data(), r.data(), block);
        }
    }
    rt::setViolationHandler(previous);
    CHECK(violations.load() == 0);
}
#endif

TEST_CASE("What Haar's face reads follows the newest note", "[plugins][haar]")
{
    auto p = bare();
    const auto* a = ha::activity(*p);
    REQUIRE(a != nullptr);
    CHECK(a->note.load() == -1);
    p->feedback()->setWatched(true);
    p->setParameter(ha::balance, 100.0f);
    run(*p, 0.5, hold(50));
    CHECK(a->note.load() == 50);
    CHECK(a->level[0].load() == Catch::Approx(1.0f).margin(0.02f));
    CHECK(a->level[5].load() < 1.0f); // the octave over the root, quieter
    CHECK(a->level[5].load() > 0.3f);
    run(*p,
        2.0,
        [](int b, engine::MidiEventList& list)
        {
            if (b == 0)
                list.noteOff(0, 50);
        });
    CHECK(a->note.load() == -1);
    CHECK(a->level[0].load() == 0.0f);
    CHECK(ha::activity(*plugins::BuiltInFactory().create("northlight.nebula")) == nullptr);
}

TEST_CASE("Measure: Haar's presets' levels and cost", "[.measure][haar]")
{
    for (const auto& preset : ha::presets())
    {
        auto p = ha::create();
        p->prepare(rate, block);
        for (size_t i = 0; i < preset.values.size(); ++i)
            p->setParameter(static_cast<int>(i), preset.values[i]);
        const auto begin = std::chrono::steady_clock::now();
        const auto out = run(*p,
                             30.0,
                             [](int b, engine::MidiEventList& list)
                             {
                                 if (b == 0)
                                     for (const int n : {36, 43, 48, 52, 55, 60, 64, 67})
                                         list.noteOn(0, static_cast<std::uint8_t>(n), 100);
                             });
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        auto one = ha::create();
        one->prepare(rate, block);
        for (size_t i = 0; i < preset.values.size(); ++i)
            one->setParameter(static_cast<int>(i), preset.values[i]);
        const auto single = run(*one, 30.0, hold(48));
        std::printf(
            "%-18s one note %6.1f dB rms %5.2f peak | eight %6.1f dB rms %5.2f peak, %4.1f%% of a core\n",
            preset.name.c_str(),
            20.0 * std::log10(rms(single.left, 720000, 700000)),
            static_cast<double>(peak(single.left)),
            20.0 * std::log10(rms(out.left, 720000, 700000)),
            static_cast<double>(peak(out.left)),
            took / 30.0 * 100.0);
    }
}
