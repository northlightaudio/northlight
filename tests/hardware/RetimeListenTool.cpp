// Listening check for vocal timing edits (docs/design/screens/timing-edits.md, "Build
// order", step 1): stretches held notes of real vocals with a prototype of the PSOLA
// retiming and with Signalsmith Stretch, and writes both as WAV files, a page to
// compare them blind, and a table of measurements. The prototypes are not used by the
// app; --renderer plays the app's own rendering of timing edits instead, alone and with
// pitch edits (step 3). --breaths compares the way a breath between two notes gives
// or takes time in the app, by stretching, with two that treat it as a silence. Reads its inputs and never
// writes beside them.
//
//   northlight_retime_listen --out <folder> [--threads 4] [--renderer | --breaths] <vocal.wav>...
//   northlight_retime_listen --self-test

#include "core/VocalTiming.h"
#include "engine/WavFile.h"
#include "engine/pitch/PitchAnalysis.h"
#include "engine/pitch/VocalOps.h"
#include "engine/pitch/VocalRender.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <signalsmith-stretch/signalsmith-stretch.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace
{
using namespace northlight;
using engine::pitch::PitchAnalysis;
using Samples = std::vector<float>;

constexpr double pi = 3.14159265358979323846;
constexpr std::array percents{50, 75, 100, 125, 150, 200, 300, 400};

// ----- the timing map ------------------------------------------------------------------------

// Recorded time to played time for one retimed note middle [from, to): before it
// nothing moves, after it everything is `delta` later. Whole samples at both ends, so
// what is only moved is copied exactly.
struct TimingMap
{
    std::int64_t from = 0, to = 0, delta = 0;
    double rate() const { return static_cast<double>(to - from + delta) / static_cast<double>(to - from); }
    double played(double recorded) const
    {
        if (recorded <= static_cast<double>(from))
            return recorded;
        if (recorded >= static_cast<double>(to))
            return recorded + static_cast<double>(delta);
        return static_cast<double>(from) + (recorded - static_cast<double>(from)) * rate();
    }
    double recorded(double played) const
    {
        if (played <= static_cast<double>(from))
            return played;
        if (played >= static_cast<double>(to + delta))
            return played - static_cast<double>(delta);
        return static_cast<double>(from) + (played - static_cast<double>(from)) / rate();
    }
};

float at(const Samples& x, std::int64_t i)
{
    return i >= 0 && i < static_cast<std::int64_t>(x.size()) ? x[static_cast<size_t>(i)] : 0.0f;
}

// Cubic read, as VocalRender.cpp's.
float readAt(const Samples& x, double position)
{
    const auto i = static_cast<std::int64_t>(std::floor(position));
    const auto t = static_cast<float>(position - static_cast<double>(i));
    const float p0 = at(x, i - 1), p1 = at(x, i), p2 = at(x, i + 1), p3 = at(x, i + 2);
    return p1 +
           0.5f * t *
               (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

struct Run
{
    std::int64_t start = 0, end = 0;
};

// The voiced run around a recorded sample.
Run voicedRunAt(const PitchAnalysis& a, std::int64_t sample)
{
    const auto voiced = [&a](int f)
    { return f >= 0 && f < a.frames() && a.cents[static_cast<size_t>(f)] > 0; };
    int f = static_cast<int>(sample / a.hop), g = f;
    while (voiced(f - 1))
        --f;
    while (voiced(g))
        ++g;
    return {static_cast<std::int64_t>(f) * a.hop,
            std::min<std::int64_t>(a.length, static_cast<std::int64_t>(g) * a.hop)};
}

// What plays where nothing is stretched: the recording, moved. Inside the stretched
// middle it is a placeholder the two methods replace.
Samples movedCopy(const Samples& media, const TimingMap& map, std::int64_t from, std::int64_t to)
{
    Samples out(static_cast<size_t>(to - from));
    for (std::int64_t t = from; t < to; ++t)
        out[static_cast<size_t>(t - from)] =
            at(media, static_cast<std::int64_t>(std::llround(map.recorded(static_cast<double>(t)))));
    return out;
}

// ----- method 1: PSOLA -----------------------------------------------------------------------

// VocalRender.cpp's psolaRun with the timing map: grains keep the recorded period, and
// the grain for a played time comes from the mark nearest its recorded time. The whole
// voiced run is rebuilt. `out` holds movedCopy() from played sample `outStart`.
void psola(const Samples& media,
           const PitchAnalysis& a,
           const TimingMap& map,
           Run run,
           std::int64_t outStart,
           Samples& out)
{
    const auto first = std::lower_bound(a.marks.begin(), a.marks.end(), run.start);
    const auto last = std::lower_bound(a.marks.begin(), a.marks.end(), run.end);
    const int count = static_cast<int>(last - first);
    if (count < 2)
        return;
    const auto mark = [&](int k) { return static_cast<double>(*(first + k)); };
    const double shortest = a.sampleRate / 1200.0, longest = a.sampleRate / 50.0;
    Samples grains(out.size(), 0.0f), weight(out.size(), 0.0f);
    double t = map.played(mark(0));
    const double end = map.played(mark(count - 1)) + 0.5;
    int k = 0;
    while (t <= end)
    {
        const double recorded = map.recorded(t);
        while (k + 1 < count && std::abs(mark(k + 1) - recorded) <= std::abs(mark(k) - recorded))
            ++k;
        const double left = std::clamp(k > 0 ? mark(k) - mark(k - 1) : mark(1) - mark(0), shortest, longest);
        const double right =
            std::clamp(k + 1 < count ? mark(k + 1) - mark(k) : mark(k) - mark(k - 1), shortest, longest);
        const auto hi = static_cast<std::int64_t>(std::floor(t + right));
        for (auto j = static_cast<std::int64_t>(std::ceil(t - left)); j <= hi; ++j)
        {
            const auto index = j - outStart;
            if (index < 0 || index >= static_cast<std::int64_t>(out.size()))
                continue;
            const double u = static_cast<double>(j) - t;
            const auto w = static_cast<float>(0.5 * (1.0 + std::cos(pi * u / (u < 0.0 ? left : right))));
            grains[static_cast<size_t>(index)] += w * readAt(media, mark(k) + u);
            weight[static_cast<size_t>(index)] += w;
        }
        t += std::max(8.0, 0.5 * (left + right));
    }
    // The run is all grains; past its first and last marks they thin out and the moved
    // recording fills in.
    const double firstMark = map.played(mark(0)), lastMark = map.played(mark(count - 1));
    for (size_t i = 0; i < out.size(); ++i)
    {
        const double played = static_cast<double>(outStart) + static_cast<double>(i);
        if (weight[i] <= 0.0f)
            continue;
        const float coverage =
            played < firstMark || played > lastMark ? std::clamp(weight[i], 0.0f, 1.0f) : 1.0f;
        out[i] = grains[i] + (1.0f - coverage) * out[i];
    }
}

// ----- method 2: Signalsmith Stretch ---------------------------------------------------------

// The voiced run through the library at a rate that follows the map, crossfaded into
// the moved recording over 10 ms at the run's two ends (where it is unvoiced).
void signalsmithStretch(const Samples& media,
                        double sampleRate,
                        const TimingMap& map,
                        Run run,
                        std::int64_t outStart,
                        Samples& out)
{
    signalsmith::stretch::SignalsmithStretch<float> stretch(0x5eed);
    stretch.presetDefault(1, static_cast<float>(sampleRate));
    const auto fade = static_cast<std::int64_t>(0.010 * sampleRate);
    const auto from = static_cast<std::int64_t>(map.played(static_cast<double>(run.start))) - fade / 2;
    const auto to = static_cast<std::int64_t>(map.played(static_cast<double>(run.end))) + fade / 2;
    // The input the library has been given when it writes played sample t.
    const auto consumed = [&](std::int64_t t)
    {
        return static_cast<std::int64_t>(
                   std::llround(map.recorded(static_cast<double>(t + stretch.outputLatency())))) +
               stretch.inputLatency();
    };
    const auto take = [&media](std::int64_t start, std::int64_t end)
    {
        Samples block(static_cast<size_t>(std::max<std::int64_t>(0, end - start)));
        for (size_t i = 0; i < block.size(); ++i)
            block[i] = at(media, start + static_cast<std::int64_t>(i));
        return block;
    };
    // Started well before the run, so the library has settled by the time it is heard.
    const auto lead = static_cast<std::int64_t>(0.25 * sampleRate);
    std::int64_t t = from - lead, in = consumed(t);
    {
        auto block = take(t, in);
        float* channel[] = {block.data()};
        stretch.outputSeek(channel, static_cast<int>(block.size()));
    }
    constexpr std::int64_t step = 256;
    while (t < to)
    {
        const auto count = std::min(step, to - t);
        const auto inEnd = consumed(t + count);
        auto block = take(in, inEnd);
        Samples result(static_cast<size_t>(count));
        float* source[] = {block.data()};
        float* dest[] = {result.data()};
        stretch.process(source, static_cast<int>(block.size()), dest, static_cast<int>(count));
        for (std::int64_t i = 0; i < count; ++i)
        {
            const auto j = t + i;
            const auto index = j - outStart;
            if (j < from || index < 0 || index >= static_cast<std::int64_t>(out.size()))
                continue;
            const float mix = std::clamp(
                static_cast<float>(std::min(j - from, to - j)) / static_cast<float>(fade), 0.0f, 1.0f);
            auto& o = out[static_cast<size_t>(index)];
            o += mix * (result[static_cast<size_t>(i)] - o);
        }
        t += count;
        in = inEnd;
    }
}

// ----- measurements --------------------------------------------------------------------------

// Above 4 kHz a sung vowel is mostly breath: a fourth-order high-pass.
Samples highPass(const Samples& x, double sampleRate)
{
    Samples y = x;
    for (const double q : {0.5411961, 1.3065630})
    {
        const double w = 2.0 * pi * 4000.0 / sampleRate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q);
        const double b0 = (1.0 + c) / 2.0 / (1.0 + alpha), b1 = -2.0 * b0;
        const double a1 = -2.0 * c / (1.0 + alpha), a2 = (1.0 - alpha) / (1.0 + alpha);
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& s : y)
        {
            const double v = b0 * s + b1 * x1 + b0 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = s;
            y2 = y1;
            y1 = v;
            s = static_cast<float>(v);
        }
    }
    return y;
}

// How alike each pitch period of the high band is to the next (0 = fresh noise every
// period, 1 = the same again). Repeated grains push it up: that is the buzz.
// `centsAt` gives the pitch at a sample of x.
double periodLikeness(const Samples& high,
                      double sampleRate,
                      std::int64_t from,
                      std::int64_t to,
                      const std::function<double(std::int64_t)>& centsAt)
{
    const auto window = static_cast<std::int64_t>(0.02 * sampleRate);
    double sum = 0.0;
    int count = 0;
    for (auto s = from; s + 2 * window < to; s += window / 2)
    {
        const double cents = centsAt(s + window / 2);
        if (cents <= 0.0)
            continue;
        const auto period =
            static_cast<std::int64_t>(std::llround(sampleRate / engine::pitch::centsToHz(cents)));
        double best = 0.0;
        for (auto lag = period - 4; lag <= period + 4; ++lag)
        {
            double xy = 0, xx = 0, yy = 0;
            for (std::int64_t i = s; i < s + window; ++i)
            {
                const double x = at(high, i), y = at(high, i + lag);
                xy += x * y;
                xx += x * x;
                yy += y * y;
            }
            best = std::max(best, xy / std::sqrt(xx * yy + 1e-20));
        }
        sum += best;
        ++count;
    }
    return count > 0 ? sum / count : 0.0;
}

struct Measured
{
    double pitchError = 0.0; // median, cents
    double likeness = 0.0;
    double levelDb = 0.0; // the stretched middle against the recorded one
};

double rms(const Samples& x, std::int64_t from, std::int64_t to)
{
    double sum = 0.0;
    for (auto i = from; i < to; ++i)
        sum += static_cast<double>(at(x, i)) * at(x, i);
    return std::sqrt(sum / static_cast<double>(std::max<std::int64_t>(1, to - from)) + 1e-20);
}

Measured measure(const Samples& media,
                 const PitchAnalysis& a,
                 const TimingMap& map,
                 std::int64_t outStart,
                 const Samples& out,
                 int threads)
{
    Measured m;
    engine::pitch::AnalysisOptions options;
    options.threads = threads;
    const auto b = engine::pitch::analyse({out}, a.sampleRate, {}, options);
    const auto from = map.from - outStart, to = map.to + map.delta - outStart;
    std::vector<double> errors;
    for (auto s = from; s < to; s += b.hop)
    {
        const double heard = b.centsAt(s);
        const double sung = a.centsAt(
            static_cast<std::int64_t>(std::llround(map.recorded(static_cast<double>(s + outStart)))));
        if (heard > 0.0 && sung > 0.0)
            errors.push_back(std::abs(heard - sung));
    }
    if (!errors.empty())
    {
        std::nth_element(
            errors.begin(), errors.begin() + static_cast<std::ptrdiff_t>(errors.size() / 2), errors.end());
        m.pitchError = errors[errors.size() / 2];
    }
    m.likeness = periodLikeness(highPass(out, a.sampleRate),
                                a.sampleRate,
                                from,
                                to,
                                [&](std::int64_t s)
                                {
                                    return a.centsAt(static_cast<std::int64_t>(
                                        std::llround(map.recorded(static_cast<double>(s + outStart)))));
                                });
    m.levelDb = 20.0 * std::log10(rms(out, from, to) / rms(media, map.from, map.to));
    return m;
}

// ----- choosing notes ------------------------------------------------------------------------

struct Candidate
{
    size_t file = 0;
    core::VocalNote note;
    Run middle;            // what stretches: the note without its protected ends
    double breath = 0.0;   // high band against the whole, dB
    double jitter = 0.0;   // median change from one period to the next, %
    double likeness = 0.0; // as recorded
    double vibrato = 0.0;  // spread of the pitch around its slow movement, cents
    double seconds = 0.0;
    std::string kind;
};

struct Input
{
    std::string path, name;
    Samples media, high;
    PitchAnalysis analysis;
};

// The part of a note that stretches: 60 ms at its start and 40 ms at its end keep
// their speed where the note meets unvoiced sound (at most a third of the note each).
Run middleOf(const PitchAnalysis& a, const core::VocalNote& n)
{
    const auto run = voicedRunAt(a, n.start + n.length() / 2);
    const auto head = std::min(static_cast<std::int64_t>(0.06 * a.sampleRate), n.length() / 3);
    const auto tail = std::min(static_cast<std::int64_t>(0.04 * a.sampleRate), n.length() / 3);
    return {n.start <= run.start ? n.start + head : n.start, n.end >= run.end ? n.end - tail : n.end};
}

std::vector<Candidate> candidatesIn(const Input& input, size_t file)
{
    std::vector<Candidate> out;
    const auto& a = input.analysis;
    double loudest = -120.0;
    for (const float level : a.levelDb)
        loudest = std::max(loudest, static_cast<double>(level));
    for (const auto& n : a.notes)
    {
        Candidate c;
        c.file = file;
        c.note = n;
        c.middle = middleOf(a, n);
        c.seconds = static_cast<double>(n.length()) / a.sampleRate;
        const double level = 20.0 * std::log10(rms(input.media, c.middle.start, c.middle.end));
        // Long enough to hear, loud enough to be singing, with context on both sides.
        if (c.seconds < 0.3 || level < loudest - 25.0 || n.start < a.sampleRate * 0.5 ||
            n.end > a.length - a.sampleRate * 0.5)
            continue;
        std::vector<double> changes, cents;
        const auto from = std::lower_bound(a.marks.begin(), a.marks.end(), c.middle.start);
        const auto to = std::lower_bound(a.marks.begin(), a.marks.end(), c.middle.end);
        for (auto it = from; to - it > 2; ++it)
        {
            const double p = static_cast<double>(it[1] - it[0]), q = static_cast<double>(it[2] - it[1]);
            changes.push_back(100.0 * std::abs(q - p) / p);
        }
        if (changes.size() < 20)
            continue;
        std::nth_element(changes.begin(),
                         changes.begin() + static_cast<std::ptrdiff_t>(changes.size() / 2),
                         changes.end());
        c.jitter = changes[changes.size() / 2];
        c.breath = 20.0 * std::log10(rms(input.high, c.middle.start, c.middle.end)) - level;
        c.likeness = periodLikeness(input.high,
                                    a.sampleRate,
                                    c.middle.start,
                                    c.middle.end,
                                    [&a](std::int64_t s) { return a.centsAt(s); });
        for (auto s = c.middle.start; s < c.middle.end; s += a.hop)
            cents.push_back(a.centsAt(s));
        double spread = 0.0;
        constexpr std::ptrdiff_t half = 20; // 100 ms either side: about a vibrato cycle
        const auto count = static_cast<std::ptrdiff_t>(cents.size());
        for (std::ptrdiff_t i = 0; i < count; ++i)
        {
            const auto lo = std::max<std::ptrdiff_t>(0, i - half), hi = std::min(count, i + half + 1);
            double mean = 0.0;
            for (auto j = lo; j < hi; ++j)
                mean += cents[static_cast<size_t>(j)] / static_cast<double>(hi - lo);
            spread += std::pow(cents[static_cast<size_t>(i)] - mean, 2.0) / static_cast<double>(count);
        }
        c.vibrato = std::sqrt(spread);
        out.push_back(c);
    }
    return out;
}

// Two notes of each kind, no note twice, the two from different files where possible.
std::vector<Candidate> choose(std::vector<Candidate> all)
{
    struct Kind
    {
        const char* name;
        std::function<double(const Candidate&)> score;
        double longest;
    };
    const Kind kinds[] = {
        {"clean", [](const Candidate& c) { return c.likeness - 0.05 * c.jitter; }, 1.5},
        {"breathy", [](const Candidate& c) { return c.breath / 20.0 - c.likeness; }, 1.5},
        {"rough", [](const Candidate& c) { return c.jitter; }, 1.5},
        {"vibrato", [](const Candidate& c) { return c.vibrato < 80.0 ? c.vibrato : 0.0; }, 2.0},
        {"held", [](const Candidate& c) { return c.seconds; }, 4.0},
    };
    std::vector<Candidate> chosen;
    for (const auto& kind : kinds)
    {
        std::stable_sort(all.begin(),
                         all.end(),
                         [&kind](const auto& x, const auto& y) { return kind.score(x) > kind.score(y); });
        size_t previousFile = static_cast<size_t>(-1);
        int taken = 0;
        for (const bool anyFile : {false, true})
            for (auto it = all.begin(); it != all.end() && taken < 2;)
            {
                if (it->seconds > kind.longest || (!anyFile && it->file == previousFile))
                {
                    ++it;
                    continue;
                }
                it->kind = kind.name;
                previousFile = it->file;
                chosen.push_back(*it);
                it = all.erase(it);
                ++taken;
            }
    }
    return chosen;
}

// ----- rendering -----------------------------------------------------------------------------

struct Rendered
{
    TimingMap map;
    std::int64_t outStart = 0;
    Samples psola, stretch;
    double psolaMs = 0.0, stretchMs = 0.0;
};

Rendered renderBoth(
    const Samples& media, const PitchAnalysis& a, Run middle, int percent, std::int64_t from, std::int64_t to)
{
    Rendered r;
    const auto length = middle.end - middle.start;
    r.map = {middle.start, middle.end, length * percent / 100 - length};
    r.outStart = from;
    const auto run = voicedRunAt(a, (middle.start + middle.end) / 2);
    r.psola = r.stretch = movedCopy(media, r.map, from, to + r.map.delta);
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    psola(media, a, r.map, run, from, r.psola);
    const auto t1 = Clock::now();
    signalsmithStretch(media, a.sampleRate, r.map, run, from, r.stretch);
    const auto t2 = Clock::now();
    r.psolaMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    r.stretchMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    return r;
}

// A WAV file mixed to mono, whatever chunks stand before its audio (engine::readWavSamples
// reads only the plain header our recorder writes). PCM 16 and 24 bit and float 32.
bool readMono(const std::string& path, Samples& out, double& sampleRate)
{
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto get = [&bytes](size_t offset, int count)
    {
        std::uint32_t v = 0;
        for (int i = 0; i < count; ++i)
            v |=
                static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + static_cast<size_t>(i)]))
                << (8 * i);
        return v;
    };
    if (bytes.size() < 12 || bytes.compare(0, 4, "RIFF") != 0 || bytes.compare(8, 4, "WAVE") != 0)
        return false;
    std::uint32_t channels = 0, bits = 0;
    for (size_t chunk = 12; chunk + 8 <= bytes.size();)
    {
        const auto body = chunk + 8;
        const size_t size = std::min<size_t>(get(chunk + 4, 4), bytes.size() - body);
        if (bytes.compare(chunk, 4, "fmt ") == 0 && size >= 16)
        {
            channels = get(body + 2, 2);
            sampleRate = get(body + 4, 4);
            bits = get(body + 14, 2);
        }
        else if (bytes.compare(chunk, 4, "data") == 0)
        {
            if (channels == 0 || (bits != 16 && bits != 24 && bits != 32))
                return false;
            const size_t width = bits / 8, frames = size / (width * channels);
            out.assign(frames, 0.0f);
            for (size_t i = 0; i < frames * channels; ++i)
            {
                const auto raw = get(body + i * width, static_cast<int>(width));
                const float v =
                    bits == 32
                        ? std::bit_cast<float>(raw)
                        : static_cast<float>(static_cast<std::int32_t>(raw << (32 - bits))) / 2147483648.0f;
                out[i / channels] += v / static_cast<float>(channels);
            }
            return true;
        }
        chunk = body + size + (size & 1);
    }
    return false;
}

bool writeWav(const std::filesystem::path& path, const Samples& x, double sampleRate)
{
    engine::WavWriter writer;
    const float* channel[] = {x.data()};
    return writer.open(path.string(), 1, sampleRate, 24) &&
           writer.write(channel, static_cast<int>(x.size())) && writer.close();
}

std::string escaped(const std::string& s)
{
    std::string out;
    for (const char c : s)
    {
        if (c == '\\' || c == '"')
            out += '\\';
        if (c == '<')
            out += "\\u003c";
        else
            out += c;
    }
    return out;
}

const char* const pageHead = R"html(<!doctype html>
<html lang="en"><meta charset="utf-8"><title>Retiming listening check</title>
<style>
body{font:15px/1.5 system-ui,sans-serif;max-width:960px;margin:32px auto;padding:0 16px;background:#171a18;color:#e8e5da}
h2{margin:36px 0 4px}p{color:#b9bdb4;margin:4px 0 12px}table{border-collapse:collapse;width:100%}
td,th{padding:6px 8px;border-top:1px solid #343a36;text-align:left}audio{height:32px;width:240px;vertical-align:middle}
button{font:inherit;padding:3px 9px;margin-right:4px;background:#262b28;color:inherit;border:1px solid #4a524d;border-radius:4px;cursor:pointer}
button[aria-pressed=true]{background:#93abc2;color:#171a18}pre{background:#101211;padding:12px;white-space:pre-wrap}
</style>
<h1>Retiming listening check</h1>
<p>Each row stretches the middle of one held note. A and B are the two methods, shuffled on every row.
Rate each clip against the recording: does the held note still sound like the singer?</p>
<p><button id="reveal" aria-pressed="false">Show which is which</button><button id="copy">Copy my ratings</button></p>
<div id="list"></div><h2>Ratings so far</h2><pre id="summary"></pre>
<script>
const examples = [
)html";

const char* const pageTail = R"html(];
const marks = ["Good", "Audible", "Bad"], names = {psola: "PSOLA", stretch: "Signalsmith"};
const store = "retime-ratings", ratings = JSON.parse(localStorage.getItem(store) || "{}");
let shown = false;
const el = (tag, text, parent) => { const e = document.createElement(tag); if (text) e.textContent = text; parent.append(e); return e; };
const player = (src, parent) => { const a = el("audio", "", parent); a.controls = true; a.preload = "none"; a.src = src; };
const odd = s => { let h = 7; for (const c of s) h = (h * 31 + c.charCodeAt(0)) >>> 0; return (h ^ (h >>> 7)) & 1; };
function summary() {
  const lines = [];
  for (const m of ["psola", "stretch"]) for (const p of [50, 75, 100, 125, 150, 200, 300, 400]) {
    const n = marks.map(r => examples.filter(x => ratings[`${x.id}_${p}_${m}`] === r).length);
    if (n.some(Boolean)) lines.push(`${names[m].padEnd(12)} ${String(p).padStart(3)}%  good ${n[0]}  audible ${n[1]}  bad ${n[2]}`);
  }
  document.getElementById("summary").textContent = shown ? lines.join("\n") || "Nothing rated yet." : `${Object.keys(ratings).length} clips rated. Show which is which to see the totals.`;
  return lines.join("\n");
}
for (const x of examples) {
  const box = document.getElementById("list");
  el("h2", x.title, box); el("p", x.about, box);
  const line = el("p", "Recording ", box); player(`${x.id}_recorded.wav`, line);
  const table = el("table", "", box), head = el("tr", "", table);
  for (const h of ["Length", "A", "B"]) el("th", h, head);
  for (const p of x.percents) {
    const row = el("tr", "", table); el("td", p + "%", row);
    const order = odd(x.id + p) ? ["psola", "stretch"] : ["stretch", "psola"];
    for (const m of order) {
      const cell = el("td", "", row), id = `${x.id}_${p}_${m}`;
      player(id + ".wav", cell);
      const tag = el("div", "", cell); tag.className = "tag"; tag.dataset.name = names[m];
      const bar = el("div", "", cell);
      for (const r of marks) {
        const b = el("button", r, bar); b.setAttribute("aria-pressed", ratings[id] === r);
        b.onclick = () => { ratings[id] = r; localStorage.setItem(store, JSON.stringify(ratings));
          for (const o of bar.children) o.setAttribute("aria-pressed", o === b); summary(); };
      }
    }
  }
}
document.getElementById("reveal").onclick = e => { shown = !shown; e.target.setAttribute("aria-pressed", shown);
  for (const t of document.querySelectorAll(".tag")) t.textContent = shown ? t.dataset.name : ""; summary(); };
document.getElementById("copy").onclick = () => navigator.clipboard.writeText(summary());
document.addEventListener("play", e => { for (const a of document.querySelectorAll("audio")) if (a !== e.target) a.pause(); }, true);
summary();
</script></html>
)html";

// ----- the app's renderer --------------------------------------------------------------------

const char* const rendererTail = R"html(];
document.querySelector("h1").textContent = "Timing edits: second listen";
document.querySelectorAll("body > p")[0].textContent = "The app's own rendering, inside the phrase it was sung in. Listen for the note's level against its neighbours, and for notes both stretched and pitch-edited.";
document.getElementById("reveal").remove();
const marks = ["Good", "Audible", "Bad"], store = "timing-second-listen", ratings = JSON.parse(localStorage.getItem(store) || "{}");
const el = (tag, text, parent) => { const e = document.createElement(tag); if (text) e.textContent = text; parent.append(e); return e; };
const summary = () => { const lines = Object.entries(ratings).map(([k, v]) => `${k}: ${v}`).sort(); document.getElementById("summary").textContent = lines.join("\n") || "Nothing rated yet."; return lines.join("\n"); };
for (const x of examples) {
  const box = document.getElementById("list");
  el("h2", x.id, box); el("p", x.about, box);
  const table = el("table", "", box);
  for (const [file, label] of x.rows) {
    const row = el("tr", "", table); el("td", label, row);
    const a = el("audio", "", el("td", "", row)); a.controls = true; a.preload = "none"; a.src = file + ".wav";
    const bar = el("td", "", row);
    if (!file.endsWith("_recorded")) for (const m of marks) {
      const b = el("button", m, bar); b.setAttribute("aria-pressed", ratings[file] === m);
      b.onclick = () => { ratings[file] = m; localStorage.setItem(store, JSON.stringify(ratings)); for (const o of bar.children) o.setAttribute("aria-pressed", o === b); summary(); };
    }
  }
}
document.getElementById("copy").onclick = () => navigator.clipboard.writeText(summary());
document.addEventListener("play", e => { for (const a of document.querySelectorAll("audio")) if (a !== e.target) a.pause(); }, true);
summary();
</script></html>
)html";

// One edit of a note, as the Time and Pitch tools would make it.
struct Variant
{
    const char* name;
    const char* label;
    int percent; // of the note's middle, by dragging its end; 100 leaves it
    int moveMs;  // the whole note
    float cents;
};
constexpr std::array variants{Variant{"recorded", "As recorded", 100, 0, 0.0f},
                              Variant{"75", "75%", 75, 0, 0.0f},
                              Variant{"125", "125%", 125, 0, 0.0f},
                              Variant{"150", "150%", 150, 0, 0.0f},
                              Variant{"200", "200%", 200, 0, 0.0f},
                              Variant{"up", "Up a semitone only", 100, 0, 100.0f},
                              Variant{"150-up", "150% and up a semitone", 150, 0, 100.0f},
                              Variant{"150-down", "150% and down two semitones", 150, 0, -200.0f},
                              Variant{"75-up", "75% and up a semitone", 75, 0, 100.0f},
                              Variant{"early", "80 ms earlier", 100, -80, 0.0f},
                              Variant{"late", "80 ms later", 100, 80, 0.0f}};

// Whether a note's end can be dragged until its middle plays at 150%: the renderer's set is
// chosen from notes with that much room.
bool hasRoom(const PitchAnalysis& a, const Candidate& c)
{
    auto edit = a.initialEdit();
    for (auto& n : edit.notes)
        n.id = n.start == c.note.start ? 1 : 0;
    const auto wanted = (c.middle.end - c.middle.start) / 2;
    return engine::pitch::setNoteEdge(edit, a.sampleRate, 1, engine::pitch::NoteEdge::end, wanted) == wanted;
}

bool writeRenderer(const std::vector<Input>& inputs,
                   const std::vector<Candidate>& chosen,
                   const std::filesystem::path& folder)
{
    std::ofstream page(folder / "index.html", std::ios::binary);
    page << pageHead;
    for (size_t e = 0; e < chosen.size(); ++e)
    {
        const auto& c = chosen[e];
        const auto& input = inputs[c.file];
        const auto& a = input.analysis;
        char id[64], about[512];
        std::snprintf(id, sizeof id, "%02zu-%s", e + 1, c.kind.c_str());
        std::snprintf(about,
                      sizeof about,
                      "%s at %.1f s. The note starts 1.5 s in and lasts %.2f s.",
                      input.name.c_str(),
                      static_cast<double>(c.note.start) / a.sampleRate,
                      c.seconds);
        std::printf("%s: %s\n", id, about);
        page << "{id:\"" << id << "\",about:\"" << escaped(about) << "\",rows:[";
        auto original = a.initialEdit();
        core::Id next = 1, target = 0;
        for (auto& n : original.notes)
        {
            n.id = next++;
            if (n.start == c.note.start)
                target = n.id;
        }
        const auto length = c.middle.end - c.middle.start;
        for (const auto& v : variants)
        {
            auto edit = original;
            const auto wanted = length * v.percent / 100 - length;
            const auto move = static_cast<std::int64_t>(v.moveMs * a.sampleRate / 1000.0);
            auto got = wanted + move;
            edit.findNote(target)->target += v.cents;
            if (wanted != 0)
                got = engine::pitch::setNoteEdge(
                    edit, a.sampleRate, target, engine::pitch::NoteEdge::end, wanted);
            else if (move != 0)
                got = engine::pitch::moveNotes(edit, a.sampleRate, {target}, move);
            const auto& note = *edit.findNote(target);
            std::string label = v.label;
            if (got != wanted + move) // its neighbours left no more room
            {
                if (std::abs(got) < std::abs(wanted + move) / 2)
                    continue;
                label +=
                    " (reached " +
                    (wanted != 0
                         ? std::to_string(100 * (length + got) / length) + "%"
                         : std::to_string(std::llround(1000.0 * static_cast<double>(got) / a.sampleRate)) +
                               " ms") +
                    ")";
            }
            auto out = input.media;
            const auto shift = engine::pitch::shiftCurve(a, edit);
            for (const auto& plan : engine::pitch::planSpans(a, edit, 1))
            {
                const auto span = engine::pitch::renderSpan({input.media}, a, edit, shift, plan);
                std::copy(span.channels[0].begin(), span.channels[0].end(), out.begin() + span.start);
            }
            const auto margin = static_cast<std::int64_t>(1.5 * a.sampleRate);
            const auto from = std::max<std::int64_t>(0, c.note.start - margin);
            const auto to = std::min(a.length, c.note.end + margin);
            const std::string file = std::string(id) + "_" + v.name;
            if (!writeWav(
                    folder / (file + ".wav"), Samples(out.begin() + from, out.begin() + to), a.sampleRate))
                return false;
            std::printf(
                "  %-28s level %+.2f dB\n",
                label.c_str(),
                20.0 * std::log10(rms(out, c.middle.start + note.startShift, c.middle.end + note.endShift) /
                                  rms(input.media, c.middle.start, c.middle.end)));
            page << "[\"" << file << "\",\"" << label << "\"],";
        }
        page << "]},\n";
    }
    page << rendererTail;
    return page.good();
}

// ----- breaths that give time ----------------------------------------------------------------

const char* const breathTail = R"html(];
document.querySelector("h1").textContent = "Timing edits: breaths";
document.querySelectorAll("body > p")[0].textContent = "The gap after one note gets shorter (the note is held longer) or longer (the note ends sooner). 1, 2 and 3 are three ways of doing that to the breath in the gap, shuffled on every row. Listen to the gap: does it still sound like the singer breathing, or like the room?";
const marks = ["Good", "Audible", "Bad"], names = {whole: "Whole: cut or filled like a silence", quiet: "Quietest part only", stretch: "Stretched"};
const store = "timing-breaths", ratings = JSON.parse(localStorage.getItem(store) || "{}"), methods = Object.keys(names);
let shown = false;
const el = (tag, text, parent) => { const e = document.createElement(tag); if (text) e.textContent = text; parent.append(e); return e; };
const player = (src, parent) => { const a = el("audio", "", parent); a.controls = true; a.preload = "none"; a.src = src + ".wav"; a.style.width = "220px"; };
const hash = s => { let h = 7; for (const c of s) h = (h * 31 + c.charCodeAt(0)) >>> 0; return h ^ (h >>> 7); };
const shuffled = key => [...methods].sort((a, b) => hash(key + a) % 1009 - hash(key + b) % 1009);
function summary() {
  const lines = [];
  for (const [change, label] of [["shorter", "Shorter gap"], ["shortest", "Shortest gap"], ["longer", "Longer gap"]]) for (const m of methods) {
    const n = marks.map(r => examples.filter(x => ratings[`${x.id}_${change}_${m}`] === r).length);
    if (n.some(Boolean)) lines.push(`${label}, ${names[m]}: good ${n[0]}, audible ${n[1]}, bad ${n[2]}`);
  }
  for (const [k, v] of Object.entries(ratings)) if (v === "Bad") lines.push(`bad: ${k}`);
  document.getElementById("summary").textContent = shown ? lines.join("\n") || "Nothing rated yet." : `${Object.keys(ratings).length} clips rated. Show which is which to see the totals.`;
  return lines.join("\n");
}
for (const x of examples) {
  const box = document.getElementById("list");
  el("h2", x.id, box); el("p", x.about, box);
  player(`${x.id}_recorded`, el("p", "As recorded ", box));
  const table = el("table", "", box), head = el("tr", "", table);
  for (const h of ["Gap", "1", "2", "3"]) el("th", h, head);
  for (const [change, label, has] of x.rows) {
    const row = el("tr", "", table); el("td", label, row);
    for (const m of shuffled(x.id + change)) {
      const cell = el("td", "", row), id = `${x.id}_${change}_${m}`;
      if (!has.includes(m)) { el("div", "No room this way", cell); continue; }
      player(id, cell);
      const tag = el("div", "", cell); tag.className = "tag"; tag.dataset.name = names[m];
      const bar = el("div", "", cell);
      for (const r of marks) {
        const b = el("button", r, bar); b.setAttribute("aria-pressed", ratings[id] === r);
        b.onclick = () => { ratings[id] = r; localStorage.setItem(store, JSON.stringify(ratings));
          for (const o of bar.children) o.setAttribute("aria-pressed", o === b); summary(); };
      }
    }
  }
}
document.getElementById("reveal").onclick = e => { shown = !shown; e.target.setAttribute("aria-pressed", shown);
  for (const t of document.querySelectorAll(".tag")) t.textContent = shown ? t.dataset.name : ""; summary(); };
document.getElementById("copy").onclick = () => navigator.clipboard.writeText(summary());
document.addEventListener("play", e => { for (const a of document.querySelectorAll("audio")) if (a !== e.target) a.pause(); }, true);
summary();
</script></html>
)html";

enum class BreathMethod
{
    whole,   // the breath is a silence: its middle is cut, or filled with pieces of it
    quiet,   // only its quietest part is
    stretch, // the breath plays faster or slower, as in the app
};
constexpr std::array breathMethods{BreathMethod::whole, BreathMethod::quiet, BreathMethod::stretch};
constexpr std::array breathNames{"whole", "quiet", "stretch"};

double levelDb(const Samples& x, std::int64_t from, std::int64_t to)
{
    return 20.0 * std::log10(rms(x, from, to) + 1.0e-9);
}

// The longest stretch of a segment within 6 dB of its quietest 40 ms.
Run quietestPart(const PitchAnalysis& a, const core::VocalSegment& s)
{
    const auto first = static_cast<int>(s.start / a.hop), last = static_cast<int>(s.end / a.hop);
    const int window = std::max(1, static_cast<int>(0.04 * a.sampleRate / a.hop));
    std::vector<float> smooth;
    for (int f = first; f + window <= std::min(last, a.frames()); ++f)
    {
        float sum = 0.0f;
        for (int k = 0; k < window; ++k)
            sum += a.levelDb[static_cast<size_t>(f + k)];
        smooth.push_back(sum / static_cast<float>(window));
    }
    if (smooth.empty())
        return {s.start, s.start};
    const float limit = *std::min_element(smooth.begin(), smooth.end()) + 6.0f;
    int bestAt = 0, best = 0;
    for (int f = 0, count = 0; f < static_cast<int>(smooth.size()); ++f)
    {
        count = smooth[static_cast<size_t>(f)] <= limit ? count + 1 : 0;
        if (count > best)
        {
            best = count;
            bestAt = f - count + 1;
        }
    }
    const auto start = static_cast<std::int64_t>(first + bestAt) * a.hop;
    return {std::max(s.start, start),
            std::min(s.end, start + static_cast<std::int64_t>(best - 1 + window) * a.hop)};
}

// The edit with its breaths made into silences, as far as the method does.
core::VocalEdit withFlexibleBreaths(const PitchAnalysis& a, const core::VocalEdit& edit, BreathMethod method)
{
    if (method == BreathMethod::stretch)
        return edit;
    auto out = edit;
    out.segments.clear();
    for (const auto& s : edit.segments)
    {
        if (s.kind != core::VocalSegmentKind::breath)
        {
            out.segments.push_back(s);
            continue;
        }
        const auto silence = method == BreathMethod::quiet ? quietestPart(a, s) : Run{s.start, s.end};
        const auto add = [&](std::int64_t start, std::int64_t end, core::VocalSegmentKind kind)
        {
            auto part = s;
            part.start = start;
            part.end = end;
            part.kind = kind;
            if (end > start)
                out.segments.push_back(part);
        };
        add(s.start, silence.start, s.kind);
        add(silence.start, silence.end, core::VocalSegmentKind::silence);
        add(silence.end, s.end, s.kind);
    }
    return out;
}

// The whole media with the edit, as the app plays it.
Samples renderEdit(const Input& input, const core::VocalEdit& edit)
{
    auto out = input.media;
    const auto shift = engine::pitch::shiftCurve(input.analysis, edit);
    for (const auto& plan : engine::pitch::planSpans(input.analysis, edit, 1))
    {
        const auto span = engine::pitch::renderSpan({input.media}, input.analysis, edit, shift, plan);
        std::copy(span.channels[0].begin(), span.channels[0].end(), out.begin() + span.start);
    }
    return out;
}

struct BreathGap
{
    size_t file = 0;
    core::Id note = 0;             // the one before the gap
    std::int64_t from = 0, to = 0; // the gap
    std::int64_t length = 0;       // of the breath
    double level = 0.0;            // of the breath against the note, dB
};

core::VocalEdit numbered(const PitchAnalysis& a)
{
    auto edit = a.initialEdit();
    core::Id id = 1;
    for (auto& n : edit.notes)
        n.id = id++;
    return edit;
}

// How many long notes could be held longer under each rule.
void printBreathRoom(const std::vector<Input>& inputs)
{
    using engine::pitch::NoteEdge;
    std::printf("long notes (0.3 s or more) that can be held to 125%% / 150%% / 200%%:\n");
    for (size_t rule = 0; rule < breathMethods.size(); ++rule)
    {
        int total = 0;
        std::array<int, 3> reached{};
        for (const auto& input : inputs)
        {
            const auto& a = input.analysis;
            const auto edit = withFlexibleBreaths(a, numbered(a), breathMethods[rule]);
            for (size_t i = 0; i < edit.notes.size(); ++i)
            {
                if (static_cast<double>(edit.notes[i].length()) < 0.3 * a.sampleRate)
                    continue;
                ++total;
                const auto middle = core::vocaltiming::middleOf(edit, i, a.sampleRate).length();
                for (size_t k = 0; k < reached.size(); ++k)
                {
                    auto held = edit;
                    const auto wanted = middle / (k == 0 ? 4 : k == 1 ? 2 : 1);
                    reached[k] += engine::pitch::setNoteEdge(
                                      held, a.sampleRate, edit.notes[i].id, NoteEdge::end, wanted) >= wanted;
                }
            }
        }
        std::printf(
            "  %-20s %d / %d / %d of %d\n", breathNames[rule], reached[0], reached[1], reached[2], total);
    }
}

// Gaps with a breath and no silence, after a note long enough to give or take the time; spread
// from the quietest breaths (perhaps only the room) to the loudest, at most three a file.
std::vector<BreathGap> chooseBreaths(const std::vector<Input>& inputs)
{
    std::vector<BreathGap> all;
    for (size_t file = 0; file < inputs.size(); ++file)
    {
        const auto& input = inputs[file];
        const auto& a = input.analysis;
        const auto edit = numbered(a);
        const auto soft = withFlexibleBreaths(a, edit, BreathMethod::whole);
        for (size_t i = 0; i + 1 < edit.notes.size(); ++i)
        {
            const auto gap = core::vocaltiming::gapBefore(soft, i + 1, a.sampleRate);
            const auto& n = edit.notes[i];
            if (!core::vocaltiming::gapBefore(edit, i + 1, a.sampleRate).breath || !gap.flexible() ||
                static_cast<double>(gap.flex.length()) < 0.18 * a.sampleRate ||
                static_cast<double>(gap.flex.length()) > 1.2 * a.sampleRate ||
                static_cast<double>(n.length()) < 0.22 * a.sampleRate)
                continue;
            BreathGap b;
            b.file = file;
            b.note = n.id;
            b.from = gap.range.start;
            b.to = gap.range.end;
            b.length = gap.flex.length();
            b.level =
                levelDb(input.media, gap.flex.start, gap.flex.end) - levelDb(input.media, n.start, n.end);
            all.push_back(b);
        }
    }
    std::printf("%zu gaps have a breath and no silence\n", all.size());
    std::sort(all.begin(), all.end(), [](const auto& x, const auto& y) { return x.level < y.level; });
    std::vector<BreathGap> chosen;
    std::vector<int> used(inputs.size(), 0);
    constexpr size_t wanted = 10;
    for (size_t k = 0; k < wanted; ++k)
        for (size_t i = all.size() * k / wanted; i < all.size() * (k + 1) / wanted; ++i)
            if (used[all[i].file] < 3)
            {
                ++used[all[i].file];
                chosen.push_back(all[i]);
                break;
            }
    return chosen;
}

// The largest bend from one sample to the next, which a click makes large.
double roughness(const Samples& x, std::int64_t from, std::int64_t to)
{
    float worst = 0.0f;
    for (auto i = from; i < to; ++i)
        worst = std::max(worst, std::abs(at(x, i - 1) - 2.0f * at(x, i) + at(x, i + 1)));
    return worst;
}

bool writeBreaths(const std::vector<Input>& inputs, const std::filesystem::path& folder)
{
    printBreathRoom(inputs);
    const auto chosen = chooseBreaths(inputs);
    if (chosen.empty())
        return false;
    std::ofstream page(folder / "index.html", std::ios::binary);
    page << pageHead;
    struct Change
    {
        const char *name, *label;
        double percent; // of the breath's length
    };
    constexpr std::array changes{Change{"shorter", "Shorter", 65.0},
                                 Change{"shortest", "Shortest", 35.0},
                                 Change{"longer", "Longer", 150.0}};
    for (size_t e = 0; e < chosen.size(); ++e)
    {
        const auto& b = chosen[e];
        const auto& input = inputs[b.file];
        const auto& a = input.analysis;
        const auto original = numbered(a);
        const auto& note = *original.findNote(b.note);
        const auto ms = [&a](std::int64_t samples)
        { return static_cast<int>(std::lround(1000.0 * static_cast<double>(samples) / a.sampleRate)); };
        const auto from =
            std::max<std::int64_t>(0, note.start - static_cast<std::int64_t>(0.8 * a.sampleRate));
        const auto to = std::min(a.length, b.to + static_cast<std::int64_t>(1.0 * a.sampleRate));
        const auto write = [&](const std::string& file, const Samples& x)
        {
            return writeWav(
                folder / (file + ".wav"), Samples(x.begin() + from, x.begin() + to), a.sampleRate);
        };
        char id[32], about[512];
        std::snprintf(id, sizeof id, "breath-%02zu", e + 1);
        std::snprintf(about,
                      sizeof about,
                      "%s at %.1f s. The gap is %.2f to %.2f s into the clip; the breath in it is %d ms long "
                      "and %.0f dB under the note.",
                      input.name.c_str(),
                      static_cast<double>(b.from) / a.sampleRate,
                      static_cast<double>(b.from - from) / a.sampleRate,
                      static_cast<double>(b.to - from) / a.sampleRate,
                      ms(b.length),
                      -b.level);
        std::printf("%s: %s\n", id, about);
        page << "{id:\"" << id << "\",about:\"" << escaped(about) << "\",rows:[";
        if (!write(std::string(id) + "_recorded", input.media))
            return false;
        std::int64_t before = 0;
        for (const auto& change : changes)
        {
            using engine::pitch::NoteEdge;
            const auto wanted = b.length - static_cast<std::int64_t>(b.length * change.percent / 100.0);
            auto whole = withFlexibleBreaths(a, original, BreathMethod::whole);
            const auto got = engine::pitch::setNoteEdge(whole, a.sampleRate, b.note, NoteEdge::end, wanted);
            if (std::abs(got) < static_cast<std::int64_t>(0.04 * a.sampleRate) || got == before)
                continue; // the note has no more to give than the row before
            before = got;
            page << "[\"" << change.name << "\",\"" << change.label << ": the breath " << ms(b.length)
                 << " to " << ms(b.length - got) << " ms\",[";
            for (size_t m = 0; m < breathMethods.size(); ++m)
            {
                auto edit = withFlexibleBreaths(a, original, breathMethods[m]);
                if (engine::pitch::setNoteEdge(edit, a.sampleRate, b.note, NoteEdge::end, got) != got)
                    continue; // not enough of it is quiet
                const auto out = renderEdit(input, edit);
                if (!write(std::string(id) + "_" + change.name + "_" + breathNames[m], out))
                    return false;
                page << "\"" << breathNames[m] << "\",";
                std::printf("  %-8s %-7s gap %+4d ms, level %+.1f dB, roughness x%.2f\n",
                            change.name,
                            breathNames[m],
                            ms(-got),
                            levelDb(out, b.from + got, b.to) - levelDb(input.media, b.from, b.to),
                            roughness(out, b.from + got, b.to) / roughness(input.media, b.from, b.to));
            }
            page << "]],";
        }
        page << "]},\n";
    }
    page << breathTail;
    return page.good();
}

// ----- the self-test -------------------------------------------------------------------------

// A synthetic held note with vibrato, breath over it and a pause on both sides.
int selfTest()
{
    constexpr double rate = 48000.0;
    Samples voice(static_cast<size_t>(rate * 2.2), 0.0f);
    std::mt19937 random(7);
    std::normal_distribution<double> gauss(0.0, 1.0);
    double phase = 0.0, gate = 0.0;
    for (size_t i = 0; i < voice.size(); ++i)
    {
        const double t = static_cast<double>(i) / rate;
        const double hz = 200.0 * std::exp2(30.0 * std::sin(2.0 * pi * 5.5 * t) / 1200.0);
        phase = std::fmod(phase + 2.0 * pi * hz / rate, 2.0 * pi);
        gate += ((t > 0.7 && t < 1.5 ? 1.0 : 0.0) - gate) * 0.004;
        double s = 0.0;
        for (int k = 1; k <= 25; ++k)
            s += (0.3 + std::exp(-std::pow((k * hz - 700.0) / 130.0, 2.0))) / k * std::sin(k * phase);
        voice[i] = static_cast<float>(gate * (0.25 * s + 0.004 * gauss(random)));
    }
    const auto a = engine::pitch::analyse({voice}, rate);
    if (a.notes.size() != 1)
    {
        std::printf("FAIL: expected one note, found %zu\n", a.notes.size());
        return 1;
    }
    bool ok = true;
    const auto expect = [&ok](bool condition, const char* what, int percent, double value)
    {
        if (!condition)
        {
            std::printf("FAIL at %d%%: %s (%g)\n", percent, what, value);
            ok = false;
        }
    };
    const auto middle = middleOf(a, a.notes[0]);
    const auto run = voicedRunAt(a, (middle.start + middle.end) / 2);
    for (const int percent : percents)
    {
        const auto r = renderBoth(voice, a, middle, percent, 0, a.length);
        const auto margin = static_cast<std::int64_t>(0.03 * rate);
        for (const auto* out : {&r.psola, &r.stretch})
        {
            const auto m = measure(voice, a, r.map, 0, *out, 0);
            std::printf("%3d%% %-11s pitch error %.2f ct, likeness %.3f, level %+.2f dB\n",
                        percent,
                        out == &r.psola ? "PSOLA" : "Signalsmith",
                        m.pitchError,
                        m.likeness,
                        m.levelDb);
            expect(m.pitchError < 6.0, "pitch error in cents", percent, m.pitchError);
            // The library smears a vibrato as it stretches it and loses some level;
            // PSOLA has no reason to.
            expect(std::abs(m.levelDb) < (out == &r.psola ? 0.5 : 2.5),
                   "level change in dB",
                   percent,
                   m.levelDb);
            // Everything clear of the voiced run is the recording, sample for sample.
            std::int64_t wrong = 0;
            for (std::int64_t i = 0; i < run.start - margin; ++i)
                wrong += at(*out, i) != at(voice, i);
            for (std::int64_t i = run.end + margin; i < a.length; ++i)
                wrong += at(*out, i + r.map.delta) != at(voice, i);
            expect(wrong == 0, "samples changed outside the run", percent, static_cast<double>(wrong));
        }
    }
    std::printf(ok ? "self-test passed\n" : "self-test FAILED\n");
    return ok ? 0 : 1;
}
} // namespace

int main(int argc, char** argv)
{
    std::filesystem::path folder;
    std::vector<std::string> paths;
    int threads = 0;
    bool renderer = false, breaths = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--self-test")
            return selfTest();
        if (arg == "--out" && i + 1 < argc)
            folder = argv[++i];
        else if (arg == "--renderer")
            renderer = true;
        else if (arg == "--breaths")
            breaths = true;
        else if (arg == "--threads" && i + 1 < argc)
            threads = std::atoi(argv[++i]);
        else
            paths.push_back(arg);
    }
    if (folder.empty() || paths.empty())
    {
        std::printf("northlight_retime_listen --out <folder> [--threads <n>] [--renderer | --breaths] "
                    "<vocal.wav>...\n"
                    "northlight_retime_listen --self-test\n");
        return 2;
    }

    std::vector<Input> inputs;
    std::vector<Candidate> candidates;
    for (const auto& path : paths)
    {
        Input input;
        input.path = path;
        input.name = std::filesystem::path(path).stem().string();
        double sampleRate = 0.0;
        if (!readMono(path, input.media, sampleRate))
        {
            std::printf("could not read %s\n", path.c_str());
            return 1;
        }
        engine::pitch::AnalysisOptions options;
        options.threads = threads;
        input.analysis = engine::pitch::analyse({input.media}, sampleRate, {}, options);
        input.high = highPass(input.media, sampleRate);
        const auto found = candidatesIn(input, inputs.size());
        std::printf(
            "%s: %zu notes, %zu usable\n", input.name.c_str(), input.analysis.notes.size(), found.size());
        std::fflush(stdout);
        candidates.insert(candidates.end(), found.begin(), found.end());
        inputs.push_back(std::move(input));
    }
    if (breaths)
    {
        std::error_code failed;
        std::filesystem::create_directories(folder, failed);
        const bool written = writeBreaths(inputs, folder);
        std::printf(written ? "wrote %s\n" : "found no breaths or could not write to %s\n",
                    folder.string().c_str());
        return written ? 0 : 1;
    }
    if (renderer)
        std::erase_if(candidates,
                      [&inputs](const Candidate& c) { return !hasRoom(inputs[c.file].analysis, c); });
    const auto chosen = choose(std::move(candidates));
    if (chosen.empty())
    {
        std::printf("no held notes found\n");
        return 1;
    }

    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (renderer)
    {
        const bool written = writeRenderer(inputs, chosen, folder);
        std::printf(written ? "wrote %s\n" : "could not write to %s\n", folder.string().c_str());
        return written ? 0 : 1;
    }
    std::ofstream page(folder / "index.html", std::ios::binary), table(folder / "measurements.csv");
    page << pageHead;
    table
        << "example,file,at_seconds,note_seconds,percent,method,pitch_error_cents,likeness_recorded,likeness,"
           "level_db,render_ms\n";
    for (size_t e = 0; e < chosen.size(); ++e)
    {
        const auto& c = chosen[e];
        const auto& input = inputs[c.file];
        const auto& a = input.analysis;
        char id[64], about[512];
        std::snprintf(id, sizeof id, "%02zu-%s", e + 1, c.kind.c_str());
        const double seconds = static_cast<double>(c.note.start) / a.sampleRate;
        std::snprintf(about,
                      sizeof about,
                      "%s at %.1f s. A %.2f s note at %.0f Hz; the middle %.2f s stretches.",
                      input.name.c_str(),
                      seconds,
                      c.seconds,
                      engine::pitch::centsToHz(c.note.centre),
                      static_cast<double>(c.middle.end - c.middle.start) / a.sampleRate);
        std::printf("%s: %s breath %.1f dB, jitter %.2f%%, likeness %.2f, vibrato %.0f ct\n",
                    id,
                    about,
                    c.breath,
                    c.jitter,
                    c.likeness,
                    c.vibrato);
        const auto from =
            std::max<std::int64_t>(0, c.note.start - static_cast<std::int64_t>(1.2 * a.sampleRate));
        const auto to = std::min(a.length, c.note.end + static_cast<std::int64_t>(1.2 * a.sampleRate));
        bool written = writeWav(folder / (std::string(id) + "_recorded.wav"),
                                movedCopy(input.media, TimingMap{from, from + 1, 0}, from, to),
                                a.sampleRate);
        page << "{id:\"" << id << "\",title:\"" << id << "\",about:\"" << escaped(about) << "\",percents:[";
        for (const int percent : percents)
        {
            const auto r = renderBoth(input.media, a, c.middle, percent, from, to);
            const std::string base = std::string(id) + "_" + std::to_string(percent);
            written = written && writeWav(folder / (base + "_psola.wav"), r.psola, a.sampleRate) &&
                      writeWav(folder / (base + "_stretch.wav"), r.stretch, a.sampleRate);
            for (const auto* out : {&r.psola, &r.stretch})
            {
                const bool isPsola = out == &r.psola;
                const auto m = measure(input.media, a, r.map, r.outStart, *out, threads);
                table << id << ",\"" << input.name << "\"," << seconds << ',' << c.seconds << ',' << percent
                      << ',' << (isPsola ? "psola" : "stretch") << ',' << m.pitchError << ',' << c.likeness
                      << ',' << m.likeness << ',' << m.levelDb << ',' << (isPsola ? r.psolaMs : r.stretchMs)
                      << '\n';
            }
            page << percent << ',';
        }
        page << "]},\n";
        if (!written)
        {
            std::printf("could not write to %s\n", folder.string().c_str());
            return 1;
        }
    }
    page << pageTail;
    std::printf("wrote %s\n", (folder / "index.html").string().c_str());
    return 0;
}
