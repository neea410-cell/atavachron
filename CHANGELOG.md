# Changelog

What each public version of Atavachron changed, the newest first. The archives and their checksums are in
[Releases](https://github.com/neea410-cell/atavachron/releases).

## 0.8.0a - Japanese documentation only - 2026-12-29

- 日本語：[README](README_JA.md) · [ユーザーガイド（PDF・29ページ）](https://github.com/neea410-cell/atavachron/releases/download/v0.8.0/Atavachron-User-Guide-JA.pdf) · [アルゴリズム解説](docs/ALGORITHMS_JA.md)
- Added [Japanese installation and recovery notes](vst3/package/README_JA.txt). The PDF is attached to the 0.8.0 release.
- No new plug-in build. The version, audio engine, presets and existing downloads are unchanged.

## 0.8.0 - 2026-12-27

Lines in time with the host, 38 new presets, a MIDI pedal, and Morph as a host parameter. 0.7 was not released; what it
was to bring is here.

### Added

- Host sync moves the 16 rhythmic factory presets with the host's tempo, pattern and all. Pressed in the window it puts
  the delay times of any preset on the nearest notes, in one step of undo.
- *In time* and *Snap to grid* (right-click Host sync): delay times to notes, tap points to a grid of 1/4 to 1/64,
  straight or triplet. *Notes...* and *Milliseconds* on Time, Tap and Speed in every layout.
- 38 presets, 82 and 88-124 of the list, with a parameter of their own in VST3 hosts, *New Patch*.
- One strip under the window for Expression, macros, patterns, the randomizer, Morph, demos and routing. The window grows
  and nothing is covered.
- EXP marks: Expression moves the macros you mark, in every preset. Each preset has its own marks, kept in the project.
- A MIDI input (VST3): CC11 and CC4 move Expression, CC1 Morph, CC20-27 the macros; CC70, CC71 and Program Change call
  presets.
- *Morph* as a host parameter, the same in playback and offline at any buffer size; sweeps in bars; Expression can move
  Morph.
- *Revert to factory* with the preset's tempo and notes.
- The user bank is locked while it is written, keeps its previous version as `user.bank.bak`, and reports conflicts
  instead of overwriting.
- An Audio Unit project keeps the window's view.

### Changed

- *Blank* is preset 128, it was 82; *Loop Sampling 1-3*, once 88-90, are no longer in the list. Projects and lanes that
  play them sound as before.
- An unedited rhythmic factory preset follows the host's tempo when Host sync is on, in old projects too. Rhythm Delay 1
  moved two of its lines by 2 ms and 1 ms, onto notes.
- A note too long for the delay memory is halved until it fits, instead of being cut at the memory's end.
- Delay Time (macro C2, and Expression where it is marked) moves a loop on a note too, from note to note.
- The fixed Expression pedals of 25 presets gave way to EXP marks. A project that automates Expression in one of them
  sounds different away from 50 %.
- Save and Save as keep the sound as heard, with what the macros and Expression do to it, and put them back to 50 %.
- Morph no longer moves the macros and leaves Host sync alone; dragging it is no longer a step of undo.
- A new instance opens in Modern.

### Fixed

- A project shows and saves its own names of user presets, not those of the bank on the computer that opens it.

### Known limitations

- macOS and Linux are alpha: checked automatically, not yet used much in real sessions.
- MIDI has been tried by hand in Cubase only.
- The Audio Unit has no *New Patch* and no MIDI input: choose the new presets in the window, assign a pedal with Learn.

## 0.6.0 - 2026-12-19

### Added

- macOS (alpha): VST3 and Audio Unit in one archive, for Apple Silicon and Intel. The Audio Unit plays the bits of the
  VST3.

## 0.5.0 - 2026-12-19

### Added

- Linux x86-64 (alpha): VST3, its window plain X11 drawn with Cairo.

## 0.4.5 - 2026-12-17

### Changed

- On the arrival map a link between circles that touch is drawn as a small loop with an arrow, instead of being hidden
  under them. Sound and presets are as before.

## 0.4.4 - 2026-12-16

The first public release: VST3 for Windows, 64-bit.
