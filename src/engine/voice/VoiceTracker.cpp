#include "engine/voice/VoiceTracker.h"

#include "engine/pitch/Yin.h"
#include "engine/rt/RealtimeGuard.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace northlight::engine::voice
{

namespace
{
namespace yin = pitch::yin;

constexpr double pi = 3.14159265358979323846;
constexpr float yinThreshold = 0.15f, yinFallback = 0.3f;
constexpr double humWindowSeconds = 0.020; // YIN's integration window
constexpr double rumbleHz = 50.0;          // under the lowest hummed note

// Hum: what makes a note.
constexpr int framesToStart = 3;        // frames agreeing on a pitch
constexpr float startSpread = 1.0f;     // within this many semitones of each other
constexpr int framesToMove = 3;         // frames agreeing on a new note
constexpr float moveDistance = 0.75f;   // at least this far from the sounding one
constexpr int framesToEndQuiet = 3;     // under the gate this long ends a note
constexpr int framesToEndUnpitched = 4; // loud but unpitched (a consonant) this long ends it
constexpr int onsetLookBackFrames = 16; // how far a start may reach back to where the sound rose
constexpr float syllableDipDb = 9.0f;   // a fall this far from the peak, then
constexpr float syllableRiseDb = 6.0f;  // a rise this far out of the dip,
constexpr int syllableRiseFrames = 3;   // this quickly, is a new syllable
// The level the follower goes by is the power of the last 16 ms: a single frame
// is shorter than a low voice's period and swings with it.
constexpr int levelFrames = 4;
// After a syllable break the new pitch counts only once YIN's window holds no
// more of the old syllable (about half of it).
constexpr int settleFrames = 4;

// Beatbox.
constexpr double envelopeReleaseSeconds = 0.03; // a peak follower: a low thump's cycles stay one hit
constexpr int onsetLookBack = 8;                // frames the rise is measured against
constexpr float onsetRiseDb = 10.0f;            // over the quietest of them
constexpr float onsetStartDb = 6.0f;            // the hit starts at the first frame this far over it
constexpr double lowSplitHz = 150.0;            // a kick's power is under this
constexpr double highSplitHz = 5000.0;          // a hi-hat's over this

float toDb(float power) noexcept
{
    return 10.0f * std::log10(power + 1.0e-12f);
}

int velocityFor(float peakDb, float gateDb) noexcept
{
    return std::clamp(static_cast<int>(std::lround(50.0f + 2.5f * (peakDb - gateDb))), 1, 127);
}

MidiEvent noteEvent(MidiEvent::Type type, int offset, int note, int velocity) noexcept
{
    return {offset,
            type,
            0,
            static_cast<std::uint8_t>(std::clamp(note, 0, 127)),
            static_cast<std::uint8_t>(std::clamp(velocity, 0, 127))};
}

int laterOf(std::int64_t now, std::int64_t at) noexcept
{
    return static_cast<int>(std::clamp<std::int64_t>(now - at, 0, std::numeric_limits<int>::max()));
}

int powerOfTwoAtLeast(int n) noexcept
{
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

} // namespace

Settings Settings::of(const core::VoiceInput& voice, const core::MusicalKey& key) noexcept
{
    Settings s;
    s.mode = voice.mode;
    s.gateDb = voice.gateDb();
    s.octave = std::clamp(voice.octave, -3, 3);
    s.keyMask = voice.followKey && key.isSet() && key.scale != core::ScaleKind::chromatic ? key.mask() : 0;
    s.kickNote = std::clamp(voice.kickNote, 0, 127);
    s.snareNote = std::clamp(voice.snareNote, 0, 127);
    s.hatNote = std::clamp(voice.hatNote, 0, 127);
    return s;
}

void Section::setLowPass(double sampleRate, double hz, double q) noexcept
{
    const double w = 2.0 * pi * std::min(hz, 0.49 * sampleRate) / sampleRate;
    const double c = std::cos(w), alpha = std::sin(w) / (2.0 * q), a0 = 1.0 + alpha;
    b0 = static_cast<float>((1.0 - c) * 0.5 / a0);
    b1 = static_cast<float>((1.0 - c) / a0);
    b2 = b0;
    a1 = static_cast<float>(-2.0 * c / a0);
    a2 = static_cast<float>((1.0 - alpha) / a0);
}

void Section::setHighPass(double sampleRate, double hz, double q) noexcept
{
    const double w = 2.0 * pi * std::min(hz, 0.49 * sampleRate) / sampleRate;
    const double c = std::cos(w), alpha = std::sin(w) / (2.0 * q), a0 = 1.0 + alpha;
    b0 = static_cast<float>((1.0 + c) * 0.5 / a0);
    b1 = static_cast<float>(-(1.0 + c) / a0);
    b2 = b0;
    a1 = static_cast<float>(-2.0 * c / a0);
    a2 = static_cast<float>((1.0 - alpha) / a0);
}

int snapToKey(float note, std::uint16_t keyMask) noexcept
{
    const auto mask = static_cast<std::uint16_t>(keyMask & 0x0fffu);
    if (mask == 0 || mask == 0x0fffu)
        return std::clamp(static_cast<int>(std::lround(note)), 0, 127);
    const int low = static_cast<int>(std::floor(note)) - 6;
    int best = -1;
    float bestDistance = 1.0e9f;
    for (int n = low; n <= low + 13; ++n)
    {
        if (n < 0 || n > 127 || ((mask >> (n % 12)) & 1u) == 0)
            continue;
        const float distance = std::abs(note - static_cast<float>(n));
        if (distance < bestDistance) // ascending, so a tie keeps the lower
        {
            bestDistance = distance;
            best = n;
        }
    }
    return best >= 0 ? best : std::clamp(static_cast<int>(std::lround(note)), 0, 127);
}

// ----- hum ----------------------------------------------------------------------------------------

void HumDetector::prepare(double sampleRate)
{
    NORTHLIGHT_ASSERT_NOT_REALTIME("HumDetector::prepare");
    sampleRate_ = sampleRate;
    decimation_ = std::max(1, static_cast<int>(std::floor(sampleRate / analysisRate)));
    rate_ = sampleRate / decimation_;
    for (auto& f : antiAlias_)
        f.setLowPass(sampleRate, std::min(5000.0, 0.4 * rate_));
    rumble_.setHighPass(sampleRate, rumbleHz);
    span_ = static_cast<int>(std::lround(humWindowSeconds * rate_));
    tauMin_ = std::max(2, static_cast<int>(std::floor(rate_ / highestHz)));
    tauMax_ = static_cast<int>(std::ceil(rate_ / lowestHz));
    windowSize_ = span_ + tauMax_ + 2;
    const int ringSize = powerOfTwoAtLeast(2 * windowSize_);
    ring_.assign(static_cast<size_t>(ringSize), 0.0f);
    ringMask_ = ringSize - 1;
    window_.assign(static_cast<size_t>(windowSize_), 0.0f);
    diff_.assign(static_cast<size_t>(tauMax_ + 2), 0.0f);
    normalised_.assign(static_cast<size_t>(tauMax_ + 2), 0.0f);
    frameSamples_ = std::max(1, static_cast<int>(std::lround(frameSeconds * sampleRate)));
    // YIN names the new pitch once it fills about half the window it compares
    // (the integration span and a typical voice's lag), and the median of three
    // frames takes one more frame to follow.
    pitchLag_ = static_cast<std::int64_t>((span_ + tauMax_ / 3) / 2) * decimation_ + frameSamples_;
    reset();
}

void HumDetector::reset() noexcept
{
    for (auto& f : antiAlias_)
        f.reset();
    rumble_.reset();
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    written_ = 0;
    phase_ = frameCount_ = 0;
    clock_ = frame_ = 0;
    framePower_ = 0.0f;
    levels_.fill(-120.0f);
    recent_.fill(0.0f);
    voicedRun_ = 0;
    firstVoicedFrame_ = 0;
    note_ = -1;
    velocity_ = 0;
    candidate_ = -1;
    candidateRun_ = 0;
    candidateFrame_ = 0;
    quietRun_ = unpitchedRun_ = 0;
    quietFrame_ = unpitchedFrame_ = 0;
    peakDb_ = dipDb_ = -120.0f;
    dipFrame_ = 0;
    lastEvent_ = 0;
    syllableStart_ = -1;
    settleUntil_ = 0;
}

void HumDetector::push(float x, int offset, const Settings& settings, VoiceEvents& out) noexcept
{
    const float r = rumble_.process(x);
    framePower_ += r * r;
    const float a = antiAlias_[1].process(antiAlias_[0].process(r));
    if (++phase_ >= decimation_)
    {
        phase_ = 0;
        ring_[static_cast<size_t>(written_ & ringMask_)] = a;
        ++written_;
    }
    ++clock_;
    if (++frameCount_ < frameSamples_)
        return;
    frameCount_ = 0;
    ++frame_;
    levels_[static_cast<size_t>(frame_ % historySize)] =
        toDb(framePower_ / static_cast<float>(frameSamples_));
    framePower_ = 0.0f;
    analyseFrame(offset, settings, out);
}

bool HumDetector::detectPitch(float& note) noexcept
{
    if (written_ < windowSize_)
        return false;
    // Newest first: YIN compares the first span + lag samples of its window, so
    // reversed (which changes nothing else) every lag compares the latest audio.
    for (int i = 0; i < windowSize_; ++i)
        window_[static_cast<size_t>(i)] = ring_[static_cast<size_t>((written_ - 1 - i) & ringMask_)];
    yin::difference(window_.data(), span_, 1, tauMax_ + 1, diff_.data());
    float clarity = 0.0f;
    const float period =
        yin::pick(diff_.data(), normalised_.data(), tauMin_, tauMax_, yinThreshold, yinFallback, &clarity);
    if (!(period > 0.0f))
        return false;
    const double hz = rate_ / period;
    if (hz < lowestHz || hz > highestHz)
        return false;
    note = static_cast<float>(69.0 + 12.0 * std::log2(hz / 440.0));
    return true;
}

void HumDetector::noteOn(int note, int velocity, std::int64_t at, int offset, VoiceEvents& out) noexcept
{
    note = std::clamp(note, 0, 127);
    out.push({noteEvent(MidiEvent::Type::noteOn, offset, note, velocity), laterOf(clock_ - 1, at)});
    note_ = note;
    velocity_ = velocity;
    lastEvent_ = at;
    candidate_ = -1;
    candidateRun_ = 0;
}

void HumDetector::noteOff(std::int64_t at, int offset, VoiceEvents& out) noexcept
{
    if (note_ < 0)
        return;
    at = std::max(at, lastEvent_);
    out.push({noteEvent(MidiEvent::Type::noteOff, offset, note_, 0), laterOf(clock_ - 1, at)});
    note_ = -1;
    lastEvent_ = at;
    syllableStart_ = -1;
    candidate_ = -1;
    candidateRun_ = 0;
}

void HumDetector::release(int offset, VoiceEvents& out) noexcept
{
    noteOff(clock_ > 0 ? clock_ - 1 : 0, offset, out);
}

void HumDetector::analyseFrame(int offset, const Settings& settings, VoiceEvents& out) noexcept
{
    float power = 0.0f;
    for (int back = 0; back < levelFrames; ++back)
        power += std::pow(10.0f, levelOf(frame_ - back) / 10.0f);
    const float level = toDb(power / static_cast<float>(levelFrames));
    const bool loud = level >= settings.gateDb;
    float pitch = 0.0f;
    bool voiced = loud && detectPitch(pitch);
    pitch += 12.0f * static_cast<float>(settings.octave);
    if (voiced && frame_ < settleUntil_)
        voiced = false; // the last syllable is still in YIN's window: no pitch to go by yet

    if (loud)
        quietRun_ = 0;
    else if (quietRun_++ == 0)
        quietFrame_ = frame_;
    if (voiced)
        unpitchedRun_ = 0;
    else if (unpitchedRun_++ == 0)
        unpitchedFrame_ = frame_;
    if (voiced)
    {
        recent_[0] = recent_[1];
        recent_[1] = recent_[2];
        recent_[2] = pitch;
        if (voicedRun_++ == 0)
            firstVoicedFrame_ = frame_;
    }
    else
        voicedRun_ = 0;
    const auto median = [this]
    {
        const float a = recent_[0], b = recent_[1], c = recent_[2];
        return std::max(std::min(a, b), std::min(std::max(a, b), c));
    };

    if (note_ < 0)
    {
        if (quietRun_ >= framesToEndQuiet)
            syllableStart_ = -1; // the voice stopped after the syllable break: the next note is a new start
        if (voicedRun_ < framesToStart)
            return;
        const float lowest = std::min({recent_[0], recent_[1], recent_[2]});
        const float highest = std::max({recent_[0], recent_[1], recent_[2]});
        if (highest - lowest > startSpread)
            return; // still scooping in: the note starts when it settles, from the first voiced frame
        if (syllableStart_ >= 0)
        {
            // A new syllable: it began where the level rose out of the dip.
            float peak = -120.0f;
            for (auto f = frame_ - framesToStart + 1; f <= frame_; ++f)
                peak = std::max(peak, levelOf(f));
            noteOn(snapToKey(median(), settings.keyMask),
                   velocityFor(peak, settings.gateDb),
                   std::max(syllableStart_, lastEvent_),
                   offset,
                   out);
            syllableStart_ = -1;
            peakDb_ = dipDb_ = level;
            dipFrame_ = frame_;
            return;
        }
        // The note began where the sound rose above the gate, which the level
        // hears before YIN can name a pitch.
        std::int64_t first = std::max<std::int64_t>(1, firstVoicedFrame_);
        for (int back = 0; back < onsetLookBackFrames && first > 1 && frame_ - (first - 1) < historySize &&
                           levelOf(first - 1) >= settings.gateDb && frameStart(first - 1) >= lastEvent_;
             ++back)
            --first;
        float peak = -120.0f;
        for (auto f = first; f <= frame_; ++f)
            peak = std::max(peak, levelOf(f));
        noteOn(snapToKey(median(), settings.keyMask),
               velocityFor(peak, settings.gateDb),
               std::max(frameStart(first), lastEvent_),
               offset,
               out);
        peakDb_ = dipDb_ = level;
        dipFrame_ = frame_;
        return;
    }

    // A note is sounding: does it end?
    if (quietRun_ >= framesToEndQuiet)
    {
        // The voice stopped at the first of the frames under the gate since.
        auto stopped = frame_;
        while (stopped > 1 && frame_ - stopped < historySize - 1 && levelOf(stopped - 1) < settings.gateDb &&
               frameStart(stopped - 1) > lastEvent_)
            --stopped;
        noteOff(frameStart(stopped), offset, out);
        return;
    }
    if (unpitchedRun_ >= framesToEndUnpitched)
    {
        noteOff(frameStart(unpitchedFrame_) + frameSamples_ - pitchLag_, offset, out);
        return;
    }
    if (!voiced)
        return; // a frame or two without a pitch inside a note: it holds

    // A new syllable on the same pitch: the level dipped well under the
    // note's peak and came straight back up out of the dip.
    if (level < dipDb_)
    {
        dipDb_ = level;
        dipFrame_ = frame_;
    }
    const bool newSyllable = frame_ > dipFrame_ && frame_ - dipFrame_ <= syllableRiseFrames &&
                             peakDb_ - dipDb_ >= syllableDipDb && level - dipDb_ >= syllableRiseDb;
    if (newSyllable)
    {
        // The note ends where the level began to rise out of the dip; the next
        // starts there once its pitch is known (it may be another note: "la-la"
        // up a step).
        const auto at = frameStart(dipFrame_ + 1);
        noteOff(at, offset, out);
        syllableStart_ = std::max(at, lastEvent_);
        settleUntil_ = frame_ + settleFrames;
        voicedRun_ = 0;
        return;
    }
    if (level >= peakDb_)
    {
        peakDb_ = dipDb_ = level;
        dipFrame_ = frame_;
    }

    // A move to another note: three frames agree on one far enough away.
    const float now = voicedRun_ >= 3 ? median() : pitch;
    const int target = snapToKey(now, settings.keyMask);
    if (target != note_ && std::abs(now - static_cast<float>(note_)) >= moveDistance)
    {
        if (target == candidate_)
            ++candidateRun_;
        else
        {
            candidate_ = target;
            candidateRun_ = 1;
            candidateFrame_ = frame_;
        }
        if (candidateRun_ >= framesToMove)
        {
            const auto at = std::max(lastEvent_, frameStart(candidateFrame_) + frameSamples_ - pitchLag_);
            const int velocity = velocity_;
            noteOff(at, offset, out);
            noteOn(target, velocity, at, offset, out);
        }
    }
    else
    {
        candidate_ = -1;
        candidateRun_ = 0;
    }
}

// ----- beatbox ------------------------------------------------------------------------------------

BeatboxDetector::Sound
BeatboxDetector::classify(float lowShare, float highShare, float crossingsPerSecond) noexcept
{
    if (lowShare >= 0.35f || crossingsPerSecond < 600.0f)
        return Sound::kick;
    if (highShare >= 0.4f || crossingsPerSecond > 10000.0f)
        return Sound::hat;
    return Sound::snare;
}

void BeatboxDetector::prepare(double sampleRate)
{
    NORTHLIGHT_ASSERT_NOT_REALTIME("BeatboxDetector::prepare");
    sampleRate_ = sampleRate;
    frameSamples_ = std::max(1, static_cast<int>(std::lround(frameSeconds * sampleRate)));
    envelopeRelease_ = static_cast<float>(std::exp(-1.0 / (envelopeReleaseSeconds * sampleRate)));
    dc_.setHighPass(sampleRate, 40.0);
    for (auto& f : low_)
        f.setLowPass(sampleRate, lowSplitHz);
    for (auto& f : high_)
        f.setHighPass(sampleRate, highSplitHz);
    windowFrames_ = static_cast<int>(std::lround(windowSeconds / frameSeconds));
    refractorySamples_ = static_cast<int>(std::lround(refractorySeconds * sampleRate));
    lengthSamples_ = static_cast<int>(std::lround(lengthSeconds * sampleRate));
    reset();
}

void BeatboxDetector::reset() noexcept
{
    dc_.reset();
    for (auto& f : low_)
        f.reset();
    for (auto& f : high_)
        f.reset();
    current_ = {};
    previous_ = 0.0f;
    envelope_ = 0.0f;
    frames_.fill({});
    clock_ = frame_ = 0;
    frameCount_ = 0;
    judging_ = false;
    onsetFrame_ = onset_ = 0;
    lastOnset_ = -1000000;
    sounding_ = -1;
    noteEnds_ = 0;
}

void BeatboxDetector::endNote(std::int64_t at, int offset, VoiceEvents& out) noexcept
{
    if (sounding_ < 0)
        return;
    out.push({noteEvent(MidiEvent::Type::noteOff, offset, sounding_, 0), laterOf(clock_ - 1, at)});
    sounding_ = -1;
}

void BeatboxDetector::release(int offset, VoiceEvents& out) noexcept
{
    endNote(clock_ > 0 ? std::min(noteEnds_, clock_ - 1) : 0, offset, out);
}

void BeatboxDetector::push(float x, int offset, const Settings& settings, VoiceEvents& out) noexcept
{
    const float y = dc_.process(x);
    const float l = low_[1].process(low_[0].process(y));
    const float h = high_[1].process(high_[0].process(y));
    current_.total += y * y;
    current_.low += l * l;
    current_.high += h * h;
    envelope_ = std::max(std::abs(y), envelope_ * envelopeRelease_);
    if ((y >= 0.0f) != (previous_ >= 0.0f))
        ++current_.crossings;
    previous_ = y;
    ++clock_;
    if (sounding_ >= 0 && clock_ - 1 >= noteEnds_)
        endNote(noteEnds_, offset, out);
    if (++frameCount_ < frameSamples_)
        return;
    frameCount_ = 0;
    ++frame_;
    current_.db = toDb(envelope_ * envelope_ * 0.5f); // the power of a sine that peaks there
    frames_[static_cast<size_t>(frame_ % historySize)] = current_;
    current_ = {};
    analyseFrame(offset, settings, out);
}

void BeatboxDetector::analyseFrame(int offset, const Settings& settings, VoiceEvents& out) noexcept
{
    const auto at = [this](std::int64_t f) -> const Frame&
    { return frames_[static_cast<size_t>(f % historySize)]; };
    if (judging_)
    {
        if (frame_ - onsetFrame_ + 1 < windowFrames_)
            return;
        float total = 0.0f, low = 0.0f, high = 0.0f, peak = -120.0f;
        int crossings = 0;
        for (auto f = onsetFrame_; f <= frame_; ++f)
        {
            const auto& frame = at(f);
            total += frame.total;
            low += frame.low;
            high += frame.high;
            crossings += frame.crossings;
            peak = std::max(peak, frame.db);
        }
        const double seconds = static_cast<double>((frame_ - onsetFrame_ + 1) * frameSamples_) / sampleRate_;
        lastSound_ = classify(
            low / (total + 1.0e-12f), high / (total + 1.0e-12f), static_cast<float>(crossings / seconds));
        const int note = lastSound_ == Sound::kick    ? settings.kickNote
                         : lastSound_ == Sound::snare ? settings.snareNote
                                                      : settings.hatNote;
        endNote(onset_, offset, out); // a note still sounding ends where this hit begins
        out.push({noteEvent(MidiEvent::Type::noteOn, offset, note, velocityFor(peak, settings.gateDb)),
                  laterOf(clock_ - 1, onset_)});
        sounding_ = std::clamp(note, 0, 127);
        noteEnds_ = onset_ + lengthSamples_;
        judging_ = false;
        return;
    }

    const auto& frame = at(frame_);
    if (frame.db < settings.gateDb || clock_ - lastOnset_ < refractorySamples_)
        return;
    std::int64_t quietest = frame_;
    float quietestDb = frame.db;
    for (int back = 1; back <= onsetLookBack && frame_ - back >= 1; ++back)
        if (at(frame_ - back).db < quietestDb)
        {
            quietestDb = at(frame_ - back).db;
            quietest = frame_ - back;
        }
    if (frame_ <= onsetLookBack)
        quietestDb = std::min(quietestDb, -120.0f); // the stream began loud
    if (frame.db - quietestDb < onsetRiseDb)
        return;
    std::int64_t start = frame_;
    for (auto f = quietest + 1; f <= frame_; ++f)
        if (at(f).db >= quietestDb + onsetStartDb)
        {
            start = f;
            break;
        }
    judging_ = true;
    onsetFrame_ = start;
    onset_ = (start - 1) * frameSamples_;
    lastOnset_ = onset_;
}

// ----- the tracker --------------------------------------------------------------------------------

void VoiceTracker::prepare(double sampleRate)
{
    NORTHLIGHT_ASSERT_NOT_REALTIME("VoiceTracker::prepare");
    sampleRate_ = sampleRate;
    hum_.prepare(sampleRate);
    beatbox_.prepare(sampleRate);
    last_ = {};
    listening_ = false;
}

void VoiceTracker::process(const float* left,
                           const float* right,
                           int numSamples,
                           const Settings& settings,
                           bool listening,
                           VoiceEvents& out) noexcept
{
    listening = listening && settings.mode != core::VoiceMode::off;
    // Whatever was listening stops cleanly when the mode or the notes change, or
    // the track stops listening: its note ends and it starts afresh.
    const bool changed = settings.mode != last_.mode || settings.kickNote != last_.kickNote ||
                         settings.snareNote != last_.snareNote || settings.hatNote != last_.hatNote ||
                         settings.octave != last_.octave;
    if (listening_ && (changed || !listening))
    {
        if (last_.mode == core::VoiceMode::hum)
            hum_.release(0, out);
        else
            beatbox_.release(0, out);
        hum_.reset();
        beatbox_.reset();
        listening_ = false;
    }
    last_ = settings;
    if (!listening)
        return;
    listening_ = true;
    const bool hum = settings.mode == core::VoiceMode::hum;
    for (int i = 0; i < numSamples; ++i)
    {
        float x = left != nullptr ? left[i] : 0.0f;
        if (right != nullptr)
            x = left != nullptr ? 0.5f * (x + right[i]) : right[i];
        if (hum)
            hum_.push(x, i, settings, out);
        else
            beatbox_.push(x, i, settings, out);
    }
}

std::vector<core::MidiNote> transcribe(const float* left,
                                       const float* right,
                                       std::int64_t length,
                                       double sampleRate,
                                       const Settings& settings,
                                       const std::atomic<bool>* cancel)
{
    NORTHLIGHT_ASSERT_NOT_REALTIME("voice::transcribe");
    std::vector<core::MidiNote> notes;
    if (settings.mode == core::VoiceMode::off || sampleRate <= 0.0 || length <= 0 ||
        (left == nullptr && right == nullptr))
        return notes;
    VoiceTracker tracker;
    tracker.prepare(sampleRate);
    struct Open
    {
        std::int64_t start = -1;
        int velocity = 0;
    };
    std::array<Open, 128> open{};
    const auto close = [&](int note, std::int64_t at)
    {
        auto& o = open[static_cast<size_t>(note)];
        if (o.start < 0)
            return;
        notes.push_back(
            {core::invalidId, note, o.velocity, o.start, std::max<std::int64_t>(1, at - o.start)});
        o.start = -1;
    };
    VoiceEvents events;
    const auto take = [&](std::int64_t blockStart)
    {
        for (const auto& e : events)
        {
            const int note = e.event.note & 127;
            const auto at =
                std::clamp<std::int64_t>(blockStart + e.event.sampleOffset - e.lateness, 0, length);
            close(note, at); // an off, or a retrigger of the same note
            if (e.event.type == MidiEvent::Type::noteOn && e.event.velocity > 0)
                open[static_cast<size_t>(note)] = {at, e.event.velocity};
        }
        events.clear();
    };
    constexpr int block = 4096; // small enough that a block's events always fit
    std::int64_t at = 0;
    for (; at < length; at += block)
    {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed))
            break;
        const int n = static_cast<int>(std::min<std::int64_t>(block, length - at));
        tracker.process(left != nullptr ? left + at : nullptr,
                        right != nullptr ? right + at : nullptr,
                        n,
                        settings,
                        true,
                        events);
        take(at);
    }
    // The end: whatever still sounds stops there.
    tracker.process(nullptr, nullptr, 0, settings, false, events); // releases (lateness 0) at the end
    take(std::min(at, length));
    for (int note = 0; note < 128; ++note)
        close(note, std::min(at, length));
    std::stable_sort(notes.begin(),
                     notes.end(),
                     [](const core::MidiNote& a, const core::MidiNote& b) { return a.start < b.start; });
    return notes;
}

} // namespace northlight::engine::voice
