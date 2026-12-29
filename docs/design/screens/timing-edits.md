# 15. Vocal timing edits

**Status: done.** Every step of [Build order](#build-order) is built. Extends [pitch-editing.md](pitch-editing.md).

Moving and stretching the notes of a vocal in time, inside pitch mode: pull a late
word onto the beat, hold a last note longer, shorten one that hangs over. The
consonants keep their natural length, and everything outside the words around the
edit stays exactly where it was.

## Summary

- Each note gets a **played position** beside its recorded one. A note is moved by
  its body and stretched by its edges, with a new **Time** tool.
- **The clip never changes length.** The silence around a phrase gives or takes the
  time, or the breath where there is no silence; with neither, the neighbouring notes
  stretch. Editing one word
  never shifts the rest of the song.
- **Signalsmith Stretch does the stretching**, after the in-house PSOLA renderer has
  made the pitch edits. A breath that gives time
  goes through it too; consonants and silences never do.
- The audio thread does not change: it still reads finished spans over the media.

The editor works on notes, because the analysis finds notes and not words. A word
sung on several notes is moved by selecting them; a note that holds two words is
split first, as for pitch.

## Two kinds of time

- **Recorded time:** a position in the media, in samples at the project rate. The
  analysis and every existing `start` and `end` use it.
- **Played time:** where that sound now plays, on the same scale, before the clip's
  own stretch.

The **timing map** converts between them. It is continuous, always increasing, and
the identity wherever nothing was retimed.

**Decision:** played time has the same length as the media, and a clip's
`sourceOffset` and length select played time. The edited source is then a drop-in
replacement for the media, as it is for pitch edits, so trims, splits, fades, clip
stretch, bounce and freeze keep working on it. The cost is that code which reads the
media directly must go through the map (see [Other readers](#other-readers-of-the-media)).

## Model

`core::VocalNote` gains two fields, in samples, both 0 by default:

| Field | Meaning |
|---|---|
| `startShift` | how much later (or, negative, earlier) the note starts than recorded |
| `endShift` | the same for its end |

A move changes both equally; a stretch changes one. `isIdentity()` and
`changesSound()` take them into account. They are written to the project file only
when not 0, and `Project::schemaVersion` goes up by one. Edits go out as
`SetVocalEdit`, so undo needs nothing new.

Segments (breaths, consonants, silence) store no timing. Theirs follows from the
notes around them, so the two cannot disagree.

**Decision:** shifts, not absolute played positions, so a default of 0 means
"as recorded" and older files need no conversion.

## How the time is shared out

### Between notes

The longest silence of at least 60 ms in a gap is its **flexible** part. Between two
notes with no such silence, it is the longest breath of at least 100 ms.

| The gap between two notes | What happens |
|---|---|
| Has a flexible silence | What comes before the silence moves with the note before; what comes after moves with the note after. The silence takes up the difference, down to 60 ms |
| Has a flexible breath and no such silence | The same, and the breath stretches: it plays between a third and twice its length, and never under 60 ms |
| Has neither ("sunset": a consonant and no pause) | The gap keeps its length, and the two notes are **linked** through it: the end of one and the start of the next move together |
| Is no gap: the notes join | Linked: one edge, shared |

So the "s" of "sun" travels with its vowel, and so does a breath between a
silence and the phrase. Linked notes always have equal shifts on the two sides of the link; the edit
functions keep it so. If the silence or breath between two notes is marked as a consonant after
they were moved apart, the longest part of the gap goes on taking up the difference, so
neither note jumps.

Before the first note and after the last one, the end of the media counts as a
silence that can grow (digital silence) but not shrink. A breath there goes along with
its note.

**Decision:** breaths give time because singers leave little silence. Of the 273 gaps
between notes in seven real takes, 8 hold a long enough silence and 182 more only a
breath. How far the end of a note of at least 0.3 s can be dragged, of 107 notes:

| Reaches | Only silences give | Breaths give too |
|---|---|---|
| 125% | 29 | 61 |
| 150% | 10 | 38 |
| 200% | 3 | 19 |

The analysis calls most soft sound between notes a breath, so this also covers room noise
and the tails of words. In a blind listen to ten such gaps
(`northlight_retime_listen --breaths`), stretching the breath sounded better than cutting
or filling it as a silence, which would clip a word's tail. The limits stay near what was
heard there: 35 to 150% of the breath's length.

### Inside a note

A note's first 60 ms and last 40 ms keep their recorded speed (each at most a third
of the note), and the middle takes the whole change. That protects scoops, falls and
the voiced consonants that sit inside notes. It applies only where a note meets
unvoiced sound: at a join between two notes there is no protected part, so splitting
a stretched note does not change how it plays, unless the split is so close to an
end that the "at most a third" rule shortens a protected part.

**Limits:** the middle of a note plays between half and twice its recorded length. A
drag stops at the first limit it meets, in the dragged notes or in a linked
neighbour, or when a silence is down to 60 ms (its two copied
ends and the crossfade between them, see [Rendering](#rendering)), or at a breath's limits. Nothing pushes further notes along.

## Rendering

**Decision:** Signalsmith Stretch, chosen after the listening check, where this spec
first proposed PSOLA. PSOLA lengthens a note by repeating pitch periods, so its breath
repeats too, which can buzz. On ten held notes from real takes
(`northlight_retime_listen`):

| | PSOLA | Signalsmith Stretch |
|---|---|---|
| How alike neighbouring periods of breath are at 200%, two breathy notes (as recorded: 0.19) | 0.36 and 0.46 | 0.19 and 0.22 |
| Median pitch error at 75 to 200%, two rough notes | 6 to 28 cents | 2 to 6 cents |
| Level lost at 200% | none | 0.3 to 0.9 dB |
| Slowest render of one note | 8 ms | 40 ms |

It is already a dependency, for clip stretch. Pitch edits stay with PSOLA, which keeps
the formants.

A span is rendered in two stages:

1. **Pitch and gain, in recorded time.** `renderSpan` as it is today, unchanged. Slides,
   drift and vibrato therefore stay on the sound they belong to.
2. **Retiming.** The result is laid out in played time through the map.

A span with no timing edits stops after the first stage. In the second stage:

- **A note that is only moved** is copied, sample for sample, to its new place.
- **A voiced run with a stretched note in it** goes through the library whole, at a rate
  that follows the map, so only the middles of the stretched notes change speed. There
  is no splice inside the voice. The result crossfades over 10 ms into the copied sound
  at the run's two ends, where the voice stops. This is what the listening check played.
- **Consonants, and breaths beside a flexible silence,** are copied to their new place.
- **A flexible breath** keeps its first and last 25 ms, and the rest goes through the
  library at one speed, crossfading over 10 ms into the copied ends.
- **A flexible silence** keeps its first and last 25 ms. When it shrinks, the middle
  is cut with a 10 ms crossfade. When it grows, the middle is filled with
  overlapping 40 ms grains of the same room tone, from positions seeded by the
  silence itself, so there is no audible loop.

Details that matter:

- **Settling.** The library starts 250 ms before the run and reads past its end, and
  only the run is kept. Its input and output latencies are allowed for when choosing
  what to feed it, or the note would land late.
- **Repeatable.** It is seeded with a constant, as the clip stretch is, so a bounce
  matches playback.
- **Stereo.** Both channels go through one instance, so the image holds.
- **Level.** Each stretched note gets one make-up gain, eased in and out over its
  middle, that brings it back to its recorded level. The first listening check did
  not have this; the second did.
- **Pitch and time together** means two processes on one note. The first
  listening check covered stretching only; the second covered both.
- **A stretched clip** (`AudioClip::stretch`) puts a retimed note through the library a
  second time. Accepted for the first version.

**Vibrato slows down as a note is stretched**, because it is part of the recorded
sound. At the 2× limit a 6 Hz vibrato would become 3 Hz. The first version accepts
that, and the Vibrato tool can reduce it. Keeping the vibrato's own rate is deferred.

### Spans

- Spans are planned in played time. A retimed group of linked notes, with the
  consonants and breaths attached to it, is one span; the middle of each changed
  silence or breath is another. They meet end to end inside the copied 25 ms, so moving one
  phrase does not render the next one again.
- A span's key covers the shifts, including the neighbours' shifts for a silence or breath.
- **While new timing renders, the clip's whole previous set of spans plays on.**
  Today each span falls back on its own, by matching its start and length. With
  timing, mixing old and new spans could drop a word or play it twice, so the swap
  waits until every new span is ready.
- The stretch service needs no change: it lays the spans over the media, and both
  have the same length as before.

## Other readers of the media

These read the media file directly, or place notes with their recorded times. After a
retiming they would be wrong.

| Reader | Change |
|---|---|
| Waveforms in the arrange view and the audio editor | Look peaks up through the map, or a moved word is drawn where it no longer plays |
| Audio editor: notes, curves, the breath lane, hit tests, lasso, audition | Draw and test in played time; a split converts back to recorded time |
| Correct to key, chord-aware (`chordTonesUnder`) | Look for chords where the note plays |
| Normalise, Convert to MIDI, the tempo guess | Read the clip's edited source instead of the file |
| Open in Sampler | Unchanged: the Sampler plays the file as recorded, as it already does with pitch edits |

Reading the edited source also means that Normalise, Convert to MIDI and the tempo guess
hear pitch and gain edits, which they ignored before. That is a visible change, in the
changelog. They wait for the clip's renders (`VocalService::finishedSourceFor`).

Take lanes need no change: a comp plays its takes without vocal edits, so a take draws
as recorded.

## The Time tool

The sixth tool button in pitch mode, after Breath, key 6, so keys 1 to 5 keep their
meaning. Its icon is a note over an arrow that points left and right. Its tooltip: "Time: drag a note to move it, its edge to stretch it (6)".

| Gesture | Result | Undo step |
|---|---|---|
| Drag a note's body sideways | Moves every selected note by the same amount | Move timing |
| Drag a note's edge | Moves that edge; the note stretches. Works on one note, whatever is selected | Stretch note |
| Drag a join, or an edge linked through a consonant | Moves the shared edge; one note gets longer and the other shorter | Stretch note |
| Double-click a note or a join | Splits or merges, as with the Pitch tool | Split note / Merge notes |
| Alt while dragging | No snapping | |

- **An edge** is 6 px wide, inside the note, and at most a quarter of the note's
  width, so a short note can still be moved.
- **Selected notes move as one block.** Unselected notes between them that are linked
  on both sides stretch or move as the rules above say.
- **Merging** keeps the outer edges. The timing of the edge between the two is lost.
- **Vertical movement does nothing**, so a timing edit never changes the pitch by
  accident.
- Selecting, lasso, audition and right-click work as with the Pitch tool.

### Snapping

The dragged edge snaps to the arrange view's grid setting, and follows its snap
on/off. For a move, that is the start of the note under the pointer. It snaps within
6 px, so in-between positions need no modifier, and a 1 px `snapGuide` line shows
the target through the grid.

**Decision:** the note itself lands on the grid, where
[interaction.md 10.3](../interaction.md) would keep a moved clip's offset to it. The
offset is what the user is trying to remove. A note starts where the voice starts,
so the vowel lands on the beat and the consonant comes just before it, which is how
singers place words.

### Keys and menu

- **Alt+Left / Alt+Right** move the selected notes 10 ms (with Shift, 1 ms), with any
  tool. This matches Up / Down for pitch.
- The note menu gains **Snap start to grid** (with several notes, each to its own
  line; notes that are linked stretch or shrink to meet) and **Reset timing**. Each acts on the
  selection and is one undo step. Reset timing also returns the edges linked to it. Where
  a neighbour that stays moved is in the way, it goes back as far as the limits allow.
- The existing pitch reset leaves timing alone.

### Inspector

The Vocal note card gains two typeable fields:

- **Moved** (ms, "+35 ms"): how far the start is from where it was recorded.
- **Length** (%, "118%", with the length in ms in the tooltip): the whole note against
  its recorded length. Typing keeps the start and moves the end.

With several notes, both follow the card's rule: Moved moves them all by the same
amount, and Length sets each to the same percentage. Milliseconds here, in the tooltip
and for the keys are as heard, so on a stretched clip they include its stretch.

A value beyond a limit is set to the limit.

### States

| State | Look |
|---|---|
| Hover, body | Left/right resize cursor on the body; the note's normal hover |
| Hover, edge | A 2 px `textPrimary` bar on that edge, 3 px taller than the note each way (the notes themselves are `accent`, so an `accent` bar would not show). Linked edges light together |
| Dragging | The note and everything it stretches preview live. The tooltip gives how far the note now is from where it was recorded, and its new start ("+35 ms · 3.2.000") or the length ("Length 118%") |
| At a limit | The edge stops and its bar turns `warning`. The tooltip says why: "Shortest", "Longest" or "No room" |
| Retimed note | An outline in `textTertiary` at 1 px marks the recorded position, drawn with the Time tool only |
| Past the clip's edge | Allowed; the part outside dims as today and does not play. The tooltip adds "past the clip's end" (or "start") |
| Rendering | The previous sound plays on. No spinner, as for pitch |

With nothing selected, the info bar reads: "Drag a note to move it, its edge to
stretch it (Alt: no snap)."

Reduce motion needs nothing here: no part of this animates.

## Where the code goes

| Part | Where |
|---|---|
| Timing map: built from a `VocalEdit`, converts both ways | `src/core/VocalTiming.*`, so the UI and the engine share it |
| Edit functions: move, set an edge, reset, limits, links | `src/engine/pitch/VocalOps.*` |
| The retiming stage, silences, breaths, span planning | `src/engine/pitch/VocalRender.*` |
| Stretching a run at a rate that follows the map | `src/engine/Stretch.*`, beside `stretchAudio`, so the library stays in one place |
| Swapping a whole set of spans | `VocalService::sourceFor` |
| Gesture rules: edges, snapping | `src/ui/audioeditor/TimeEditing.*`, tested without the editor |

Waveform painting looks the map up once per column, so the map is a sorted list of
points walked forwards, not searched per column. It is built when the edit changes,
not while painting.

## Build order

1. **Listening check. Done.** `tests/hardware/RetimeListenTool.cpp` rendered ten held
   notes at 50 to 400% with both methods; Signalsmith Stretch was chosen.
2. **The model, the map, the edit functions and the file format. Done.**
3. **Rendering and the span swap**, through playback, bounce, freeze and clip stretch.
   **Done**, with a second listen (`northlight_retime_listen --renderer`) for what the
   first did not cover: the make-up gain, and notes both stretched and pitch-edited.
4. **The other readers. Done.** `--retime-vocal` retimes a clip for captures.
5. **Breaths that give time. Done**, with a third listen
   (`northlight_retime_listen --breaths`) to choose how.
6. **The Time tool, keys, menu, Inspector and manual page. Done.**
   `--audio-editor-tool 6` picks the tool for captures.

Steps 2 to 5 changed nothing a user could reach, so the tool appeared only when what it
does was also drawn and bounced correctly.

## Acceptance

- **Null rule:** with every shift at 0, the output is bit-identical to today's.
- **Moves:** a note that is only moved, away from its silences, is bit-identical to
  the recording at its new place.
- **Stretches:** on synthetic voices at 50 to 200%, edges land within 10 ms
  of their target, pitch stays within 5 cents, a note's level within 0.5 dB, formants are
  kept (LPC distance, as for pitch edits), and no step at an edge exceeds the click
  threshold.
- **Consonants** keep their length to the sample.
- **Locality:** nothing changes beyond the silences or breaths around the edited group.
- **The map** is increasing and converts there and back within a sample, for random
  edits. The edit functions never leave a limit or a link broken.
- **Pitch and time together:** a note both raised and stretched meets both targets, within
  the tolerances of each added together.
- **Span swap:** while a new timing renders, the source plays only the old set, then
  only the new one, under the real-time allocation hook.
- **Clips:** splitting or trimming a retimed clip changes no sample that still plays.
  Bounce matches playback, with and without clip stretch.
- **Commands and file:** apply, undo and redo; a round trip; a file without the new
  fields opens unchanged.
- **Screen:** every state above captured at 100% and 200%. The arrange view and the
  audio editor with a retimed clip stay within the
  [UI performance budgets](../../ui-performance.md).

## Deferred

- Quantise timing for a whole clip, with a strength, as Correct to key does for pitch.
- Matching a double's timing to a lead vocal.
- Keeping the vibrato's rate when a note is stretched.
- Joining the timing edit and the clip's own stretch into one pass.
- Moving a consonant or a breath on its own.
- Pushing later phrases along ("ripple"). It would change the clip's length.
- Polyphonic material and drums. These rules rely on a single voice.

## Open questions

1. Is 2× enough for holding a last note? The listening check rendered 3× and
   4× too, but no limit was picked from it.
