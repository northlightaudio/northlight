#pragma once

#include "engine/Insert.h"
#include "plugins/EffectPresets.h"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

// Haar: the drone synth bundled with Northlight (screens/plugins.md 7.4k), for notes
// held for minutes. Each note is six strings tuned in whole-number ratios: a pair on
// the root and four more the tuning names, set apart by a beat rate in Hz (not cents,
// so a low drone beats as slowly as a high one) and entering one after another over
// the rise. Under them a texture, noise or grains ringing three resonators tuned to
// the note: wind, a bow, rain or dust. Nothing repeats: each string's level and
// pitch, the filter and the wind wander on their own random curves, at a pace from a
// second to two minutes. Then a low-pass, drive, and a long reverb with shimmer.
// Eight voices. JUCE-free; real-time safe after prepare().

namespace northlight::plugins::haar
{

inline const std::string type = "northlight.haar";

enum Param
{
    tuning,       // choice: what the four strings over the root pair play
    octave,       // -3..2
    balance,      // %: the four strings against the root pair
    beat,         // Hz: how fast the root pair beats (the others in proportion)
    shape,        // %: sine, through saw (50), to a hollow square (100)
    sub,          // %: a sine an octave under the root
    width,        // %
    stagger,      // %: the strings enter one after another over the rise
    texture,      // choice: Texture
    textureLevel, // %
    density,      // %: steadiness of the wind and the bow, how many grains fall
    focus,        // %: from a broad breath to a ringing pitch
    height,       // octaves above the note
    pace,         // s: about how long each movement takes
    swell,        // %: how far each string's level rises and falls on its own
    sway,         // %: how far the filter wanders
    waver,        // %: how far each string's pitch wanders
    cutoff,       // Hz (for C3)
    resonance,    // %
    keyTrack,     // %: how far the cutoff follows the note
    drive,        // %
    rise,         // s
    fall,         // s
    velocity,     // %
    level,        // dB
    decay,        // s: the reverb's
    shimmer,      // %
    damping,      // Hz
    mix,          // %
    count
};

enum Texture
{
    wind,
    bow,
    rain,
    dust,
    textureCount
};

constexpr int voiceCount = 8;
constexpr int stringCount = 6;
constexpr int rootStrings = 2; // the pair on the root, always heard
constexpr int tuningCount = 8;

struct String
{
    int numerator = 1, denominator = 1; // of the root's frequency
    float beatOffset = 0.0f;            // its detune, in beat rates
    float pan = 0.0f;                   // -1..1 at full width
    double ratio() const noexcept { return static_cast<double>(numerator) / denominator; }
};

// The six strings of a tuning (the parameter's value), the root pair first.
std::array<String, stringCount> strings(float tuningChoice) noexcept;
// Each string's level (the root pair's is 1) for the balance in %.
float stringLevel(const String& string, int index, float balancePercent) noexcept;

// What the editor reads from a live Haar, written once per control interval for the
// newest sounding voice while an editor watches: its note (-1 when none sounds), each
// string's level now (0..1, the root pair at full being 1: its balance, its entry, its
// swell and the note's fade) and the texture's. Null for another processor.
struct Activity
{
    std::atomic<int> note{-1};
    std::array<std::atomic<float>, stringCount> level{};
    std::atomic<float> texture{0.0f};
};
const Activity* activity(const engine::InsertProcessor& processor) noexcept;

std::unique_ptr<engine::InsertProcessor> create();
std::vector<engine::ParameterInfo> parameterInfo();

// The factory sounds, by name: each a full set of parameter values.
const std::vector<EffectPreset>& presets();

} // namespace northlight::plugins::haar
