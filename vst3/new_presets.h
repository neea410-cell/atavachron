// The presets made for 0.8 (the author's decisions 27 of 23.12.2026 and 29 of 26.12.2026): one entry a preset, and nothing else to
// change where one is added, replaced or taken away. Their numbers in the list are 82 and 88 .. 127; one without an entry is empty:
// "125 (empty)". Until 0.8 is out any may go; after it a number is its preset's for good - projects, lanes and program changes name it.
//
//   program    the number in the list, a program change's plus one: 82, 88 .. 127, in order
//   name       plain letters, up to 47
//   kind       what the browser finds it under: Delay, Chorus, Reverb, Mod, Rhythm - several with |
//   tempo      what its notes were made at; a host's tempo moves them with Host sync
//   mix        EFFECT LEVEL, DIRECT LEVEL, DIRECT PAN, the patch's LEVEL in dB
//   Listed     or Hidden: not in the browser and stepped over by its arrows, but called by projects, lanes and MIDI as ever
//   lines      only those that sound: the line, its group from .. to, the source (In, or From1 .. From8), TIME as a note - {} where
//              it is no note - and in milliseconds, TAP, FEEDBACK, LOW CUT, HIGH CUT, the wave, SYNC, SPEED, its note, DEPTH, the
//              phase, PAN, LEVEL. TIME is its group's first line's: the others give none.
//
// The compiler refuses a table with a program twice or out of order, a value off the panel's scale, a line whose group or source
// is not there, a note the list has not, a TIME that is not its note's (as printed, to a tenth of a millisecond) or longer than
// the group's memory (FirstWrong; the message names the program).
#pragma once

#include <cstdint>
#include <type_traits>

#include "../src/ud_control.h"
#include "../src/ud_engine.h"
#include "../src/ud_scales.h"
#include "../src/ud_types.h"

namespace programs {

constexpr unsigned Delay = 1u << 1, Chorus = 1u << 2, Reverb = 1u << 3, Mod = 1u << 4, Rhythm = 1u << 5;    // PresetLibrary's families
enum Browser : bool { Hidden = false, Listed = true };
enum Source : unsigned char { In, From1, From2, From3, From4, From5, From6, From7, From8 };
enum Phase : bool { Normal = false, Reverse = true };
constexpr ud::Wave Sine = ud::Wave::Sine, Triangle = ud::Wave::Triangle, SawUp = ud::Wave::SawUp, SawDown = ud::Wave::SawDown;

struct Note {
    int numerator = 0, denominator = 0;             // of a whole note; 0: a number, no note
};
struct Mix {
    float effect, direct, direct_pan, level_db;
};
struct Line {
    int line = 0, group_first = 0, group_last = 0;  // 1 .. 8; 0: no such line
    Source source = In;
    Note time_note;
    float time_ms = 0.0f, tap = 100.0f, feedback = 0.0f, low_cut = 0.0f, high_cut = 0.0f;
    ud::Wave wave = Sine;
    int sync = 0;
    float speed = 0.0f;
    Note speed_note;
    float depth = 0.0f;
    Phase phase = Normal;
    float pan = 0.0f, level = 10.0f;
};
struct Preset {
    int program;
    const char* name;
    unsigned kind;
    float bpm;
    Mix mix;
    Browser browser;
    Line lines[ud::kBands];
};

inline constexpr Preset kTable[] = {
    // line, group, source, TIME: note, ms, tap, fb, low, high, wave, sync, speed, its note, depth, phase, pan, level
    {82, "Double Take", Delay, 120.0f, {10.0f, 10.0f, 0.0f, -1.5f}, Listed, {
        {1, 1, 1, In   , {}     ,   19.0f, 100.0f, 0.0f, 0.0f, 2.7f, Sine    , 0, 2.7f, {}    , 4.3f, Normal ,  -9.0f, 8.5f},
        {2, 2, 2, In   , {}     ,   28.0f, 100.0f, 0.0f, 0.0f, 2.7f, Sine    , 0, 2.3f, {}    , 4.0f, Normal ,   9.0f, 8.5f},
    }},
    {88, "Drum Room", Reverb, 104.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 8, In   , {}     ,   61.0f,  11.5f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -5.0f, 6.5f},
        {2, 1, 8, In   , {}     ,   61.0f,  21.3f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   8.0f, 6.3f},
        {3, 1, 8, In   , {}     ,   61.0f,  33.6f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -5.0f, 6.3f},
        {4, 1, 8, In   , {}     ,   61.0f,  45.1f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  10.0f, 6.0f},
        {5, 1, 8, In   , {}     ,   61.0f,  57.4f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal , -10.0f, 5.8f},
        {6, 1, 8, In   , {}     ,   61.0f,  72.1f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   4.0f, 5.5f},
        {7, 1, 8, In   , {}     ,   61.0f,  86.9f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   7.0f, 5.3f},
        {8, 1, 8, In   , {}     ,   61.0f, 100.0f, 4.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -7.0f, 5.8f},
    }},
    {89, "Bass Harmonized", Chorus, 132.0f, {10.0f, 10.0f, 0.0f, -1.0f}, Listed, {
        {1, 1, 1, In   , {}     ,   13.0f, 100.0f, 0.0f, 6.6f, 0.0f, Triangle, 0, 3.4f, {}    , 5.6f, Normal ,  -9.0f, 8.0f},
        {2, 2, 2, In   , {}     ,   18.0f, 100.0f, 0.0f, 6.6f, 0.0f, Triangle, 1, 5.0f, {}    , 4.9f, Normal ,   9.0f, 8.0f},
        {3, 3, 3, In   , {}     ,   31.0f, 100.0f, 0.0f, 8.2f, 0.0f, Triangle, 0, 2.7f, {}    , 3.1f, Normal ,   0.0f, 6.0f},
    }},
    {90, "Bass Motion", Mod, 132.0f, {10.0f, 10.0f, 0.0f, -1.5f}, Listed, {
        {1, 1, 1, In   , {}     ,    1.7f, 100.0f, 6.6f, 7.5f, 4.0f, Sine    , 0, 6.0f, {1, 4}, 9.0f, Normal ,  -6.0f, 8.5f},
        {2, 2, 2, In   , {}     ,    2.1f, 100.0f, 6.6f, 7.5f, 4.0f, Sine    , 1, 1.5f, {}    , 9.0f, Normal ,   6.0f, 8.5f},
    }},
    {91, "AT Aura Dual Echo", Delay, 125.0f, {7.8f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 0, 2.5f, {}    , 3.2f, Normal , -10.0f, 7.5f},
        {3, 3, 4, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 7.5f, {}    , 3.2f, Normal ,  10.0f, 7.5f},
        {5, 5, 6, From1, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 0.0f, {}    , 3.8f, Reverse, -10.0f, 7.5f},
        {7, 7, 8, From3, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 9.7f, {}    , 2.8f, Reverse,  10.0f, 7.5f},
    }},
    {92, "AT Aura Narrow", Delay, 125.0f, {7.5f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 0, 2.5f, {}    , 2.8f, Normal ,  -4.0f, 7.5f},
        {3, 3, 4, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 7.5f, {}    , 2.8f, Normal ,   4.0f, 7.5f},
        {5, 5, 6, From1, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 0.0f, {}    , 3.2f, Reverse,  -4.0f, 7.5f},
        {7, 7, 8, From3, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 9.7f, {}    , 2.5f, Reverse,   4.0f, 7.5f},
    }},
    {93, "AT Aura Wide", Delay, 125.0f, {7.8f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 0, 2.3f, {}    , 3.8f, Normal , -10.0f, 7.5f},
        {3, 3, 4, In   , {3, 16},  360.0f,  97.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 7.5f, {}    , 3.8f, Normal ,  10.0f, 7.5f},
        {5, 5, 6, From3, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 0.0f, {}    , 4.3f, Reverse, -10.0f, 7.5f},
        {7, 7, 8, From1, {1, 4} ,  480.0f,  97.5f, 4.3f, 1.8f, 5.9f, Sine    , 1, 5.0f, {}    , 3.8f, Reverse,  10.0f, 7.5f},
    }},
    {94, "AT Aura Chorus", Delay | Chorus, 125.0f, {7.8f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 1, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 0, 2.5f, {}    , 3.2f, Normal , -10.0f, 7.5f},
        {2, 2, 2, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 7.5f, {}    , 3.2f, Normal ,  10.0f, 7.5f},
        {3, 3, 4, From1, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 0.0f, {}    , 3.8f, Reverse, -10.0f, 7.5f},
        {5, 5, 6, From2, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 9.7f, {}    , 2.8f, Reverse,  10.0f, 7.5f},
        {7, 7, 7, In   , {}     ,   17.0f, 100.0f, 0.0f, 3.0f, 4.0f, Sine    , 0, 3.4f, {}    , 3.7f, Normal , -10.0f, 7.5f},
        {8, 8, 8, In   , {}     ,   23.0f, 100.0f, 0.0f, 3.0f, 4.0f, Sine    , 7, 5.0f, {}    , 3.5f, Normal ,  10.0f, 7.5f},
    }},
    {95, "AT Aura Chorus Echo", Delay | Chorus, 125.0f, {7.8f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 1, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 0, 2.5f, {}    , 3.2f, Normal , -10.0f, 7.5f},
        {2, 2, 2, In   , {3, 16},  360.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 7.5f, {}    , 3.2f, Normal ,  10.0f, 7.5f},
        {3, 3, 4, From1, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 0.0f, {}    , 3.8f, Reverse, -10.0f, 7.5f},
        {5, 5, 6, From2, {1, 4} ,  480.0f, 100.0f, 4.3f, 1.8f, 5.9f, Sine    , 1, 9.7f, {}    , 2.8f, Reverse,  10.0f, 7.5f},
        {7, 7, 7, From3, {}     ,   17.0f, 100.0f, 0.0f, 3.0f, 4.0f, Sine    , 0, 3.2f, {}    , 3.7f, Normal , -10.0f, 7.0f},
        {8, 8, 8, From5, {}     ,   23.0f, 100.0f, 0.0f, 3.0f, 4.0f, Sine    , 7, 5.0f, {}    , 3.5f, Normal ,  10.0f, 7.0f},
    }},
    {96, "Dotted Stadium", Rhythm | Delay, 129.0f, {10.0f, 10.0f, 0.0f, -1.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  348.8f, 100.0f, 3.0f, 2.8f, 2.7f, Sine    , 0, 3.2f, {}    , 1.9f, Normal ,   7.0f, 8.3f},
        {3, 3, 4, In   , {9, 32},  523.3f, 100.0f, 0.0f, 2.8f, 2.7f, Sine    , 1, 5.0f, {}    , 1.9f, Normal ,  -7.0f, 8.0f},
    }},
    {97, "Dotted Runner", Rhythm | Delay, 118.4f, {10.0f, 10.0f, 0.0f, -4.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  380.1f, 100.0f, 7.3f, 1.8f, 0.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   0.0f, 9.5f},
        {3, 3, 3, From1, {}     ,   80.0f, 100.0f, 3.0f, 0.0f, 0.0f, Sine    , 0, 3.2f, {}    , 1.6f, Normal , -10.0f, 6.5f},
        {4, 4, 4, From1, {}     ,   80.0f, 100.0f, 3.0f, 0.0f, 0.0f, Sine    , 3, 5.0f, {}    , 1.6f, Normal ,  10.0f, 6.5f},
    }},
    {98, "Magnetic Drum", Delay, 100.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 4, In   , {1, 8} ,  300.0f,  25.0f, 5.5f, 3.5f, 5.5f, Sine    , 0, 3.2f, {}    , 1.4f, Normal ,  -4.0f, 5.5f},
        {2, 1, 4, In   , {}     ,  300.0f,  50.0f, 5.5f, 3.5f, 5.5f, Sine    , 1, 1.0f, {}    , 1.4f, Normal ,   6.0f, 5.5f},
        {3, 1, 4, In   , {}     ,  300.0f,  75.0f, 5.5f, 3.5f, 5.5f, Sine    , 1, 2.0f, {}    , 1.4f, Normal ,  -6.0f, 5.8f},
        {4, 1, 4, In   , {}     ,  300.0f, 100.0f, 5.5f, 3.5f, 5.5f, Sine    , 1, 3.0f, {}    , 1.4f, Normal ,   4.0f, 6.3f},
    }},
    {99, "Canon Trio", Delay, 150.0f, {10.0f, 10.0f, 0.0f, -1.5f}, Listed, {
        {1, 1, 2, In   , {1, 2} ,  800.0f, 100.0f, 0.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal , -10.0f, 9.0f},
        {3, 3, 6, In   , {1, 1} , 1600.0f, 100.0f, 0.0f, 2.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  10.0f, 9.0f},
    }},
    {100, "Church Swell", Delay, 115.4f, {10.0f, 10.0f, 0.0f, -3.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  390.0f, 100.0f, 0.0f, 2.8f, 4.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   0.0f, 9.5f},
        {7, 7, 7, From1, {}     ,   16.0f, 100.0f, 0.0f, 4.1f, 3.5f, Sine    , 0, 3.2f, {}    , 3.8f, Normal , -10.0f, 6.8f},
        {8, 8, 8, From1, {}     ,   22.0f, 100.0f, 0.0f, 4.1f, 3.5f, Sine    , 7, 5.0f, {}    , 3.3f, Normal ,  10.0f, 6.8f},
    }},
    {101, "Stack Wet-Dry-Wet", Delay, 150.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {1, 4} ,  400.0f, 100.0f, 2.5f, 3.5f, 4.0f, Sine    , 0, 2.7f, {}    , 2.3f, Normal , -10.0f, 6.0f},
        {3, 3, 6, In   , {1, 2} ,  800.0f, 100.0f, 2.5f, 3.5f, 4.0f, Sine    , 1, 5.0f, {}    , 2.3f, Normal ,  10.0f, 6.0f},
    }},
    {102, "Violin Lead", Delay, 104.7f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  429.8f, 100.0f, 5.0f, 3.8f, 6.6f, Sine    , 0, 3.2f, {}    , 1.9f, Normal ,  -4.0f, 5.0f},
        {3, 3, 4, In   , {3, 16},  429.8f, 100.0f, 5.0f, 3.8f, 6.6f, Sine    , 1, 2.5f, {}    , 1.9f, Normal ,   4.0f, 5.0f},
    }},
    {103, "LA Studio Wide", Chorus | Delay, 120.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {1, 4} ,  500.0f,  98.8f, 3.5f, 4.1f, 4.6f, Sine    , 0, 0.0f, {}    , 0.0f, Normal , -10.0f, 5.5f},
        {3, 3, 4, In   , {1, 4} ,  500.0f, 100.0f, 3.5f, 4.1f, 4.6f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  10.0f, 5.5f},
        {5, 5, 5, In   , {}     ,   12.0f, 100.0f, 0.0f, 4.6f, 2.7f, Sine    , 0, 3.2f, {}    , 3.9f, Normal , -10.0f, 6.5f},
        {6, 6, 6, In   , {}     ,   16.0f, 100.0f, 0.0f, 4.6f, 2.7f, Sine    , 5, 3.3f, {}    , 3.5f, Normal ,   0.0f, 6.0f},
        {7, 7, 7, In   , {}     ,   20.0f, 100.0f, 0.0f, 4.6f, 2.7f, Sine    , 5, 6.7f, {}    , 3.2f, Normal ,  10.0f, 6.5f},
    }},
    {104, "Tape Slap 135", Delay, 120.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 1, In   , {}     ,  135.0f, 100.0f, 1.0f, 3.5f, 5.0f, Sine    , 0, 3.4f, {}    , 1.2f, Normal ,   0.0f, 7.8f},
    }},
    {105, "Twin Lead Cascade", Delay, 100.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  450.0f, 100.0f, 4.0f, 4.1f, 4.6f, Sine    , 0, 2.7f, {}    , 2.1f, Normal , -10.0f, 6.3f},
        {3, 3, 4, From1, {1, 4} ,  600.0f, 100.0f, 4.0f, 4.1f, 4.6f, Sine    , 1, 5.0f, {}    , 2.1f, Normal ,  10.0f, 6.3f},
    }},
    {106, "Triplet Ping-Pong", Rhythm | Delay, 120.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 3, In   , {1, 3} ,  666.7f,  50.0f, 4.5f, 3.5f, 4.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal , -10.0f, 7.5f},
        {2, 1, 3, In   , {}     ,  666.7f, 100.0f, 4.5f, 3.5f, 4.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  10.0f, 7.5f},
    }},
    {107, "Three On Four", Rhythm | Delay, 110.0f, {10.0f, 10.0f, 0.0f, -1.0f}, Listed, {
        {1, 1, 3, In   , {1, 2} , 1090.9f,  33.3f, 3.5f, 4.1f, 4.6f, Sine    , 0, 0.0f, {}    , 0.0f, Normal , -10.0f, 6.8f},
        {2, 1, 3, In   , {}     , 1090.9f,  66.7f, 3.5f, 4.1f, 4.6f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -7.0f, 6.8f},
        {3, 1, 3, In   , {}     , 1090.9f, 100.0f, 3.5f, 4.1f, 4.6f, Sine    , 0, 0.0f, {}    , 0.0f, Normal , -10.0f, 6.8f},
        {4, 4, 7, In   , {1, 2} , 1090.9f,  25.0f, 3.5f, 5.9f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  10.0f, 6.8f},
        {5, 4, 7, In   , {}     , 1090.9f,  50.0f, 3.5f, 5.9f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   7.0f, 6.3f},
        {6, 4, 7, In   , {}     , 1090.9f,  75.0f, 3.5f, 5.9f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  10.0f, 6.8f},
        {7, 4, 7, In   , {}     , 1090.9f, 100.0f, 3.5f, 5.9f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   7.0f, 5.8f},
    }},
    {108, "Dub Skank", Rhythm | Delay, 76.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  592.1f, 100.0f, 7.6f, 6.7f, 7.9f, Sine    , 0, 3.2f, {}    , 2.1f, Normal ,  -2.0f, 8.0f},
        {3, 3, 4, In   , {3, 16},  592.1f, 100.0f, 7.0f, 7.3f, 8.6f, Sine    , 1, 2.5f, {}    , 2.1f, Normal ,   3.0f, 6.8f},
    }},
    {109, "Sixteenth Gallop", Rhythm | Delay, 126.0f, {10.0f, 10.0f, 0.0f, -1.0f}, Listed, {
        {1, 1, 3, In   , {1, 4} ,  476.2f,  50.0f, 3.0f, 3.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -7.0f, 7.5f},
        {2, 1, 3, In   , {}     ,  476.2f,  75.0f, 3.0f, 3.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   0.0f, 6.8f},
        {3, 1, 3, In   , {}     ,  476.2f, 100.0f, 3.0f, 3.8f, 3.5f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   7.0f, 7.8f},
    }},
    {110, "Seven Eight", Rhythm | Delay, 140.0f, {10.0f, 10.0f, 0.0f, -1.0f}, Listed, {
        {1, 1, 4, In   , {7, 8} , 1500.0f,  28.6f, 3.0f, 3.8f, 4.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -8.0f, 7.3f},
        {2, 1, 4, In   , {}     , 1500.0f,  57.1f, 3.0f, 3.8f, 4.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   8.0f, 7.0f},
        {3, 1, 4, In   , {}     , 1500.0f,  71.4f, 3.0f, 3.8f, 4.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   0.0f, 5.8f},
        {4, 1, 4, In   , {}     , 1500.0f, 100.0f, 3.0f, 3.8f, 4.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   0.0f, 7.5f},
    }},
    {111, "Step Pattern", Rhythm | Delay, 118.0f, {10.0f, 10.0f, 0.0f, -1.0f}, Listed, {
        {1, 1, 8, In   , {1, 2} , 1016.9f,  12.5f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -9.0f, 6.8f},
        {2, 1, 8, In   , {}     , 1016.9f,  25.0f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   5.0f, 5.0f},
        {3, 1, 8, In   , {}     , 1016.9f,  37.5f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   9.0f, 7.3f},
        {4, 1, 8, In   , {}     , 1016.9f,  50.0f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -5.0f, 5.0f},
        {5, 1, 8, In   , {}     , 1016.9f,  62.5f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -9.0f, 6.5f},
        {6, 1, 8, In   , {}     , 1016.9f,  75.0f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   9.0f, 7.5f},
        {7, 1, 8, In   , {}     , 1016.9f,  87.5f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   0.0f, 4.5f},
        {8, 1, 8, In   , {}     , 1016.9f, 100.0f, 4.0f, 5.3f, 5.0f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -6.0f, 7.0f},
    }},
    {112, "Late Bloom", Reverb, 80.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 8, In   , {}     , 1900.0f,   9.0f, 5.0f, 4.6f, 5.7f, Sine    , 0, 2.3f, {}    , 3.0f, Normal ,  -3.0f, 3.2f},
        {2, 1, 8, In   , {}     , 1900.0f,  17.0f, 5.0f, 4.6f, 5.7f, Sine    , 1, 1.2f, {}    , 3.0f, Normal ,   4.0f, 3.7f},
        {3, 1, 8, In   , {}     , 1900.0f,  28.0f, 5.0f, 4.6f, 5.7f, Sine    , 1, 2.5f, {}    , 3.0f, Normal ,  -6.0f, 4.2f},
        {4, 1, 8, In   , {}     , 1900.0f,  41.0f, 5.0f, 4.6f, 5.7f, Sine    , 1, 3.8f, {}    , 3.0f, Normal ,   7.0f, 4.8f},
        {5, 1, 8, In   , {}     , 1900.0f,  55.0f, 5.0f, 4.6f, 5.7f, Sine    , 1, 5.0f, {}    , 3.0f, Normal ,  -8.0f, 5.3f},
        {6, 1, 8, In   , {}     , 1900.0f,  70.0f, 5.0f, 4.6f, 5.7f, Sine    , 1, 6.2f, {}    , 3.0f, Normal ,   9.0f, 5.8f},
        {7, 1, 8, In   , {}     , 1900.0f,  85.0f, 5.0f, 4.6f, 5.7f, Sine    , 1, 7.5f, {}    , 3.0f, Normal , -10.0f, 6.0f},
        {8, 1, 8, In   , {}     , 1900.0f, 100.0f, 5.0f, 4.6f, 5.7f, Sine    , 1, 8.8f, {}    , 3.0f, Normal ,   6.0f, 6.3f},
    }},
    {113, "Endless Wash", Reverb, 80.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 1, In   , {}     ,  233.0f, 100.0f, 8.4f, 4.8f, 5.5f, Sine    , 0, 2.3f, {}    , 2.7f, Normal ,  -8.0f, 4.8f},
        {2, 2, 2, In   , {}     ,  311.0f, 100.0f, 8.4f, 4.8f, 5.5f, Sine    , 1, 1.2f, {}    , 2.7f, Normal ,   8.0f, 4.8f},
        {3, 3, 3, In   , {}     ,  397.0f, 100.0f, 8.4f, 4.8f, 5.5f, Sine    , 1, 2.5f, {}    , 2.7f, Normal ,  -4.0f, 4.8f},
        {4, 4, 4, In   , {}     ,  491.0f, 100.0f, 8.4f, 4.8f, 5.5f, Sine    , 1, 3.8f, {}    , 2.7f, Normal ,   4.0f, 4.8f},
        {5, 5, 5, From1, {}     ,  577.0f, 100.0f, 8.0f, 4.8f, 5.5f, Sine    , 1, 5.0f, {}    , 2.7f, Normal ,  10.0f, 4.8f},
        {6, 6, 6, From2, {}     ,  653.0f, 100.0f, 8.0f, 4.8f, 5.5f, Sine    , 1, 6.2f, {}    , 2.7f, Normal , -10.0f, 4.8f},
        {7, 7, 7, From3, {}     ,  281.0f, 100.0f, 8.0f, 4.8f, 5.5f, Sine    , 1, 7.5f, {}    , 2.7f, Normal ,   6.0f, 4.8f},
        {8, 8, 8, From4, {}     ,  353.0f, 100.0f, 8.0f, 4.8f, 5.5f, Sine    , 1, 8.8f, {}    , 2.7f, Normal ,  -6.0f, 4.8f},
    }},
    {114, "Reverse Rise", Reverb, 120.0f, {10.0f, 10.0f, 0.0f, -1.5f}, Listed, {
        {1, 1, 8, In   , {1, 2} , 1000.0f,  12.5f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -2.0f, 2.5f},
        {2, 1, 8, In   , {}     , 1000.0f,  25.0f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   3.0f, 3.2f},
        {3, 1, 8, In   , {}     , 1000.0f,  37.5f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -4.0f, 3.9f},
        {4, 1, 8, In   , {}     , 1000.0f,  50.0f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   5.0f, 4.5f},
        {5, 1, 8, In   , {}     , 1000.0f,  62.5f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -6.0f, 5.5f},
        {6, 1, 8, In   , {}     , 1000.0f,  75.0f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   7.0f, 6.5f},
        {7, 1, 8, In   , {}     , 1000.0f,  87.5f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,  -8.0f, 7.3f},
        {8, 1, 8, In   , {}     , 1000.0f, 100.0f, 0.0f, 3.5f, 3.1f, Sine    , 0, 0.0f, {}    , 0.0f, Normal ,   0.0f, 8.0f},
    }},
    {115, "Glimmer", Delay, 100.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 4, In   , {1, 4} ,  600.0f,  37.5f, 6.0f, 9.1f, 0.0f, Sine    , 0, 7.0f, {}    , 1.2f, Normal , -10.0f, 6.0f},
        {2, 1, 4, In   , {}     ,  600.0f,  62.5f, 6.0f, 9.1f, 0.0f, Sine    , 1, 2.5f, {}    , 1.2f, Normal ,   3.0f, 5.5f},
        {3, 1, 4, In   , {}     ,  600.0f,  87.5f, 6.0f, 9.1f, 0.0f, Sine    , 1, 5.0f, {}    , 1.2f, Normal ,  10.0f, 6.0f},
        {4, 1, 4, In   , {}     ,  600.0f, 100.0f, 6.0f, 9.1f, 0.0f, Sine    , 1, 7.5f, {}    , 1.2f, Normal ,  -6.0f, 5.5f},
        {5, 5, 8, In   , {3, 8} ,  900.0f,  33.3f, 5.5f, 9.7f, 0.0f, Sine    , 0, 6.4f, {}    , 1.3f, Normal ,   9.0f, 5.5f},
        {6, 5, 8, In   , {}     ,  900.0f,  58.3f, 5.5f, 9.7f, 0.0f, Sine    , 5, 2.5f, {}    , 1.3f, Normal ,  -9.0f, 5.5f},
        {7, 5, 8, In   , {}     ,  900.0f,  83.3f, 5.5f, 9.7f, 0.0f, Sine    , 5, 5.0f, {}    , 1.3f, Normal ,   3.0f, 5.0f},
        {8, 5, 8, In   , {}     ,  900.0f, 100.0f, 5.5f, 9.7f, 0.0f, Sine    , 5, 7.5f, {}    , 1.3f, Normal ,   6.0f, 5.5f},
    }},
    {116, "Three-Phase Chorus", Chorus, 120.0f, {10.0f, 10.0f, 0.0f, -1.5f}, Listed, {
        {1, 1, 1, In   , {}     ,   13.0f, 100.0f, 0.0f, 4.4f, 0.0f, Sine    , 0, 3.5f, {}    , 4.8f, Normal , -10.0f, 7.3f},
        {2, 2, 2, In   , {}     ,   17.0f, 100.0f, 0.0f, 4.4f, 0.0f, Sine    , 1, 3.3f, {}    , 4.3f, Normal ,   0.0f, 7.3f},
        {3, 3, 3, In   , {}     ,   21.0f, 100.0f, 0.0f, 4.4f, 0.0f, Sine    , 1, 6.7f, {}    , 4.0f, Normal ,  10.0f, 7.3f},
        {4, 4, 4, In   , {}     ,   13.0f, 100.0f, 0.0f, 5.9f, 0.0f, Sine    , 0, 7.8f, {}    , 1.5f, Normal ,  10.0f, 5.5f},
        {5, 5, 5, In   , {}     ,   17.0f, 100.0f, 0.0f, 5.9f, 0.0f, Sine    , 4, 3.3f, {}    , 1.4f, Normal ,   0.0f, 5.5f},
        {6, 6, 6, In   , {}     ,   21.0f, 100.0f, 0.0f, 5.9f, 0.0f, Sine    , 4, 6.7f, {}    , 1.3f, Normal , -10.0f, 5.5f},
    }},
    {117, "Vibrato Echo", Mod | Delay, 110.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  409.1f, 100.0f, 4.5f, 3.8f, 5.0f, Sine    , 0, 7.7f, {}    , 1.3f, Normal ,  -8.0f, 7.3f},
        {3, 3, 4, In   , {3, 16},  409.1f, 100.0f, 4.5f, 3.8f, 5.0f, Sine    , 1, 5.0f, {}    , 1.3f, Normal ,   8.0f, 7.3f},
    }},
    {118, "Slow Rotor", Mod, 100.0f, {10.0f, 10.0f, 0.0f, -1.0f}, Listed, {
        {1, 1, 1, In   , {}     ,    7.0f, 100.0f, 0.0f, 5.2f, 0.0f, Sine    , 0, 4.1f, {}    , 5.0f, Normal , -10.0f, 9.0f},
        {2, 2, 2, In   , {}     ,    7.0f, 100.0f, 0.0f, 5.2f, 0.0f, Sine    , 1, 5.0f, {}    , 5.0f, Normal ,  10.0f, 9.0f},
        {3, 3, 3, In   , {}     ,   13.0f, 100.0f, 0.0f, 0.0f, 6.9f, Sine    , 0, 3.8f, {}    , 4.3f, Normal ,   6.0f, 6.5f},
        {4, 4, 4, In   , {}     ,   16.0f, 100.0f, 0.0f, 0.0f, 6.9f, Sine    , 3, 5.0f, {}    , 4.0f, Normal ,  -6.0f, 6.5f},
    }},
    {119, "Deep Jet", Mod, 100.0f, {10.0f, 10.0f, 0.0f, -1.5f}, Listed, {
        {1, 1, 1, In   , {}     ,    2.6f, 100.0f, 6.8f, 0.0f, 0.0f, Sine    , 0, 2.3f, {}    , 9.4f, Normal ,  -9.0f, 7.8f},
        {2, 2, 2, In   , {}     ,    3.1f, 100.0f, 6.8f, 0.0f, 0.0f, Sine    , 1, 2.5f, {}    , 9.3f, Reverse,   9.0f, 7.8f},
    }},
    {120, "Wide Dimension", Chorus, 120.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 1, In   , {}     ,    7.5f, 100.0f, 0.0f, 5.6f, 0.0f, Triangle, 0, 3.4f, {}    , 4.7f, Normal , -10.0f, 7.5f},
        {2, 2, 2, In   , {}     ,    7.5f, 100.0f, 0.0f, 5.6f, 0.0f, Triangle, 1, 5.0f, {}    , 4.7f, Normal ,  10.0f, 7.5f},
        {3, 3, 3, In   , {}     ,    7.5f, 100.0f, 0.0f, 6.9f, 0.0f, Triangle, 1, 0.0f, {}    , 4.7f, Reverse,  10.0f, 5.5f},
        {4, 4, 4, In   , {}     ,    7.5f, 100.0f, 0.0f, 6.9f, 0.0f, Triangle, 1, 5.0f, {}    , 4.7f, Reverse, -10.0f, 5.5f},
    }},
    {121, "Space Heads", Delay, 110.0f, {10.0f, 10.0f, 0.0f, -1.5f}, Listed, {
        {1, 1, 3, In   , {3, 8} ,  818.2f,  33.3f, 6.0f, 4.8f, 6.1f, Sine    , 0, 3.2f, {}    , 1.8f, Normal ,  -4.0f, 7.0f},
        {2, 1, 3, In   , {}     ,  818.2f,  66.7f, 6.0f, 4.8f, 6.1f, Sine    , 1, 3.3f, {}    , 1.8f, Normal ,   4.0f, 6.8f},
        {3, 1, 3, In   , {}     ,  818.2f, 100.0f, 6.0f, 4.8f, 6.1f, Sine    , 1, 6.7f, {}    , 1.8f, Normal ,   0.0f, 7.3f},
    }},
    {122, "Dark Bucket", Delay, 118.4f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 2, In   , {3, 16},  380.1f, 100.0f, 5.6f, 3.5f, 7.9f, Sine    , 0, 3.4f, {}    , 2.2f, Normal ,  -5.0f, 7.0f},
        {3, 3, 4, In   , {3, 16},  380.1f, 100.0f, 5.6f, 3.5f, 7.9f, Sine    , 1, 2.5f, {}    , 2.2f, Normal ,   5.0f, 7.0f},
    }},
    {123, "Oil Drum", Mod | Delay, 100.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 3, In   , {}     ,  186.0f,  47.0f, 6.0f, 5.0f, 8.6f, Sine    , 0, 5.0f, {}    , 2.1f, Normal ,  -3.0f, 6.8f},
        {2, 1, 3, In   , {}     ,  186.0f,  78.0f, 6.0f, 5.0f, 8.6f, Sine    , 1, 3.3f, {}    , 2.1f, Normal ,   4.0f, 6.5f},
        {3, 1, 3, In   , {}     ,  186.0f, 100.0f, 6.0f, 5.0f, 8.6f, Sine    , 1, 6.7f, {}    , 2.1f, Normal ,   0.0f, 7.3f},
    }},
    {124, "Steel Plate", Reverb, 100.0f, {10.0f, 10.0f, 0.0f, 0.0f}, Listed, {
        {1, 1, 1, In   , {}     ,   23.7f, 100.0f, 5.0f, 6.6f, 3.1f, Sine    , 0, 3.8f, {}    , 1.6f, Normal ,  -6.0f, 6.8f},
        {2, 2, 2, In   , {}     ,   31.1f, 100.0f, 5.0f, 6.6f, 3.1f, Sine    , 1, 1.2f, {}    , 1.4f, Normal ,   6.0f, 6.8f},
        {3, 3, 3, In   , {}     ,   37.9f, 100.0f, 5.0f, 6.6f, 3.1f, Sine    , 1, 2.5f, {}    , 1.3f, Normal , -10.0f, 6.8f},
        {4, 4, 4, In   , {}     ,   43.3f, 100.0f, 5.0f, 6.6f, 3.1f, Sine    , 1, 3.8f, {}    , 1.3f, Normal ,  10.0f, 6.8f},
        {5, 5, 5, From1, {}     ,   71.3f, 100.0f, 7.4f, 6.6f, 3.1f, Sine    , 1, 5.0f, {}    , 1.2f, Normal ,   8.0f, 7.5f},
        {6, 6, 6, From2, {}     ,   83.9f, 100.0f, 7.4f, 6.6f, 3.1f, Sine    , 1, 6.2f, {}    , 1.2f, Normal ,  -8.0f, 7.5f},
        {7, 7, 7, From3, {}     ,   97.1f, 100.0f, 7.4f, 6.6f, 3.1f, Sine    , 1, 7.5f, {}    , 1.2f, Normal ,  10.0f, 7.5f},
        {8, 8, 8, From4, {}     ,  109.7f, 100.0f, 7.4f, 6.6f, 3.1f, Sine    , 1, 8.8f, {}    , 1.2f, Normal , -10.0f, 7.5f},
    }},
};

/// The numbers that are these presets': 82, where the original has Blank, and from 88 on, where it has Loop Sampling 1 .. 3 and ends.
/// Each has a step of its own in the host's parameter, in this order and the empty ones too: one filled later moves no lane.
constexpr int kAlone = 82, kRunFirst = 88, kRunLast = 127;
constexpr int kCount = 1 + kRunLast - kRunFirst + 1;
constexpr int NumberAt(int index) { return index == 0 ? kAlone : kRunFirst + index - 1; }           // 0 .. kCount - 1
constexpr int IndexOf(int number) {                 // -1: no number of theirs
    return number == kAlone ? 0 : number >= kRunFirst && number <= kRunLast ? number - kRunFirst + 1 : -1;
}

/// The entry of a number; null: it is empty, or none of these presets'.
constexpr const Preset* Find(int program) {
    for (const Preset& preset : kTable) {
        if (preset.program == program) return &preset;
    }
    return nullptr;
}

/// An entry as the pedal plays it: the lines it does not name are off - in a group, with the group's bands and its TIME.
constexpr ud::Patch PatchOf(const Preset& preset) {
    ud::Patch patch = ud::BlankPatch();
    patch.effect_level = preset.mix.effect;
    patch.direct_level = preset.mix.direct;
    patch.direct_pan = preset.mix.direct_pan;
    patch.level_db = preset.mix.level_db;
    for (const Line& line : preset.lines) {
        if (line.line == 0 || line.line != line.group_first) continue;
        for (int number = line.group_first; number <= line.group_last; ++number) {
            patch.band[number - 1] = ud::BandOff(number, line.group_first, line.group_last);
            patch.band[number - 1].time_ms = line.time_ms;
        }
    }
    for (const Line& line : preset.lines) {
        if (line.line == 0) continue;
        ud::BandParams& band = patch.band[line.line - 1];
        band.on = true;
        band.connect = static_cast<std::uint8_t>(line.source);
        band.phase_reverse = line.phase == Reverse;
        band.sync = static_cast<std::uint8_t>(line.sync);
        band.wave = line.wave;
        band.low_cut = line.low_cut;
        band.high_cut = line.high_cut;
        band.feedback = line.feedback;
        band.tap = line.tap;
        band.speed = line.speed;
        band.depth = line.depth;
        band.pan = line.pan;
        band.level = line.level;
    }
    return patch;
}

constexpr double MsOf(Note note, float bpm) { return 240000.0 * note.numerator / note.denominator / static_cast<double>(bpm); }

/// Whether an entry is as the head of this file says.
constexpr bool Right(const Preset& preset) {
    const auto within = [](float value, float least, float most) { return value >= least && value <= most; };
    int length = 0;
    for (; preset.name[length] != '\0'; ++length) {
        if (preset.name[length] < ' ' || preset.name[length] > '~') return false;
    }
    if (IndexOf(preset.program) < 0 || length == 0 || length > 47 || (preset.kind & ~(Delay | Chorus | Reverb | Mod | Rhythm)) != 0
        || preset.kind == 0 || !within(preset.bpm, 30.0f, 300.0f) || !within(preset.mix.effect, 0.0f, 10.0f) || !within(preset.mix.direct, 0.0f, 10.0f)
        || !within(preset.mix.direct_pan, -10.0f, 10.0f) || !within(preset.mix.level_db, ud::kLevelLowestDb, ud::kLevelHighestDb)) {
        return false;
    }
    int group_of[ud::kBands + 1] = {};              // the first line of the group each line is in; 0: in none
    bool there[ud::kBands + 1] = {};
    int before = 0, lines = 0;
    for (const Line& line : preset.lines) {
        if (line.line == 0) continue;
        if (line.line <= before || line.line > ud::kBands || line.group_first < 1 || line.group_last > ud::kBands || line.line < line.group_first
            || line.line > line.group_last) {
            return false;
        }
        before = line.line;
        there[line.line] = true;
        ++lines;
        if (line.line != line.group_first) continue;
        for (int number = line.group_first; number <= line.group_last; ++number) {
            if (group_of[number] != 0) return false;
            group_of[number] = line.group_first;
        }
    }
    for (const Line& line : preset.lines) {
        if (line.line == 0) continue;
        const Line* head = nullptr;
        for (const Line& other : preset.lines) {
            if (other.line != 0 && other.line == line.group_first) head = &other;
        }
        const float longest = static_cast<float>(line.group_last - line.group_first + 1) * ud::kSegmentMs - ud::kMarginMs;
        if (group_of[line.line] != line.group_first || head == nullptr || head->group_last != line.group_last || head->time_ms != line.time_ms
            || (line.source != In && !there[line.source]) || line.sync < 0 || line.sync > ud::kBands || (line.sync != 0 && !there[line.sync])
            || !within(line.time_ms, ud::scale::kMinTimeMs, longest) || !within(line.tap, 0.0f, 100.0f) || !within(line.feedback, 0.0f, 10.0f)
            || !within(line.low_cut, 0.0f, 10.0f) || !within(line.high_cut, 0.0f, 10.0f) || !within(line.speed, 0.0f, 10.0f)
            || !within(line.depth, 0.0f, 10.0f) || !within(line.pan, -10.0f, 10.0f) || !within(line.level, 0.0f, 10.0f)) {
            return false;
        }
        if (line.time_note.denominator != 0) {
            const double length_ms = MsOf(line.time_note, preset.bpm), off = length_ms - static_cast<double>(line.time_ms);
            if (line.line != line.group_first || off > 0.06 || off < -0.06 || length_ms > static_cast<double>(longest)) return false;
        }
    }
    return lines > 0;
}

/// The first program whose entry is not as the head of this file says, or stands before the entry above it; kNoneWrong: there is
/// none - a number nobody types, as 0 is one a slip of the hand may.
constexpr int kNoneWrong = -999999;
constexpr int FirstWrong() {
    int before = 0;
    for (const Preset& preset : kTable) {
        if (preset.program <= before || !Right(preset)) return preset.program;
        before = preset.program;
    }
    return kNoneWrong;
}
static_assert(FirstWrong() == kNoneWrong, "an entry of the new presets is wrong: the program is the first number");

}  // namespace programs
