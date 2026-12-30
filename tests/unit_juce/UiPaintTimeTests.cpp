// UI paint-time budgets (docs/ui-performance.md): how long each card and the
// mixer take to paint at 200%, whole and for the repaints a user causes most
// (a hover, a live frame). Timed, so not run by default ([.painttime]); CTest
// runs it as the "ui_paint_time" test (label perf) in a Release build only.

#include "SyntheticSinger.h"
#include "UiPerf.h"
#include "audio/PeakStore.h"
#include "core/Command.h"
#include "engine/AudioSource.h"
#include "engine/Meters.h"
#include "engine/WavFile.h"
#include "engine/pitch/VocalOps.h"
#include "engine/pitch/VocalService.h"
#include "ui/ArrangeView.h"
#include "ui/AudioEditor.h"
#include "ui/MixerView.h"
#include "ui/PianoRoll.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <thread>

using namespace northlight;
using uiperf::CardUnderTest;

namespace
{
// The median of `runs` paints of `c` at `scale`, clipped to `region`, in ms.
double medianPaintMs(juce::Component& c, const juce::RectangleList<int>& region, int runs, float scale = 2.0f)
{
    juce::Image image(juce::Image::ARGB,
                      juce::roundToInt(static_cast<float>(c.getWidth()) * scale),
                      juce::roundToInt(static_cast<float>(c.getHeight()) * scale),
                      true);
    juce::Graphics g(image);
    g.addTransform(juce::AffineTransform::scale(scale));
    const auto once = [&]
    {
        g.saveState();
        g.reduceClipRegion(region);
        c.paintEntireComponent(g, false);
        g.restoreState();
    };
    once(); // caches (a face's art) at this scale
    std::vector<double> ms;
    for (int i = 0; i < runs; ++i)
    {
        const auto t0 = std::chrono::steady_clock::now();
        once();
        ms.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(ms.begin(), ms.end());
    return ms[ms.size() / 2];
}

struct Times
{
    double full = 0.0, hover = 0.0, frame = 0.0;
};

Times timeCard(const std::string& type)
{
    Times out;
    CardUnderTest t(type);
    if (t.card() == nullptr)
        return out;
    auto& card = *t.card();
    out.full = medianPaintMs(card, juce::RectangleList<int>(card.getLocalBounds()), 15);
    // A hover: what entering the busiest-looking knob (the first) repaints.
    const auto knobs = t.knobs();
    if (!knobs.empty())
    {
        auto& rec = t.record();
        knobs.front()->mouseEnter(uiperf::mouseOver(*knobs.front()));
        const auto region = rec.area;
        knobs.front()->mouseExit(uiperf::mouseOver(*knobs.front()));
        out.hover = medianPaintMs(card, region, 31);
    }
    // A live frame: what one display frame repaints.
    {
        auto& rec = t.record();
        t.frame();
        const auto region = rec.area;
        out.frame = region.isEmpty() ? 0.0 : medianPaintMs(card, region, 31);
    }
    return out;
}
} // namespace

TEST_CASE("Every card and the mixer paint within their time budgets", "[.painttime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    std::printf("%-22s %9s %9s %9s   (ms at 200%%, median)\n", "surface", "full", "hover", "frame");
    for (const auto& type : uiperf::builtInTypes())
    {
        const auto t = timeCard(type);
        std::printf("%-22s %9.2f %9.2f %9.2f\n", type.c_str(), t.full, t.hover, t.frame);
        INFO(type);
        CHECK(t.full <= 12.0);
        CHECK(t.hover <= 1.5);
        CHECK(t.frame <= 6.0);
    }

    // The mixer with twelve tracks.
    core::Project project;
    for (int i = 0; i < 12; ++i)
    {
        core::Track track;
        track.name = "Track " + std::to_string(i + 1);
        core::AddTrack(track).apply(project);
    }
    rt::MeterBlock meters;
    ui::MeterReadings readings(meters);
    ui::MixerView mixer(readings, nullptr, nullptr);
    mixer.setBounds(0, 0, 1400, 700);
    mixer.setProject(&project);
    const double full = medianPaintMs(mixer, juce::RectangleList<int>(mixer.getLocalBounds()), 15);
    std::printf("%-22s %9.2f\n", "mixer (12 tracks)", full);
    CHECK(full <= 12.0);
}

namespace
{
// What `move` asks `c` to repaint (a recorder attached as its cached image).
juce::RectangleList<int> repaintsOf(juce::Component& c, const std::function<void()>& move)
{
    auto* recorder = new uiperf::RepaintRecorder();
    recorder->setBounds(c.getLocalBounds());
    c.setCachedComponentImage(recorder);
    move();
    auto area = recorder->area;
    c.setCachedComponentImage(nullptr);
    return area;
}
} // namespace

TEST_CASE("The arrange view and the piano roll paint within their time budgets", "[.painttime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    // Sixteen tracks of twenty clips each.
    core::Project project;
    for (int t = 0; t < 16; ++t)
    {
        core::Track track;
        track.id = static_cast<core::Id>(1 + t);
        track.name = "Track " + std::to_string(t + 1);
        for (int k = 0; k < 20; ++k)
        {
            core::AudioClip clip;
            clip.id = static_cast<core::Id>(1000 + t * 100 + k);
            clip.name = "Clip";
            clip.mediaPath = "missing.wav";
            clip.start = static_cast<core::SamplePosition>(k) * 48000;
            clip.length = 40000;
            track.clips.push_back(clip);
        }
        project.tracks.push_back(track);
    }
    audio::PeakStore peaks;
    ui::ArrangeView arrange(peaks);
    arrange.setSize(1400, 900);
    arrange.setProject(&project);
    arrange.setPlayhead(48000, true, false);
    const double arrangeFull = medianPaintMs(arrange, juce::RectangleList<int>(arrange.getLocalBounds()), 15);
    const auto column = repaintsOf(arrange, [&] { arrange.setPlayhead(48000 + 2400, true, false); });
    const double arrangeFrame = medianPaintMs(arrange, column, 31);
    std::printf("%-22s %9.2f %9s %9.2f\n", "arrange (16x20 clips)", arrangeFull, "", arrangeFrame);
    CHECK(arrangeFull <= 12.0);
    CHECK(arrangeFrame <= 1.0);

    // A clip of 400 notes.
    core::Project midi;
    core::Track track;
    track.id = 1;
    core::MidiClip clip;
    clip.id = 2;
    clip.length = 48000 * 32;
    for (int i = 0; i < 400; ++i)
    {
        core::MidiNote n;
        n.id = static_cast<core::Id>(100 + i);
        n.note = 48 + (i * 7) % 24;
        n.start = static_cast<core::SamplePosition>(i) * 3600;
        n.length = 3000;
        clip.notes.push_back(n);
    }
    track.midiClips.push_back(clip);
    midi.tracks.push_back(track);
    ui::PianoRoll roll;
    roll.setSize(1200, 700);
    roll.setClip(&midi, 1, 2);
    roll.setPlayhead(100);
    const double rollFull = medianPaintMs(roll, juce::RectangleList<int>(roll.getLocalBounds()), 15);
    const auto rollColumn = repaintsOf(roll, [&] { roll.setPlayhead(400); });
    const double rollFrame = medianPaintMs(roll, rollColumn, 31);
    std::printf("%-22s %9.2f %9s %9.2f\n", "piano roll (400 notes)", rollFull, "", rollFrame);
    CHECK(rollFull <= 12.0);
    CHECK(rollFrame <= 1.0);
}

namespace
{
class MemoryLoader final : public engine::MediaLoader
{
public:
    explicit MemoryLoader(const std::vector<float>& audio) : audio_(audio) {}
    std::shared_ptr<engine::AudioSource> load(const std::string&, double sampleRate, std::string&) override
    {
        return std::make_shared<engine::MemoryAudioSource>(std::vector<std::vector<float>>{audio_},
                                                           sampleRate);
    }

private:
    const std::vector<float>& audio_;
};
} // namespace

TEST_CASE("A retimed vocal paints within the time budgets", "[.painttime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    constexpr double rate = 48000.0;
    northlight::testing::Singer singer(rate);
    for (int i = 0; i < 60; ++i) // 30 s
        singer.rest(0.15).vowel(0.35, i % 2 == 0 ? 220.0f : 262.0f, -12.0f);
    const auto audio = singer.audio();
    const auto length = static_cast<std::int64_t>(audio.size());
    const juce::TemporaryFile file(".wav");
    const auto path = file.getFile().getFullPathName().toStdString();
    {
        engine::WavWriter writer;
        REQUIRE(writer.open(path, 1, rate));
        const float* channels[] = {audio.data()};
        REQUIRE(writer.write(channels, static_cast<int>(audio.size())));
        REQUIRE(writer.close());
    }
    MemoryLoader loader(audio);
    engine::VocalService vocal(loader, true);
    const auto analysis = vocal.analysis(path, rate);
    REQUIRE(analysis != nullptr);
    auto edit = analysis->initialEdit();
    REQUIRE(edit.notes.size() == 60);
    for (std::size_t i = 0; i < edit.notes.size(); ++i)
    {
        edit.notes[i].id = static_cast<core::Id>(100 + i);
        edit.notes[i].startShift = edit.notes[i].endShift = 1200; // 25 ms later
    }

    // Sixteen tracks of it in the arrange view, and one in the editor.
    core::Project project;
    for (int t = 0; t < 16; ++t)
    {
        core::Track track;
        track.id = static_cast<core::Id>(1 + t);
        core::AudioClip clip;
        clip.id = static_cast<core::Id>(1000 + t);
        clip.mediaPath = path;
        clip.length = length;
        clip.vocal = edit;
        track.clips.push_back(clip);
        project.tracks.push_back(track);
    }
    audio::PeakStore peaks;
    const auto ready = [&] { return !peaks.viewFor(path, rate, 0, length, 1000.0).empty(); };
    for (int i = 0; i < 1000 && !ready(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(ready());

    ui::ArrangeView arrange(peaks);
    arrange.setSize(1400, 900);
    arrange.setProject(&project);
    const juce::RectangleList<int> view(arrange.getLocalBounds());
    const double retimed = medianPaintMs(arrange, view, 31);
    // Against the same clips as recorded: what following the edits adds.
    auto plain = project;
    for (auto& track : plain.tracks)
        track.clips[0].vocal = {};
    arrange.setProject(&plain);
    const double recorded = medianPaintMs(arrange, view, 31);
    std::printf("%-22s %9.2f   (as recorded %.2f)\n", "arrange (16 retimed)", retimed, recorded);
    CHECK(retimed <= 1.25 * recorded + 1.0);

    // Short clips, and the strip a playhead frame repaints, with their waveforms.
    auto cut = plain;
    for (auto& track : cut.tracks)
    {
        const auto whole = track.clips[0];
        track.clips.clear();
        for (int k = 0; k < 20; ++k)
        {
            auto piece = whole;
            piece.id = whole.id * 1000 + static_cast<core::Id>(k);
            piece.length = length / 20;
            piece.start = piece.sourceOffset = k * piece.length;
            track.clips.push_back(piece);
        }
    }
    const juce::RectangleList<int> strip(juce::Rectangle<int>(700, 0, 3, 900));
    arrange.setProject(&cut);
    const double shortClips = medianPaintMs(arrange, view, 31);
    const double shortStrip = medianPaintMs(arrange, strip, 31);
    std::printf("%-22s %9.2f %9s %9.2f\n", "arrange (16x20 waves)", shortClips, "", shortStrip);
    CHECK(shortStrip <= 1.0);

    ui::AudioEditor editor(peaks, vocal);
    editor.setSize(1200, 500);
    editor.setClip(&project, 1, 1000);
    editor.setMode(ui::AudioEditor::Mode::pitch);
    REQUIRE(editor.analysis() != nullptr);
    const juce::RectangleList<int> whole(editor.getLocalBounds());
    const double pitchFull = medianPaintMs(editor, whole, 15);
    editor.setTool(ui::AudioEditor::Tool::time);
    const double timeFull = medianPaintMs(editor, whole, 15);
    std::printf(
        "%-22s %9.2f\n%-22s %9.2f\n", "editor (60 notes)", pitchFull, "  with the Time tool", timeFull);
    CHECK(pitchFull <= 12.0);
    CHECK(timeFull <= 12.0);
}
