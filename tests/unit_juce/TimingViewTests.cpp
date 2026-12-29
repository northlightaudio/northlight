// What reads a vocal clip's media follows its timing edits
// (docs/design/screens/timing-edits.md, "Other readers of the media").

#include "SyntheticSinger.h"
#include "app/ProjectSession.h"
#include "audio/AudioDeviceLayer.h"
#include "audio/PeakStore.h"
#include "core/Command.h"
#include "core/VocalTiming.h"
#include "engine/AudioSource.h"
#include "engine/WavFile.h"
#include "engine/pitch/VocalOps.h"
#include "engine/pitch/VocalService.h"
#include "ui/ArrangeView.h"
#include "ui/AudioEditor.h"
#include "ui/components/NumericField.h"
#include "ui/panels/InspectorPanel.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <thread>

using namespace northlight;

namespace
{
constexpr double rate = 48000.0;
constexpr core::SamplePosition shift = 8192; // whole peak bins, so moved peaks match exactly

class Store final : public audio::AudioSettingsStore
{
public:
    audio::AudioSettings loadAudioSettings() override { return settings_; }
    void saveAudioSettings(const audio::AudioSettings& settings) override { settings_ = settings; }

private:
    audio::AudioSettings settings_;
};

std::vector<float> samplesOf(const engine::AudioSource& source)
{
    std::vector<float> out(static_cast<size_t>(source.lengthSamples()));
    source.read(0, 0, out.data(), static_cast<int>(out.size()));
    return out;
}

// Two words with silence round them, in a file of its own folder; the second is louder.
struct Words
{
    Words()
    {
        folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                     .getChildFile("northlight-timing-tests")
                     .getChildFile(juce::Uuid().toString());
        REQUIRE(folder.createDirectory().wasOk());
        northlight::testing::Singer singer(rate);
        singer.rest(0.4).vowel(0.4, 220.0f, -30.0f).rest(0.6).vowel(0.4, 262.0f, -12.0f).rest(0.7);
        audio = singer.audio();
        path = write("words.wav", audio);
    }
    ~Words() { folder.deleteRecursively(); }

    std::string write(const char* name, const std::vector<float>& samples) const
    {
        const auto file = folder.getChildFile(name).getFullPathName().toStdString();
        engine::WavWriter writer;
        REQUIRE(writer.open(file, 1, rate));
        const float* channels[] = {samples.data()};
        REQUIRE(writer.write(channels, static_cast<int>(samples.size())));
        REQUIRE(writer.close());
        return file;
    }

    // A project with the file as a clip on track 1, clip 2.
    core::Project project(const std::string& file, core::VocalEdit edit = {}) const
    {
        core::Project p;
        core::Track t;
        t.id = 1;
        t.name = "Voice";
        core::AudioClip c;
        c.id = 2;
        c.name = "Words";
        c.mediaPath = file;
        c.length = static_cast<core::SamplePosition>(audio.size());
        c.vocal = std::move(edit);
        t.clips.push_back(c);
        p.tracks.push_back(t);
        p.nextId = 1000;
        return p;
    }

    juce::File folder;
    std::vector<float> audio;
    std::string path;
};

class Loader final : public engine::MediaLoader
{
public:
    explicit Loader(const std::vector<float>& audio) : audio_(audio) {}
    std::shared_ptr<engine::AudioSource> load(const std::string&, double sampleRate, std::string&) override
    {
        return std::make_shared<engine::MemoryAudioSource>(std::vector<std::vector<float>>{audio_},
                                                           sampleRate);
    }

private:
    std::vector<float> audio_;
};

core::VocalEdit editOf(engine::VocalService& vocal, const std::string& path)
{
    const auto analysis = vocal.analysis(path, rate);
    REQUIRE(analysis != nullptr);
    auto edit = analysis->initialEdit();
    REQUIRE(edit.notes.size() == 2);
    edit.notes[0].id = 101;
    edit.notes[1].id = 102;
    core::Id id = 200;
    for (auto& s : edit.segments)
        s.id = id++;
    return edit;
}

// The peaks, and the samples a closer view draws in their place.
void waitForPeaks(audio::PeakStore& peaks, const std::string& path, std::int64_t length)
{
    const auto ready = [&]
    {
        const bool coarse = !peaks.viewFor(path, rate, 0, length, 300.0).empty();
        return peaks.viewFor(path, rate, 0, length, 100.0).hasSamples(0, length) && coarse;
    };
    for (int i = 0; i < 500 && !ready(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(ready());
}

int differentPixels(const juce::Image& a, const juce::Image& b)
{
    int count = 0;
    for (int y = 0; y < a.getHeight(); ++y)
        for (int x = 0; x < a.getWidth(); ++x)
            count += a.getPixelAt(x, y) != b.getPixelAt(x, y);
    return count;
}

juce::MouseEvent mouse(juce::Component& c, juce::Point<int> at, juce::Point<int> down, int modifiers = 0)
{
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                            at.toFloat(),
                            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier | modifiers),
                            1.0f,
                            0.0f,
                            0.0f,
                            0.0f,
                            0.0f,
                            &c,
                            &c,
                            now,
                            down.toFloat(),
                            now,
                            1,
                            at != down);
}
} // namespace

TEST_CASE("Waveforms draw a moved word where it plays", "[ui][vocaltiming]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const Words words;
    Loader loader(words.audio);
    engine::VocalService vocal(loader, true);
    const auto edit = editOf(vocal, "voice");
    auto moved = edit;
    REQUIRE(engine::pitch::moveNotes(moved, rate, {102}, shift) == shift);

    // What the edit sounds like, as a file of its own: both must look the same.
    core::AudioClip clip;
    clip.mediaPath = "voice";
    clip.vocal = moved;
    const auto base =
        std::make_shared<engine::MemoryAudioSource>(std::vector<std::vector<float>>{words.audio}, rate);
    const auto rendered = words.write("moved.wav", samplesOf(*vocal.sourceFor(clip, rate, base)));
    audio::PeakStore peaks;
    const auto length = static_cast<std::int64_t>(words.audio.size());
    waitForPeaks(peaks, words.path, length);
    waitForPeaks(peaks, rendered, length);

    SECTION("in the arrange view")
    {
        ui::ArrangeView view(peaks);
        view.setSize(1200, 300);
        auto project = words.project(words.path, edit);
        view.setProject(&project);
        const auto before = view.createComponentSnapshot(view.getLocalBounds());
        project.tracks[0].clips[0].vocal = moved;
        view.setProject(&project); // as every vocal edit does
        const auto after = view.createComponentSnapshot(view.getLocalBounds());
        auto file = words.project(rendered);
        view.setProject(&file);
        const auto expected = view.createComponentSnapshot(view.getLocalBounds());
        CHECK(differentPixels(before, expected) > 100);
        CHECK(differentPixels(after, expected) == 0);
    }
    SECTION("in the audio editor")
    {
        const auto shown = [&](const core::Project& project)
        {
            ui::AudioEditor editor(peaks, vocal);
            editor.setSize(1000, 300);
            editor.setClip(&project, 1, 2);
            return editor.createComponentSnapshot(editor.getLocalBounds());
        };
        const auto expected = shown(words.project(rendered));
        CHECK(differentPixels(shown(words.project(words.path, edit)), expected) > 100);
        CHECK(differentPixels(shown(words.project(words.path, moved)), expected) == 0);
    }
}

TEST_CASE("The audio editor finds and plays a retimed note where it plays", "[ui][audioeditor][vocaltiming]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const Words words;
    Loader loader(words.audio);
    engine::VocalService vocal(loader, true);
    auto edit = editOf(vocal, "voice");
    constexpr core::SamplePosition late = 28800; // past where the note was recorded
    REQUIRE(engine::pitch::moveNotes(edit, rate, {102}, late) == late);
    const auto note = edit.notes[1];
    REQUIRE(note.length() < late);

    audio::PeakStore peaks;
    ui::AudioEditor editor(peaks, vocal);
    editor.setSize(1000, 500);
    const auto project = words.project("voice", edit);
    editor.setClip(&project, 1, 2);
    editor.setMode(ui::AudioEditor::Mode::pitch);
    REQUIRE(editor.analysis() != nullptr);
    const auto xOf = [&](core::SamplePosition source)
    {
        return ui::AudioEditor::keyboardWidth +
               static_cast<int>((static_cast<double>(source) - editor.firstVisibleSource()) /
                                editor.sourceSamplesPerPixel());
    };
    core::SamplePosition from = 0, to = 0;
    editor.onAudition = [&](core::SamplePosition a, core::SamplePosition b)
    {
        from = a;
        to = b;
    };
    // Clicks down a column of the grid until something is selected.
    const auto clickAt = [&](core::SamplePosition source)
    {
        for (int y = 70; y < 420; y += 4)
        {
            const auto e = mouse(editor, {xOf(source), y}, {xOf(source), y});
            editor.mouseDown(e);
            editor.mouseUp(e);
            if (!editor.selection().empty())
                return true;
        }
        return false;
    };
    const auto middle = (note.start + note.end) / 2;
    CHECK_FALSE(clickAt(middle)); // where it was recorded: silence now
    REQUIRE(clickAt(middle + late));
    CHECK(editor.selection() == std::vector<core::Id>{102});
    CHECK(from == note.start + late);
    CHECK(to == note.end + late);

    // A lasso round where it plays finds it too, and one round the old place does not.
    const auto lasso = [&](core::SamplePosition a, core::SamplePosition b)
    {
        const juce::Point<int> start(xOf(a), 64), end(xOf(b), 420);
        editor.mouseDown(mouse(editor, start, start));
        editor.mouseDrag(mouse(editor, end, start));
        editor.mouseUp(mouse(editor, end, start));
        return editor.selection();
    };
    CHECK(lasso(note.start, note.end).empty());
    CHECK(lasso(note.start + late, note.end + late) == std::vector<core::Id>{102});

    // Splitting where the pointer is cuts the sound under it.
    core::VocalEdit split;
    editor.onEdit = [&](std::vector<std::unique_ptr<core::Command>> commands, const std::string&)
    {
        if (const auto* set = dynamic_cast<const core::SetVocalEdit*>(commands[0].get()))
            split = set->edit();
    };
    editor.setTool(ui::AudioEditor::Tool::split);
    clickAt(middle + late);
    for (int y = 70; y < 420 && split.notes.empty(); y += 4)
        editor.mouseDown(mouse(editor, {xOf(middle + late), y}, {xOf(middle + late), y}));
    REQUIRE(split.notes.size() == 3);
    CHECK(std::abs(split.notes[1].end - middle) < 1000);
}

namespace
{
// The audio editor with the Time tool over the two words, its edits applied to the clip.
struct TimeTool : Words
{
    TimeTool()
    {
        project = Words::project("voice", editOf(vocal, "voice"));
        recorded = edit();
        editor.setSize(1000, 500);
        editor.onEdit = [this](std::vector<std::unique_ptr<core::Command>> commands, const std::string& name)
        {
            for (auto& c : commands)
                c->apply(project);
            names.push_back(name);
            editor.setClip(&project, 1, 2);
        };
        editor.setClip(&project, 1, 2);
        editor.setMode(ui::AudioEditor::Mode::pitch);
        editor.setTool(ui::AudioEditor::Tool::time);
        editor.setSnap(false, 4);
        REQUIRE(editor.analysis() != nullptr);
    }
    core::AudioClip& clip() { return project.tracks[0].clips[0]; }
    core::VocalEdit& edit() { return clip().vocal; }
    int xOf(core::SamplePosition source) const
    {
        return ui::AudioEditor::keyboardWidth +
               static_cast<int>(std::lround((static_cast<double>(source) - editor.firstVisibleSource()) /
                                            editor.sourceSamplesPerPixel()));
    }
    // A row the note can be clicked on, where its middle plays.
    int rowOf(size_t index)
    {
        const auto n = edit().notes[index];
        const auto x = xOf((n.start + n.startShift + n.end + n.endShift) / 2);
        int row = 0;
        for (int y = 70; y < 420 && row == 0; y += 4)
        {
            press(juce::KeyPress(juce::KeyPress::escapeKey));
            editor.mouseDown(mouse(editor, {x, y}, {x, y}));
            editor.mouseUp(mouse(editor, {x, y}, {x, y}));
            if (editor.selection() == std::vector<core::Id>{n.id})
                row = y;
        }
        REQUIRE(row > 0);
        return row;
    }
    void drag(juce::Point<int> from, int dx, int dy = 0, int modifiers = 0, bool release = true)
    {
        const auto to = from.translated(dx, dy);
        editor.mouseDown(mouse(editor, from, from, modifiers));
        editor.mouseDrag(mouse(editor, to, from, modifiers));
        if (release)
            editor.mouseUp(mouse(editor, to, from, modifiers));
    }
    bool press(const juce::KeyPress& key) { return editor.keyPressed(key); }
    core::SamplePosition pixels(int count) const
    {
        return static_cast<core::SamplePosition>(std::llround(count * editor.sourceSamplesPerPixel()));
    }

    const juce::ScopedJuceInitialiser_GUI juceInit;
    Loader loader{audio};
    engine::VocalService vocal{loader, true};
    audio::PeakStore peaks;
    core::Project project;
    core::VocalEdit recorded;
    std::vector<std::string> names;
    ui::AudioEditor editor{peaks, vocal};
};
} // namespace

TEST_CASE_METHOD(TimeTool,
                 "The Time tool moves a note and stretches its edges",
                 "[ui][audioeditor][vocaltiming]")
{
    const int y = rowOf(1);
    const auto note = edit().notes[1];
    const int middle = xOf((note.start + note.end) / 2);

    SECTION("by its body, and never in pitch")
    {
        drag({middle, y}, 20, -60);
        CHECK(names == std::vector<std::string>{"Move timing"});
        CHECK(edit().notes[1].startShift == pixels(20));
        CHECK(edit().notes[1].endShift == pixels(20));
        CHECK(edit().notes[1].target == note.target);
        CHECK_FALSE(edit().notes[0].isRetimed());
    }
    SECTION("by its end, whatever is selected")
    {
        editor.selectAll();
        drag({xOf(note.end) - 2, y}, 30);
        CHECK(names == std::vector<std::string>{"Stretch note"});
        CHECK(edit().notes[1].startShift == 0);
        CHECK(edit().notes[1].endShift == pixels(30));
        CHECK_FALSE(edit().notes[0].isRetimed());
        CHECK(editor.selection().size() == 2);
    }
    SECTION("by its start")
    {
        drag({xOf(note.start) + 2, y}, -30);
        CHECK(edit().notes[1].startShift == -pixels(30));
        CHECK(edit().notes[1].endShift == 0);
    }
    SECTION("all the selected ones together")
    {
        editor.selectAll();
        drag({middle, y}, 15);
        CHECK(edit().notes[0].startShift == pixels(15));
        CHECK(edit().notes[1].endShift == pixels(15));
    }
    SECTION("as far as its limits")
    {
        drag({xOf(note.end) - 2, y}, 900);
        const auto length = core::vocaltiming::middleOf(recorded, 1, rate).length();
        CHECK(edit().notes[1].endShift == length);
    }
    SECTION("and a click changes nothing")
    {
        drag({middle, y}, 0);
        drag({middle, y}, 2);
        CHECK(names.empty());
        CHECK(editor.selection() == std::vector<core::Id>{102});
    }
    SECTION("showing where it would play while the drag lasts")
    {
        const auto before = editor.createComponentSnapshot(editor.getLocalBounds());
        drag({middle, y}, 40, 0, 0, false);
        CHECK(names.empty());
        CHECK(differentPixels(before, editor.createComponentSnapshot(editor.getLocalBounds())) > 100);
        editor.onEdit = nullptr; // nothing takes the edit: the view goes back
        editor.mouseUp(mouse(editor, {middle + 40, y}, {middle, y}));
        editor.mouseExit(mouse(editor, {middle, y}, {middle, y}));
        CHECK(differentPixels(before, editor.createComponentSnapshot(editor.getLocalBounds())) == 0);
    }
}

TEST_CASE_METHOD(TimeTool, "The Time tool snaps to the arrange view's grid", "[ui][audioeditor][vocaltiming]")
{
    // The clip starts off the grid and plays at 1.25 times its length: the note's start
    // must land on the beat of the song, not of the clip.
    clip().start = 5000;
    clip().stretch = 1.25;
    clip().length = clip().length * 5 / 4;
    project.tempoBpm = 120.0;
    editor.setClip(&project, 1, 2);
    editor.setSnap(true, 4);
    const int y = rowOf(1);
    const auto note = edit().notes[1];
    const auto plays = [&](core::SamplePosition source)
    { return 5000.0 + static_cast<double>(source) * 1.25; };
    const double beat = 24000.0;
    const double line = std::round(plays(note.start) / beat) * beat;
    const int dx =
        static_cast<int>(std::lround((line - plays(note.start)) / 1.25 / editor.sourceSamplesPerPixel()));
    const juce::Point<int> body(xOf((note.start + note.end) / 2), y);

    drag(body, dx + (dx >= 0 ? 3 : -3)); // 3 px past it
    CHECK(std::abs(plays(note.start + edit().notes[1].startShift) - line) <= 1.0);

    edit() = recorded;
    editor.setClip(&project, 1, 2);
    const int free = dx + (dx >= 0 ? 4 : -4);
    drag(body, free, 0, juce::ModifierKeys::altModifier);
    CHECK(edit().notes[1].startShift == pixels(free));

    // The menu's Snap, from anywhere, and back.
    edit() = recorded;
    editor.setClip(&project, 1, 2);
    editor.snapSelectionToGrid();
    CHECK(names.back() == "Snap timing");
    CHECK(std::abs(plays(note.start + edit().notes[1].startShift) - line) <= 1.0);
    editor.resetSelectionTiming();
    CHECK(names.back() == "Reset timing");
    CHECK(edit() == recorded);
}

TEST_CASE_METHOD(TimeTool,
                 "Alt+Left and Alt+Right move the selected notes in time",
                 "[ui][audioeditor][vocaltiming]")
{
    using KP = juce::KeyPress;
    using M = juce::ModifierKeys;
    CHECK(press(KP('1')));
    CHECK(editor.tool() == ui::AudioEditor::Tool::pitch);
    rowOf(1);
    CHECK(press(KP(KP::rightKey, M::altModifier, 0))); // with any tool
    CHECK(edit().notes[1].startShift == 480);
    CHECK(press(KP(KP::leftKey, M::altModifier | M::shiftModifier, 0)));
    CHECK(edit().notes[1].startShift == 432);
    // As heard: 10 ms of a clip at twice its length are 5 ms of its source.
    clip().stretch = 2.0;
    editor.setClip(&project, 1, 2);
    CHECK(press(KP(KP::leftKey, M::altModifier, 0)));
    CHECK(edit().notes[1].startShift == 192);
    CHECK(press(KP('6')));
    CHECK(editor.tool() == ui::AudioEditor::Tool::time);
}

TEST_CASE_METHOD(TimeTool,
                 "The Inspector types a vocal note's move and length",
                 "[ui][inspector][vocaltiming]")
{
    ui::InspectorPanel inspector(ui::Theme::dark());
    inspector.setSize(300, 700);
    inspector.onCommand = [&](std::unique_ptr<core::Command> c)
    {
        c->apply(project);
        inspector.setProject(&project);
    };
    inspector.setProject(&project);
    inspector.setVocalNotes(1, 2, {102});
    const auto field = [&](const char* tooltip)
    {
        ui::NumericField* found = nullptr;
        for (auto* child : inspector.getChildren())
            if (auto* f = dynamic_cast<ui::NumericField*>(child))
                if (f->isVisible() && f->getTooltip().startsWith(tooltip))
                    found = f;
        REQUIRE(found != nullptr);
        return found;
    };
    auto& moved = *field("How much later");
    auto& length = *field("The note's length");
    CHECK(moved.value() == 0.0);
    CHECK(length.value() == 100.0);
    CHECK(moved.parse("+35") == 35.0);
    CHECK(moved.parse(juce::String::fromUTF8("\xe2\x88\x92"
                                             "20")) == -20.0);

    moved.setValue(35.0, juce::sendNotification);
    CHECK(edit().notes[1].startShift == 35 * 48);
    CHECK(edit().notes[1].endShift == 35 * 48);
    length.setValue(120.0, juce::sendNotification);
    CHECK(edit().notes[1].startShift == 35 * 48);
    CHECK(std::abs(edit().notes[1].endShift - 35 * 48 - edit().notes[1].length() / 5) <= 1);

    // Past a limit: the limit, in the model and in the field, also a second time.
    for (int i = 0; i < 2; ++i)
    {
        length.setValue(400.0, juce::sendNotification);
        CHECK(length.value() < 200.0);
        CHECK(length.value() > 120.0);
    }
}

namespace
{
struct SessionWords : Words
{
    SessionWords()
    {
        session = std::make_unique<ProjectSession>(devices);
        REQUIRE(session->save(folder.getChildFile("song.northlight")).empty());
    }
    ~SessionWords() { session.reset(); }

    void addClip(const std::string& file,
                 core::SamplePosition offset,
                 core::SamplePosition length,
                 core::VocalEdit edit = {})
    {
        core::Track t;
        t.id = 1;
        session->execute(std::make_unique<core::AddTrack>(t));
        core::AudioClip c;
        c.id = 2;
        c.mediaPath = file;
        c.sourceOffset = offset;
        c.length = length;
        c.vocal = std::move(edit);
        session->execute(std::make_unique<core::AddClip>(1, c));
    }
    std::vector<core::MidiNote> convert()
    {
        REQUIRE(session->convertClipToMidi(1, 2, core::VoiceMode::hum));
        for (int i = 0; i < 5000 && session->convertingToMidi(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            session->poll();
        }
        REQUIRE_FALSE(session->convertingToMidi());
        for (const auto& t : session->project().tracks)
            if (!t.midiClips.empty())
                return t.midiClips[0].notes;
        return {};
    }
    static float peakOf(const std::vector<float>& x, size_t from, size_t to)
    {
        float peak = 0.0f;
        for (size_t i = from; i < to; ++i)
            peak = std::max(peak, std::abs(x[i]));
        return peak;
    }

    const juce::ScopedJuceInitialiser_GUI juceInit;
    Store store;
    audio::AudioDeviceLayer devices{store};
    std::unique_ptr<ProjectSession> session;
};
} // namespace

TEST_CASE_METHOD(SessionWords,
                 "Normalise and Convert to MIDI hear a clip's vocal edits",
                 "[app][session][vocaltiming]")
{
    auto& vocal = session->vocal();
    vocal.analysis(path, rate);
    vocal.waitUntilIdle();
    auto edit = editOf(vocal, path);
    REQUIRE(engine::pitch::moveNotes(edit, rate, {102}, -19200) == -19200);
    // 1.39 s: only the quiet word as recorded, both once the loud one moved 0.4 s earlier.
    constexpr core::SamplePosition length = 66720;
    addClip(path, 0, length, edit);

    REQUIRE(session->normaliseClip(1, 2, -1.0f).empty());
    const float loud = peakOf(audio, 0, audio.size());
    const float gain = session->project().tracks[0].clips[0].gain;
    CHECK(std::abs(gain * loud - std::pow(10.0f, -1.0f / 20.0f)) < 0.001f);

    const auto notes = convert();
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].note == 57);
    CHECK(notes[1].note == 60);
    // The second word was sung at 1.4 s and plays at 1.0 s.
    CHECK(std::abs(notes[1].start - 48000) <= 960);
}

TEST_CASE_METHOD(SessionWords,
                 "Normalise and Convert to MIDI hear files long enough to stream",
                 "[app][session][vocaltiming]")
{
    std::vector<float> longer(static_cast<size_t>(31.0 * rate), 0.0f);
    longer.insert(longer.end(), audio.begin(), audio.end());
    const auto file = write("long.wav", longer);
    addClip(file, 31 * 48000, static_cast<core::SamplePosition>(audio.size()));
    CHECK(session->normaliseClip(1, 2, -1.0f).empty());
    CHECK(convert().size() == 2);
}
