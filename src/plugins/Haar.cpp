#include "plugins/Haar.h"

#include "engine/rt/RealtimeGuard.h"
#include "plugins/FeedbackNetwork.h"
#include "plugins/MeteredBuiltIn.h"
#include "plugins/ParamHelpers.h"
#include "plugins/SynthVoices.h"
#include "plugins/dsp/Denormals.h"
#include "plugins/dsp/PolyBlep.h"
#include "plugins/dsp/Random.h"
#include "plugins/dsp/Shapers.h"
#include "plugins/dsp/Smoothing.h"
#include "plugins/dsp/Svf.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

namespace northlight::plugins::haar
{

namespace
{
constexpr float pi = std::numbers::pi_v<float>;
constexpr int controlInterval = 32; // samples between level, pitch and filter updates
constexpr int resonatorCount = 3;
constexpr float stringsGain = 0.36f, subGain = 0.3f, textureGain = 0.22f;
constexpr float waverCents = 25.0f;   // a string's furthest wander at full waver
constexpr float swayOctaves = 2.0f;   // the filter's
constexpr float chokeSeconds = 0.03f; // a stolen voice's fade before its new note starts
constexpr float silent = 1.0e-4f;     // a fade is over here (-80 dB)

// The four strings over the root pair in each tuning: just ratios, so nothing beats
// but what Beat asks for.
struct Ratio
{
    int numerator, denominator;
};
constexpr std::array<std::array<Ratio, stringCount - rootStrings>, tuningCount> tunings{{
    {{{1, 1}, {1, 1}, {1, 1}, {1, 1}}}, // Unison
    {{{1, 2}, {2, 1}, {1, 2}, {4, 1}}}, // Octaves
    {{{3, 2}, {1, 2}, {2, 1}, {3, 1}}}, // Fifth
    {{{4, 3}, {1, 2}, {2, 1}, {8, 3}}}, // Fourth
    {{{6, 5}, {3, 2}, {1, 2}, {2, 1}}}, // Minor
    {{{5, 4}, {3, 2}, {1, 2}, {2, 1}}}, // Major
    {{{3, 2}, {7, 4}, {1, 2}, {2, 1}}}, // Seventh
    {{{2, 1}, {3, 1}, {4, 1}, {5, 1}}}, // Overtones
}};
// The root pair is one beat apart; the others are off it by uneven shares, so their
// beats never line up.
constexpr std::array<float, stringCount> beatOffsets{-0.5f, 0.5f, 0.31f, -0.43f, 0.67f, -0.23f};
// The pair stays near the middle: panned hard apart it would not beat.
constexpr std::array<float, stringCount> pans{-0.35f, 0.35f, -0.85f, 0.85f, 0.55f, -0.55f};

int choiceIndex(float value, int choices) noexcept
{
    return std::clamp(static_cast<int>(std::lround(value)), 0, choices - 1);
}

// sin(2 pi phase) for phase 0..1: its series over a quarter cycle (error under 1e-5).
inline float fastSine(double phase) noexcept
{
    float q = static_cast<float>(phase) - 0.5f;
    if (q > 0.25f)
        q = 0.5f - q;
    else if (q < -0.25f)
        q = -0.5f - q;
    const float x = 2.0f * pi * q, s = x * x;
    return -x * (1.0f + s * (-1.0f / 6.0f + s * (1.0f / 120.0f + s * (-1.0f / 5040.0f + s / 362880.0f))));
}

// A string's wave: a sine that fills out into a saw and then hollows into a square
// (held down, as it is the loudest of the three).
inline float stringWave(double phase, double step, float form) noexcept
{
    if (form < 0.5f)
    {
        const float filled = 2.0f * form;
        return fastSine(phase) * (1.0f - filled) +
               (filled > 0.0f ? filled * dsp::blepSaw(phase, step) : 0.0f);
    }
    const float hollow = 2.0f * form - 1.0f;
    return dsp::blepSaw(phase, step) * (1.0f - hollow) +
           (hollow > 0.0f ? 0.7f * hollow * dsp::blepSquare(phase, step) : 0.0f);
}

// A random curve in -1..1 that never repeats: from one random point to the next over
// about a period (0.6 to 1.4 of it), eased, so it has no corners. The period can change
// on the way.
struct Wander
{
    float from = 0.0f, to = 0.0f, at = 1.0f, length = 1.0f;

    void start(dsp::XorShift32& rng) noexcept
    {
        from = rng.bipolar();
        to = rng.bipolar();
        at = rng.uniform();
        length = 0.6f + 0.8f * rng.uniform();
    }
    float next(dsp::XorShift32& rng, float periods) noexcept
    {
        at += periods / length;
        if (at >= 1.0f)
        {
            from = to;
            to = rng.bipolar();
            at = 0.0f;
            length = 0.6f + 0.8f * rng.uniform();
        }
        return from + (to - from) * at * at * (3.0f - 2.0f * at);
    }
};

// A value stepped towards its next control value across the interval, so nothing zips.
struct Ramp
{
    float value = 0.0f, step = 0.0f;
    void towards(float target) noexcept { step = (target - value) / controlInterval; }
    void set(float target) noexcept
    {
        value = target;
        step = 0.0f;
    }
    float target() const noexcept { return value + step * controlInterval; }
    float next() noexcept { return value += step; }
};

struct StringState
{
    double phase = 0.0, step = 0.0;
    Ramp left, right;
    Wander loudness, pitch;
};

struct Resonator
{
    dsp::Svf filter;
    float g = 0.0f, k = 1.0f;
    Ramp excite; // what a noise sample or a grain is scaled by
    float panL = 0.0f, panR = 0.0f;
    Wander gust;
};

struct Voice
{
    int note = -1;     // the key that plays it (a stolen voice's new one at once)
    int sounding = -1; // the note heard
    std::uint32_t age = 0;
    bool held = false;
    bool choked = false;   // stolen: fading out before `note` starts
    float position = 0.0f; // 0..1 through the rise
    float gain = 0.0f;     // the fade: 1 while held
    float choke = 1.0f;
    float struck = 1.0f, struckNow = 1.0f; // the velocity, and it smoothed
    std::array<StringState, stringCount> strings{};
    double subPhase = 0.0, subStep = 0.0;
    Ramp subAmp;
    Wander swaying;
    Ramp g; // the low-pass's coefficient
    std::array<dsp::Svf, 2> filters{};
    std::array<Resonator, resonatorCount> resonators{};
    double bowPhase = 0.0, bowStep = 0.0;
    float bowGrip = 1.0f;
    Ramp textureAmp;
    bool fresh = true; // its first control update sets the filters instead of sweeping to them

    bool active() const noexcept { return note >= 0; }
};

// Space: long lines (a mean near a tenth of a second), since a drone has no attacks to
// show the gaps between them.
const fdn::Tuning& spaceTuning() noexcept
{
    static const fdn::Tuning t = []
    {
        fdn::Tuning x;
        x.lineMs = {61.3f, 71.9f, 83.7f, 97.1f, 109.3f, 127.9f, 143.3f, 163.1f};
        x.allpassMs = {7.3f, 9.1f, 11.9f, 13.7f, 8.3f, 10.3f, 12.7f, 14.9f};
        x.diffuserLeftMs = {2.1f, 3.7f, 6.1f, 9.7f};
        x.diffuserRightMs = {2.3f, 4.1f, 6.7f, 10.1f};
        x.maxScale = 1.0f;
        x.maxModSeconds = 0.002f;
        x.shimmerWindowSeconds = 0.09f;
        x.bandDecayRatio = 4.0f;
        x.earlyGain = 0.4f;
        x.energyCeiling = 0.5f;
        return x;
    }();
    return t;
}

// Grains a second: rain from a drop now and then, dust from a crackle to a hiss.
float grainRate(int kind, float dense) noexcept
{
    return kind == rain ? 0.7f * std::pow(100.0f, dense) : 8.0f * std::pow(250.0f, dense);
}

class Haar final : public MeteredBuiltIn
{
public:
    Haar() : MeteredBuiltIn(type, haar::parameterInfo(), true) {}

    bool acceptsMidi() const noexcept override { return true; }
    Activity activity;

private:
    void prepareBuiltIn(double sampleRate, int) override
    {
        NORTHLIGHT_ASSERT_NOT_REALTIME("Haar::prepareBuiltIn");
        for (auto& v : voices_)
            v = Voice{};
        age_ = 0;
        rng_ = dsp::XorShift32{seed};
        countdown_ = 0;
        primed_ = false;
        expression_.reset();
        drivePrevious_ = {};
        network_.prepare(spaceTuning(), sampleRate);
        publishSilence();
    }

    float value(int index) const noexcept { return p_[static_cast<size_t>(index)]; }
    float share(int index) const noexcept { return value(index) * 0.01f; } // a percentage, 0..1

    // ----- notes --------------------------------------------------------------------------------

    void startFresh(Voice& v) noexcept
    {
        Voice fresh;
        fresh.note = fresh.sounding = v.note;
        fresh.age = v.age;
        fresh.held = v.held;
        fresh.struck = fresh.struckNow = v.struck;
        fresh.gain = 1.0f;
        v = fresh;
        // Random phases and wanderings: no two notes start alike. The strings start within
        // a fifth of a cycle of each other, or a pair that beats slowly, or not at all,
        // could start cancelled and stay so.
        const double start = rng_.uniform();
        for (auto& s : v.strings)
        {
            s.phase = start + 0.2 * rng_.uniform();
            s.phase -= std::floor(s.phase);
            s.loudness.start(rng_);
            s.pitch.start(rng_);
        }
        v.swaying.start(rng_);
        for (auto& r : v.resonators)
            r.gust.start(rng_);
    }

    void noteOn(int note, int velocityValue) noexcept
    {
        Voice& v = synth::allocateVoice(voices_.data(), voiceCount, note);
        const bool wasActive = v.active();
        const bool same = v.note == note;
        v.age = ++age_;
        v.struck = static_cast<float>(velocityValue) / 127.0f;
        v.held = true;
        v.note = note;
        if (!wasActive)
            startFresh(v);
        else if (!same)
            v.choked = true; // cut off it would click: it fades first
        // The same note again carries on from where it is.
        countdown_ = 0;
    }

    void noteOff(int note) noexcept
    {
        for (auto& v : voices_)
            if (v.note == note)
                v.held = false;
    }

    void handle(const engine::MidiEvent& e) noexcept
    {
        synth::dispatch(
            e,
            expression_,
            [this](int note, int velocityValue) { noteOn(note, velocityValue); },
            [this](int note) { noteOff(note); },
            [this]
            {
                for (auto& v : voices_)
                    v.held = false;
            });
    }

    // ----- once per control interval ------------------------------------------------------------

    // The parameters, each following its knob over about 20 ms.
    void followParameters() noexcept
    {
        const float step = primed_ ? dsp::blockStepForSeconds(0.02f,
                                                              static_cast<float>(sampleRate_),
                                                              static_cast<float>(controlInterval))
                                   : 1.0f;
        for (int i = 0; i < count; ++i)
        {
            auto& p = p_[static_cast<size_t>(i)];
            const float target = parameter(i);
            if (i == tuning || i == octave || i == texture)
                p = target;
            else
                p += (target - p) * step;
        }
    }

    void control() noexcept
    {
        followParameters();
        const double seconds = controlInterval / sampleRate_;
        tuned_ = strings(value(tuning));
        float power = 0.0f;
        for (int i = 0; i < stringCount; ++i)
        {
            const auto n = static_cast<size_t>(i);
            stringGain_[n] = stringLevel(tuned_[n], i, value(balance));
            power += stringGain_[n] * stringGain_[n];
        }
        for (auto& g : stringGain_)
            g *= stringsGain / std::sqrt(power);
        form_ = share(shape);
        filterK_ = 1.0f / (0.6f * std::pow(14.0f, share(resonance)));
        const double octaveRatio = std::exp2(std::round(static_cast<double>(value(octave)))) *
                                   synth::Expression::ratio(expression_.advance(seconds));
        for (auto& v : voices_)
            if (v.active())
                updateVoice(v, octaveRatio, static_cast<float>(seconds));
        updateOutput();
        primed_ = true;
        if (feedback_.watched())
            publishActivity();
    }

    // Moves the note's rise and fade on; false when the voice has ended.
    bool updateEnvelope(Voice& v, float seconds) noexcept
    {
        if (v.gain <= 0.0f || v.choke <= 0.0f)
        {
            // Silent since the last interval ended: free, or the note's that took it.
            if (!v.choked)
            {
                v.note = -1;
                return false;
            }
            startFresh(v);
        }
        if (v.choked)
            v.choke = std::max(0.0f, v.choke - seconds / chokeSeconds);
        if (v.held && !v.choked)
        {
            v.position = std::min(1.0f, v.position + seconds / value(rise));
            // Caught again while fading: back up at the rise's speed.
            v.gain = std::min(1.0f, v.gain + seconds / value(rise));
        }
        else
        {
            v.gain *= std::pow(10.0f, -3.0f * seconds / value(fall)); // 60 dB over the fall
            if (v.gain < silent)
                v.gain = 0.0f;
        }
        v.struckNow += (v.struck - v.struckNow) * std::min(1.0f, seconds / 0.1f);
        return true;
    }

    // How far in string i is, 0..1: they enter in order, each over what the stagger
    // leaves it of the rise.
    float entry(const Voice& v, int i) const noexcept
    {
        const float last = 0.85f * share(stagger);
        const float start = last * static_cast<float>(i) / (stringCount - 1);
        const float x = std::clamp((v.position - start) / (1.0f - last), 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    }

    void updateVoice(Voice& v, double octaveRatio, float seconds) noexcept
    {
        if (!updateEnvelope(v, seconds))
            return;
        const double sr = sampleRate_;
        const float sensitivity = share(velocity);
        const float gain = v.gain * v.choke * (1.0f - sensitivity + sensitivity * v.struckNow);
        const double hz = 440.0 * std::exp2((v.sounding - 69) / 12.0) * octaveRatio;
        const float periods = seconds / value(pace);
        const float spread = share(width);

        for (int i = 0; i < stringCount; ++i)
        {
            const auto n = static_cast<size_t>(i);
            auto& s = v.strings[n];
            const float cents = s.pitch.next(rng_, periods) * share(waver) * waverCents;
            const double stringHz = hz * tuned_[n].ratio() * std::exp2(static_cast<double>(cents) / 1200.0) +
                                    static_cast<double>(value(beat) * tuned_[n].beatOffset);
            s.step = std::clamp(stringHz / sr, 0.0, 0.45);
            // The swell only ever takes away, at full down to nothing.
            const float w = std::clamp(1.4f * s.loudness.next(rng_, periods), -1.0f, 1.0f);
            const float now = entry(v, i) * (1.0f - share(swell) * 0.5f * (1.0f - w));
            // Faded out before it would fold back.
            const float under = std::clamp(static_cast<float>((0.45 - stringHz / sr) / 0.05), 0.0f, 1.0f);
            const float amp = stringGain_[n] * now * gain * under;
            const float pan = tuned_[n].pan * spread;
            s.left.towards(amp * std::sqrt(0.5f * (1.0f - pan)));
            s.right.towards(amp * std::sqrt(0.5f * (1.0f + pan)));
        }
        v.subStep = std::clamp(hz * 0.5 / sr, 0.0, 0.45);
        v.subAmp.towards(share(sub) * subGain * entry(v, 0) * gain);

        const float octaves = share(keyTrack) * static_cast<float>(v.sounding - 60) / 12.0f +
                              share(sway) * swayOctaves * v.swaying.next(rng_, periods);
        const float corner =
            std::clamp(value(cutoff) * std::exp2(octaves), 20.0f, static_cast<float>(sr) * 0.45f);
        const float g = std::tan(pi * corner / static_cast<float>(sr));
        if (v.fresh)
            v.g.set(g);
        v.g.towards(g);
        updateTexture(v, hz, gain, seconds);
        v.fresh = false;
    }

    void updateTexture(Voice& v, double hz, float gain, float seconds) noexcept
    {
        const auto sr = static_cast<float>(sampleRate_);
        const int kind = choiceIndex(value(texture), textureCount);
        const float dense = share(density);
        const float q = 0.7f * std::pow(300.0f, share(focus));
        const float spread = share(width);
        const std::array<double, resonatorCount> ratios{1.0, tuned_[rootStrings].ratio(), 2.0};
        constexpr std::array<float, resonatorCount> places{-0.7f, 0.7f, 0.0f};
        const double up = std::exp2(static_cast<double>(value(height)));
        for (size_t i = 0; i < ratios.size(); ++i)
        {
            auto& r = v.resonators[i];
            const float f = std::min(static_cast<float>(hz * ratios[i] * up), 0.4f * sr);
            r.g = std::tan(pi * f / sr);
            r.k = 1.0f / q;
            r.panL = std::sqrt(0.5f * (1.0f - places[i] * spread));
            r.panR = std::sqrt(0.5f * (1.0f + places[i] * spread));
            const float gust = 0.5f + 0.5f * r.gust.next(rng_, seconds / 1.7f);
            float excite = 0.0f;
            if (kind == wind || kind == bow)
            {
                // White noise through the band-pass, brought to the same power at any
                // pitch and focus.
                excite = std::sqrt(3.0f * sr / (q * pi * f));
                if (kind == wind)
                    excite *= dense + (1.0f - dense) * 1.6f * gust * gust;
            }
            else
            {
                // A grain rings the resonator to the same height at any pitch; where
                // many overlap they add as noise does. A focused one rings for longer, so
                // it is held down and a broad one, a mere tick, is raised.
                const float overlap = grainRate(kind, dense) / resonatorCount * q / (pi * f);
                excite = 1.6f * std::pow(q / 9.0f, -0.3f) / (2.0f * r.g * std::sqrt(1.0f + overlap));
            }
            if (v.fresh)
                r.excite.set(excite);
            r.excite.towards(excite);
        }
        v.bowStep = std::clamp(hz / sampleRate_, 0.0, 0.45);
        v.textureAmp.towards(share(textureLevel) * textureGain * entry(v, 0) * gain);
    }

    // The output stage and the reverb, shared by the voices.
    void updateOutput() noexcept
    {
        const float amount = share(drive);
        const float gain = std::pow(16.0f, amount);
        const float angle = share(mix) * 0.5f * pi;
        const float out = dbToGain(value(level));
        const float decaySeconds = value(decay);
        const std::array<std::pair<Ramp*, float>, 6> targets{{
            {&driveGain_, gain},
            {&driveMakeup_, std::pow(gain, -0.65f)},
            {&driveBlend_, std::min(1.0f, amount * 10.0f)},
            {&dry_, std::cos(angle) * out},
            {&wet_, std::sin(angle) * out},
            // A held note builds up in a long reverb: half of that (in dB) is taken back.
            {&send_, std::min(1.0f, std::pow(2.0f / decaySeconds, 0.25f))},
        }};
        for (const auto& [ramp, target] : targets)
        {
            if (!primed_)
                ramp->set(target); // the first sound after silence
            ramp->towards(target);
        }
        fdn::BlockSettings block;
        block.decaySeconds = decaySeconds;
        block.modSamples = 0.0012f * static_cast<float>(sampleRate_);
        block.dampingHz = value(damping);
        block.lowCutHz = 50.0f;
        block.diffusion = 0.85f;
        block.lfoHz = 0.13f;
        block.pitchRatios.fill(2.0f);
        network_.beginBlock(block);
        const float shimmering = share(shimmer);
        frame_.sweep = block.modSamples;
        frame_.shimmering = shimmering > 1.0e-4f;
        frame_.shimmer = shimmering;
        // Each pass turns a little of the tail up an octave, keeping the power.
        frame_.keep = std::cos(shimmering * 0.7f);
        frame_.shift = std::sin(shimmering * 0.7f);
    }

    void publishSilence() noexcept
    {
        activity.note.store(-1, std::memory_order_relaxed);
        for (auto& l : activity.level)
            l.store(0.0f, std::memory_order_relaxed);
        activity.texture.store(0.0f, std::memory_order_relaxed);
    }

    void publishActivity() noexcept
    {
        const Voice* newest = nullptr;
        for (const auto& v : voices_)
            if (v.active() && (newest == nullptr || v.age > newest->age))
                newest = &v;
        if (newest == nullptr)
        {
            publishSilence();
            return;
        }
        for (size_t i = 0; i < newest->strings.size(); ++i)
        {
            const float l = newest->strings[i].left.target(), r = newest->strings[i].right.target();
            activity.level[i].store(std::min(1.0f, std::sqrt(l * l + r * r) / stringGain_[0]),
                                    std::memory_order_relaxed);
        }
        activity.texture.store(std::min(1.0f, newest->textureAmp.target() / textureGain),
                               std::memory_order_relaxed);
        activity.note.store(newest->sounding, std::memory_order_relaxed);
    }

    // ----- per sample ---------------------------------------------------------------------------

    void renderTexture(Voice& v, int kind, float& left, float& right) noexcept
    {
        std::array<float, resonatorCount> in{};
        if (kind == wind)
        {
            for (auto& x : in)
                x = rng_.bipolar();
        }
        else if (kind == bow)
        {
            // Hair on a string: the noise grips harder through each period and lets go
            // at its end. Sparser, some periods barely catch.
            v.bowPhase += v.bowStep;
            if (v.bowPhase >= 1.0)
            {
                v.bowPhase -= 1.0;
                const bool catches = rng_.uniform() < 0.25f + 0.75f * grainChance_;
                v.bowGrip = catches ? 1.0f : 0.25f * rng_.uniform();
            }
            const auto p = static_cast<float>(v.bowPhase);
            const float grip = 2.2f * p * p * v.bowGrip;
            for (auto& x : in)
                x = rng_.bipolar() * grip;
        }
        else if (rng_.uniform() < grainChance_)
        {
            const auto which = static_cast<size_t>(rng_.bits() >> 8) % in.size();
            const float u = rng_.uniform();
            // Drops differ a little; most dust is tiny and a few specks are loud.
            const float size = kind == rain ? 0.25f + 0.75f * u * u : 0.12f + 2.2f * u * u * u * u;
            in[which] = (rng_.bits() & 0x100u) != 0 ? size : -size;
        }
        float l = 0.0f, r = 0.0f;
        for (size_t i = 0; i < in.size(); ++i)
        {
            auto& res = v.resonators[i];
            float low, band, high;
            res.filter.run(in[i] * res.excite.next(), res.g, res.k, low, band, high);
            l += band * res.panL;
            r += band * res.panR;
        }
        const float a = v.textureAmp.next();
        left += l * a;
        right += r * a;
    }

    void renderVoice(Voice& v, int kind, float& left, float& right) noexcept
    {
        float l = 0.0f, r = 0.0f;
        for (auto& s : v.strings)
        {
            const float x = stringWave(s.phase, s.step, form_);
            l += x * s.left.next();
            r += x * s.right.next();
            s.phase += s.step;
            if (s.phase >= 1.0)
                s.phase -= 1.0;
        }
        const float g = v.g.next();
        float low, band, high;
        v.filters[0].run(l, g, filterK_, low, band, high);
        l = low;
        v.filters[1].run(r, g, filterK_, low, band, high);
        r = low;
        const float s = fastSine(v.subPhase) * v.subAmp.next() * 0.7071f;
        v.subPhase += v.subStep;
        if (v.subPhase >= 1.0)
            v.subPhase -= 1.0;
        left += l + s;
        right += r + s;
        renderTexture(v, kind, left, right);
    }

    // tanh with most of its gain taken back, its aliases held down by ADAA.
    void applyDrive(float& left, float& right) noexcept
    {
        const float gain = driveGain_.next(), makeup = driveMakeup_.next(), blend = driveBlend_.next();
        const std::array<float*, 2> io{&left, &right};
        for (size_t c = 0; c < io.size(); ++c)
        {
            auto& previous = drivePrevious_[c];
            const double x = static_cast<double>(*io[c]) * gain;
            const double f = dsp::logCosh(x);
            if (blend > 1.0e-4f)
            {
                const double y =
                    dsp::adaa1(x, previous.x, f, previous.f, 1.0e-4, [](double at) { return std::tanh(at); });
                *io[c] += (static_cast<float>(y) * makeup - *io[c]) * blend;
            }
            previous = {x, f};
        }
    }

    int activeVoices() const noexcept
    {
        int active = 0;
        for (const auto& v : voices_)
            active += v.active() ? 1 : 0;
        return active;
    }

    void processBuiltIn(float* left, float* right, int numSamples) noexcept override
    {
        size_t next = firstChunkEvent();
        const engine::MidiEventList* events = midi_;
        const bool anyEvents =
            events != nullptr && next < events->size() && inChunk((*events)[next], numSamples);
        if (!anyEvents && activeVoices() == 0 && network_.energy() < 1.0e-14f)
        {
            // Nothing sounds and the reverb has died away: nothing to compute.
            std::fill(left, left + numSamples, 0.0f);
            std::fill(right, right + numSamples, 0.0f);
            countdown_ = 0;
            primed_ = false;
            if (feedback_.watched())
                publishSilence();
            return;
        }
        const int kind = choiceIndex(parameter(texture), textureCount);
        const float dense = parameter(density) * 0.01f;
        grainChance_ =
            kind == rain || kind == dust ? grainRate(kind, dense) / static_cast<float>(sampleRate_) : dense;
        for (int i = 0; i < numSamples; ++i)
        {
            while (events != nullptr && next < events->size() &&
                   std::clamp((*events)[next].sampleOffset - chunkStart_, 0, numSamples) <= i)
                handle((*events)[next++]);
            if (countdown_ <= 0)
            {
                control();
                countdown_ = controlInterval;
            }
            --countdown_;

            float l = 0.0f, r = 0.0f;
            for (auto& v : voices_)
                if (v.active())
                    renderVoice(v, kind, l, r);
            applyDrive(l, r);
            const float send = send_.next();
            float inL = l * send, inR = r * send, tailL = 0.0f, tailR = 0.0f;
            network_.diffuse(inL, inR);
            network_.process(frame_, inL, inR, tailL, tailR);
            const float dry = dry_.next(), wet = wet_.next();
            left[i] = l * dry + tailL * wet;
            right[i] = r * dry + tailR * wet;
        }
        while (events != nullptr && next < events->size() && inChunk((*events)[next], numSamples))
            handle((*events)[next++]);

        if (network_.diverged())
            network_.clear();
        const auto flush = [](dsp::Svf& f)
        {
            f.ic1 = dsp::flush(f.ic1, 1.0e-15f);
            f.ic2 = dsp::flush(f.ic2, 1.0e-15f);
        };
        for (auto& v : voices_)
        {
            for (auto& f : v.filters)
                flush(f);
            for (auto& r : v.resonators)
                flush(r.filter);
        }
        // For the editor: how many voices sound (the frame's "reduction" slot).
        blockReduction_ = static_cast<float>(activeVoices());
    }

    struct DriveState
    {
        double x = 0.0, f = 0.0;
    };
    static constexpr std::uint32_t seed = 0x48414152u;

    std::array<Voice, voiceCount> voices_{};
    std::uint32_t age_ = 0;
    dsp::XorShift32 rng_{seed};
    synth::Expression expression_;
    std::array<float, count> p_{}; // the parameters, following their knobs
    bool primed_ = false;          // p_ and the output stage hold them already
    int countdown_ = 0;
    // Set by control().
    std::array<String, stringCount> tuned_{};
    std::array<float, stringCount> stringGain_{};
    float form_ = 0.5f, filterK_ = 1.0f, grainChance_ = 0.0f;
    Ramp driveGain_, driveMakeup_, driveBlend_, dry_, wet_, send_;
    std::array<DriveState, 2> drivePrevious_{};
    fdn::FeedbackNetwork network_;
    fdn::Frame frame_;
};
} // namespace

std::array<String, stringCount> strings(float tuningChoice) noexcept
{
    const auto& upper = tunings[static_cast<size_t>(choiceIndex(tuningChoice, tuningCount))];
    std::array<String, stringCount> out{};
    for (size_t i = 0; i < out.size(); ++i)
    {
        if (i >= rootStrings)
        {
            out[i].numerator = upper[i - rootStrings].numerator;
            out[i].denominator = upper[i - rootStrings].denominator;
        }
        out[i].beatOffset = beatOffsets[i];
        out[i].pan = pans[i];
    }
    return out;
}

float stringLevel(const String& string, int index, float balancePercent) noexcept
{
    if (index < rootStrings)
        return 1.0f;
    // The higher a string, the quieter, so the top ones colour the drone and do not
    // lead it.
    const float high = std::min(1.0f, static_cast<float>(1.0 / std::sqrt(string.ratio())));
    return std::clamp(balancePercent, 0.0f, 100.0f) * 0.01f * high;
}

const Activity* activity(const engine::InsertProcessor& processor) noexcept
{
    if (const auto* p = dynamic_cast<const Haar*>(&processor))
        return &p->activity;
    return nullptr;
}

std::unique_ptr<engine::InsertProcessor> create()
{
    NORTHLIGHT_ASSERT_NOT_REALTIME("haar::create");
    return std::make_unique<Haar>();
}

std::vector<engine::ParameterInfo> parameterInfo()
{
    std::vector<engine::ParameterInfo> p(count);
    p[tuning] = choice(
        "Tuning", {"Unison", "Octaves", "Fifth", "Fourth", "Minor", "Major", "Seventh", "Overtones"}, 2.0f);
    p[octave] = whole("Octave", "", -3.0f, 2.0f, -1.0f);
    p[balance] = percent("Balance", 55.0f);
    p[beat] = {"Beat", "Hz", 0.0f, 8.0f, 0.4f, false, {}};
    p[shape] = percent("Shape", 45.0f);
    p[sub] = percent("Sub", 30.0f);
    p[width] = percent("Width", 75.0f);
    p[stagger] = percent("Stagger", 50.0f);
    p[texture] = choice("Texture", {"Wind", "Bow", "Rain", "Dust"}, 0.0f);
    p[textureLevel] = percent("Texture level", 30.0f);
    p[density] = percent("Density", 50.0f);
    p[focus] = percent("Focus", 45.0f);
    p[height] = {"Height", "oct", 0.0f, 5.0f, 2.0f, false, {}};
    p[pace] = {"Pace", "s", 1.0f, 120.0f, 16.0f, true, {}};
    p[swell] = percent("Swell", 60.0f);
    p[sway] = percent("Sway", 40.0f);
    p[waver] = percent("Waver", 20.0f);
    p[cutoff] = {"Cutoff", "Hz", 40.0f, 16000.0f, 900.0f, true, {}};
    p[resonance] = percent("Resonance", 15.0f);
    p[keyTrack] = percent("Key track", 50.0f);
    p[drive] = percent("Drive", 25.0f);
    p[rise] = {"Rise", "s", 0.01f, 60.0f, 4.0f, true, {}};
    p[fall] = {"Fall", "s", 0.05f, 60.0f, 6.0f, true, {}};
    p[velocity] = percent("Velocity", 30.0f);
    p[level] = {"Level", "dB", -60.0f, 6.0f, -5.0f, false, {}};
    p[decay] = {"Decay", "s", 1.0f, 60.0f, 12.0f, true, {}};
    p[shimmer] = percent("Shimmer", 15.0f);
    p[damping] = {"Damping", "Hz", 500.0f, 16000.0f, 4500.0f, true, {}};
    p[mix] = percent("Mix", 40.0f);
    return p;
}

const std::vector<EffectPreset>& presets()
{
    static const std::vector<EffectPreset> list = []
    {
        PresetBuilder made(type, parameterInfo());
        made.add("Haar", {});
        // A tanpura's fifth over the tonic, bright and bowed, beating slowly.
        made.add("Standing Stones",
                 {{octave, -2},    {balance, 80},  {beat, 0.22},       {shape, 55},   {sub, 20},
                  {stagger, 75},   {texture, bow}, {textureLevel, 25}, {density, 70}, {focus, 55},
                  {height, 3},     {pace, 24},     {swell, 70},        {sway, 45},    {cutoff, 1100},
                  {resonance, 25}, {drive, 45},    {rise, 8},          {fall, 8},     {decay, 8},
                  {shimmer, 0},    {mix, 30}});
        // A foghorn's floor: almost no highs, and the drive lets small speakers hear it.
        made.add("Deep Water",
                 {{tuning, 1},        {octave, -2},  {balance, 60}, {beat, 0.12},    {shape, 35}, {sub, 80},
                  {textureLevel, 22}, {density, 30}, {focus, 20},   {height, 1},     {pace, 45},  {swell, 75},
                  {sway, 60},         {waver, 15},   {cutoff, 260}, {resonance, 30}, {drive, 50}, {rise, 12},
                  {fall, 14},         {decay, 24},   {shimmer, 0},  {damping, 1800}, {mix, 45}});
        // The strings barely there under ringing drops.
        made.add("Rain on Slate",
                 {{tuning, 3},
                  {balance, 45},
                  {beat, 0.3},
                  {shape, 10},
                  {sub, 15},
                  {texture, rain},
                  {textureLevel, 85},
                  {density, 48},
                  {focus, 72},
                  {height, 3},
                  {pace, 20},
                  {swell, 80},
                  {cutoff, 600},
                  {drive, 10},
                  {rise, 5},
                  {decay, 18},
                  {shimmer, 30},
                  {damping, 7000},
                  {mix, 55}});
        // Overtones rising and sinking one at a time, as in a singing bowl.
        made.add("Singing Wires",
                 {{tuning, 7},  {balance, 100}, {beat, 0.6},    {shape, 0},         {sub, 25},
                  {width, 100}, {stagger, 90},  {texture, bow}, {textureLevel, 35}, {density, 85},
                  {focus, 88},  {height, 3},    {pace, 9},      {swell, 100},       {sway, 0},
                  {waver, 10},  {cutoff, 9000}, {resonance, 0}, {keyTrack, 0},      {drive, 0},
                  {rise, 10},   {level, -8},    {decay, 20},    {shimmer, 20},      {mix, 50}});
        // A shruti box or a small harmonium: steady, reedy, close.
        made.add("Reed Organ",
                 {{balance, 70},   {beat, 1.1},        {shape, 70},   {sub, 10},   {width, 50},
                  {stagger, 20},   {textureLevel, 12}, {density, 90}, {focus, 30}, {height, 3},
                  {pace, 7},       {swell, 25},        {sway, 12},    {waver, 12}, {cutoff, 2200},
                  {resonance, 10}, {drive, 35},        {rise, 0.6},   {fall, 1.2}, {level, 0},
                  {decay, 3},      {shimmer, 0},       {mix, 22}});
        // Old tape in an empty hall.
        made.add("Peat Smoke",
                 {{tuning, 4},     {balance, 65},      {beat, 0.5},   {shape, 60}, {sub, 45},
                  {texture, dust}, {textureLevel, 55}, {density, 55}, {focus, 12}, {height, 4},
                  {pace, 18},      {swell, 65},        {sway, 55},    {waver, 60}, {cutoff, 480},
                  {resonance, 35}, {drive, 70},        {rise, 5},     {fall, 7},   {decay, 9},
                  {shimmer, 0},    {damping, 2600},    {mix, 35}});
        // Nearly all of it in the reverb, climbing.
        made.add("Last Light",
                 {{tuning, 5},  {octave, 0},   {balance, 75},      {beat, 0.45},  {shape, 20}, {sub, 20},
                  {width, 100}, {stagger, 80}, {textureLevel, 35}, {density, 40}, {focus, 78}, {pace, 14},
                  {swell, 85},  {sway, 50},    {cutoff, 1500},     {drive, 0},    {rise, 9},   {fall, 12},
                  {decay, 35},  {shimmer, 60}, {damping, 8000},    {mix, 75}});
        // Iron: a seventh driven until its difference tones growl.
        made.add("Wreck", {{tuning, 6},     {octave, -2},    {balance, 90},      {beat, 2.2},   {shape, 85},
                           {sub, 50},       {texture, bow},  {textureLevel, 60}, {density, 25}, {focus, 35},
                           {pace, 6},       {swell, 70},     {sway, 80},         {waver, 35},   {cutoff, 800},
                           {resonance, 60}, {drive, 100},    {rise, 3},          {fall, 5},     {decay, 14},
                           {shimmer, 0},    {damping, 3000}, {level, -7}});
        return made.done();
    }();
    return list;
}

} // namespace northlight::plugins::haar
