#include "core/Model.h"
#include "ui/InputChoices.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

using namespace northlight;

namespace
{
std::vector<ui::InputChoice> choices()
{
    return {{"Vocals", "In 1 + In 2", -1, "Vocals"}, {"In 1", {}, 0, {}}, {"In 2", {}, 1, {}}};
}
} // namespace

TEST_CASE("The input menu selects a track's bus or channel and hands back what was picked", "[ui][inputs]")
{
    juce::ComboBox box;
    const auto list = choices();
    core::Track track;

    track.inputBus = "Vocals";
    ui::inputs::fill(box, list, track);
    CHECK(box.getText() == "Vocals");
    CHECK(box.getTooltip().contains("In 1 + In 2"));

    track.inputBus.clear();
    track.inputChannel = 1;
    ui::inputs::fill(box, list, track);
    CHECK(box.getText() == "In 2");

    track.inputChannel = -1;
    ui::inputs::fill(box, list, track);
    CHECK(box.getText() == "No input");
    const auto none = ui::inputs::selected(box, list);
    REQUIRE(none.has_value());
    CHECK(none->channel == -1);
    CHECK(none->bus.empty());

    box.setSelectedId(ui::inputs::firstChoiceId, juce::dontSendNotification);
    const auto bus = ui::inputs::selected(box, list);
    REQUIRE(bus.has_value());
    CHECK(bus->bus == "Vocals");
}

TEST_CASE("A bus the device does not offer stays in the input menu, marked missing", "[ui][inputs]")
{
    juce::ComboBox box;
    const auto list = choices();
    core::Track track;
    track.inputBus = "Drum overheads";
    ui::inputs::fill(box, list, track);
    CHECK(box.getText() == "Drum overheads (missing)");
    CHECK(box.getTooltip().contains("Audio Setup"));
    // Choosing it again changes nothing.
    CHECK_FALSE(ui::inputs::selected(box, list).has_value());
}

TEST_CASE("A MIDI track's input menu lists its devices, then a hum and a beatbox voice per audio input",
          "[ui][inputs][voice]")
{
    juce::ComboBox box;
    const auto list = choices();
    const std::vector<std::string> devices{"Keystation", "Pads"};
    core::Track track;
    track.id = 7;
    track.kind = core::TrackKind::midi;

    ui::midiInputs::fill(box, devices, list, track);
    CHECK(box.getText() == "All MIDI");
    // All MIDI, two devices, then each of the three inputs as a hum and a beatbox.
    CHECK(box.getNumItems() == 3 + 2 * 3);
    CHECK(box.getItemText(3) == juce::String::fromUTF8("Hum \xc2\xb7 Vocals"));
    CHECK(box.getItemText(6) == juce::String::fromUTF8("Beatbox \xc2\xb7 Vocals"));

    track.midiInput = "Pads";
    ui::midiInputs::fill(box, devices, list, track);
    CHECK(box.getText() == "Pads");

    // A hum on In 2.
    track.voice.mode = core::VoiceMode::hum;
    track.inputChannel = 1;
    ui::midiInputs::fill(box, devices, list, track);
    CHECK(box.getText() == juce::String::fromUTF8("Hum \xc2\xb7 In 2"));
    CHECK(box.getTooltip().contains("In 2"));

    // Beatbox chosen on the stereo bus: one command, keeping the voice's settings.
    track.voice.sensitivity = 0.8f;
    box.setSelectedId(ui::midiInputs::firstBeatboxId, juce::dontSendNotification);
    const auto beatbox = ui::midiInputs::selected(box, devices, list);
    REQUIRE(beatbox.has_value());
    CHECK(beatbox->voice == core::VoiceMode::beatbox);
    CHECK(beatbox->audio.bus == "Vocals");
    auto project = core::Project{};
    project.tracks = {track};
    auto commands = ui::midiInputs::commandsFor(track, *beatbox);
    REQUIRE(commands.size() == 1);
    REQUIRE(commands[0]->apply(project));
    CHECK(project.tracks[0].voice.mode == core::VoiceMode::beatbox);
    CHECK(project.tracks[0].voice.sensitivity == 0.8f);
    CHECK(project.tracks[0].inputBus == "Vocals");

    // Back to a keyboard: the voice goes off (its settings kept) and the device is chosen.
    box.setSelectedId(ui::midiInputs::firstDeviceId, juce::dontSendNotification);
    const auto keys = ui::midiInputs::selected(box, devices, list);
    REQUIRE(keys.has_value());
    CHECK(keys->voice == core::VoiceMode::off);
    CHECK(keys->device == "Keystation");
    commands = ui::midiInputs::commandsFor(project.tracks[0], *keys);
    REQUIRE(commands.size() == 2);
    for (auto& c : commands)
        REQUIRE(c->apply(project));
    CHECK_FALSE(project.tracks[0].voice.active());
    CHECK(project.tracks[0].voice.sensitivity == 0.8f);
    CHECK(project.tracks[0].midiInput == "Keystation");
}

TEST_CASE("A voice input the device does not offer stays in the MIDI input menu, marked missing",
          "[ui][inputs][voice]")
{
    juce::ComboBox box;
    const auto list = choices();
    core::Track track;
    track.kind = core::TrackKind::midi;
    track.voice.mode = core::VoiceMode::beatbox;
    track.inputBus = "Drum mic";
    ui::midiInputs::fill(box, {}, list, track);
    CHECK(box.getText() == juce::String::fromUTF8("Beatbox \xc2\xb7 Drum mic (missing)"));
    CHECK_FALSE(ui::midiInputs::selected(box, {}, list).has_value());

    // A device that is gone, likewise.
    track.voice.mode = core::VoiceMode::off;
    track.midiInput = "Old keyboard";
    ui::midiInputs::fill(box, {}, list, track);
    CHECK(box.getText() == "Old keyboard (absent)");
    CHECK_FALSE(ui::midiInputs::selected(box, {}, list).has_value());

    // With no audio inputs there is no voice section, and no headings.
    track.midiInput.clear();
    ui::midiInputs::fill(box, {"Keys"}, {}, track);
    CHECK(box.getNumItems() == 2);
}
