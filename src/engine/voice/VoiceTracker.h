#pragma once

#include "core/Model.h"
#include "engine/Midi.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

// Voice input (screens/arrange.md "Voice input"): a MIDI track whose notes come
// from a microphone. The engine runs one VoiceTracker per such track on the
// audio thread, over the track's audio input, and puts what it decides into the
// block's live MIDI as the track's own source, so the track plays, monitors,
// runs its MIDI FX and records it exactly as it would a keyboard.
//
//   Hum:     the input decimated to about 16 kHz, YIN every 4 ms, and a note
//            follower: a note starts once three frames agree on a pitch, moves
//            to a new note once three frames agree on one at least 0.75 of a
//            semitone away (vibrato and drift stay one note), restarts on a new
//            syllable (a dip in level and a rise out of it) and ends when the
//            voice stops or goes unpitched. Optionally every note lands in the
//            project's key, and octaves are added.
//   Beatbox: a 1 ms level frame; an onset is a rise of 10 dB over the quietest
//            of the last 8 ms, above the gate. The next 20 ms are sorted by
//            where their power is (below 150 Hz, above 5 kHz) and how often the
//            signal crosses zero: kick, snare or closed hi-hat, which play the
//            track's three drum notes.
//
// Each decision comes a little after the sound it describes (a note is known
// only once its pitch is), so every event carries its lateness: live it plays
// that much late, and a recording puts it back where it was sung. Everything is
// allocated in prepare(); process() is real-time safe. JUCE-free.

namespace northlight::engine::voice
{

// What the detector listens for, from the track's core::VoiceInput.
struct Settings
{
    core::VoiceMode mode = core::VoiceMode::off;
    float gateDb = -45.0f;     // quieter is silence
    int octave = 0;            // hum: octaves added
    std::uint16_t keyMask = 0; // hum: pitch classes a note may land on (bit n = class n); 0 = any
    int kickNote = 36, snareNote = 38, hatNote = 42;

    static Settings of(const core::VoiceInput& voice, const core::MusicalKey& key) noexcept;
    bool operator==(const Settings&) const = default;
};

// An event the detector decided at `event.sampleOffset` in the block, describing
// a sound `lateness` samples earlier.
struct VoiceEvent
{
    MidiEvent event;
    int lateness = 0;
};

class VoiceEvents
{
public:
    static constexpr int capacity = 64;
    void clear() noexcept { count_ = 0; }
    int size() const noexcept { return count_; }
    bool empty() const noexcept { return count_ == 0; }
    const VoiceEvent& operator[](int i) const noexcept { return events_[static_cast<size_t>(i)]; }
    const VoiceEvent* begin() const noexcept { return events_.data(); }
    const VoiceEvent* end() const noexcept { return events_.data() + count_; }
    // False (and dropped) when full.
    bool push(const VoiceEvent& e) noexcept
    {
        if (count_ >= capacity)
            return false;
        events_[static_cast<size_t>(count_++)] = e;
        return true;
    }

private:
    std::array<VoiceEvent, capacity> events_{};
    int count_ = 0;
};

// A second-order section (RBJ), enough for the detectors' band splits.
struct Section
{
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;
    void setLowPass(double sampleRate, double hz, double q = 0.70710678) noexcept;
    void setHighPass(double sampleRate, double hz, double q = 0.70710678) noexcept;
    void reset() noexcept { z1 = z2 = 0.0f; }
    float process(float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// The note a pitch lands on (fractional MIDI note in, whole note out): the
// nearest, or with a key mask the nearest in the key (the lower on a tie).
int snapToKey(float note, std::uint16_t keyMask) noexcept;

class HumDetector
{
public:
    static constexpr double analysisRate = 16000.0; // decimated to at least this
    static constexpr double frameSeconds = 0.004;
    static constexpr float lowestHz = 60.0f, highestHz = 1100.0f;

    void prepare(double sampleRate);
    void reset() noexcept;
    // One sample at block offset `offset`; decisions go into `out`.
    void push(float x, int offset, const Settings& settings, VoiceEvents& out) noexcept;
    // Ends a sounding note now (at `offset`).
    void release(int offset, VoiceEvents& out) noexcept;
    int sounding() const noexcept { return note_; }

private:
    void analyseFrame(int offset, const Settings& settings, VoiceEvents& out) noexcept;
    bool detectPitch(float& note) noexcept;
    void noteOn(int note, int velocity, std::int64_t at, int offset, VoiceEvents& out) noexcept;
    void noteOff(std::int64_t at, int offset, VoiceEvents& out) noexcept;
    std::int64_t frameStart(std::int64_t frame) const noexcept { return (frame - 1) * frameSamples_; }
    float levelOf(std::int64_t frame) const noexcept
    {
        return frame >= 1 && frame_ - frame < historySize ? levels_[static_cast<size_t>(frame % historySize)]
                                                          : -120.0f;
    }

    static constexpr int historySize = 64; // frames of level kept (256 ms)

    double sampleRate_ = 48000.0, rate_ = 16000.0;
    int decimation_ = 1, phase_ = 0;
    int frameSamples_ = 192, frameCount_ = 0;
    std::array<Section, 2> antiAlias_;
    Section rumble_;
    std::vector<float> ring_, window_, diff_, normalised_;
    int ringMask_ = 0, span_ = 0, tauMin_ = 2, tauMax_ = 2, windowSize_ = 0;
    std::int64_t written_ = 0;
    // How far the pitch the follower goes by lags the sound, in input samples.
    std::int64_t pitchLag_ = 0;

    std::int64_t clock_ = 0; // input samples since reset
    std::int64_t frame_ = 0; // frames completed
    float framePower_ = 0.0f;
    std::array<float, historySize> levels_{}; // per frame: RMS dB of its input

    // The follower.
    std::array<float, 3> recent_{}; // the last voiced frames' pitches (fractional notes)
    int voicedRun_ = 0;             // consecutive voiced frames
    std::int64_t firstVoicedFrame_ = 0;
    int note_ = -1; // sounding note (with the octave), -1 for none
    int velocity_ = 0;
    int candidate_ = -1, candidateRun_ = 0;
    std::int64_t candidateFrame_ = 0;
    int quietRun_ = 0, unpitchedRun_ = 0;
    std::int64_t quietFrame_ = 0, unpitchedFrame_ = 0;
    float peakDb_ = -120.0f, dipDb_ = -120.0f; // since the note (or its last syllable) began
    std::int64_t dipFrame_ = 0;
    std::int64_t lastEvent_ = 0;      // when the last event's sound was (events never go back past it)
    std::int64_t syllableStart_ = -1; // a syllable broke the note here: the next note starts here
    std::int64_t settleUntil_ = 0;    // pitches before this frame are the last syllable's
};

class BeatboxDetector
{
public:
    enum class Sound : std::uint8_t
    {
        kick,
        snare,
        hat,
    };
    static constexpr double frameSeconds = 0.001;
    static constexpr double windowSeconds = 0.020;    // what a hit is judged on
    static constexpr double lengthSeconds = 0.060;    // how long its note is
    static constexpr double refractorySeconds = 0.06; // no second hit sooner

    void prepare(double sampleRate);
    void reset() noexcept;
    void push(float x, int offset, const Settings& settings, VoiceEvents& out) noexcept;
    void release(int offset, VoiceEvents& out) noexcept;
    // What the last hit was judged (for tests and a future face).
    Sound lastSound() const noexcept { return lastSound_; }

    // The rule a hit is judged by: its power below 150 Hz and above 5 kHz as
    // shares of the whole, and its zero crossings per second.
    static Sound classify(float lowShare, float highShare, float crossingsPerSecond) noexcept;

private:
    void analyseFrame(int offset, const Settings& settings, VoiceEvents& out) noexcept;
    void endNote(std::int64_t at, int offset, VoiceEvents& out) noexcept;

    static constexpr int historySize = 64; // frames (64 ms at 1 ms)
    struct Frame
    {
        float total = 0.0f, low = 0.0f, high = 0.0f; // sums of squares
        int crossings = 0;
        float db = -120.0f; // the peak follower's level at the frame's end
    };

    double sampleRate_ = 48000.0;
    int frameSamples_ = 48, frameCount_ = 0;
    Section dc_;
    std::array<Section, 2> low_, high_;
    Frame current_;
    float previous_ = 0.0f;
    float envelope_ = 0.0f, envelopeRelease_ = 0.999f; // a peak follower of the input
    std::array<Frame, historySize> frames_{};
    std::int64_t clock_ = 0, frame_ = 0;

    bool judging_ = false;
    std::int64_t onsetFrame_ = 0, onset_ = 0, lastOnset_ = -1000000;
    int windowFrames_ = 20, refractorySamples_ = 2880, lengthSamples_ = 2880;
    int sounding_ = -1; // the note playing, -1 for none
    std::int64_t noteEnds_ = 0;
    Sound lastSound_ = Sound::snare;
};

class VoiceTracker
{
public:
    // Allocates for this rate. Not real-time.
    void prepare(double sampleRate);
    double sampleRate() const noexcept { return sampleRate_; }
    // One block of the input (`right` may be null for a mono input, either may
    // be null for none). With `listening` false (the track is neither armed
    // nor monitoring) a sounding note ends and the input is ignored. The
    // events are appended to `out` in time order.
    void process(const float* left,
                 const float* right,
                 int numSamples,
                 const Settings& settings,
                 bool listening,
                 VoiceEvents& out) noexcept;
    int soundingNote() const noexcept { return hum_.sounding(); }

private:
    double sampleRate_ = 0.0;
    HumDetector hum_;
    BeatboxDetector beatbox_;
    Settings last_;
    bool listening_ = false;
};

// Converts a recording to notes (an audio clip's "Convert to MIDI"): a tracker
// listens to the whole of it and each note is placed where it was sung, in
// samples from the recording's start. `right` may be null. The recording is
// heard at its own level: the caller scales it (to its peak, for a clip). A
// note still sounding at the end ends there. Not real-time; a set `cancel`
// stops it early with what it has.
std::vector<core::MidiNote> transcribe(const float* left,
                                       const float* right,
                                       std::int64_t length,
                                       double sampleRate,
                                       const Settings& settings,
                                       const std::atomic<bool>* cancel = nullptr);

} // namespace northlight::engine::voice
