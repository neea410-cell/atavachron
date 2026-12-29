# Atavachron

> **🇯🇵 日本語ドキュメント · 0.8.0a**<br>
> [日本語で読む](README_JA.md) · [ユーザーガイド（PDF・29ページ）](https://github.com/neea410-cell/atavachron/releases/download/v0.8.0/Atavachron-User-Guide-JA.pdf) · [アルゴリズム解説](docs/ALGORITHMS_JA.md)

Documentation update only. The plug-in is still **0.8.0**.

Eight-line modulation delay by Arcane Harmonics. VST3 for Windows (64-bit); VST3 and Audio Unit for macOS and VST3 for
Linux (x86-64), both alpha.

![Atavachron in the Modern layout](vst3/docs/guide/images/modern-atavachron.png)

Atavachron is a delay with eight independent lines. Each line has its own time, feedback, level, pan, filters and
modulation, and listens either to the input or to another line: one plug-in covers a simple stereo echo, dense chorus
clouds, rhythmic patterns and long ambient trails. Its engine re-implements the eight-band delay of the Yamaha UD-Stomp,
written from the owner's manual and from measurements of a related unit.

## Features

- Eight lines with time, tap position, feedback, level, pan, low and high cut, modulation (speed, depth, wave, sync)
  and polarity. Each is fed from the input or from another line; neighbouring lines can share one long delay memory.
- Times, tap positions and modulation rates as note values, at the preset's tempo or the host's. With Host sync the
  rhythmic factory presets follow the host's tempo; In time and Snap to grid put any preset on notes and on a grid.
- Five layouts: Modern with an interactive arrival map, Expert Wide and Expert Compact with every parameter in sight,
  the light Matrix and the pedal-style Vintage.
- 125 factory presets - 87 of the original's and 38 new ones -, 12 demo performances and 90 user slots; a preset browser
  with search, types and favourites.
- A/B compare, undo and redo with history, Mix Lock, solo, input and output meters.
- Eight macro controls and an Expression parameter that moves the macros you mark, a pattern generator, a randomizer
  with locks, morph.
- A MIDI input (VST3): an expression pedal on CC11 or CC4 plays Expression, CC1 Morph, CC20-27 the macros, and
  CC70 / CC71 or Program Change (Bank Select CC0: factory or user) call presets from a foot controller - nothing to
  set up. The mod wheel can be switched off Morph with a right click on its bar.
- Stereo in and out, zero latency, any sample rate.

## Download

Get the latest build from [Releases](https://github.com/neea410-cell/atavachron/releases).

> [!NOTE]
> **The macOS and Linux versions are alpha.** They are the same plug-in as on Windows, with the same sound and presets, and
> pass automated checks of sound, projects and window on their own systems, on a Mac Apple's `auval` too. Users have
> reported 0.8.0 working on macOS in Logic Pro and Ableton Live, and in Bitwig Studio 6 and Reason 14 on an Apple
> Silicon Mac. What they still lack is long use in real sessions: we have no Mac of our own, and tried the Linux one
> only in REAPER, at version 0.5.0. Keep a copy of the projects you use it in, and please tell us what works and what
> does not in [Issues](https://github.com/neea410-cell/atavachron/issues): the system, the host and what happened.

- **Windows** (`Atavachron-<version>-win64.zip`): close your host, copy the folder `Atavachron.vst3` to
  `C:\Program Files\Common Files\VST3\` and let the host scan for new plug-ins. Atavachron appears under Arcane
  Harmonics, in the Delay category.
- **macOS, alpha** (`Atavachron-<version>-macos-alpha.zip`): macOS 11 or later, Apple Silicon or Intel - one file for
  both. Copy `Atavachron.vst3` to `~/Library/Audio/Plug-Ins/VST3/` and `Atavachron.component` (the Audio Unit, for Logic
  and GarageBand) to `~/Library/Audio/Plug-Ins/Components/`. The plug-in is not notarized by Apple, so clear macOS's
  quarantine mark once:
  `xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/Atavachron.vst3 ~/Library/Audio/Plug-Ins/Components/Atavachron.component`.
  The Audio Unit plays the same bits as the VST3 and passes Apple's `auval` - only an automated Morph lane moves once per
  buffer there, as AU hosts give one value per buffer; on a Mac, Cmd does what Ctrl does elsewhere.
- **Linux, alpha** (`Atavachron-<version>-linux-x86_64-alpha.tar.gz`): x86-64 with glibc 2.29 or later (Ubuntu 20.04,
  Debian 11, Fedora 30 and newer) and the system's libX11 and libcairo. Copy `Atavachron.vst3` to `~/.vst3/` and rescan.

The 0.8.0 archives include English and Russian guides. The [Japanese PDF](https://github.com/neea410-cell/atavachron/releases/download/v0.8.0/Atavachron-User-Guide-JA.pdf) is a separate download.

Your user presets U1-U90 live in one bank, shared by all projects and every instance on the computer:
`%APPDATA%\Arcane Harmonics\Atavachron\user.bank` on Windows,
`~/Library/Application Support/Arcane Harmonics/Atavachron/user.bank` on macOS and
`$XDG_CONFIG_HOME/Arcane Harmonics/Atavachron/user.bank` (or `~/.config/...`) on Linux, with your favourites
(`user.bank.favorites`) and the bank before its last write (`user.bank.bak`) beside it. To back up or move your
presets, copy the whole `Atavachron` folder - the bank is the same file on every system - and replace a bank only
while your hosts are closed.

## Documentation

- 日本語：[インストールと使い方](README_JA.md) · [ユーザーガイド（PDF・29ページ）](https://github.com/neea410-cell/atavachron/releases/download/v0.8.0/Atavachron-User-Guide-JA.pdf) · [アルゴリズム解説](docs/ALGORITHMS_JA.md)
- User guide: a PDF in every release; its source is in [`vst3/docs/guide`](vst3/docs/guide).
- How the engine and the plug-in work: [`docs/ALGORITHMS.md`](docs/ALGORITHMS.md)
  (in Russian: [`docs/ALGORITHMS_RU.md`](docs/ALGORITHMS_RU.md)).
- What each version changed: [`CHANGELOG.md`](CHANGELOG.md).

## How it works

The owner's manual of the UD-Stomp gives only a few anchors: FEEDBACK 10 repeats for ever, LEVEL 10 is as loud as the
direct sound, both filters cut at 1 kHz at 10. Everything between them was measured on a Yamaha MagicStomp, which has
the same eight-band delays and the same controls: test signals were played through the device and through the engine,
and both recordings were analysed by the same scripts. Of 116 compared lines of the two bench reports, three differ.
The full description, with formulas, is in [`docs/ALGORITHMS.md`](docs/ALGORITHMS.md).

The bench work also showed how good the original hardware is. The UD-Stomp grew out of Allan Holdsworth's request for
eight delay lines in one box; it came out in 2002 and was discontinued in 2004
([its story](https://blog.line6.com/2020/12/16/allan-holdsworths-baby-the-story-of-the-yamaha-ud-stomp-delay/)). With
44.1 kHz sampling, 20-bit converters and 5.9 seconds of delay memory shared by its eight lines it was advanced for a
stompbox of its time. On the bench the MagicStomp, which Holdsworth later used live, proved clean and precise: its
controls follow exact, repeatable laws, and with the filters off its repeats matched those of an ideal digital delay.
It does not sound dated today, and eight delay lines that can be connected to each other are still rare in software.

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

- **Delay memory** ([§3](docs/ALGORITHMS.md#3-delay-memory-groups-and-time)). The original's 32 768 samples per band at
  44.1 kHz, kept as milliseconds at any sample rate: a line reaches 696 ms, a group of eight lines 5.9 s.
- **Reading a tap** ([§4](docs/ALGORITHMS.md#4-reading-a-tap)). A tap that nothing moves is read on whole samples, so its
  repeats are exact copies and FEEDBACK 10 loses nothing. A moving tap uses 4-point cubic Hermite interpolation, with
  the modulation added to the fractional part of the position only, which keeps 1/100 000 of a sample of precision.
- **Filters** ([§6](docs/ALGORITHMS.md#6-filters)). One-pole trapezoidal filters inside the feedback loop. The measured
  device uses $`\pi f / 44100`$ instead of a tangent, so its corner is at
  $`\tfrac{44100}{\pi} \arctan \tfrac{\pi f}{44100}`$; the engine puts its filters exactly there at any
  sample rate, together with the fixed −3 dB shelf that comes with the original's high cut.
- **Modulation** ([§7](docs/ALGORITHMS.md#7-modulation)). Rates in the original's steps of $`44100/2^{20}`$ Hz, depth as a
  share of the delay a line is heard at (a sweep never reaches "no delay"), and a saw that returns in 1/32 of its turn
  instead of jumping.
- **Routing** ([§8](docs/ALGORITHMS.md#8-routing-between-lines)). A line passes on what it received plus its own tap after
  LEVEL: of 24 candidate rules, the only one that reproduces the measured series delay. Lines are processed in
  topological order, so a chain of eight adds no block delay.
- **Levels** ([§9](docs/ALGORITHMS.md#9-levels-pan-and-output)). The original's knob scale of 0..255 with truncation, one
  measured level curve (LEVEL 5.0 is −16 dB, not half) and pan as a balance.
- **Smoothing** ([§10](docs/ALGORITHMS.md#10-smoothing-and-switching)). One-pole glides with a minimum step, so every value
  arrives exactly: a bypass is the input bit for bit.
- **The plug-in** ([§12](docs/ALGORITHMS.md#12-the-plug-in)). VST3 implemented directly on Steinberg's C API, without the
  SDK; the audio thread never waits and never allocates; undo keeps whole snapshots. The window is Win32 with Direct2D
  on Windows, an NSView with CoreGraphics on macOS and plain X11 with Cairo on Linux, the latter two opened at run time -
  no UI framework. On macOS the same file is an Audio Unit too: a small VST3 host inside the plug-in.
- **Verification** ([§14](docs/ALGORITHMS.md#14-verification)). The engine's own test suite lives with the pedal's
  firmware and is not part of this repository: compile-time tests, an independent Python model (impulse responses
  within $`10^{-7}`$), a bit-exact PC build, mutation testing (193 deliberate faults, all caught). Here is `vst3_check`,
  a small VST3 host with nearly 500 checks of audio, state and window (on Linux it drives the window through X, on macOS
  through AppKit); each release also passes Steinberg's validator and pluginval on all three systems, and `auval`.

## Building

Requirements: Windows 10 or 11 (64-bit), Windows PowerShell, git, and the
[zig toolchain](https://ziglang.org/download/) 0.17.1 for x86_64-windows, unpacked into `toolchain\` at the top of the
repository.

```
powershell -ExecutionPolicy Bypass -File vst3\build.ps1            # builds vst3\build\Atavachron.vst3
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Check     # ... and runs vst3_check against it
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Validate  # ... and Steinberg's validator and pluginval
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Linux     # ... and the Linux version, vst3\build\linux
```

The Linux version is built by the same zig on Windows. With `-Check` or `-Validate`, `-Linux` also runs its checks in
WSL (Ubuntu 24.04 with Xvfb, Cairo and fonts). The Mac version is built and checked on a Mac by `vst3/build_mac.sh`
(the same zig, for macOS), which `.github/workflows/macos.yml` runs on GitHub's Apple Silicon and Intel Macs.

`vst3_check` is a small VST3 host: it loads the plug-in, plays sound through it, opens its window, clicks in it and
checks the pixels, the saved state and the audio. The validators are fetched on first use.

## License

The source code is published for reading; all rights are reserved. See [`LICENSE`](LICENSE). The compiled plug-in is
freeware under its own terms, [`vst3/package/LICENSE.txt`](vst3/package/LICENSE.txt). Steinberg's VST3 C API header in
`reference/vst3_c_api` keeps its own license.

## Contact

Arcane Harmonics is Peter N Kabanov. Questions and bug reports: [Issues](https://github.com/neea410-cell/atavachron/issues).
KVR Audio: TyKKaH.

## Support

Atavachron is free. If it is useful to you, you can support its development at
[boosty.to/a_nee/donate](https://boosty.to/a_nee/donate).

---

Inspired by the multi-voice delay textures Allan Holdsworth used in his live sound. This project is not affiliated with
or endorsed by Allan Holdsworth or his estate. Yamaha, UD-Stomp and MagicStomp are trademarks of Yamaha Corporation. VST
is a registered trademark of Steinberg Media Technologies GmbH. This project is not affiliated with either company.
