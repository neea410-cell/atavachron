Atavachron 0.8.0 - eight-line modulation delay
VST3 plug-in for Windows (64-bit), and VST3 and Audio Unit for macOS and VST3 for Linux (alpha) -
by Arcane Harmonics

Atavachron is a free delay with eight independent delay lines. Each line has its own time,
feedback, level, pan, filters and modulation, and can listen to the input or to another
line: from a simple stereo echo to dense chorus clouds and long ambient trails.

WHAT'S NEW IN 0.8.0 (since 0.6.0; 0.7 was not released)
- Lines in time with the host. With Host sync on, the 16 rhythmic factory presets (Rhythm
  Delay 1 - 5, 16-Beat, the multi-head tape echoes and others) play at the host's tempo,
  pattern and all; without Host sync they sound as before. Pressing Host sync in the window
  puts the delay times of the preset you hear on the nearest notes - one step of undo.
  Right-click Host sync for In time (delay times to notes) and Snap to grid (tap points to
  a 1/4 ... 1/64 grid, straight or triplet). A note too long for the delay memory at a slow
  tempo is halved until it fits, so the repeats stay in time. Right-click Time, Tap or
  Speed for the note list or Milliseconds.
- 38 new presets, 82 and 88 - 124 of the list: wide double echoes, echoes for riffs and
  leads, rhythms, ambient washes, choruses, a rotor and a flanger, old echo machines, two for
  bass. In a VST3 host they have a parameter of their own, New Patch. At Follow Patch, its
  first value, the preset of Patch plays, so old lanes of Patch play as before. In an Audio
  Unit choose them in the window.
- The list made room for them: Blank is 128 now, it was 82, and Loop Sampling 1 - 3, once
  88 - 90, are no longer in it. Projects and lanes that play one of these sound as before.
- One strip under the window, in every layout, for everything beyond the taps and the mix:
  Expression and the tabs Macros, Patterns, Randomize, Morph, Demos and Routing. A small arrow
  by the resize corner opens it, Macros goes straight to the macros. The window grows and
  nothing is covered; the project keeps the strip and its tab.
- One Expression for every preset. It moves the macros marked EXP in the strip; click a
  mark to set it or take it back. 25 presets start with one set, each preset has its own and
  the project keeps them. Delay Time takes loops on notes from note to note - 1/8, 1/8 dotted,
  1/4, 1/4 dotted, 1/2 -, loops in milliseconds smoothly.
- MIDI pedal (VST3). An expression pedal on CC11 or CC4 moves Expression, CC1 moves Morph,
  CC20 - 27 move Control 1 - 8, and a button sending CC70 or CC71 with value n calls factory
  preset n+1 or user preset U(n+1). Program Change 0 - 127 calls the factory presets, too;
  after Bank Select CC0 = 1, 0 - 89 call U1 - U90. Nothing to set up: send MIDI to the plug-in. If
  you do not want the mod wheel (CC1) on Morph, right-click Morph's bar and switch it off.
  The Audio Unit has no MIDI input - in Logic assign the pedal with Learn.
- Revert to factory: Revert on a factory preset brings back its values, tempo and notes.
  Double-click Tempo for the tempo the preset keeps.
- Morph is a host parameter. Draw a line on its automation lane and the blend from end A to
  end B follows it exactly - the same in playback and in an offline export, with the window
  open or closed, at any buffer size (in an Audio Unit host such as Logic the plug-in gets one
  value per buffer, so there the blend follows the lane buffer by buffer). Dragging the Morph
  bar or a sweep is recorded while the host writes automation. The 12 Afterhours demos are
  ready for it: pick a card, draw the lane.
- Sweeps in bars: To A / To B in 1, 2, 4 or 8 bars of the host's tempo (with Host sync), as
  well as in 0.5, 2 or 8 seconds.
- Expression can move Morph (heel A, toe B) instead of macros: right-click Morph's bar and
  choose Expression moves Morph. Morph stays where it is; the EXP marks rest meanwhile - if
  the pedal was changing the sound through them, that change goes.
- A project keeps the names of the user presets it carries: opened on another computer, it
  shows and saves its own names, not those of that computer's bank.
- Different from 0.6: an unedited rhythmic factory preset follows the host's tempo when Host
  sync is on, also in an old project; a note longer than the memory is halved instead of cut.
  Delay Time (C2, Expression) now moves a loop on a note too, by notes: a project with such a
  loop and Delay Time off its middle sounds different. Save as keeps what the macros and
  Expression do to the sound and puts them back to 50%. The fixed pedals of 25 presets (Tape
  Speed, Tempo, Tremolo Depth ...) gave way to EXP marks: a project with Expression automated
  there sounds different off 50% - the toe now makes the delay longer, not the tape faster.
  Morph no longer moves the macro controls - they keep their own lanes. Host sync stays the
  plug-in's setting while Morph moves (0.6 took it from the end). Dragging the Morph bar or a
  sweep is no longer a step of undo, as with a knob in the host, and undo / redo never move
  Morph: they bring back edits, the ends and the switches.
- While Morph moves, the instance needs more processor time (plan for up to twice; about a
  third more measured with every line changing); standing still it costs nothing.
- Projects of earlier versions open with the same sound. A 0.8 project opens in 0.6 with all
  that 0.6 knows: no Morph lane, a sweep in bars becomes the nearest seconds, Expression has
  its 0.6 pedals back; a new preset sounds the same there, shown as an edited factory preset.
- Also: the user bank is safer when several instances or hosts write it (a lock, a .bak
  copy, conflicts are reported, see USER BANK BACKUP AND RECOVERY); the name, search and value
  fields have a caret, selection, Home / End; a new instance opens in Modern; an Audio Unit
  project keeps the window's view.

INSPIRATION
The multi-voice delay textures Allan Holdsworth used in his live sound - many short,
detuned, panned repeats that turn one guitar into an ensemble. Atavachron is an independent
project and is not affiliated with or endorsed by Allan Holdsworth or his estate.

REQUIREMENTS
- Windows 10 or 11, 64-bit
- or macOS 11 (Big Sur) or later, Apple Silicon or Intel
- or Linux, x86-64, glibc 2.29 or later (Ubuntu 20.04, Debian 11, Fedora 30 and newer)
  with libX11 and libcairo (every desktop has them)
- A host that loads VST3 plug-ins, or Audio Units on a Mac (Logic Pro, GarageBand).
  Tested in Steinberg Cubase, in REAPER for Linux, with Steinberg's VST3 validator and
  pluginval on all three systems and with Apple's auval.

INSTALLATION ON WINDOWS (archive ...-win64.zip)
1. Close your host.
2. Copy the folder "Atavachron.vst3" from this archive to
      C:\Program Files\Common Files\VST3\
3. Start the host and let it scan for new plug-ins. Atavachron appears under
   Arcane Harmonics, in the Delay category.
To uninstall, delete that folder again. Your own presets stay where they are: in your
projects and in the user bank, %APPDATA%\Arcane Harmonics\Atavachron\user.bank.

INSTALLATION ON macOS (archive ...-macos-alpha.zip)
1. Close your host.
2. Copy "Atavachron.vst3" to ~/Library/Audio/Plug-Ins/VST3/ and "Atavachron.component"
   (the Audio Unit, for Logic and GarageBand) to ~/Library/Audio/Plug-Ins/Components/.
3. The plug-in is not notarized by Apple: clear macOS's quarantine mark once in Terminal:
      xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/Atavachron.vst3 ~/Library/Audio/Plug-Ins/Components/Atavachron.component
4. Start the host and rescan plug-ins (Logic: Plug-in Manager, Reset & Rescan Selection).
On a Mac, Cmd does what Ctrl does elsewhere, and Ctrl-click is a right-click. The user
bank is ~/Library/Application Support/Arcane Harmonics/Atavachron/user.bank.

INSTALLATION ON LINUX (archive ...-linux-x86_64-alpha.tar.gz)
1. Close your host.
2. Copy the folder "Atavachron.vst3" from the archive to ~/.vst3/
   (for all users: /usr/lib/vst3/).
3. Start the host and rescan plug-ins.
The user bank is ~/.config/Arcane Harmonics/Atavachron/user.bank - the same file as on
Windows and macOS, so presets move freely between them.

FIRST STEPS
1. Insert Atavachron and pick a sound: click the preset name at the top, or step with < >.
2. Shape it: drag any value in any direction; Ctrl+Z undoes any step.
3. Save it: right-click the preset name and choose Save as.
4. Play in time: press Host sync to follow your project's tempo. The rhythmic presets follow
   it, and in a preset of your own the delay times move to the nearest notes.
The user guide tells the rest; tempo and notes, the MIDI pedal, automation and Morph have
chapters of their own.

WHAT'S INSIDE
- Eight delay lines: time, tap, feedback, level, pan, low cut, high cut, modulation
  (speed, depth, wave, phase); each listens to the input or to another line; lines can
  share one delay memory as a group; times and speeds as note values, synced to the host;
  In time and Snap to grid put any preset on notes and on a grid.
- Arrival map: every line is a circle at its true pan and arrival time. Drag to move,
  Shift-drag to connect, double-click to switch a line on or off. Lines on the same point
  form a stack; rest the mouse on circles that touch and they open, each with its own
  circle and a dotted line back to its true point, so the one you want is easy to pick.
- Five views in the View menu: Modern (sunset, mint or Atavachron palette), Expert Wide (every
  parameter at once), Expert Compact, Matrix and Vintage (pedal style with tap tempo).
- 125 factory presets - 87 of the original hardware and 38 new ones -, 12 demo performances
  and 90 user slots; a preset browser with search, types and favourites.
- A/B compare, undo / redo, Mix Lock (keeps your Effect / Direct balance when you change
  presets).
- Eight macro controls with musical names that follow the preset, automatable in the host.
- Expression: one host parameter that plays like an expression pedal. It moves the macros you
  mark EXP; in the 25 presets the original gave a pedal one is marked from the start.
  At 50 % a preset sounds as saved.
- MIDI input (VST3): a pedal on CC11 or CC4 plays Expression, CC1 Morph, CC20 - 27 the
  macros; CC70 / CC71 and Program Change call presets from a foot controller.
- Patterns (Ping Pong, Stereo Spread, Rhythmic, Golden Ratio, Cluster, Reverse Spread),
  Randomize with locks by value and by tap, and Morph between two sounds - a host parameter, with
  sweeps in seconds or bars.
- Solo for single lines, input / output meters, tooltips (can be switched off), values
  typed right where they stand, a resizable window (75 - 200 %).

GOOD TO KNOW
- The macOS and Linux versions are alphas: the same plug-in, sound and presets, and they
  pass the same automated checks (on a Mac also auval, and the Audio Unit plays the same
  bits as the VST3 - only an automated Morph lane moves once per buffer there), but they
  have not been used much in real sessions yet. Please report
  what does not work (host, system, what happened).
- On Linux the window is an X11 window (on Wayland desktops hosts show it through
  XWayland); Noto fonts give the intended look.
- No installer and no code signature: the archive holds the plug-in folder itself.
- A/B keeps the other side's sound in the project, but not the name of a user preset there:
  after reopening, side B shows the bank's name for that slot.

USER GUIDE
Atavachron-User-Guide-EN.pdf (Russian: Atavachron-User-Guide-RU.pdf) explains every view,
control and feature with screenshots: first how to play, then chapters on tempo and notes,
the MIDI pedal, automation and Morph.

SUPPORT
Atavachron is free. If it is useful to you, you can support its development:
https://boosty.to/a_nee/donate (also the button and QR code in the About window).

LICENSE
Free to use - see LICENSE.txt. Third-party notices: THIRD-PARTY-NOTICES.txt.

YOUR PRESETS
The user presets U1 - U90 live in one bank, shared by all your projects and by every
instance of Atavachron on the computer:
- Windows: %APPDATA%\Arcane Harmonics\Atavachron\user.bank
- macOS:   ~/Library/Application Support/Arcane Harmonics/Atavachron/user.bank
- Linux:   $XDG_CONFIG_HOME/Arcane Harmonics/Atavachron/user.bank
           (without that variable ~/.config/Arcane Harmonics/Atavachron/user.bank)
Beside it lie user.bank.favorites (your favourites) and user.bank.bak (the bank as it was
before the last write). To back up your presets or move them to another computer, copy
the whole Atavachron folder - the bank is the same file on every system. Replace a bank
only while all your hosts are closed.

USER BANK BACKUP AND RECOVERY
When changing an existing bank, Atavachron saves its preceding version next to
it with the .bak suffix. The first bank creation does not produce a backup.
A read failure or conflict does not overwrite the slot. If another instance
changed the slot, review the current contents or use Save As to keep your draft
separately. Atavachron does not restore the backup automatically.

1. Close all audio hosts and their helper processes.
2. Copy both the current bank (even if it is damaged) and the backup to a safe
   directory. Keep both copies until you have verified recovery.
3. Copy the preserved backup over the main bank, without the .bak suffix.
4. Reopen the plug-in and check the names and sound of several presets. Do not
   save new edits over the restored bank until you are satisfied with the result.

Only one preceding version is retained. Keep separate archives as needed.
