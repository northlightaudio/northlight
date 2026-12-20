---
title: "Haar"
description: "A synth for long drones and texture."
sidebar:
  order: 6
---

Haar is made for notes you hold: drones under a song, beds of sound for film, slow textures that keep changing for as long as the key is down. It is named after the sea fog that rolls in on Scotland's east coast. It plays up to eight notes at once, though one is often enough.

Add it from the **+** menu with **MIDI track > With a new instrument > Haar** (see [MIDI tracks and instruments](../midi/midi-tracks.md)). Then draw one long note, or hold a key, and give it time: the default sound takes four seconds to arrive.

![Haar's face: six wires strung across a foggy sea with a ratio at the left of each, the Tuning and Octave chips in its corner, and below it six panels of knobs for the strings, texture, movement, tone, envelope and space](../images/haar.webp)

## How Haar makes a sound

Every note is six **strings**. Two are tuned to the note itself, and four more sit at pure intervals above or below it: a fifth, an octave and so on. Pure intervals are exact whole-number ratios, such as 3/2 for a fifth, so they lock together without the slight roughness of a piano's tuning.

Haar then pulls the strings a tiny amount out of tune on purpose. Two nearly equal pitches swell and fade against each other, which is called **beating**, and it is what makes a drone feel alive. Around the strings is a **texture** of noise that rings at the same note, and all of it moves slowly, never repeating, into a long reverb.

## The sea

Each wire across the display is one string, the lowest at the bottom, with its ratio to the note at the left. A wire swings as wide as its string is loud at that moment. The two wires marked **1** are the pair on the note: they swing together when the beating is loudest and apart when it is quietest.

- **Drag across** to set the **Beat**, and **up and down** for the **Balance**.
- The **Tuning** chip chooses the intervals: **Unison**, **Octaves**, **Fifth**, **Fourth**, **Minor**, **Major**, **Seventh** or **Overtones**.
- The **Octave** chip moves the whole instrument, −3 to +2 octaves.

The display is still when Haar is silent. With reduced motion on, the wires follow the sound but the scene does not drift.

Knobs drag up or down (Shift for fine), take the mouse wheel, and reset with a double-click.

## Strings

| Control | What it does |
|---|---|
| **Balance** | How loud the four upper strings are against the pair on the note. At 0 only the pair sounds. |
| **Beat** | How fast the pair beats, 0 to 8 Hz. It is the same speed on every key. At 0.1 Hz a swell takes ten seconds; above about 4 Hz it becomes a flutter. |
| **Shape** | The strings' wave: a soft sine at the left, a bright saw in the middle, a hollow square at the right. |
| **Sub** | A sine an octave below the note, for weight. |
| **Width** | How far apart the strings are in the stereo field. |
| **Stagger** | At 0 the strings arrive together. Turned up, they enter one after another across the rise. |

## Texture

The chip beside the caption chooses what the texture is made of: **Wind** (gusts of noise), **Bow** (the scrape of hair on a string), **Rain** (single drops that ring) or **Dust** (the crackle of an old record).

| Control | What it does |
|---|---|
| **Level** | How loud the texture is. |
| **Density** | For Wind, how steady it blows; for Bow, how firmly it grips; for Rain and Dust, how many grains fall. |
| **Focus** | Low is plain noise, coloured a little. High makes it ring clearly at the note. |
| **Height** | How far above the note it rings, 0 to 5 octaves. |

## Movement

Haar has no LFO. Each part drifts to a new random place, then another, so a long note never loops.

| Control | What it does |
|---|---|
| **Pace** | About how long each drift takes, from 1 second to 2 minutes. |
| **Swell** | How far each string's loudness drifts. At 100% strings can fade out completely and return. |
| **Sway** | How far the filter drifts, up to two octaves either way. |
| **Waver** | How far each string's pitch drifts, up to a quarter of a semitone. |

## Tone

| Control | What it does |
|---|---|
| **Cutoff** | The low-pass filter on the strings, 40 Hz to 16 kHz. The sub and the texture are not filtered. |
| **Reso** | Emphasis at the cutoff. |
| **Key track** | How much the cutoff follows the note, so high notes stay as bright as low ones. |
| **Drive** | Warm saturation. On the Seventh and Minor tunings, high settings growl. |

## Envelope

| Control | What it does |
|---|---|
| **Rise** | How long a note takes to arrive, up to 60 seconds. |
| **Fall** | How long it takes to fade after you let go, up to 60 seconds. |
| **Velocity** | How much playing harder makes a note louder. |
| **Level** | Haar's output level, −60 to +6 dB. |

## Space

| Control | What it does |
|---|---|
| **Decay** | How long the reverb rings, 1 to 60 seconds. |
| **Shimmer** | Turns part of the reverb up an octave each time it goes round, so the tail climbs. |
| **Damping** | Darkens the tail: high frequencies above this die away sooner. |
| **Mix** | How much of the reverb you hear against the dry sound. |

Haar also follows the pitch bend wheel (±2 semitones), the mod wheel and channel pressure (both add vibrato) and the sustain pedal.

## Presets

Step through them with the arrows in the preset bar or click the name for the list; it reads **Custom** once you change a setting. Save your own from the same menu (see [Presets](../effects/presets.md)).

- **Haar**: the default, a fifth in the fog with a little wind.
- **Standing Stones**: low, bowed and driven, with the strings entering one by one.
- **Deep Water**: almost all sub and very slow, for underneath everything.
- **Rain on Slate**: quiet strings under ringing drops.
- **Singing Wires**: pure overtones that rise and sink on their own, like a singing bowl.
- **Reed Organ**: steady, close and quick to speak, like a shruti box.
- **Peat Smoke**: a dark minor drone with crackle and wandering pitch.
- **Last Light**: bright and mostly reverb, climbing as it fades.
- **Wreck**: a heavily driven seventh, for dread.

## Tips

- **Draw one long note** rather than several short ones. Over a chord change, hold the note that belongs to both chords.
- **For a bed under a song**, set **Beat** below 0.3 Hz and **Pace** above 20 seconds, and lower **Cutoff** until the vocal is clear.
- **For texture alone**, set **Balance** and **Sub** to 0, **Cutoff** low and the texture's **Level** high.
- **Low notes stack up.** With long reverb, change notes slowly, or lower **Mix** and **Decay** so the old note does not blur into the new one.
