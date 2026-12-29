---
title: "Moving words in time"
description: "Pull a late word onto the beat, or hold a note longer, with the Time tool."
sidebar:
  order: 5
---

A word can be in tune and still be in the wrong place: a line that starts late, a
last note that lets go too soon. With the **Time** tool you can move the notes of a
vocal earlier or later and make them longer or shorter. The clip itself keeps its
length, and the words you leave alone stay where they were sung.

Northlight works with the notes it found, not with words. A word sung on several
notes is moved by selecting them all. If one note holds two words,
[split it](notes.md#splitting-and-joining) first.

## Moving a note

1. Open the vocal in the audio editor's **Pitch** mode (see
   [Opening a vocal](index.md#opening-a-vocal)).
2. Pick the **Time** tool, the last one, or press 6.
3. Drag a note sideways. Every selected note moves with it.

A tooltip shows how far the note now is from where it was sung, and the bar, beat and
tick where it starts: "+35 ms · 3.2.000". The consonant in front of a word goes along
with it. While you use the Time tool, a thin outline marks where each moved note was
recorded. Dragging up or down does nothing, so you cannot change the pitch by
accident.

![The Time tool in the audio editor: five sung notes, two of them moved later, each with a thin outline where it was recorded](../images/vocal-timing.webp)

From the keyboard, Alt+Left and Alt+Right move the selected notes 10 ms, with any
tool. Add Shift for 1 ms.

## Making a note longer or shorter

Drag a note's left or right edge. The edge lights up when the pointer is on it, and
the tooltip shows the new length against the recorded one: "Length 118%". The other
edge stays where it is.

Only the middle of the note stretches. Its first and last few hundredths of a second
keep their speed, so the way the singer starts and ends the note survives. Vibrato is
part of the recorded sound, so it slows down as a note gets longer; the
[Vibrato tool](shaping.md#vibrato) can calm it.

## Snapping to the grid

A dragged note snaps when its start comes close to a grid line, and a dragged edge
when that edge does. A line down the grid shows where it landed. The grid is the
arrange view's, and so is the snap switch. Hold Alt while dragging to place a note
freely.

The start of a note is where the voice starts, so the vowel lands on the beat and the
consonant comes just before it, as singers do.

Right-click a note for:

- **Snap start to grid**: moves the note so that it starts on the nearest grid line.
  With several notes selected (**Snap starts to grid**), each goes to its own line.
- **Reset timing**: puts the selected notes back where they were sung.

## Where the time comes from

The clip never changes length, so when a note moves, something beside it has to give:

- **Silence** between two notes gets shorter or longer.
- **A breath** between two notes stretches or squeezes, where there is no silence.
- **With neither**, the two notes are tied together. Moving the end of one moves the
  start of the next, so one gets longer as the other gets shorter. Both edges light up
  when you point at either.

There are limits, and a drag stops when it meets one. The lit edge changes colour and
the tooltip says why:

- **Shortest** or **Longest**: the stretching part of a note can play between half and
  twice its recorded length.
- **No room**: the silence, the breath or the note beside it can give no more.

Small moves of a few tens of milliseconds are the hardest to hear. Listen to the
breath as well as the word after a large one.

If a note will not move because the sound before it is marked as a consonant, check
[what the lane says](breaths.md#when-northlight-gets-it-wrong): a breath can give time
and a consonant cannot.

## Typing exact values

With notes selected, the [Inspector](shaping.md#the-inspector) (F5) shows **Moved**,
how much later the note starts than it was sung, and **Length**, as a percentage of
its recorded length. A value past a limit becomes the limit.
