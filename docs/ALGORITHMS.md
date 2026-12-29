# How Atavachron works

**English** · [Русский](ALGORITHMS_RU.md) · [日本語](ALGORITHMS_JA.md)

Atavachron is an eight-line modulation delay. Its sound engine is a re-implementation of the eight-band delay of the
Yamaha UD-Stomp, written from the owner's manual and from measurements of a Yamaha MagicStomp, which has the same
eight-band delays and the same controls. The engine was written for a hardware pedal (Electrosmith Daisy Seed);
this repository holds the plug-in for Windows, macOS (VST3 and Audio Unit) and Linux that is built around it. The pedal's firmware is not part of it.

This document explains the algorithms: what the engine computes, why it computes it that way, how the laws of the
controls were found, and how the plug-in around the engine is built. The user guide
(`vst3/package/Atavachron-User-Guide-EN.pdf`) explains how to use it.

Contents

1. [Repository map](#1-repository-map)
2. [Signal flow](#2-signal-flow)
3. [Delay memory, groups and time](#3-delay-memory-groups-and-time)
4. [Reading a tap](#4-reading-a-tap)
5. [The feedback loop](#5-the-feedback-loop)
6. [Filters](#6-filters)
7. [Modulation](#7-modulation)
8. [Routing between lines](#8-routing-between-lines)
9. [Levels, pan and output](#9-levels-pan-and-output)
10. [Smoothing and switching](#10-smoothing-and-switching)
11. [What is measured and what is assumed](#11-what-is-measured-and-what-is-assumed)
12. [The plug-in](#12-the-plug-in)
13. [The editor](#13-the-editor)
14. [Verification](#14-verification)
15. [Building](#15-building)

## 1. Repository map

| Path | What it is |
|---|---|
| `src/ud_types.h` | The patch: eight bands (lines) and the mix, in the original's units (knobs 0..10, times in ms) |
| `src/ud_scales.h` | Every law from a knob value to a physical quantity: gain, Hz, ms. The only file to change when a measurement changes |
| `src/ud_engine.h` | The DSP engine. No hardware, no allocation, fully `constexpr` |
| `src/ud_control.h`, `src/ud_pedal.h` | The pedal around the engine: assignable controllers, patch changes, tap tempo; the plug-in runs it as it is |
| `src/hardware.h` | Constants of the pedal's board that the pedal logic refers to |
| `src/factory_patches.*`, `src/factory_patch_names.inc`, `src/pedal_patches.h` | The 90 factory patches as data |
| `host/pedal_on_board.h` | The pedal without its board, as the plug-in plays it |
| `host/wav.h`, `host/png.h` | Small WAV and PNG writers used by the checks |
| `vst3/multitap_vst3.cpp` | The VST3 plug-in and its editor, one translation unit |
| `vst3/new_presets.h` | The new presets of 0.8 as data; the compiler refuses a wrong entry |
| `vst3/graph_spread.h` | Layout of overlapping circles on the arrival map |
| `vst3/platform_posix.h`, `vst3/platform_x11.h` | What Linux needs of Windows' types, and the few Xlib and Cairo functions the window calls |
| `vst3/vst3_check.cpp`, `vst3/vst3_check_x11.h`, `vst3/vst3_check_mac.h` | A minimal VST3 host that loads the built plug-in and tests it; on Linux it drives the window through X, on macOS through AppKit |
| `vst3/sync_check.cpp`, `vst3/tempo_check.cpp`, `vst3/morph_check.cpp`, `vst3/compat_check.cpp`, `vst3/bank_check.cpp` | Checks of one thing each: notes and which preset plays; the sound against earlier releases; Morph and its cost; projects between versions; the user bank |
| `vst3/platform_mac.h`, `vst3/float_mode.h` | The few Objective-C runtime, CoreFoundation, CoreGraphics and CoreText functions the Mac window calls; small numbers taken for zero on x86-64 and ARM64 alike |
| `vst3/au_wrapper.h`, `vst3/au_check.cpp`, `vst3/mac/` | The Audio Unit (v2) - a VST3 host inside the plug-in - its check against the VST3, and the bundles' Info.plist |
| `vst3/build_mac.sh`, `.github/workflows/macos.yml` | Building and checking the Mac version on a Mac, and on GitHub's Macs |
| `vst3/build.ps1` | Build, checks and validation |
| `vst3/package/` | The texts of the release archive |
| `vst3/docs/guide/` | The user guide: HTML source, pictures, PDF build script |
| `reference/vst3_c_api/` | Steinberg's VST3 C API header and its license |

## 2. Signal flow

```
input L+R / 2 --EFFECT LEVEL--+--> every line whose source is IN
                              |
one line (or one GROUP of neighbouring lines sharing a delay memory):

  arriving --INPUT--(+)--> HIGH CUT --> LOW CUT --> soft limit --> [ delay memory, TIME long ] --+
                     ^                                               |            |             |
                     +------------------- FEEDBACK <-----------------+ at TIME    |             |
                                                                                  v at TAP % of TIME,
                                                                                    one tap per line
                                                       PHASE --> LEVEL --> PAN --> wet mix L / R

  what the line passes to a line that listens to it = arriving + its tap at its LEVEL

wet mix --output gate--(+)--> output gain --> soft ceiling --> output L / R
                        ^
input L / R --DIRECT LEVEL, DIRECT PAN
```

The engine processes one sample at a time across all lines. Lines are processed in an order where every source is
computed before the line that listens to it, so a chain of eight lines adds no block delay between its stages
(section 8).

## 3. Delay memory, groups and time

The original has 32 768 samples of memory per band at 44.1 kHz and keeps 2 048 of them free. The engine keeps those
proportions in milliseconds, whatever the sample rate:

```math
T_{seg} = \frac{32768}{44.1}\ \text{ms} = 743.04\ \text{ms}, \qquad T_{margin} = \frac{2048}{44.1}\ \text{ms} = 46.44\ \text{ms}
```

A line on its own can be delayed by up to $`T_{seg} - T_{margin} \approx 696`$ ms. **GROUP** joins neighbouring lines
into one delay memory made of their segments; a group of $`n`$ lines reaches $`n \cdot T_{seg} - T_{margin}`$: about 1.4 s
for two lines and 5.9 s for all eight. The first line of a group (the head) owns the shared settings - time, filters,
feedback, source and input switch. Every member keeps its own tap position, modulation, phase, pan and level, so one
long memory can be read at eight places.

Each group is a ring buffer with one write cursor. Memory for all eight segments is allocated once by the caller (on
the pedal, in SDRAM); the engine never allocates.

When a delay time changes, the read position glides towards the new value (section 10), which bends the pitch of what
is in the line, as a tape delay does. A line that is switched off keeps writing silence into its memory, so that when
it is switched on again it does not replay sound from long ago.

A patch change on the pedal is done in steps, because emptying the whole memory at once would take milliseconds inside
the audio interrupt: the wet output fades out in 5 ms, the engine halts and empties 256 samples of memory with every
sample played (the whole memory in about 23 ms at 48 kHz), then the new patch is loaded and the output fades in. The dry
sound plays on throughout.

## 4. Reading a tap

A line is heard at **TAP** % of its group's time:

```math
t_{heard} = \frac{TAP}{100} \cdot TIME
```

Two cases are read differently.

- **A tap that nothing moves** is read on the nearest whole sample, without interpolation. Its repeats are exact copies,
  and FEEDBACK 10 can circulate for ever without any loss. The error is at most half a sample (about 10 us).
- **A modulated tap** is read with 4-point cubic Hermite (Catmull-Rom) interpolation. Within one sample of the write
  point, where four points do not exist yet, it falls back to linear interpolation.

Position precision matters for modulation. A 32-bit float holds a 300 ms delay at 48 kHz only to about 1/1000 of a
sample, and a 5 s delay to 1/64 - a sweep moving in such steps is heard as noise on high notes. The read position is
therefore kept as a whole number of samples plus a fraction, and the modulation is added to the fraction only. The
fraction is a small number and keeps its precision: about 1/100 000 of a sample for a chorus sweep, 1/4000 for the
deepest sweep.

## 5. The feedback loop

The signal written into the memory is

```math
w = a \cdot g_{in} + g_{fb} \cdot r
```

where $`a`$ is what arrives from the source, $`g_{in}`$ the input switch (faded, not cut), $`r`$ what is read back at the
loop's own read point, and $`g_{fb}`$ the feedback gain. The loop is read where the head line's modulation has moved its
TIME, so modulation also moves the feedback point, as in the original.

The FEEDBACK law is linear on the original's knob scale (section 9): $`g_{fb} = steps/255`$, so 10.0 is exactly 1, 8.0 is
0.8 and 5.0 is 127/255.

After the filters, $`w`$ passes a soft limit that is linear up to full scale and then bends towards twice full scale:

```math
y = \begin{cases} x, & |x| \le k \\ \mathrm{sign}(x)\left(k + \dfrac{(c-k)(|x|-k)}{(|x|-k)+(c-k)}\right), & |x| > k \end{cases}
\qquad k = 1,\ c = 2
```

This keeps a loop with FEEDBACK 10 and added input bounded instead of growing without limit, and leaves normal levels
untouched.

## 6. Filters

**HIGH CUT** and **LOW CUT** are one-pole filters in the loop, before the memory, so the first repeat is filtered too and
every further repeat a little more. They are integrated with the trapezoidal rule (a topology-preserving one-pole):

```math
s = (x - z)\,g, \qquad y_{LP} = z + s, \qquad z \leftarrow y_{LP} + s, \qquad g = \frac{\tau}{1+\tau}
```

and the high-pass of LOW CUT is $`x - y_{LP}`$.

Both scales are logarithmic and meet at 1 kHz at 10.0, the only point the manual gives. The ends were measured:

```math
f_{LC}(v) = 20 \cdot 50^{v/10}\ \text{Hz}, \qquad f_{HC}(v) = 20000 \cdot 0.05^{v/10}\ \text{Hz}, \qquad v \in [0.1, 10]
```

The measured device does not compute a tangent: it uses $`\pi f / 44100`$ directly. Its filter is therefore 3 dB down not
at $`f`$ but at

```math
f_{-3\,dB} = \frac{44100}{\pi} \arctan\frac{\pi f}{44100}
```

998 Hz for 1 kHz, 9.3 kHz for 11 kHz. The engine reproduces exactly that frequency at its own sample rate:

```math
\tau = \tan\left(\frac{44100}{f_s} \arctan\frac{\pi f}{44100}\right)
```

so at 44.1 kHz it is the original's filter exactly, and at other rates the corners stay where they were.

The measured high cut also brings a fixed shelf with it, at every setting: a pole at 3535.5 Hz and a zero at 5 kHz,
which takes up to 3 dB off the top ($`-1.8`$ dB at 5 kHz, $`-3`$ dB at 20 kHz). It is implemented as
$`y = y_{LP,p} + \frac{\tau_p}{\tau_z} (x - y_{LP,p})`$. With the shelf, the audible $`-3`$ dB point of HIGH CUT at 0.1 is
7.2 kHz, not 19.4 kHz. The user guide has a chart of both filters.

## 7. Modulation

**Rate.** Each line has a 32-bit phase accumulator. The original turns its modulation in steps of
$`44100 / 2^{20} \approx 0.04206`$ Hz; SPEED 10.0 is 208 steps, 8.748 Hz. SPEED below 10 follows the common knob curve
(section 9) and is truncated to whole steps, so SPEED up to 1.2 stands still and 1.3 is the slowest that moves (one turn
in about 24 s). The rate is kept in double precision; a float would hold a slow rate only to a few percent.

**Waves.** Every wave is 0 at the start of its turn.
- Sine: an odd 7th-order polynomial on a quarter wave, accurate to $`2 \cdot 10^{-4}`$.
- Triangle.
- Saw up and saw down: the measured saw does not jump back. For 31/32 of the turn the delay moves one way, and in the
  remaining 1/32 it returns, 31 times faster. A jump would click; the return sweeps the pitch instead.

**Depth.** DEPTH moves the tap by a share of the delay it is heard at, not by a fixed time:

```math
\Delta t = 0.9872 \cdot C(DEPTH) \cdot \min\left(t_{heard} - \tfrac{1}{44.1}\text{ ms},\ 46.44\ \text{ms}\right)
```

where $`C`$ is the knob curve. A sweep can therefore never reach "no delay", and a chorus on 24..48 ms with DEPTH 2.5
moves by about 3 % of its delay, 0.7..1.4 ms each way. DEPTH 10 on any delay above 46.5 ms moves by 45.8 ms.

**Sync.** A line can follow another line's modulation. It then has no rate of its own: it takes the other line's phase
plus an offset, and its SPEED becomes that offset (0..10 is 0..360°). Chains of followers resolve to the line that runs
on its own.

**Continuity.** The modulation starts when the power comes on (in the plug-in: when the host activates it) and runs on
across patch changes, as on the original. A line whose rate is zero keeps its place in the turn and the offset its DEPTH
gave it. When a patch is recalled, lines that it stops while their DEPTH is up are put at the start of their turn, where
they rest exactly on TIME (see section 11 for why).

**Tempo sync** is an addition of the plug-in: a line's rate can be set in Hz from a note value and the tempo, exactly,
instead of in 0.042 Hz steps, and its phase can be aligned to the song position. TIME and TAP can be notes as well
(section 12).

## 8. Routing between lines

**CONNECT** chooses what a line hears: the input or another line. What a line passes on is

```math
send = a + LEVEL \cdot tap
```

the signal it received plus its own delayed tap, after its LEVEL and its PHASE. The manual describes the passed signal as
"the original sound mixed with the delay sound", and of 24 candidate rules this is the only one that reproduces the
measured "8 band series delay" of the MagicStomp. A line turned down to nothing passes only the signal it received.
Pan does not reduce what is passed on: the larger of the two output gains is used.

Groups are sorted topologically before processing, so every source is computed earlier in the same sample than the
lines that listen to it. A ring of lines listening to each other has no such order; it is opened at its lowest group,
which then takes the input instead. The editor shows that opened link.

## 9. Levels, pan and output

**The knob scale.** The original keeps each knob on a scale of 0..255 and truncates: a value $`v`$ in tenths becomes

```math
steps = \left\lfloor \frac{10v \cdot 255}{100} \right\rfloor
```

so 5.0 is step 127, not half way, and 9.5 is step 242 (measured: FEEDBACK 9.5 repeats at 0.9490 = 242/255).

**The level curve.** LEVEL, EFFECT LEVEL and DIRECT LEVEL share one measured curve, which also sets the share used by
DEPTH and SPEED. It is a table in dB at every 0.5 of the knob, interpolated linearly in dB between its points and
linearly in amplitude from 0.5 down to silence:

| Knob | 0.5 | 1 | 1.5 | 2 | 2.5 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| dB | −70 | −50 | −40 | −34 | −30 | −27 | −21 | −16 | −12 | −8 | −4 | −2 | 0 |

LEVEL 5.0 is therefore about −16 dB, not half: the levels in a patch are further apart than their numbers suggest.

**Pan** is a balance, not a constant-power law: the side a line is panned to stays at full level and the other side is
turned down; in the centre both sides are at full level, so a centred line at LEVEL 10 is as loud as the direct sound in
each output. The gain curve is measured at five points (0.112, 0.341, 0.348, 0.699 and 1 at 25, 63, 64, 102 and 127
steps from the silent end) and drawn straight between them. The scale has no step at its centre, so +5.0 and −5.0 are not
exactly mirror images, as measured.

**Input and output.** The two inputs are summed to mono for the lines. The direct sound goes left to left and right to
right at DIRECT LEVEL and DIRECT PAN. On the pedal the output passes a soft ceiling (linear up to 0.75 of full scale,
then bending towards it) to protect the converter; the plug-in emulates the device without its converters and does not
apply that ceiling.

## 10. Smoothing and switching

Every continuous value glides to its target with a one-pole step:

```math
v \leftarrow v + \max\left(\alpha (v_t - v),\ \varepsilon\right), \qquad \alpha = 1 - e^{-1/(T f_s)}
```

with a minimum step $`\varepsilon`$ towards the target. Without that floor a float stops short of its target for good,
because the last steps become smaller than it can resolve; with it the value arrives exactly and in a known time. That
matters: a bypass must become the input bit for bit, and a level must reach exactly 0 dB.

| Value | $`T`$ | Minimum step |
|---|---|---|
| Gains (levels, feedback, pan, input) | 5 ms | $`10^{-6}`$ per sample |
| Delay time | 40 ms | 1/16 sample per sample |
| Modulation depth | 20 ms | $`10^{-6}`$ of the delay |

Things that switch on and off - the wet output, the input, the direct sound - move in a straight line and are fully on
or off after exactly 5 ms.

## 11. What is measured and what is assumed

The manual gives only anchors: FEEDBACK 10 repeats for ever, LEVEL 10 is as loud as the direct sound, both filters cut
at 1 kHz at 10 and are off at 0, TAP is a percentage, a synced line's SPEED is its phase with 5.0 at 180°, SPEED 0 stops
the modulation. Everything between the anchors had to be measured.

The laws were first fitted to the factory patches, then measured on a MagicStomp in two bench sessions: test signals
were played through it and through the engine, and both recordings were analysed by the same scripts. Measured:

- both filter laws, the shelf, the CONNECT rule, how lines sum, the saw's return;
- the level curve at 19 settings, each within 0.01 dB; SPEED at nine settings within 0.02 %, and the three that stand
  still; DEPTH at eleven settings within 0.2 %; PAN at eight positions within 0.001; FEEDBACK at three settings.

Of 116 compared lines of the two reports, three differ: a phase the device had accumulated before the session, LEVEL
0.1 below the device's noise, and one deliberate choice. That choice: on the device, a line that stands still with its
DEPTH up keeps whatever offset it had when a patch is sent to it. Some factory patches make that impossible to accept -
"Steel Drum" tunes six resonators with DEPTH 10 and SPEED 0, and would be out of tune in a new way on every recall. The
engine therefore puts such lines at the start of their turn on recall (`kRecallRestsStoppedBands`).

Whether a UD-Stomp behaves exactly like the MagicStomp has not been measured; the MagicStomp is the closest available
device. Alternatives for the uncertain points are compile-time switches in `src/ud_scales.h`, so they can be tried by ear.
The bench recordings themselves are not part of this repository.

## 12. The plug-in

**Structure.** VST3 is a set of COM-like interfaces. The plug-in implements them directly against Steinberg's C API
header, not with the C++ SDK: there is nothing to build first and no VSTGUI. On Windows the window is plain Win32 drawn
with Direct2D and DirectWrite; on Linux it is a plain X11 window drawn with Cairo, both libraries opened at run time
(`dlopen`) rather than linked, and called back by the host's run loop (`IRunLoop`); on macOS it is an NSView whose class
is made at run time through the Objective-C runtime, drawn with CoreGraphics and CoreText, again opened at run time, so
that no header of Apple's SDK is needed. One object is component, processor and controller at once (a single-component
effect). The same zig toolchain builds it, on Windows, into one DLL, for Linux into one shared object (x86-64, glibc 2.29
and later) and for macOS into one file for Apple Silicon and Intel.

**The Audio Unit.** On macOS the same file is also an Audio Unit (version 2) for Logic and GarageBand. The AU is a small
VST3 host inside the plug-in: each AU instance makes the plug-in through its own factory and drives it through the
interfaces a VST3 host uses - the sound through `process()`, the project's state through `getState()`/`setState()`
(carried in the AU's ClassInfo), the host's parameters as parameter changes, the window as the `IPlugView` VST3 hosts
attach. The AU plays the same bits as the VST3.

**What plays.** The plug-in runs the firmware's own pedal logic (`ud::Pedal`) in its Live mode, without the board: the dry
sound goes through the engine at the patch's DIRECT LEVEL and PAN, as on the original, and there is no converter latency
and no relay. Rendered from the same input, the plug-in gives the same samples as the engine built as a PC program.

**Threads.** The host's audio thread calls `process()`; everything else comes from the UI thread. Only the audio thread
touches the engine (and `setActive()`, while the audio thread is stopped). The two threads exchange single values in
`std::atomic` - the wanted patch, control positions, meter peaks - and larger data (edited patches one way, the pedal's
state the other) under a latch that the audio thread only ever *tries*. If it cannot take the latch, it hands the data
over in its next block. `process()` never waits and never allocates.

**Parameters.** Patch (a list of 90 factory places and 90 user slots), Bypass, Level (the output, −20..+6 dB in 0.5 dB
steps), Control 1..8, Expression, Morph and, in the VST3, New Patch. The titles of Control 1..8 follow what they are
assigned to, and the host is told when they change. A few more parameters stand for MIDI controllers and cannot be
automated.

**Which preset plays.** The list of Patch can neither grow nor change its order: old automation lanes hold its 180 steps as
numbers from 0 to 1. So the new presets have a parameter of their own, New Patch, whose first value is Follow Patch. What
plays is a function of the two values and of nothing else - the new preset, or with Follow Patch the preset of Patch -,
and a song sounds the same from wherever it is started. The pair belongs to the processor and lives in one atomic word.
The window shows it together with what is on its way there: the window's own choice until the host has passed it on - a
project saved meanwhile has it -, and a value the host has told the controller first. Hosts tell the controller old
values, too, late or again and again; one that played or was chosen within the last second is no news there.

**The list.** The numbers the window shows, 1..128, are a table of their own, and MIDI counts by it, too: 1..81 and 83..87
the original's presets as they were, 82 and 88..127 the new ones, 128 the original's Blank. Its three Loop Sampling have no
number there; projects and lanes that call them play them as ever.

**MIDI.** The VST3 has an event bus and `IMidiMapping`: CC11 and CC4 are Expression, CC1 is Morph, CC20..27 are Control
1..8; CC70 and CC71 choose a factory or user preset by their value, and program changes one of the bank CC0 names. A host
hands over the commands of a block parameter by parameter. The plug-in takes them in the order of their samples, so that
neither the buffer size nor the order of the queues changes what they choose.

**State.** The processor state is a versioned binary record (`UDMT`, version 6) with length-prefixed, tagged extensions
that older readers skip; it holds the current sound with edits, the compare state and the controls. The controller
state (`UDMV`) holds editor preferences only: layout, palette, zoom per layout, tooltips, animation settings. Factory
values are kept as written even where they round up at the delay limit (Reverb 1's 697 ms), so a factory patch always
recalls identically. A new preset is written under a number earlier versions know, with its whole patch
as an edit of that one, and its true number in a record at the very end, which they never read: they open the project
and play the same bits.

**Notes.** TIME, TAP and SPEED can be note values. A preset keeps the tempo they were made at; with Host sync they follow
the host's. A loop on a note too long for its delay memory at the tempo plays the note halved, as often as it takes, and
stays in time. *In time* gives a loop in milliseconds the nearest note, by the smallest $`|\ln(t_{note}/t)|`$, among
straight, dotted and triplet notes and multiples of the grid's step; loops shorter than 1/32 stay. *Snap to grid* moves
each TAP to the nearest $`k/n`$ of its loop of $`n`$ steps, with $`k \ge 1`$, so that no echo falls on the direct sound.

**Presets and edits.** A sound is a patch plus its tempo record (which values are note values) plus the eight
controllers. Each place in the bank has a draft. Selecting a preset in the editor loads its saved version and resets the
draft, as in most current plug-ins; undo brings the edits back. A/B, undo and project recall restore the draft
including edits. The user bank is one file shared by all instances.

**History.** Undo stores whole snapshots, not commands: before and after of the current sound, the compare state, the
output level and bypass. A step starts at the first actual change, not at the mouse press, so selecting a line or
incoming automation never creates a step. Preset changes are navigation steps.

**Compare and Mix Lock.** The other side of A/B is a complete second sound. Mix Lock is a bitmask of held values
(Effect, Direct, Direct Pan, Patch Level, Tempo, Host Sync, and Send mode, which forces Direct to 0). Held values are
applied over whatever the preset brings and are never written into presets.

**Macros.** A controller assigned as a macro moves a whole set of parameters. Its position $`p \in [0,1]`$ gives an
offset $`d = 2p - 1`$, and $`d = 0`$ is an exact bypass: at 50 % every preset sounds as saved. The rules, all clamped to
0..10:

| Macro | Rule |
|---|---|
| Space | every line's level $`\times (1 + 0.65d)`$ |
| Delay Time | group times $`\times 2^{d}`$; times set as notes $`\times \tfrac12, \tfrac34, 1, \tfrac32, 2`$, a fifth of the way each, all by the longest step that fits every loop |
| Reverb Time (in tail presets) | feedback $`+ 4d \cdot t/t_{max}`$: long loops gain the most |
| Offbeats | levels of odd and even lines $`\pm 2d`$ |
| Modulation | depth $`+ 5d`$ |
| Spread | $`d>0`$: pan $`+ (\pm 10 - pan)\,d`$ towards its own side; $`d<0`$: pan $`\times (1+d)`$ |
| Feedback | feedback $`+ 3d`$, never above $`\max(8.5,\ \text{current})`$ |
| Brightness | high cut $`- 6d`$ |
| Rate | speed $`+ 3d`$, except note values and synced lines |
| Balance | pan $`+ 10d`$ |

**Expression** applies the rules of the macros marked EXP once more, with $`d = 2e - 1`$ where $`e`$ is the Expression
parameter, to the sound the controls have shaped; at 0.5 nothing changes. Each preset has its own marks. The 25 factory
patches that the original marked with an assignable controller start with marks, most of them on Delay Time. Expression
can move Morph instead of the macros.

**Patterns** replace all eight paths with parallel lines from the input, TAP 100 %, no groups, feedback limited to 4.
With span $`S`$ = 160, 360 or 660 ms, width $`W`$ = 5, 7.5 or 10 and $`t = i/7`$ for line $`i = 0..7`$:

| Pattern | Time | Pan |
|---|---|---|
| Ping Pong | $`S\,(i+1)/8`$ | $`\pm W`$, alternating |
| Stereo Spread / Reverse | $`S\,(i+1)/8`$ | $`\pm W\,(2t-1)`$ |
| Rhythmic | a note grid at the current tempo, halved by octaves until the longest note fits | alternating, $`W(0.5+0.5t)`$ |
| Golden Ratio | $`S \cdot 0.618^{\,7-i}`$ | $`W\,(2\lbrace 0.618\,(i+1)\rbrace-1)`$ |
| Cluster | $`S\,(0.60 + 0.12t)`$ | alternating, $`W(1-0.55t)`$ |

$`\lbrace x\rbrace`$ is the fractional part: multiples of the golden ratio fill the stereo field evenly without repeating. Levels taper
from 7 (4.5 for Cluster) by $`(1 - 0.6t)`$. Rhythmic writes real note values, so a later tempo change still follows.

**Randomize** draws from a triangular distribution (the mean of two uniform values from a xorshift32 generator), scaled
by 0.13, 0.38 or 0.82 for Subtle, Musical and Bold. Each parameter has its own musical rule: time is multiplied by
$`2^{0.7d}`$ and snapped to the display grid, level by $`2^{0.5d}`$; pan moves by $`8d`$, tap by $`24d`$, the cuts by $`3.2d`$,
speed by $`2.5d`$, depth by $`3d`$; feedback moves by $`2.8d`$ but stays below 8 and is never touched if it is already 8 or
more. A value is left alone if it is locked, set as a note, assigned to a controller, synced, shared from a group head
(only the head is changed), or belongs only to lines that are off. Mix and routing never change.

**Morph** blends two captured sounds. Continuous parameters are interpolated linearly, except delay time, which is
interpolated on a logarithmic scale so that every step is the same musical ratio. Parameters that depend on the group
layout blend only if both ends have the same groups; speed blends only if both ends have the same sync. The discrete
layer - routing, groups, sync, waves, switches - is never mixed: it is taken from one end, switching at the start, the
middle or the end, as the user chooses. A sweep follows a smoothstep curve, $`u^2(3-2u)`$, over 0.5, 2 or 8 seconds or
1, 2, 4 or 8 bars. The blend is a parameter of the host. The audio thread works it out every 256 samples at 44.1 and
48 kHz, about 5 ms, on a grid counted from the song's start, and goes in a straight line between the host's points: the
same bits at any buffer size, in real time and offline. While Morph stands still none of this runs.

## 13. The editor

**Drawing.** All five layouts are one editor template instantiated per layout, drawing through one vector canvas
(Direct2D and DirectWrite on Windows, CoreGraphics and CoreText on macOS, Cairo on Linux) behind a small platform layer.
Colours are named roles in palettes, not literals in the drawing code. On macOS the type is the system's, on Linux Noto,
each kind set just small enough that its lines - mixed and capitals - are as long as in the Windows font the layouts were
drawn with; characters a font lacks come from another that has them. On a Mac everything is drawn at the screen's
pixels (two to a point on a Retina screen).

**The arrival map** places each line at its pan (across) and its arrival time (up). The arrival is the sum of heard times
along the line's chain of sources. The vertical scale is linear near zero and logarithmic above about 10 ms:

```math
y = \frac{\ln(1 + t/10)}{\ln(1 + t_{top}/10)}, \qquad t_{top} = \max(700\ \text{ms},\ 1.4\, t_{latest})
```

(Fit lowers the 700 ms floor for short delays.) While a circle is dragged, the frame is frozen, so that nothing moves
under the mouse except the circle.

**Overlapping circles** (`graph_spread.h`). The map must not lie about pan or time, so circles stay on their true points
with two exceptions.
- Lines on the same point (within 1.5 px) form a stack: one circle on the point, with a radius $`r(1 + 0.28(n-2))`$ for
  $`n > 2`$ so that all numbers fit.
- Two circles closer than $`0.77(r_a + r_b)`$ move apart along the line that joins their *true* points, symmetrically, until
  they overlap by only a small sector. The same pan separates them vertically, the same time horizontally, a little of
  both diagonally - always the way the lines really differ. The relaxation runs pairwise for up to 32 rounds; a dragged
  circle never moves, and whatever it touches gives way.

When the mouse rests 150 ms on touching circles, the group opens (Bloom): lines on one point fan out on an arc above it
(60° apart, up to four; a ring for more; below the point near the top edge), at the distance where neighbours just get
their gap, $`d = (2r + gap) / (2 \sin(\theta/2))`$. Then members move apart along the way they differ until each has its gap.
A dotted line leads back to each true point.

**Links** into one stack would lie on top of each other, so each bends to its own side: cubic Béziers whose control
points are pushed by $`(k - (n-1)/2) \cdot 10`$ px for the $`k`$-th of $`n`$ links, which straightens as the group opens.

**Loops.** A link whose two circles touch would lie under them: a line fed by another line in its own stack (a link of
no length), a neighbour a small sector away, or the pair of an opened group. A link counts as hidden when less than
$`0.8r`$ of a straight line would show between the circles. Such a link is drawn as a loop out of the source circle
$`S`$ and back into the target $`T`$:

```math
P_1 = S + a\,\mathbf{n} - w\,\mathbf{m}, \qquad P_2 = T + a\,\mathbf{n} + w\,\mathbf{m}, \qquad a = \frac{r_{max} + 1.2r}{0.75}
```

$`\mathbf{n}`$ is the direction the loop goes out, and $`\mathbf{m}`$ the direction it runs at its middle (from source to target;
for a stack, a quarter turn from $`\mathbf{n}`$). The middle of the curve lies $`r_{max} + 1.2r`$ from the midpoint of the
centres along $`\mathbf{n}`$. For a stack $`w = 1.2a`$: a round loop whose legs leave about 50° to either side. Between two
circles $`w = 0.62a`$. For a stack the candidate directions, in order, are: up (the fed line is heard later), up-left
(the edge of the second circle behind a stack shows up and to the right), up-right, sideways towards the middle of the
map, the other side, down-towards, down-away, down. Between two circles the candidates are the perpendicular pointing
up (or towards the middle when one stands above the other) and its opposite. The first candidate wins whose curve
stays inside the frame, clear of the pan and time labels, and keeps at least 60° from every other line at its ends:
the links' end tangents (a route in Modern leaves level), group links, and the dotted lines of an opened group. If no
candidate qualifies, the one in the frame farthest from the nearest line wins; if none fits, the one farthest from the
nearest line. Loops from one source fan out by 0.7 rad steps, and the flow animation travels along the loop.

**Signal-flow animation.** The audio thread records, per line, the block peak of the signal entering the line and
publishes it through an atomic; it does no timing and no drawing. The UI turns a new peak into a pulse with strength
$`\mathrm{clamp}(1 + \log_{10}(peak)/3,\ 0,\ 1)`$ (0 dB is 1, −60 dB is 0). A pulse travels along its link in

```math
T = \mathrm{clamp}(450 + 32\sqrt{t_{heard}},\ 460,\ 1560)\ \text{ms}
```

slower than real time for short delays, which would otherwise be invisible. The pulse integrates elapsed time, so a live
speed change never moves a pulse backwards, and it stops 1.08 s after the last signal. The animation never touches the
sound.

**Meters.** The audio thread publishes block peaks of input and output. The UI converts them to dB with a floor of
−60 dB; the bar falls at 26 dB/s, the peak marker holds for 1 s and then falls, and an overload marker stays lit for
1.6 s.

**Dragging in any direction.** A value can be dragged with any mouse movement: right or up increases, left or down
decreases. For each movement segment $`(\Delta x, \Delta y_{up})`$:

```math
\Delta = \mathrm{clamp}\big(2(\Delta x + \Delta y_{up}),\ -m,\ m\big), \qquad m = \max(|\Delta x|, |\Delta y_{up}|)
```

The dominant axis sets the speed; where the axes disagree, near the down-right and up-left diagonals, the change tapers
to zero instead of flipping sign. Because each segment is judged on its own, a drag that reaches the edge of the screen
can continue along the other axis. Shift divides the speed by five while keeping sub-pixel remainders.

**Typed values** are parsed locale-independently: point or comma, an optional unit, L/R/C for pan, "off" for filters,
and note values such as 1/8, 1/8T (triplet) and 1/8D (dotted). A whole input must parse; a numeric prefix is not
accepted.

## 14. Verification

The engine is written as `constexpr` so that the compiler itself can run it. Items 1-5 are the engine's own test
suite, which lives with the pedal's firmware and is not part of this repository; items 6 and 7 are here.

1. **Compile-time tests.** 86 tests are `static_assert`s, evaluated by the compiler while the
   firmware is built; a failing test is a compile error with its name. They cover the manual, the factory patch list
   and the measured laws (17 levels, 12 speeds, 16 depths, 7 pan positions), the pedal's relay and mute sequences block
   by block, and the display pipeline.
2. **An independent model.** A Python program re-implements the signal path in Python from its description,
   with transfer functions instead of integrator states, and compares impulse responses with the engine's. For an
   eight-line patch with five links, taps, feedback and both filters the difference stays below $`10^{-7}`$ over 16 000
   samples.
3. **Bit-exactness.** The same engine compiled as a normal PC program reproduces the compiler-evaluated renders bit for
   bit. The firmware is built without fused multiply-add (`-ffp-contract=off`) so that the processor computes each
   sample as the tests did.
4. **Modulation by sound.** A 200 Hz tone through a heavily modulated patch gives the pitch ranges predicted by the laws
   to within 0.04 Hz, and is compared sample by sample with a second model of a moving tap.
5. **Testing the tests.** A script inserts 193 deliberate errors into a copy of the sources, one at a
   time - a tap not at TAP, a missing shelf, a filter pole in the wrong place, a saw that jumps, a knob rounded instead of
   truncated, a relay that switches before the mute - and checks that the tests catch every one. All 193 are caught.
6. **The plug-in.** `vst3/vst3_check.cpp` is a small VST3 host. It loads the built DLL as a host does, opens its window
   and drives it with real Win32 mouse and keyboard messages, then checks the rendered pixels, the saved state bytes and
   the audio: nearly 500 checks, including bit-identity of the output with a headless instance of the pedal, state round
   trips with earlier state formats, and every layout at several sizes. Built for Linux, the same program runs on a
   virtual X display: the sound, state and edits as on Windows, and the window driven by X events and by the server's
   own input (XTEST) - over 100 checks. Built for macOS, it runs on GitHub's Apple Silicon and Intel Macs, the window in a real
   NSWindow driven by NSEvents - over 100 checks; there `au_check` finds the Audio Unit among the system's components, plays it
   and compares it to the bit with the VST3, and opens its window as Logic does. Each release also passes Steinberg's
   VST3 validator (537 tests) and pluginval at strictness 10 on all three systems, and Apple's `auval` in strict mode.
7. **Hosts of every habit.** Which preset plays is also checked against synthetic hosts (`vst3/sync_check.cpp`): they pass
   values on at once, late, one a block or the last alone, and tell the controller early, late, again and again or never,
   while presets are chosen in the window, by lanes and by MIDI. In every state what is shown and saved has to be what
   plays, or the choice on its way. Here, too, deliberate errors in the plug-in, 161 of them, test the checks.

## 15. Building

Requirements: Windows 10 or 11 (64-bit), Windows PowerShell, git, and the zig toolchain 0.17.1 for x86_64-windows
(https://ziglang.org/download/) unpacked into `toolchain\` at the top of the repository.

- `powershell -ExecutionPolicy Bypass -File vst3\build.ps1` builds `vst3\build\Atavachron.vst3`.
- `-Check` also builds and runs `vst3_check`; its pictures go to `vst3\build\check`.
- `-Validate` also runs Steinberg's VST3 validator, built from the SDK's sources, and pluginval; both are fetched on
  first use.
- `-Linux` also builds the Linux version, `vst3\build\linux\Atavachron.vst3`, with the same zig; with `-Check` and
  `-Validate` its checks, Steinberg's validator for Linux and pluginval for Linux run in WSL (Ubuntu 24.04 with Xvfb,
  Cairo and fonts; `-Distribution` names another).
- On a Mac, `bash vst3/build_mac.sh --check --validate` builds the VST3 and the Audio Unit for Apple Silicon and Intel with
  zig 0.17.1 for macOS (`ZIG` names it), signs both ad hoc and runs `vst3_check`, `au_check`, Steinberg's validator,
  pluginval and `auval`; `.github/workflows/macos.yml` runs it on GitHub's Macs.
- `vst3\docs\guide\build_guide.ps1` prints the user guide to PDF with Microsoft Edge.

---

Yamaha, UD-Stomp and MagicStomp are trademarks of Yamaha Corporation. VST is a registered trademark of Steinberg Media
Technologies GmbH. This project is independent and is not affiliated with or endorsed by either company.
