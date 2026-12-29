#pragma once

#include "core/Vocal.h"

// A small vocal edit for the timing tests, at 48 kHz (48 samples = 1 ms):
//
//   silence  s   note 1   note 2  t  note 3   silence   breath  note 4   silence
//   0       450 500     1000    1500 1600    2100      2700    3000     3500    4000 ms
//
// Notes 1 and 2 join; a consonant with no pause links 2 and 3; a silence of 600 ms and
// the breath after it lie between 3 and 4.
namespace northlight::test
{

inline constexpr double timingRate = 48000.0;
constexpr core::SamplePosition ms(double milliseconds)
{
    return static_cast<core::SamplePosition>(milliseconds * 48.0);
}

inline core::VocalEdit timingPhrase()
{
    using Kind = core::VocalSegmentKind;
    core::VocalEdit edit;
    edit.analysisVersion = 1;
    const auto note = [&edit](core::Id id, double start, double end)
    {
        core::VocalNote n;
        n.id = id;
        n.start = ms(start);
        n.end = ms(end);
        edit.notes.push_back(n);
    };
    const auto segment = [&edit](core::Id id, double start, double end, Kind kind)
    {
        core::VocalSegment s;
        s.id = id;
        s.start = ms(start);
        s.end = ms(end);
        s.kind = kind;
        edit.segments.push_back(s);
    };
    note(1, 500, 1000);
    note(2, 1000, 1500);
    note(3, 1600, 2100);
    note(4, 3000, 3500);
    segment(11, 0, 450, Kind::silence);
    segment(12, 450, 500, Kind::consonant);
    segment(13, 1500, 1600, Kind::consonant);
    segment(14, 2100, 2700, Kind::silence);
    segment(15, 2700, 3000, Kind::breath);
    segment(16, 3500, 4000, Kind::silence);
    return edit;
}

// The same with no silence between notes 3 and 4: a breath of 900 ms joins them.
inline core::VocalEdit breathyPhrase()
{
    auto edit = timingPhrase();
    edit.segments[3].end = edit.segments[4].end;
    edit.segments[3].kind = core::VocalSegmentKind::breath;
    edit.segments.erase(edit.segments.begin() + 4);
    return edit;
}

} // namespace northlight::test
