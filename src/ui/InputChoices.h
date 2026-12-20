#pragma once

#include "core/Command.h"
#include "core/Model.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

// A track's audio input menu (screens/arrange.md "Track header", screens/mixer.md):
// "No input", then the stereo input buses set up in Audio Setup, then every enabled
// device channel as a mono input. A bus the track names that the device does not
// offer stays in the menu, marked missing, so the choice is not lost silently.

namespace northlight::ui
{

struct InputChoice
{
    std::string label;  // "Vocals" for a bus, "In 3" for a channel
    std::string detail; // the channels a bus reads ("In 1 + In 2"); empty for a channel
    int channel = -1;   // a mono input: index among the active inputs (callback order)
    std::string bus;    // a stereo input: the bus name
    bool operator==(const InputChoice&) const = default;
};

namespace inputs
{
constexpr int noInputId = 1;
constexpr int firstChoiceId = 2;

inline int missingId(const std::vector<InputChoice>& choices) noexcept
{
    return firstChoiceId + static_cast<int>(choices.size());
}

// Fills `box` for `track` and selects its input.
inline void fill(juce::ComboBox& box, const std::vector<InputChoice>& choices, const core::Track& track)
{
    box.clear(juce::dontSendNotification);
    box.addItem("No input", noInputId);
    int selected = noInputId;
    juce::String tooltip = "Input";
    bool stereoHeading = false, monoHeading = false;
    for (size_t i = 0; i < choices.size(); ++i)
    {
        const auto& choice = choices[i];
        const bool stereo = !choice.bus.empty();
        // Headings only when both kinds are listed; a plain list of channels needs none.
        if (stereo && !stereoHeading)
        {
            box.addSectionHeading("Stereo");
            stereoHeading = true;
        }
        if (!stereo && stereoHeading && !monoHeading)
        {
            box.addSectionHeading("Mono");
            monoHeading = true;
        }
        const int id = firstChoiceId + static_cast<int>(i);
        box.addItem(juce::String::fromUTF8(choice.label.c_str()), id);
        const bool chosen = stereo ? choice.bus == track.inputBus
                                   : track.inputBus.empty() && choice.channel == track.inputChannel;
        if (chosen)
        {
            selected = id;
            if (stereo)
                tooltip = "Input: " + juce::String::fromUTF8(choice.label.c_str()) + " (" +
                          juce::String::fromUTF8(choice.detail.c_str()) + ")";
        }
    }
    if (!track.inputBus.empty() && selected == noInputId)
    {
        box.addItem(juce::String::fromUTF8(track.inputBus.c_str()) + " (missing)", missingId(choices));
        selected = missingId(choices);
        tooltip = "This stereo input is not set up for the current device. Add it in Audio Setup or "
                  "choose another input.";
    }
    box.setSelectedId(selected, juce::dontSendNotification);
    box.setTooltip(tooltip);
}

// The input the box now selects: no input, a channel or a bus; nullopt for the
// missing bus, which is what the track already has.
inline std::optional<InputChoice> selected(const juce::ComboBox& box, const std::vector<InputChoice>& choices)
{
    const int id = box.getSelectedId();
    if (id == noInputId || id == 0)
        return InputChoice{};
    const int index = id - firstChoiceId;
    if (index >= 0 && static_cast<size_t>(index) < choices.size())
        return choices[static_cast<size_t>(index)];
    return std::nullopt;
}
} // namespace inputs

// A MIDI track's input menu (screens/arrange.md "Track header", "Voice input"):
// "All MIDI" and each open MIDI input, then under "Voice" every audio input
// twice, as "Hum · In 1" and "Beatbox · In 1": a voice sung or beatboxed into
// that input plays the track. A device or a bus the track names that is not
// there now stays in the menu, marked, so the choice is not lost silently.
struct MidiInputChoice
{
    std::string device;                           // a MIDI input by name; empty = all of them
    core::VoiceMode voice = core::VoiceMode::off; // hum or beatbox: from the audio input below
    InputChoice audio;                            // the voice's input
    bool operator==(const MidiInputChoice&) const = default;
};

namespace midiInputs
{
constexpr int allId = 1;
constexpr int firstDeviceId = 2;
constexpr int firstHumId = 1000;
constexpr int firstBeatboxId = 2000;
constexpr int missingId = 3000; // the chosen device or voice input, not there now

// "Hum · In 1"
inline juce::String voiceLabel(core::VoiceMode mode, const juce::String& input)
{
    return (mode == core::VoiceMode::beatbox ? juce::String("Beatbox") : juce::String("Hum")) +
           juce::String::fromUTF8(" \xc2\xb7 ") + input;
}

inline void fill(juce::ComboBox& box,
                 const std::vector<std::string>& devices,
                 const std::vector<InputChoice>& choices,
                 const core::Track& track)
{
    box.clear(juce::dontSendNotification);
    const bool voiced = track.voice.active();
    // Headings only when there are voices to set the devices apart from.
    if (!choices.empty())
        box.addSectionHeading("MIDI");
    box.addItem("All MIDI", allId);
    int selected = voiced || !track.midiInput.empty() ? 0 : allId;
    juce::String tooltip = "Input";
    for (size_t i = 0; i < devices.size(); ++i)
    {
        const int id = firstDeviceId + static_cast<int>(i);
        box.addItem(juce::String::fromUTF8(devices[i].c_str()), id);
        if (!voiced && devices[i] == track.midiInput)
            selected = id;
    }
    if (!choices.empty())
    {
        box.addSectionHeading("Voice");
        for (const auto mode : {core::VoiceMode::hum, core::VoiceMode::beatbox})
            for (size_t i = 0; i < choices.size(); ++i)
            {
                const auto& choice = choices[i];
                const int id =
                    (mode == core::VoiceMode::hum ? firstHumId : firstBeatboxId) + static_cast<int>(i);
                const auto label = juce::String::fromUTF8(choice.label.c_str());
                box.addItem(voiceLabel(mode, label), id);
                const bool chosen = !choice.bus.empty()
                                        ? choice.bus == track.inputBus
                                        : track.inputBus.empty() && choice.channel == track.inputChannel;
                if (voiced && track.voice.mode == mode && chosen)
                {
                    selected = id;
                    tooltip = mode == core::VoiceMode::hum
                                  ? "Hum: plays the melody sung into " + label
                                  : "Beatbox: plays kick, snare and hi-hat sounds made into " + label;
                }
            }
    }
    if (selected == 0)
    {
        // What the track names is not there now (a device unplugged, a bus or a
        // channel the device does not offer).
        if (voiced)
        {
            const auto what = !track.inputBus.empty() ? juce::String::fromUTF8(track.inputBus.c_str())
                                                      : juce::String("its input");
            box.addItem(voiceLabel(track.voice.mode, what) + " (missing)", missingId);
            tooltip = "The input this voice listens to is not on the current device. Choose another input, "
                      "or add the stereo input in Audio Setup.";
        }
        else
            box.addItem(juce::String::fromUTF8(track.midiInput.c_str()) + " (absent)", missingId);
        selected = missingId;
    }
    box.setSelectedId(selected, juce::dontSendNotification);
    box.setTooltip(tooltip);
}

// What the box now selects; nullopt for the missing entry, which is what the track already has.
inline std::optional<MidiInputChoice> selected(const juce::ComboBox& box,
                                               const std::vector<std::string>& devices,
                                               const std::vector<InputChoice>& choices)
{
    const int id = box.getSelectedId();
    MidiInputChoice choice;
    if (id == allId || id == 0)
        return choice;
    if (id >= firstDeviceId && static_cast<size_t>(id - firstDeviceId) < devices.size())
    {
        choice.device = devices[static_cast<size_t>(id - firstDeviceId)];
        return choice;
    }
    for (const auto mode : {core::VoiceMode::hum, core::VoiceMode::beatbox})
    {
        const int index = id - (mode == core::VoiceMode::hum ? firstHumId : firstBeatboxId);
        if (index >= 0 && index < firstBeatboxId - firstHumId && static_cast<size_t>(index) < choices.size())
        {
            choice.voice = mode;
            choice.audio = choices[static_cast<size_t>(index)];
            return choice;
        }
    }
    return std::nullopt;
}

// What choosing `choice` for `track` runs: a device turns the voice off (its
// settings are kept for next time); a voice keeps them and listens to its input.
inline std::vector<std::unique_ptr<core::Command>> commandsFor(const core::Track& track,
                                                               const MidiInputChoice& choice)
{
    std::vector<std::unique_ptr<core::Command>> commands;
    auto voice = track.voice;
    if (choice.voice == core::VoiceMode::off)
    {
        if (voice.active())
        {
            voice.mode = core::VoiceMode::off;
            commands.push_back(std::make_unique<core::SetTrackVoiceInput>(
                track.id, voice, track.inputChannel, track.inputBus));
        }
        if (choice.device != track.midiInput)
            commands.push_back(std::make_unique<core::SetTrackMidiInput>(track.id, choice.device));
        return commands;
    }
    voice.mode = choice.voice;
    commands.push_back(
        std::make_unique<core::SetTrackVoiceInput>(track.id, voice, choice.audio.channel, choice.audio.bus));
    return commands;
}
} // namespace midiInputs

} // namespace northlight::ui
