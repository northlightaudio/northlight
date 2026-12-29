#include "engine/pitch/VocalRender.h"

#include "core/VocalTiming.h"
#include "engine/Gain.h"
#include "engine/Stretch.h"
#include "engine/pitch/BoxSmooth.h"

#include <algorithm>
#include <cmath>

namespace northlight::engine::pitch
{

namespace
{
constexpr double pi = 3.14159265358979323846;
constexpr int attackFrames = 12; // 60 ms of the note's start keeps its scoop
constexpr int releaseFrames = 8; // 40 ms of its end keeps its fall
constexpr int driftRadius = 16;  // frames: the drift is the pitch averaged over ~165 ms, twice
constexpr double spanMarginSeconds = 0.025;
constexpr double noteFadeSeconds = 0.010;
constexpr double segmentFadeSeconds = 0.015;
constexpr double breathFadeSeconds = 0.010; // between a stretched breath and its copied ends

bool joins(const core::VocalNote& a, const core::VocalNote& b) noexcept
{
    return a.end == b.start;
}

float smoothstep(float s) noexcept
{
    s = std::clamp(s, 0.0f, 1.0f);
    return s * s * (3.0f - 2.0f * s);
}

// Cubic (Catmull-Rom) read of x at a fractional position; zero outside.
float readAt(const std::vector<float>& x, double position) noexcept
{
    const auto i = static_cast<std::int64_t>(std::floor(position));
    const auto t = static_cast<float>(position - static_cast<double>(i));
    const auto n = static_cast<std::int64_t>(x.size());
    const auto at = [&](std::int64_t k) { return k >= 0 && k < n ? x[static_cast<size_t>(k)] : 0.0f; };
    const float p0 = at(i - 1), p1 = at(i), p2 = at(i + 1), p3 = at(i + 2);
    return p1 +
           0.5f * t *
               (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

// The gain the edit applies at each sample of [start, end): muted or turned-down
// notes and segments, faded over a few milliseconds inside their edges.
std::vector<float>
gainEnvelope(const core::VocalEdit& edit, double rate, std::int64_t start, std::int64_t end)
{
    std::vector<float> env(static_cast<size_t>(std::max<std::int64_t>(0, end - start)), 1.0f);
    const auto apply = [&](std::int64_t s, std::int64_t e, float gainDb, bool muted, double fadeSeconds)
    {
        if (e <= start || s >= end || e <= s)
            return;
        const float g = muted ? 0.0f : dbToGain(gainDb, static_cast<float>(processorFloorDb));
        const auto fade = std::max<std::int64_t>(
            1, std::min<std::int64_t>(static_cast<std::int64_t>(fadeSeconds * rate), (e - s) / 2));
        for (std::int64_t t = std::max(s, start); t < std::min(e, end); ++t)
        {
            float v = g;
            if (t < s + fade)
                v = 1.0f + (g - 1.0f) * static_cast<float>(t - s) / static_cast<float>(fade);
            else if (t >= e - fade)
                v = g + (1.0f - g) * static_cast<float>(t - (e - fade)) / static_cast<float>(fade);
            env[static_cast<size_t>(t - start)] *= v;
        }
    };
    for (const auto& n : edit.notes)
        if (n.muted || n.gainDb != 0.0f)
            apply(n.start, n.end, n.gainDb, n.muted, noteFadeSeconds);
    for (const auto& s : edit.segments)
        if (!s.isIdentity())
            apply(s.start, s.end, s.gainDb, s.muted, segmentFadeSeconds);
    return env;
}

bool changesPitch(const core::VocalNote& n) noexcept
{
    return n.target != n.centre || n.drift != 1.0f || n.vibrato != 1.0f;
}

// Everything that decides a span's samples: `from` to `to` is the recording it is made of.
std::uint64_t spanKey(const core::VocalEdit& edit,
                      const SpanPlan& s,
                      std::int64_t from,
                      std::int64_t to,
                      std::int64_t margin,
                      std::uint64_t mediaKey)
{
    std::uint64_t h = hashBytes(&mediaKey, sizeof mediaKey);
    const int version = PitchAnalysis::version;
    h = hashBytes(&version, sizeof version, h);
    h = hashBytes(&s.start, sizeof s.start, h);
    h = hashBytes(&s.end, sizeof s.end, h);
    h = hashBytes(&s.pitch, sizeof s.pitch, h);
    if (s.part != SpanPlan::Part::recorded)
    {
        const std::int64_t part[] = {static_cast<std::int64_t>(s.part), s.from, s.to};
        h = hashBytes(part, sizeof part, h);
    }
    if (s.part != SpanPlan::Part::silence && s.part != SpanPlan::Part::breath)
        for (const auto& n : edit.notes)
            if (n.end > from - margin && n.start < to + margin)
            {
                const float values[] = {
                    n.centre, n.target, n.drift, n.vibrato, n.gainDb, n.muted ? 1.0f : 0.0f};
                const std::int64_t times[] = {
                    n.start, n.end, n.transitionIn, n.transitionOut, n.startShift, n.endShift};
                h = hashBytes(values, sizeof values, h);
                h = hashBytes(times, sizeof times, h);
            }
    for (const auto& seg : edit.segments)
        if (seg.end > from && seg.start < to)
        {
            const float values[] = {seg.gainDb, seg.muted ? 1.0f : 0.0f};
            const std::int64_t times[] = {seg.start, seg.end};
            h = hashBytes(values, sizeof values, h);
            h = hashBytes(times, sizeof times, h);
        }
    return h;
}

// A retimed edit's spans, in played time, end to end where they meet: each group of
// linked notes with the breaths, consonants and silence edges that move with it, and the
// inside of each silence or breath that parts the groups. What plays as recorded gets none.
std::vector<SpanPlan> planRetimed(const PitchAnalysis& a, const core::VocalEdit& edit, std::uint64_t mediaKey)
{
    std::vector<SpanPlan> spans;
    const core::VocalTiming timing(edit, a.sampleRate);
    // The ends of the media stay put, whatever moved beside them.
    const auto playedAt = [&](std::int64_t recorded)
    {
        if (recorded <= 0 || recorded >= a.length)
            return std::clamp<std::int64_t>(recorded, 0, a.length);
        return std::clamp<std::int64_t>(
            std::llround(timing.played(static_cast<double>(recorded))), 0, a.length);
    };
    const auto add = [&](SpanPlan::Part part, std::int64_t from, std::int64_t to, size_t first, size_t last)
    {
        SpanPlan s;
        s.part = part;
        s.from = from;
        s.to = to;
        s.start = playedAt(from);
        s.end = playedAt(to);
        if (s.end <= s.start)
            return;
        bool changed = s.start != from || s.end != to;
        for (size_t i = first; i < last; ++i)
        {
            s.pitch = s.pitch || changesPitch(edit.notes[i]);
            changed = changed || !edit.notes[i].isIdentity();
        }
        for (const auto& seg : edit.segments)
            changed = changed || (!seg.isIdentity() && seg.end > from && seg.start < to);
        if (!changed)
            return;
        s.key = spanKey(edit, s, from, to, 0, mediaKey);
        spans.push_back(s);
    };
    std::int64_t from = 0;
    size_t first = 0;
    for (size_t i = 0; i <= edit.notes.size(); ++i)
    {
        const auto gap = core::vocaltiming::gapBefore(edit, i, a.sampleRate);
        if (!gap.flexible())
            continue;
        auto edge = core::vocaltiming::flexEdge(gap.flex.length(), a.sampleRate);
        if (gap.breath) // its crossfades lie in the ends that are copied
            edge -= std::min(static_cast<std::int64_t>(breathFadeSeconds * a.sampleRate), edge / 2);
        const auto inner = gap.flex.start + edge, outer = gap.flex.end - edge;
        add(SpanPlan::Part::phrase, from, inner, first, i);
        add(gap.breath ? SpanPlan::Part::breath : SpanPlan::Part::silence, inner, outer, i, i);
        from = outer;
        first = i;
    }
    add(SpanPlan::Part::phrase, from, a.length, first, edit.notes.size());
    return spans;
}

struct VoicedRun
{
    std::int64_t start, end;
};

std::vector<VoicedRun> voicedRuns(const PitchAnalysis& a, std::int64_t from, std::int64_t to)
{
    std::vector<VoicedRun> runs;
    const int frames = a.frames();
    int f = std::max(0, static_cast<int>(from / a.hop) - 1);
    const int last = std::min(frames, static_cast<int>(to / a.hop) + 2);
    while (f < last)
    {
        if (a.cents[static_cast<size_t>(f)] <= 0.0f)
        {
            ++f;
            continue;
        }
        int g = f;
        while (g < frames && a.cents[static_cast<size_t>(g)] > 0.0f)
            ++g;
        runs.push_back(VoicedRun{static_cast<std::int64_t>(f) * a.hop,
                                 std::min<std::int64_t>(a.length, static_cast<std::int64_t>(g) * a.hop)});
        f = g;
    }
    return runs;
}

// Pitch-synchronous overlap-add over one voiced run, mixed into `out` (which holds
// the original samples of the span starting at spanStart) where the shift is not 0.
void psolaRun(const std::vector<std::vector<float>>& media,
              const PitchAnalysis& a,
              const std::vector<float>& shift,
              VoicedRun run,
              std::int64_t spanStart,
              std::vector<std::vector<float>>& out)
{
    const auto first = std::lower_bound(a.marks.begin(), a.marks.end(), run.start);
    const auto last = std::lower_bound(a.marks.begin(), a.marks.end(), run.end);
    const auto count = static_cast<int>(last - first);
    if (count < 2)
        return;
    const std::int64_t* marks = &*first;
    const double rate = a.sampleRate;
    const auto shiftAt = [&](double t)
    {
        const double f = t / a.hop;
        const auto i = static_cast<std::int64_t>(std::floor(f));
        if (i < 0 || i >= static_cast<std::int64_t>(shift.size()))
            return 0.0f;
        const float s0 = shift[static_cast<size_t>(i)];
        const float s1 =
            i + 1 < static_cast<std::int64_t>(shift.size()) ? shift[static_cast<size_t>(i + 1)] : s0;
        return s0 + (s1 - s0) * static_cast<float>(f - static_cast<double>(i));
    };
    const auto periodAt = [&](int k)
    {
        // The spacing of the marks around mark k.
        const double left =
            k > 0 ? static_cast<double>(marks[k] - marks[k - 1]) : static_cast<double>(marks[1] - marks[0]);
        const double right = k + 1 < count ? static_cast<double>(marks[k + 1] - marks[k])
                                           : static_cast<double>(marks[k] - marks[k - 1]);
        return std::pair{std::clamp(left, rate / 1200.0, rate / 50.0),
                         std::clamp(right, rate / 1200.0, rate / 50.0)};
    };

    const auto maxPeriod = static_cast<std::int64_t>(rate / 50.0) + 2;
    const std::int64_t bufferStart = run.start - maxPeriod;
    const std::int64_t bufferEnd = run.end + maxPeriod;
    const auto bufferLength = static_cast<size_t>(bufferEnd - bufferStart);
    const size_t channels = out.size();
    std::vector<std::vector<float>> grains(channels, std::vector<float>(bufferLength, 0.0f));
    std::vector<float> weight(bufferLength, 0.0f);

    double t = static_cast<double>(marks[0]);
    int k = 0;
    const double end = static_cast<double>(marks[count - 1]) + 0.5;
    while (t <= end)
    {
        // The analysis mark nearest the synthesis time.
        while (k + 1 < count &&
               std::abs(static_cast<double>(marks[k + 1]) - t) <= std::abs(static_cast<double>(marks[k]) - t))
            ++k;
        while (k > 0 &&
               std::abs(static_cast<double>(marks[k - 1]) - t) < std::abs(static_cast<double>(marks[k]) - t))
            --k;
        const auto [left, right] = periodAt(k);
        const auto lo = static_cast<std::int64_t>(std::ceil(t - left));
        const auto hi = static_cast<std::int64_t>(std::floor(t + right));
        for (std::int64_t j = lo; j <= hi; ++j)
        {
            if (j < bufferStart || j >= bufferEnd)
                continue;
            const double u = static_cast<double>(j) - t;
            const double w =
                u < 0.0 ? 0.5 * (1.0 + std::cos(pi * u / left)) : 0.5 * (1.0 + std::cos(pi * u / right));
            if (w <= 0.0)
                continue;
            const double source = static_cast<double>(marks[k]) + u;
            const auto index = static_cast<size_t>(j - bufferStart);
            for (size_t ch = 0; ch < channels; ++ch)
                grains[ch][index] += static_cast<float>(w) * readAt(media[ch % media.size()], source);
            weight[index] += static_cast<float>(w);
        }
        const double ratio = std::exp2(std::clamp(static_cast<double>(shiftAt(t)), -1200.0, 1200.0) / 1200.0);
        const double period = 0.5 * (left + right);
        t += std::max(8.0, period / ratio);
    }

    // Where the shift is 0 (more than 15 ms from any shifted frame) the original
    // plays; the mix eases between the two over a frame.
    const int frames = a.frames();
    const auto runFrame0 = static_cast<int>(run.start / a.hop);
    const auto runFrame1 = std::min(frames, static_cast<int>((run.end + a.hop - 1) / a.hop));
    std::vector<float> active(static_cast<size_t>(std::max(0, runFrame1 - runFrame0)) + 1, 0.0f);
    for (int f = runFrame0; f < runFrame1; ++f)
        if (std::abs(shift[static_cast<size_t>(f)]) > 0.5f)
            for (int g = std::max(runFrame0, f - 3); g <= std::min(runFrame1 - 1, f + 3); ++g)
                active[static_cast<size_t>(g - runFrame0)] = 1.0f;
    const auto mixAt = [&](std::int64_t sample)
    {
        const double f = static_cast<double>(sample) / a.hop - runFrame0;
        const auto i = static_cast<std::int64_t>(std::floor(f));
        if (i < 0)
            return active.empty() ? 0.0f : active[0];
        if (i + 1 >= static_cast<std::int64_t>(active.size()))
            return active.size() >= 2 ? active[active.size() - 2] : 0.0f;
        const float m0 = active[static_cast<size_t>(i)], m1 = active[static_cast<size_t>(i + 1)];
        return m0 + (m1 - m0) * static_cast<float>(f - static_cast<double>(i));
    };

    const auto spanLength = static_cast<std::int64_t>(out[0].size());
    const std::int64_t from = std::max(bufferStart, spanStart);
    const std::int64_t to = std::min(bufferEnd, spanStart + spanLength);
    for (std::int64_t j = from; j < to; ++j)
    {
        const float mix = mixAt(std::clamp(j, run.start, run.end - 1));
        if (mix <= 0.0f)
            continue;
        const auto index = static_cast<size_t>(j - bufferStart);
        const double ratio = std::exp2(
            std::clamp(static_cast<double>(shiftAt(static_cast<double>(j))), -1200.0, 1200.0) / 1200.0);
        // Outside the first and last marks the grains thin out: the original fills in.
        float coverage = 1.0f;
        if (j < marks[0] || j > marks[count - 1])
            coverage = std::clamp(static_cast<float>(weight[index] / ratio), 0.0f, 1.0f);
        for (size_t ch = 0; ch < channels; ++ch)
        {
            auto& o = out[ch][static_cast<size_t>(j - spanStart)];
            const float original = o;
            const float shifted =
                static_cast<float>(grains[ch][index] / ratio) + (1.0f - coverage) * original;
            o = original + mix * (shifted - original);
        }
    }
}
} // namespace

std::uint64_t hashBytes(const void* data, size_t size, std::uint64_t seed) noexcept
{
    auto h = seed;
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i)
    {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

std::vector<float> shiftCurve(const PitchAnalysis& a, const core::VocalEdit& edit)
{
    const int frames = a.frames();
    std::vector<float> shift(static_cast<size_t>(frames), 0.0f);
    if (a.hop <= 0)
        return shift;
    const auto& notes = edit.notes;
    const auto frameOf = [&a, frames](std::int64_t sample)
    { return std::clamp(static_cast<int>((sample + a.hop / 2) / a.hop), 0, frames); };

    for (size_t i = 0; i < notes.size(); ++i)
    {
        const auto& n = notes[i];
        const int fs = frameOf(n.start), fe = n.end >= a.length ? frames : frameOf(n.end);
        if (fe <= fs)
            continue;
        const bool joinedBefore = i > 0 && joins(notes[i - 1], n);
        const bool joinedAfter = i + 1 < notes.size() && joins(n, notes[i + 1]);
        const int len = fe - fs;
        const int tIn = joinedBefore ? std::min(len / 2, static_cast<int>(n.transitionIn / a.hop)) : 0;
        const int tOut = joinedAfter ? std::min(len / 2, static_cast<int>(n.transitionOut / a.hop)) : 0;
        const float base = n.shift();
        if (n.drift == 1.0f && n.vibrato == 1.0f)
        {
            std::fill(shift.begin() + fs, shift.begin() + fe, base);
            continue;
        }
        std::vector<float> dev(static_cast<size_t>(len), 0.0f);
        for (int f = fs; f < fe; ++f)
            if (a.cents[static_cast<size_t>(f)] > 0.0f)
                dev[static_cast<size_t>(f - fs)] = a.cents[static_cast<size_t>(f)] - n.centre;
        const auto drift = boxSmooth(dev, driftRadius);
        const int coreStart = fs + tIn, coreEnd = fe - tOut;
        const int coreLen = std::max(1, coreEnd - coreStart);
        const int attack = std::min(attackFrames, coreLen / 3);
        const int release = std::min(releaseFrames, coreLen / 3);
        for (int f = fs; f < fe; ++f)
        {
            float w = 1.0f;
            if (f < coreStart || f >= coreEnd)
                w = 0.0f;
            else if (attack > 0 && f < coreStart + attack)
                w = static_cast<float>(f - coreStart) / static_cast<float>(attack);
            else if (release > 0 && f >= coreEnd - release)
                w = static_cast<float>(coreEnd - f) / static_cast<float>(release);
            const float d = drift[static_cast<size_t>(f - fs)];
            const float v = dev[static_cast<size_t>(f - fs)] - d;
            shift[static_cast<size_t>(f)] = base + w * ((n.drift - 1.0f) * d + (n.vibrato - 1.0f) * v);
        }
    }
    // Transitions: the shift glides from one joined note's to the next's.
    for (size_t i = 0; i + 1 < notes.size(); ++i)
    {
        const auto& left = notes[i];
        const auto& right = notes[i + 1];
        if (!joins(left, right) || left.shift() == right.shift())
            continue;
        const int join = frameOf(left.end);
        int lo =
            join - std::min(static_cast<int>(left.transitionOut / a.hop), (join - frameOf(left.start)) / 2);
        int hi =
            join + std::min(static_cast<int>(right.transitionIn / a.hop), (frameOf(right.end) - join) / 2);
        if (hi - lo < 4) // never a step: at least 20 ms of glide
        {
            lo = std::max(frameOf(left.start), join - 2);
            hi = std::min(frameOf(right.end), join + 2);
        }
        for (int f = lo; f < hi; ++f)
        {
            const float s = smoothstep((static_cast<float>(f - lo) + 0.5f) / static_cast<float>(hi - lo));
            shift[static_cast<size_t>(f)] = left.shift() + (right.shift() - left.shift()) * s;
        }
    }
    return shift;
}

std::vector<float> editedCents(const PitchAnalysis& a, const std::vector<float>& shift)
{
    std::vector<float> out(a.cents.size(), 0.0f);
    for (size_t f = 0; f < out.size(); ++f)
        if (a.cents[f] > 0.0f)
            out[f] = a.cents[f] + (f < shift.size() ? shift[f] : 0.0f);
    return out;
}

std::vector<SpanPlan> planSpans(const PitchAnalysis& a, const core::VocalEdit& edit, std::uint64_t mediaKey)
{
    std::vector<SpanPlan> spans;
    if (!edit.active() || a.hop <= 0)
        return spans;
    if (edit.isRetimed())
        return planRetimed(a, edit, mediaKey);
    const auto margin = static_cast<std::int64_t>(spanMarginSeconds * a.sampleRate);
    const auto& notes = edit.notes;
    // Phrases: runs of joined notes.
    for (size_t i = 0; i < notes.size();)
    {
        size_t j = i + 1;
        while (j < notes.size() && joins(notes[j - 1], notes[j]))
            ++j;
        bool pitch = false, gain = false;
        for (size_t k = i; k < j; ++k)
        {
            pitch = pitch || changesPitch(notes[k]);
            gain = gain || notes[k].muted || notes[k].gainDb != 0.0f;
        }
        if (pitch || gain)
            spans.push_back(SpanPlan{std::max<std::int64_t>(0, notes[i].start - margin),
                                     std::min(a.length, notes[j - 1].end + margin),
                                     pitch});
        i = j;
    }
    for (const auto& s : edit.segments)
        if (!s.isIdentity())
            spans.push_back(SpanPlan{s.start, s.end, false});
    std::sort(
        spans.begin(), spans.end(), [](const SpanPlan& x, const SpanPlan& y) { return x.start < y.start; });
    std::vector<SpanPlan> merged;
    for (const auto& s : spans)
    {
        if (!merged.empty() && s.start < merged.back().end)
        {
            merged.back().end = std::max(merged.back().end, s.end);
            merged.back().pitch = merged.back().pitch || s.pitch;
        }
        else
            merged.push_back(s);
    }
    for (auto& s : merged)
        s.key = spanKey(edit, s, s.start, s.end, margin, mediaKey);
    return merged;
}

namespace
{
using Channels = std::vector<std::vector<float>>;

float sampleAt(const std::vector<float>& x, std::int64_t i) noexcept
{
    return i >= 0 && i < static_cast<std::int64_t>(x.size()) ? x[static_cast<size_t>(i)] : 0.0f;
}

double meanSquare(const Channels& x, std::int64_t from, std::int64_t to) noexcept
{
    double sum = 0.0;
    for (const auto& ch : x)
        for (auto i = from; i < to; ++i)
            sum += static_cast<double>(sampleAt(ch, i)) * sampleAt(ch, i);
    return sum / static_cast<double>(std::max<std::int64_t>(1, to - from));
}

// The span's audio in recorded time: pitch and gain edits, nothing moved.
RenderedSpan renderRecorded(const std::vector<std::vector<float>>& media,
                            const PitchAnalysis& a,
                            const core::VocalEdit& edit,
                            const std::vector<float>& shift,
                            std::int64_t from,
                            std::int64_t to,
                            bool pitch)
{
    RenderedSpan out;
    out.start = from;
    const auto length = std::max<std::int64_t>(0, to - from);
    const size_t channels = std::max<size_t>(1, media.size());
    out.channels.assign(channels, std::vector<float>(static_cast<size_t>(length), 0.0f));
    if (media.empty())
        return out;
    for (size_t ch = 0; ch < channels; ++ch)
    {
        const auto& src = media[ch];
        for (std::int64_t i = 0; i < length; ++i)
        {
            const std::int64_t j = from + i;
            out.channels[ch][static_cast<size_t>(i)] =
                j >= 0 && j < static_cast<std::int64_t>(src.size()) ? src[static_cast<size_t>(j)] : 0.0f;
        }
    }
    if (pitch)
        for (const auto& run : voicedRuns(a, from, to))
            if (run.end > from && run.start < to)
                psolaRun(media, a, shift, run, from, out.channels);
    const auto env = gainEnvelope(edit, a.sampleRate, from, to);
    for (auto& ch : out.channels)
        for (size_t i = 0; i < ch.size(); ++i)
            ch[i] *= env[i];
    return out;
}

// A voiced run (notes [first, last), joined) with a stretched note in it, over the moved
// copy already in `out`. `edited` is the span in recorded time.
void stretchRun(const Channels& media,
                const RenderedSpan& edited,
                const core::VocalEdit& edit,
                size_t first,
                size_t last,
                double rate,
                RenderedSpan& out)
{
    // The run on its own, so that the library meets normal speed on both sides of it and
    // not the squeezed or stretched silences beyond.
    core::VocalEdit run;
    run.analysisVersion = edit.analysisVersion;
    run.notes.assign(edit.notes.begin() + static_cast<std::ptrdiff_t>(first),
                     edit.notes.begin() + static_cast<std::ptrdiff_t>(last));
    if (media.empty())
        return;
    const core::VocalTiming timing(run, rate);
    const auto playedAt = [&timing](std::int64_t recorded)
    { return static_cast<std::int64_t>(std::llround(timing.played(static_cast<double>(recorded)))); };

    const auto fade = std::max<std::int64_t>(2, static_cast<std::int64_t>(noteFadeSeconds * rate));
    const auto from = std::max(playedAt(run.notes.front().start) - fade / 2, out.start);
    const auto to = std::min(playedAt(run.notes.back().end) + fade / 2, out.start + out.length());
    if (to <= from)
        return;
    const auto editedEnd = edited.start + edited.length();
    auto stretched = stretchAlong(
        static_cast<int>(out.channels.size()),
        rate,
        from,
        to,
        [&](int ch, std::int64_t at)
        {
            const auto c = static_cast<size_t>(ch);
            return at >= edited.start && at < editedEnd ? sampleAt(edited.channels[c], at - edited.start)
                                                        : sampleAt(media[c], at);
        },
        [&timing](double t) { return timing.recorded(t); });

    // The library loses a little level as it stretches: each stretched note gets it back,
    // eased in and out over its middle.
    for (size_t i = 0; i < run.notes.size(); ++i)
    {
        if (run.notes[i].startShift == run.notes[i].endShift)
            continue;
        const auto middle = core::vocaltiming::middleOf(run, i, rate);
        const auto start = std::max(playedAt(middle.start), from), end = std::min(playedAt(middle.end), to);
        const double was =
            meanSquare(edited.channels, middle.start - edited.start, middle.end - edited.start);
        const double is = meanSquare(stretched, start - from, end - from);
        if (end - start < 8 || was <= 1.0e-12 || is <= 1.0e-12)
            continue;
        const auto gain = static_cast<float>(std::clamp(std::sqrt(was / is), 0.5, 2.0));
        const auto ease = static_cast<float>(std::min(0.05 * rate, static_cast<double>(end - start) / 4.0));
        for (auto t = start; t < end; ++t)
        {
            const float w = smoothstep(static_cast<float>(std::min(t - start, end - t)) / ease);
            for (auto& ch : stretched)
                ch[static_cast<size_t>(t - from)] *= 1.0f + w * (gain - 1.0f);
        }
    }

    for (size_t c = 0; c < out.channels.size(); ++c)
        for (auto t = from; t < to; ++t)
        {
            const float mix =
                std::min(1.0f, static_cast<float>(std::min(t - from, to - t)) / static_cast<float>(fade));
            auto& o = out.channels[c][static_cast<size_t>(t - out.start)];
            o += mix * (stretched[c][static_cast<size_t>(t - from)] - o);
        }
}

RenderedSpan renderPhrase(const Channels& media,
                          const PitchAnalysis& a,
                          const core::VocalEdit& edit,
                          const std::vector<float>& shift,
                          const SpanPlan& plan)
{
    const auto edited = renderRecorded(media, a, edit, shift, plan.from, plan.to, plan.pitch);
    const core::VocalTiming timing(edit, a.sampleRate);
    RenderedSpan out;
    out.start = plan.start;
    out.channels.assign(edited.channels.size(),
                        std::vector<float>(static_cast<size_t>(plan.end - plan.start), 0.0f));
    for (std::int64_t t = plan.start; t < plan.end; ++t)
    {
        const auto at = static_cast<std::int64_t>(std::llround(timing.recorded(static_cast<double>(t))));
        for (size_t c = 0; c < out.channels.size(); ++c)
            out.channels[c][static_cast<size_t>(t - plan.start)] =
                sampleAt(edited.channels[c], at - edited.start);
    }
    const auto& notes = edit.notes;
    for (size_t i = 0; i < notes.size();)
    {
        size_t j = i + 1;
        bool stretched = notes[i].startShift != notes[i].endShift;
        for (; j < notes.size() && joins(notes[j - 1], notes[j]); ++j)
            stretched = stretched || notes[j].startShift != notes[j].endShift;
        if (stretched && notes[i].start >= plan.from && notes[j - 1].end <= plan.to)
            stretchRun(media, edited, edit, i, j, a.sampleRate, out);
        i = j;
    }
    return out;
}

// The inside of a silence made shorter by a cut in its middle, or longer by room tone laid
// from pieces of itself. Both ends run on from the sound beside them.
RenderedSpan renderSilence(const Channels& media,
                           const PitchAnalysis& a,
                           const core::VocalEdit& edit,
                           const std::vector<float>& shift,
                           const SpanPlan& plan)
{
    const auto edited = renderRecorded(media, a, edit, shift, plan.from, plan.to, false);
    const auto had = edited.length(), has = plan.end - plan.start;
    RenderedSpan out;
    out.start = plan.start;
    out.channels.assign(edited.channels.size(), std::vector<float>(static_cast<size_t>(has), 0.0f));
    if (had <= 0)
        return out;
    if (has == had) // only moved
    {
        out.channels = edited.channels;
        return out;
    }
    // Unrelated noise keeps its level when it is faded by power, not by amplitude.
    const auto fade = std::min(static_cast<std::int64_t>(0.010 * a.sampleRate), std::min(had, has) / 2);
    const auto turn = [](double s) { return 0.5 * pi * std::clamp(s, 0.0, 1.0); };
    // The start of the recording plays up to `leave`, its end from `arrive`.
    const auto shorter = std::min(had, has);
    const auto leave = shorter / 2 + fade / 2, arrive = has - (shorter - shorter / 2) - fade / 2;
    const bool grows = has > had;
    std::vector<std::int64_t> grains;
    const auto length = std::min(static_cast<std::int64_t>(0.040 * a.sampleRate), had) / 2 * 2;
    const auto step = length / 2;
    const auto bed = leave - fade; // where the room tone comes in
    if (grows && step > 0)
    {
        // Seeded by the silence itself, so every render of it is the same.
        auto state = hashBytes(&plan.from, sizeof plan.from, hashBytes(&plan.to, sizeof plan.to));
        for (auto at = bed - step; at < has; at += step)
        {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            grains.push_back(
                static_cast<std::int64_t>((state >> 33) % static_cast<std::uint64_t>(had - length + 1)));
        }
    }
    const auto soft = static_cast<double>(std::max<std::int64_t>(1, fade));
    for (size_t c = 0; c < out.channels.size(); ++c)
    {
        const auto& x = edited.channels[c];
        // After a small move the two sides of the splice are nearly the same sound, and
        // add up to more than unrelated ones would.
        double both = 0.0, one = 1.0e-20, other = 1.0e-20;
        for (auto t = arrive; t < arrive + fade; ++t)
        {
            const double p = sampleAt(x, t), q = sampleAt(x, had - has + t);
            both += p * q;
            one += p * p;
            other += q * q;
        }
        const double alike = std::max(0.0, both / std::sqrt(one * other));
        for (std::int64_t t = 0; t < has; ++t)
        {
            double head = std::cos(turn(static_cast<double>(t - bed) / soft));
            double tail = std::sin(turn(static_cast<double>(t - arrive) / soft));
            const double tooLoud = std::sqrt(1.0 + 2.0 * alike * head * tail);
            head /= tooLoud;
            tail /= tooLoud;
            double v = head * sampleAt(x, t) + tail * sampleAt(x, had - has + t);
            if (!grains.empty() && t >= bed && t < arrive + fade)
            {
                const double level = std::sqrt(std::max(0.0, 1.0 - head * head - tail * tail));
                const auto k = (t - bed) / step, within = (t - bed) % step;
                const double s = turn((static_cast<double>(within) + 0.5) / static_cast<double>(step));
                const auto at = [&](std::int64_t grain, std::int64_t offset)
                { return sampleAt(x, grains[static_cast<size_t>(grain)] + offset); };
                v += level * (std::cos(s) * at(k, step + within) + std::sin(s) * at(k + 1, within));
            }
            out.channels[c][static_cast<size_t>(t)] = static_cast<float>(v);
        }
    }
    return out;
}

// The inside of a breath, made shorter or longer by stretching all of it at one speed. Its
// two ends are the recording, crossfaded into the stretched sound.
RenderedSpan renderBreath(const Channels& media,
                          const PitchAnalysis& a,
                          const core::VocalEdit& edit,
                          const std::vector<float>& shift,
                          const SpanPlan& plan)
{
    const auto had = plan.to - plan.from, has = plan.end - plan.start;
    if (has == had || had <= 0 || media.empty()) // only moved, or nothing to stretch
    {
        auto moved = renderRecorded(media, a, edit, shift, plan.from, plan.from + has, false);
        moved.start = plan.start;
        return moved;
    }
    // With its gain, and as much on both sides as the library looks at.
    const auto around = static_cast<std::int64_t>(0.5 * a.sampleRate);
    const auto edited = renderRecorded(media, a, edit, shift, plan.from - around, plan.to + around, false);
    const auto fade =
        std::min(static_cast<std::int64_t>(breathFadeSeconds * a.sampleRate), std::min(had, has) / 3);
    const auto from = static_cast<double>(plan.from + fade), start = static_cast<double>(plan.start + fade);
    const auto inside = static_cast<double>(had - 2 * fade), plays = static_cast<double>(has - 2 * fade);
    RenderedSpan out;
    out.start = plan.start;
    out.channels = stretchAlong(
        static_cast<int>(edited.channels.size()),
        a.sampleRate,
        plan.start,
        plan.end,
        [&edited](int ch, std::int64_t at)
        { return sampleAt(edited.channels[static_cast<size_t>(ch)], at - edited.start); },
        [&](double t)
        {
            const double into = t - start;
            if (into <= 0.0)
                return from + into;
            return into >= plays ? from + inside + into - plays : from + into * inside / plays;
        });
    for (size_t c = 0; c < out.channels.size(); ++c)
        for (std::int64_t i = 0; i < fade; ++i)
        {
            const float mix = static_cast<float>(i) / static_cast<float>(fade);
            const auto ease = [&](std::int64_t at, std::int64_t recorded)
            {
                auto& o = out.channels[c][static_cast<size_t>(at)];
                const float copied = sampleAt(edited.channels[c], recorded - edited.start);
                o = copied + mix * (o - copied);
            };
            ease(i, plan.from + i);
            ease(has - 1 - i, plan.to - 1 - i);
        }
    return out;
}
} // namespace

RenderedSpan renderSpan(const std::vector<std::vector<float>>& media,
                        const PitchAnalysis& analysis,
                        const core::VocalEdit& edit,
                        const std::vector<float>& shift,
                        const SpanPlan& plan)
{
    switch (plan.part)
    {
        case SpanPlan::Part::phrase:
            return renderPhrase(media, analysis, edit, shift, plan);
        case SpanPlan::Part::silence:
            return renderSilence(media, analysis, edit, shift, plan);
        case SpanPlan::Part::breath:
            return renderBreath(media, analysis, edit, shift, plan);
        case SpanPlan::Part::recorded:
            break;
    }
    return renderRecorded(media, analysis, edit, shift, plan.start, plan.end, plan.pitch);
}

} // namespace northlight::engine::pitch
