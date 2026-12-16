# Atavachron

Eight-line modulation delay. VST3 plug-in for Windows, 64-bit, by Arcane Harmonics.

![Atavachron in the Modern layout](vst3/docs/guide/images/modern-atavachron.png)

Atavachron is a delay with eight independent lines. Each line has its own time, feedback, level, pan, filters and
modulation, and listens either to the input or to another line: one plug-in covers a simple stereo echo, dense chorus
clouds, rhythmic patterns and long ambient trails. Its engine re-implements the eight-band delay of the Yamaha UD-Stomp,
written from the owner's manual and from measurements of a related unit.

## Features

- Eight lines with time, tap position, feedback, level, pan, low and high cut, modulation (speed, depth, wave, sync)
  and polarity. Each is fed from the input or from another line; neighbouring lines can share one long delay memory.
- Times, tap positions and modulation rates as note values, at the preset's tempo or the host's.
- Five layouts: Modern with an interactive arrival map, Expert Wide and Expert Compact with every parameter in sight,
  the light Matrix and the pedal-style Vintage.
- 90 factory presets, 12 demo performances and 90 user slots; a preset browser with search, types and favourites.
- A/B compare, undo and redo with history, Mix Lock, solo, input and output meters.
- Eight macro controls and an Expression parameter for the host, a pattern generator, a randomizer with locks, morph.
- Stereo in and out, zero latency, any sample rate.

## Download

Get the latest build from [Releases](https://github.com/neea410-cell/atavachron/releases). Close your host, copy the
folder `Atavachron.vst3` to `C:\Program Files\Common Files\VST3\` and let the host scan for new plug-ins. Atavachron
appears under Arcane Harmonics, in the Delay category. Each release also carries the user guide in English and Russian.

## Documentation

- User guide: a PDF in every release; its source is in [`vst3/docs/guide`](vst3/docs/guide).
- How the engine and the plug-in work: [`docs/ALGORITHMS.md`](docs/ALGORITHMS.md)
  (in Russian: [`docs/ALGORITHMS_RU.md`](docs/ALGORITHMS_RU.md)).

## Building

Requirements: Windows 10 or 11 (64-bit), Windows PowerShell, git, and the
[zig toolchain](https://ziglang.org/download/) 0.17.1 for x86_64-windows, unpacked into `toolchain\` at the top of the
repository.

```
powershell -ExecutionPolicy Bypass -File vst3\build.ps1            # builds vst3\build\Atavachron.vst3
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Check     # ... and runs vst3_check against it
powershell -ExecutionPolicy Bypass -File vst3\build.ps1 -Validate  # ... and Steinberg's validator and pluginval
```

`vst3_check` is a small VST3 host: it loads the plug-in, plays sound through it, opens its window, clicks in it and
checks the pixels, the saved state and the audio. The validators are fetched on first use.

## License

The source code is published for reading; all rights are reserved. See [`LICENSE`](LICENSE). The compiled plug-in is
freeware under its own terms, [`vst3/package/LICENSE.txt`](vst3/package/LICENSE.txt). Steinberg's VST3 C API header in
`reference/vst3_c_api` keeps its own license.

## Support

Atavachron is free. If it is useful to you, you can support its development at
[boosty.to/a_nee/donate](https://boosty.to/a_nee/donate).

---

Inspired by the multi-voice delay textures Allan Holdsworth used in his live sound. This project is not affiliated with
or endorsed by Allan Holdsworth or his estate. Yamaha, UD-Stomp and MagicStomp are trademarks of Yamaha Corporation. VST
is a registered trademark of Steinberg Media Technologies GmbH. This project is not affiliated with either company.
