// Checks the VST3 plug-in the way a host meets it: loads the file, asks its factory, makes the plug-in, plays
// sound through it, switches its bypass, opens its window and clicks in it. Not part of the firmware; build.ps1 -Check builds and runs it.
//
//   vst3_check <plug-in file> <folder for what it writes> [--ud-host <ud_host.exe>]
//   vst3_check unseen <file for what it prints> <program> [its arguments ...]
//                                     runs another program - a validator that opens the plug-in's window - on a
//                                     desktop of its own: its windows are real, but nobody sees them and nothing
//                                     takes the keyboard away from what the user is doing. Exit code: the program's
//
// The sound is compared with host::PedalOnBoard played directly, without its board, as the plug-in has it - the
// plug-in has to give the very same bits, whatever the size of the host's blocks - and, with --ud-host, with the WAV
// files "ud_host render <patch> --board none" makes of the same recording. Its Level is checked against the same
// sound times the gain of LEVEL. The window is opened in a window of this program's that is on the screen but cannot
// be seen (it lets everything through and takes no clicks), so that it is really painted; its pictures are written
// to <folder>\window*.png.
//
// The exit code is 0 when everything is as it should be.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// The firmware's headers come first: windows.h turns words they use as names into macros.
#include "../host/pedal_on_board.h"
#include "../host/png.h"
#include "../host/wav.h"
#include "factory_tempo.h"
#include "graph_spread.h"
#include "new_presets.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-const-variable"
#pragma clang diagnostic ignored "-Wconstant-conversion"
#endif
#include "../reference/vst3_c_api/vst3_c_api.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#else
// Linux and macOS: the audio, state and pattern checks; Linux's window has its own checks (vst3_check_x11.h)
#include <cstdlib>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>

#if defined(__linux__)
#include "platform_x11.h"
#elif defined(__APPLE__)
#include "platform_mac.h"
#endif
extern char** environ;
#endif
#include "float_mode.h"

namespace {

// ---- the report -----------------------------------------------------------------------------------------------------------

int checks_passed = 0, checks_failed = 0;

void Report(bool good, const char* format, ...) {
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    std::printf("%s  %s\n", good ? "ok  " : "FAIL", line);
    std::fflush(stdout);
    (good ? checks_passed : checks_failed) += 1;
}

void Note(const char* format, ...) {
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    std::printf("      %s\n", line);
    std::fflush(stdout);
}

// ---- what the plug-in is expected to be ------------------------------------------------------------------------------------

const Steinberg_TUID kClassId = SMTG_INLINE_UID(0xFBD469FD, 0xB2D44613, 0x8B3FD40C, 0x2F970A0A);
constexpr Steinberg_Vst_ParamID kPatchParameter = 0;
constexpr Steinberg_Vst_ParamID kBypassParameter = 1;
constexpr Steinberg_Vst_ParamID kLevelParameter = 2;
constexpr Steinberg_Vst_ParamID kFirstControlParameter = 3;     // "Control 1" .. "Control 8"
constexpr int kControls = 8;
constexpr Steinberg_Vst_ParamID kExpressionParameter = kFirstControlParameter + kControls;     // "Expression" (0.3.1)
constexpr int kParameters = 5 + kControls;           // Patch, Bypass, Level, the controls, Expression and Morph (0.7)
constexpr int kMidiParameters = 6;                   // 0.8: CC70's and CC71's, Program, CC0's and CC32's, not automated; New Patch ...
constexpr Steinberg_Vst_ParamID kFactoryByCc = 14, kUserByCc = 15;    // ... their IDs (CheckMidi) ...
constexpr Steinberg_Vst_ParamID kProgramParameter = 13, kBankByCc0 = 16, kBankLowByCc32 = 17;  // ... (CheckProgramChange, M11)
constexpr int kPrograms = 128;                       // a program change's 0..127: the list's 1 .. 128 (0.8)
constexpr double kNoCcYet = 0.5;                     // CC70's parameter at first: between 63 and 64, no CC's value
constexpr int kFactoryPlaces = ud::kPedalPatchCount;   // Patch's first 90 steps, the original's presets ...
constexpr int kUserPlaces = 90;                          // ... and U1 .. U90, the user's (0.5.0)
constexpr int kPlaces = kFactoryPlaces + kUserPlaces;    // Patch's steps: the new presets are none of them (CheckNewPrograms)
constexpr Steinberg_Vst_ParamID kNewPatchParameter = 18;    // "New Patch": Follow Patch, then the new presets' numbers in the list

// The list, 1 .. 128, as the window shows it and MIDI counts it (0.8, the author's decision 29 of 26.12.2026) - put together here from the
// decision, not by the plug-in's code: the original's presets at the numbers they had, but its Blank at 128 and its Loop Sampling 1 .. 3 at
// none; 82, where Blank was, and 88 .. 127 are the new presets'.
constexpr int kNewPrograms = 41;
const std::vector<int>& NewNumbers() {
    static const std::vector<int> numbers = [] {
        std::vector<int> all = {82};
        for (int number = 88; number <= 127; ++number) all.push_back(number);
        return all;
    }();
    return numbers;
}
/// The step of "New Patch" for a number of the list: 1 .. 41; 0: Follow Patch.
int NewStepOf(int program) {
    if (program == 0) return 0;
    const auto& all = NewNumbers();
    const auto at = std::find(all.begin(), all.end(), program);
    if (at == all.end()) Report(false, "a check asks New Patch for %d, which is no new preset's number", program);
    return static_cast<int>(at - all.begin()) + 1;
}
double NewPatchOf(int program) { return static_cast<double>(NewStepOf(program)) / static_cast<double>(kNewPrograms); }
/// The number in the list of a preset of Patch's, by its place 0 .. 89; 0: the list leaves it out.
int NumberShown(int place) {
    const int original = static_cast<int>(ud::kPedalPatches.number[place]);
    return original == 911 ? 128 : original >= 931 ? 0 : place + 1;
}
/// ... and back: Patch's place 0 .. 89; -1: the number is a new preset's, or empty.
int PlaceShownAt(int number) {
    for (int place = 0; number > 0 && place < kFactoryPlaces; ++place) {
        if (NumberShown(place) == number) return place;
    }
    return -1;
}
const int kBlankPlace = PlaceShownAt(128);
[[maybe_unused]] constexpr int kBeforeTheRun = 86;    // the place of 87, the last of the original's before the new ones from 88 on
/// The numbers of the new presets' that have one, in order; `listed`: those the browser and its arrows have. Which go before 0.8 is
/// out is the author's to say: no check may need one of them in particular (R-44).
std::vector<int> PresentPrograms(bool listed = false) {
    std::vector<int> present;
    for (const int program : NewNumbers()) {
        const programs::Preset* preset = programs::Find(program);
        if (preset != nullptr && (!listed || preset->browser == programs::Listed)) present.push_back(program);
    }
    return present;
}
/// Those that stand one after the other in the list: from 88 on.
[[maybe_unused]] std::vector<int> PresentRun(bool listed = false) {
    std::vector<int> run = PresentPrograms(listed);
    run.erase(run.begin(), std::lower_bound(run.begin(), run.end(), 88));
    return run;
}
/// A check that wants a few of them says so where the table has fewer; it is never read past its end (R-52).
bool EnoughPrograms(const std::vector<int>& programs, std::size_t least, const char* check) {
    if (programs.size() < least) Report(false, "%s wants %zu of the new presets, there are %zu", check, least, programs.size());
    return programs.size() >= least;
}
/// A new preset's label, as its table has it.
std::string NewLabelOf(int program) {
    const programs::Preset* preset = programs::Find(program);
    return std::to_string(program) + " " + (preset != nullptr ? preset->name : "(empty)");
}
/// LEVEL as the plug-in's description has it: -20..+6 dB in steps of 0.5 - 53 steps, 0 dB the 41st.
constexpr int kLevelSteps = 53;
constexpr int kLevelZeroStep = 40;
static_assert(ud::kLevelLowestDb == -20.0f && ud::kLevelHighestDb == 6.0f && ud::kLevelStepDb == 0.5f,
              "the pedal's LEVEL has another range than the plug-in's description");

/// The pedal as the plug-in has it (multitap_vst3.cpp, PluginBoard): no board around it - what the engine computes
/// is what comes out -, the Live mode, and "effect off" the pedal's "Dry" mode.
host::BoardModel PluginBoard() {
    host::BoardModel model;
    model.bypass = ud::BypassMode::Dry;
    model.dry = ud::DryPath::Live;
    model.board = false;
    return model;
}

double NormalizedOf(int place) { return static_cast<double>(place) / static_cast<double>(kPlaces - 1); }
int NumberOf(int place) {
    return place >= kFactoryPlaces ? 1000 + place - kFactoryPlaces + 1 : static_cast<int>(ud::kPedalPatches.number[place]);
}

/// LEVEL's step n: the value n / 52, the decibels -20 + n / 2, and the gain the pedal's own LevelGain makes of them.
double NormalizedOfLevel(int step) { return static_cast<double>(step) / static_cast<double>(kLevelSteps - 1); }
float DbOfLevel(int step) { return ud::kLevelLowestDb + static_cast<float>(step) * ud::kLevelStepDb; }
float GainOfLevel(int step) { return ud::LevelGain(DbOfLevel(step)); }

/// "-3.5 dB", "0.0 dB", "+6.0 dB": the text the description gives a step of LEVEL.
std::string LevelText(int step) {
    char text[24];
    const float db = DbOfLevel(step);
    std::snprintf(text, sizeof(text), db > 0.0f ? "+%.1f dB" : "%.1f dB", static_cast<double>(db));
    return text;
}

/// A number of 32 bits, low byte first, as the state keeps them.
std::uint32_t TakeNumber(const unsigned char* from) {
    return from[0] | (from[1] << 8) | (from[2] << 16) | (static_cast<std::uint32_t>(from[3]) << 24);
}

float TakeFloat(const unsigned char* from) {
    const std::uint32_t bits = TakeNumber(from);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void PushNumber(std::vector<unsigned char>& bytes, std::uint32_t number) {
    for (int byte = 0; byte < 4; ++byte) {
        bytes.push_back(static_cast<unsigned char>(number >> (8 * byte)));
    }
}

void PushFloat(std::vector<unsigned char>& bytes, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    PushNumber(bytes, bits);
}

/// A patch as the description of the state has it: for each band its eight switches and choices, a byte each (on,
/// input, CONNECT, PHASE, GROUP's first and last, SYNC, WAVE), its nine knobs as floats (TIME, LCF, HCF, FEEDBACK, TAP,
/// SPEED, DEPTH, PAN, LEVEL); then EFFECT LEVEL, DIRECT LEVEL, DIRECT PAN, the dry sound's way (0 analogue, 1 the
/// engine's) and LEVEL - 372 bytes.
void PushPatch(std::vector<unsigned char>& bytes, const ud::Patch& patch) {
    for (const ud::BandParams& band : patch.band) {
        const unsigned char switches[8] = {static_cast<unsigned char>(band.on ? 1 : 0), static_cast<unsigned char>(band.input_on ? 1 : 0),
                                           band.connect, static_cast<unsigned char>(band.phase_reverse ? 1 : 0),
                                           band.group_first, band.group_last, band.sync, static_cast<unsigned char>(band.wave)};
        bytes.insert(bytes.end(), switches, switches + 8);
        for (const float knob : {band.time_ms, band.low_cut, band.high_cut, band.feedback, band.tap, band.speed, band.depth, band.pan, band.level}) {
            PushFloat(bytes, knob);
        }
    }
    PushFloat(bytes, patch.effect_level);
    PushFloat(bytes, patch.direct_level);
    PushFloat(bytes, patch.direct_pan);
    PushNumber(bytes, patch.dry_way == ud::DryWay::Analogue ? 0u : 1u);
    PushFloat(bytes, patch.level_db);
}

/// A control as the state keeps it: where it stands, its parameter (ud::ControlTarget), its band, its two ends.
struct ControlBytes {
    float position = 0.0f;
    ud::ControlTarget target = ud::ControlTarget::Off;
    std::uint32_t band = 1;
    float minimum = 0.0f, maximum = 10.0f;
};

/// A state put together from the description (multitap_vst3.cpp, "what a project keeps") - not by the plug-in's code:
/// version 5, the patch's number, the bypass, LEVEL in tenths of a decibel, eight controls, the patches edited, and the
/// names of the user patches among them. A later version may be written, with records longer than 376 bytes: what it
/// adds to a record is filled with 0xEE. Version 4 has no names.
std::vector<unsigned char> StateBytes(int number, bool bypassed, std::int32_t tenths, const std::vector<ControlBytes>& controls = std::vector<ControlBytes>(8),
                                      const std::vector<std::pair<int, ud::Patch>>& edited = {}, std::uint32_t version = 6,
                                      std::uint32_t record = 404, const std::vector<std::pair<int, std::u16string>>& names = {},
                                      bool sync = false, const std::vector<std::vector<unsigned char>>& tempos = {}) {
    std::vector<unsigned char> bytes = {'U', 'D', 'M', 'T'};
    for (const std::uint32_t value : {version, static_cast<std::uint32_t>(number), 0u, bypassed ? 1u : 0u, static_cast<std::uint32_t>(tenths)}) {
        PushNumber(bytes, value);
    }
    PushNumber(bytes, static_cast<std::uint32_t>(controls.size()));
    for (const ControlBytes& control : controls) {
        PushFloat(bytes, control.position);
        PushNumber(bytes, static_cast<std::uint32_t>(control.target));
        PushNumber(bytes, control.band);
        PushFloat(bytes, control.minimum);
        PushFloat(bytes, control.maximum);
    }
    PushNumber(bytes, record);
    PushNumber(bytes, static_cast<std::uint32_t>(edited.size()));
    for (std::size_t index = 0; index < edited.size(); ++index) {
        PushNumber(bytes, static_cast<std::uint32_t>(edited[index].first));
        PushPatch(bytes, edited[index].second);
        if (record >= 404) {                        // from version 6: the patch's tempo - 120, no notes, unless given
            if (index < tempos.size()) {
                bytes.insert(bytes.end(), tempos[index].begin(), tempos[index].end());
            } else {
                PushFloat(bytes, 120.0f);
                bytes.insert(bytes.end(), 24, 0);
            }
        }
        bytes.insert(bytes.end(), record > 404 ? record - 404 : (record > 376 && record < 404 ? record - 376 : 0), 0xEE);
    }
    if (version >= 5) {                             // each name: the number, then 48 characters of UTF-16
        PushNumber(bytes, 100u);
        PushNumber(bytes, static_cast<std::uint32_t>(names.size()));
        for (const auto& one : names) {
            PushNumber(bytes, static_cast<std::uint32_t>(one.first));
            for (int sign = 0; sign < 48; ++sign) {
                const char16_t letter = sign < static_cast<int>(one.second.size()) && sign < 47 ? one.second[static_cast<std::size_t>(sign)] : u'\0';
                bytes.push_back(static_cast<unsigned char>(letter & 0xFF));
                bytes.push_back(static_cast<unsigned char>(letter >> 8));
            }
        }
    }
    if (version >= 6) {                             // the plug-in's own settings: Sync to host
        PushNumber(bytes, 4u);
        PushNumber(bytes, sync ? 1u : 0u);
    }
    return bytes;
}

/// The state's patch number, bypass and LEVEL (the first twenty-four bytes), whatever follows them.
bool StateSays(const std::vector<unsigned char>& state, int number, bool bypassed, std::int32_t tenths) {
    return state.size() >= 24 && std::memcmp(state.data(), "UDMT", 4) == 0 && TakeNumber(state.data() + 4) == 6
        && static_cast<int>(TakeNumber(state.data() + 8)) == number && TakeNumber(state.data() + 16) == (bypassed ? 1u : 0u)
        && static_cast<std::int32_t>(TakeNumber(state.data() + 20)) == tenths;
}

/// The patches a state of version 4 says were edited, by their numbers - and how many there are (-1: none of that kind).
int EditedIn(const std::vector<unsigned char>& state, std::vector<std::pair<int, ud::Patch>>* edited = nullptr) {
    if (state.size() < 28 || TakeNumber(state.data() + 4) < 4) {
        return -1;
    }
    const std::size_t controls = TakeNumber(state.data() + 24);
    const std::size_t at = 28 + controls * 20;
    if (state.size() < at + 8) {
        return -1;
    }
    const std::size_t record = TakeNumber(state.data() + at), count = TakeNumber(state.data() + at + 4);
    if (state.size() < at + 8 + record * count) {
        return -1;
    }
    for (std::size_t index = 0; edited != nullptr && index < count; ++index) {
        const unsigned char* from = state.data() + at + 8 + index * record;
        ud::Patch patch = ud::BlankPatch();
        for (int band = 0; band < ud::kBands; ++band) {
            const unsigned char* bytes = from + 4 + band * 44;
            ud::BandParams& params = patch.band[band];
            params.on = bytes[0] != 0;
            params.input_on = bytes[1] != 0;
            params.connect = bytes[2];
            params.phase_reverse = bytes[3] != 0;
            params.group_first = bytes[4];
            params.group_last = bytes[5];
            params.sync = bytes[6];
            params.wave = static_cast<ud::Wave>(bytes[7]);
            float* knobs[9] = {&params.time_ms, &params.low_cut, &params.high_cut, &params.feedback, &params.tap, &params.speed, &params.depth, &params.pan, &params.level};
            for (int knob = 0; knob < 9; ++knob) {
                *knobs[knob] = TakeFloat(bytes + 8 + 4 * knob);
            }
        }
        const unsigned char* rest = from + 4 + ud::kBands * 44;
        patch.effect_level = TakeFloat(rest);
        patch.direct_level = TakeFloat(rest + 4);
        patch.direct_pan = TakeFloat(rest + 8);
        patch.dry_way = TakeNumber(rest + 12) == 0 ? ud::DryWay::Analogue : ud::DryWay::Engine;
        patch.level_db = TakeFloat(rest + 16);
        edited->push_back({static_cast<int>(TakeNumber(from)), patch});
    }
    return static_cast<int>(count);
}

/// A control of a state of version 4.
[[maybe_unused]] ControlBytes ControlIn(const std::vector<unsigned char>& state, int control) {
    ControlBytes read;
    const std::size_t at = 28 + static_cast<std::size_t>(control) * 20;
    if (state.size() >= at + 20) {
        read.position = TakeFloat(state.data() + at);
        read.target = static_cast<ud::ControlTarget>(TakeNumber(state.data() + at + 4));
        read.band = TakeNumber(state.data() + at + 8);
        read.minimum = TakeFloat(state.data() + at + 12);
        read.maximum = TakeFloat(state.data() + at + 16);
    }
    return read;
}

/// The label of a place, as the plug-in names it - the user's slots empty, as the check's own bank leaves them; a preset the list
/// leaves out has no number in it.
std::string LabelOf(int place) {
    char label[160];
    if (place >= kFactoryPlaces) {
        std::snprintf(label, sizeof(label), "U%d (empty)", place - kFactoryPlaces + 1);
    } else if (place < 27) {
        const char* family = place < 12 ? "Chorus" : place < 21 ? "Stereo Lead" : place < 23 ? "Swell" : "Vintage Echo";
        if (place == 23) {
            return "24 Legacy Mic Echo";
        }
        const int first = place < 12 ? 0 : place < 21 ? 12 : place < 23 ? 21 : 24;
        std::snprintf(label, sizeof(label), "%d Legacy %s %02d", place + 1, family, place - first + 1);
    } else {
        // The sheet's "(AC: ...)" is the Expression parameter from 0.3.1 on: not part of the name any more.
        std::string name = ud::kFactoryPatchNames[ud::kPedalPatches.factory[place]].name;
        const std::size_t mark = name.find(" - (AC: ");
        if (mark != std::string::npos) {
            name.resize(mark);
        }
        if (NumberShown(place) == 0) return name;
        std::snprintf(label, sizeof(label), "%d %s", NumberShown(place), name.c_str());
    }
    return label;
}
/// The label of a number of the list, 1 .. 128.
std::string ListLabelOf(int number) {
    const int place = PlaceShownAt(number);
    return place >= 0 ? LabelOf(place) : NewLabelOf(number);
}

/// "011" to the place in the pedal's list.
int PlaceOfName(const std::string& name) { return ud::PedalPlace(ud::kPedalPatches, std::atoi(name.c_str())); }

std::string Narrow(const char16_t* text) {
    std::string narrow;
    for (; *text != 0; ++text) {
        narrow.push_back(*text < 128 ? static_cast<char>(*text) : '?');
    }
    return narrow;
}

std::vector<char16_t> Wide(const std::string& text) {
    std::vector<char16_t> wide(text.begin(), text.end());
    wide.push_back(0);
    return wide;
}

bool SameId(const char* one, const char* other) { return std::memcmp(one, other, sizeof(Steinberg_TUID)) == 0; }

// ---- the host's side of the interfaces ---------------------------------------------------------------------------------

/// One interface of an object: a pointer to this is what the plug-in is given.
struct Face {
    const void* table = nullptr;
    void* self = nullptr;
};

template <typename Object>
Object& Of(void* face) {
    return *static_cast<Object*>(static_cast<Face*>(face)->self);
}

/// Reference counting for objects of this program that live on its stack: the count is only looked at, at the end
/// - whoever took a hold has to have let go of it.
struct Counted {
    int holds = 1;
};

template <typename Object>
Steinberg_uint32 SMTG_STDMETHODCALLTYPE Hold(void* face) {
    return static_cast<Steinberg_uint32>(++Of<Object>(face).holds);
}

template <typename Object>
Steinberg_uint32 SMTG_STDMETHODCALLTYPE LetGo(void* face) {
    return static_cast<Steinberg_uint32>(--Of<Object>(face).holds);
}

/// What the plug-in gets at initialize(): the host itself.
struct HostContext : Counted {
    Face face;
    HostContext() { face = Face{&kTable, this}; }
    Steinberg_FUnknown* AsUnknown() { return reinterpret_cast<Steinberg_FUnknown*>(&face); }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IHostApplication_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<HostContext>(face).holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetName(void*, Steinberg_Vst_TChar* name) {
        const char text[] = "MultiTap check";
        for (std::size_t at = 0; at < sizeof(text); ++at) {
            name[at] = static_cast<char16_t>(text[at]);
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE CreateInstance(void*, char*, char*, void** object) {
        *object = nullptr;
        return Steinberg_kNotImplemented;
    }
    static const Steinberg_Vst_IHostApplicationVtbl kTable;
};

const Steinberg_Vst_IHostApplicationVtbl HostContext::kTable = {
    &HostContext::Query, &Hold<HostContext>, &LetGo<HostContext>, &HostContext::GetName, &HostContext::CreateInstance,
};

/// What the plug-in tells when its window changes a parameter. A host hands such a value on to process(): the
/// audio thread of this program does (Audio, below) when `forward_to` is set - the patch there, LEVEL's step to
/// `forward_level_to`.
struct Handler : Counted {
    Face face, second;                              // IComponentHandler, IComponentHandler2
    int begun = 0, performed = 0, ended = 0, restarts = 0;
    int dirty = 0;                                  // setDirty(true): the project has changed
    bool in_order = true;                           // begin, perform, end - and nothing in between
    Steinberg_Vst_ParamID last_id = 0xFFFFFFFFu;
    double last_value = -1.0;
    std::vector<std::pair<Steinberg_Vst_ParamID, double>> told;    // every performEdit since Forget
    std::atomic<int>* forward_to = nullptr;
    std::atomic<int>* forward_level_to = nullptr;
    std::atomic<double>* forward_controls_to = nullptr;    // eight of them
    Steinberg_int32 last_restart = 0;
    int midi_changes = 0;                           // restartComponent(kMidiCCAssignmentChanged): the CCs' table (M14)

    Handler() {
        face = Face{&kTable, this};
        second = Face{&kSecondTable, this};
    }
    Steinberg_Vst_IComponentHandler* AsHandler() { return reinterpret_cast<Steinberg_Vst_IComponentHandler*>(&face); }
    void Forget() {
        begun = performed = ended = 0;
        in_order = true;
        told.clear();
    }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        Handler& handler = Of<Handler>(face);
        Face* found = nullptr;
        if (SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IComponentHandler_iid)) {
            found = &handler.face;
        } else if (SameId(iid, Steinberg_Vst_IComponentHandler2_iid)) {
            found = &handler.second;
        }
        *object = found;
        if (found != nullptr) {
            ++handler.holds;
        }
        return found != nullptr ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetDirty(void* face, Steinberg_TBool state) {
        Of<Handler>(face).dirty += state ? 1 : 0;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE RequestOpenEditor(void*, Steinberg_FIDString) { return Steinberg_kResultFalse; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GroupEdit(void*) { return Steinberg_kResultOk; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE BeginEdit(void* face, Steinberg_Vst_ParamID id) {
        Handler& handler = Of<Handler>(face);
        handler.in_order = handler.in_order && handler.begun == handler.ended;
        ++handler.begun;
        handler.last_id = id;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE PerformEdit(void* face, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue value) {
        Handler& handler = Of<Handler>(face);
        handler.in_order = handler.in_order && handler.begun == handler.ended + 1 && id == handler.last_id;
        ++handler.performed;
        handler.last_value = value;
        handler.told.push_back({id, value});
        if (handler.forward_to != nullptr && id == kPatchParameter) {
            handler.forward_to->store(static_cast<int>(value * (kPlaces - 1) + 0.5), std::memory_order_relaxed);
        }
        if (handler.forward_level_to != nullptr && id == kLevelParameter) {
            handler.forward_level_to->store(static_cast<int>(value * (kLevelSteps - 1) + 0.5), std::memory_order_relaxed);
        }
        if (handler.forward_controls_to != nullptr && id >= kFirstControlParameter && id < kFirstControlParameter + kControls) {
            handler.forward_controls_to[id - kFirstControlParameter].store(value, std::memory_order_relaxed);
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE EndEdit(void* face, Steinberg_Vst_ParamID id) {
        Handler& handler = Of<Handler>(face);
        handler.in_order = handler.in_order && handler.begun == handler.ended + 1 && id == handler.last_id;
        ++handler.ended;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Restart(void* face, Steinberg_int32 flags) {
        ++Of<Handler>(face).restarts;
        Of<Handler>(face).last_restart = flags;
        Of<Handler>(face).midi_changes += (flags & Steinberg_Vst_RestartFlags_kMidiCCAssignmentChanged) != 0 ? 1 : 0;
        return Steinberg_kResultOk;
    }
    static const Steinberg_Vst_IComponentHandlerVtbl kTable;
    static const Steinberg_Vst_IComponentHandler2Vtbl kSecondTable;
};

const Steinberg_Vst_IComponentHandlerVtbl Handler::kTable = {
    &Handler::Query, &Hold<Handler>, &LetGo<Handler>, &Handler::BeginEdit, &Handler::PerformEdit, &Handler::EndEdit, &Handler::Restart,
};
const Steinberg_Vst_IComponentHandler2Vtbl Handler::kSecondTable = {
    &Handler::Query, &Hold<Handler>, &LetGo<Handler>, &Handler::SetDirty, &Handler::RequestOpenEditor, &Handler::GroupEdit, &Handler::GroupEdit,
};

/// A project's memory of the plug-in: bytes.
struct Stream : Counted {
    Face face;
    std::vector<unsigned char> bytes;
    std::int64_t at = 0;

    Stream() { face = Face{&kTable, this}; }
    Steinberg_IBStream* AsStream() { return reinterpret_cast<Steinberg_IBStream*>(&face); }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IBStream_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<Stream>(face).holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Read(void* face, void* buffer, Steinberg_int32 count, Steinberg_int32* done) {
        Stream& stream = Of<Stream>(face);
        const std::int64_t left = static_cast<std::int64_t>(stream.bytes.size()) - stream.at;
        const std::int64_t take = count < left ? count : (left > 0 ? left : 0);
        std::memcpy(buffer, stream.bytes.data() + stream.at, static_cast<std::size_t>(take));
        stream.at += take;
        if (done != nullptr) {
            *done = static_cast<Steinberg_int32>(take);
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Write(void* face, void* buffer, Steinberg_int32 count, Steinberg_int32* done) {
        Stream& stream = Of<Stream>(face);
        if (stream.bytes.size() < static_cast<std::size_t>(stream.at + count)) {
            stream.bytes.resize(static_cast<std::size_t>(stream.at + count));
        }
        std::memcpy(stream.bytes.data() + stream.at, buffer, static_cast<std::size_t>(count));
        stream.at += count;
        if (done != nullptr) {
            *done = count;
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Seek(void* face, Steinberg_int64 to, Steinberg_int32 mode, Steinberg_int64* result) {
        Stream& stream = Of<Stream>(face);
        const std::int64_t from = mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekSet ? 0
            : (mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekCur ? stream.at : static_cast<std::int64_t>(stream.bytes.size()));
        stream.at = from + to < 0 ? 0 : from + to;
        if (result != nullptr) {
            *result = stream.at;
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Tell(void* face, Steinberg_int64* at) {
        *at = Of<Stream>(face).at;
        return Steinberg_kResultOk;
    }
    static const Steinberg_IBStreamVtbl kTable;
};

const Steinberg_IBStreamVtbl Stream::kTable = {
    &Stream::Query, &Hold<Stream>, &LetGo<Stream>, &Stream::Read, &Stream::Write, &Stream::Seek, &Stream::Tell,
};

/// The changes of parameters that come with a block: a queue for each parameter there is, and room to spare. A check that asks
/// for more has not told the plug-in what it says it has: that is a failure, and said (R-52).
struct Changes : Counted {
    /// One parameter's values: its holds are counted on the Changes it belongs to.
    struct Queue {
        Face face;
        Changes* owner = nullptr;
        Steinberg_Vst_ParamID id = 0;
        int points = 1;                             // one point at the block's start, or a line's points (Ramp, Line)
        Steinberg_int32 offsets[128];               // as many as a dense lane brings in a block (0.7: more than 64);
        double values[128];                         // only the first `points` are ever read
    };
    static constexpr int kQueues = 32;              // the plug-in has 19 parameters
    Face face;
    Queue queues[kQueues];
    int count = 0;

    Changes() {
        face = Face{&kTable, this};
        for (Queue& queue : queues) {
            queue.face = Face{&kQueueTable, &queue};
            queue.owner = this;
        }
    }
    Steinberg_Vst_IParameterChanges* AsChanges() { return reinterpret_cast<Steinberg_Vst_IParameterChanges*>(&face); }
    void Add(Steinberg_Vst_ParamID id, double value) {
        Line(id, {{0, value}});
    }
    /// A parameter on a straight line through the block, as a host's automation gives it: a point at its first sample
    /// and one at its last.
    void Ramp(Steinberg_Vst_ParamID id, double first, Steinberg_int32 last_offset, double last) {
        if (last_offset > 0) {
            Line(id, {{0, first}, {last_offset, last}});
        } else {
            Line(id, {{0, first}});
        }
    }
    /// A lane's points in this block (offset, value), in order - a host sends one at each corner of the drawn line too.
    void Line(Steinberg_Vst_ParamID id, const std::vector<std::pair<Steinberg_int32, double>>& line) {
        if (count >= kQueues || line.size() > 128) {
            Report(false, "a check gives the plug-in more than its block holds: %d queues of %d, %zu points of 128", count + 1, kQueues, line.size());
        }
        if (count < kQueues && !line.empty()) {
            Queue& queue = queues[count++];
            queue.id = id;
            queue.points = static_cast<int>(std::min<std::size_t>(line.size(), 128));
            for (int point = 0; point < queue.points; ++point) {
                queue.offsets[point] = line[static_cast<std::size_t>(point)].first;
                queue.values[point] = line[static_cast<std::size_t>(point)].second;
            }
        }
    }
    void Set(int place) { Add(kPatchParameter, NormalizedOf(place)); }
    void Bypass(bool on) { Add(kBypassParameter, on ? 1.0 : 0.0); }
    void Level(int step) { Add(kLevelParameter, NormalizedOfLevel(step)); }
    void Control(int control, double position) { Add(kFirstControlParameter + static_cast<Steinberg_Vst_ParamID>(control), position); }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IParameterChanges_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<Changes>(face).holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE Count(void* face) { return Of<Changes>(face).count; }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE Data(void* face, Steinberg_int32 index) {
        Changes& changes = Of<Changes>(face);
        return index >= 0 && index < changes.count ? reinterpret_cast<Steinberg_Vst_IParamValueQueue*>(&changes.queues[index].face) : nullptr;
    }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE AddData(void*, const Steinberg_Vst_ParamID*, Steinberg_int32*) { return nullptr; }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE QueueQuery(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IParamValueQueue_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<Queue>(face).owner->holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE QueueHold(void* face) {
        return static_cast<Steinberg_uint32>(++Of<Queue>(face).owner->holds);
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE QueueLetGo(void* face) {
        return static_cast<Steinberg_uint32>(--Of<Queue>(face).owner->holds);
    }
    static Steinberg_Vst_ParamID SMTG_STDMETHODCALLTYPE QueueId(void* face) { return Of<Queue>(face).id; }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE QueuePoints(void* face) { return Of<Queue>(face).points; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE QueuePoint(void* face, Steinberg_int32 index, Steinberg_int32* offset, Steinberg_Vst_ParamValue* value) {
        const Queue& queue = Of<Queue>(face);
        if (index < 0 || index >= queue.points) {
            return Steinberg_kInvalidArgument;
        }
        *offset = queue.offsets[index];
        *value = queue.values[index];
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE QueueAdd(void*, Steinberg_int32, Steinberg_Vst_ParamValue, Steinberg_int32*) {
        return Steinberg_kNotImplemented;
    }
    static const Steinberg_Vst_IParameterChangesVtbl kTable;
    static const Steinberg_Vst_IParamValueQueueVtbl kQueueTable;
};

const Steinberg_Vst_IParameterChangesVtbl Changes::kTable = {
    &Changes::Query, &Hold<Changes>, &LetGo<Changes>, &Changes::Count, &Changes::Data, &Changes::AddData,
};
const Steinberg_Vst_IParamValueQueueVtbl Changes::kQueueTable = {
    &Changes::QueueQuery, &Changes::QueueHold, &Changes::QueueLetGo, &Changes::QueueId, &Changes::QueuePoints, &Changes::QueuePoint,
    &Changes::QueueAdd,
};

/// The events that come with a block (inputEvents): notes, data, MIDI's CC out - whatever a host sends to a plug-in with an
/// event bus.
struct EventList : Counted {
    Face face;
    std::vector<Steinberg_Vst_Event> events;

    EventList() { face = Face{&kTable, this}; }
    Steinberg_Vst_IEventList* AsList() { return reinterpret_cast<Steinberg_Vst_IEventList*>(&face); }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IEventList_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<EventList>(face).holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE Count(void* face) { return static_cast<Steinberg_int32>(Of<EventList>(face).events.size()); }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Get(void* face, Steinberg_int32 index, Steinberg_Vst_Event* event) {
        const EventList& list = Of<EventList>(face);
        if (event == nullptr || index < 0 || index >= static_cast<Steinberg_int32>(list.events.size())) {
            return Steinberg_kInvalidArgument;
        }
        *event = list.events[static_cast<std::size_t>(index)];
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Add(void* face, Steinberg_Vst_Event* event) {
        if (event == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        Of<EventList>(face).events.push_back(*event);
        return Steinberg_kResultOk;
    }
    static const Steinberg_Vst_IEventListVtbl kTable;
};

const Steinberg_Vst_IEventListVtbl EventList::kTable = {
    &EventList::Query, &Hold<EventList>, &LetGo<EventList>, &EventList::Count, &EventList::Get, &EventList::Add,
};

/// The changes a plug-in reports back with a block (outputParameterChanges): what each parameter's queue was given.
struct Reported : Counted {
    struct Queue {
        Face face;
        Reported* owner = nullptr;
        Steinberg_Vst_ParamID id = 0;
        int points = 0;
        Steinberg_int32 offsets[16];
        double values[16];
    };
    Face face;
    Queue queues[8];
    int count = 0;

    Reported() {
        face = Face{&kTable, this};
        for (Queue& queue : queues) {
            queue.face = Face{&kQueueTable, &queue};
            queue.owner = this;
        }
    }
    Steinberg_Vst_IParameterChanges* AsChanges() { return reinterpret_cast<Steinberg_Vst_IParameterChanges*>(&face); }
    /// The last value reported for a parameter; -1: none.
    double Last(Steinberg_Vst_ParamID id) const {
        for (int index = 0; index < count; ++index) {
            if (queues[index].id == id && queues[index].points > 0) {
                return queues[index].values[queues[index].points - 1];
            }
        }
        return -1.0;
    }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IParameterChanges_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<Reported>(face).holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE Count(void* face) { return Of<Reported>(face).count; }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE Data(void* face, Steinberg_int32 index) {
        Reported& reported = Of<Reported>(face);
        return index >= 0 && index < reported.count ? reinterpret_cast<Steinberg_Vst_IParamValueQueue*>(&reported.queues[index].face) : nullptr;
    }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE AddData(void* face, const Steinberg_Vst_ParamID* id, Steinberg_int32* index) {
        Reported& reported = Of<Reported>(face);
        if (id == nullptr) {
            return nullptr;
        }
        for (int at = 0; at < reported.count; ++at) {
            if (reported.queues[at].id == *id) {
                if (index != nullptr) *index = at;
                return reinterpret_cast<Steinberg_Vst_IParamValueQueue*>(&reported.queues[at].face);
            }
        }
        if (reported.count >= 8) {
            return nullptr;
        }
        Queue& queue = reported.queues[reported.count];
        queue.id = *id;
        queue.points = 0;
        if (index != nullptr) *index = reported.count;
        ++reported.count;
        return reinterpret_cast<Steinberg_Vst_IParamValueQueue*>(&queue.face);
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE QueueQuery(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IParamValueQueue_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<Queue>(face).owner->holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE QueueHold(void* face) { return static_cast<Steinberg_uint32>(++Of<Queue>(face).owner->holds); }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE QueueLetGo(void* face) { return static_cast<Steinberg_uint32>(--Of<Queue>(face).owner->holds); }
    static Steinberg_Vst_ParamID SMTG_STDMETHODCALLTYPE QueueId(void* face) { return Of<Queue>(face).id; }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE QueuePoints(void* face) { return Of<Queue>(face).points; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE QueuePoint(void* face, Steinberg_int32 index, Steinberg_int32* offset, Steinberg_Vst_ParamValue* value) {
        const Queue& queue = Of<Queue>(face);
        if (index < 0 || index >= queue.points || offset == nullptr || value == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        *offset = queue.offsets[index];
        *value = queue.values[index];
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE QueueAdd(void* face, Steinberg_int32 offset, Steinberg_Vst_ParamValue value, Steinberg_int32* index) {
        Queue& queue = Of<Queue>(face);
        if (queue.points >= 16) {
            return Steinberg_kResultFalse;
        }
        queue.offsets[queue.points] = offset;
        queue.values[queue.points] = value;
        if (index != nullptr) *index = queue.points;
        ++queue.points;
        return Steinberg_kResultOk;
    }
    static const Steinberg_Vst_IParameterChangesVtbl kTable;
    static const Steinberg_Vst_IParamValueQueueVtbl kQueueTable;
};

const Steinberg_Vst_IParameterChangesVtbl Reported::kTable = {
    &Reported::Query, &Hold<Reported>, &LetGo<Reported>, &Reported::Count, &Reported::Data, &Reported::AddData,
};
const Steinberg_Vst_IParamValueQueueVtbl Reported::kQueueTable = {
    &Reported::QueueQuery, &Reported::QueueHold, &Reported::QueueLetGo, &Reported::QueueId, &Reported::QueuePoints, &Reported::QueuePoint,
    &Reported::QueueAdd,
};

#if defined(_WIN32)
/// The frame a window sits in: asked for another size, it gives the room and says so - as hosts do.
struct Frame : Counted {
    Face face;
    HWND window = nullptr;
    int asked = 0, width = 0, height = 0;
    bool refuse = false;
    int room = 0;                                   // not 0: no higher than this - a size asked for is cut to it, and that is "yes"

    Frame() { face = Face{&kTable, this}; }
    Steinberg_IPlugFrame* AsFrame() { return reinterpret_cast<Steinberg_IPlugFrame*>(&face); }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IPlugFrame_iid);
        *object = known ? face : nullptr;
        if (known) {
            ++Of<Frame>(face).holds;
        }
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Resize(void* face, Steinberg_IPlugView* view, Steinberg_ViewRect* size) {
        Frame& frame = Of<Frame>(face);
        ++frame.asked;
        if (frame.refuse) {
            return Steinberg_kResultFalse;
        }
        frame.width = size->right - size->left;
        frame.height = size->bottom - size->top;
        Steinberg_ViewRect given = *size;
        if (frame.room != 0 && frame.height > frame.room) {
            Steinberg_ViewRect now = {};
            view->lpVtbl->getSize(view, &now);
            given.bottom = given.top + frame.room;
            frame.height = frame.room;
        }
        if (frame.window != nullptr) {
            SetWindowPos(frame.window, nullptr, 0, 0, frame.width, frame.height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return view->lpVtbl->onSize(view, &given);
    }
    static const Steinberg_IPlugFrameVtbl kTable;
};

const Steinberg_IPlugFrameVtbl Frame::kTable = {
    &Frame::Query, &Hold<Frame>, &LetGo<Frame>, &Frame::Resize,
};
#endif  // _WIN32: the checks that drive a Win32 window

// ---- the plug-in file ------------------------------------------------------------------------------------------------------

struct Module {
#if defined(_WIN32)
    HMODULE library = nullptr;
#else
    void* library = nullptr;
#endif
    Steinberg_IPluginFactory* factory = nullptr;
    int (*objects_alive)() = nullptr;
    bool (*exit_dll)() = nullptr;

#if defined(_WIN32)
    bool Load(const std::wstring& path) {
        library = LoadLibraryW(path.c_str());
        if (library == nullptr) {
            return false;
        }
        using Start = bool (*)();
        using GetFactory = Steinberg_IPluginFactory* (SMTG_STDMETHODCALLTYPE*)();
        const Start init_dll = reinterpret_cast<Start>(reinterpret_cast<void*>(GetProcAddress(library, "InitDll")));
        exit_dll = reinterpret_cast<Start>(reinterpret_cast<void*>(GetProcAddress(library, "ExitDll")));
        const GetFactory get_factory = reinterpret_cast<GetFactory>(reinterpret_cast<void*>(GetProcAddress(library, "GetPluginFactory")));
        objects_alive = reinterpret_cast<int (*)()>(reinterpret_cast<void*>(GetProcAddress(library, "MultiTapObjectsAlive")));
        if (get_factory == nullptr || (init_dll != nullptr && !init_dll())) {
            return false;
        }
        factory = get_factory();
        return factory != nullptr;
    }
    bool Unload() {
        if (factory != nullptr) {
            factory->lpVtbl->release(factory);
            factory = nullptr;
        }
        const bool left_well = exit_dll == nullptr || exit_dll();
        return FreeLibrary(library) != 0 && left_well;
    }
#else
    /// Linux: the host calls ModuleEntry with the file's handle before anything else, ModuleExit last; macOS:
    /// bundleEntry with the bundle and bundleExit. `path` is the file itself (on macOS Contents/MacOS/Atavachron).
    bool Load(const std::string& path) {
        library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            return false;
        }
        using Enter = bool (*)(void*);
        using Leave = bool (*)();
        using GetFactory = Steinberg_IPluginFactory* (*)();
#if defined(__APPLE__)
        const Enter enter = reinterpret_cast<Enter>(dlsym(library, "bundleEntry"));
        exit_dll = reinterpret_cast<Leave>(dlsym(library, "bundleExit"));
#else
        const Enter enter = reinterpret_cast<Enter>(dlsym(library, "ModuleEntry"));
        exit_dll = reinterpret_cast<Leave>(dlsym(library, "ModuleExit"));
#endif
        const GetFactory get_factory = reinterpret_cast<GetFactory>(dlsym(library, "GetPluginFactory"));
        objects_alive = reinterpret_cast<int (*)()>(dlsym(library, "MultiTapObjectsAlive"));
        if (get_factory == nullptr || enter == nullptr || exit_dll == nullptr || !enter(library)) {
            return false;
        }
        factory = get_factory();
        return factory != nullptr;
    }
    bool Unload() {
        if (factory != nullptr) {
            factory->lpVtbl->release(factory);
            factory = nullptr;
        }
        const bool left_well = exit_dll == nullptr || exit_dll();
        return dlclose(library) == 0 && left_well;
    }
#endif
};

// ---- one plug-in, as a host holds it ----------------------------------------------------------------------------------------

/// The controller's view state (UDMV, version 9) of a project saved in `mode` (0 Compact, 1 Expert Wide, 2 Matrix,
/// 3 Modern, 4 Vintage): every size at 100 %, tips and the signal flow on, motion at its defaults, the Dusk palette.
std::vector<unsigned char> ViewStateBytes(unsigned mode) {
    std::vector<unsigned char> bytes(60, 0);
    const auto put = [&](std::size_t at, std::uint32_t number) {
        for (int byte = 0; byte < 4; ++byte) bytes[at + byte] = static_cast<unsigned char>(number >> (8 * byte));
    };
    const auto put_float = [&](std::size_t at, float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, 4);
        put(at, bits);
    };
    std::memcpy(bytes.data(), "UDMV", 4);
    put(4, 9);
    for (std::size_t zoom : {8u, 16u, 32u, 36u, 52u}) put_float(zoom, 1.0f);
    put(12, mode == 0 ? 0u : 1u);
    put(20, 1);                                     // tooltips
    put(24, mode);
    put(28, mode == 0 ? 1u : 0u);                   // the view a double click on View goes back to
    put(40, 1);                                     // signal flow
    put(44, 100);                                   // motion speed and brightness
    put(48, 100);
    put(56, 1);                                     // Dusk
    return bytes;
}

struct Instance {
    Steinberg_Vst_IComponent* component = nullptr;
    Steinberg_Vst_IAudioProcessor* processor = nullptr;
    Steinberg_Vst_IEditController* controller = nullptr;

    /// `as_new`: as a host makes a new instance, with no view state. Otherwise the instance is given the view state of
    /// a project saved in Expert Wide, the layout the window checks were written against (a new instance opens in
    /// Modern since 0.6.1; CheckNewView checks that on its own).
    bool Make(Module& module, HostContext& host, Handler* handler, bool as_new = false) {
        void* object = nullptr;
        if (module.factory->lpVtbl->createInstance(module.factory, kClassId, Steinberg_Vst_IComponent_iid, &object) != Steinberg_kResultOk
            || object == nullptr) {
            return false;
        }
        component = static_cast<Steinberg_Vst_IComponent*>(object);
        if (component->lpVtbl->initialize(component, host.AsUnknown()) != Steinberg_kResultOk) {
            return false;
        }
        if (component->lpVtbl->queryInterface(component, Steinberg_Vst_IAudioProcessor_iid, &object) != Steinberg_kResultOk) {
            return false;
        }
        processor = static_cast<Steinberg_Vst_IAudioProcessor*>(object);
        if (component->lpVtbl->queryInterface(component, Steinberg_Vst_IEditController_iid, &object) != Steinberg_kResultOk) {
            return false;
        }
        controller = static_cast<Steinberg_Vst_IEditController*>(object);
        controller->lpVtbl->setComponentHandler(controller, handler != nullptr ? handler->AsHandler() : nullptr);
        if (!as_new) {
            Stream wide;
            wide.bytes = ViewStateBytes(1);
            if (controller->lpVtbl->setState(controller, wide.AsStream()) != Steinberg_kResultOk) {
                return false;
            }
        }
        return true;
    }

    /// The patch, the bypass and LEVEL, as a project recalls them: the state goes to the component and is shown to
    /// the controller. The bytes are put together here, from the description - not by the plug-in's own code: the
    /// twenty-four of the third version, LEVEL in tenths of a decibel.
    bool Recall(int place, bool bypassed = false, int level_step = kLevelZeroStep) {
        Stream stream;
        const std::int32_t tenths = static_cast<std::int32_t>(std::lround(DbOfLevel(level_step) * 10.0f));
        const std::vector<std::uint32_t> numbers = {3u, static_cast<std::uint32_t>(NumberOf(place)), 0u, bypassed ? 1u : 0u,
                                                    static_cast<std::uint32_t>(tenths)};
        stream.bytes = {'U', 'D', 'M', 'T'};
        for (const std::uint32_t number : numbers) {
            for (int byte = 0; byte < 4; ++byte) {
                stream.bytes.push_back(static_cast<unsigned char>(number >> (8 * byte)));
            }
        }
        const bool taken = component->lpVtbl->setState(component, stream.AsStream()) == Steinberg_kResultOk;
        stream.at = 0;
        const bool shown = controller->lpVtbl->setComponentState(controller, stream.AsStream()) == Steinberg_kResultOk;
        return taken && shown && stream.holds == 1;
    }

    /// A state put together elsewhere (StateBytes): to the component, and shown to the controller.
    bool RecallState(const std::vector<unsigned char>& bytes) {
        Stream stream;
        stream.bytes = bytes;
        const bool taken = component->lpVtbl->setState(component, stream.AsStream()) == Steinberg_kResultOk;
        stream.at = 0;
        const bool shown = controller->lpVtbl->setComponentState(controller, stream.AsStream()) == Steinberg_kResultOk;
        return taken && shown && stream.holds == 1;
    }

    bool Start(double sample_rate, int largest_block = 1024) {
        Steinberg_Vst_SpeakerArrangement in = Steinberg_Vst_SpeakerArr_kStereo, out = Steinberg_Vst_SpeakerArr_kStereo;
        Steinberg_Vst_ProcessSetup setup = {};
        setup.processMode = Steinberg_Vst_ProcessModes_kRealtime;
        setup.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        setup.maxSamplesPerBlock = largest_block;
        setup.sampleRate = sample_rate;
        return processor->lpVtbl->setBusArrangements(processor, &in, 1, &out, 1) == Steinberg_kResultOk
            && processor->lpVtbl->setupProcessing(processor, &setup) == Steinberg_kResultOk
            && component->lpVtbl->setActive(component, 1) == Steinberg_kResultOk
            && processor->lpVtbl->setProcessing(processor, 1) == Steinberg_kResultOk;
    }

    void Stop() {
        processor->lpVtbl->setProcessing(processor, 0);
        component->lpVtbl->setActive(component, 0);
    }

    /// Everything is let go of; returns how many holds the plug-in still had on itself after the last one (0).
    std::uint32_t Free() {
        controller->lpVtbl->setComponentHandler(controller, nullptr);
        component->lpVtbl->terminate(component);
        controller->lpVtbl->release(controller);
        processor->lpVtbl->release(processor);
        const std::uint32_t left = component->lpVtbl->release(component);
        component = nullptr;
        processor = nullptr;
        controller = nullptr;
        return left;
    }

    /// One block. A channel given as nullptr is not brought at all: the bus then has fewer channels.
    Steinberg_tresult Play(const float* in_left, const float* in_right, float* out_left, float* out_right, int frames,
                           Changes* changes = nullptr, std::uint64_t* silent_channels = nullptr,
                           Steinberg_Vst_ProcessContext* context = nullptr, bool offline = false, EventList* events = nullptr,
                           Reported* reported = nullptr) {
        float* in_channels[2] = {const_cast<float*>(in_left), const_cast<float*>(in_right)};
        float* out_channels[2] = {out_left, out_right};
        Steinberg_Vst_AudioBusBuffers in_bus = {}, out_bus = {};
        in_bus.numChannels = in_left == nullptr ? 0 : (in_right == nullptr ? 1 : 2);
        in_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = in_bus.numChannels > 0 ? in_channels : nullptr;
        out_bus.numChannels = out_left == nullptr ? 0 : (out_right == nullptr ? 1 : 2);
        out_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = out_bus.numChannels > 0 ? out_channels : nullptr;
        Steinberg_Vst_ProcessData data = {};
        data.processMode = offline ? Steinberg_Vst_ProcessModes_kOffline : Steinberg_Vst_ProcessModes_kRealtime;
        data.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        data.numSamples = frames;
        data.numInputs = 1;
        data.numOutputs = 1;
        data.inputs = &in_bus;
        data.outputs = &out_bus;
        data.inputParameterChanges = changes != nullptr ? changes->AsChanges() : nullptr;
        data.outputParameterChanges = reported != nullptr ? reported->AsChanges() : nullptr;
        data.inputEvents = events != nullptr ? events->AsList() : nullptr;
        data.processContext = context;
        const Steinberg_tresult result = processor->lpVtbl->process(processor, &data);
        if (silent_channels != nullptr) {
            *silent_channels = out_bus.silenceFlags;
        }
        return result;
    }

    std::vector<unsigned char> State() {
        Stream stream;
        component->lpVtbl->getState(component, stream.AsStream());
        return stream.bytes;
    }
};

// ---- sound ----------------------------------------------------------------------------------------------------------------

struct Stereo {
    std::vector<float> left, right;
    std::size_t size() const { return left.size(); }
    void Resize(std::size_t frames) {
        left.resize(frames, 0.0f);
        right.resize(frames, 0.0f);
    }
};

/// Something to play: notes that die away, two clicks and a burst of noise - and not the same left and right, so
/// that a mixed-up channel shows.
Stereo TestSound(double sample_rate, double seconds) {
    Stereo sound;
    sound.Resize(static_cast<std::size_t>(seconds * sample_rate));
    struct Note {
        double start, hertz, level, side;           // side: -1 left only .. +1 right only
    };
    const Note notes[] = {
        {0.10, 196.00, 0.30, 0.0}, {0.45, 293.66, 0.25, -0.6}, {0.80, 392.00, 0.25, 0.6},
        {1.40, 110.00, 0.35, 0.0}, {2.20, 659.26, 0.20, -1.0}, {2.60, 493.88, 0.20, 1.0},
    };
    for (std::size_t n = 0; n < sound.size(); ++n) {
        const double time = static_cast<double>(n) / sample_rate;
        for (const Note& note : notes) {
            if (time >= note.start) {
                const double since = time - note.start;
                const double value = note.level * std::sin(6.283185307179586 * note.hertz * since) * std::exp(-6.0 * since);
                sound.left[n] += static_cast<float>(value * (1.0 - (note.side > 0.0 ? note.side : 0.0)));
                sound.right[n] += static_cast<float>(value * (1.0 + (note.side < 0.0 ? note.side : 0.0)));
            }
        }
    }
    const auto at = [&](double time) { return static_cast<std::size_t>(time * sample_rate); };
    if (seconds > 3.6) {
        sound.left[at(3.0)] += 0.8f;
        sound.right[at(3.2)] -= 0.8f;
        std::uint32_t seed = 2026;
        for (std::size_t n = at(3.4); n < at(3.5); ++n) {
            seed = seed * 1664525u + 1013904223u;
            sound.left[n] += (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f) * 0.2f;
            seed = seed * 1664525u + 1013904223u;
            sound.right[n] += (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f) * 0.2f;
        }
    }
    return sound;
}

/// The processor's way with numbers too small for a float's normal form: as the plug-in sets it while it plays
/// (`flushed`), or as a program finds it.
struct Arithmetic {
    float_mode::Scope mode;
    explicit Arithmetic(bool flushed) : mode(flushed) {}
};

/// From `frame` on: another patch, the bypass on or off, LEVEL at another step.
struct Event {
    std::size_t frame;
    int place;                                      ///< the patch's place in the list; -1: the patch stays
    int bypass = -1;                                ///< 1 on, 0 off; -1: as it is
    int level = -1;                                 ///< LEVEL's step; -1: as it is (the reference does not move it)
    int control = -1;                               ///< a control (0..7) moved to `position` ...
    double position = 0.0;
    std::vector<ud::Request> asks = {};             ///< ... and what the reference's pedal is asked for it, in that order
    double expression = -1.0;                       ///< Expression moved there; -1: as it is
};

/// The reference: the pedal as the plug-in has it, played directly - from the patch at `place`, its effect on or
/// off - and its sound times the gain of LEVEL at `level_step`, a float times a float. Every change at its sample, in
/// the order the plug-in asks for them: patch, effect. A LEVEL that moves glides in the plug-in; that is not modelled
/// here: at a level other than 0 dB the reference holds while neither LEVEL nor the bypass moves.
Stereo Reference(double sample_rate, int place, const Stereo& in, const std::vector<Event>& events, bool flushed,
                 bool effect_on = true, int level_step = kLevelZeroStep, const ud::Patch* table = nullptr,
                 const std::vector<ud::Request>& at_power_up = {}) {
    auto pedal = std::make_unique<host::PedalOnBoard<ud::PlainCount>>();
    pedal->PowerUp(static_cast<float>(sample_rate), place, PluginBoard(), effect_on, table);
    if (!at_power_up.empty()) {                     // what the controls do, asked for and given a quarter of a second
        for (const ud::Request& request : at_power_up) {
            pedal->Ask(request);
        }
        pedal->Rest(0.25f);
    }
    Stereo out;
    out.Resize(in.size());
    Arithmetic arithmetic(flushed);
    std::size_t at = 0;
    for (const Event& event : events) {
        pedal->Play(in.left.data() + at, in.right.data() + at, out.left.data() + at, out.right.data() + at, event.frame - at);
        at = event.frame;
        if (event.place >= 0) {
            pedal->Select(event.place);
        }
        if (event.bypass >= 0) {
            pedal->SetEffect(event.bypass == 0);
        }
        for (const ud::Request& request : event.asks) {
            pedal->Ask(request);
        }
    }
    pedal->Play(in.left.data() + at, in.right.data() + at, out.left.data() + at, out.right.data() + at, in.size() - at);
    const float gain = GainOfLevel(level_step);
    if (gain != 1.0f) {
        for (std::size_t n = 0; n < out.size(); ++n) {
            out.left[n] *= gain;
            out.right[n] *= gain;
        }
    }
    return out;
}

/// The same through the plug-in, in blocks of the sizes given, one after the other and round again. A change
/// arrives with the block that starts at its sample (a block is cut short for that), and - as a host does - the
/// controller is told as well.
Stereo Through(Instance& plugin, const Stereo& in, const std::vector<int>& block_sizes, const std::vector<Event>& events,
               bool in_place = false, bool all_ok_wanted = true) {
    Stereo out;
    out.Resize(in.size());
    std::size_t at = 0, event_at = 0, turn = 0;
    bool all_ok = true;
    while (at < in.size()) {
        std::size_t count = static_cast<std::size_t>(block_sizes[turn++ % block_sizes.size()]);
        count = count < in.size() - at ? count : in.size() - at;
        Changes changes;
        if (event_at < events.size() && events[event_at].frame == at) {
            const Event& event = events[event_at];
            if (event.place >= 0) {
                changes.Set(event.place);
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kPatchParameter, NormalizedOf(event.place));
            }
            if (event.bypass >= 0) {
                changes.Bypass(event.bypass != 0);
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kBypassParameter, event.bypass != 0 ? 1.0 : 0.0);
            }
            if (event.level >= 0) {
                changes.Level(event.level);
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kLevelParameter, NormalizedOfLevel(event.level));
            }
            if (event.expression >= 0.0) {
                changes.Add(kExpressionParameter, event.expression);
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kExpressionParameter, event.expression);
            }
            if (event.control >= 0) {
                changes.Control(event.control, event.position);
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kFirstControlParameter + static_cast<Steinberg_Vst_ParamID>(event.control),
                                                              event.position);
            }
            ++event_at;
        }
        if (event_at < events.size() && events[event_at].frame < at + count) {
            count = events[event_at].frame - at;
        }
        const float* in_left = in.left.data() + at;
        const float* in_right = in.right.data() + at;
        if (in_place) {                             // the host gives one buffer for in and out
            std::memcpy(out.left.data() + at, in_left, count * sizeof(float));
            std::memcpy(out.right.data() + at, in_right, count * sizeof(float));
            in_left = out.left.data() + at;
            in_right = out.right.data() + at;
        }
        all_ok = plugin.Play(in_left, in_right, out.left.data() + at, out.right.data() + at, static_cast<int>(count), &changes) == Steinberg_kResultOk
            && all_ok && changes.holds == 1;
        at += count;
    }
    if (all_ok_wanted && !all_ok) {
        Report(false, "process() did not return kResultOk for every block, or kept a hold on the block's parameter changes");
    }
    return out;
}

struct Difference {
    std::size_t samples = 0;                        // that are not the same bits
    double largest = 0.0;
};

Difference Compare(const Stereo& one, const Stereo& other) {
    Difference difference;
    const auto side = [&](const std::vector<float>& a, const std::vector<float>& b) {
        for (std::size_t n = 0; n < a.size() && n < b.size(); ++n) {
            if (std::memcmp(&a[n], &b[n], sizeof(float)) != 0) {
                ++difference.samples;
                const double by = std::fabs(static_cast<double>(a[n]) - static_cast<double>(b[n]));
                difference.largest = by > difference.largest ? by : difference.largest;
            }
        }
    };
    side(one.left, other.left);
    side(one.right, other.right);
    if (one.size() != other.size()) {
        difference.samples += 1;
    }
    return difference;
}

bool AllNumbers(const Stereo& sound) {
    for (std::size_t n = 0; n < sound.size(); ++n) {
        if (!std::isfinite(sound.left[n]) || !std::isfinite(sound.right[n])) {
            return false;
        }
    }
    return true;
}

double Peak(const Stereo& sound) {
    double peak = 0.0;
    for (std::size_t n = 0; n < sound.size(); ++n) {
        peak = std::fabs(sound.left[n]) > peak ? std::fabs(sound.left[n]) : peak;
        peak = std::fabs(sound.right[n]) > peak ? std::fabs(sound.right[n]) : peak;
    }
    return peak;
}

/// Plucked notes, 4 a second, each a sine that dies away - nothing in it that steps: what a click of Morph would stand
/// out of (the prototype's signal; TestSound has clicks of its own).
Stereo PluckedSound(double rate, double seconds) {
    Stereo sound;
    sound.Resize(static_cast<std::size_t>(rate * seconds));
    const std::size_t every = static_cast<std::size_t>(rate / 4.0);
    for (std::size_t note = 0; note * every < sound.size(); ++note) {
        const double hz = 196.0 * std::pow(2.0, static_cast<double>(note % 8) / 12.0);
        for (std::size_t n = 0; n < static_cast<std::size_t>(0.1875 * rate) && note * every + n < sound.size(); ++n) {
            const double value = 0.3 * std::sin(2.0 * 3.14159265358979 * hz * static_cast<double>(n) / rate)
                * std::exp(-static_cast<double>(n) / (0.05 * rate));
            sound.left[note * every + n] = static_cast<float>(value);
            sound.right[note * every + n] = static_cast<float>(0.8 * value);
        }
    }
    return sound;
}

/// The largest step from one sample to the next, either side: where a click would show.
double LargestStep(const Stereo& sound) {
    double largest = 0.0;
    for (std::size_t n = 1; n < sound.size(); ++n) {
        largest = std::fmax(largest, std::fabs(static_cast<double>(sound.left[n]) - sound.left[n - 1]));
        largest = std::fmax(largest, std::fabs(static_cast<double>(sound.right[n]) - sound.right[n - 1]));
    }
    return largest;
}

/// Morph's lane (0.7, the host's parameter 12) in a check: none, a line from 0 to 1 that starts at `from` seconds and
/// takes `ramp` seconds, or standing at `still` all the way.
struct MorphLane {
    enum class Kind { None, Line, Still };
    Kind kind = Kind::None;
    double from = 0.5, ramp = 2.0, still = 0.0;
    Steinberg_Vst_ParamID id = kExpressionParameter + 1;     // Morph's; Expression's for Expression -> Morph
    double At(std::size_t frame, double rate) const {
        if (kind == Kind::Still) return still;
        const double t = (static_cast<double>(frame) - from * rate) / (ramp * rate);
        return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
    }
};

/// `music` through a plug-in that is given `state`, in blocks of `block`, Morph's lane as a host sends it: a point at
/// the block's first and last sample, and at the line's corners in between.
Stereo RenderMorph(Module& module, HostContext& host, const std::vector<unsigned char>& state, const Stereo& music, double rate,
                   int block, bool offline, const MorphLane& lane) {
    Instance plugin;
    Stereo out;
    if (plugin.Make(module, host, nullptr) && plugin.RecallState(state) && plugin.Start(rate, block)) {
        out.Resize(music.size());
        const std::size_t corners[2] = {static_cast<std::size_t>(lane.from * rate), static_cast<std::size_t>((lane.from + lane.ramp) * rate)};
        for (std::size_t at = 0; at < music.size(); at += static_cast<std::size_t>(block)) {
            const int count = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(block), music.size() - at));
            Changes changes;
            if (lane.kind != MorphLane::Kind::None) {
                std::vector<std::pair<Steinberg_int32, double>> points = {{0, lane.At(at, rate)}};
                if (lane.kind == MorphLane::Kind::Line) {
                    for (const std::size_t corner : corners) {
                        if (corner > at && corner < at + static_cast<std::size_t>(count) - 1) {
                            points.push_back({static_cast<Steinberg_int32>(corner - at), lane.At(corner, rate)});
                        }
                    }
                }
                if (count > 1) {
                    points.push_back({count - 1, lane.At(at + static_cast<std::size_t>(count) - 1, rate)});
                }
                changes.Line(lane.id, points);
            }
            plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count,
                        &changes, nullptr, nullptr, offline);
        }
        plugin.Stop();
    }
    if (plugin.component != nullptr) plugin.Free();
    return out;
}

/// Morph drawn from A to B (M04, M06): the same bits in blocks of 1, 64, 127, 512 and 2048 and offline; numbers all
/// the way; the sound moves; and no step from one sample to the next more than 1.5 times the largest of A and of B
/// standing still.
struct MorphSweep {
    int same = 0;                                   // of 5: blocks of 1, 64, 127, 2048 and offline against 512
    std::string apart;                              // those that were not
    bool finite = false;
    std::size_t moved = 0;                          // samples apart from A standing still
    double click = 0.0;                             // the sweep's largest step / that of A or B standing still
};
MorphSweep SweepMorph(Module& module, HostContext& host, const std::vector<unsigned char>& state, double from, double ramp,
                      double seconds) {
    const double rate = 48000.0;
    const Stereo music = TestSound(rate, seconds);
    MorphLane line;
    line.kind = MorphLane::Kind::Line;
    line.from = from;
    line.ramp = ramp;
    MorphSweep sweep;
    const Stereo by_512 = RenderMorph(module, host, state, music, rate, 512, false, line);
    for (const int block : {1, 64, 127, 2048, 512}) {
        const bool offline = block == 512;
        const auto apart = Compare(by_512, RenderMorph(module, host, state, music, rate, block, offline, line));
        if (by_512.size() > 0 && apart.samples == 0) {
            ++sweep.same;
        } else {
            sweep.apart += (sweep.apart.empty() ? "" : ", ") + (offline ? std::string("offline") : std::to_string(block))
                + ": " + std::to_string(apart.samples);
        }
    }
    sweep.finite = by_512.size() > 0 && AllNumbers(by_512);
    sweep.moved = Compare(by_512, RenderMorph(module, host, state, music, rate, 512, false, MorphLane{})).samples;
    // Clicks: with plucked notes, the sweep against A and B standing still (B from the first block on).
    const Stereo plucked = PluckedSound(rate, seconds);
    MorphLane at_b;
    at_b.kind = MorphLane::Kind::Still;
    at_b.still = 1.0;
    const Stereo a = RenderMorph(module, host, state, plucked, rate, 512, false, MorphLane{});
    const Stereo b = RenderMorph(module, host, state, plucked, rate, 512, false, at_b);
    const Stereo swept = RenderMorph(module, host, state, plucked, rate, 512, false, line);
    const double still_step = std::fmax(LargestStep(a), LargestStep(b));
    sweep.click = still_step > 0.0 && swept.size() > 0 ? LargestStep(swept) / still_step : 99.0;
    sweep.finite = sweep.finite && AllNumbers(swept);
    return sweep;
}

std::vector<unsigned char> FileBytes(const std::string& path) {
    std::vector<unsigned char> bytes;
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return bytes;
    }
    unsigned char chunk[65536];
    std::size_t got = 0;
    while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
        bytes.insert(bytes.end(), chunk, chunk + got);
    }
    std::fclose(file);
    return bytes;
}

/// Runs a program and waits for it; what it prints is thrown away. Returns its exit code, -1 when it did not start.
int RunProgram(const std::string& command_line) {
#if defined(_WIN32)
    SECURITY_ATTRIBUTES inherit = {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE nowhere = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOA start = {};
    start.cb = sizeof(start);
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdOutput = nowhere;
    start.hStdError = nowhere;
    PROCESS_INFORMATION process = {};
    std::vector<char> line(command_line.begin(), command_line.end());
    line.push_back('\0');
    const BOOL started = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &process);
    DWORD code = static_cast<DWORD>(-1);
    if (started) {
        WaitForSingleObject(process.hProcess, INFINITE);
        GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hProcess);
        CloseHandle(process.hThread);
    }
    CloseHandle(nowhere);
    return static_cast<int>(code);
#else
    const std::string quiet = command_line + " > /dev/null 2>&1";
    char shell[] = "/bin/sh", option[] = "-c";
    std::vector<char> line(quiet.begin(), quiet.end());
    line.push_back('\0');
    char* arguments[] = {shell, option, line.data(), nullptr};
    pid_t child = 0;
    if (posix_spawn(&child, "/bin/sh", nullptr, nullptr, arguments, environ) != 0) {
        return -1;
    }
    int status = 0;
    if (waitpid(child, &status, 0) < 0 || !WIFEXITED(status)) {
        return -1;
    }
    return WEXITSTATUS(status);
#endif
}

// ---- checks: the factory, the interfaces, the parameter ------------------------------------------------------------------

void CheckFactory(Module& module) {
    Steinberg_IPluginFactory* factory = module.factory;
    void* object = nullptr;
    const bool has_third = factory->lpVtbl->queryInterface(factory, Steinberg_IPluginFactory3_iid, &object) == Steinberg_kResultOk && object != nullptr;
    Steinberg_IPluginFactory3* third = static_cast<Steinberg_IPluginFactory3*>(object);
    void* nothing = &object;
    const bool refuses = factory->lpVtbl->queryInterface(factory, Steinberg_Vst_IComponent_iid, &nothing) == Steinberg_kNoInterface && nothing == nullptr;
    Steinberg_PFactoryInfo about = {};
    Steinberg_PClassInfo plain = {};
    Steinberg_PClassInfo2 second = {};
    Steinberg_PClassInfoW wide = {};
    const bool told = factory->lpVtbl->getFactoryInfo(factory, &about) == Steinberg_kResultOk
        && factory->lpVtbl->countClasses(factory) == 1
        && factory->lpVtbl->getClassInfo(factory, 0, &plain) == Steinberg_kResultOk
        && has_third && third->lpVtbl->getClassInfo2(third, 0, &second) == Steinberg_kResultOk
        && third->lpVtbl->getClassInfoUnicode(third, 0, &wide) == Steinberg_kResultOk;
    const bool one_only = factory->lpVtbl->getClassInfo(factory, 1, &plain) != Steinberg_kResultOk;
    factory->lpVtbl->getClassInfo(factory, 0, &plain);
    const bool right = told && SameId(plain.cid, kClassId) && SameId(second.cid, kClassId) && SameId(wide.cid, kClassId)
        && std::strcmp(plain.category, "Audio Module Class") == 0 && std::strcmp(second.category, "Audio Module Class") == 0
        && std::strcmp(plain.name, "Atavachron") == 0 && std::strcmp(second.name, "Atavachron") == 0
        && Narrow(wide.name) == "Atavachron" && std::strcmp(second.subCategories, "Fx|Delay") == 0
        && std::strcmp(second.sdkVersion, "VST 3.8.1") == 0 && Narrow(wide.sdkVersion) == "VST 3.8.1"
        && plain.cardinality == Steinberg_PClassInfo_ClassCardinality_kManyInstances
        && (about.flags & Steinberg_PFactoryInfo_FactoryFlags_kUnicode) != 0
        && std::strcmp(about.vendor, "Arcane Harmonics") == 0 && std::strcmp(second.vendor, about.vendor) == 0
        && Narrow(wide.vendor) == about.vendor && Narrow(wide.version) == second.version;
    char wrong_class[16] = {1, 2, 3};
    void* made = &object;
    const bool no_other = factory->lpVtbl->createInstance(factory, wrong_class, Steinberg_Vst_IComponent_iid, &made) != Steinberg_kResultOk && made == nullptr;
    Report(has_third && refuses && right && one_only && no_other,
           "the factory: one class, \"%s\" by \"%s\", %s, version %s, %s; it makes nothing else", second.name, about.vendor,
           second.subCategories, second.version, second.sdkVersion);
    if (third != nullptr) {
        third->lpVtbl->release(third);
    }
}

void CheckInterfaces(Module& module, HostContext& host) {
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler)) {
        Report(false, "the plug-in is made, initialized and is component, processor and controller");
        return;
    }
    Steinberg_Vst_IComponent* component = plugin.component;
    Steinberg_Vst_IAudioProcessor* processor = plugin.processor;
    Steinberg_Vst_IEditController* controller = plugin.controller;

    // One object behind all of them: asked for "the object itself", every interface gives the same pointer.
    void* from_component = nullptr;
    void* from_processor = nullptr;
    void* from_controller = nullptr;
    void* requirements = nullptr;
    void* unknown_kind = &from_component;
    component->lpVtbl->queryInterface(component, Steinberg_FUnknown_iid, &from_component);
    processor->lpVtbl->queryInterface(processor, Steinberg_FUnknown_iid, &from_processor);
    controller->lpVtbl->queryInterface(controller, Steinberg_FUnknown_iid, &from_controller);
    const bool one_object = from_component != nullptr && from_component == from_processor && from_component == from_controller;
    for (int n = 0; n < 3; ++n) {
        component->lpVtbl->release(component);
    }
    const bool has_requirements = component->lpVtbl->queryInterface(component, Steinberg_Vst_IProcessContextRequirements_iid, &requirements) == Steinberg_kResultOk;
    // What it asks of the block's context (0.6.0): the tempo, where in the song, whether the transport runs - for notes;
    // and since 0.7 the time signature - for Morph's sweeps in bars.
    const bool needs_nothing = has_requirements
        && static_cast<Steinberg_Vst_IProcessContextRequirements*>(requirements)->lpVtbl->getProcessContextRequirements(requirements)
               == (Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTempo | Steinberg_Vst_IProcessContextRequirements_Flags_kNeedProjectTimeMusic
                   | Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTransportState
                   | Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTimeSignature);
    if (has_requirements) {
        component->lpVtbl->release(component);
    }
    const bool refuses = component->lpVtbl->queryInterface(component, Steinberg_Vst_IConnectionPoint_iid, &unknown_kind) == Steinberg_kNoInterface
        && unknown_kind == nullptr;
    // A host that does not know they are one initializes the controller as well: that must do no harm.
    const bool second_door = controller->lpVtbl->initialize(controller, host.AsUnknown()) != Steinberg_kResultOk;
    Steinberg_TUID controller_class = {};
    const bool no_second_class = component->lpVtbl->getControllerClassId(component, controller_class) != Steinberg_kResultOk;
    Report(one_object && needs_nothing && refuses && second_door && no_second_class,
           "one object is component, processor and controller; of the block's context it asks the tempo, the song's position, the "
           "transport and (0.7) the time signature; it knows no other interface");

    Steinberg_Vst_BusInfo in_bus = {}, out_bus = {};
    const bool buses = component->lpVtbl->getBusCount(component, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kInput) == 1
        && component->lpVtbl->getBusCount(component, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput) == 1
        && component->lpVtbl->getBusCount(component, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput) == 1   // 0.8: MIDI In
        && component->lpVtbl->getBusCount(component, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kOutput) == 0
        && component->lpVtbl->getBusInfo(component, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kInput, 0, &in_bus) == Steinberg_kResultOk
        && component->lpVtbl->getBusInfo(component, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput, 0, &out_bus) == Steinberg_kResultOk
        && component->lpVtbl->getBusInfo(component, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput, 1, &out_bus) != Steinberg_kResultOk
        && in_bus.channelCount == 2 && out_bus.channelCount == 2 && in_bus.busType == Steinberg_Vst_BusTypes_kMain
        && (in_bus.flags & Steinberg_Vst_BusInfo_BusFlags_kDefaultActive) != 0 && (out_bus.flags & Steinberg_Vst_BusInfo_BusFlags_kDefaultActive) != 0
        && in_bus.direction == Steinberg_Vst_BusDirections_kInput && out_bus.direction == Steinberg_Vst_BusDirections_kOutput
        && component->lpVtbl->activateBus(component, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kInput, 0, 1) == Steinberg_kResultOk;
    Steinberg_Vst_SpeakerArrangement stereo = Steinberg_Vst_SpeakerArr_kStereo, mono = Steinberg_Vst_SpeakerArr_kMono, given = 0;
    const bool arrangements = processor->lpVtbl->setBusArrangements(processor, &stereo, 1, &stereo, 1) == Steinberg_kResultTrue
        && processor->lpVtbl->setBusArrangements(processor, &mono, 1, &stereo, 1) != Steinberg_kResultTrue
        && processor->lpVtbl->setBusArrangements(processor, &mono, 1, &mono, 1) != Steinberg_kResultTrue
        && processor->lpVtbl->setBusArrangements(processor, &stereo, 0, &stereo, 1) != Steinberg_kResultTrue
        && processor->lpVtbl->getBusArrangement(processor, Steinberg_Vst_BusDirections_kInput, 0, &given) == Steinberg_kResultOk
        && given == Steinberg_Vst_SpeakerArr_kStereo;
    Steinberg_Vst_ProcessSetup doubles = {Steinberg_Vst_ProcessModes_kRealtime, Steinberg_Vst_SymbolicSampleSizes_kSample64, 512, 48000.0};
    const bool sizes = processor->lpVtbl->canProcessSampleSize(processor, Steinberg_Vst_SymbolicSampleSizes_kSample32) == Steinberg_kResultTrue
        && processor->lpVtbl->canProcessSampleSize(processor, Steinberg_Vst_SymbolicSampleSizes_kSample64) != Steinberg_kResultTrue
        && processor->lpVtbl->setupProcessing(processor, &doubles) != Steinberg_kResultOk;
    const bool timing = processor->lpVtbl->getLatencySamples(processor) == 0
        && processor->lpVtbl->getTailSamples(processor) == Steinberg_Vst_kInfiniteTail;
    Report(buses && arrangements && sizes && timing,
           "buses: \"%s\" and \"%s\", stereo and nothing else, and a MIDI input (0.8); 32-bit floats only; no latency, a tail without end",
           Narrow(in_bus.name).c_str(), Narrow(out_bus.name).c_str());

    // Twelve parameters; a new plug-in stands at the first patch, the bypass off and LEVEL at 0 dB.
    Steinberg_Vst_ParameterInfo about = {};
    bool eleven_parameters = controller->lpVtbl->getParameterCount(controller) == kParameters + kMidiParameters
        && controller->lpVtbl->getParameterInfo(controller, kParameters + kMidiParameters, &about) != Steinberg_kResultOk
        && controller->lpVtbl->getParameterInfo(controller, -1, &about) != Steinberg_kResultOk;
    for (int index = 0; index < kParameters + kMidiParameters; ++index) {
        eleven_parameters = eleven_parameters && controller->lpVtbl->getParameterInfo(controller, index, &about) == Steinberg_kResultOk;
    }
    const bool fresh = controller->lpVtbl->getParamNormalized(controller, kPatchParameter) == 0.0
        && controller->lpVtbl->getParamNormalized(controller, kBypassParameter) == 0.0
        && controller->lpVtbl->getParamNormalized(controller, kLevelParameter) == NormalizedOfLevel(kLevelZeroStep);

    // The first: a step for every place of the list, every one with its text, and the text leads back to the step.
    controller->lpVtbl->getParameterInfo(controller, 0, &about);
    const bool described = about.id == kPatchParameter && Narrow(about.title) == "Patch" && about.stepCount == kPlaces - 1
        && about.defaultNormalizedValue == 0.0
        && about.flags == (Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate | Steinberg_Vst_ParameterInfo_ParameterFlags_kIsList);
    int steps_right = 0, texts_right = 0, texts_back = 0;
    for (int place = 0; place < kPlaces; ++place) {
        const double value = NormalizedOf(place);
        const double in_the_middle = (place + 0.5) / kPlaces;
        steps_right += controller->lpVtbl->normalizedParamToPlain(controller, kPatchParameter, value) == place
            && controller->lpVtbl->normalizedParamToPlain(controller, kPatchParameter, in_the_middle) == place
            && controller->lpVtbl->plainParamToNormalized(controller, kPatchParameter, place) == value ? 1 : 0;
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, kPatchParameter, value, text);
        texts_right += Narrow(text) == LabelOf(place) ? 1 : 0;
        double back = -1.0;
        std::vector<char16_t> label = Wide(LabelOf(place));
        texts_back += controller->lpVtbl->getParamValueByString(controller, kPatchParameter, label.data(), &back) == Steinberg_kResultOk && back == value ? 1 : 0;
    }
    double short_form = -1.0, no_such = -1.0;
    // Typed: "45" is the 45th patch of the list; the original's numbers are read too - "533", and "011d", a name of the
    // plug-in 0.2.0 (the patch's "second kind"), is the patch 011 now.
    std::vector<char16_t> typed = Wide(" 533"), typed_kind = Wide("011D"), nonsense = Wide("777"), counted = Wide("45"), beyond = Wide("91");
    const bool typed_right = controller->lpVtbl->getParamValueByString(controller, kPatchParameter, typed.data(), &short_form) == Steinberg_kResultOk
        && short_form == NormalizedOf(PlaceOfName("533"))
        && controller->lpVtbl->getParamValueByString(controller, kPatchParameter, counted.data(), &short_form) == Steinberg_kResultOk
        && short_form == NormalizedOf(44)
        && controller->lpVtbl->getParamValueByString(controller, kPatchParameter, beyond.data(), &no_such) != Steinberg_kResultOk
        && controller->lpVtbl->getParamValueByString(controller, kPatchParameter, typed_kind.data(), &short_form) == Steinberg_kResultOk
        && short_form == NormalizedOf(PlaceOfName("011"))
        && controller->lpVtbl->getParamValueByString(controller, kPatchParameter, nonsense.data(), &no_such) != Steinberg_kResultOk;
    int legacy_count = 0;
    bool legacy_ok = true;
    for (int place = 0; place < kFactoryPlaces; ++place) {
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, kPatchParameter, NormalizedOf(place), text);
        const auto title = Narrow(text);
        if (title.find(" Legacy ") != std::string::npos) ++legacy_count;
        legacy_ok = legacy_ok && title == LabelOf(place) && title.find("Holdsworth") == std::string::npos;
        std::string before = std::to_string(place + 1) + " " + ud::kFactoryPatchNames[ud::kPedalPatches.factory[place]].name;
        auto original = Wide(before);
        double restored = -1;
        legacy_ok = legacy_ok && controller->lpVtbl->getParamValueByString(controller, kPatchParameter, original.data(), &restored)
            == Steinberg_kResultOk && restored == NormalizedOf(place);
    }
    Report(legacy_count == 27 && legacy_ok, "Names: %d Legacy names, 90 original program labels still resolve", legacy_count);
    // The four whose number has changed (decision 29): Blank by 128, by the text it had and by its name; Loop Sampling by its old text and its
    // name; the numbers 82 and 88 .. 90 alone, or with their new presets' names, are none of Patch's.
    const auto place_typed = [&](const std::string& words) {
        auto wide = Wide(words);
        double value = -1.0;
        return controller->lpVtbl->getParamValueByString(controller, kPatchParameter, wide.data(), &value) == Steinberg_kResultOk
            ? static_cast<int>(std::lround(value * (kPlaces - 1))) : -1;
    };
    std::string moved_texts;
    const auto note_text = [&](bool good) { moved_texts += good ? "1" : "0"; };
    note_text(LabelOf(kBlankPlace) == "128 Blank" && LabelOf(PlaceOfName("932")) == "Loop Sampling 2");
    note_text(place_typed("128 Blank") == kBlankPlace && place_typed("128") == kBlankPlace && place_typed("82 Blank") == kBlankPlace && place_typed(" blank") == kBlankPlace);
    note_text(place_typed("89 Loop Sampling 2") == PlaceOfName("932") && place_typed("loop sampling 2") == PlaceOfName("932") && place_typed("932") == PlaceOfName("932"));
    note_text(place_typed("82") < 0 && place_typed("88") < 0 && place_typed("90") < 0 && place_typed(ListLabelOf(88)) < 0 && place_typed("127") < 0);
    note_text(place_typed("88 Loop Sampling 2") < 0 && place_typed("Loop Sampling") < 0 && place_typed("Loop Sampling 22") < 0 && place_typed("83") == 82);
    Report(moved_texts == "11111", "Names: Blank is 128, Loop Sampling 1 - 3 have no number; the texts earlier versions gave them are read still, 82 and 88 .. 90 alone are none of Patch's (%s)",
           moved_texts.c_str());
    const bool moves = controller->lpVtbl->setParamNormalized(controller, kPatchParameter, 0.5) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kPatchParameter) == NormalizedOf(kPlaces / 2)
        && controller->lpVtbl->setParamNormalized(controller, kPatchParameter, 1.0) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kPatchParameter) == 1.0
        && controller->lpVtbl->setParamNormalized(controller, kNewPatchParameter + 1, 0.5) != Steinberg_kResultOk;   // 19: none (13 is Program, M11)
    Report(eleven_parameters && fresh && described && steps_right == kPlaces && texts_right == kPlaces && texts_back == kPlaces && typed_right && moves,
           "twelve parameters, a new plug-in at the first patch, the bypass off, LEVEL at 0 dB. The first, \"%s\": %d steps, a list, can be automated; %d of %d steps keep their place, %d have their text, %d texts lead back",
           Narrow(about.title).c_str(), about.stepCount + 1, steps_right, kPlaces, texts_right, texts_back);

    // The second: the host's bypass, as VST3 has it - one of its kind, a switch, "Off" and "On".
    Steinberg_Vst_ParameterInfo bypass = {};
    controller->lpVtbl->getParameterInfo(controller, 1, &bypass);
    const bool bypass_described = bypass.id == kBypassParameter && Narrow(bypass.title) == "Bypass" && bypass.stepCount == 1
        && bypass.defaultNormalizedValue == 0.0 && bypass.unitId == Steinberg_Vst_kRootUnitId
        && bypass.flags == (Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate | Steinberg_Vst_ParameterInfo_ParameterFlags_kIsBypass);
    const auto text_of = [&](double value) {
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, kBypassParameter, value, text);
        return Narrow(text);
    };
    const auto value_of = [&](const char* text, double& value) {
        std::vector<char16_t> wide = Wide(text);
        return controller->lpVtbl->getParamValueByString(controller, kBypassParameter, wide.data(), &value) == Steinberg_kResultOk;
    };
    double on = -1.0, off = -1.0, one = -1.0, nought = -1.0, nothing = -1.0;
    const bool bypass_texts = text_of(0.0) == "Off" && text_of(0.49) == "Off" && text_of(0.5) == "On" && text_of(1.0) == "On"
        && value_of("On", on) && on == 1.0 && value_of(" OFF ", off) && off == 0.0 && value_of("1", one) && one == 1.0
        && value_of("0", nought) && nought == 0.0 && !value_of("maybe", nothing) && !value_of("on air", nothing) && !value_of("", nothing);
    const bool bypass_steps = controller->lpVtbl->normalizedParamToPlain(controller, kBypassParameter, 0.49) == 0.0
        && controller->lpVtbl->normalizedParamToPlain(controller, kBypassParameter, 0.5) == 1.0
        && controller->lpVtbl->plainParamToNormalized(controller, kBypassParameter, 1.0) == 1.0
        && controller->lpVtbl->plainParamToNormalized(controller, kBypassParameter, 0.0) == 0.0;
    const bool bypass_moves = controller->lpVtbl->setParamNormalized(controller, kBypassParameter, 1.0) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kBypassParameter) == 1.0
        && controller->lpVtbl->setParamNormalized(controller, kBypassParameter, 0.2) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kBypassParameter) == 0.0;
    Report(bypass_described && bypass_texts && bypass_steps && bypass_moves,
           "the second parameter, \"%s\": the host's bypass (kIsBypass), a switch that can be automated; \"Off\" and \"On\", and back from the text",
           Narrow(bypass.title).c_str());

    // The third: LEVEL - 53 steps of 0.5 dB from -20 to +6, 0 dB for a new plug-in; in decibels, with texts such as
    // "-3.5 dB", and back from what one types: a number of decibels goes to the nearest step within the range.
    Steinberg_Vst_ParameterInfo level = {};
    controller->lpVtbl->getParameterInfo(controller, 2, &level);
    const bool level_described = level.id == kLevelParameter && Narrow(level.title) == "Level" && Narrow(level.shortTitle) == "Level"
        && Narrow(level.units) == "dB" && level.stepCount == kLevelSteps - 1 && level.unitId == Steinberg_Vst_kRootUnitId
        && level.defaultNormalizedValue == NormalizedOfLevel(kLevelZeroStep)
        && level.flags == Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate;
    int level_steps_right = 0, level_texts_right = 0, level_texts_back = 0;
    for (int step = 0; step < kLevelSteps; ++step) {
        const double value = NormalizedOfLevel(step);
        const double in_the_middle = (step + 0.5) / kLevelSteps;
        level_steps_right += controller->lpVtbl->normalizedParamToPlain(controller, kLevelParameter, value) == DbOfLevel(step)
            && controller->lpVtbl->normalizedParamToPlain(controller, kLevelParameter, in_the_middle) == DbOfLevel(step)
            && controller->lpVtbl->plainParamToNormalized(controller, kLevelParameter, DbOfLevel(step)) == value ? 1 : 0;
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, kLevelParameter, value, text);
        level_texts_right += Narrow(text) == LevelText(step) ? 1 : 0;
        double back = -1.0;
        level_texts_back += controller->lpVtbl->getParamValueByString(controller, kLevelParameter, text, &back) == Steinberg_kResultOk && back == value ? 1 : 0;
    }
    const auto level_text_of = [&](double value) {
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, kLevelParameter, value, text);
        return Narrow(text);
    };
    const auto level_step_of = [&](const char* text) {          // -1: not taken
        std::vector<char16_t> wide = Wide(text);
        double value = -1.0;
        if (controller->lpVtbl->getParamValueByString(controller, kLevelParameter, wide.data(), &value) != Steinberg_kResultOk) {
            return -1;
        }
        return static_cast<int>(value * (kLevelSteps - 1) + 0.5);
    };
    const bool level_texts = level_text_of(0.0) == "-20.0 dB" && level_text_of(NormalizedOfLevel(kLevelZeroStep)) == "0.0 dB"
        && level_text_of(1.0) == "+6.0 dB" && level_text_of(NormalizedOfLevel(33)) == "-3.5 dB"
        && level_step_of("-3.5") == 33 && level_step_of(" -3.5 dB ") == 33 && level_step_of("+2 dB") == 44 && level_step_of("6dB") == 52
        && level_step_of("0") == kLevelZeroStep && level_step_of("-3.7") == 33 && level_step_of("100") == 52 && level_step_of("-40 dB") == 0
        && level_step_of("loud") < 0 && level_step_of("") < 0 && level_step_of("dB") < 0 && level_step_of("3 dB more") < 0
        && level_step_of("--3") < 0;
    const bool level_plain = controller->lpVtbl->plainParamToNormalized(controller, kLevelParameter, -3.7) == NormalizedOfLevel(33)
        && controller->lpVtbl->plainParamToNormalized(controller, kLevelParameter, 20.0) == 1.0
        && controller->lpVtbl->plainParamToNormalized(controller, kLevelParameter, -99.0) == 0.0;
    const bool level_moves = controller->lpVtbl->setParamNormalized(controller, kLevelParameter, 1.0) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kLevelParameter) == 1.0
        && controller->lpVtbl->setParamNormalized(controller, kLevelParameter, 0.3) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kLevelParameter) == NormalizedOfLevel(15)
        && controller->lpVtbl->setParamNormalized(controller, kLevelParameter, 0.0) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kLevelParameter) == 0.0;
    Report(level_described && level_steps_right == kLevelSteps && level_texts_right == kLevelSteps && level_texts_back == kLevelSteps
               && level_texts && level_plain && level_moves,
           "the third parameter, \"%s\" in %s: %d steps from %s to %s, %s for a new plug-in, can be automated; %d of %d steps keep their decibels, %d have their text, %d texts lead back; a number typed goes to the nearest step within the range",
           Narrow(level.title).c_str(), Narrow(level.units).c_str(), level.stepCount + 1, level_text_of(0.0).c_str(), level_text_of(1.0).c_str(),
           level_text_of(level.defaultNormalizedValue).c_str(), level_steps_right, kLevelSteps, level_texts_right, level_texts_back);

    // The eight controls: "Control 1" .. "Control 8", 0..1 without steps, can be automated, at 0 for a new plug-in.
    // Assigned to nothing, a control's text is how far along it stands; a text with "%" or a number leads back.
    bool controls_described = true;
    int controls_texts = 0;
    for (int control = 0; control < kControls; ++control) {
        Steinberg_Vst_ParameterInfo info = {};
        controller->lpVtbl->getParameterInfo(controller, 3 + control, &info);
        controls_described = controls_described && info.id == kFirstControlParameter + static_cast<Steinberg_Vst_ParamID>(control)
            && Narrow(info.title) == "Control " + std::to_string(control + 1) && info.stepCount == 0 && info.defaultNormalizedValue == 0.0
            && info.flags == Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate
            && controller->lpVtbl->getParamNormalized(controller, info.id) == 0.0;
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, info.id, 0.63, text);
        double back = -1.0, plain_number = -1.0, nothing = -1.0;
        const std::vector<char16_t> half = Wide("50"), words = Wide("half way");
        controls_texts += Narrow(text) == "63.0%"
            && controller->lpVtbl->getParamValueByString(controller, info.id, text, &back) == Steinberg_kResultOk && std::fabs(back - 0.63) < 1e-6
            && controller->lpVtbl->getParamValueByString(controller, info.id, const_cast<char16_t*>(half.data()), &plain_number) == Steinberg_kResultOk
            && plain_number == 0.5
            && controller->lpVtbl->getParamValueByString(controller, info.id, const_cast<char16_t*>(words.data()), &nothing) != Steinberg_kResultOk
            && controller->lpVtbl->normalizedParamToPlain(controller, info.id, 0.25) == 0.25
            && controller->lpVtbl->plainParamToNormalized(controller, info.id, 0.25) == 0.25 ? 1 : 0;
    }
    const bool controls_move = controller->lpVtbl->setParamNormalized(controller, kFirstControlParameter + 2, 0.25) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kFirstControlParameter + 2) == 0.25
        && controller->lpVtbl->setParamNormalized(controller, kFirstControlParameter + 2, 0.0) == Steinberg_kResultOk;
    Report(controls_described && controls_texts == kControls && controls_move,
           "the other eight, \"Control 1\" .. \"Control 8\": 0..1 without steps, can be automated, 0 for a new plug-in; assigned to nothing, each writes where it stands (\"63.0%%\") and reads that back, or a number; it moves when the host moves it");

    void* other_view = controller->lpVtbl->createView(controller, "something else");
    Report(other_view == nullptr && plugin.Free() == 0 && handler.holds == 1, "let go of, the plug-in is gone and holds nothing of the host's");
}

// ---- checks: the sound ------------------------------------------------------------------------------------------------------

#if defined(_WIN32)
constexpr char kSeparator[] = "\\";
#else
constexpr char kSeparator[] = "/";
#endif

struct Paths {
    std::string folder;
    std::string ud_host;
    std::string bank;                               // the user's patches, the check's own file
};

/// A few patches of different make, each through the plug-in in blocks of 512 and directly.
void CheckSound(Module& module, HostContext& host, const Paths& paths) {
    // The recording goes through a WAV file, so that ud_host gets exactly the samples the plug-in gets.
    const double seconds = 7.0;
    Stereo made = TestSound(48000.0, 4.0);
    wav::Sound file;
    file.left = made.left;
    file.right = made.right;
    const std::string in_path = paths.folder + kSeparator + "check_in.wav";
    std::string error;
    wav::Sound read;
    if (!wav::Write(in_path, file) || !wav::Read(in_path, read, error)) {
        Report(false, "cannot write and read %s", in_path.c_str());
        return;
    }
    Stereo in;
    in.left = read.left;
    in.right = read.right;
    in.Resize(static_cast<std::size_t>(seconds * 48000.0));

    // Dry sound below full level (011), none (222), at full level with a tap nearer than an analogue path could play
    // (313), and patches of every make.
    const char* patches[] = {"011", "222", "231", "313", "431", "533", "611", "923"};
    int same_bits = 0, same_as_unflushed = 0, same_files = 0, files_compared = 0, count = 0;
    std::size_t differing = 0, differing_unflushed = 0;
    double loudest = 0.0, largest_unflushed = 0.0;
    std::string where_unflushed;
    bool all_numbers = true;
    for (const char* patch : patches) {
        ++count;
        const int place = PlaceOfName(patch);
        Instance plugin;
        if (!plugin.Make(module, host, nullptr) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
            Report(false, "patch %s: the plug-in starts", patch);
            continue;
        }
        const Stereo out = Through(plugin, in, {512}, {});
        plugin.Stop();
        plugin.Free();
        const Difference to_flushed = Compare(out, Reference(48000.0, place, in, {}, true));
        const Difference to_plain = Compare(out, Reference(48000.0, place, in, {}, false));
        same_bits += to_flushed.samples == 0 ? 1 : 0;
        same_as_unflushed += to_plain.samples == 0 ? 1 : 0;
        differing += to_flushed.samples;
        differing_unflushed += to_plain.samples;
        largest_unflushed = to_plain.largest > largest_unflushed ? to_plain.largest : largest_unflushed;
        if (to_plain.samples != 0) {
            where_unflushed += std::string(where_unflushed.empty() ? "" : ", ") + patch;
        }
        all_numbers = all_numbers && AllNumbers(out);
        loudest = Peak(out) > loudest ? Peak(out) : loudest;

        wav::Sound written;
        written.left = out.left;
        written.right = out.right;
        const std::string plugin_path = paths.folder + kSeparator + "plugin_" + patch + ".wav";
        wav::Write(plugin_path, written);
        if (!paths.ud_host.empty()) {
            const std::string host_path = paths.folder + kSeparator + "ud_host_" + patch + ".wav";
            const std::string command = "\"" + paths.ud_host + "\" render " + patch + " --board none --in \"" + in_path + "\" --out \"" + host_path + "\" --seconds 7";
            const int code = RunProgram(command);
            const std::vector<unsigned char> mine = FileBytes(plugin_path), theirs = FileBytes(host_path);
            ++files_compared;
            same_files += code == 0 && !mine.empty() && mine == theirs ? 1 : 0;
        }
    }
    Report(same_bits == count && all_numbers,
           "%d patches, %.0f s each in blocks of 512: the plug-in gives the bits of the pedal played directly in %d (%zu samples differ)",
           count, seconds, same_bits, differing);
    // The plug-in takes numbers below a float's normal form for zero (see its process()); a program does not, and
    // neither does the firmware. Where such numbers come up at all, the two ways part - by less than 1.2e-38 a step.
    Note("played directly WITHOUT taking the smallest numbers for zero - as ud_host and the firmware compute - the bits are the same in %d of %d patches%s%s%s",
         same_as_unflushed, count, where_unflushed.empty() ? "" : "; in ", where_unflushed.c_str(),
         where_unflushed.empty() ? "" : (": " + std::to_string(differing_unflushed) + " samples differ, by " + [&] {
             char text[32];
             std::snprintf(text, sizeof(text), "%.1e", largest_unflushed);
             return std::string(text);
         }() + " of full scale at most").c_str());
    Note("highest level out: %.2f of full scale (the dry sound and the wet one add up)", loudest);
    if (!paths.ud_host.empty()) {
        Report(same_files == files_compared, "the WAV files written from the plug-in are byte for byte those of \"ud_host render <patch> --board none\": %d of %d",
               same_files, files_compared);
    } else {
        Note("no --ud-host given: not compared with the files of ud_host render");
    }
}

/// What a host may do with its blocks: any size, also odd ones, also one buffer for in and out.
void CheckBlocks(Module& module, HostContext& host) {
    Stereo in = TestSound(48000.0, 4.0);
    in.Resize(5 * 48000);
    const int place = PlaceOfName("611");
    const Stereo reference = Reference(48000.0, place, in, {}, true);
    struct Way {
        const char* name;
        std::vector<int> sizes;
        bool in_place;
    };
    const Way ways[] = {
        {"blocks of 1", {1}, false},
        {"blocks of 64", {64}, false},
        {"odd blocks (1, 2, 3, 5, 7, 11, 64, 127, 255, 1, 1, 513, 1024, 31 ...)", {1, 2, 3, 5, 7, 11, 64, 127, 255, 1, 1, 513, 1024, 31}, false},
        {"blocks of 4096, more than announced", {4096}, false},
        {"one buffer for in and out, blocks of 480", {480}, true},
    };
    int same = 0, count = 0;
    std::string differing;
    for (const Way& way : ways) {
        ++count;
        Instance plugin;
        if (!plugin.Make(module, host, nullptr) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
            continue;
        }
        const Difference difference = Compare(Through(plugin, in, way.sizes, {}, way.in_place), reference);
        plugin.Stop();
        plugin.Free();
        same += difference.samples == 0 ? 1 : 0;
        if (difference.samples != 0) {
            differing += std::string(differing.empty() ? "" : "; ") + way.name + ": " + std::to_string(difference.samples) + " samples";
        }
    }
    Report(same == count, "patch 611 in blocks of 1, of 64, of odd sizes, larger than announced, and in place: the same bits in %d of %d ways%s%s",
           same, count, differing.empty() ? "" : " - ", differing.c_str());
}

/// A change of patch while the sound runs, by the parameter: at the very sample, the same as a pedal asked then.
void CheckChange(Module& module, HostContext& host) {
    Stereo in = TestSound(48000.0, 4.0);
    in.Resize(6 * 48000);
    const int first = PlaceOfName("011");
    const std::vector<Event> events = {
        {48000, PlaceOfName("533")}, {120000, PlaceOfName("222")}, {200001, PlaceOfName("611")},
    };
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(first) || !plugin.Start(48000.0)) {
        Report(false, "a change of patch: the plug-in starts");
        return;
    }
    const Stereo out = Through(plugin, in, {512}, events);
    const std::vector<unsigned char> state = plugin.State();
    const bool kept = StateSays(state, 611, false, 0) && TakeNumber(state.data() + 12) == 0 && EditedIn(state) == 0;
    const bool shown = plugin.controller->lpVtbl->getParamNormalized(plugin.controller, kPatchParameter) == NormalizedOf(events.back().place);
    plugin.Stop();
    plugin.Free();
    const Difference difference = Compare(out, Reference(48000.0, first, in, events, true));
    Report(difference.samples == 0 && kept && shown && AllNumbers(out),
           "the patch changed three times while playing (011 > 533 > 222 > 611, once at an odd sample): the bits of a pedal asked at the same samples (%zu differ); the state names 611",
           difference.samples);
}

/// What a project keeps and gives back.
void CheckState(Module& module, HostContext& host) {
    Instance first, second;
    if (!first.Make(module, host, nullptr) || !second.Make(module, host, nullptr)) {
        Report(false, "the state: two plug-ins are made");
        return;
    }
    const int place = PlaceOfName("221");
    Changes changes;
    changes.Set(place);
    changes.Bypass(true);
    changes.Level(33);                              // -3.5 dB
    // Parameters handed over without sound (a host does that while it stands still) ...
    const bool flushed = first.Play(nullptr, nullptr, nullptr, nullptr, 0, &changes) == Steinberg_kResultOk;
    Stream kept;
    const bool written = first.component->lpVtbl->getState(first.component, kept.AsStream()) == Steinberg_kResultOk;
    // The fourth version: the third's twenty-four bytes (LEVEL: -35 tenths of a decibel), eight controls assigned to
    // nothing, no patch edited.
    const bool as_described = kept.bytes == StateBytes(221, true, -35);
    // ... and the other plug-in takes them.
    kept.at = 0;
    const bool taken = second.component->lpVtbl->setState(second.component, kept.AsStream()) == Steinberg_kResultOk;
    kept.at = 0;
    const bool shown = second.controller->lpVtbl->setComponentState(second.controller, kept.AsStream()) == Steinberg_kResultOk
        && second.controller->lpVtbl->getParamNormalized(second.controller, kPatchParameter) == NormalizedOf(place)
        && second.controller->lpVtbl->getParamNormalized(second.controller, kBypassParameter) == 1.0
        && second.controller->lpVtbl->getParamNormalized(second.controller, kLevelParameter) == NormalizedOfLevel(33);
    const bool same_back = second.State() == kept.bytes;

    // What is not a state leaves everything as it is.
    Stream wrong, cut, unknown_patch, short_second, short_third, unknown_fourth;
    wrong.bytes = {'N', 'O', 'P', 'E', 1, 0, 0, 0, 11, 0, 0, 0, 0, 0, 0, 0};
    cut.bytes = {'U', 'D', 'M', 'T', 1, 0, 0};
    unknown_patch.bytes = {'U', 'D', 'M', 'T', 1, 0, 0, 0, 77, 0, 0, 0, 0, 0, 0, 0};
    short_second.bytes = {'U', 'D', 'M', 'T', 2, 0, 0, 0, 11, 0, 0, 0, 0, 0, 0, 0};                 // the second version without its bypass
    short_third.bytes = {'U', 'D', 'M', 'T', 3, 0, 0, 0, 11, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0};      // the third without LEVEL
    unknown_fourth.bytes = StateBytes(77, false, 0);
    const bool refused = second.component->lpVtbl->setState(second.component, wrong.AsStream()) != Steinberg_kResultOk
        && second.component->lpVtbl->setState(second.component, cut.AsStream()) != Steinberg_kResultOk
        && second.component->lpVtbl->setState(second.component, unknown_patch.AsStream()) != Steinberg_kResultOk
        && second.component->lpVtbl->setState(second.component, short_second.AsStream()) != Steinberg_kResultOk
        && second.component->lpVtbl->setState(second.component, short_third.AsStream()) != Steinberg_kResultOk
        && second.component->lpVtbl->setState(second.component, unknown_fourth.AsStream()) != Steinberg_kResultOk
        && second.component->lpVtbl->setState(second.component, nullptr) != Steinberg_kResultOk
        && second.State() == kept.bytes;

    // Taken in - and what the plug-in then keeps of it itself.
    const auto read_as = [&](Stream& stream) {
        stream.at = 0;
        const bool read = second.component->lpVtbl->setState(second.component, stream.AsStream()) == Steinberg_kResultOk;
        return read ? second.State() : std::vector<unsigned char>();
    };
    // The first version's sixteen bytes - what the plug-in 0.1.0 kept in a project: the patch; no bypass, 0 dB.
    Stream first_version;
    first_version.bytes = {'U', 'D', 'M', 'T', 1, 0, 0, 0, 0xAF, 1, 0, 0, 0, 0, 0, 0};                         // 0x1AF is 431
    const bool first_read = read_as(first_version) == StateBytes(431, false, 0);
    first_version.at = 0;
    const bool first_shown = second.controller->lpVtbl->setComponentState(second.controller, first_version.AsStream()) == Steinberg_kResultOk
        && second.controller->lpVtbl->getParamNormalized(second.controller, kBypassParameter) == 0.0
        && second.controller->lpVtbl->getParamNormalized(second.controller, kPatchParameter) == NormalizedOf(PlaceOfName("431"))
        && second.controller->lpVtbl->getParamNormalized(second.controller, kLevelParameter) == NormalizedOfLevel(kLevelZeroStep);
    // The second version's twenty - 0.2.0's: with the bypass, and the patch's "second kind", which is the patch now.
    Stream second_version;
    second_version.bytes = {'U', 'D', 'M', 'T', 2, 0, 0, 0, 0x65, 2, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};             // 613, second kind, bypass on
    const bool second_read = read_as(second_version) == StateBytes(613, true, 0);
    // The third version's twenty-four - 0.3.0's: with LEVEL.
    Stream third_version;
    third_version.bytes = {'U', 'D', 'M', 'T', 3, 0, 0, 0, 0x2D, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x9C, 0xFF, 0xFF, 0xFF};    // 813, -10 dB
    const bool third_read = read_as(third_version) == StateBytes(813, false, -100);
    // A fourth whose tail makes no sense (151 million controls) or is cut short: its first twenty-four bytes count, none
    // of the rest.
    Stream nonsense, cut_tail;
    nonsense.bytes = third_version.bytes;
    nonsense.bytes[4] = 4;
    nonsense.bytes.insert(nonsense.bytes.end(), {9, 9, 9, 9});
    std::vector<ControlBytes> one_control(8);
    one_control[2] = {0.5f, ud::ControlTarget::Speed, 4, 1.0f, 3.0f};
    cut_tail.bytes = StateBytes(813, false, -100, one_control, {{11, ud::kPedalPatches.patch[PlaceOfName("011")]}});
    cut_tail.bytes.resize(cut_tail.bytes.size() - 20);     // into the record of the edited patch
    const bool tails_dropped = read_as(nonsense) == StateBytes(813, false, -100) && read_as(cut_tail) == StateBytes(813, false, -100);
    // A later version's: nine controls, records of 380 bytes. What this version knows of them counts - eight controls,
    // 376 bytes of a record.
    ud::Patch edited = ud::kPedalPatches.patch[PlaceOfName("011")];
    edited.band[0].time_ms = 100.0f;
    edited.band[5].feedback = 6.0f;
    std::vector<ControlBytes> nine(9);
    nine[0] = {0.25f, ud::ControlTarget::Feedback, 6, 0.0f, 10.0f};
    nine[8] = {0.75f, ud::ControlTarget::Level, 2, 0.0f, 10.0f};
    Stream later;
    later.bytes = StateBytes(11, false, 0, nine, {{11, edited}}, 7, 410);
    const std::vector<ControlBytes> eight(nine.begin(), nine.begin() + 8);
    const bool later_read = read_as(later) == StateBytes(11, false, 0, eight, {{11, edited}});
    // A damaged file: every value comes in within its range, a patch the list does not have (77) is passed over.
    const float nothing = std::nanf("");
    std::vector<ControlBytes> wild_controls(8), tame_controls(8);
    wild_controls[0] = {7.0f, ud::ControlTarget::Feedback, 6, -5.0f, 30.0f};
    tame_controls[0] = {1.0f, ud::ControlTarget::Feedback, 6, 0.0f, 10.0f};
    wild_controls[1] = {0.5f, static_cast<ud::ControlTarget>(99), 0, nothing, nothing};
    tame_controls[1] = {0.5f, ud::ControlTarget::Off, 1, 0.0f, 10.0f};
    wild_controls[2] = {nothing, ud::ControlTarget::Pan, 12, -20.0f, 20.0f};
    tame_controls[2] = {0.0f, ud::ControlTarget::Pan, 8, -10.0f, 10.0f};
    ud::Patch wild = ud::kPedalPatches.patch[PlaceOfName("011")];
    ud::Patch tame = wild;
    wild.band[2].feedback = 25.0f;
    tame.band[2].feedback = 10.0f;
    wild.band[3].pan = -30.0f;
    tame.band[3].pan = -10.0f;
    wild.band[0].level = nothing;
    tame.band[0].level = 10.0f;
    wild.band[5].connect = 20;
    tame.band[5].connect = 8;
    wild.band[4].wave = static_cast<ud::Wave>(7);
    tame.band[4].wave = ud::Wave::Sine;
    wild.effect_level = 11.0f;
    tame.effect_level = 10.0f;
    wild.level_db = 12.0f;
    tame.level_db = 6.0f;
    Stream damaged;
    damaged.bytes = StateBytes(11, false, 0, wild_controls, {{11, wild}, {77, wild}});
    const bool tamed = read_as(damaged) == StateBytes(11, false, 0, tame_controls, {{11, tame}});
    // LEVEL between two steps, or beyond the range: the nearest step within it.
    Stream between, beyond;
    between.bytes = {'U', 'D', 'M', 'T', 3, 0, 0, 0, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xDF, 0xFF, 0xFF, 0xFF};      // -3.3 dB
    beyond.bytes = {'U', 'D', 'M', 'T', 3, 0, 0, 0, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 200, 0, 0, 0};                  // +20 dB
    const bool level_in_range = read_as(between) == StateBytes(11, false, -35) && read_as(beyond) == StateBytes(11, false, 60);
    const bool no_holds = kept.holds == 1 && wrong.holds == 1 && changes.holds == 1 && first_version.holds == 1 && later.holds == 1
        && between.holds == 1 && nonsense.holds == 1 && damaged.holds == 1;
    first.Free();
    second.Free();
    Report(flushed && written && as_described && taken && shown && same_back && refused && first_read && first_shown && second_read
               && third_read && tails_dropped && later_read && tamed && level_in_range && no_holds,
           "the state, version 6: the twenty-four bytes (patch 221, bypass on, LEVEL -3.5 dB), eight controls, the edited patches - none; given to another plug-in they come back the same. Read as well: the first version's sixteen bytes, the second's twenty, the third's twenty-four; of a fourth whose tail is nonsense or cut short its first twenty-four; of a later one with nine controls and longer records what this one knows; of a damaged one every value within its range and the patches the list has; LEVEL off its steps to the nearest within the range; what is not a state changes nothing");
}

/// Patches edited and controls set, as a project brings them: the sound is that of the pedal given the same patches
/// and asked the same at the same samples - the edited patch, not the factory's.
void CheckEdits(Module& module, HostContext& host) {
    Stereo in = TestSound(48000.0, 4.0);
    in.Resize(5 * 48000);
    const int place = PlaceOfName("011");
    std::vector<ud::Patch> table(ud::kPedalPatches.patch, ud::kPedalPatches.patch + kFactoryPlaces);
    ud::Patch& edited = table[place];
    edited.band[0].time_ms = 100.0f;                // band 1: 100 ms, FEEDBACK 5.0, listening to band 2
    edited.band[0].feedback = 5.0f;
    edited.band[0].connect = 2;
    edited.band[7].on = false;                      // band 8 off
    edited.direct_level = 8.0f;
    const std::vector<std::pair<int, ud::Patch>> edits = {{11, edited}};

    // The edits alone.
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.RecallState(StateBytes(11, false, 0, std::vector<ControlBytes>(8), edits))
        || !plugin.Start(48000.0)) {
        Report(false, "an edited patch: the plug-in starts");
        return;
    }
    const Stereo out = Through(plugin, in, {512}, {});
    const bool kept = plugin.State() == StateBytes(11, false, 0, std::vector<ControlBytes>(8), edits);
    plugin.Stop();
    plugin.Free();
    const Difference to_edited = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, table.data()));
    const Difference to_factory = Compare(out, Reference(48000.0, place, in, {}, true));
    Report(to_edited.samples == 0 && to_factory.samples > 0 && kept && AllNumbers(out),
           "an edited patch from the project (011: band 1 at 100 ms with FB 5.0, listening to band 2; band 8 off; DIRECT LEVEL 8.0): the bits of the pedal given the same patch (%zu samples differ), not the factory's (%zu differ, by up to %.2f); the state keeps it",
           to_edited.samples, to_factory.samples, to_factory.largest);

    // ... with three controls: FEEDBACK of band 6 at a quarter, DELAY TIME of band 1 at half, DIRECT LEVEL at 0.3 -
    // and each moved by the host while the sound plays.
    std::vector<ControlBytes> controls(8);
    controls[0] = {0.25f, ud::ControlTarget::Feedback, 6, 0.0f, 10.0f};
    controls[1] = {0.5f, ud::ControlTarget::Time, 1, 0.0f, 100.0f};
    controls[2] = {0.3f, ud::ControlTarget::DirectLevel, 1, 0.0f, 10.0f};
    ud::ControlSetting settings[3];
    for (int control = 0; control < 3; ++control) {
        settings[control].source = ud::ControlSource::AssignableControl;
        settings[control].target = controls[control].target;
        settings[control].band = static_cast<std::uint8_t>(controls[control].band);
        settings[control].minimum = controls[control].minimum;
        settings[control].maximum = controls[control].maximum;
    }
    // What the pedal is to be asked, by the firmware's own rule (ud::MoveControl) and in the order the plug-in asks: a
    // band, the levels of the patch, DELAY TIME's scale.
    ud::Patch playing = edited;
    const auto band_request = [&](int band) {
        ud::Request request;
        request.kind = ud::Request::Kind::Change;
        request.command.kind = ud::Command::Kind::SetBand;
        request.command.band = static_cast<std::uint8_t>(band);
        request.command.params = playing.band[band];
        return request;
    };
    const auto direct_request = [&]() {
        ud::Request request;
        request.kind = ud::Request::Kind::SetDirectLevel;
        request.value = playing.direct_level;
        return request;
    };
    const auto scale_request = [](int band, float scale) {
        ud::Request request;
        request.kind = ud::Request::Kind::Change;
        request.command.kind = ud::Command::Kind::SetTimeScale;
        request.command.band = static_cast<std::uint8_t>(band);
        request.command.value = scale;
        return request;
    };
    ud::MoveControl(settings[0], 0.25f, playing);
    const ud::ControlResult half_time = ud::MoveControl(settings[1], 0.5f, playing);
    ud::MoveControl(settings[2], 0.3f, playing);
    const std::vector<ud::Request> at_power_up = {band_request(5), direct_request(), scale_request(0, half_time.command.value)};
    std::vector<Event> events;
    ud::MoveControl(settings[0], 0.75f, playing);
    events.push_back(Event{48000, -1, -1, -1, 0, 0.75, {band_request(5)}});
    const ud::ControlResult whole_time = ud::MoveControl(settings[1], 1.0f, playing);
    events.push_back(Event{96001, -1, -1, -1, 1, 1.0, {scale_request(0, whole_time.command.value)}});
    ud::MoveControl(settings[2], 0.9f, playing);
    events.push_back(Event{150000, -1, -1, -1, 2, 0.9, {direct_request()}});

    Instance moved;
    if (!moved.Make(module, host, nullptr) || !moved.RecallState(StateBytes(11, false, 0, controls, edits)) || !moved.Start(48000.0)) {
        Report(false, "controls: the plug-in starts");
        return;
    }
    const Stereo out_moved = Through(moved, in, {512}, events);
    const std::vector<unsigned char> state = moved.State();
    moved.Stop();
    moved.Free();
    const Difference to_pedal = Compare(out_moved, Reference(48000.0, place, in, events, true, true, kLevelZeroStep, table.data(), at_power_up));
    const Difference to_unmoved = Compare(out_moved, out);
    // The state: the controls where the host left them, the patch as it was edited - a control does not write into it.
    std::vector<ControlBytes> left = controls;
    left[0].position = 0.75f;
    left[1].position = 1.0f;
    left[2].position = 0.9f;
    const bool kept_moved = state == StateBytes(11, false, 0, left, edits);
    Report(to_pedal.samples == 0 && to_unmoved.samples > 0 && kept_moved && AllNumbers(out_moved),
           "three controls from the project (FB of band 6, TIME of band 1, DIRECT LEVEL), then moved by the host at three samples, one of them odd: the bits of the pedal asked the same at the same samples, by the firmware's own MoveControl (%zu samples differ); the state keeps where they were left, the patch as it was edited",
           to_pedal.samples);
}

// ---- checks: the bypass ------------------------------------------------------------------------------------------------

bool SameBits(float one, float other) { return std::memcmp(&one, &other, sizeof(float)) == 0; }

/// Samples from `from` to `to`, both channels, where what came out is not what went in, bit for bit.
std::size_t NotTheInput(const Stereo& out, const Stereo& in, std::size_t from, std::size_t to) {
    std::size_t count = 0;
    for (std::size_t n = from; n < to && n < out.size() && n < in.size(); ++n) {
        count += SameBits(out.left[n], in.left[n]) ? 0 : 1;
        count += SameBits(out.right[n], in.right[n]) ? 0 : 1;
    }
    return count;
}

/// The first place of the list whose patch has no dry sound at all (DIRECT LEVEL 0), -1 when there is none.
int FirstPlaceWithoutDry() {
    for (int place = 0; place < kPlaces; ++place) {
        if (ud::kPedalPatches.patch[place].direct_level <= 0.0f) {
            return place;
        }
    }
    return -1;
}

/// Samples from `from` to `to`, both channels, that are not the same bits in the two sounds.
std::size_t Differing(const Stereo& one, const Stereo& other, std::size_t from, std::size_t to) {
    return NotTheInput(one, other, from, to);
}

/// Where two sounds part first, from `from` to `to`: "at 1.234 s, left: 0.1234567 against 0.1234568"; "" when they do not.
std::string FirstDifference(const Stereo& one, const Stereo& other, std::size_t from, std::size_t to, double rate) {
    for (std::size_t n = from; n < to && n < one.size() && n < other.size(); ++n) {
        for (int side = 0; side < 2; ++side) {
            const float a = side == 0 ? one.left[n] : one.right[n];
            const float b = side == 0 ? other.left[n] : other.right[n];
            if (!SameBits(a, b)) {
                char text[128];
                std::snprintf(text, sizeof(text), "at %.4f s (sample %zu), %s: %.9g against %.9g", static_cast<double>(n) / rate, n,
                              side == 0 ? "left" : "right", static_cast<double>(a), static_cast<double>(b));
                return text;
            }
        }
    }
    return "";
}

/// From which sample on, up to `to`, two sounds - what comes out and what went in, say - are the same bits; `to` when
/// they never are.
std::size_t SameFrom(const Stereo& out, const Stereo& in, std::size_t from, std::size_t to) {
    std::size_t clean_from = to;
    for (std::size_t n = to; n-- > from;) {
        if (!SameBits(out.left[n], in.left[n]) || !SameBits(out.right[n], in.right[n])) {
            break;
        }
        clean_from = n;
    }
    return clean_from;
}

/// The loudest sample of both channels from `from` to `to`.
double Loudest(const Stereo& sound, std::size_t from, std::size_t to) {
    double loudest = 0.0;
    for (std::size_t n = from; n < to && n < sound.size(); ++n) {
        loudest = std::fmax(loudest, std::fmax(std::fabs(sound.left[n]), std::fabs(sound.right[n])));
    }
    return loudest;
}

/// The host's bypass: the pedal's effect off, in the mode a DAW's bypass wants - the wet sound fades out in 5 ms and
/// the dry sound, which the engine carries in the Live mode, goes to full level: from then on what goes out is what
/// came in, to the bit. There is no board in the plug-in: no relay moves, nothing is muted.
void CheckBypass(Module& module, HostContext& host) {
    const double rate = 48000.0;
    Stereo in = TestSound(rate, 4.0);
    in.Resize(6 * 48000);

    // Switched in and out while the sound plays: the bits of a pedal switched off and on at those samples. 011 has its
    // dry sound at DIRECT LEVEL 5: with the bypass it rises to full level - and nothing goes quiet on the way.
    const int place = PlaceOfName("011");
    const std::size_t on_at = 72001, off_at = 192000;          // on at 1.5 s, while the low note of 1.4 s rings
    const std::vector<Event> events = {{on_at, -1, 1}, {off_at, -1, 0}};
    Instance plugin;
    const bool started = plugin.Make(module, host, nullptr) && plugin.Recall(place) && plugin.Start(rate);
    Stereo out;
    if (started) {
        out = Through(plugin, in, {512}, events);
        plugin.Stop();
        plugin.Free();
    }
    const Difference to_pedal = Compare(out, Reference(rate, place, in, events, true));
    const double input_after_ms = started ? static_cast<double>(SameFrom(out, in, on_at, off_at) - on_at) / 48.0 : 999.0;
    const double dip_db = started ? 20.0 * std::log10((Loudest(out, on_at, on_at + 480) + 1.0e-30) / (Loudest(in, on_at, on_at + 480) + 1.0e-30))
                                  : -999.0;
    const bool effect_heard = started && NotTheInput(out, in, 48000, on_at) > 0 && NotTheInput(out, in, off_at + 4800, in.size()) > 0;
    Report(started && to_pedal.samples == 0 && input_after_ms <= 5.1 && dip_db > -6.0 && effect_heard,
           "bypass on and off while the sound plays (011, DIRECT LEVEL %.1f; on at an odd sample): the bits of the pedal switched off and on at those samples (%zu differ); from %.1f ms after the switch the input itself, to the bit; nothing goes quiet in between (the loudest sample of those 10 ms %+.1f dB against the input's)",
           static_cast<double>(ud::kPedalPatches.patch[place].direct_level), to_pedal.samples, input_after_ms, dip_db);

    // Bypassed before the sound starts, whatever the patch's dry sound: what comes out is what goes in.
    const int places[] = {PlaceOfName("011"), PlaceOfName("313"), PlaceOfName("611"), FirstPlaceWithoutDry()};
    int clean = 0;
    std::string names;
    for (const int each : places) {
        Instance quiet;
        if (each < 0 || !quiet.Make(module, host, nullptr) || !quiet.Recall(each, true) || !quiet.Start(rate)) {
            continue;
        }
        const Stereo through = Through(quiet, in, {512}, {});
        const std::vector<unsigned char> kept = quiet.State();
        quiet.Stop();
        quiet.Free();
        clean += NotTheInput(through, in, 0, in.size()) == 0 && kept.size() >= 24 && kept[16] == 1 ? 1 : 0;
        char name[48];
        std::snprintf(name, sizeof(name), "%03d (DIRECT LEVEL %.1f)", NumberOf(each), static_cast<double>(ud::kPedalPatches.patch[each].direct_level));
        names += std::string(names.empty() ? "" : ", ") + name;
    }
    Report(clean == 4, "bypassed from the start - %s: the input itself comes out, to the bit, whatever the patch's dry sound; the project keeps the bypass",
           names.c_str());
}

// ---- checks: LEVEL -----------------------------------------------------------------------------------------------------

/// LEVEL: the pedal's sound times its gain and nothing else - at 0 dB the bits themselves (CheckSound). Moved while the
/// sound plays it glides there (5 ms) and then stands exactly on its gain; with the bypass on it does not act: the
/// input passes as it came.
void CheckLevel(Module& module, HostContext& host) {
    const double rate = 48000.0;
    Stereo in = TestSound(rate, 4.0);
    in.Resize(6 * 48000);

    // Standing from the start, as a project recalls it.
    struct Standing {
        const char* patch;
        int step;
    };
    const Standing standing[] = {{"431", 28}, {"011", 52}, {"923", 0}};      // -6 dB, +6 dB, -20 dB
    int same = 0;
    std::string differing;
    for (const Standing& each : standing) {
        const int place = PlaceOfName(each.patch);
        Instance plugin;
        if (!plugin.Make(module, host, nullptr) || !plugin.Recall(place, false, each.step) || !plugin.Start(rate)) {
            continue;
        }
        const Stereo out = Through(plugin, in, {512}, {});
        const std::vector<unsigned char> kept = plugin.State();
        plugin.Stop();
        plugin.Free();
        const std::size_t samples = Compare(out, Reference(rate, place, in, {}, true, true, each.step)).samples;
        const long tenths = kept.size() >= 24 ? static_cast<long>(static_cast<std::int32_t>(TakeNumber(kept.data() + 20))) : 9999;
        const bool right = samples == 0 && tenths == std::lround(DbOfLevel(each.step) * 10.0f);
        same += right ? 1 : 0;
        if (!right) {
            differing += std::string(differing.empty() ? "" : "; ") + each.patch + ": " + std::to_string(samples) + " samples differ";
        }
    }
    Report(same == 3,
           "LEVEL standing from the start, as a project recalls it - 431 at -6 dB, 011 at +6 dB, 923 at -20 dB: the pedal's bits times the gain of LEVEL, and the project keeps it, in %d of 3%s%s",
           same, differing.empty() ? "" : " - ", differing.c_str());

    // Moved while the sound plays - 231, from 0 dB to -12 dB at an odd sample, as automation moves it: up to there the
    // pedal's bits; from the very sample on, the gain glides as the description has it - each sample the share
    // 1 - e^(-1 / (5 ms x rate)) of the way left, never less than 1e-6 -, and it ARRIVES: from then on the pedal's
    // bits times the gain of -12 dB.
    const int place = PlaceOfName("231");
    const std::size_t moved_at = 96001;
    const int lowered_step = 16;
    Instance moving;
    bool started = moving.Make(module, host, nullptr) && moving.Recall(place) && moving.Start(rate);
    Stereo moved;
    if (started) {
        moved = Through(moving, in, {512}, {{moved_at, -1, -1, lowered_step}});
        moving.Stop();
        moving.Free();
    }
    const Stereo plain = Reference(rate, place, in, {}, true);
    const Stereo lowered = Reference(rate, place, in, {}, true, true, lowered_step);
    const bool before = started && Differing(moved, plain, 0, moved_at) == 0;
    const std::size_t arrived_at = started ? SameFrom(moved, lowered, moved_at, in.size()) : in.size();
    const double arrived_ms = static_cast<double>(arrived_at - moved_at) / 48.0;
    const double share = 1.0 - std::exp(-1.0 / (0.005 * rate)), least = 1.0e-6, target = GainOfLevel(lowered_step);
    double wanted = 1.0, farthest = 0.0;        // the description's glide, and how far the plug-in's is from it
    int readings = 0;
    for (std::size_t n = moved_at; started && n < arrived_at; ++n) {
        const double to_go = target - wanted;
        const double move = share * to_go;
        wanted = std::fabs(move) >= least ? wanted + move : (std::fabs(to_go) > least ? wanted + (to_go > 0.0 ? least : -least) : target);
        for (int side = 0; side < 2; ++side) {
            const double pedal = side == 0 ? plain.left[n] : plain.right[n];
            const double heard = side == 0 ? moved.left[n] : moved.right[n];
            if (std::fabs(pedal) > 1.0e-3) {        // where the pedal gives enough to read the gain off
                farthest = std::fmax(farthest, std::fabs(heard / pedal - wanted));
                ++readings;
            }
        }
    }
    if (!before) {
        Note("before: %s", FirstDifference(moved, plain, 0, moved_at, rate).c_str());
    }
    Report(before && arrived_ms > 30.0 && arrived_ms < 55.0 && readings > 1000 && farthest < 3.0e-5,
           "LEVEL moved while the sound plays (231, 0 dB to -12 dB at an odd sample): before, the pedal's bits; from the very sample on the gain glides as described (5 ms, never slower than 1e-6 a sample; %d readings, %.1e from it at most) and arrives after %.1f ms: from then on, the pedal's bits times -12 dB",
           readings, farthest, arrived_ms);

    // The bypass with LEVEL at -6 dB (611): LEVEL leaves alone what the bypass lets through - the input itself once
    // the gain has glided to 1; switched off again, it glides back: from 100 ms on, the pedal's bits times -6 dB.
    const int bypassed_place = PlaceOfName("611");
    const std::size_t on_at = 96000, off_at = 192001;
    const std::vector<Event> switched = {{on_at, -1, 1}, {off_at, -1, 0}};
    Instance bypassing;
    started = bypassing.Make(module, host, nullptr) && bypassing.Recall(bypassed_place, false, 28) && bypassing.Start(rate);
    Stereo through;
    if (started) {
        through = Through(bypassing, in, {512}, switched);
        bypassing.Stop();
        bypassing.Free();
    }
    const Stereo pedal_at_level = Reference(rate, bypassed_place, in, switched, true, true, 28);
    const bool level_before = started && Differing(through, pedal_at_level, 0, on_at) == 0;
    const double input_after_ms = started ? static_cast<double>(SameFrom(through, in, on_at, off_at) - on_at) / 48.0 : 999.0;
    const double back_after_ms = started ? static_cast<double>(SameFrom(through, pedal_at_level, off_at, in.size()) - off_at) / 48.0 : 999.0;
    if (!level_before) {
        Note("before: %s", FirstDifference(through, pedal_at_level, 0, on_at, rate).c_str());
    }
    Report(level_before && input_after_ms < 55.0 && back_after_ms < 55.0,
           "the bypass with LEVEL at -6 dB (611): LEVEL leaves the bypass alone - %.1f ms after the switch, LEVEL having glided to 0 dB, the input itself, to the bit; switched off, it glides back: %.1f ms after, the pedal's bits times -6 dB",
           input_after_ms, back_after_ms);
}

/// The engine runs at the host's rate, whatever it is.
void CheckRates(Module& module, HostContext& host) {
    const double rates[] = {44100.0, 88200.0, 96000.0, 192000.0};
    const char* patches[] = {"431", "011"};
    int same = 0, count = 0;
    bool all_numbers = true;
    for (const double rate : rates) {
        for (const char* patch : patches) {
            ++count;
            Stereo in = TestSound(rate, 2.0);
            in.Resize(static_cast<std::size_t>(3.0 * rate));
            const int place = PlaceOfName(patch);
            Instance plugin;
            if (!plugin.Make(module, host, nullptr) || !plugin.Recall(place) || !plugin.Start(rate)) {
                continue;
            }
            const Stereo out = Through(plugin, in, {441}, {});
            plugin.Stop();
            plugin.Free();
            same += Compare(out, Reference(rate, place, in, {}, true)).samples == 0 ? 1 : 0;
            all_numbers = all_numbers && AllNumbers(out);
        }
    }
    Report(same == count && all_numbers, "at 44.1, 88.2, 96 and 192 kHz, patches 431 and 011: the bits of the pedal run at that rate in %d of %d",
           same, count);
}

/// Calls a host may make that are not the usual block.
void CheckOddCalls(Module& module, HostContext& host) {
    const int place = PlaceOfName("231");
    Stereo in = TestSound(48000.0, 1.0);
    const int frames = static_cast<int>(in.size());
    Stereo silence;
    silence.Resize(in.size());
    Stereo mono;
    mono.left = in.left;
    mono.right = in.left;

    // Before it is switched on: jack to jack.
    Instance cold;
    cold.Make(module, host, nullptr);
    Stereo passed;
    passed.Resize(in.size());
    const bool cold_ok = cold.Play(in.left.data(), in.right.data(), passed.left.data(), passed.right.data(), frames) == Steinberg_kResultOk
        && Compare(passed, in).samples == 0;
    cold.Free();

    const auto played = [&](const float* left, const float* right, bool out_right) {
        Instance plugin;
        Stereo out;
        out.Resize(in.size());
        if (plugin.Make(module, host, nullptr) && plugin.Recall(place) && plugin.Start(48000.0)) {
            plugin.Play(left, right, out.left.data(), out_right ? out.right.data() : nullptr, frames);
            plugin.Stop();
            plugin.Free();
        }
        return out;
    };
    // No input bus (the host has switched it off): the pedal with nothing plugged in.
    const bool no_input = Compare(played(nullptr, nullptr, true), Reference(48000.0, place, silence, {}, true)).samples == 0;
    // One channel in: one cable, the jacks put it on both inputs.
    const bool one_in = Compare(played(in.left.data(), nullptr, true), Reference(48000.0, place, mono, {}, true)).samples == 0;
    // One channel out: the left one, as it is.
    const Stereo left_only = played(in.left.data(), in.right.data(), false);
    const Stereo both = Reference(48000.0, place, in, {}, true);
    const bool one_out = std::memcmp(left_only.left.data(), both.left.data(), in.size() * sizeof(float)) == 0;
    // Nothing to write to, and nothing at all.
    Instance plugin;
    plugin.Make(module, host, nullptr);
    plugin.Start(48000.0);
    Steinberg_Vst_ProcessData bare = {};
    bare.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    bare.numSamples = 256;
    const bool nowhere = plugin.Play(in.left.data(), in.right.data(), nullptr, nullptr, 256) == Steinberg_kResultOk
        && plugin.processor->lpVtbl->process(plugin.processor, &bare) == Steinberg_kResultOk
        && plugin.processor->lpVtbl->process(plugin.processor, nullptr) != Steinberg_kResultOk;
    plugin.Stop();
    plugin.Free();
    Report(cold_ok && no_input && one_in && one_out && nowhere,
           "not switched on it passes the sound through; no input bus, one channel in, one channel out, no buffers at all: played as the pedal would, nothing breaks");

    // What the host is told about silence: both channels while nothing has come in, none once there is sound.
    Instance quiet;
    std::uint64_t while_silent = 99, with_sound = 99, one_channel = 99;
    Stereo out;
    out.Resize(in.size());
    if (quiet.Make(module, host, nullptr) && quiet.Recall(place) && quiet.Start(48000.0)) {
        quiet.Play(silence.left.data(), silence.right.data(), out.left.data(), out.right.data(), 512, nullptr, &while_silent);
        quiet.Play(silence.left.data(), nullptr, out.left.data(), nullptr, 512, nullptr, &one_channel);
        quiet.Play(in.left.data() + 9600, in.right.data() + 9600, out.left.data(), out.right.data(), 512, nullptr, &with_sound);
        quiet.Stop();
        quiet.Free();
    }
    Report(while_silent == 3 && one_channel == 1 && with_sound == 0 && Peak(out) > 0.0,
           "silence in, silence out, and the host is told so for the channels it brought; with sound it is told there is some");
}

/// A state's own description of its preset: the first number, and what NP01 says behind the settings.
struct Presets {
    int head = -1, stand_in = 0, playing = 0, patch = 0, other = 0, pin[2] = {0, 0};
    bool tagged = false, whole = false;
    std::size_t end = 0;                            // of the settings: where 0.7 stops reading
    int main_edits = 0;
    std::vector<unsigned char> stand_in_record;     // the patch and tempo of the main list's record of the first number
    std::vector<std::pair<int, std::vector<unsigned char>>> own;    // the edits kept in NP01
    /// The one that is heard: a new one where the one that stands in for it is at the head - else New Patch is on an empty number.
    int Playing() const { return playing != 0 && head == stand_in ? playing : head; }
    int Patch() const { return playing != 0 ? patch : head; }
};
Presets PresetsIn(const std::vector<unsigned char>& state) {
    Presets found;
    const auto number = [&](std::size_t at) { return at + 4 <= state.size() ? TakeNumber(state.data() + at) : 0u; };
    if (state.size() < 28) return found;
    found.head = static_cast<int>(number(8));
    std::size_t at = 28 + number(24) * 20;
    const std::size_t record = number(at), edits = number(at + 4);
    found.main_edits = static_cast<int>(edits);
    for (std::size_t index = 0; index < edits && at + 8 + (index + 1) * record <= state.size(); ++index) {
        const std::size_t from = at + 8 + index * record;
        if (static_cast<int>(number(from)) == found.head) {
            found.stand_in_record.assign(state.begin() + static_cast<std::ptrdiff_t>(from + 4), state.begin() + static_cast<std::ptrdiff_t>(from + record));
        }
    }
    at += 8 + record * edits;
    at += 8 + static_cast<std::size_t>(number(at)) * number(at + 4);
    at += 4 + number(at);
    found.end = at;
    if (at + 8 > state.size() || std::memcmp(state.data() + at, "NP01", 4) != 0) return found;
    found.tagged = true;
    const std::size_t length = number(at + 4);
    if (length < 32 || at + 8 + length != state.size()) return found;
    found.stand_in = static_cast<int>(number(at + 8));
    found.playing = static_cast<int>(number(at + 12));
    found.patch = static_cast<int>(number(at + 16));
    found.other = static_cast<int>(number(at + 20));
    found.pin[0] = static_cast<int>(number(at + 24));
    found.pin[1] = static_cast<int>(number(at + 28));
    const std::size_t own_record = number(at + 32), own = number(at + 36);
    found.whole = own_record == 404 && length == 32 + own * own_record;
    for (std::size_t index = 0; found.whole && index < own; ++index) {
        const std::size_t from = at + 40 + index * own_record;
        found.own.push_back({static_cast<int>(number(from)), std::vector<unsigned char>(state.begin() + static_cast<std::ptrdiff_t>(from + 4),
                                                                                       state.begin() + static_cast<std::ptrdiff_t>(from + own_record))});
    }
    return found;
}

// ---- the strip under the window (0.8, UI-03 and UI-04): where its parts are ----------------------------------------------------

struct Place {
    int x = 0, y = 0;
};
struct Area {
    int left = 0, top = 0, right = 0, bottom = 0;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
    Place middle() const { return {(left + right) / 2, (top + bottom) / 2}; }
};

/// Where things are at 100 %, written down here apart from the plug-in: the layouts by their numbers - 0 Compact, 1 Wide,
/// 2 Matrix, 3 Modern, 4 Vintage - and the strip's six tabs - 0 Macros, 1 Patterns, 2 Randomize, 3 Morph, 4 Demos, 5 Routing.
struct StripPlaces {
    unsigned mode;
    bool over = false;                              // no room from the host: the strip lies over the layout's lower part
    static constexpr int kTabs = 6;
    bool wide() const { return mode != 0; }
    int width() const { return wide() ? 1120 : 628; }
    int top() const { return wide() ? 700 : 608; }              // the layout's height, where the strip begins
    int height() const { return wide() ? 138 : 163; }
    int from() const { return over ? top() - height() : top(); }
    int margin() const { return wide() ? 16 : 12; }
    Area at(int left, int down, int wide_by, int high) const { return {left, from() + down, left + wide_by, from() + down + high}; }
    Area whole() const { return at(0, 0, width(), height()); }

    Place button() const {
        static const Place places[5] = {{516, 22}, {936, 30}, {932, 31}, {938, 31}, {892, 44}};
        return places[mode];
    }
    /// The arrow that opens the strip, in the layout's lower margin, left of the grip; and the one that closes it.
    Area arrow() const { return wide() ? Area{1060, 685, 1090, 698} : Area{578, 597, 608, 607}; }
    Area close() const { return wide() ? at(1078, 8, 26, 25) : at(590, 8, 26, 25); }
    Area tab(int page) const { return wide() ? at(428 + 82 * page, 8, 79, 25) : at(12 + 101 * page, 38, 98, 24); }
    Area expression_strip() const { return wide() ? at(16, 8, 404, 25) : at(12, 8, 356, 25); }
    Area expression_label() const { return at(wide() ? 24 : 20, 8, 78, 25); }
    Area expression_name() const { return at(wide() ? 104 : 100, 8, wide() ? 98 : 94, 25); }
    Area expression_bar() const { return wide() ? at(208, 8, 164, 25) : at(200, 8, 126, 25); }
    Area expression_value() const { return wide() ? at(374, 8, 42, 25) : at(328, 8, 38, 25); }
    Place expression(double share) const {
        const Area bar = expression_bar();
        return {bar.left + static_cast<int>(share * bar.width()), bar.middle().y};
    }

    // Macros and Routing: eight cards in a row.
    int first() const { return wide() ? 41 : 69; }              // the page, under the head
    Area auto_map() const { return wide() ? at(926, 8, 72, 25) : at(376, 8, 78, 25); }
    Area center() const { return wide() ? at(1002, 8, 72, 25) : at(460, 8, 78, 25); }
    int card_left(int card) const { return wide() ? 16 + 137 * card : 12 + 76 * card; }
    int card_width() const { return wide() ? 129 : 72; }
    Area card_box(int card) const { return at(card_left(card), first(), card_width(), 88); }
    Place card(int card) const { return {card_left(card) + card_width() / 2, from() + first() + 51}; }
    Place number(int card) const { return {card_left(card) + card_width() / 2, from() + first() + 72}; }
    Place mark(int card) const { return {card_left(card) + card_width() - (wide() ? 29 : 20), from() + first() + 13}; }
    /// A control's card in Routing: 0 its number, 1 what it moves, 2 and 3 its two ends, 4 its bar.
    Area control(int card, int part) const {
        const int left = card_left(card), high = first();
        if (wide()) {
            static const Area parts[5] = {{4, 4, 29, 22}, {2, 25, 127, 43}, {6, 43, 56, 60}, {72, 43, 122, 60}, {6, 64, 123, 83}};
            return at(left + parts[part].left, high + parts[part].top, parts[part].width(), parts[part].height());
        }
        static const Area parts[5] = {{4, 4, 28, 21}, {0, 23, 72, 41}, {2, 42, 31, 58}, {41, 42, 70, 58}, {4, 63, 68, 82}};
        return at(left + parts[part].left, high + parts[part].top, parts[part].width(), parts[part].height());
    }

    /// Patterns: 0..5 the shapes, 6..8 short, mid and long, 9..11 the width, 12 Apply.
    Area pattern(int key) const {
        if (wide()) {
            if (key < 6) return at(16 + 122 * (key % 3), 42 + 30 * (key / 3), 119, 27);
            if (key < 12) return at(396 + 60 * (key % 3), key < 9 ? 42 : 72, 57, 27);
            return at(1006, 42, 98, 87);
        }
        if (key < 6) return at(12 + 101 * key, 69, 98, 23);
        if (key < 9) return at(12 + 67 * (key - 6), 95, 64, 23);
        if (key < 12) return at(226 + 67 * (key - 9), 95, 64, 23);
        return at(440, 95, 176, 23);
    }
    Area preview() const { return wide() ? at(590, 41, 407, 88) : at(12, 120, 604, 37); }

    /// Randomize: how far (0 Subtle, 1 Musical, 2 Bold), Lock all, Unlock all, Values..., Randomize, a value's lock in all
    /// taps, a tap's lock of all values.
    Area intensity(int key) const { return wide() ? at(16 + 82 * key, 42, 79, 26) : at(12 + 67 * key, 69, 64, 24); }
    Area lock_all() const { return wide() ? at(660, 42, 89, 26) : at(222, 69, 81, 24); }
    Area unlock_all() const { return wide() ? at(752, 42, 89, 26) : at(306, 69, 81, 24); }
    Area values() const { return wide() ? at(844, 42, 89, 26) : at(390, 69, 81, 24); }
    Area randomize() const { return wide() ? at(948, 42, 156, 26) : at(480, 69, 136, 24); }
    Area lock_value(int row) const {
        const int left = wide() ? 112 : 12, all = wide() ? 995 : 607;
        return at(left + all * row / 9, wide() ? 73 : 100, all * (row + 1) / 9 - all * row / 9 - 3, wide() ? 25 : 24);
    }
    Area lock_tap(int tap) const {
        const int left = wide() ? 112 : 12, all = wide() ? 995 : 607;
        return at(left + all * tap / 8, wide() ? 103 : 131, all * (tap + 1) / 8 - all * tap / 8 - 3, wide() ? 25 : 24);
    }
    /// The table behind Values..., in the panel at its place under the Macros button: row 0 the taps' numbers, 1..9 the
    /// values; column 0 the values' names, 1..8 the taps.
    int panel_left() const { return wide() ? 452 : 28; }
    int panel_top() const { return mode == 4 ? 72 : wide() ? 54 : 42; }
    int panel_width() const { return wide() ? 652 : 588; }
    static constexpr int kPanelHeight = 300;
    Area panel() const { return {panel_left(), panel_top(), panel_left() + panel_width(), panel_top() + kPanelHeight}; }
    Area panel_close() const { return {panel_left() + panel_width() - 22, panel_top() + 5, panel_left() + panel_width() - 6, panel_top() + 21}; }
    Area cell(int row, int column) const {
        const int pitch = (panel_width() - 119) / 8, left = panel_left() + (column ? 107 + (column - 1) * pitch : 12);
        const int down = panel_top() + 45 + 22 * row;
        return {left, down, left + (column ? pitch - 2 : 93), down + 20};
    }

    /// Morph: 0, 1 Capture A and B; 2 Use A/B; 3 Clear; 4..6 the switches; 7..9 0.5, 2 and 8 s; 10 the bar; 11, 12 To A
    /// and To B; 13 Stop; 14..17 1, 2, 4 and 8 bars.
    Area morph(int key) const {
        const int time = key < 10 ? key - 7 : key - 11, way = key == 11 ? 0 : key == 13 ? 1 : 2;
        if (wide()) {
            if (key < 2) return at(key ? 604 : 16, 42, 131, 27);
            if (key < 4) return at(key == 2 ? 16 : 83, 100, 64, 27);
            if (key < 7) return at(300 + 97 * (key - 4), 100, 94, 27);
            if (key == 10) return at(164, 42, 424, 31);
            if (key >= 11 && key <= 13) return at(750 + 119 * way, 100, 116, 27);
            return at(750 + 51 * time, 59, 48, 26);
        }
        if (key < 2) return at(key ? 515 : 12, 69, 101, 25);
        if (key < 4) return at(key == 2 ? 12 : 81, 111, 66, 22);
        if (key < 7) return at(160 + 76 * (key - 4), 111, 73, 22);
        if (key == 10) return at(126, 69, 376, 25);
        if (key >= 11 && key <= 13) return at(402 + 72 * way, 111, 70, 22);
        return at(64 + 79 * time, 135, 76, 22);
    }
    Place bar(double share) const {
        const Area track = morph(10);
        return {track.left + static_cast<int>(share * track.width() + 0.5), track.middle().y};
    }

    Area demo(int index) const {
        return wide() ? at(16 + 182 * (index % 6), 41 + 45 * (index / 6), 178, 42) : at(12 + 152 * (index % 4), 69 + 30 * (index / 4), 148, 27);
    }
};

// ---- checks: the window ----------------------------------------------------------------------------------------------------

#if defined(_WIN32)
struct Picture {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgb;
    bool Same(const Picture& other) const { return width == other.width && height == other.height && rgb == other.rgb; }
};

/// Lets the messages of this thread's windows through for a while: timers tick, windows paint.
void Pump(int milliseconds) {
    const DWORD until = GetTickCount() + static_cast<DWORD>(milliseconds);
    while (static_cast<int>(until - GetTickCount()) > 0) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(5);
    }
}

/// What a window shows. `as_painted`: what it has really painted on its surface (the way to the screen); otherwise
/// what it draws when asked to print itself.
Picture PictureOf(HWND window, bool as_painted, bool pedal_tiles = false) {
    Picture picture;
    RECT client;
    GetClientRect(window, &client);
    picture.width = client.right;
    picture.height = client.bottom;
    BITMAPINFO format = {};
    format.bmiHeader.biSize = sizeof(format.bmiHeader);
    format.bmiHeader.biWidth = picture.width;
    format.bmiHeader.biHeight = -picture.height;
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    format.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    HDC canvas = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(canvas, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ before = SelectObject(canvas, bitmap);
    bool done = false;
    if (pedal_tiles) {
        HRGN scope = CreateRectRgn(451, 129, 613, 190);
        HRGN lamp = CreateRectRgn(866, 548, 894, 576);
        HRGN meters = CreateRectRgn(792, 103, 1068, 194);
        CombineRgn(scope, scope, lamp, RGN_OR);
        CombineRgn(scope, scope, meters, RGN_OR);
        SelectClipRgn(canvas, scope);
        SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(canvas), PRF_CLIENT);
        SelectClipRgn(canvas, nullptr);
        DeleteObject(scope);
        DeleteObject(lamp);
        DeleteObject(meters);
        done = true;
    } else if (as_painted) {
        done = PrintWindow(window, canvas, 2 /* the content as the desktop's compositor has it */) != 0;
    } else {
        SendMessageW(window, WM_PRINT, reinterpret_cast<WPARAM>(canvas), PRF_CLIENT | PRF_CHILDREN | PRF_NONCLIENT | PRF_ERASEBKGND);
        done = true;
    }
    GdiFlush();
    if (done && bits != nullptr) {
        const unsigned char* pixels = static_cast<const unsigned char*>(bits);
        picture.rgb.resize(static_cast<std::size_t>(picture.width) * picture.height * 3);
        for (std::size_t at = 0; at < static_cast<std::size_t>(picture.width) * picture.height; ++at) {
            picture.rgb[3 * at] = pixels[4 * at + 2];
            picture.rgb[3 * at + 1] = pixels[4 * at + 1];
            picture.rgb[3 * at + 2] = pixels[4 * at];
        }
    }
    SelectObject(canvas, before);
    DeleteObject(bitmap);
    DeleteDC(canvas);
    ReleaseDC(nullptr, screen);
    return picture;
}

/// The host's audio thread: plays silence through the plug-in in real time, block after block, and hands on a
/// patch, LEVEL or a control the window (through the Handler) or this program has asked for, and the bypass.
struct Audio {
    Instance* plugin = nullptr;
    std::atomic<bool> running{false}, paused{false};
    std::atomic<int> wanted{-1};
    std::atomic<int> wanted_bypass{-1};
    std::atomic<int> wanted_level{-1};
    std::atomic<double> wanted_control[kControls];  // a control's position; -1: as it is
    std::atomic<std::uint32_t> blocks{0};
    std::atomic<bool> all_numbers{true};
    HANDLE thread = nullptr;

    Audio() {
        for (std::atomic<double>& control : wanted_control) {
            control.store(-1.0);
        }
    }

    static DWORD WINAPI Run(void* self) {
        Audio& audio = *static_cast<Audio*>(self);
        const int frames = 256;
        std::vector<float> in(frames, 0.0f), left(frames), right(frames);
        while (audio.running.load()) {
            if (!audio.paused.load()) {
                Changes changes;
                const int place = audio.wanted.exchange(-1);
                if (place >= 0) {
                    changes.Set(place);
                }
                const int bypass = audio.wanted_bypass.exchange(-1);
                if (bypass >= 0) {
                    changes.Bypass(bypass != 0);
                }
                const int level = audio.wanted_level.exchange(-1);
                if (level >= 0) {
                    changes.Level(level);
                }
                for (int control = 0; control < kControls; ++control) {
                    const double position = audio.wanted_control[control].exchange(-1.0);
                    if (position >= 0.0) {
                        changes.Control(control, position);
                    }
                }
                audio.plugin->Play(in.data(), in.data(), left.data(), right.data(), frames, &changes);
                for (int n = 0; n < frames; ++n) {
                    if (!std::isfinite(left[n]) || !std::isfinite(right[n])) {
                        audio.all_numbers.store(false);
                    }
                }
                audio.blocks.fetch_add(1);
            }
            Sleep(5);                               // 256 samples take 5.3 ms at 48 kHz
        }
        return 0;
    }
    void Start(Instance& instance) {
        plugin = &instance;
        running.store(true);
        thread = CreateThread(nullptr, 0, &Audio::Run, this, 0, nullptr);
    }
    void Stop() {
        running.store(false);
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
};

LRESULT CALLBACK HostWindowMessages(HWND window, UINT message, WPARAM wide, LPARAM value) {
    return DefWindowProcW(window, message, wide, value);
}

/// A window of the host's for the plug-in's to sit in: on the screen, so that Windows has it painted, but wholly
/// transparent, without a button in the task bar, and it neither takes the focus nor a click.
HWND MakeHostWindow(int width, int height) {
    WNDCLASSEXW kind = {};
    kind.cbSize = sizeof(kind);
    kind.lpfnWndProc = &HostWindowMessages;
    kind.hInstance = GetModuleHandleW(nullptr);
    kind.lpszClassName = L"MultiTapCheckHost";
    RegisterClassExW(&kind);
    HWND window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, kind.lpszClassName, L"",
                                  WS_POPUP | WS_CLIPCHILDREN, 60, 60, width, height, nullptr, nullptr, kind.hInstance, nullptr);
    SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    return window;
}

// Where things are in the window at a scale of 1 (the plug-in's own layout, multitap_vst3.cpp): 628 x 608. Along the
// top, 26 high from y = 12: the arrows to the patch before and after (20 wide, from x = 12 and 34), the patch's name
// and the Edit button (from x = 60 to 294), LEVEL's bar (from 298 to 466), the controls' button (from 474 to 562) and
// View at the right edge (from 570 to 616, from 0.4.3; its menu hangs from its right edge). The list drops down
// under the name: twenty-one rows of 19 pixels from (60, 131), 476 wide, the last 9 of them the scroll bar, framed in
// grey just outside. The checks below work them the way the mouse and the host's keys do, and read the result off the
// picture, off the window's own text - the patch it shows - and off what the host is told.
constexpr int kViewWidth = 628, kViewHeight = 608;
constexpr int kTopTop = 12, kTopBottom = 38, kTopMiddle = 25;
constexpr int kPreviousX = 22, kNextX = 44, kNameX = 200, kControlsButtonX = 518, kViewButtonX = 593;
constexpr int kNameLeft = 60, kNameRight = 294;
// Same compact layout: 26 units of actions and 65 of filters before the list.
constexpr int kListLeft = 60, kListTop = 131, kListWidth = 476, kRowHeight = 19, kRowsShown = 21, kBarWidth = 9;
constexpr int kActionsTop = 40, kActionsHeight = 26;
constexpr int kLevelLeft = 298, kLevelTop = 12, kLevelWidth = 168, kLevelHeight = 26;
constexpr int kLevelMiddle = kLevelTop + kLevelHeight / 2;
constexpr COLORREF kLevelBlue = RGB(60, 150, 255), kHeldGrey = RGB(120, 120, 134), kBypassedGrey = RGB(84, 84, 96);
constexpr int kKeyReturn = 4, kKeyEscape = 6, kKeySpace = 7, kKeyEnd = 9, kKeyHome = 10, kKeyUp = 12, kKeyDown = 14, kKeyPageDown = 16;     // VST3's numbers for keys

constexpr int kMenuItemHeight = 20;                  // a menu's items, from 3 below its top

/// The middle of item `item` of a menu of `count` items opened at (x, y), a little in from its left edge: higher where
/// the menu would not fit under y.
POINT MenuItemOf(int x, int y, int item, int count) {
    const int height = count * kMenuItemHeight + 6;
    const int top = y + height > kViewHeight ? kViewHeight - height : y;
    return POINT{x + 40 < kViewWidth - 10 ? x + 40 : kViewWidth - 20, top + 3 + item * kMenuItemHeight + kMenuItemHeight / 2};
}

void ClickAt(HWND window, int x, int y) {
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
}

/// A row of the list - dropped down.
void ClickRow(HWND window, int row) { ClickAt(window, kListLeft + 120, kListTop + row * kRowHeight + kRowHeight / 2); }

/// The left button pressed at one point, moved to another in eight steps as a mouse moves, and let go; `keys`: held
/// all the while (MK_SHIFT).
void DragFrom(HWND window, int from_x, int from_y, int to_x, int to_y, WPARAM keys = 0) {
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON | keys, MAKELPARAM(from_x, from_y));
    for (int step = 1; step <= 8; ++step) {
        const int x = from_x + (to_x - from_x) * step / 8, y = from_y + (to_y - from_y) * step / 8;
        SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON | keys, MAKELPARAM(x, y));
    }
    SendMessageW(window, WM_LBUTTONUP, keys, MAKELPARAM(to_x, to_y));
}

void RightClickAt(HWND window, int x, int y) {
    SendMessageW(window, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(x, y));
    SendMessageW(window, WM_RBUTTONUP, 0, MAKELPARAM(x, y));
}

void ClickAt(HWND window, Place at) { ClickAt(window, at.x, at.y); }
void ClickAt(HWND window, Area at) { ClickAt(window, at.middle()); }
void RightClickAt(HWND window, Place at) { RightClickAt(window, at.x, at.y); }
void DragFrom(HWND window, Place from, Place to) { DragFrom(window, from.x, from.y, to.x, to.y); }

bool StripIsOpen(HWND child, unsigned mode) {
    RECT client = {};
    GetClientRect(child, &client);
    return client.bottom > StripPlaces{mode}.top();
}
/// The strip opened where it is not, by the Macros button: on Macros.
void OpenStrip(HWND child, unsigned mode) {
    if (!StripIsOpen(child, mode)) ClickAt(child, StripPlaces{mode}.button());
}
void CloseStrip(HWND child, unsigned mode = 3) {
    if (StripIsOpen(child, mode)) ClickAt(child, StripPlaces{mode}.close());
}
/// A page of the strip, by its tab: 0 Macros, 1 Patterns, 2 Randomize, 3 Morph, 4 Demos, 5 Routing.
void OpenPage(HWND child, int page, unsigned mode = 3) {
    OpenStrip(child, mode);
    ClickAt(child, StripPlaces{mode}.tab(page));
}
/// The strip of Modern, Expert Wide, Matrix and Vintage at 100 %: the same in all four but for the Macros button.
constexpr StripPlaces kStrip{3};

/// The tab of the strip that is lit, the mouse out of the window: the one whose paper the others do not have; -1 when the
/// strip is not there. `zoom`: the window's.
int TabShown(HWND child, unsigned mode, bool over = false, double zoom = 1.0) {
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    const Picture picture = PictureOf(child, false);
    const StripPlaces at{mode, over};
    const auto paper = [&](int page) {
        const Area tab = at.tab(page);
        const int x = static_cast<int>((tab.left + 7) * zoom), y = static_cast<int>((tab.top + 5) * zoom);
        if (picture.rgb.empty() || x >= picture.width || y >= picture.height) return -1;
        const std::uint8_t* pixel = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
        return pixel[0] << 16 | pixel[1] << 8 | pixel[2];
    };
    int lit = -1, others = 0;
    for (int page = 0; page < StripPlaces::kTabs; ++page) {
        int alike = 0;
        for (int other = 0; other < StripPlaces::kTabs; ++other) alike += paper(other) == paper(page) ? 1 : 0;
        if (alike == 1) lit = page;
        others += alike == StripPlaces::kTabs - 1 ? 1 : 0;
    }
    return others == StripPlaces::kTabs - 1 ? lit : -1;
}

/// The menu a right click on Morph's bar opens at its middle (UI-04): 0 Expression moves Morph, 1 the mod wheel.
Place MorphMenuItem(const StripPlaces& at, int item) {
    const Place bar = at.bar(0.5);
    const int row = at.wide() ? 24 : 20;
    return {bar.x + 40, bar.y + 3 + row * item + row / 2};
}
void ChooseInMorphMenu(HWND child, int item, unsigned mode = 3) {
    const StripPlaces at{mode};
    RightClickAt(child, at.bar(0.5));
    ClickAt(child, MorphMenuItem(at, item));
}
/// Expression moves Morph, switched by its menu as a user does it from Macros, and back to Macros.
void SwitchExpressionMorph(HWND child, unsigned mode = 3) {
    OpenPage(child, 3, mode);
    ChooseInMorphMenu(child, 0, mode);
    OpenPage(child, 0, mode);
}

/// As Windows sends a double click: press, release, double click, release.
void DoubleClickAt(HWND window, int x, int y) {
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    SendMessageW(window, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
}

/// The wheel at a point of the window: notches away from the user are counted up.
void TurnWheelAt(HWND window, int x, int y, int notches) {
    POINT over = {x, y};
    ClientToScreen(window, &over);
    SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, notches * WHEEL_DELTA), MAKELPARAM(over.x, over.y));
}

/// The wheel over the list - dropped down.
void TurnWheel(HWND window, int notches) { TurnWheelAt(window, kListLeft + 120, kListTop + 40, notches); }

/// The point of LEVEL's bar that stands for a step: the middle of its part of the bar, cut into 53.
int LevelX(int step) { return kLevelLeft + (step * kLevelWidth + kLevelWidth / 2) / kLevelSteps; }

/// The window's own text: the patch it shows, as LabelOf writes it.
std::string ShownName(HWND window) {
    wchar_t text[200] = {};
    GetWindowTextW(window, text, 200);
    std::string narrow;
    for (const wchar_t* at = text; *at != 0; ++at) {
        narrow.push_back(*at < 128 ? static_cast<char>(*at) : '?');
    }
    return narrow;
}

/// Is the pixel at (x, y) of a picture exactly `colour`?
bool PixelIs(const Picture& picture, int x, int y, COLORREF colour) {
    if (x < 0 || y < 0 || x >= picture.width || y >= picture.height || picture.rgb.empty()) {
        return false;
    }
    const std::uint8_t* pixel = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
    return pixel[0] == GetRValue(colour) && pixel[1] == GetGValue(colour) && pixel[2] == GetBValue(colour);
}

/// Is the About card shown? Its accent band along the top of a 540 x 412 card in the middle of the window: one
/// colour all along, unlike the card's paper just below it.
bool AboutShown(const Picture& picture) {
    const int left = (picture.width - 540) / 2, top = (picture.height - 412) / 2 + 2;
    const auto at = [&](int x, int y) {
        const std::uint8_t* pixel = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
        return RGB(pixel[0], pixel[1], pixel[2]);
    };
    if (picture.rgb.empty() || left < 0 || top < 0) {
        return false;
    }
    const COLORREF band = at(left + 20, top);
    for (int x = left + 20; x < left + 520; x += 50) {
        if (at(x, top) != band) {
            return false;
        }
    }
    return at(left + 270, top + 30) != band && at(left + 270, top - 6) != band;
}

/// Is the list dropped down? Its grey frame, just outside its left edge, from its top to its bottom - in a window drawn
/// at `zoom`.
bool ListShown(const Picture& picture, float zoom = 1.0f) {
    const auto at = [zoom](int at_100) { return static_cast<int>(static_cast<float>(at_100) * zoom + 0.5f); };
    for (int y = at(kListTop); y < at(kListTop) + kRowsShown * at(kRowHeight); ++y) {
        if (!PixelIs(picture, at(kListLeft) - 1, y, kHeldGrey)) {
            return false;
        }
    }
    return true;
}

/// The row of the open list that is marked - the one with the bar at its left edge, in the blue of the patches'
/// numbers - or -1 when there is none or more than one.
int MarkedRow(const Picture& picture) {
    int marked = -1, count = 0;
    for (int row = 0; row < kRowsShown; ++row) {
        if (PixelIs(picture, kListLeft + 1, kListTop + row * kRowHeight + kRowHeight / 2, kLevelBlue)) {
            marked = row;
            ++count;
        }
    }
    return count == 1 ? marked : -1;
}

/// A part of a picture, from (left, top) up to (right, bottom).
Picture PartOf(const Picture& picture, int left, int top, int right, int bottom) {
    Picture part;
    if (picture.rgb.empty() || right > picture.width || bottom > picture.height) {
        return part;
    }
    part.width = right - left;
    part.height = bottom - top;
    for (int y = top; y < bottom; ++y) {
        const std::uint8_t* row = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + left) * 3;
        part.rgb.insert(part.rgb.end(), row, row + static_cast<std::size_t>(part.width) * 3);
    }
    return part;
}

/// Does LEVEL's bar show `step`? Read off its lowest row but one, below the text written on it: `ink` as far as the
/// step reaches (the bar cut into 53 parts, the step's own included) - the level's blue; a grey while the bar is
/// held, another while the effect is bypassed -, the white mark of 0 dB, and the list's paper beyond.
bool LevelBarShows(const Picture& picture, int step, COLORREF ink = kLevelBlue) {
    const int y = kLevelTop + kLevelHeight - 2;
    if (picture.width < kLevelLeft + kLevelWidth || picture.height <= y || picture.rgb.empty()) {
        return false;
    }
    const int reach = kLevelLeft + (step + 1) * kLevelWidth / kLevelSteps;
    const int zero = kLevelLeft + (kLevelZeroStep + 1) * kLevelWidth / kLevelSteps;
    for (int x = kLevelLeft + 1; x < kLevelLeft + kLevelWidth - 1; ++x) {
        const COLORREF wanted = x == zero - 1 || x == zero ? RGB(216, 216, 216) : (x < reach ? ink : RGB(28, 28, 34));
        if (!PixelIs(picture, x, y, wanted)) {
            return false;
        }
    }
    return true;
}

/// The largest difference between two pictures in any colour of any pixel; 256 when they are not of one size.
int Apart(const Picture& one, const Picture& other) {
    if (one.width != other.width || one.height != other.height || one.rgb.size() != other.rgb.size()) {
        return 256;
    }
    int apart = 0;
    for (std::size_t at = 0; at < one.rgb.size(); ++at) {
        const int by = one.rgb[at] > other.rgb[at] ? one.rgb[at] - other.rgb[at] : other.rgb[at] - one.rgb[at];
        apart = by > apart ? by : apart;
    }
    return apart;
}

// Exercise the persisted v1 layout with all of the existing pixel/gesture tests below.
bool LoadCompact(Steinberg_Vst_IEditController* controller) {
    Stream old;
    old.bytes = {'U','D','M','V',1,0,0,0,0,0,128,63};
    return controller->lpVtbl->setState(controller, old.AsStream()) == Steinberg_kResultOk;
}

// The processor and the editor see the same real samples, including when a host recycles input buffers.
// A 10 ms tap feeds a 20 ms tap. The latter must keep both its own arrival and the 30 ms echo
// sent by the first, even when neither the dry signal nor the first tap is audible on the mix bus.
void CheckSolo(Module& module, HostContext& host, const Paths& paths) {
    Instance plugin;
    Handler handler;
    auto patch = ud::BlankPatch();
    patch.band[0].on = patch.band[1].on = true;
    patch.band[0].time_ms = 10.0f;
    patch.band[1].time_ms = 20.0f;
    patch.band[0].pan = -10.0f;
    patch.band[1].pan = 10.0f;
    patch.band[1].connect = 1;
    const auto bytes = StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, patch}});
    if (!plugin.Make(module, host, &handler) || !plugin.RecallState(bytes) || !plugin.Start(48000)) {
        Report(false, "Solo: start");
        return;
    }
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    HWND child = nullptr;
    if (view && frame.window) {
        void* object = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &object) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(object);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->attached(view, frame.window, "HWND");
        child = GetWindow(frame.window, GW_CHILD);
    }
    const auto close = [&]() {
        if (view) {
            if (child) {
                view->lpVtbl->removed(view);
            }
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!child) {
        Report(false, "Solo: create view");
        close();
        return;
    }
    Pump(80);
    const auto original = plugin.State();
    const int calls = handler.performed;
    bool played = true;
    const auto response = [&](bool offline = false) {
        Stereo out;
        out.Resize(3072);
        float signal[512] = {};
        for (int block = 0; block < 6; ++block) {
            signal[0] = block == 1 ? 0.125f : 0.0f;
            played = played && plugin.Play(signal, signal, out.left.data() + block * 512, out.right.data() + block * 512,
                                            512, nullptr, nullptr, nullptr, offline) == Steinberg_kResultOk;
        }
        return out;
    };
    const auto impulse = [](const Stereo& signal, int delay_ms) {
        const int index = 512 + delay_ms * 48;
        return std::fabs(signal.left[index]) + std::fabs(signal.right[index]);
    };
    const auto full = response();
    ClickAt(child, 366, 301);                        // second solo button
    const auto second = response();
    Report(played && impulse(full, 0) > 0 && impulse(full, 10) > 0 && impulse(second, 0) == 0 && impulse(second, 10) == 0
           && impulse(second, 20) == impulse(full, 20) && impulse(second, 20) > 0 && impulse(second, 30) > 0
           && impulse(second, 30) == impulse(full, 30) && original == plugin.State() && calls == handler.performed,
           "Solo: dry and tap 1 muted, tap 2 and its CONNECT echo preserved (20,30 ms), no preset or automation edits");
    const bool offline_ok = Compare(full, response(true)).samples == 0;
    const bool resumed = Compare(second, response()).samples == 0;
    Report(offline_ok && resumed, "Solo: offline render keeps normal mix, audition resumes in real time");
    const auto shift = [&](int x) {
        SendMessageW(child, WM_LBUTTONDOWN, MK_SHIFT | MK_LBUTTON, MAKELPARAM(x,301));
        SendMessageW(child, WM_LBUTTONUP, MK_SHIFT, MAKELPARAM(x,301));
    };
    shift(246);
    const auto both = response();
    shift(366);
    const auto first = response();
    ClickAt(child, 486, 301);                         // tap 3 is off
    const bool disabled = Compare(first, response()).samples == 0;
    ClickAt(child, 246, 301);
    Report(impulse(both, 0) == 0 && impulse(both, 10) > 0 && impulse(both, 20) > 0 && impulse(both, 30) > 0
           && impulse(first, 10) > 0 && impulse(first, 20) == 0 && disabled && Compare(full, response()).samples == 0,
           "Solo: Shift adds/removes taps, disabled tap ignored, repeated click restores the original mix");
    ClickAt(child, 246, 301);
    ClickAt(child, 366, 301);
    const bool exclusive = Compare(second, response()).samples == 0;
    const auto hover_clear = [&](int y, bool wait) {
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(60, y));
        if (wait) {
            Sleep(400);
            SendMessageW(child, WM_TIMER, 1, 0);
        }
        return PictureOf(child, false);
    };
    const auto has_tip = [](const Picture& picture) {
        const bool wide = picture.width == 1120;
        return PixelIs(picture, wide ? 21 : 17, wide ? 260 : 250, RGB(255,196,99));
    };
    const auto leave_clear = [&]() {
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    };
    const bool delayed = !has_tip(hover_clear(300, false));
    const Picture tip = hover_clear(300, true);
    png::WriteRgb(paths.folder + "\\clear_solo_tip.png", tip.rgb.data(), tip.width, tip.height);
    leave_clear();
    const bool hidden = !has_tip(PictureOf(child, false));
    ClickAt(child, 1040, 30);
    const Picture menu = PictureOf(child, false);
    png::WriteRgb(paths.folder + "\\tip_menu.png", menu.rgb.data(), menu.width, menu.height);
    ClickAt(child, 1040, 195);                       // View > Show tooltips, off (under a rule from 0.4.2)
    Stream off;
    controller->lpVtbl->getState(controller, off.AsStream());
    const bool disabled_tips = off.bytes.size() == 60 && TakeNumber(off.bytes.data() + 20) == 0
        && !has_tip(hover_clear(300, true));
    leave_clear();
    Report(delayed && has_tip(tip) && hidden && disabled_tips, "Tooltip: Clear Solo delay, leave and View toggle in Wide");
    DoubleClickAt(child, 1040, 30);
    const bool compact_off = !has_tip(hover_clear(285, true));
    leave_clear();
    ClickAt(child, kViewButtonX, kTopMiddle);
    ClickAt(child, 560, 161);                         // View > Show tooltips, on
    const bool compact_on = has_tip(hover_clear(285, true));
    leave_clear();
    DoubleClickAt(child, kViewButtonX, kTopMiddle);
    off.at = 0;
    const bool read_off = controller->lpVtbl->setState(controller, off.AsStream()) == Steinberg_kResultOk;
    const bool reload_off = !has_tip(hover_clear(300, true));
    leave_clear();
    Stream legacy;
    legacy.bytes = off.bytes;
    legacy.bytes.resize(20);
    legacy.bytes[4] = 2;
    const bool old_ok = controller->lpVtbl->setState(controller, legacy.AsStream()) == Steinberg_kResultOk;
    const bool old_tips = has_tip(hover_clear(300, true));
    leave_clear();
    Report(compact_off && compact_on && read_off && reload_off && old_ok && old_tips && plugin.State() == original,
           "Tooltip: Compact toggle, disabled state restored, v2 defaults to enabled, patch untouched");
    DoubleClickAt(child, 1040, 30);
    const bool compact = Compare(second, response()).samples == 0;
    ClickAt(child, 275, 285);                        // disabled tap in Compact
    ClickAt(child, 142, 285);                        // first tap in Compact
    const bool switched = Compare(first, response()).samples == 0;
    const bool escaped = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue;
    const bool restored = Compare(full, response()).samples == 0;
    DoubleClickAt(child, kViewButtonX, kTopMiddle);
    ClickAt(child, 366, 301);
    ClickAt(child, 60, 300);                         // Clear Solo
    Report(exclusive && compact && switched && escaped && restored && Compare(full, response()).samples == 0,
           "Solo: normal click replaces selection, switching layouts retains it, Esc and Clear Solo restore mix");
    ClickAt(child, 366, 301);
    ClickAt(child, 310, 301);                        // select without turning off or ending Solo
    const bool selection_keeps_solo = PixelIs(PictureOf(child, false), 358, 300, RGB(255,196,99));
    DoubleClickAt(child, 310, 301);
    DoubleClickAt(child, 310, 301);
    const bool off_resets = Compare(full, response()).samples == 0;
    ClickAt(child, 366, 301);
    const bool reload = plugin.RecallState(bytes);
    const auto after_reload = PictureOf(child, false);
    const bool cleared = !PixelIs(after_reload, 358, 300, RGB(255,196,99));
    Report(selection_keeps_solo && off_resets && reload && cleared, "Solo: switching off last monitored tap or recalling state clears selection");
    plugin.Stop();
    const bool started = plugin.Recall(PlaceOfName("611")) && plugin.Start(48000);
    if (started) {
        Pump(100);
        ClickAt(child, 486, 301);
        float in[512], l[512], r[512];
        for (int b = 0; b < 22; ++b) {
            for (int n = 0; n < 512; ++n) {
                in[n] = 0.37f * static_cast<float>(std::sin((b * 512 + n) * 0.031));
            }
            plugin.Play(in, in, l, r, 512);
        }
        SendMessageW(child, WM_TIMER, 1, 0);
        const Picture shot = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\solo.png", shot.rgb.data(), shot.width, shot.height);
        const bool gold = PixelIs(shot, 478, 300, RGB(255,196,99));
        view->lpVtbl->removed(view);
        child = nullptr;
        view->lpVtbl->attached(view, frame.window, "HWND");
        child = GetWindow(frame.window, GW_CHILD);
        Report(gold && child && !PixelIs(PictureOf(child, false), 478, 300, RGB(255,196,99)),
               "Solo: active S is visible in Wide and is cleared on closing the editor");
    } else {
        Report(false, "Solo: restart on 611");
    }
    close();
}

void CheckMeters(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    const int patch = PlaceOfName("611");
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(patch, false, kLevelZeroStep - 12) || !plugin.Start(48000)) {
        Report(false, "Meters: start");
        return;
    }
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    void* object = nullptr;
    if (!view || !frame.window || view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &object) != Steinberg_kResultOk) {
        Report(false, "Meters: attach");
        close();
        return;
    }
    auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(object);
    dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
    dpi->lpVtbl->release(dpi);
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    if (!child) {
        Report(false, "Meters: no child window");
        close();
        return;
    }
    Pump(80);
    ClickAt(child, 392, 326);
    const auto snap = [&](const char* name) {
        SendMessageW(child, WM_TIMER, 1, 0);
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    const auto marker = [](const Picture& pic, int y, float peak) {
        const float db = 20.0f * std::log10(peak);
        const float ratio = db < -24.0f ? (db + 60.0f) / 108.0f : (db + 39.0f) / 45.0f;
        const int x = 879 + static_cast<int>(std::lround(156.0f * ratio));
        return PixelIs(pic, x, y, RGB(227, 236, 244));
    };
    const auto initial = plugin.State();
    float left[512], right[512];
    float peak_left = 0.0f, peak_right = 0.0f;
    bool played = true;
    for (int block = 0; block < 8; ++block) {
        for (int i = 0; i < 512; ++i) {
            const double phase = static_cast<double>(block * 512 + i) * 0.041;
            left[i] = 0.72f * static_cast<float>(std::sin(phase));
            right[i] = 0.27f * static_cast<float>(std::sin(phase * 1.37));
        }
        played = played && plugin.Play(left, right, left, right, 512) == Steinberg_kResultOk;
        for (int i = 0; i < 512; ++i) {
            peak_left = std::fmax(peak_left, std::fabs(left[i]));
            peak_right = std::fmax(peak_right, std::fabs(right[i]));
        }
    }
    const Picture active = snap("meters.png");
    Report(played && marker(active, 211, 0.72f) && marker(active, 220, 0.27f)
           && marker(active, 245, peak_left) && marker(active, 254, peak_right)
           && plugin.State() == initial, "Meters: real input L/R before in-place writes; output L/R after -6 dB gain, no patch changes");
    DoubleClickAt(child, 1040, 30);
    const Picture small = snap("meters_compact.png");
    const COLORREF mint = RGB(106, 241, 207);
    Report(small.width == 628 && PixelIs(small, 414, 240, mint) && PixelIs(small, 414, 259, mint),
           "Meters: active input and output retained in Compact");
    DoubleClickAt(child, kViewButtonX, kTopMiddle);
    plugin.Stop();
    played = plugin.Recall(patch, true) && plugin.Start(48000);
    for (int i = 0; i < 512; ++i) {
        left[i] = right[i] = 0.0f;
    }
    left[4] = -1.1f;
    right[410] = 0.5f;
    played = played && plugin.Play(left, right, left, right, 512) == Steinberg_kResultOk;
    left[4] = right[410] = 0.0f;
    played = played && plugin.Play(left, right, left, right, 512) == Steinberg_kResultOk;
    const Picture bypassed = snap("meters_over.png");
    const COLORREF red = RGB(255, 103, 99);
    Report(played && PixelIs(bypassed, 1040, 211, red) && PixelIs(bypassed, 1040, 245, red)
           && !PixelIs(bypassed, 1040, 220, red) && !PixelIs(bypassed, 1040, 254, red)
           && marker(bypassed, 220, 0.5f) && marker(bypassed, 254, 0.5f),
           "Meters: bypass, one negative overload and a later quiet block between paints; independent channels");
    Pump(220);
    const Picture held = PictureOf(child, true);
    Report(PixelIs(held, 1040, 211, red) && marker(held, 254, 0.5f), "Meters: peak hold and screen repaint");
    Pump(3450);
    const Picture quiet = snap("meters_idle.png");
    const COLORREF empty = RGB(52,68,81);
    Report(PixelIs(quiet, 884, 211, empty) && PixelIs(quiet, 884, 220, empty) && PixelIs(quiet, 884, 245, empty)
           && PixelIs(quiet, 884, 254, empty) && !PixelIs(quiet, 1040, 211, red),
           "Meters: decay to silence and reset overload even when the host stops callbacks");
    close();
}

void CheckFlow(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Flow: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Flow: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto sized = [&](int width, int height) {
        Steinberg_ViewRect size = {};
        RECT rect = {};
        return GetClientRect(child, &rect) && rect.right == width && rect.bottom == height
            && view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk && size.right == width && size.bottom == height;
    };
    if (!child || !sized(1120, 700)) {
        Report(false, "Flow: default view size 1120 x 700");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    Pump(100);
    const auto initial = plugin.State();
    ClickAt(child, 392, 326);                        // TIME of tap 3
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 141);                        // fourth item: Modern
    Instance reference;
    if (!reference.Make(module, host, nullptr) || !reference.Recall(PlaceOfName("611")) || !reference.Start(48000.0)) {
        Report(false, "Flow: reference instance");
        reference.Free();
        close();
        return;
    }
    const auto plot = [&]() { return PartOf(PictureOf(child, false), 73, 137, 712, 458); };
    const auto toggle = [&]() {
        ClickAt(child, 1040, 30);
        ClickAt(child, 1040, 323);                    // Animate signal flow, above its sliders
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    };
    const auto tick = [&]() { SendMessageW(child, WM_TIMER, 1, 0); };
    const auto idle = plot();
    bool identical = true;
    int sample = 0;
    const auto feed = [&](bool tone) {
        float input[480] = {}, l[480], r[480], expected_l[480], expected_r[480];
        for (int block = 0; block < 4; ++block) {
            for (auto& value : input) {
                value = tone ? static_cast<float>(0.38 * std::sin(sample * 0.031)) : 0.0f;
                ++sample;
            }
            const auto a = plugin.Play(input, input, l, r, 480);
            const auto b = reference.Play(input, input, expected_l, expected_r, 480);
            identical = identical && a == Steinberg_kResultOk && a == b && !std::memcmp(l, expected_l, sizeof(l))
                        && !std::memcmp(r, expected_r, sizeof(r));
        }
        tick();
    };
    feed(false);
    const bool quiet = idle.Same(plot());
    ClickAt(child, 1040, 30);
    save("flow_menu.png");
    ClickAt(child, 735, 30);
    const bool capture = GetEnvironmentVariableW(L"MULTITAP_CAPTURE_FLOW", nullptr, 0) > 0;
    const ULONGLONG start = GetTickCount64();
    Picture first, second;
    for (int frame_id = 0; frame_id < (capture ? 65 : 12); ++frame_id) {
        const ULONGLONG due = start + 40 * frame_id, now = GetTickCount64();
        if (now < due) {
            Sleep(static_cast<DWORD>(due - now));
        }
        feed(true);
        if (frame_id == 4) {
            first = plot();
        }
        if (frame_id == 10) {
            save("flow_live.png");
            second = plot();
        }
        if (capture) {
            char name[40];
            std::snprintf(name, sizeof(name), "flow_%03d.png", frame_id);
            save(name);
        }
    }
    Report(quiet && !first.Same(idle) && !first.Same(second), "Flow: still in silence, moving on a live signal");
    Report(identical && plugin.State() == initial, "Flow: wet and dry output bit-identical to a headless instance, patch untouched");
    // Work in the real Modern menu with live pulses. The plot ends to the left of the controls.
    const auto settings_are = [&](unsigned speed, unsigned brightness) {
        Stream saved;
        controller->lpVtbl->getState(controller, saved.AsStream());
        return saved.bytes.size() == 60 && TakeNumber(saved.bytes.data() + 4) == 9
            && TakeNumber(saved.bytes.data() + 44) == speed && TakeNumber(saved.bytes.data() + 48) == brightness;
    };
    ClickAt(child, 1040, 30);
    const bool defaults = settings_are(100, 100);
    DragFrom(child, 986, 372, 1036, 372);
    ClickAt(child, 1036, 426);
    const bool controls = settings_are(150, 150) && GetCapture() != child;
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    save("motion_settings.png");
    TurnWheelAt(child, 974, 372, -1);
    DragFrom(child, 1036, 426, 1086, 426, MK_SHIFT);
    const bool fine = settings_are(145, 160);
    DragFrom(child, 1031, 372, 800, 372);
    DragFrom(child, 1046, 426, 1190, 426);
    const bool limits = settings_are(25, 200);
    feed(true);
    Sleep(100);
    feed(true);
    const auto energy = [&](const Picture& pic) {
        unsigned long long sum = 0;
        if (pic.rgb.size() == idle.rgb.size()) {
            for (std::size_t i = 0; i < pic.rgb.size(); ++i) {
                sum += std::abs(static_cast<int>(pic.rgb[i]) - static_cast<int>(idle.rgb[i]));
            }
        }
        return sum;
    };
    const auto bright = energy(plot());
    ClickAt(child, 886, 426);
    const auto dim = energy(plot());
    const bool brightness = settings_are(25, 10) && bright > dim && dim > 0;
    ClickAt(child, 1086, 372);
    const bool high = settings_are(200, 10);
    DoubleClickAt(child, 944, 372);
    DoubleClickAt(child, 1036, 426);
    const bool reset = settings_are(100, 100);
    Report(defaults && controls && fine && limits && high && reset && brightness && identical && initial == plugin.State(),
           "Motion: defaults %d, click/drag %d, wheel/Shift %d, limits %d/%d, reset %d, live brightness %d (%llu > %llu)",
           defaults, controls, fine, limits, high, reset, brightness, bright, dim);
    ClickAt(child, 1011, 372);
    ClickAt(child, 1026, 426);
    Stream custom;
    controller->lpVtbl->getState(controller, custom.AsStream());
    auto* prefs_controller = reference.controller;
    custom.at = 0;
    bool round_trip = settings_are(125,140) && prefs_controller->lpVtbl->setState(prefs_controller, custom.AsStream()) == Steinberg_kResultOk;
    Stream roundtrip, invalid, unchanged, old, upgraded_motion;
    prefs_controller->lpVtbl->getState(prefs_controller, roundtrip.AsStream());
    invalid.bytes = old.bytes = custom.bytes;
    invalid.bytes[48] = 201;
    round_trip = round_trip && custom.bytes == roundtrip.bytes
        && prefs_controller->lpVtbl->setState(prefs_controller, invalid.AsStream()) != Steinberg_kResultOk;
    prefs_controller->lpVtbl->getState(prefs_controller, unchanged.AsStream());
    old.bytes.resize(44);
    old.bytes[4] = 6;
    old.bytes[40] = 0;
    const bool old_loaded = prefs_controller->lpVtbl->setState(prefs_controller, old.AsStream()) == Steinberg_kResultOk;
    prefs_controller->lpVtbl->getState(prefs_controller, upgraded_motion.AsStream());
    Report(round_trip && unchanged.bytes == custom.bytes && old_loaded && upgraded_motion.bytes.size() == 60
           && TakeNumber(upgraded_motion.bytes.data() + 40) == 0 && TakeNumber(upgraded_motion.bytes.data() + 44) == 100
           && TakeNumber(upgraded_motion.bytes.data() + 48) == 100, "Motion: v9 preferences, reject bad brightness, v6 off and defaults");
    ClickAt(child, 735, 30);
    toggle();
    feed(true);
    const bool stopped = idle.Same(plot());
    ClickAt(child, 1040, 30);
    ClickAt(child, 886, 372);
    TurnWheelAt(child, 1040, 426, -2);
    save("motion_off.png");
    Report(settings_are(125,140) && initial == plugin.State(), "Motion: disabled controls leave preferences and audio alone");
    ClickAt(child, 735, 30);
    Stream disabled;
    controller->lpVtbl->getState(controller, disabled.AsStream());
    bool prefs = disabled.bytes.size() == 60 && TakeNumber(disabled.bytes.data() + 40) == 0;
    auto* other = reference.controller;
    disabled.at = 0;
    prefs = prefs && other->lpVtbl->setState(other, disabled.AsStream()) == Steinberg_kResultOk;
    Stream restored, legacy, upgraded;
    other->lpVtbl->getState(other, restored.AsStream());
    legacy.bytes = disabled.bytes;
    legacy.bytes.resize(40);
    legacy.bytes[4] = 5;
    prefs = prefs && restored.bytes == disabled.bytes && other->lpVtbl->setState(other, legacy.AsStream()) == Steinberg_kResultOk;
    other->lpVtbl->getState(other, upgraded.AsStream());
    prefs = prefs && upgraded.bytes.size() == 60 && TakeNumber(upgraded.bytes.data() + 40) == 1;
    toggle();
    feed(true);
    Sleep(120);
    feed(true);
    Report(stopped && prefs && !idle.Same(plot()) && settings_are(125,140) && initial == plugin.State(), "Flow: menu off %d, persisted setting %d, v5 default, resume", stopped, prefs);
    Sleep(1150);
    tick();
    const bool settled = idle.Same(plot());
    plugin.Stop();
    bool bypass = plugin.Recall(PlaceOfName("611"), true) && plugin.Start(48000.0);
    float tone[480], left[480], right[480];
    for (auto& value : tone) {
        value = 0.32f;
    }
    for (int i = 0; i < 12; ++i) {
        plugin.Play(tone, tone, left, right, 480);
        tick();
    }
    bypass = bypass && idle.Same(plot());
    Report(settled && bypass, "Flow: no retained motion after host stop %d or during bypass %d", settled, bypass);
    reference.Stop();
    reference.Free();
    close();
}

void CheckModern(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Modern: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Modern: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto sized = [&](int width, int height) {
        Steinberg_ViewRect size = {};
        RECT rect = {};
        return GetClientRect(child, &rect) && rect.right == width && rect.bottom == height
            && view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk && size.right == width && size.bottom == height;
    };
    if (!child || !sized(1120, 700)) {
        Report(false, "Modern: default view size 1120 x 700");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    Pump(100);
    const auto initial = plugin.State();
    ClickAt(child, 392, 326);                        // TIME of tap 3
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 141);                        // fourth item: Modern
    const COLORREF coral = RGB(255,147,107), gold = RGB(255,196,99);
    const auto picked = [&](int band) { return PixelIs(PictureOf(child, false), 762 + 42 * band, 126, coral); };
    const bool modern = picked(2);
    Report(modern && initial == plugin.State(), "Modern: Wide -> Modern retains tap 3 and audio state");
    if (!modern) {
        save("modern_error.png");
        close();
        return;
    }
    const auto play = [&]() {
        float in[512], left[512], right[512];
        for (int b = 0; b < 26; ++b) {
            for (int n = 0; n < 512; ++n) {
                in[n] = 0.37f * static_cast<float>(std::sin((b * 512 + n) * 0.031));
            }
            plugin.Play(in, in, left, right, 512);
        }
        SendMessageW(child, WM_TIMER, 1, 0);
    };
    play();
    const auto live = save("modern.png");
    {
        const auto before_about = plugin.State();
        ClickAt(child, 80, 30);                   // the wordmark
        const bool shown = AboutShown(save("about_modern.png"));
        const bool escaped = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue
            && !AboutShown(PictureOf(child, false));
        Report(shown && escaped && plugin.State() == before_about, "Modern: About opens from the wordmark %d, Escape closes it %d", shown, escaped);
    }
    // View lists the three palettes under PALETTE, each chosen directly (0.4.2): Mint, Sunset, Atavachron at 245, 269, 293.
    const auto pick_palette = [&](int theme) {
        ClickAt(child, 1040, 30);
        ClickAt(child, 1010, 245 + 24 * theme);
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    };
    const auto same_colour = [](const Picture& pic, int x, int y, int other_x, int other_y) {
        const std::uint8_t* a = pic.rgb.data() + (static_cast<std::size_t>(y) * pic.width + x) * 3;
        const std::uint8_t* b = pic.rgb.data() + (static_cast<std::size_t>(other_y) * pic.width + other_x) * 3;
        return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
    };
    pick_palette(2);
    Stream cover;
    controller->lpVtbl->getState(controller, cover.AsStream());
    play();
    const Picture cover_look = save("modern_atavachron.png");
    const bool album_palette = cover.bytes.size() == 60 && TakeNumber(cover.bytes.data() + 56) == 2
        && PixelIs(cover_look, 846, 126, RGB(226,74,59));
    // The palette in use is marked like the layout in use (Modern, 141); the other two are not.
    ClickAt(child, 1040, 30);
    const Picture menu_look = save("view_menu_modern.png");
    const bool marked = same_colour(menu_look, 1090, 293, 1090, 141) && !same_colour(menu_look, 1090, 293, 1090, 245)
        && same_colour(menu_look, 1090, 245, 1090, 269);
    ClickAt(child, 1040, 461);                     // About Atavachron..., the last item, under the sliders
    const bool about_last = AboutShown(PictureOf(child, false));
    view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
    pick_palette(0);
    Stream classic;
    controller->lpVtbl->getState(controller, classic.AsStream());
    const bool old_palette = classic.bytes.size() == 60 && TakeNumber(classic.bytes.data() + 56) == 0 &&
        PixelIs(PictureOf(child, false), 846, 126, RGB(106,241,207));
    pick_palette(0);                               // choosing the palette in use changes nothing
    Stream again;
    controller->lpVtbl->getState(controller, again.AsStream());
    pick_palette(1);
    Stream sunset;
    controller->lpVtbl->getState(controller, sunset.AsStream());
    Report(album_palette && marked && about_last && old_palette && again.bytes == classic.bytes && picked(2) &&
           sunset.bytes.size() == 60 && TakeNumber(sunset.bytes.data() + 56) == 1 && plugin.State() == initial,
           "View menu: palettes chosen directly - Atavachron %d marked %d, About last %d, mint %d, sunset; selection and processor state preserved",
           album_palette, marked, about_last, old_palette);
    Report(PixelIs(live, 900, 624, coral) && PixelIs(live, 900, 633, coral) && PixelIs(live, 900, 658, coral)
           && PixelIs(live, 900, 667, coral), "Modern: stereo input and output");
    int count = 0;
    for (int i = 0; i < 8; ++i) {
        ClickAt(child, 774 + 42 * i, 132);
        count += picked(i) ? 1 : 0;
    }
    ClickAt(child, 157, 279);                        // tap 3 on the map
    Report(count == 8 && picked(2) && initial == plugin.State(), "Modern: %d/8 selectors and node pick, patch untouched", count);
    ClickAt(child, 963, 90);
    ClickAt(child, 928, 435);
    play();
    const auto listening = save("modern_solo.png");
    const bool solo = PixelIs(listening, 942, 85, gold);
    ClickAt(child, 897, 132);
    SendMessageW(child, WM_LBUTTONDOWN, MK_SHIFT | MK_LBUTTON, MAKELPARAM(963,90));
    SendMessageW(child, WM_LBUTTONUP, MK_SHIFT, MAKELPARAM(963,90));
    const auto two = PictureOf(child, false);
    const bool pair = PixelIs(two, 855, 147, gold) && PixelIs(two, 897, 147, gold);
    DoubleClickAt(child, 1040, 30);
    const bool wide = PixelIs(PictureOf(child, false), 478, 300, gold);
    DoubleClickAt(child, 1040, 30);
    const bool back = picked(3);
    ClickAt(child, 453, 93);
    const bool cleared = !PixelIs(PictureOf(child, false), 942, 85, gold);
    Report(solo && pair && wide && back && cleared && plugin.State() == initial,
           "Modern: Solo %d, Shift %d, Wide %d, return %d, Clear %d", solo,pair,wide,back,cleared);
    ClickAt(child, 858, 132);
    const auto tips = [&]() {
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(574,90));
        Sleep(400);
        SendMessageW(child, WM_TIMER, 1, 0);
        const bool shown = PixelIs(PictureOf(child, false), 525, 48, gold);
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
        return shown;
    };
    const bool has_tip = tips();
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 195);
    const bool hidden = !tips();
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 195);
    Report(has_tip && hidden, "Modern: delayed tooltip %d and global suppression %d", has_tip, hidden);
    int hot = 0;
    const auto hover = [&](int x, int y) {
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        hot += PixelIs(PictureOf(child, false), x, y, RGB(68,52,71)) ? 1 : 0;
    };
    for (int y : {172,248,304,360}) {
        hover(762, y);
    }
    hover(932,172);
    for (int page = 0; page < 3; ++page) {
        ClickAt(child, 806 + 112 * page, 435);
        for (int i = 0; i < (page ? 4 : 2); ++i) {
            hover(762 + 170 * (i % 2), 467 + 54 * (i / 2));
        }
    }
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    save("modern_routing.png");
    Report(hot == 15 && initial == plugin.State(), "Modern: %d/15 fields on inspector pages without patch changes", hot);
    DoubleClickAt(child, 828, 194);
    const bool notes = PixelIs(PictureOf(child, false), 600, 70, RGB(37,34,53));
    ClickAt(child, 420, 580);
    ClickAt(child, 671, 93);
    const bool fit = PixelIs(PictureOf(child, false), 641, 84, RGB(99,51,59));
    ClickAt(child, 671, 93);
    Report(notes && fit && plugin.State() == initial, "Modern: note picker %d, Fit %d, state unchanged", notes, fit);
    Steinberg_ViewRect larger = {0,0,1400,875}, normal = {0,0,1120,700};
    view->lpVtbl->onSize(view, &larger);
    Stream kept;
    controller->lpVtbl->getState(controller, kept.AsStream());
    const bool prefs = kept.bytes.size() == 60 && TakeNumber(kept.bytes.data() + 24) == 3
        && TakeFloat(kept.bytes.data() + 36) == 1.25f && TakeFloat(kept.bytes.data() + 32) == 1.0f;
    DoubleClickAt(child, 1300, 38);
    const bool old_size = sized(1120, 700);
    DoubleClickAt(child, 1040, 30);
    const bool own_size = sized(1400, 875);
    view->lpVtbl->onSize(view, &normal);
    Instance fresh;
    bool recalled = fresh.Make(module, host, nullptr) && prefs;
    if (recalled) {
        kept.at = 0;
        auto* other = fresh.controller;
        recalled = other->lpVtbl->setState(other, kept.AsStream()) == Steinberg_kResultOk;
        Stream saved, legacy, truncated;
        other->lpVtbl->getState(other, saved.AsStream());
        Stream v8, invalid_theme, after;
        v8.bytes = kept.bytes;
        v8.bytes.resize(56);
        v8.bytes[4] = 8;
        invalid_theme.bytes = kept.bytes;
        invalid_theme.bytes[56] = 3;                // 2 is Atavachron's palette from 0.4.0
        bool old_theme = other->lpVtbl->setState(other, v8.AsStream()) == Steinberg_kResultOk &&
            other->lpVtbl->setState(other, invalid_theme.AsStream()) != Steinberg_kResultOk;
        other->lpVtbl->getState(other, after.AsStream());
        auto expected = kept.bytes;
        expected[56] = 0;
        Report(old_theme && after.bytes == expected, "Palette: v8 retains mint colours and all zoom settings, bad theme rejected");
        truncated.bytes = legacy.bytes = kept.bytes;
        truncated.bytes.resize(59);
        legacy.bytes.resize(36);
        legacy.bytes[4] = 4;
        legacy.bytes[24] = 2;
        recalled = recalled && saved.bytes == kept.bytes && other->lpVtbl->setState(other, truncated.AsStream()) != Steinberg_kResultOk
            && other->lpVtbl->setState(other, legacy.AsStream()) == Steinberg_kResultOk;
        Stream upgraded;
        other->lpVtbl->getState(other, upgraded.AsStream());
        recalled = recalled && upgraded.bytes.size() == 60 && TakeNumber(upgraded.bytes.data() + 24) == 2
            && TakeFloat(upgraded.bytes.data() + 36) == 1.0f;
    }
    fresh.Free();
    Report(prefs && old_size && own_size && recalled, "Modern: independent 125%% scale, v9 recall and v4 Matrix upgrade");
    const auto tap3 = [&]() {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) {
                return edit.second.band[2];
            }
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[2];
    };
    const auto before = tap3();
    DragFrom(child, 800, 279, 862, 279);
    const auto moved = tap3();
    DragFrom(child, 157, 279, 217, 279);
    const auto panned = tap3();
    Report(moved.feedback > before.feedback && panned.pan > moved.pan && panned.time_ms == before.time_ms,
           "Modern: horizontal fader and graph pan, time preserved");
    ClickAt(child, 921, 335);
    const bool level = tap3().level == 5.0f;
    DragFrom(child, 217, 279, 393, 472, MK_SHIFT);
    const bool shifted = tap3().connect == 0;
    DragFrom(child, 216, 307, 688, 336, MK_SHIFT);
    const bool restored = tap3().connect == 2;
    Report(level && shifted && restored, "Modern: click to set Level %d, Shift-drag to IN %d, reconnect %d", level,shifted,restored);
    ClickAt(child, 570, 90);
    ClickAt(child, 393, 472);                         // IN
    const bool direct = tap3().connect == 0;
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    ClickAt(child, 570, 90);
    ClickAt(child, 817, 132);                         // from tap 2
    const bool wired = tap3().connect == 2;
    ClickAt(child, 808, 543);
    const bool input = tap3().input_on != before.input_on;
    ClickAt(child, 921, 434);
    DragFrom(child, 995, 486, 995, 462);
    const bool depth = tap3().depth > before.depth;
    ClickAt(child, 810, 434);
    DragFrom(child, 800, 503, 800, 483);
    const bool filter = tap3().low_cut > before.low_cut;
    ClickAt(child, 1066, 91);
    const bool off = !tap3().on;
    ClickAt(child, 1066, 91);
    Report(direct && wired && input && depth && filter && off && tap3().on,
           "Modern: IN %d, source %d, input %d, depth %d, low cut %d, power %d", direct,wired,input,depth,filter,off);
    {
        const auto tap = [&](int band) {
            std::vector<std::pair<int, ud::Patch>> edits;
            EditedIn(plugin.State(), &edits);
            for (const auto& edit : edits) {
                if (edit.first == 611) {
                    return edit.second.band[band];
                }
            }
            return ud::kPedalPatches.patch[PlaceOfName("611")].band[band];
        };
        DoubleClickAt(child, 858, 132);                // selector 3
        const bool key_off = !tap(2).on && picked(2);
        DoubleClickAt(child, 858, 132);
        const bool key_on = tap(2).on;
        const bool tap2_was = tap(1).on;
        ClickAt(child, 570, 90);                       // Connect
        DoubleClickAt(child, 817, 132);                // source tap 2, double-clicked
        const bool source_kept = tap(2).connect == 2 && tap(1).on == tap2_was && picked(2);
        Report(key_off && key_on && source_kept,
               "Modern: selector double click off %d, on %d, Connect double click keeps source on %d",
               key_off, key_on, source_kept);
    }
    close();
}

void CheckMatrix(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Matrix: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Matrix: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto sized = [&](int width, int height) {
        Steinberg_ViewRect size = {};
        RECT rect = {};
        return GetClientRect(child, &rect) && rect.right == width && rect.bottom == height
            && view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk && size.right == width && size.bottom == height;
    };
    if (!child || !sized(1120, 700)) {
        Report(false, "Matrix: default view size 1120 x 700");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    Pump(100);
    const auto initial = plugin.State();
    ClickAt(child, 392, 326);                        // TIME of tap 3
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 117);                       // third item: Matrix
    const auto shot = PictureOf(child, false);
    const bool matrix = PixelIs(shot, 432, 88, RGB(205,67,25));
    Report(matrix && initial == plugin.State(), "Matrix: Wide -> Matrix retains tap 3 and audio state");
    if (!matrix) {
        save("matrix_error.png");
        close();
        return;
    }
    int count = 0;
    for (int row = 0; row < 15; ++row) {
        const int y = 125 + 30 * row + 6 * ((row >= 5) + (row >= 7) + (row >= 12));
        for (int col = 0; col < 8; ++col) {
            const int x = 192 + 114 * col;
            SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(x + 57, y));
            if (PixelIs(PictureOf(child, false), x + 9, y, RGB(219,236,230))) {
                ++count;
            }
        }
    }
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    Report(count == 120 && plugin.State() == initial, "Matrix: %d / 120 cell hover targets match the visible rows", count);
    const auto play = [&]() {
        float in[512], left[512], right[512];
        for (int b = 0; b < 26; ++b) {
            for (int n = 0; n < 512; ++n) {
                in[n] = 0.37f * static_cast<float>(std::sin((b * 512 + n) * 0.031));
            }
            plugin.Play(in, in, left, right, 512);
        }
        SendMessageW(child, WM_TIMER, 1, 0);
    };
    play();
    const auto live = save("matrix.png");
    {
        const auto before_about = plugin.State();
        ClickAt(child, 80, 30);                   // the wordmark
        const bool shown = AboutShown(save("about_matrix.png"));
        const bool escaped = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue
            && !AboutShown(PictureOf(child, false));
        Report(shown && escaped && plugin.State() == before_about, "Matrix: About opens from the wordmark %d, Escape closes it %d", shown, escaped);
    }
    const auto teal = RGB(31,130,114);
    Report(PixelIs(live, 900, 624, teal) && PixelIs(live, 900, 633, teal) && PixelIs(live, 900, 658, teal)
           && PixelIs(live, 900, 667, teal), "Matrix: live stereo IN and OUT in the footer");
    ClickAt(child, 516, 88);
    play();
    const auto audition = save("matrix_solo.png");
    const bool gold = PixelIs(audition, 508, 87, RGB(246,183,70));
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(60, 88));
    Sleep(400);
    SendMessageW(child, WM_TIMER, 1, 0);
    const auto tip = save("matrix_tip.png");
    const bool clear_tip = PixelIs(tip, 21, 48, RGB(255,196,99));
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    DoubleClickAt(child, 1040, 30);
    const bool wide_solo = PixelIs(PictureOf(child, false), 478, 300, RGB(255,196,99));
    DoubleClickAt(child, 1040, 30);
    ClickAt(child, 60, 88);
    const bool cleared = !PixelIs(PictureOf(child, false), 508, 87, RGB(246,183,70));
    Report(gold && clear_tip && wide_solo && cleared && initial == plugin.State(),
           "Matrix: Solo %d, tooltip %d, Solo retained on last-view toggle %d, Clear Solo %d", gold,clear_tip,wide_solo,cleared);
    ClickAt(child, 1040, 31);
    save("view_menu_matrix.png");
    ClickAt(child, 1040, 195);                       // tips off
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(1040, 31));
    Sleep(400);
    SendMessageW(child, WM_TIMER, 1, 0);
    const Picture no_tip = PictureOf(child, false);
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    ClickAt(child, 1040, 31);
    ClickAt(child, 1040, 195);
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(1040, 31));
    Sleep(400);
    SendMessageW(child, WM_TIMER, 1, 0);
    const Picture yes_tip = PictureOf(child, false);
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    Report(!PartOf(no_tip, 700, 57, 1110, 89).Same(PartOf(yes_tip, 700, 57, 1110, 89)), "Matrix: View toggles tooltips");
    Steinberg_ViewRect larger = {0, 0, 1400, 875};
    view->lpVtbl->onSize(view, &larger);
    Stream kept;
    controller->lpVtbl->getState(controller, kept.AsStream());
    const bool prefs = kept.bytes.size() == 60 && TakeNumber(kept.bytes.data() + 24) == 2
        && TakeNumber(kept.bytes.data() + 28) == 1 && TakeFloat(kept.bytes.data() + 32) == 1.25f;
    DoubleClickAt(child, 1300, 38);
    const bool old_size = sized(1120, 700);
    DoubleClickAt(child, 1040, 30);
    const bool own_size = sized(1400, 875);
    Instance fresh;
    bool recalled = fresh.Make(module,host,nullptr);
    if (recalled) {
        kept.at = 0;
        auto* other = fresh.controller;
        recalled = other->lpVtbl->setState(other, kept.AsStream()) == Steinberg_kResultOk;
        Stream returned;
        other->lpVtbl->getState(other, returned.AsStream());
        recalled = recalled && kept.bytes == returned.bytes;
        Stream legacy;
        legacy.bytes = kept.bytes;
        legacy.bytes.resize(24);
        legacy.bytes[4] = 3;
        recalled = recalled && other->lpVtbl->setState(other, legacy.AsStream()) == Steinberg_kResultOk;
        Stream upgraded;
        other->lpVtbl->getState(other, upgraded.AsStream());
        recalled = recalled && upgraded.bytes.size() == 60 && TakeNumber(upgraded.bytes.data()+24) == 1;
        fresh.Free();
    }
    Report(prefs && old_size && own_size && recalled, "Matrix: separate 125%% zoom, history and v3 project compatibility");
    Steinberg_ViewRect normal = {0, 0, 1120, 700};
    view->lpVtbl->onSize(view, &normal);
    DoubleClickAt(child, 477, 125);
    save("matrix_notes.png");
    ClickAt(child, 1000, 480);
    ClickAt(child, 915, 31);
    save("matrix_controls.png");
    ClickAt(child, 915, 31);
    ClickAt(child, 400, 31);
    save("matrix_presets.png");
    ClickAt(child, 400, 31);
    const auto tap3 = [&]() {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) {
                return edit.second.band[2];
            }
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[2];
    };
    const auto before = tap3();
    DragFrom(child, 477, 245, 477, 231);             // Feedback, not the old Tap row
    const auto after = tap3();
    ClickAt(child, 477, 563);                       // input toggle, last row
    const auto switched = tap3();
    Report(before.feedback != after.feedback && before.tap == after.tap && before.time_ms == after.time_ms
           && before.input_on != switched.input_on, "Matrix: reordered Feedback drag and bottom Input switch edit the correct fields");
    close();
}

void CheckWide(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Wide: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Wide: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto sized = [&](int width, int height) {
        Steinberg_ViewRect size = {};
        RECT rect = {};
        return GetClientRect(child, &rect) && rect.right == width && rect.bottom == height
            && view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk && size.right == width && size.bottom == height;
    };
    if (!child || !sized(1120, 700)) {
        Report(false, "Wide: default view size 1120 x 700");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    Pump(100);
    const auto initial = plugin.State();
    ClickAt(child, 392, 326);                        // TIME of tap 3
    const Picture wide = save("wide.png");
    const bool selected = PixelIs(wide, 393, 300, RGB(40,85,79));
    Report(selected && initial == plugin.State(), "Wide: real 1120 x 700 vector editor, choosing tap 3 does not change the audio state");
    {
        const bool hidden = !AboutShown(PictureOf(child, false));
        ClickAt(child, 80, 30);                       // the wordmark
        const bool by_logo = AboutShown(save("about_wide.png"));
        ClickAt(child, 392, 326);                     // a click on a value only closes the card
        const bool away = !AboutShown(PictureOf(child, false)) && plugin.State() == initial;
        ClickAt(child, 1040, 30);
        ClickAt(child, 1040, 225);                    // View > About Atavachron..., the last item
        const bool by_menu = AboutShown(PictureOf(child, false));
        const bool escaped = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue
            && !AboutShown(PictureOf(child, false));
        ClickAt(child, 80, 30);
        DoubleClickAt(child, 392, 326);               // its closing double click restores no value
        const bool twice = !AboutShown(PictureOf(child, false)) && plugin.State() == initial;
        Report(hidden && by_logo && away && by_menu && escaped && twice,
               "About: wordmark %d, click away edits nothing %d, View menu %d, Escape %d, closing double click %d",
               by_logo, away, by_menu, escaped, twice);
    }
    // Sample both margins of all rows, including the strip below S. The other
    // seven taps must remain unselected as focus moves across the matrix.
    const auto full_column = [](const Picture& pic, int selected_tap) {
        for (int tap = 0; tap < ud::kBands; ++tap) {
            const int left = 144 + 120 * tap;
            for (int row = 0; row < 15; ++row) {
                const int y = 326 + 21 * row;
                for (int x : {left + 8, left + 104, left + 115}) {
                    if (PixelIs(pic, x, y, RGB(30, 53, 57)) != (tap == selected_tap)) return false;
                }
            }
        }
        return true;
    };
    int full_columns = 0;
    for (int tap = 0; tap < ud::kBands; ++tap) {
        ClickAt(child, 194 + 120 * tap, 301);
        if (full_column(PictureOf(child, false), tap)) ++full_columns;
    }
    ClickAt(child, 606, 301); // Tap 04 Solo also selects the entire column.
    const auto solo_four = PictureOf(child, false);
    ClickAt(child, 606, 301);
    const auto normal_four = save("wide-tap04.png");
    const bool solo_column = full_column(solo_four, 3) && PixelIs(solo_four, 598, 300, RGB(255,196,99));
    const bool normal_column = full_column(normal_four, 3) && !PixelIs(normal_four, 598, 300, RGB(255,196,99));
    Report(full_columns == ud::kBands && solo_column && normal_column && initial == plugin.State(),
           "Wide: full tap selection under Solo %d/8, solo on/off %d/%d, unchanged sound", full_columns, solo_column, normal_column);
    ClickAt(child, 434, 301); // Restore tap 3 for the following tests.
    // Check the gold accent stripe at the edge of the actual in-window tooltip. Test both the
    // top and the bottom of the window, where a popup anchored on the wrong side would be clipped.
    const auto tip_at = [&](int x, int y, const char* picture) {
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        Sleep(395);
        SendMessageW(child, WM_TIMER, 1, 0);
        const Picture result = picture ? save(picture) : PictureOf(child, false);
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
        const COLORREF gold = RGB(255,196,99);
        for (int row = 5; row + 29 < result.height; ++row) {
            for (int col = 5; col < result.width - 4; ++col) {
                if (PixelIs(result, col, row, gold) && PixelIs(result, col + 2, row + 29, gold)
                    && PixelIs(result, col + 4, row + 10, RGB(25,33,42))) {
                    return true;
                }
            }
        }
        return false;
    };
    const bool navigation_tips = tip_at(165, 31, nullptr) && tip_at(195, 31, nullptr) && tip_at(350, 31, nullptr)
        && tip_at(830, 31, nullptr) && tip_at(915, 31, nullptr) && tip_at(1040, 31, "tips_view.png");
    const bool matrix_tips = tip_at(430, 300, nullptr) && tip_at(484, 300, "tips_solo.png")
        && tip_at(1086, 300, nullptr) && tip_at(444, 326, nullptr) && tip_at(1040, 662, "tips_sync.png");
    ClickAt(child, 350, 31);
    bool preset_tips = true;
    for (int x : {275, 395, 515, 635, 755}) {
        preset_tips = tip_at(x, 66, x == 395 ? "tips_presets.png" : nullptr) && preset_tips;
    }
    ClickAt(child, 350, 31);
    ClickAt(child, 915, 31);
    const bool control_tips = tip_at(1094, 720, nullptr) && tip_at(80, 800, "tips_controls.png");
    ClickAt(child, 915, 31);
    Report(navigation_tips && matrix_tips && preset_tips && control_tips && plugin.State() == initial,
           "Expert tooltips: toolbar %d, matrix and sync %d, preset actions %d, controls %d; patch unchanged",
           navigation_tips, matrix_tips, preset_tips, control_tips);
    int responsive = 0;
    for (int row = 0; row < 15; ++row) {
        for (int column = 0; column < 8; ++column) {
            const int x = 144 + column * 120, y = 326 + row * 21;
            SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(x + 60, y));
            const Picture highlighted = PictureOf(child, false);
            if (PixelIs(highlighted, x + 8, y, RGB(42,60,72))) {
                ++responsive;
            }
        }
    }
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    Report(responsive == 120 && plugin.State() == initial, "Wide: %d / 120 matrix cells react at their own coordinates without editing a patch", responsive);
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 93);                        // second item, Expert Compact
    const bool compact = sized(628, 608);
    save("compact.png");
    {
        // The selected column: warm tint over its whole height, an amber rule under its header.
        const auto column_lit = [&](const Picture& shot, int band) {
            const int left = 88 + 66 * band;
            int tinted = 0, plain = 0;
            for (int y = 300; y < 560; ++y) {
                tinted += PixelIs(shot, left + 4, y, RGB(50,43,31)) ? 1 : 0;
                plain += PixelIs(shot, left + 70, y, RGB(50,43,31)) ? 1 : 0;
            }
            return tinted > 200 && plain == 0 && PixelIs(shot, left + 30, 295, RGB(255,170,0));
        };
        const bool third = column_lit(PictureOf(child, false), 2);
        ClickAt(child, 88 + 66 * 4 + 20, 285);         // band 5 header: selects it
        const bool fifth = column_lit(PictureOf(child, false), 4);
        ClickAt(child, 88 + 66 * 2 + 20, 285);
        const bool back = column_lit(PictureOf(child, false), 2);
        Report(third && fifth && back && plugin.State() == initial,
               "Compact: selected column tint and amber rule on tap 3 %d, follows tap 5 %d, back %d", third, fifth, back);
    }
    const bool compact_tips = tip_at(kViewButtonX, kTopMiddle, "tips_compact.png") && tip_at(143, 285, nullptr) && tip_at(580, 583, nullptr);
    ClickAt(child, kViewButtonX, kTopMiddle);
    save("view_menu_compact.png");
    ClickAt(child, 560, 161);
    const bool all_off = !tip_at(kViewButtonX, kTopMiddle, nullptr) && !tip_at(143, 285, nullptr);
    ClickAt(child, kViewButtonX, kTopMiddle);
    ClickAt(child, 560, 161);
    Report(compact_tips && all_off && initial == plugin.State(), "Expert tooltips: Compact, Show tooltips off and patch unchanged");
    {
        ClickAt(child, kViewButtonX, kTopMiddle);
        ClickAt(child, 560, 187);                     // View > About Atavachron..., the last item
        const bool shown = AboutShown(save("about_compact.png"));
        ClickAt(child, 500, 590);
        Report(shown && !AboutShown(PictureOf(child, false)) && initial == plugin.State(),
               "Compact: About from the View menu %d, a click closes it", shown);
    }
    DoubleClickAt(child, kViewButtonX, kTopMiddle);
    const bool restored = sized(1120, 700) && PixelIs(PictureOf(child, false), 393, 300, RGB(40,85,79));
    frame.refuse = true;
    DoubleClickAt(child, 1040, 30);
    const bool rejected = sized(1120, 700);
    frame.refuse = false;
    Report(compact && restored && rejected && plugin.State() == initial,
           "Wide: View menu, double-click return, tap preserved, rejected resize leaves view and sound intact");
    Steinberg_ViewRect larger = {0, 0, 1400, 875};
    view->lpVtbl->onSize(view, &larger);
    const bool wide_zoom = sized(1400, 875);
    DoubleClickAt(child, 1300, 38);
    const bool compact_zoom = sized(628, 608);
    Steinberg_ViewRect small = {0, 0, 942, 912};
    view->lpVtbl->onSize(view, &small);
    DoubleClickAt(child, 889, 37);                 // View at 1.5 x: 855 to 924
    Stream kept;
    controller->lpVtbl->getState(controller, kept.AsStream());
    const bool prefs = kept.bytes.size() == 60 && TakeNumber(kept.bytes.data() + 4) == 9
        && TakeNumber(kept.bytes.data() + 20) == 1 && TakeNumber(kept.bytes.data() + 12) == 1
        && TakeFloat(kept.bytes.data() + 8) == 1.5f && TakeFloat(kept.bytes.data() + 16) == 1.25f;
    Report(wide_zoom && compact_zoom && prefs && sized(1400, 875), "Wide: separate 125%% Wide and 150%% Compact sizes in controller state");
    Instance reopened;
    bool recall_ok = reopened.Make(module, host, nullptr);
    if (recall_ok) {
        Stream stored;
        stored.bytes = kept.bytes;
        auto* other = reopened.controller;
        recall_ok = other->lpVtbl->setState(other, stored.AsStream()) == Steinberg_kResultOk;
        Stream truncated;
        truncated.bytes = kept.bytes;
        truncated.bytes.resize(16);
        recall_ok = recall_ok && other->lpVtbl->setState(other, truncated.AsStream()) != Steinberg_kResultOk;
        Stream returned;
        other->lpVtbl->getState(other, returned.AsStream());
        recall_ok = recall_ok && returned.bytes == kept.bytes;
        reopened.Free();
    }
    Report(recall_ok, "Wide: controller state recalled with both zoom values; truncated extension rejected atomically");
    Steinberg_ViewRect normal = {0,0,1120,700};
    view->lpVtbl->onSize(view, &normal);
    const auto tap3 = [&]() {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& e : edits) {
            if (e.first == 611) {
                return e.second.band[2];
            }
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[2];
    };
    const auto original = tap3();
    DragFrom(child, 444, 388, 444, 374);              // FEEDBACK of tap 3
    const auto edited = tap3();
    DragFrom(child, 158, 161, 222, 161);              // tap 3 on the map, horizontal only
    const auto moved = tap3();
    Report(original.feedback != edited.feedback && moved.feedback == edited.feedback && moved.pan > original.pan
           && moved.time_ms == original.time_ms, "Wide: drag feedback in matrix and pan in directed graph; time preserved");
    DoubleClickAt(child, 444, 326);
    save("wide_notes.png");
    ClickAt(child, 1100, 500);
    ClickAt(child, 905, 30);
    save("wide_controls.png");
    ClickAt(child, 905, 30);
    ClickAt(child, 390, 30);
    save("wide_presets.png");
    close();
}

void CheckWindow(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    const int first = PlaceOfName("533");
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(first) || !plugin.Start(48000.0)) {
        Report(false, "the window: the plug-in starts");
        return;
    }
    Audio audio;
    handler.forward_to = &audio.wanted;
    handler.forward_level_to = &audio.wanted_level;
    handler.forward_controls_to = audio.wanted_control;
    audio.Start(plugin);
    Steinberg_Vst_IEditController* controller = plugin.controller;
    const auto shown_value = [&]() { return controller->lpVtbl->getParamNormalized(controller, kPatchParameter); };
    const auto shown_level = [&]() { return controller->lpVtbl->getParamNormalized(controller, kLevelParameter); };
    const auto playing = [&](int place) {            // what the processor would write into a project now: the patch ...
        const std::vector<unsigned char> state = plugin.State();
        return state.size() >= 24 && static_cast<int>(TakeNumber(state.data() + 8)) == NumberOf(place);
    };
    const auto level_played = [&](int step) {        // ... and LEVEL
        const std::vector<unsigned char> state = plugin.State();
        return state.size() >= 24 && static_cast<long>(static_cast<std::int32_t>(TakeNumber(state.data() + 20))) == std::lround(DbOfLevel(step) * 10.0f);
    };

    LoadCompact(controller);
    Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
    if (view == nullptr) {
        Report(false, "the window: createView(\"editor\") gives a view");
        audio.Stop();
        plugin.Stop();
        plugin.Free();
        return;
    }
    void* object = nullptr;
    const bool scales = view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &object) == Steinberg_kResultOk;
    Steinberg_IPlugViewContentScaleSupport* scaling = static_cast<Steinberg_IPlugViewContentScaleSupport*>(object);
    Steinberg_ViewRect size = {};
    const bool sized = view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk && size.left == 0 && size.top == 0;
    const double scale = size.right / static_cast<double>(kViewWidth);
    const bool kinds = view->lpVtbl->isPlatformTypeSupported(view, "HWND") == Steinberg_kResultTrue
        && view->lpVtbl->isPlatformTypeSupported(view, "NSView") != Steinberg_kResultTrue
        && view->lpVtbl->canResize(view) == Steinberg_kResultTrue;
    // A size the host would give becomes one of the window's own - its proportions, 75 .. 200 % in steps of 5 %, by
    // the side that has moved further -, wherever the host puts it.
    Steinberg_ViewRect asked_size = {10, 20, 900, 700}, tiny = {0, 0, 10, 10}, huge = {0, 0, 5000, 5000}, taller = {0, 0, 628, 760};
    const auto same = [](const Steinberg_ViewRect& one, Steinberg_ViewRect other) {
        return one.left == other.left && one.top == other.top && one.right == other.right && one.bottom == other.bottom;
    };
    const bool own_sizes = view->lpVtbl->checkSizeConstraint(view, &asked_size) == Steinberg_kResultTrue
        && view->lpVtbl->checkSizeConstraint(view, &tiny) == Steinberg_kResultTrue
        && view->lpVtbl->checkSizeConstraint(view, &huge) == Steinberg_kResultTrue
        && view->lpVtbl->checkSizeConstraint(view, &taller) == Steinberg_kResultTrue
        && (size.right != kViewWidth || (same(asked_size, {10, 20, 889, 871}) && same(tiny, {0, 0, 471, 456}) && same(huge, {0, 0, 1256, 1216})
                                         && same(taller, {0, 0, 785, 760})));
    Frame frame;
    frame.window = MakeHostWindow(size.right, size.bottom);
    view->lpVtbl->setFrame(view, frame.AsFrame());
    const bool attached = view->lpVtbl->attached(view, frame.window, "HWND") == Steinberg_kResultOk;
    HWND child = GetWindow(frame.window, GW_CHILD);
    RECT child_size = {};
    if (child != nullptr) {
        GetClientRect(child, &child_size);
    }
    const bool built = attached && child != nullptr && child_size.right == size.right && child_size.bottom == size.bottom
        && GetWindow(child, GW_CHILD) == nullptr && GetFocus() != child;
    Report(scales && sized && kinds && own_sizes && built && (scale != 1.0 || size.bottom == kViewHeight),
           "the window: %d x %d at a scale of %.2f, one child of the host's window, and it does not take the keyboard; it can be resized, and a size asked for becomes one of its own (890 x 680: 140 %%, 879 x 851; 10 x 10: 75 %%; 5000 x 5000: 200 %%; only taller, 760: 125 %%)",
           size.right, size.bottom, scale);
    if (!built) {
        audio.Stop();
        plugin.Stop();
        plugin.Free();
        return;
    }
    if (scale != 1.0) {
        Note("the screen is at a scale of %.2f: the window's pixels are not looked at, only what the host is told", scale);
    }
    const bool look = scale == 1.0;

    const auto named = [&](int place) { return ShownName(child) == LabelOf(place); };
    const auto name_part = [&](const Picture& picture) { return PartOf(picture, kNameLeft, kTopTop, kNameRight, kTopBottom); };
    const auto painted_after = [&](int milliseconds) {      // what is on the screen once the window has had time to paint
        Pump(milliseconds);
        return PictureOf(frame.window, true);
    };

    // What it paints: the patch along the top - its name the window's own text -, its list closed, LEVEL at 0 dB.
    const Picture painted = painted_after(300);
    const Picture printed = PictureOf(child, false);
    png::WriteRgb(paths.folder + "\\window.png", painted.rgb.data(), painted.width, painted.height);
    Report(named(first) && (!look || (!ListShown(painted) && LevelBarShows(painted, kLevelZeroStep))) && Apart(painted, printed) <= 8,
           "painted on the screen's surface it shows 533 along the top, its list closed, LEVEL's bar at 0 dB; printed, it is the same picture but for the smoothing of letters (%d of 255 apart)",
           Apart(painted, printed));

    // The list. A click on the name drops it down, 533 marked in its middle. The wheel turned far up brings the first
    // row to the top; a click on the seventh row then is the seventh patch: the host is told (and hands the value to
    // process()), the pedal plays it, the list closes, the name is the seventh patch's.
    ClickAt(child, kNameX, kTopMiddle);
    const Picture dropped = painted_after(100);
    png::WriteRgb(paths.folder + "\\window_list.png", dropped.rgb.data(), dropped.width, dropped.height);
    const bool drops = !look || (ListShown(dropped) && MarkedRow(dropped) == kRowsShown / 2 - 1);
    TurnWheel(child, 40);
    handler.Forget();
    ClickRow(child, 6);
    const bool told = handler.begun == 1 && handler.performed == 1 && handler.ended == 1 && handler.in_order
        && handler.last_id == kPatchParameter && handler.last_value == NormalizedOf(6) && shown_value() == NormalizedOf(6);
    const Picture after_click = painted_after(500);
    png::WriteRgb(paths.folder + "\\window_clicked.png", after_click.rgb.data(), after_click.width, after_click.height);
    const bool click_shown = named(6) && (!look || !ListShown(after_click)) && playing(6);
    // Opened again it marks the seventh patch, in the seventh row - the list at its top. One notch of the wheel towards
    // the user is three rows: the fourth patch is in the top row then.
    ClickAt(child, kNameX, kTopMiddle);
    const bool marks = !look || MarkedRow(painted_after(100)) == 6;
    TurnWheel(child, -1);
    handler.Forget();
    ClickRow(child, 0);
    Pump(500);
    const bool wheel_right = handler.performed == 1 && handler.last_value == NormalizedOf(3) && named(3) && playing(3);
    // The patch that is marked, clicked again, changes nothing and tells nobody.
    ClickAt(child, kNameX, kTopMiddle);
    handler.Forget();
    ClickRow(child, 3);
    const bool quiet = handler.begun == 0 && handler.performed == 0;
    // The scroll bar: its handle dragged to the bottom brings the last patch to the last row; a click above the handle
    // moves the list a page up.
    ClickAt(child, kNameX, kTopMiddle);
    TurnWheel(child, 40);
    const int bar_x = kListLeft + kListWidth - kBarWidth / 2 - 1;
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(bar_x, kListTop + 8));
    SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(bar_x, kListTop + 8 + 400));
    SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(bar_x, kListTop + 8 + 400));
    handler.Forget();
    ClickRow(child, kRowsShown - 1);
    const bool dragged = handler.performed == 1 && handler.last_value == NormalizedOf(kPlaces - 1);
    ClickAt(child, kNameX, kTopMiddle);              // opened on the last patch: the list at its end
    ClickAt(child, bar_x, kListTop + 3);
    handler.Forget();
    ClickRow(child, 0);
    const int middle = kPlaces - 2 * kRowsShown;
    const bool paged = handler.performed == 1 && handler.last_value == NormalizedOf(middle);
    // Closed without a choice: by a click beside it - which does nothing else, not even to the switch it falls on -,
    // by Escape and by Return; closed, neither key is the window's.
    Pump(300);                                      // the processor plays the patch chosen last: a user's is always in the project
    const auto before_beside = plugin.State();
    ClickAt(child, kNameX, kTopMiddle);
    handler.Forget();
    ClickAt(child, kViewWidth / 2, 560);            // INPUT of band 4, below the list
    const bool beside = handler.performed == 0 && plugin.State() == before_beside && (!look || !ListShown(painted_after(100)));
    ClickAt(child, kNameX, kTopMiddle);
    const bool by_escape = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue && (!look || !ListShown(painted_after(100)))
        && view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) != Steinberg_kResultTrue;
    ClickAt(child, kNameX, kTopMiddle);
    const bool by_return = view->lpVtbl->onKeyDown(view, 0, kKeyReturn, 0) == Steinberg_kResultTrue && (!look || !ListShown(painted_after(100)))
        && view->lpVtbl->onKeyDown(view, 0, kKeyReturn, 0) != Steinberg_kResultTrue && handler.performed == 0;
    // The small arrows: the patch after and before, each click a gesture of its own; a double click is two steps.
    handler.Forget();
    ClickAt(child, kNextX, kTopMiddle);
    const bool next = handler.begun == 1 && handler.performed == 1 && handler.ended == 1 && handler.in_order
        && handler.last_value == NormalizedOf(middle + 1);
    ClickAt(child, kPreviousX, kTopMiddle);
    const bool previous = handler.performed == 2 && handler.last_value == NormalizedOf(middle);
    DoubleClickAt(child, kNextX, kTopMiddle);
    const bool doubled = handler.performed == 4 && handler.last_value == NormalizedOf(middle + 2);
    Pump(500);
    const bool stepped = named(middle + 2) && playing(middle + 2);
    Report(drops && told && click_shown && marks && wheel_right && quiet && dragged && paged && beside && by_escape && by_return && next && previous
               && doubled && stepped,
           "the patch: a click on its name drops its list down, the patch marked in the middle; a click on a row tells the host begin, perform, end, the pedal plays the patch, the list closes and the name shows it; the wheel moves the list by three rows, the scroll bar by its handle and by pages; a click beside it, Escape and Return close it without a choice; the small arrows step to the patch after and before, a double click two steps");

    // The keys, as the host hands them over: the arrows, the page keys, Home and End step through the patches, the
    // list open or not; anything else is left to the host. At the ends the small arrows do nothing.
    handler.Forget();
    const bool to_start = view->lpVtbl->onKeyDown(view, 0, kKeyHome, 0) == Steinberg_kResultTrue && handler.last_value == 0.0;
    view->lpVtbl->onKeyUp(view, 0, kKeyHome, 0);
    handler.Forget();
    ClickAt(child, kPreviousX, kTopMiddle);
    const bool none_before = handler.begun == 0 && handler.performed == 0;
    const bool down = view->lpVtbl->onKeyDown(view, 0, kKeyDown, 0) == Steinberg_kResultTrue && handler.performed == 1
        && handler.last_value == NormalizedOf(1);
    view->lpVtbl->onKeyUp(view, 0, kKeyDown, 0);
    handler.Forget();
    const bool not_its_keys = view->lpVtbl->onKeyDown(view, u' ', kKeySpace, 0) != Steinberg_kResultTrue
        && view->lpVtbl->onKeyDown(view, 0, kKeyDown, 1) != Steinberg_kResultTrue
        && view->lpVtbl->onKeyDown(view, u'a', 0, 0) != Steinberg_kResultTrue
        && view->lpVtbl->onKeyUp(view, u' ', kKeySpace, 0) != Steinberg_kResultTrue && handler.performed == 0;
    const bool to_end = view->lpVtbl->onKeyDown(view, 0, kKeyEnd, 0) == Steinberg_kResultTrue && handler.last_value == 1.0;
    Pump(500);
    const bool end_shown = named(kPlaces - 1) && playing(kPlaces - 1);
    handler.Forget();
    ClickAt(child, kNextX, kTopMiddle);
    const bool none_after = handler.begun == 0 && handler.performed == 0;
    const bool back_to_start = view->lpVtbl->onKeyDown(view, 0, kKeyHome, 0) == Steinberg_kResultTrue && handler.last_value == 0.0;
    const bool a_page = view->lpVtbl->onKeyDown(view, 0, kKeyPageDown, 0) == Steinberg_kResultTrue && handler.last_value == NormalizedOf(kRowsShown);
    Pump(500);
    const bool page_shown = named(kRowsShown) && playing(kRowsShown);
    // With the list open the keys move its mark, and the list stays open.
    ClickAt(child, kNameX, kTopMiddle);
    const int marked_before = look ? MarkedRow(painted_after(100)) : 0;
    const bool down_in_list = view->lpVtbl->onKeyDown(view, 0, kKeyDown, 0) == Steinberg_kResultTrue
        && handler.last_value == NormalizedOf(kRowsShown + 1);
    const Picture moved_mark = painted_after(100);
    const bool list_follows = !look || (ListShown(moved_mark) && marked_before >= 0 && MarkedRow(moved_mark) == marked_before + 1);
    view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
    view->lpVtbl->onWheel(view, 1.0f);              // where the mouse really is, is not this program's to say: it must only do no harm
    Report(to_start && none_before && down && not_its_keys && to_end && end_shown && none_after && back_to_start && a_page && page_shown
               && down_in_list && list_follows,
           "the keys the host hands over: arrow, page, Home and End step through the patches and move the mark of the open list; the space bar and every other key are left to the host; at the first patch the left arrow does nothing, at the last the right one");

    // Automation: the host moves the parameter, the name follows; the host itself is not told again. The list open and
    // turned to its end, it moves just far enough to show 222 - above the rows in sight - in its first row.
    const int automated = PlaceOfName("222");
    // The shorter browser page can already end on 222. Force an actual change before testing host-follow.
    if (automated == kRowsShown + 1) {
        view->lpVtbl->onKeyDown(view, 0, kKeyDown, 0);
        Pump(200);
    }
    ClickAt(child, kNameX, kTopMiddle);
    TurnWheel(child, -40);
    handler.Forget();
    controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(automated));
    audio.wanted.store(automated);
    const Picture automation = painted_after(500);
    png::WriteRgb(paths.folder + "\\window_automation.png", automation.rgb.data(), automation.width, automation.height);
    const bool follows = handler.performed == 0 && named(automated) && (!look || (ListShown(automation) && MarkedRow(automation) == 0))
        && playing(automated);
    view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
    const Picture name_222 = name_part(painted_after(100));
    // Many changes, faster than the pedal changes patches: it ends on the last - its name painted otherwise than 222's.
    const int last = PlaceOfName("923");
    const int hurried[] = {7, 23, 41, 64, 88, 12, last};
    for (const int place : hurried) {
        controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(place));
        audio.wanted.store(place);
        Pump(12);
    }
    const Picture settled = painted_after(600);
    const bool settles = playing(last) && named(last) && (!look || (name_part(settled).width > 0 && !name_part(settled).Same(name_222)));
    Report(follows && settles, "the host moves the parameter: the name follows, and the list when it is open (222, out of sight above, comes into its first row); seven changes in a hurry end on the last, 923");

    // The host's bypass: the pedal's effect goes off - LEVEL's bar grey, and saying so - and on again.
    const auto kept_bypass = [&](bool on) {
        const std::vector<unsigned char> state = plugin.State();
        return state.size() >= 24 && state[16] == (on ? 1 : 0);
    };
    handler.Forget();
    controller->lpVtbl->setParamNormalized(controller, kBypassParameter, 1.0);
    audio.wanted_bypass.store(1);
    const Picture bypassed = painted_after(500);
    png::WriteRgb(paths.folder + "\\window_bypass.png", bypassed.rgb.data(), bypassed.width, bypassed.height);
    const bool bypass_shown = handler.performed == 0 && kept_bypass(true) && (!look || LevelBarShows(bypassed, kLevelZeroStep, kBypassedGrey));
    controller->lpVtbl->setParamNormalized(controller, kBypassParameter, 0.0);
    audio.wanted_bypass.store(0);
    const Picture bypass_off = painted_after(500);
    const bool bypass_gone = kept_bypass(false) && (!look || LevelBarShows(bypass_off, kLevelZeroStep));
    Report(bypass_shown && bypass_gone, "the host's bypass: the pedal's effect goes off - LEVEL's bar grey, \"Bypassed\" written on it - and on again");

    // No sound runs: the window shows what the pedal will play once it does - the patch, and the bypass as the
    // parameter says.
    audio.paused.store(true);
    const int waiting = PlaceOfName("611");
    controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(waiting));
    const Picture standing = painted_after(700);
    png::WriteRgb(paths.folder + "\\window_no_sound.png", standing.rgb.data(), standing.width, standing.height);
    bool waits = playing(last) && named(waiting);
    controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(automated));
    const Picture standing_222 = painted_after(200);
    waits = waits && named(automated) && (!look || name_part(standing_222).Same(name_222));
    controller->lpVtbl->setParamNormalized(controller, kBypassParameter, 1.0);
    waits = waits && (!look || LevelBarShows(painted_after(200), kLevelZeroStep, kBypassedGrey));
    controller->lpVtbl->setParamNormalized(controller, kBypassParameter, 0.0);
    waits = waits && (!look || LevelBarShows(painted_after(200), kLevelZeroStep));
    controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(waiting));
    audio.wanted.store(waiting);
    audio.paused.store(false);
    Pump(500);
    Report(waits && playing(waiting),
           "with no sound running the window shows what waits: 611; 222, its name painted as before; the bypass as the parameter says; with the sound back, the pedal plays 611");

    // LEVEL's bar. Dragged: one gesture from the press to the release - the host is told begin, then each step the
    // bar passes, then end - and the processor plays the step where the mouse let go; while held, the bar is grey.
    handler.Forget();
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(LevelX(10), kLevelMiddle));
    const bool pressed = handler.begun == 1 && handler.performed == 1 && handler.ended == 0 && handler.last_id == kLevelParameter
        && handler.last_value == NormalizedOfLevel(10);
    SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(LevelX(20), kLevelMiddle));
    const int top_y = kLevelMiddle - (LevelX(28) - LevelX(20));
    SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(LevelX(20), kLevelMiddle)); // stationary
    SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(LevelX(20), top_y));        // continue up at fixed X
    const bool held_shown = !look || LevelBarShows(PictureOf(child, false), 28, kHeldGrey);
    SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(LevelX(20), top_y));
    const bool gesture = pressed && handler.begun == 1 && handler.performed == 4 && handler.ended == 1 && handler.in_order
        && handler.last_id == kLevelParameter && handler.last_value == NormalizedOfLevel(28) && shown_level() == NormalizedOfLevel(28);
    Pump(400);
    const Picture levelled = PictureOf(frame.window, true);
    png::WriteRgb(paths.folder + "\\window_level.png", levelled.rgb.data(), levelled.width, levelled.height);
    const bool drag_shown = (!look || LevelBarShows(levelled, 28)) && level_played(28);
    // The wheel over the bar: a step a notch, each turn a gesture of its own.
    handler.Forget();
    TurnWheelAt(child, LevelX(30), kLevelMiddle, 1);
    const bool notch_up = handler.begun == 1 && handler.performed == 1 && handler.ended == 1 && handler.last_value == NormalizedOfLevel(29);
    handler.Forget();
    TurnWheelAt(child, LevelX(30), kLevelMiddle, -3);
    const bool notches_down = handler.begun == 1 && handler.performed == 1 && handler.ended == 1 && handler.last_value == NormalizedOfLevel(26);
    Pump(400);
    const bool wheel_shown = (!look || LevelBarShows(PictureOf(frame.window, true), 26)) && level_played(26);
    // A double click: 0 dB. Windows sends press, release, double click, release: the first press is a gesture of its
    // own, to where the mouse is; the double click one to 0 dB.
    const bool double_clicks = (GetClassLongPtrW(child, GCL_STYLE) & CS_DBLCLKS) != 0;
    handler.Forget();
    const LPARAM on_bar = MAKELPARAM(LevelX(5), kLevelMiddle);
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, on_bar);
    SendMessageW(child, WM_LBUTTONUP, 0, on_bar);
    SendMessageW(child, WM_LBUTTONDBLCLK, MK_LBUTTON, on_bar);
    SendMessageW(child, WM_LBUTTONUP, 0, on_bar);
    const bool to_zero = double_clicks && handler.begun == 2 && handler.ended == 2 && handler.in_order
        && handler.last_value == NormalizedOfLevel(kLevelZeroStep) && shown_level() == NormalizedOfLevel(kLevelZeroStep);
    Pump(400);
    const bool zero_shown = (!look || LevelBarShows(PictureOf(frame.window, true), kLevelZeroStep)) && level_played(kLevelZeroStep);
    // The host moves LEVEL (automation): the bar follows, and the host is not told again.
    handler.Forget();
    controller->lpVtbl->setParamNormalized(controller, kLevelParameter, NormalizedOfLevel(48));
    audio.wanted_level.store(48);
    Pump(400);
    const bool level_follows = handler.performed == 0 && (!look || LevelBarShows(PictureOf(frame.window, true), 48)) && level_played(48);
    controller->lpVtbl->setParamNormalized(controller, kLevelParameter, NormalizedOfLevel(kLevelZeroStep));
    audio.wanted_level.store(kLevelZeroStep);
    Pump(200);
    Report(pressed && gesture && held_shown && drag_shown && notch_up && notches_down && wheel_shown && to_zero && zero_shown && level_follows,
           "LEVEL's bar: dragged, one gesture - begin, each step passed, end -, grey while held, and the processor plays the step let go at (-6 dB); the wheel moves it a step a notch, each turn one gesture; a double click puts it back to 0 dB; moved by the host, the bar follows");

    // Another scale: the window asks the frame for the room and is laid out again - at 1.5, 942 x 912.
    bool rescaled = scales;
    if (scales) {
        frame.asked = 0;
        const bool taken = scaling->lpVtbl->setContentScaleFactor(scaling, 1.5f) == Steinberg_kResultOk;
        Pump(300);
        GetClientRect(child, &child_size);
        Steinberg_ViewRect larger = {};
        view->lpVtbl->getSize(view, &larger);
        const Picture large = PictureOf(frame.window, true);
        png::WriteRgb(paths.folder + "\\window_150.png", large.rgb.data(), large.width, large.height);
        rescaled = taken && frame.asked == 1 && frame.width == 942 && frame.height == 912 && larger.right == 942 && larger.bottom == 912
            && child_size.right == 942 && child_size.bottom == 912 && large.width == 942 && large.height == 912;
        scaling->lpVtbl->setContentScaleFactor(scaling, static_cast<float>(scale));
        Pump(100);
        view->lpVtbl->getSize(view, &larger);
        rescaled = rescaled && larger.right == size.right && larger.bottom == size.bottom && frame.asked == 2
            && scaling->lpVtbl->setContentScaleFactor(scaling, 0.0f) != Steinberg_kResultOk;
        scaling->lpVtbl->release(scaling);
    }
    Report(rescaled, "told a scale of 1.5 it asks its frame for 942 x 912 and is laid out again; told the old scale, it is as before");

    // Made larger and smaller. By the host: a size asked for, turned into one of the window's own (200 %), then
    // onSize() - the window is drawn at it: its list, opened by a click at twice the place, is twice as large; the
    // project's controller state keeps the zoom. By the grip in the corner, at 100 % again: dragged 157 pixels right
    // and 152 down - 125 %, the frame asked for the room -; a double click on it: 100 %. By the grip's menu: 150 %. A
    // new plug-in given that controller state opens its window at 150 %; given nonsense it keeps 100 %; given 900 %,
    // 200 %.
    bool resizes = true;
    if (look) {
        const auto controller_state = [](Steinberg_Vst_IEditController* of) {
            Stream stream;
            of->lpVtbl->getState(of, stream.AsStream());
            return stream.bytes;
        };
        const auto state_says = [](const std::vector<unsigned char>& bytes, float zoom) {
            return bytes.size() == 60 && std::memcmp(bytes.data(), "UDMV", 4) == 0 && TakeNumber(bytes.data() + 4) == 9
                && TakeNumber(bytes.data() + 20) == 1
                && TakeFloat(bytes.data() + 8) == zoom;
        };
        const auto size_now = [&]() {
            Steinberg_ViewRect now = {};
            view->lpVtbl->getSize(view, &now);
            RECT client = {};
            GetClientRect(child, &client);
            return now.right == client.right && now.bottom == client.bottom ? POINT{now.right, now.bottom} : POINT{-1, -1};
        };
        Steinberg_ViewRect wanted = {0, 0, 1300, 1250};
        view->lpVtbl->checkSizeConstraint(view, &wanted);
        SetWindowPos(frame.window, nullptr, 0, 0, wanted.right, wanted.bottom, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        const bool host_sized = view->lpVtbl->onSize(view, &wanted) == Steinberg_kResultOk;
        ClickAt(child, 2 * kNameX, 2 * kTopMiddle);
        const Picture doubled = painted_after(200);
        png::WriteRgb(paths.folder + "\\window_200.png", doubled.rgb.data(), doubled.width, doubled.height);
        const POINT at_200 = size_now();
        const bool by_host = host_sized && wanted.right == 1256 && wanted.bottom == 1216 && at_200.x == 1256 && at_200.y == 1216
            && doubled.width == 1256 && ListShown(doubled, 2.0f) && !ListShown(doubled) && state_says(controller_state(controller), 2.0f);
        view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
        wanted = {0, 0, 628, 608};
        view->lpVtbl->checkSizeConstraint(view, &wanted);
        SetWindowPos(frame.window, nullptr, 0, 0, wanted.right, wanted.bottom, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        view->lpVtbl->onSize(view, &wanted);
        const POINT back = size_now();
        // The grip.
        frame.asked = 0;
        DragFrom(child, 622, 602, 622 + 157, 602 + 152);
        const POINT at_125 = size_now();
        const bool by_grip = back.x == 628 && back.y == 608 && frame.asked >= 1 && frame.width == 785 && frame.height == 760
            && at_125.x == 785 && at_125.y == 760 && state_says(controller_state(controller), 1.25f);
        DoubleClickAt(child, 777, 752);
        const POINT again = size_now();
        const bool by_double_click = again.x == 628 && again.y == 608;
        // The grip's menu: 75, 100, 125, 150, 175, 200 %.
        RightClickAt(child, 622, 602);
        const POINT size_150 = MenuItemOf(622, 602, 3, 6);
        ClickAt(child, size_150.x, size_150.y);
        const POINT at_150 = size_now();
        const std::vector<unsigned char> kept_150 = controller_state(controller);
        const bool by_menu = at_150.x == 942 && at_150.y == 912 && state_says(kept_150, 1.5f);
        // Another plug-in, given the controller's state.
        Instance other;
        bool recalled = other.Make(module, host, nullptr);
        if (recalled) {
            const auto opened_size = [&]() {
                Steinberg_IPlugView* other_view = other.controller->lpVtbl->createView(other.controller, "editor");
                Steinberg_ViewRect other_size = {};
                if (other_view != nullptr) {
                    other_view->lpVtbl->getSize(other_view, &other_size);
                    other_view->lpVtbl->release(other_view);
                }
                return POINT{other_size.right, other_size.bottom};
            };
            Stream nonsense;
            nonsense.bytes = {'X', 'X', 'X', 'X', 1, 0, 0, 0, 0, 0, 0xC0, 0x3F};
            const bool refused = other.controller->lpVtbl->setState(other.controller, nonsense.AsStream()) != Steinberg_kResultOk;
            const POINT unchanged = opened_size();
            Stream good;
            good.bytes = kept_150;
            const bool taken = other.controller->lpVtbl->setState(other.controller, good.AsStream()) == Steinberg_kResultOk;
            const POINT recalled_150 = opened_size();
            Stream too_large;
            too_large.bytes = kept_150;
            const float nine = 9.0f;
            std::memcpy(too_large.bytes.data() + 8, &nine, 4);
            other.controller->lpVtbl->setState(other.controller, too_large.AsStream());
            const POINT recalled_200 = opened_size();
            recalled = refused && unchanged.x == 1120 && unchanged.y == 700 && taken && recalled_150.x == 942 && recalled_150.y == 912
                && recalled_200.x == 1256 && recalled_200.y == 1216;
            other.Free();
        }
        DoubleClickAt(child, 942 - 6, 912 - 6);
        const POINT restored = size_now();
        resizes = by_host && by_grip && by_double_click && by_menu && recalled && restored.x == 628 && restored.y == 608;
        Report(resizes,
               "resized: by the host (asked 1300 x 1250: 200 %%, 1256 x 1216, drawn at it - its list twice as large), by the grip (dragged 157 x 152: 125 %%, 785 x 760, the frame asked for the room; a double click: 100 %%), by the grip's menu (150 %%: 942 x 912); the project keeps the zoom in the controller's state - another plug-in given it opens at 150 %%, given nonsense at 100 %%, given 900 %% at 200 %%");
    } else {
        Note("the screen is not at a scale of 1: resizing is not checked here - the sizes asked for are those of a scale of 1");
    }

    // Both threads at once: the audio thread plays while this one moves the patch and LEVEL and asks for the state.
    const std::uint32_t blocks_before = audio.blocks.load();
    for (int round = 0; round < 3000; ++round) {
        const int place = (round * 37) % kPlaces;
        const int step = (round * 11) % kLevelSteps;
        controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(place));
        controller->lpVtbl->setParamNormalized(controller, kLevelParameter, NormalizedOfLevel(step));
        if (round % 50 == 0) {
            audio.wanted.store(place);
            audio.wanted_level.store(step);
            Pump(6);
        }
        shown_value();
        shown_level();
        plugin.State();
    }
    Pump(300);
    Report(audio.all_numbers.load() && audio.blocks.load() > blocks_before,
           "3000 moves of the patch and of LEVEL from one thread while the other plays (%u blocks): every sample out is a number",
           audio.blocks.load() - blocks_before);

    // Closed and opened again; closed by letting go of it; and with the host's window gone first.
    const bool removed = view->lpVtbl->removed(view) == Steinberg_kResultOk && !IsWindow(child);
    const bool again = view->lpVtbl->attached(view, frame.window, "HWND") == Steinberg_kResultOk && GetWindow(frame.window, GW_CHILD) != nullptr;
    const bool twice = view->lpVtbl->attached(view, frame.window, "HWND") != Steinberg_kResultOk;
    child = GetWindow(frame.window, GW_CHILD);
    Pump(100);
    view->lpVtbl->setFrame(view, nullptr);
    const bool let_go = view->lpVtbl->release(view) == 0 && !IsWindow(child);
    view = controller->lpVtbl->createView(controller, "editor");
    view->lpVtbl->attached(view, frame.window, "HWND");
    Pump(100);
    DestroyWindow(frame.window);
    Pump(50);
    const bool survived = view->lpVtbl->removed(view) == Steinberg_kResultOk && view->lpVtbl->release(view) == 0;
    Report(removed && again && twice && let_go && survived && frame.holds == 1,
           "the window is closed and opened again, let go of while open, and outlives the host's window being taken away");

    audio.Stop();
    plugin.Stop();
    const bool gone = plugin.Free() == 0 && handler.holds == 1;
    Report(gone && audio.all_numbers.load(), "after all that the plug-in is let go of and holds nothing of the host's");
}

// ---- checks: editing in the window -------------------------------------------------------------------------------------

// Where the grid, the controls and the graph are at a scale of 1 (multitap_vst3.cpp): the grid's cells 66 x 18 from
// x = 88, its rows from y = 296 - TIME, LCF, HCF, FB, TAP, SPEED, DEPTH, PAN, LEVEL, CONNECT, GROUP, SYNC, WAVE, PHASE,
// INPUT -, the bands' buttons 22 high above them, from y = 274; the controls' panel, which their button opens, 252 x 210
// from (364, 42), framed in grey, its rows 23 high from y = 64, each with its name from x = 394 and its bar from x = 554
// to 610; the graph 604 x 220 from (12, 46), IN under the middle of its bottom line, which is 32 above the graph's
// bottom. A menu opens where it is asked for, its items 20 high from 3 below its top - or as much higher as it has to,
// to fit into the window.
constexpr int kGridLeft = 88, kGridRowsTop = 296, kCellWidth = 66, kCellHeight = 18, kBandButtonsTop = 274;
constexpr int kTimeRow = 0, kFeedbackRow = 3, kWaveRow = 12;
constexpr int kGraphLeft = 12, kGraphTop = 46, kGraphWidth = 604, kGraphHeight = 220;
/// The colour of each band in the graph - and of each control (multitap_vst3.cpp, kHues).
constexpr COLORREF kBandHues[8] = {
    RGB(255, 170, 0), RGB(0, 200, 120), RGB(60, 150, 255), RGB(235, 90, 90),
    RGB(200, 120, 255), RGB(240, 220, 80), RGB(80, 220, 220), RGB(255, 130, 190),
};

int CellX(int band) { return kGridLeft + band * kCellWidth + kCellWidth / 2; }
int CellY(int row) { return kGridRowsTop + row * kCellHeight + kCellHeight / 2; }


/// The middle of what is drawn in exactly `colour` in the graph - each band's circle is ringed in its own colour -, or
/// (-1, -1) when nothing is.
POINT MiddleInGraph(const Picture& picture, COLORREF colour) {
    int left = kGraphLeft + kGraphWidth, right = -1, top = kGraphTop + kGraphHeight, bottom = -1;
    for (int y = kGraphTop; y < kGraphTop + kGraphHeight && y < picture.height; ++y) {
        for (int x = kGraphLeft; x < kGraphLeft + kGraphWidth && x < picture.width; ++x) {
            const std::uint8_t* pixel = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
            if (pixel[0] == GetRValue(colour) && pixel[1] == GetGValue(colour) && pixel[2] == GetBValue(colour)) {
                left = x < left ? x : left;
                right = x > right ? x : right;
                top = y < top ? y : top;
                bottom = y > bottom ? y : bottom;
            }
        }
    }
    return right < 0 ? POINT{-1, -1} : POINT{(left + right) / 2, (top + bottom) / 2};
}

/// The window edits: the grid by the mouse and the wheel, a choice from its list, a band switched by its button; a
/// control assigned with the right button, moved by the host, by the grid and by its bar, and let go of; the graph's
/// CONNECT and PAN; a patch put back as it came from the factory. What is edited is read back from the state - where a
/// project keeps it - and from the sound.
void CheckEditor(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    const int place = PlaceOfName("011");
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
        Report(false, "editing in the window: the plug-in starts");
        return;
    }
    Audio audio;
    handler.forward_to = &audio.wanted;
    handler.forward_level_to = &audio.wanted_level;
    handler.forward_controls_to = audio.wanted_control;
    audio.Start(plugin);
    Steinberg_Vst_IEditController* controller = plugin.controller;
    LoadCompact(controller);
    Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
    Steinberg_ViewRect size = {};
    if (view == nullptr || view->lpVtbl->getSize(view, &size) != Steinberg_kResultOk) {
        Report(false, "editing in the window: a view");
        audio.Stop();
        plugin.Stop();
        plugin.Free();
        return;
    }
    Frame frame;
    frame.window = MakeHostWindow(size.right, size.bottom);
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto close = [&]() {
        view->lpVtbl->removed(view);
        view->lpVtbl->setFrame(view, nullptr);
        view->lpVtbl->release(view);
        DestroyWindow(frame.window);
        audio.Stop();
        plugin.Stop();
        return plugin.Free() == 0 && handler.holds == 1 && frame.holds == 1;
    };
    if (child == nullptr || size.right != kViewWidth) {
        Note("the screen is not at a scale of 1: the editing is not checked here - the points to click are those of a scale of 1");
        close();
        return;
    }
    Pump(300);
    // 011 as the processor would write it into a project now; how many patches are edited.
    const auto edited_now = [&](ud::Patch& patch) {
        std::vector<std::pair<int, ud::Patch>> edited;
        const int count = EditedIn(plugin.State(), &edited);
        patch = ud::kPedalPatches.patch[place];
        for (const auto& one : edited) {
            if (one.first == 11) {
                patch = one.second;
            }
        }
        return count;
    };
    ud::Patch now;

    // The grid. TIME of band 5 dragged up 80 pixels: an octave, 300 ms to 600. The host hears nothing of it but that the
    // project has changed.
    handler.Forget();
    handler.dirty = 0;
    DragFrom(child, CellX(4), CellY(kTimeRow), CellX(4), CellY(kTimeRow) - 80);
    const bool time_dragged = edited_now(now) == 1 && now.band[4].time_ms == 600.0f && handler.performed == 0 && handler.dirty > 0;
    // FEEDBACK of band 5 by the wheel: 0.5 a notch - 4.5 to 5.0, then two notches down to 4.0.
    TurnWheelAt(child, CellX(4), CellY(kFeedbackRow), 1);
    edited_now(now);
    const bool wheel_up = now.band[4].feedback == 5.0f;
    TurnWheelAt(child, CellX(4), CellY(kFeedbackRow), -2);
    edited_now(now);
    const bool wheel_down = now.band[4].feedback == 4.0f;
    // The right button on TIME of band 5, "The factory's value": 300 ms again. (A double click on TIME opens the notes'
    // list since 0.6.0; Escape closes it and nothing has changed.)
    DoubleClickAt(child, CellX(4), CellY(kTimeRow));
    const bool list_harmless = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue && (edited_now(now), now.band[4].time_ms == 600.0f);
    RightClickAt(child, CellX(4), CellY(kTimeRow));
    const POINT factory_item = MenuItemOf(CellX(4), CellY(kTimeRow), kControls, kControls + 4);
    ClickAt(child, factory_item.x, factory_item.y);
    edited_now(now);
    const bool factory_time = list_harmless && now.band[4].time_ms == 300.0f;
    // Selecting band 8 does not edit the patch. A double click switches it off.
    const auto before_header = plugin.State();
    ClickAt(child, CellX(7), kBandButtonsTop + 11);
    const bool unchanged_header = plugin.State() == before_header;
    DoubleClickAt(child, CellX(7), kBandButtonsTop + 11);
    edited_now(now);
    const bool switched_off = unchanged_header && !now.band[7].on;
    // WAVE of band 1: a click lists the waves; the second is "tri".
    ClickAt(child, CellX(0), CellY(kWaveRow));
    const POINT triangle = MenuItemOf(CellX(0), CellY(kWaveRow), 1, 4);
    ClickAt(child, triangle.x, triangle.y);
    edited_now(now);
    const bool wave_chosen = now.band[0].wave == ud::Wave::Triangle;
    Pump(300);
    const Picture grid_edited = PictureOf(frame.window, true);
    png::WriteRgb(paths.folder + "\\window_edited.png", grid_edited.rgb.data(), grid_edited.width, grid_edited.height);
    Report(time_dragged && wheel_up && wheel_down && factory_time && switched_off && wave_chosen,
           "the grid: TIME dragged up 80 pixels goes up an octave (300 > 600 ms), the wheel moves FEEDBACK 0.5 a notch, a double click gives the factory's value back, a band's button selects, a double click switches it off, a click on WAVE lists the waves and one is chosen; the patch keeps it all, and the host is told only that the project has changed");

    // What the window has edited is what plays: the plug-in started again gives the bits of the pedal given the patch
    // the state names.
    std::vector<ud::Patch> table(ud::kPedalPatches.patch, ud::kPedalPatches.patch + kFactoryPlaces);
    edited_now(table[place]);
    audio.paused.store(true);
    Pump(60);
    Stereo in = TestSound(48000.0, 4.0);
    in.Resize(5 * 48000);
    plugin.Stop();
    plugin.Start(48000.0);
    const Stereo out = Through(plugin, in, {256}, {});
    audio.paused.store(false);
    const Difference played = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, table.data()));
    const Difference to_factory = Compare(out, Reference(48000.0, place, in, {}, true));
    Report(played.samples == 0 && to_factory.samples > 0,
           "what the window edits is what plays: started again, the plug-in gives the bits of the pedal given the edited patch (%zu samples differ) - not the factory's (%zu differ)",
           played.samples, to_factory.samples);

    // A control. The right button on FEEDBACK of band 6 lists the host's eight controls; Control 1 takes it over its
    // whole range, standing where the value stands (3.5 of 0..10: 0.35), so that nothing jumps. The host hears of it:
    // a gesture of parameter 3, and the parameters' titles to be read again.
    handler.Forget();
    const int restarts_before = handler.restarts;
    RightClickAt(child, CellX(5), CellY(kFeedbackRow));
    const POINT first_control = MenuItemOf(CellX(5), CellY(kFeedbackRow), 0, kControls + 2);
    ClickAt(child, first_control.x, first_control.y);
    const double at_3_5 = static_cast<double>(3.5f / 10.0f);
    const bool assigned = handler.begun == 1 && handler.performed == 1 && handler.ended == 1 && handler.in_order
        && handler.last_id == kFirstControlParameter && handler.last_value == at_3_5 && handler.restarts > restarts_before
        && (handler.last_restart & Steinberg_Vst_RestartFlags_kParamTitlesChanged) != 0;
    Steinberg_Vst_ParameterInfo info = {};
    controller->lpVtbl->getParameterInfo(controller, static_cast<Steinberg_int32>(kFirstControlParameter), &info);
    Steinberg_Vst_String128 text = {};
    controller->lpVtbl->getParamStringByValue(controller, kFirstControlParameter, at_3_5, text);
    const std::string title = Narrow(info.title), said = Narrow(text);
    const ControlBytes taken = ControlIn(plugin.State(), 0);
    const bool named = title == "Control 1: B6 FEEDBACK" && said == "B6 FB 3.5" && taken.target == ud::ControlTarget::Feedback && taken.band == 6
        && taken.minimum == 0.0f && taken.maximum == 10.0f;
    // The host moves Control 1 (automation): the processor plays FEEDBACK 8.0; the patch keeps its 3.5 until the
    // control lets go.
    controller->lpVtbl->setParamNormalized(controller, kFirstControlParameter, 0.8);
    audio.wanted_control[0].store(0.8);
    Pump(300);
    edited_now(now);
    const bool automated = ControlIn(plugin.State(), 0).position == 0.8f && now.band[5].feedback == 3.5f;
    // FEEDBACK of band 6 dragged in the grid moves the control: up 20 pixels, 0.1 for every 2 - 8.0 to 9.0, the control
    // to 0.9, in one gesture.
    handler.Forget();
    DragFrom(child, CellX(5), CellY(kFeedbackRow), CellX(5), CellY(kFeedbackRow) - 20);
    const bool grid_moves_control = handler.begun == 1 && handler.ended == 1 && handler.in_order && handler.last_id == kFirstControlParameter
        && handler.last_value == static_cast<double>(9.0f / 10.0f);
    // Routing, by its tab in the strip the Macros button opens. The control's bar there: dragging from the edge to the centre
    // puts it at 0.5.
    const StripPlaces strip{0};
    ClickAt(child, kControlsButtonX, kTopMiddle);
    ClickAt(child, strip.tab(5));
    const bool panel_opens = TabShown(child, 0) == 5;
    handler.Forget();
    const Area control_bar = strip.control(0, 4), control_name = strip.control(0, 1);
    DragFrom(child, Place{control_bar.left + 1, control_bar.middle().y}, control_bar.middle());
    const bool bar_moves = handler.begun == 1 && handler.ended == 1 && handler.in_order && handler.last_id == kFirstControlParameter
        && handler.last_value == 0.5;
    Pump(300);
    const Picture assigned_picture = PictureOf(frame.window, true);
    png::WriteRgb(paths.folder + "\\window_control.png", assigned_picture.rgb.data(), assigned_picture.width, assigned_picture.height);
    // Let go of (the right button on its name, the first item): FEEDBACK of band 6 keeps what the control gave it, 5.0,
    // now in the patch; the control is free, and its title says so. The page stays; Escape does not close the strip and is
    // the host's; the button goes to Macros, and from there closes the strip.
    RightClickAt(child, control_name.middle());
    ClickAt(child, control_name.middle().x + 40, control_name.middle().y + 3 + 10);     // room below it: it opens at the pointer
    edited_now(now);
    controller->lpVtbl->getParameterInfo(controller, static_cast<Steinberg_int32>(kFirstControlParameter), &info);
    const bool kept_on_letting_go = now.band[5].feedback == 5.0f && ControlIn(plugin.State(), 0).target == ud::ControlTarget::Off
        && Narrow(info.title) == "Control 1";
    const bool panel_stays = TabShown(child, 0) == 5;
    const bool escape_leaves_strip = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) != Steinberg_kResultTrue && TabShown(child, 0) == 5;
    ClickAt(child, kControlsButtonX, kTopMiddle);
    const bool to_macros = TabShown(child, 0) == 0;
    ClickAt(child, kControlsButtonX, kTopMiddle);           // the strip closed: the window as it was
    const bool button_closes = to_macros && !StripIsOpen(child, 0);
    Report(assigned && named && automated && grid_moves_control && panel_opens && bar_moves && kept_on_letting_go && panel_stays && button_closes
               && escape_leaves_strip,
           "a control: the right button on FEEDBACK of band 6 gives it to Control 1 - \"%s\", \"%s\" at 0.35, where the value stood -; the host moves it, the patch keeps its own value; dragged in the grid and by its bar on the strip's tab Routing, it is the host's parameter that moves, in one gesture; let go of, it leaves its value in the patch (5.0); the page stays, Escape is the host's; the Macros button goes to Macros, then closes the strip",
           title.c_str(), said.c_str());

    // The graph. Each band is a circle ringed in its own colour. Band 3 - the first band dragged since the window opened -,
    // taken a little off its middle and dragged 300 pixels to the left: its PAN goes from r10 to the left, and its time
    // is not touched, to the bit. Then up 20 pixels: heard later, its PAN as it was.
    Pump(300);
    Picture graph = PictureOf(frame.window, true);
    const float time_3 = ud::kPedalPatches.patch[place].band[2].time_ms;
    const POINT band_3 = MiddleInGraph(graph, kBandHues[2]);
    DragFrom(child, band_3.x + 4, band_3.y - 3, band_3.x + 4 - 300, band_3.y - 3);
    edited_now(now);
    const float pan_3 = now.band[2].pan;
    const bool panned = pan_3 < 0.0f && now.band[2].time_ms == time_3;
    Pump(300);
    graph = PictureOf(frame.window, true);
    const POINT band_3_moved = MiddleInGraph(graph, kBandHues[2]);
    DragFrom(child, band_3_moved.x - 2, band_3_moved.y + 3, band_3_moved.x - 2, band_3_moved.y + 3 - 20);
    edited_now(now);
    const float time_3_later = now.band[2].time_ms;
    const bool later = time_3_later > time_3 && now.band[2].pan == pan_3;
    // Shift and a drag from band 2 onto band 1: band 2 takes its input from band 1 - and is heard later, drawn higher;
    // dropped onto IN, it takes the input again.
    Pump(300);
    graph = PictureOf(frame.window, true);
    const POINT band_1 = MiddleInGraph(graph, kBandHues[0]), band_2 = MiddleInGraph(graph, kBandHues[1]);
    DragFrom(child, band_2.x, band_2.y, band_1.x, band_1.y, MK_SHIFT);
    edited_now(now);
    const bool connected = now.band[1].connect == 1;
    Pump(300);
    graph = PictureOf(frame.window, true);
    png::WriteRgb(paths.folder + "\\window_connect.png", graph.rgb.data(), graph.width, graph.height);
    const POINT band_2_moved = MiddleInGraph(graph, kBandHues[1]);
    const int in_x = kGraphLeft + kGraphWidth / 2, in_y = kGraphTop + kGraphHeight - 32 + 13;
    DragFrom(child, band_2_moved.x, band_2_moved.y, in_x, in_y, MK_SHIFT);
    edited_now(now);
    const bool back_to_in = now.band[1].connect == 0;
    Report(band_3.x >= 0 && panned && later && band_1.x >= 0 && band_2.x >= 0 && band_2_moved.y < band_2.y && connected && back_to_in,
           "the graph: band 3, taken off its middle and dragged to the left, pans left (%s%.1f) and keeps its time to the bit (%.1f ms); dragged up, it is heard later (%.1f ms) and keeps its PAN; Shift and a drag from band 2 onto band 1 sets its CONNECT to band 1 (heard later: drawn higher), onto IN back to the input",
           pan_3 < 0.0f ? "L" : "r", static_cast<double>(std::fabs(pan_3)), static_cast<double>(time_3), static_cast<double>(time_3_later));

    // The right button on 011 in the list - dropped down, 011 in its first row -: back to the factory's, nothing edited
    // any more; the list stays open until Escape. Escape closes a menu, and is left to the host when nothing is open.
    ClickAt(child, kNameX, kTopMiddle);
    RightClickAt(child, kListLeft + 120, kListTop + kRowHeight / 2);
    const POINT revert = MenuItemOf(kListLeft + 120, kListTop + kRowHeight / 2, 0, 1);
    ClickAt(child, revert.x, revert.y);
    const bool reverted = EditedIn(plugin.State()) == 0;
    const bool list_closed = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue;
    RightClickAt(child, CellX(2), CellY(kFeedbackRow));
    const bool escape_closes = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue
        && view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) != Steinberg_kResultTrue;
    Report(reverted && list_closed && escape_closes,
           "the right button on a patch in the list puts it back as it came from the factory; Escape closes the list, then a menu, and is left to the host when nothing is open");

    // Pictures of patches of different make: their graphs.
    const char* const gallery[] = {"011", "222", "313", "431", "611", "923"};
    for (const char* name : gallery) {
        const int shown = PlaceOfName(name);
        controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(shown));
        audio.wanted.store(shown);
        Pump(400);
        const Picture picture = PictureOf(frame.window, true);
        png::WriteRgb(paths.folder + "\\window_" + name + ".png", picture.rgb.data(), picture.width, picture.height);
    }

    // Both threads at once: the window edits values and the host moves a control while the audio thread plays.
    controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(place));
    audio.wanted.store(place);
    Pump(300);
    RightClickAt(child, CellX(2), CellY(kFeedbackRow));
    const POINT second_control = MenuItemOf(CellX(2), CellY(kFeedbackRow), 1, kControls + 2);
    ClickAt(child, second_control.x, second_control.y);
    const std::uint32_t blocks_before = audio.blocks.load();
    for (int round = 0; round < 1500; ++round) {
        TurnWheelAt(child, CellX(round % ud::kBands), CellY(round % 9), round % 3 - 1);
        const double position = (round % 21) / 20.0;
        controller->lpVtbl->setParamNormalized(controller, kFirstControlParameter + 1, position);
        audio.wanted_control[1].store(position);
        if (round % 30 == 0) {
            Pump(6);
        }
        if (round % 7 == 0) {
            plugin.State();
        }
    }
    Pump(300);
    const std::uint32_t blocks_played = audio.blocks.load() - blocks_before;
    const bool all_numbers = audio.all_numbers.load();
    const bool gone = close();
    Report(all_numbers && blocks_played > 0 && gone,
           "1500 edits in the window and moves of a control by the host while the audio thread plays (%u blocks): every sample out is a number; then the plug-in is let go of and holds nothing of the host's",
           blocks_played);
}
#endif  // _WIN32: the checks that drive a Win32 window

// ---- checks: the user's patches ------------------------------------------------------------------------------------------

#if defined(_WIN32)
/// One slot of the user's bank, read from its file as the description has it (multitap_vst3.cpp, "the user's patches").
struct BankSlot {
    bool read = false;
    bool used = false;
    std::u16string name;
    std::vector<unsigned char> patch;               // its bytes, as PushPatch puts them
    std::vector<unsigned char> tempo;               // ... and its tempo's
};

BankSlot SlotOf(const std::string& path, int index) {
    BankSlot slot;
    const std::vector<unsigned char> bytes = FileBytes(path);
    if (bytes.size() < 16 || std::memcmp(bytes.data(), "UDUB", 4) != 0 || TakeNumber(bytes.data() + 4) != 2) {
        return slot;
    }
    const std::size_t count = TakeNumber(bytes.data() + 8), record = TakeNumber(bytes.data() + 12);
    if (count != 90 || record != 4 + 96 + 372 + 28 || bytes.size() != 16 + count * record) {
        return slot;
    }
    const unsigned char* at = bytes.data() + 16 + static_cast<std::size_t>(index) * record;
    slot.read = true;
    slot.used = TakeNumber(at) == 1;
    for (int sign = 0; sign < 47; ++sign) {
        const char16_t letter = static_cast<char16_t>(at[4 + 2 * sign] | (at[5 + 2 * sign] << 8));
        if (letter == 0) {
            break;
        }
        slot.name.push_back(letter);
    }
    slot.patch.assign(at + 100, at + 100 + 372);
    slot.tempo.assign(at + 472, at + 500);
    return slot;
}

std::vector<unsigned char> PatchBytes(const ud::Patch& patch) {
    std::vector<unsigned char> bytes;
    PushPatch(bytes, patch);
    return bytes;
}

/// Typed into the window as a host passes keys on: one IPlugView::onKeyDown a letter.
void TypeKeys(Steinberg_IPlugView* view, const char* text) {
    for (const char* at = text; *at != '\0'; ++at) {
        view->lpVtbl->onKeyDown(view, static_cast<Steinberg_char16>(*at), *at == ' ' ? kKeySpace : 0, 0);
    }
}

/// The middle of one of the buttons along the list's top (Save, Save as, Rename, Revert, Empty).
int ActionX(int action) { return kListLeft + 2 + action * ((kListWidth - 4) / 5) + (kListWidth - 4) / 10; }
constexpr int kActionY = kActionsTop + kActionsHeight / 2;

void CheckUserPatches(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    const int place = PlaceOfName("011");
    const int u1 = kFactoryPlaces, u2 = kFactoryPlaces + 1;
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
        Report(false, "the user's patches: the plug-in starts");
        return;
    }
    Audio audio;
    handler.forward_to = &audio.wanted;
    handler.forward_level_to = &audio.wanted_level;
    handler.forward_controls_to = audio.wanted_control;
    audio.Start(plugin);
    Steinberg_Vst_IEditController* controller = plugin.controller;
    LoadCompact(controller);
    Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
    Steinberg_ViewRect size = {};
    if (view == nullptr || view->lpVtbl->getSize(view, &size) != Steinberg_kResultOk) {
        Report(false, "the user's patches: a view");
        audio.Stop();
        plugin.Stop();
        plugin.Free();
        return;
    }
    Frame frame;
    frame.window = MakeHostWindow(size.right, size.bottom);
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto close = [&]() {
        view->lpVtbl->removed(view);
        view->lpVtbl->setFrame(view, nullptr);
        view->lpVtbl->release(view);
        DestroyWindow(frame.window);
        audio.Stop();
        plugin.Stop();
        return plugin.Free() == 0 && handler.holds == 1 && frame.holds == 1;
    };
    if (child == nullptr || size.right != kViewWidth) {
        Note("the screen is not at a scale of 1: the user's patches are not checked here - the points to click are those of a scale of 1");
        close();
        return;
    }
    Pump(300);
    const auto label_of = [&](int at) {
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, kPatchParameter, NormalizedOf(at), text);
        return Narrow(text);
    };
    const auto shown_place = [&]() {
        return static_cast<int>(controller->lpVtbl->getParamNormalized(controller, kPatchParameter) * (kPlaces - 1) + 0.5);
    };
    const auto value_of = [&](const char* text) {
        std::vector<char16_t> wide = Wide(text);
        double value = -1.0;
        return controller->lpVtbl->getParamValueByString(controller, kPatchParameter, wide.data(), &value) == Steinberg_kResultOk ? value : -1.0;
    };

    // 011 edited (TIME of band 5 an octave up, to 600 ms), then Save: a factory patch has no slot of its own, so the list
    // waits for one - U1 at its top, the first empty - and the name is typed: 011's own to begin with, all of it marked.
    ud::Patch edited = ud::kPedalPatches.patch[place];
    edited.band[4].time_ms = 600.0f;
    DragFrom(child, CellX(4), CellY(kTimeRow), CellX(4), CellY(kTimeRow) - 80);
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(0), kActionY);
    Pump(150);
    const Picture picking = PictureOf(frame.window, true);
    png::WriteRgb(paths.folder + "\\window_save_as.png", picking.rgb.data(), picking.width, picking.height);
    const bool nothing_yet = !SlotOf(paths.bank, 0).read;
    ClickRow(child, 0);
    TypeKeys(view, "My Chorus");
    Pump(150);
    const Picture naming = PictureOf(frame.window, true);
    png::WriteRgb(paths.folder + "\\window_naming.png", naming.rgb.data(), naming.width, naming.height);
    const bool claims_keys = view->lpVtbl->onKeyDown(view, 0, kKeySpace, 0) == Steinberg_kResultTrue;     // the host's transport keeps still
    view->lpVtbl->onKeyDown(view, 0, 1, 0);         // Backspace: the space just typed goes again
    view->lpVtbl->onKeyDown(view, 0, kKeyReturn, 0);
    Pump(150);
    const BankSlot saved = SlotOf(paths.bank, 0);
    std::vector<std::pair<int, ud::Patch>> kept;
    const int kept_count = EditedIn(plugin.State(), &kept);
    const bool in_bank = saved.read && saved.used && saved.name == u"My Chorus" && saved.patch == PatchBytes(edited);
    const bool now_u1 = shown_place() == u1 && label_of(u1) == "U1 My Chorus" && label_of(u2) == "U2 (empty)";
    const bool project_keeps = kept_count == 1 && kept[0].first == 1001 && PatchBytes(kept[0].second) == PatchBytes(edited);
    Report(nothing_yet && in_bank && now_u1 && project_keeps && claims_keys,
           "Save on an edited factory patch (011, TIME of band 5 at 600 ms): the list waits for a user slot, the name is typed (every key the window's meanwhile): the bank's U1 holds the patch named \"%s\", U1 is chosen and named so for the host, 011 is the factory's again, the project keeps U1 (%d patch kept)",
           saved.read ? std::string(saved.name.begin(), saved.name.end()).c_str() : "-", kept_count);

    // Another plug-in made now finds U1 in the bank; "U1" and "U90" are typed patches, "U91" none.
    Instance other;
    bool other_sees = false;
    if (other.Make(module, host, nullptr)) {
        Steinberg_Vst_String128 text = {};
        other.controller->lpVtbl->getParamStringByValue(other.controller, kPatchParameter, NormalizedOf(u1), text);
        other_sees = Narrow(text) == "U1 My Chorus";
        other.Free();
    }
    const bool typed = value_of("U1") == NormalizedOf(u1) && value_of("u90") == NormalizedOf(kPlaces - 1) && value_of("U91") < 0.0
        && value_of("45") == NormalizedOf(44) && value_of("91") < 0.0;

    // U1 edited further (FEEDBACK of band 5 a notch up) and saved in place: no question, the bank follows, nothing edited.
    TurnWheelAt(child, CellX(4), CellY(kFeedbackRow), 1);
    ud::Patch further = edited;
    further.band[4].feedback += 0.5f;
    std::vector<std::pair<int, ud::Patch>> before_saving;
    const bool starred = EditedIn(plugin.State(), &before_saving) == 1 && PatchBytes(before_saving[0].second) == PatchBytes(further)
        && SlotOf(paths.bank, 0).patch == PatchBytes(edited);
    // Rename while there is a draft. This must not cause a false conflict on the next Save.
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(2), kActionY);
    TypeKeys(view, "Draft");
    view->lpVtbl->onKeyDown(view, 0, kKeyReturn, 0);
    Pump(100);
    const auto after_rename = SlotOf(paths.bank, 0);
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(0), kActionY);
    Pump(100);
    Report(after_rename.name == u"Draft" && after_rename.patch == PatchBytes(edited)
        && SlotOf(paths.bank, 0).name == u"Draft" && SlotOf(paths.bank, 0).patch == PatchBytes(further),
        "B02 editor: edit, rename own draft and save without a false conflict");
    const bool saved_in_place = SlotOf(paths.bank, 0).patch == PatchBytes(further) && shown_place() == u1;
    // Renamed: "Lead".
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(2), kActionY);
    TypeKeys(view, "Lead");
    view->lpVtbl->onKeyDown(view, 0, kKeyReturn, 0);
    Pump(100);
    const bool renamed = SlotOf(paths.bank, 0).name == u"Lead" && label_of(u1) == "U1 Lead";
    // The name field edits as a standard one. Right ends the initial selection at the end; Left at the start;
    // Home, End, Backspace and Delete act at the caret; Shift extends the selection.
    constexpr int kLeftKey = 11, kRightKey = 13, kBackKey = 1, kDeleteKey = 22, kShift = 1;
    const auto press = [&](int code, int modifiers = 0) { view->lpVtbl->onKeyDown(view, 0, code, modifiers); };
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(2), kActionY);
    press(kRightKey);
    TypeKeys(view, "1");
    press(kKeyReturn);
    Pump(100);
    const bool appended = SlotOf(paths.bank, 0).name == u"Lead1";
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(2), kActionY);
    press(kLeftKey);
    TypeKeys(view, "X");                            // XLead1
    press(kKeyHome);
    press(kRightKey, kShift);                       // "X" selected
    press(kDeleteKey);                              // Lead1
    press(kKeyEnd);
    press(kBackKey);                                // Lead
    press(kKeyReturn);
    Pump(100);
    const bool edited_in_place = SlotOf(paths.bank, 0).name == u"Lead" && label_of(u1) == "U1 Lead";
    Report(appended && edited_in_place,
           "name field: Right after the selection appends (\"Lead1\"); Left, Home, End, Shift+Right, Delete and Backspace edit at the caret");
    // Save as into U2, then Escape while the name is typed: nothing is written, U1 stays chosen.
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(1), kActionY);
    ClickRow(child, 1);
    TypeKeys(view, "Nope");
    view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
    Pump(100);
    const bool left_alone = !SlotOf(paths.bank, 1).used && shown_place() == u1;
    Report(other_sees && typed && starred && saved_in_place && renamed && left_alone,
           "the user's bank: another plug-in finds U1 in it; \"U1\", \"u90\" and \"45\" are patches typed, \"U91\" and \"91\" none; U1 edited and saved again goes into its own slot at once; renamed \"Lead\" the host names it so; Save as with Escape while the name is typed writes nothing");

    // The project: U1 as it is now, with its name. The slot emptied (Empty, then sure of it) - a project made afterwards
    // still sounds as it did: it brings U1's patch and name, and the window marks it as not in the bank.
    const std::vector<unsigned char> project = plugin.State();
    // A regular load of a user slot must never write its unsaved draft into the bank.
    TurnWheelAt(child, CellX(4), CellY(kFeedbackRow), 1);
    Pump(100);
    const auto unsaved_user = plugin.State();
    const auto undo_user = [&](bool redo) {
        const bool accepted = view->lpVtbl->onKeyDown(view, u'z', 0, redo ? 5 : 4) == Steinberg_kResultTrue;
        Pump(140);
        return accepted;
    };
    ClickAt(child, kPreviousX, kTopMiddle);
    Pump(160);
    // The preset before U1 is the list's last, 128 Blank (decision 29): one of Patch's, and the draft goes as with any other.
    const auto new_shown = [&]() { return controller->lpVtbl->getParamNormalized(controller, kNewPatchParameter); };
    const bool user_away = shown_place() == kBlankPlace && new_shown() == 0.0 && PresetsIn(plugin.State()).Playing() == 911;
    const bool user_undo = undo_user(false) && shown_place() == u1 && new_shown() == 0.0 && plugin.State() == unsaved_user;
    const bool user_redo = undo_user(true) && shown_place() == kBlankPlace && new_shown() == 0.0;
    ClickAt(child, kNextX, kTopMiddle);
    Pump(160);
    const bool user_stored = shown_place() == u1 && new_shown() == 0.0 && plugin.State() == project && unsaved_user != project;
    Report(user_away && user_undo && user_redo && user_stored && SlotOf(paths.bank, 0).patch == PatchBytes(further),
           "Recall: U1 switches away %d, undo %d, redo %d, return to saved U1 %d; bank untouched", user_away, user_undo, user_redo, user_stored);
    ClickAt(child, kNameX, kTopMiddle);
    ClickAt(child, ActionX(4), kActionY);
    const POINT sure = MenuItemOf(ActionX(4), kActionY, 0, 1);
    ClickAt(child, sure.x, sure.y);
    Pump(100);
    const bool emptied = SlotOf(paths.bank, 0).read && !SlotOf(paths.bank, 0).used && label_of(u1) == "U1 (empty)";
    Instance later;
    bool brought = false;
    if (later.Make(module, host, nullptr)) {
        Stream stream;
        stream.bytes = project;
        const bool taken = later.component->lpVtbl->setState(later.component, stream.AsStream()) == Steinberg_kResultOk;
        stream.at = 0;
        later.controller->lpVtbl->setComponentState(later.controller, stream.AsStream());
        Steinberg_Vst_String128 text = {};
        later.controller->lpVtbl->getParamStringByValue(later.controller, kPatchParameter, NormalizedOf(u1), text);
        std::vector<std::pair<int, ud::Patch>> brought_patches;
        const int count = EditedIn(later.State(), &brought_patches);
        brought = taken && Narrow(text) == "U1 Lead" && count == 1 && brought_patches[0].first == 1001
            && PatchBytes(brought_patches[0].second) == PatchBytes(further);
        later.Free();
    }
    const bool gone = close();
    Report(emptied && brought && gone,
           "Empty U1: the bank's slot is free, the host names it \"U1 (empty)\"; a project saved before brings U1 back as it was - its patch and its name - though the bank no longer has it; then the plug-in is let go of and holds nothing of the host's");
}

// ---- checks: the tempo ---------------------------------------------------------------------------------------------------

/// A patch's tempo as the description has it (multitap_vst3.cpp, "what a project keeps", version 6): the tempo, then the
/// notes of the eight TIMEs, TAPs and SPEEDs.
std::vector<unsigned char> TempoBytes(float bpm, int time_band = -1, int time_note = 0, int speed_band = -1, int speed_note = 0) {
    std::vector<unsigned char> bytes;
    PushFloat(bytes, bpm);
    for (int field = 0; field < 3; ++field) {
        for (int band = 0; band < 8; ++band) {
            int note = 0;
            note = field == 0 && band == time_band ? time_note : note;
            note = field == 2 && band == speed_band ? speed_note : note;
            bytes.push_back(static_cast<unsigned char>(note));
        }
    }
    return bytes;
}

/// The tempo a state keeps with an edited patch, by the patch's number; empty: none.
std::vector<unsigned char> TempoIn(const std::vector<unsigned char>& state, int number) {
    if (state.size() < 28 || TakeNumber(state.data() + 4) < 6) {
        return {};
    }
    const std::size_t at = 28 + TakeNumber(state.data() + 24) * 20;
    const std::size_t record = TakeNumber(state.data() + at), count = TakeNumber(state.data() + at + 4);
    if (record < 404 || state.size() < at + 8 + record * count) {
        return {};
    }
    for (std::size_t index = 0; index < count; ++index) {
        const unsigned char* from = state.data() + at + 8 + index * record;
        if (static_cast<int>(TakeNumber(from)) == number) {
            return std::vector<unsigned char>(from + 4 + 372, from + 4 + 372 + 28);
        }
    }
    return {};
}
#endif  // _WIN32: the checks that drive a Win32 window

// ---- the arrival map's honest layout -------------------------------------------------------------------------------------

/// graph::Spread alone: circles keep their true pan and time unless they would cover each other, and then move apart
/// only along the way they really differ; taps on one point form a stack.
void CheckGraphSpread() {
    const auto spread = [](int count, double* x, double* y, const bool* use, int fixed, int* stack, int* size) {
        graph::Spread(count, x, y, use, fixed, 15.0, 1.5, stack, size);
    };
    const double need = 2 * 15.0 * graph::kShare;
    bool use[8] = {true, true, true, true, true, true, true, true};
    int stack[8] = {}, size[8] = {};
    {   // the same pan, 5 ms apart: one above the other, symmetric about the middle, the later one on top
        double x[2] = {100, 100}, y[2] = {200, 195};
        spread(2, x, y, use, -1, stack, size);
        const bool vertical = std::fabs(x[0] - 100) < 1e-9 && std::fabs(x[1] - 100) < 1e-9;
        const bool apart = std::fabs((y[0] - y[1]) - need) < 1e-6 && std::fabs((y[0] + y[1]) / 2 - 197.5) < 1e-9;
        Report(vertical && apart && y[1] < y[0] && stack[0] < 0, "Map layout: same pan stacks vertically (%.2f apart), later above, pan untouched", y[0] - y[1]);
    }
    {   // the same time, a little pan apart: side by side, the time untouched
        double x[2] = {100, 104}, y[2] = {200, 200};
        spread(2, x, y, use, -1, stack, size);
        Report(std::fabs(y[0] - 200) < 1e-9 && std::fabs(y[1] - 200) < 1e-9 && std::fabs((x[1] - x[0]) - need) < 1e-6 && x[1] > x[0],
               "Map layout: same time sets them side by side (%.2f apart), time untouched", x[1] - x[0]);
    }
    {   // both differ a little: apart along their true direction
        double x[2] = {100, 103}, y[2] = {200, 196};
        spread(2, x, y, use, -1, stack, size);
        const double dx = x[1] - x[0], dy = y[1] - y[0], d = std::hypot(dx, dy);
        Report(std::fabs(d - need) < 1e-6 && std::fabs(dx / d - 0.6) < 1e-9 && std::fabs(dy / d + 0.8) < 1e-9,
               "Map layout: a little of both moves them diagonally along (0.60, -0.80): (%.2f, %.2f)", dx / d, dy / d);
    }
    {   // far apart: untouched
        double x[2] = {100, 160}, y[2] = {200, 200};
        spread(2, x, y, use, -1, stack, size);
        Report(x[0] == 100 && x[1] == 160 && y[0] == 200 && y[1] == 200, "Map layout: circles that do not touch stay on their points");
    }
    {   // on one point: a stack on the true point
        double x[3] = {100, 100.5, 200}, y[3] = {200, 200.3, 100};
        spread(3, x, y, use, -1, stack, size);
        Report(stack[0] == 0 && stack[1] == 0 && stack[2] < 0 && size[0] == 2 && x[0] == 100 && x[1] == 100 && y[1] == 200,
               "Map layout: taps on one point form a stack of %d on the lowest tap's point", size[0]);
    }
    {   // three on one point: a larger circle, which a neighbour gives way to
        double x[4] = {100, 100, 100, 100}, y[4] = {200, 200, 200, 190};
        spread(4, x, y, use, -1, stack, size);
        const double big = graph::StackRadius(15.0, 3);
        Report(size[0] == 3 && std::fabs(big - 19.2) < 1e-9 && std::fabs((y[0] - y[3]) - (big + 15.0) * graph::kShare) < 1e-6 && x[3] == 100,
               "Map layout: a stack of three grows to r %.1f; a neighbour on its pan sits %.2f above", big, y[0] - y[3]);
    }
    {   // a dragged circle never moves; the other gives way by the whole amount
        double x[2] = {100, 100}, y[2] = {200, 195};
        spread(2, x, y, use, 1, stack, size);
        Report(x[1] == 100 && y[1] == 195 && std::fabs((y[0] - y[1]) - need) < 1e-6, "Map layout: the dragged circle stays under the mouse");
    }
    {   // a tap in the tray takes no part
        bool partial[2] = {true, false};
        double x[2] = {100, 100}, y[2] = {200, 200};
        spread(2, x, y, partial, -1, stack, size);
        Report(x[0] == 100 && y[0] == 200 && x[1] == 100 && stack[0] < 0 && stack[1] < 0, "Map layout: a tap in the tray is left out");
    }
    // Bloom: a hovered group opens, each tap with a gap of 8 to the next.
    {   // two on one point: a fan above it, the lower number on the left, 32 from the point and from each other
        double x[2] = {100, 100}, y[2] = {200, 200};
        const double tx[2] = {100, 100}, ty[2] = {200, 200};
        const bool member[2] = {true, true};
        graph::Bloom(2, x, y, tx, ty, member, 12.0, 8.0, 1.5, 0.0);
        const bool fan = x[0] < 100 && x[1] > 100 && y[0] < 200 && y[1] < 200 && std::fabs(std::hypot(x[0] - 100, y[0] - 200) - 32) < 1e-6
            && std::fabs(std::hypot(x[1] - x[0], y[1] - y[0]) - 32) < 1e-6 && std::fabs((x[0] + x[1]) / 2 - 100) < 1e-9;
        Report(fan, "Map bloom: a stack of two fans out above its point, lower number left, a gap of 8 (%.1f,%.1f / %.1f,%.1f)", x[0], y[0], x[1], y[1]);
    }
    {   // at the top of the map the fan opens downwards
        double x[2] = {100, 100}, y[2] = {20, 20};
        const double tx[2] = {100, 100}, ty[2] = {20, 20};
        const bool member[2] = {true, true};
        graph::Bloom(2, x, y, tx, ty, member, 12.0, 8.0, 1.5, 10.0);
        Report(y[0] > 20 && y[1] > 20, "Map bloom: near the top of the map the fan opens downwards (y %.1f, %.1f)", y[0], y[1]);
    }
    {   // nearly the same, the same pan: further apart up and down, still on their pan, about their middle
        double x[2] = {100, 100}, y[2] = {209.25, 185.75};
        const double tx[2] = {100, 100}, ty[2] = {200, 195};
        const bool member[2] = {true, true};
        graph::Bloom(2, x, y, tx, ty, member, 15.0, 8.0, 1.5, 0.0);
        Report(x[0] == 100 && x[1] == 100 && std::fabs((y[0] - y[1]) - 38) < 1e-6 && std::fabs((y[0] + y[1]) / 2 - 197.5) < 1e-6 && y[1] < y[0],
               "Map bloom: the same pan opens up and down on that pan (%.1f apart), the later above", y[0] - y[1]);
    }
    {   // three on one point: an arc, the middle one straight above; a circle outside the group stays
        double x[4] = {100, 100, 100, 300}, y[4] = {200, 200, 200, 200};
        const double tx[4] = {100, 100, 100, 300}, ty[4] = {200, 200, 200, 200};
        const bool member[4] = {true, true, true, false};
        graph::Bloom(4, x, y, tx, ty, member, 12.0, 8.0, 1.5, 0.0);
        const bool arc = std::fabs(x[1] - 100) < 1e-9 && std::fabs(y[1] - 168) < 1e-6 && x[0] < 100 && x[2] > 100
            && std::fabs(std::hypot(x[1] - x[0], y[1] - y[0]) - 32) < 1e-6 && x[3] == 300 && y[3] == 200;
        Report(arc, "Map bloom: three on one point open on an arc, the middle one above; others stay");
    }
    // Links between touching circles loop out through free space (0.4.5).
    {
        const auto clear_of = [](const graph::Cubic& c, double x, double y, double r) {
            double farthest = 0;
            for (int k = 0; k <= 64; ++k) {
                double px = 0, py = 0;
                c.At(k / 64.0, px, py);
                farthest = std::max(farthest, std::hypot(px - x, py - y) - r);
            }
            return farthest;
        };
        // a map from 0 to 600 (its middle at 300), from `top` down to 1000
        const auto room_of = [](double top) {
            graph::LoopRoom room;
            room.left = 0;
            room.right = 600;
            room.top = top;
            room.bottom = 1000;
            return room;
        };
        const auto middle_of = [](const graph::Cubic& c, double& x, double& y) { c.At(0.5, x, y); };
        const bool hidden = graph::HiddenLink(100, 200, 15, 100, 200, 15, 12) && graph::HiddenLink(100, 200, 15, 123, 200, 15, 12)
            && graph::HiddenLink(100, 200, 15, 138, 200, 15, 12) && !graph::HiddenLink(100, 200, 15, 150, 200, 15, 12);
        Report(hidden, "Map loop: a link is hidden in a stack, between touching circles and 8 apart; not 20 apart");
        // out of a stack: from the centre back to it, its middle straight up 18 beyond the circle, the two legs apart
        const graph::Cubic up = graph::LoopPath(100, 200, 15, 100, 200, 15, 18, 0, room_of(0));
        double mx = 0, my = 0, ax = 0, ay = 0, bx = 0, by = 0;
        middle_of(up, mx, my);
        up.At(0.2, ax, ay);
        up.At(0.8, bx, by);
        const bool stack_up = up.x0 == 100 && up.y0 == 200 && up.x3 == 100 && up.y3 == 200 && std::fabs(mx - 100) < 1e-9
            && std::fabs(my - 167) < 1e-9 && ax < 100 - 8 && bx > 100 + 8 && ay < 200 - 15 && by < 200 - 15;
        Report(stack_up, "Map loop: out of a stack it rises straight up to %.1f, round (legs at x %.1f and %.1f)", my, ax, bx);
        // a line up and to the right of the stack: the loop goes up and to the left; one up-left: up-right; one straight
        // up: neither diagonal keeps 60 degrees from it - to the side towards the middle
        graph::LoopRoom up_right_busy = room_of(0), up_left_busy = room_of(0), up_busy = room_of(0);
        up_right_busy.Busy(1, -1);
        up_left_busy.Busy(-1, -1);
        up_busy.Busy(0, -40);
        middle_of(graph::LoopPath(100, 200, 15, 100, 200, 15, 18, 0, up_right_busy), mx, my);
        const bool up_left = std::fabs(mx - (100 - 33 * 0.70710678)) < 1e-6 && std::fabs(my - (200 - 33 * 0.70710678)) < 1e-6;
        middle_of(graph::LoopPath(100, 200, 15, 100, 200, 15, 18, 0, up_left_busy), ax, ay);
        const bool up_right = std::fabs(ax - (100 + 33 * 0.70710678)) < 1e-6 && ay < 200 - 20;
        middle_of(graph::LoopPath(100, 200, 15, 100, 200, 15, 18, 0, up_busy), bx, by);
        Report(up_left && up_right && std::fabs(bx - 133) < 1e-9 && std::fabs(by - 200) < 1e-9,
               "Map loop: beside another line it goes the next free way: up-left (%.1f, %.1f), up-right, towards the middle (%.1f, %.1f)", mx, my, bx,
               by);
        // at the top of the map it leans towards the middle, from either side
        middle_of(graph::LoopPath(100, 200, 15, 100, 200, 15, 18, 0, room_of(180)), mx, my);
        const bool leans = std::fabs(mx - 133) < 1e-9 && std::fabs(my - 200) < 1e-9;
        middle_of(graph::LoopPath(500, 200, 15, 500, 200, 15, 18, 0, room_of(180)), mx, my);
        Report(leans && std::fabs(mx - 467) < 1e-9, "Map loop: at the top a stack's loop leans towards the middle, from either side");
        // Expert Wide's hard-left stack at the top: no room above or to the left, its line to IN down and to the right -
        // the loop goes down
        graph::LoopRoom wall = room_of(190);
        wall.left = 86;
        wall.Busy(0.946, 0.324);
        middle_of(graph::LoopPath(100, 200, 12, 100, 200, 12, 14.4, 0, wall), mx, my);
        Report(std::fabs(mx - 100) < 1e-9 && std::fabs(my - 226.4) < 1e-9,
               "Map loop: at the top beside the left edge, its line down to the right - the loop goes down (%.1f, %.1f)", mx, my);
        // side by side: it bows up, clear of both circles; one above the other: towards the middle
        const graph::Cubic beside = graph::LoopPath(88, 200, 15, 112, 200, 15, 18, 0, room_of(0));
        middle_of(beside, mx, my);
        const bool bows_up = std::fabs(mx - 100) < 1e-9 && std::fabs(my - 167) < 1e-9 && clear_of(beside, 88, 200, 15) >= 18
            && clear_of(beside, 112, 200, 15) >= 18;
        middle_of(graph::LoopPath(100, 212, 15, 100, 188, 15, 18, 0, room_of(0)), mx, my);
        const bool towards = std::fabs(mx - 133) < 1e-9 && std::fabs(my - 200) < 1e-9;
        middle_of(graph::LoopPath(500, 212, 15, 500, 188, 15, 18, 0, room_of(0)), mx, my);
        Report(bows_up && towards && std::fabs(mx - 467) < 1e-9,
               "Map loop: side by side it bows up clear of both; one above the other, towards the middle of the map");
        // side by side at the top: down instead; two loops from one source into one stack part
        middle_of(graph::LoopPath(88, 200, 15, 112, 200, 15, 18, 0, room_of(180)), mx, my);
        const bool down = std::fabs(my - 233) < 1e-9;
        double fx = 0, fy = 0, sx = 0, sy = 0;
        middle_of(graph::LoopPath(100, 200, 15, 100, 200, 15, 18, -0.35, room_of(0)), fx, fy);
        middle_of(graph::LoopPath(100, 200, 15, 100, 200, 15, 18, 0.35, room_of(0)), sx, sy);
        Report(down && fx < 100 - 8 && sx > 100 + 8 && std::fabs(fy - sy) < 1e-9,
               "Map loop: at the top two circles side by side loop down; two loops out of one stack fan out (x %.1f, %.1f)", fx, sx);
    }
}

#if defined(_WIN32)
/// Where a colour shows as a filled circle: the centre of its densest patch of pixels in `area`.
bool DiscAt(const Picture& picture, RECT area, COLORREF colour, int tolerance, double& cx, double& cy) {
    const auto matches = [&](int x, int y) {
        const std::uint8_t* p = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
        return std::abs(p[0] - GetRValue(colour)) <= tolerance && std::abs(p[1] - GetGValue(colour)) <= tolerance
            && std::abs(p[2] - GetBValue(colour)) <= tolerance;
    };
    int best = 0, bx = 0, by = 0;
    for (int y = area.top + 4; y < area.bottom - 4; ++y) {
        for (int x = area.left + 4; x < area.right - 4; ++x) {
            if (!matches(x, y)) {
                continue;
            }
            int count = 0;
            for (int dy = -4; dy <= 4; ++dy) {
                for (int dx = -4; dx <= 4; ++dx) {
                    count += matches(x + dx, y + dy) ? 1 : 0;
                }
            }
            if (count > best) {
                best = count;
                bx = x;
                by = y;
            }
        }
    }
    if (best < 30) {
        return false;
    }
    double sx = 0, sy = 0;
    int n = 0;
    for (int y = by - 14; y <= by + 14; ++y) {
        for (int x = bx - 14; x <= bx + 14; ++x) {
            if (x >= area.left && x < area.right && y >= area.top && y < area.bottom && matches(x, y) && (x - bx) * (x - bx) + (y - by) * (y - by) <= 14 * 14) {
                sx += x;
                sy += y;
                ++n;
            }
        }
    }
    cx = sx / n;
    cy = sy / n;
    return true;
}

/// The solid part of a filled circle of `colour` around (cx, cy): its leftmost, top, rightmost and bottom pixels, counting
/// only pixels deep inside the colour, so that thin lines and rings of the same colour leave it alone.
struct Extent {
    int left, top, right, bottom;
    double bottom_middle;                           // the middle of its lowest row: the circle's centre in x
};
Extent SolidExtent(const Picture& picture, double cx, double cy, int reach, COLORREF colour, int tolerance) {
    const auto matches = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= picture.width || y >= picture.height) {
            return false;
        }
        const std::uint8_t* p = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
        return std::abs(p[0] - GetRValue(colour)) <= tolerance && std::abs(p[1] - GetGValue(colour)) <= tolerance
            && std::abs(p[2] - GetBValue(colour)) <= tolerance;
    };
    const auto solid = [&](int x, int y) {
        int count = 0;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                count += matches(x + dx, y + dy) ? 1 : 0;
            }
        }
        return count >= 23;
    };
    Extent extent{1 << 20, 1 << 20, -1, -1, 0.0};
    for (int y = static_cast<int>(cy) - reach; y <= static_cast<int>(cy) + reach; ++y) {
        for (int x = static_cast<int>(cx) - reach; x <= static_cast<int>(cx) + reach; ++x) {
            if (solid(x, y)) {
                extent.left = std::min(extent.left, x);
                extent.top = std::min(extent.top, y);
                extent.right = std::max(extent.right, x);
                extent.bottom = std::max(extent.bottom, y);
            }
        }
    }
    double sum = 0.0;
    int n = 0;
    for (int x = static_cast<int>(cx) - reach; x <= static_cast<int>(cx) + reach; ++x) {
        if (solid(x, extent.bottom)) {
            sum += x;
            ++n;
        }
    }
    extent.bottom_middle = n ? sum / n : -1.0;
    return extent;
}

/// The arrival maps in the window: tap 6 made a copy of tap 5 (both listen to tap 4 in 611) stacks on tap 5's true
/// point, clicks go through the stack, a double click switches the tap on top; nearly the same taps touch along the
/// way they differ. In Expert Wide, Modern and Compact.
void CheckMapNodes(Module& module, HostContext& host, const Paths& paths) {
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Map nodes: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Map nodes: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    if (!child) {
        Report(false, "Map nodes: window");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    Pump(100);
    const auto tap = [&](int band) {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) return edit.second.band[band];
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[band];
    };
    const auto feed = [&]() {
        float in[512], left[512], right[512];
        for (int i = 0; i < 512; ++i) in[i] = 0.0f;
        for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
        SendMessageW(child, WM_TIMER, 1, 0);
    };
    // Expert Wide: a value is typed where its number stands (x 223 + 120 per tap; rows 21 high from y 326).
    const auto type = [&](int band, int row, const char* text) {
        ClickAt(child, 223 + 120 * band, 326 + 21 * row);
        TypeKeys(view, text);
        view->lpVtbl->onKeyDown(view, 0, kKeyReturn, 0);
        feed();
    };
    constexpr int kTimeRow = 0, kTapRow = 4, kPanRow = 7;
    const auto wide_select = [&](int band) { ClickAt(child, 194 + 120 * band, 301); };
    const auto wide_selected = [&](int band) { return PixelIs(PictureOf(child, false), 153 + 120 * band, 300, RGB(40, 85, 79)); };
    const RECT wide_map = {20, 90, 800, 280};
    const COLORREF wide_accent = RGB(106, 241, 207);

    // tap 6 out of the way first, so that tap 5 stands alone on its true point
    type(5, kPanRow, "l10");
    wide_select(4);
    double ax = 0, ay = 0;
    const Picture alone_picture = PictureOf(child, false);
    const bool alone = DiscAt(alone_picture, wide_map, wide_accent, 6, ax, ay);
    // tap 6 becomes a copy of tap 5
    type(5, kTimeRow, "310");
    type(5, kTapRow, "40.2");
    type(5, kPanRow, "c");
    const bool copied = tap(5).time_ms == tap(4).time_ms && tap(5).tap == tap(4).tap && tap(5).pan == tap(4).pan && tap(5).connect == tap(4).connect;
    wide_select(4);
    double sx = 0, sy = 0;
    const Picture stacked = save("map_wide_stack.png");
    const bool found = DiscAt(stacked, wide_map, wide_accent, 6, sx, sy);
    // the tap behind peeks out above and to the right, the label is wider: the stack's lowest row is tap 5's alone
    const Extent alone_edges = SolidExtent(alone_picture, ax, ay, 24, wide_accent, 6);
    const Extent stack_edges = SolidExtent(stacked, sx, sy, 24, wide_accent, 6);
    const bool on_point = alone && found && std::fabs(stack_edges.bottom_middle - alone_edges.bottom_middle) <= 1.0
        && std::abs(stack_edges.bottom - alone_edges.bottom) <= 1;
    // clicks go through the stack
    ClickAt(child, static_cast<int>(sx), static_cast<int>(sy));
    const bool to_six = wide_selected(5);
    ClickAt(child, static_cast<int>(sx), static_cast<int>(sy));
    const bool back_to_five = wide_selected(4);
    // the two lines from tap 4 into the stack fan out: both show on either side of the straight way
    wide_select(3);
    double px = 0, py = 0;
    const bool parent = DiscAt(PictureOf(child, false), wide_map, wide_accent, 6, px, py);
    wide_select(4);
    const Picture fan = PictureOf(child, false);
    const double mx = (px + ax) / 2, my = (py + ay) / 2, length = std::hypot(ax - px, ay - py);
    const double nx = -(ay - py) / length, ny = (ax - px) / length;
    const auto bright = [&](double x, double y) {
        const std::uint8_t* p = fan.rgb.data() + (static_cast<std::size_t>(y + 0.5) * fan.width + static_cast<int>(x + 0.5)) * 3;
        return p[0] + p[1] + p[2];
    };
    const auto line_near = [&](double offset) {
        int best = 0;
        for (double d = -2.0; d <= 2.0; d += 0.5) best = std::max(best, bright(mx + nx * (offset + d), my + ny * (offset + d)));
        return best;
    };
    const int background = bright(mx + nx * 12, my + ny * 12);
    const bool both_lines = parent && line_near(-4) > background + 60 && line_near(4) > background + 60;
    Report(alone && copied && on_point && to_six && back_to_five && both_lines,
           "Map Wide: tap 6 copies tap 5 %d, stack on 5's true point %d (x %.1f/%.1f, bottom %d/%d), click to 6 %d, back to 5 %d, both lines show %d",
           copied, on_point, stack_edges.bottom_middle, alone_edges.bottom_middle, stack_edges.bottom, alone_edges.bottom, to_six, back_to_five,
           both_lines);
    // a double click switches the tap on top, not the next one
    DoubleClickAt(child, static_cast<int>(sx), static_cast<int>(sy));
    feed();
    const bool five_off = !tap(4).on && tap(5).on && wide_selected(4);
    DoubleClickAt(child, static_cast<int>(sx), static_cast<int>(sy));
    feed();
    const bool five_on = tap(4).on && tap(5).on;
    Report(five_off && five_on, "Map Wide: double-click on the stack switches its top tap off %d and on %d", five_off, five_on);
    // nearly the same: heard a little later (TAP 46 % of the group's 310 ms, 18 ms later) stands above, the same pan;
    // a little pan apart stands beside, the same time. Tap 6 runs on tap 5's group time in 611, so TAP moves it.
    type(5, kTapRow, "46");
    wide_select(4);
    double x5 = 0, y5 = 0, x6 = 0, y6 = 0;
    const bool f5 = DiscAt(save("map_wide_above.png"), wide_map, wide_accent, 6, x5, y5);
    wide_select(5);
    const bool f6 = DiscAt(PictureOf(child, false), wide_map, wide_accent, 6, x6, y6);
    const double touch = 2 * 12.0 * graph::kShare;
    const bool above = f5 && f6 && std::fabs(x5 - x6) <= 1.5 && y6 < y5 && std::hypot(x6 - x5, y6 - y5) >= touch - 2 && std::fabs(x5 - ax) <= 1.5;
    Report(above, "Map Wide: 18 ms later stands above on the same pan (dx %.1f, dy %.1f), tap 5 keeps its pan", x6 - x5, y6 - y5);
    type(5, kTapRow, "40.2");
    type(5, kPanRow, "r0.3");
    wide_select(4);
    const bool g5 = DiscAt(save("map_wide_beside.png"), wide_map, wide_accent, 6, x5, y5);
    wide_select(5);
    const bool g6 = DiscAt(PictureOf(child, false), wide_map, wide_accent, 6, x6, y6);
    const bool beside = g5 && g6 && std::fabs(y5 - y6) <= 1.5 && x6 > x5 && std::hypot(x6 - x5, y6 - y5) >= touch - 2 && std::fabs(y5 - ay) <= 1.5;
    Report(beside, "Map Wide: a little to the right stands beside at the same time (dx %.1f, dy %.1f), tap 5 keeps its time", x6 - x5, y6 - y5);
    // back to the copy for Modern and Compact
    type(5, kPanRow, "c");
    wide_select(4);

    // Modern: the map's circles are larger; its accent is the look's (read from the selected tap key)
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 141);
    Pump(50);
    ClickAt(child, 754 + 42 * 4 + 19, 133);           // tap key 5
    Picture modern = PictureOf(child, false);
    const std::uint8_t* key = modern.rgb.data() + (static_cast<std::size_t>(122) * modern.width + 754 + 42 * 4 + 6) * 3;
    const COLORREF modern_accent = RGB(key[0], key[1], key[2]);
    const auto modern_selected = [&](int band) {
        const Picture pic = PictureOf(child, false);
        return PixelIs(pic, 754 + 42 * band + 6, 122, modern_accent);
    };
    const RECT modern_map = {80, 130, 715, 470};
    double mx5 = 0, my5 = 0;
    const bool m_found = DiscAt(save("map_modern_stack.png"), modern_map, modern_accent, 8, mx5, my5);
    ClickAt(child, static_cast<int>(mx5), static_cast<int>(my5));
    const bool m_six = modern_selected(5);
    ClickAt(child, static_cast<int>(mx5), static_cast<int>(my5));
    const bool m_five = modern_selected(4);
    Report(m_found && m_six && m_five, "Map Modern: stack found %d (%.1f,%.1f), click to 6 %d, back to 5 %d", m_found, mx5, my5, m_six, m_five);

    // Compact: the circles carry their tap's own colour; the selected band's column is tinted
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 93);
    Pump(50);
    const auto compact_select = [&](int band) { ClickAt(child, 88 + 66 * band + 20, 285); };
    const auto compact_selected = [&](int band) {
        const Picture pic = PictureOf(child, false);
        int tinted = 0;
        for (int y = 300; y < 560; ++y) tinted += PixelIs(pic, 88 + 66 * band + 4, y, RGB(50, 43, 31)) ? 1 : 0;
        return tinted > 200;
    };
    compact_select(4);
    const auto fill_of = [](int band, float level) {
        const double share = 0.35 + 0.065 * level;
        const auto part = [share](int from, int to) { return static_cast<int>(from + (to - from) * share + 0.5); };
        const COLORREF hue = kBandHues[band];
        return RGB(part(28, GetRValue(hue)), part(28, GetGValue(hue)), part(34, GetBValue(hue)));
    };
    const RECT compact_map = {14, 60, 614, 262};
    double cx5 = 0, cy5 = 0;
    const bool c_found = DiscAt(save("map_compact_stack.png"), compact_map, fill_of(4, tap(4).level), 3, cx5, cy5);
    ClickAt(child, static_cast<int>(cx5), static_cast<int>(cy5));
    const bool c_six = compact_selected(5);
    ClickAt(child, static_cast<int>(cx5), static_cast<int>(cy5));
    const bool c_five = compact_selected(4);
    // nearly the same in Compact: heard a little later, one above the other on the same pan
    DoubleClickAt(child, kViewButtonX, kTopMiddle);                    // back to the large look last used (Modern), then Expert Wide to type
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 69);
    Pump(50);
    type(5, kTapRow, "46");
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 93);
    Pump(50);
    double c5x = 0, c5y = 0, c6x = 0, c6y = 0;
    compact_select(4);
    const Picture compact_near = save("map_compact_above.png");
    const bool h5 = DiscAt(compact_near, compact_map, fill_of(4, tap(4).level), 3, c5x, c5y);
    const bool h6 = DiscAt(compact_near, compact_map, fill_of(5, tap(5).level), 3, c6x, c6y);
    const bool c_above = h5 && h6 && std::fabs(c5x - c6x) <= 1.5 && c6y < c5y;
    Report(c_found && c_six && c_five && c_above, "Map Compact: stack found %d, click to 6 %d, back to 5 %d, 18 ms later above %d (dx %.1f, dy %.1f)",
           c_found, c_six, c_five, c_above, c6x - c5x, c6y - c5y);
    close();
}

/// The QR code About shows: the page to support the plug-in (version 3-M, a row a word, the first module the lowest bit).
constexpr std::uint32_t kSupportCodeRows[29] = {0x1FC5A57Fu, 0x10483E41u, 0x1757565Du, 0x1740E15Du, 0x1747E95Du, 0x105A2541u, 0x1FD5557Fu, 0x001ED700u, 0x13F36BD1u, 0x1FE5D69Fu, 0x1156F2EEu, 0x1AFAA1A6u, 0x08A3A0EAu, 0x1FEEE307u, 0x173581DDu, 0x1947592Du, 0x081B7172u, 0x1BC795B9u, 0x1514FE50u, 0x193BB304u, 0x13F32F6Bu, 0x111DEB00u, 0x175A8B7Fu, 0x09165241u, 0x0BFBEF5Du, 0x1020A85Du, 0x1E1EEE5Du, 0x1BD29841u, 0x0B123D7Fu};

/// A hovered group opens (0.3.2): in Expert Wide, Modern and Compact the stack of taps 5 and 6 (6 a copy of 5 in 611)
/// waits a moment, then fans out - each tap its own circle, 2r + 8 from the point -; a click there picks a tap; the
/// mouse gone, the stack closes on its true point with the picked tap on top.
void CheckMapBloom(Module& module, HostContext& host, const Paths& paths) {
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Map bloom: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Map bloom: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    if (!child) {
        Report(false, "Map bloom: window");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    const auto feed = [&]() {
        float in[512], left[512], right[512];
        for (int i = 0; i < 512; ++i) in[i] = 0.0f;
        for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
        SendMessageW(child, WM_TIMER, 1, 0);
    };
    const auto hover = [&](int x, int y) { SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(x, y)); };
    // The window's timer by hand, as the tooltips' checks do: Pump would also hand it the mouse's leaving the window,
    // which a mouse over a window on the screen does not send.
    const auto settle = [&]() {
        for (int tick = 0; tick < 10; ++tick) {
            Sleep(45);
            SendMessageW(child, WM_TIMER, 1, 0);
        }
    };
    Pump(100);
    const auto type = [&](int band, int row, const char* text) {
        ClickAt(child, 223 + 120 * band, 326 + 21 * row);
        TypeKeys(view, text);
        view->lpVtbl->onKeyDown(view, 0, kKeyReturn, 0);
        feed();
    };
    constexpr int kTimeRow = 0, kTapRow = 4, kPanRow = 7;
    const auto wide_select = [&](int band) { ClickAt(child, 194 + 120 * band, 301); };
    const auto wide_selected = [&](int band) { return PixelIs(PictureOf(child, false), 153 + 120 * band, 300, RGB(40, 85, 79)); };
    const RECT wide_map = {20, 90, 800, 280};
    const COLORREF wide_accent = RGB(106, 241, 207);
    // tap 6 aside, tap 5 alone on its true point; then 6 a copy of 5
    type(5, kPanRow, "l10");
    wide_select(4);
    double ax = 0, ay = 0;
    const bool alone = DiscAt(PictureOf(child, false), wide_map, wide_accent, 6, ax, ay);
    type(5, kTimeRow, "310");
    type(5, kTapRow, "40.2");
    type(5, kPanRow, "c");
    wide_select(4);
    const int px = static_cast<int>(ax + 0.5), py = static_cast<int>(ay + 0.5);
    // at once nothing moves: the group opens only after the mouse has rested on it
    hover(px, py);
    SendMessageW(child, WM_TIMER, 1, 0);
    double cx = 0, cy = 0;
    const bool waits = DiscAt(PictureOf(child, false), wide_map, wide_accent, 6, cx, cy) && std::hypot(cx - ax, cy - ay) < 5;
    settle();
    double bx = 0, by = 0;
    const bool opened = DiscAt(save("bloom_wide.png"), wide_map, wide_accent, 6, bx, by);
    const double distance = std::hypot(bx - ax, by - ay);
    const bool fanned = opened && std::fabs(distance - 32) < 5 && bx < ax - 10;
    // a click on tap 6's circle - the mirror image of 5's about the point - picks it
    const int sixth_x = static_cast<int>(2 * ax - bx + 0.5), sixth_y = static_cast<int>(by + 0.5);
    hover(sixth_x, sixth_y);
    ClickAt(child, sixth_x, sixth_y);
    feed();
    const bool picked = wide_selected(5);
    double dx6 = 0, dy6 = 0;
    const bool six_open = DiscAt(PictureOf(child, false), wide_map, wide_accent, 6, dx6, dy6) && std::hypot(dx6 - sixth_x, dy6 - sixth_y) < 5;
    // the mouse gone: closed on the true point, 6 on top
    hover(700, 270);
    settle();
    double ex = 0, ey = 0;
    const bool closed = DiscAt(save("bloom_wide_closed.png"), wide_map, wide_accent, 6, ex, ey) && std::hypot(ex - ax, ey - ay) < 5;
    Report(alone && waits && fanned && picked && six_open && closed,
           "Map bloom Wide: waits %d, opens %.1f from the point (tap 5 left) %d, a click picks 6 %d where it shows %d, closes back on the point %d",
           waits, distance, fanned, picked, six_open, closed);

    // Modern: circles of 15, so 38 from the point
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 141);
    Pump(50);
    ClickAt(child, 754 + 42 * 5 + 19, 133);           // tap key 6
    Picture modern = PictureOf(child, false);
    const std::uint8_t* key = modern.rgb.data() + (static_cast<std::size_t>(122) * modern.width + 754 + 42 * 5 + 6) * 3;
    const COLORREF modern_accent = RGB(key[0], key[1], key[2]);
    const RECT modern_map = {80, 130, 715, 470};
    double mx = 0, my = 0, mx2 = 0, my2 = 0;
    const bool m_found = DiscAt(modern, modern_map, modern_accent, 8, mx, my);
    hover(static_cast<int>(mx + 0.5), static_cast<int>(my + 0.5));
    settle();
    const bool m_open = DiscAt(save("bloom_modern.png"), modern_map, modern_accent, 8, mx2, my2);
    const double m_distance = std::hypot(mx2 - mx, my2 - my);
    hover(600, 450);
    settle();
    double mx3 = 0, my3 = 0;
    const bool m_closed = DiscAt(PictureOf(child, false), modern_map, modern_accent, 8, mx3, my3) && std::hypot(mx3 - mx, my3 - my) < 5;
    Report(m_found && m_open && std::fabs(m_distance - 38) < 6 && mx2 > mx + 10 && m_closed,
           "Map bloom Modern: tap 6 opens %.1f from the point, to the right %d; closes back %d", m_distance, mx2 > mx + 10, m_closed);

    // Compact: circles of 9 and their rings (11), so 30 from the point
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 93);
    Pump(50);
    ClickAt(child, 88 + 66 * 5 + 20, 285);            // band 6
    const auto fill_of = [](int band, float level) {
        const double share = 0.35 + 0.065 * level;
        const auto part = [share](int from, int to) { return static_cast<int>(from + (to - from) * share + 0.5); };
        const COLORREF hue = kBandHues[band];
        return RGB(part(28, GetRValue(hue)), part(28, GetGValue(hue)), part(34, GetBValue(hue)));
    };
    std::vector<std::pair<int, ud::Patch>> edits;
    EditedIn(plugin.State(), &edits);
    float level_6 = ud::kPedalPatches.patch[PlaceOfName("611")].band[5].level;
    for (const auto& edit : edits) {
        if (edit.first == 611) level_6 = edit.second.band[5].level;
    }
    const RECT compact_map = {14, 60, 614, 262};
    double kx = 0, ky = 0, kx2 = 0, ky2 = 0;
    const bool k_found = DiscAt(PictureOf(child, false), compact_map, fill_of(5, level_6), 3, kx, ky);
    hover(static_cast<int>(kx + 0.5), static_cast<int>(ky + 0.5));
    settle();
    const bool k_open = DiscAt(save("bloom_compact.png"), compact_map, fill_of(5, level_6), 3, kx2, ky2);
    const double k_distance = std::hypot(kx2 - kx, ky2 - ky);
    Report(k_found && k_open && std::fabs(k_distance - 30) < 6 && kx2 > kx + 8,
           "Map bloom Compact: tap 6 opens %.1f from the point, to the right %d", k_distance, kx2 > kx + 8);
    close();
}

/// Links between touching circles (0.4.5). In 332, Stereo Flanger + Stereo Delay, tap 1 listens to tap 3 and is heard
/// 4 ms after it: the two are one stack, "1·3", and the link from 3 to 1 had no length - one line seemed to lead to both.
/// It loops out of the stack now. In Expert Wide, Modern and Compact the map with tap 1 on and with tap 1 off (in the
/// tray) differ round the stack, outside its circles, by the loop alone; in Modern it rises above the stack.
void CheckMapLoops(Module& module, HostContext& host, const Paths& paths) {
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("332")) || !plugin.Start(48000.0)) {
        Report(false, "Map loops: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Map loops: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    if (!child) {
        Report(false, "Map loops: window");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    const auto feed = [&]() {
        float in[512], left[512], right[512];
        for (int i = 0; i < 512; ++i) in[i] = 0.0f;
        for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
        SendMessageW(child, WM_TIMER, 1, 0);
    };
    Pump(100);
    const auto first_on = [&]() {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 332) return edit.second.band[0].on;
        }
        return ud::kPedalPatches.patch[PlaceOfName("332")].band[0].on;
    };
    // What differs between the two pictures in the ring from `inner` to `outer` round (cx, cy), left of `right` from
    // the centre: how many pixels, and where they lie on average from the centre.
    struct Ring {
        int count = 0;
        double dx = 0, dy = 0;
    };
    const auto ring_difference = [](const Picture& with, const Picture& without, double cx, double cy, double inner, double outer, double right) {
        Ring ring;
        for (int y = static_cast<int>(cy - outer); y <= static_cast<int>(cy + outer); ++y) {
            for (int x = static_cast<int>(cx - outer); x <= static_cast<int>(cx + outer); ++x) {
                const double d = std::hypot(x - cx, y - cy);
                if (d < inner || d > outer || x - cx > right || x < 0 || y < 0 || x >= with.width || y >= with.height) {
                    continue;
                }
                const std::uint8_t* a = with.rgb.data() + (static_cast<std::size_t>(y) * with.width + x) * 3;
                const std::uint8_t* b = without.rgb.data() + (static_cast<std::size_t>(y) * without.width + x) * 3;
                if (std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 60) {
                    ++ring.count;
                    ring.dx += x - cx;
                    ring.dy += y - cy;
                }
            }
        }
        if (ring.count) {
            ring.dx /= ring.count;
            ring.dy /= ring.count;
        }
        return ring;
    };
    // One look: tap 3 picked (the stack's top), the picture; tap 1 off by a double click on its number, tap 3 picked
    // again, the picture; tap 1 back on. The stack is found by the colour of its circle. Before each picture the mouse
    // leaves the tap's number. Modern names the picked tap's time in a tag 20 to the right of its circle when no other
    // tap is near - for tap 3 alone, not in the stack -, so there only what lies left of it is compared: the loop
    // reaches 16 to either side.
    const auto rest = [&]() {
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(600, 450));
        for (int tick = 0; tick < 4; ++tick) {
            Sleep(30);
            SendMessageW(child, WM_TIMER, 1, 0);
        }
    };
    const auto compare = [&](const char* name, const char* off_name, const auto& select, const auto& toggle, RECT area, COLORREF fill,
                             int tolerance, double inner, double outer, double right, Ring& ring, bool& restored) {
        select(2);
        feed();
        rest();
        const Picture with = save(name);
        double cx = 0, cy = 0;
        const bool found = DiscAt(with, area, fill, tolerance, cx, cy);
        toggle(0);
        feed();
        const bool off = !first_on();
        select(2);
        feed();
        rest();
        const Picture without = save(off_name);
        toggle(0);
        feed();
        restored = first_on();
        select(2);
        feed();
        ring = ring_difference(with, without, cx, cy, inner, outer, right);
        return found && off;
    };

    // Expert Wide: circles of 11.6, the one behind 4 up and right; the loop reaches 12 + 14.4 from the centre
    const auto wide_select = [&](int band) { ClickAt(child, 194 + 120 * band, 301); };
    const auto wide_toggle = [&](int band) { DoubleClickAt(child, 194 + 120 * band, 301); };
    Ring wide;
    bool wide_back = false;
    const bool wide_ok = compare("map_loop_wide.png", "map_loop_wide_off.png", wide_select, wide_toggle, RECT{20, 90, 800, 280},
                                 RGB(106, 241, 207), 6, 19, 33, 99, wide, wide_back);
    Report(wide_ok && wide.count >= 20 && wide_back, "Map loop Wide: 3 -> 1 in the stack shows as a loop, %d pixels (at %.1f, %.1f), tap 1 back on %d",
           wide.count, wide.dx, wide.dy, wide_back);

    // Modern: circles of 15, the one behind 5 up and right, the picked ring at 19; the loop reaches 15 + 18 straight up
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 141);
    Pump(50);
    const auto modern_select = [&](int band) { ClickAt(child, 754 + 42 * band + 19, 133); };
    const auto modern_toggle = [&](int band) { DoubleClickAt(child, 754 + 42 * band + 19, 133); };
    modern_select(2);
    const Picture keys = PictureOf(child, false);
    const std::uint8_t* key = keys.rgb.data() + (static_cast<std::size_t>(122) * keys.width + 754 + 42 * 2 + 6) * 3;
    Ring modern;
    bool modern_back = false;
    const bool modern_ok = compare("map_loop_modern.png", "map_loop_modern_off.png", modern_select, modern_toggle, RECT{80, 130, 715, 470},
                                   RGB(key[0], key[1], key[2]), 8, 24, 39, 18, modern, modern_back);
    Report(modern_ok && modern.count >= 30 && modern.dy < -14 && std::fabs(modern.dx) < 8 && modern_back,
           "Map loop Modern: 3 -> 1 in the stack loops straight up, %d pixels (at %.1f, %.1f), tap 1 back on %d", modern.count, modern.dx,
           modern.dy, modern_back);
    // the stack opened under the mouse: 3 and 1 side by side, 8 apart - the loop bows over the pair
    const COLORREF modern_accent = RGB(key[0], key[1], key[2]);
    double ox = 0, oy = 0, px3 = 0, py3 = 0;
    const bool stack_found = DiscAt(PictureOf(child, false), RECT{80, 130, 715, 470}, modern_accent, 8, ox, oy);
    const auto settle = [&](int x, int y) {
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        for (int tick = 0; tick < 10; ++tick) {
            Sleep(45);
            SendMessageW(child, WM_TIMER, 1, 0);
        }
    };
    settle(static_cast<int>(ox + 0.5), static_cast<int>(oy + 0.5));
    const Picture opened = save("map_loop_modern_open.png");
    const bool moved = DiscAt(opened, RECT{80, 130, 715, 470}, modern_accent, 8, px3, py3) && std::hypot(px3 - ox, py3 - oy) > 10;
    settle(600, 450);
    Report(stack_found && moved, "Map loop Modern: the stack opens under the mouse (tap 3 from %.1f, %.1f to %.1f, %.1f)", ox, oy, px3, py3);

    // Compact: circles of 9 in their tap's colour, the one behind 3 up and right; the loop reaches 11 + 13.2
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 93);
    Pump(50);
    const auto compact_select = [&](int band) { ClickAt(child, 88 + 66 * band + 20, 285); };
    const auto compact_toggle = [&](int band) { DoubleClickAt(child, 88 + 66 * band + 20, 285); };
    const double share = 0.35 + 0.065 * ud::kPedalPatches.patch[PlaceOfName("332")].band[2].level;
    const auto part = [share](int from, int to) { return static_cast<int>(from + (to - from) * share + 0.5); };
    const COLORREF third = RGB(part(28, GetRValue(kBandHues[2])), part(28, GetGValue(kBandHues[2])), part(34, GetBValue(kBandHues[2])));
    Ring compact;
    bool compact_back = false;
    const bool compact_ok = compare("map_loop_compact.png", "map_loop_compact_off.png", compact_select, compact_toggle, RECT{14, 60, 614, 262},
                                    third, 3, 15, 30, 99, compact, compact_back);
    Report(compact_ok && compact.count >= 15 && compact_back, "Map loop Compact: 3 -> 1 in the stack shows as a loop, %d pixels (at %.1f, %.1f), tap 1 back on %d",
           compact.count, compact.dx, compact.dy, compact_back);
    close();
}

/// Matrix (0.4.1): a tap that is on reads as on at a glance - its number filled teal -, one that is off as off - its
/// number an outline, its column grey and hatched -; a filter that is off is a chip. 421: taps 5..8 off, LOW CUT of taps 3
/// and 4 off.
void CheckMatrixStates(Module& module, HostContext& host, const Paths& paths) {
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("421")) || !plugin.Start(48000.0)) {
        Report(false, "Matrix states: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Matrix states: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    if (!child) {
        Report(false, "Matrix states: window");
        close();
        return;
    }
    Pump(100);
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 117);                       // third item: Matrix
    Pump(50);
    float in[512], left[512], right[512];
    for (int i = 0; i < 512; ++i) in[i] = 0.0f;
    for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
    SendMessageW(child, WM_TIMER, 1, 0);
    const Picture picture = PictureOf(child, false);
    png::WriteRgb(paths.folder + "\\matrix_off.png", picture.rgb.data(), picture.width, picture.height);
    const auto count = [&](int x0, int y0, int x1, int y1, std::initializer_list<COLORREF> colours) {
        int n = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                for (const COLORREF colour : colours) {
                    if (PixelIs(picture, x, y, colour)) {
                        ++n;
                        break;
                    }
                }
            }
        }
        return n;
    };
    // tap 2 on: its number filled teal; tap 6 off: its column grey and hatched, from the header down; tap 3's LOW CUT a chip
    const int lit = count(363 - 50, 76, 363 + 20, 102, {RGB(0xd2, 0xea, 0xe2)});
    const int greyed = count(819 - 50, 130, 819 + 50, 560, {RGB(0xee, 0xf0, 0xed), RGB(0xdd, 0xe2, 0xdf)});
    const int greyed_on = count(705 - 50 - 228, 130, 705 + 50 - 228, 560, {RGB(0xee, 0xf0, 0xed), RGB(0xdd, 0xe2, 0xdf)});
    const int chip = count(477 - 22, 272, 477 + 22, 291, {RGB(0xe6, 0xe9, 0xe7)});
    const int no_chip = count(249 - 22, 272, 249 + 22, 291, {RGB(0xe6, 0xe9, 0xe7)});
    Report(lit > 400 && greyed > 20000 && greyed_on == 0 && chip > 300 && no_chip == 0,
           "Matrix states: an on tap's number filled (%d px), an off tap's column grey and hatched (%d px, none for an on tap), a filter off a chip (%d px, none for 0.1)",
           lit, greyed, chip);
    close();
}

/// Support (0.3.2): About shows the QR code of the support page, module for module, and a button; a click on either
/// opens the page (here: writes it to MULTITAP_LINK_LOG) and leaves the card open. The factory names the page too.
void CheckSupport(Module& module, HostContext& host, const Paths& paths) {
    Steinberg_PFactoryInfo about = {};
    module.factory->lpVtbl->getFactoryInfo(module.factory, &about);
    const bool factory_url = std::strcmp(about.url, "https://boosty.to/a_nee/donate") == 0;
    Instance plugin;
    if (!plugin.Make(module, host, nullptr)) {
        Report(false, "Support: create the plug-in");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Support: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    if (!child) {
        Report(false, "Support: window");
        close();
        return;
    }
    Pump(100);
    const std::string log = paths.folder + "\\links.txt";
    DeleteFileA(log.c_str());
    SetEnvironmentVariableA("MULTITAP_LINK_LOG", log.c_str());
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 225);                       // View > About Atavachron..., the last item
    const Picture card = PictureOf(child, false);
    png::WriteRgb(paths.folder + "\\about_support.png", card.rgb.data(), card.width, card.height);
    // The card is 540 x 412 in the middle: (290, 144); the code 90 square from (710, 162), 29 modules and 2 quiet each side.
    int wrong = 0;
    const double cell = 90.0 / 33.0;
    for (int row = 0; row < 29; ++row) {
        for (int col = 0; col < 29; ++col) {
            const int x = static_cast<int>(710 + (col + 2.5) * cell), y = static_cast<int>(162 + (row + 2.5) * cell);
            const std::uint8_t* p = card.rgb.data() + (static_cast<std::size_t>(y) * card.width + x) * 3;
            const int sum = p[0] + p[1] + p[2];
            const bool dark = (kSupportCodeRows[row] >> col & 1u) != 0;
            wrong += dark ? (sum < 200 ? 0 : 1) : (sum > 600 ? 0 : 1);
        }
    }
    ClickAt(child, 714, 529);                        // the button
    const bool still_open = AboutShown(PictureOf(child, false));
    ClickAt(child, 755, 207);                        // the code
    const bool open_after_code = AboutShown(PictureOf(child, false));
    const std::vector<unsigned char> written = FileBytes(log);
    const std::string links(written.begin(), written.end());
    ClickAt(child, 100, 100);                        // anywhere else closes the card
    const bool closed = !AboutShown(PictureOf(child, false));
    SetEnvironmentVariableA("MULTITAP_LINK_LOG", nullptr);
    Report(factory_url && AboutShown(card) && wrong == 0 && links == "https://boosty.to/a_nee/donate\nhttps://boosty.to/a_nee/donate\n" && still_open
               && open_after_code && closed,
           "Support: the factory's URL %d; About's QR code drawn module for module (%d wrong); the button and the code open the page (\"%s\"), the card stays %d/%d; a click beside closes it %d",
           factory_url, wrong, links.substr(0, links.find('\n')).c_str(), still_open, open_after_code, closed);
    close();
}

/// The user's bank under the maker's name: %APPDATA%\Arcane Harmonics\Atavachron\user.bank. A bank and favourites found
/// only where the pedal's editor kept them - %APPDATA%\MultiTap Delay - are copied over once and left there.
void CheckBankMove(Module& module, HostContext& host, const Paths& paths) {
    char kept_appdata[MAX_PATH] = {}, kept_bank[MAX_PATH] = {};
    GetEnvironmentVariableA("APPDATA", kept_appdata, MAX_PATH);
    GetEnvironmentVariableA("MULTITAP_USER_BANK", kept_bank, MAX_PATH);
    const std::string appdata = paths.folder + "\\appdata";
    const std::string old_folder = appdata + "\\MultiTap Delay", new_folder = appdata + "\\Arcane Harmonics\\Atavachron";
    for (const std::string& file : {new_folder + "\\user.bank", new_folder + "\\user.bank.favorites", old_folder + "\\user.bank",
                                    old_folder + "\\user.bank.favorites"}) {
        DeleteFileA(file.c_str());
    }
    RemoveDirectoryA(new_folder.c_str());
    RemoveDirectoryA((appdata + "\\Arcane Harmonics").c_str());
    CreateDirectoryA(appdata.c_str(), nullptr);
    CreateDirectoryA(old_folder.c_str(), nullptr);
    // An old bank as 0.3.0 wrote it: U1 "Moved Echo" (patch 511), and a favourite.
    std::vector<unsigned char> bank(16 + 90 * 500, 0);
    const auto put = [&](std::size_t at, std::uint32_t number) {
        for (int byte = 0; byte < 4; ++byte) bank[at + byte] = static_cast<unsigned char>(number >> (8 * byte));
    };
    std::memcpy(bank.data(), "UDUB", 4);
    put(4, 2);
    put(8, 90);
    put(12, 500);
    put(16, 1);
    const std::string moved = "Moved Echo";
    for (std::size_t sign = 0; sign < moved.size(); ++sign) bank[16 + 4 + 2 * sign] = static_cast<unsigned char>(moved[sign]);
    const std::vector<unsigned char> patch = PatchBytes(ud::kPedalPatches.patch[PlaceOfName("511")]);
    std::memcpy(bank.data() + 16 + 100, patch.data(), patch.size());
    const float bpm = 120.0f;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &bpm, 4);
    put(16 + 472, bits);
    std::vector<unsigned char> favourites = {'A', 'H', 'F', '1', 0, 0, 0, 0};
    const std::uint32_t starred = 611;
    for (int byte = 0; byte < 4; ++byte) favourites[4 + byte] = static_cast<unsigned char>(starred >> (8 * byte));
    const auto write = [](const std::string& path, const std::vector<unsigned char>& bytes) {
        FILE* file = std::fopen(path.c_str(), "wb");
        if (file == nullptr) return false;
        const bool whole = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
        std::fclose(file);
        return whole;
    };
    const bool written = write(old_folder + "\\user.bank", bank) && write(old_folder + "\\user.bank.favorites", favourites);
    SetEnvironmentVariableA("APPDATA", appdata.c_str());
    SetEnvironmentVariableA("MULTITAP_USER_BANK", nullptr);
    const auto first_user = [&]() {
        Instance plugin;
        std::string label;
        if (plugin.Make(module, host, nullptr)) {
            Steinberg_Vst_String128 text = {};
            plugin.controller->lpVtbl->getParamStringByValue(plugin.controller, kPatchParameter, NormalizedOf(kFactoryPlaces), text);
            label = Narrow(text);
        }
        plugin.Free();
        return label;
    };
    const std::string seen = first_user();
    const bool copied = FileBytes(new_folder + "\\user.bank") == bank && FileBytes(new_folder + "\\user.bank.favorites") == favourites;
    const bool left = FileBytes(old_folder + "\\user.bank") == bank && FileBytes(old_folder + "\\user.bank.favorites") == favourites;
    // Once only: a later change to the old bank does not come over again.
    bank[16 + 4] = 'N';
    write(old_folder + "\\user.bank", bank);
    const std::string again = first_user();
    SetEnvironmentVariableA("APPDATA", kept_appdata);
    SetEnvironmentVariableA("MULTITAP_USER_BANK", kept_bank);
    Report(written && seen == "U1 Moved Echo" && copied && left && again == "U1 Moved Echo",
           "the user's bank under the maker's name: 0.3.0's bank and favourites copied once to \"Arcane Harmonics\\Atavachron\" (%d), left in \"MultiTap Delay\" (%d); U1 read from the new place: \"%s\", later \"%s\"",
           copied, left, seen.c_str(), again.c_str());
}

/// Expression (0.3.1): the factory sheet's assignable controller as the twelfth parameter. The 25 patches marked
/// "(AC: ...)" lose the mark from their names and have a macro marked EXP from the start (0.8, the author's decision 24);
/// at 50 % - where a new plug-in has it - every patch plays to the bit as it is kept; a patch without a mark moves nothing
/// until the user sets one in the Macros page; the project keeps where it stands and the marks.
void CheckExpression(Module& module, HostContext& host, const Paths& paths) {
    {
        Instance plugin;
        if (!plugin.Make(module, host, nullptr)) {
            Report(false, "Expression: create the plug-in");
            return;
        }
        auto* controller = plugin.controller;
        Steinberg_Vst_ParameterInfo info = {};
        const bool described = controller->lpVtbl->getParameterInfo(controller, kParameters - 2, &info) == Steinberg_kResultOk
            && info.id == kExpressionParameter && Narrow(info.title) == "Expression" && Narrow(info.shortTitle) == "Expr"
            && Narrow(info.units) == "%" && info.stepCount == 0 && info.defaultNormalizedValue == 0.5
            && info.flags == Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate
            && controller->lpVtbl->getParamNormalized(controller, kExpressionParameter) == 0.5;
        const auto text_at = [&](int place, double value) {
            controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(place));
            Steinberg_Vst_String128 text = {};
            controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter, value, text);
            return Narrow(text);
        };
        const auto value_of = [&](const char* text, double& value) {
            std::vector<char16_t> wide = Wide(text);
            return controller->lpVtbl->getParamValueByString(controller, kExpressionParameter, wide.data(), &value) == Steinberg_kResultOk;
        };
        double typed = -1.0, plain = -1.0, nothing = -1.0;
        const std::string reverb = text_at(PlaceOfName("611"), 0.63), tape = text_at(PlaceOfName("511"), 0.25);
        const std::string both = text_at(PlaceOfName("532"), 1.0), none = text_at(PlaceOfName("011"), 0.5);
        const bool texts = reverb == "Reverb Time 63%" && tape == "Delay Time 25%" && both == "Modulation + Rate 100%" && none == "50%"
            && value_of("Delay Time 25%", typed) && typed == 0.25 && value_of("40", plain) && plain == 0.4
            && !value_of("loud", nothing) && !value_of("150%", nothing);
        int marked = 0, renamed = 0;
        for (int place = 0; place < kFactoryPlaces; ++place) {
            Steinberg_Vst_String128 text = {};
            controller->lpVtbl->getParamStringByValue(controller, kPatchParameter, NormalizedOf(place), text);
            const std::string title = Narrow(text);
            marked += title.find("(AC") != std::string::npos ? 1 : 0;
            const std::string original = ud::kFactoryPatchNames[ud::kPedalPatches.factory[place]].name;
            renamed += original.find(" - (AC: ") != std::string::npos && title == LabelOf(place) ? 1 : 0;
        }
        Report(described && texts && marked == 0 && renamed == 25,
               "Expression: the twelfth parameter, 0..1, 50%% for a new plug-in, can be automated; its text follows the patch (\"%s\", \"%s\", \"%s\", \"%s\") and is read back; %d names of 25 lose \"(AC: ...)\", %d keep it",
               reverb.c_str(), tape.c_str(), both.c_str(), none.c_str(), renamed, marked);
        plugin.Free();
    }

    // The sound: Expression arrives with the first block, as automation does.
    const auto hear = [&](int place, double expression, const Stereo& input) {
        Instance sound;
        Stereo out;
        if (sound.Make(module, host, nullptr) && sound.Recall(place) && sound.Start(48000.0)) {
            std::vector<Event> events;
            if (expression >= 0.0) {
                Event moved{0, -1};
                moved.expression = expression;
                events.push_back(moved);
            }
            out = Through(sound, input, {512}, events);
            sound.Stop();
        }
        sound.Free();
        return out;
    };
    const Stereo music = TestSound(48000.0, 4.0);
    // A click at 0.1 s: what follows it is the effect alone, the dry sound being one sample.
    Stereo click;
    click.Resize(static_cast<std::size_t>(3.0 * 48000.0));
    click.left[4800] = click.right[4800] = 0.5f;
    const Stereo reverb_kept = hear(PlaceOfName("611"), -1.0, music);
    const Stereo reverb_middle = hear(PlaceOfName("611"), 0.5, music);
    const Stereo reverb_long = hear(PlaceOfName("611"), 1.0, click);
    const Stereo reverb_short = hear(PlaceOfName("611"), 0.0, click);
    const Stereo reverb_click = hear(PlaceOfName("611"), 0.5, click);
    const auto tail = [](const Stereo& sound) {         // from 1 s on: 0.9 s after the click
        double energy = 0.0;
        for (std::size_t n = 48000; n < sound.size(); ++n) {
            energy += static_cast<double>(sound.left[n]) * sound.left[n] + static_cast<double>(sound.right[n]) * sound.right[n];
        }
        return energy;
    };
    const bool middle_kept = Compare(reverb_kept, reverb_middle).samples == 0 && reverb_kept.size() == music.size();
    const double kept_tail = tail(reverb_click), long_tail = tail(reverb_long), short_tail = tail(reverb_short);
    const bool reverb_time = AllNumbers(reverb_long) && long_tail > 1.5 * kept_tail && short_tail < 0.67 * kept_tail;
    // 511, its loops in milliseconds: Delay Time as the macro has it, half as long at the heel, twice at the toe.
    const auto first_echo = [](const Stereo& sound) {
        const std::size_t from = 4800 + 960;
        double loudest = 0.0;
        for (std::size_t n = from; n < sound.size(); ++n) {
            loudest = std::fmax(loudest, std::fabs(static_cast<double>(sound.left[n])) + std::fabs(static_cast<double>(sound.right[n])));
        }
        for (std::size_t n = from; n < sound.size(); ++n) {
            if (std::fabs(static_cast<double>(sound.left[n])) + std::fabs(static_cast<double>(sound.right[n])) > 0.3 * loudest) {
                return static_cast<double>(n - 4800) / 48.0;
            }
        }
        return 0.0;
    };
    const double tape_middle = first_echo(hear(PlaceOfName("511"), 0.5, click));
    const double tape_long = first_echo(hear(PlaceOfName("511"), 1.0, click));
    const double tape_short = first_echo(hear(PlaceOfName("511"), 0.0, click));
    const bool tape_speed = tape_middle > 0.0 && std::fabs(tape_long / tape_middle - 2.0) < 0.06 && std::fabs(tape_short / tape_middle - 0.5) < 0.06;
    // A patch without a mark: Expression moves nothing.
    const Stereo chorus_middle = hear(PlaceOfName("011"), 0.5, music);
    const Stereo chorus_toe = hear(PlaceOfName("011"), 1.0, music);
    const bool chorus_untouched = Compare(chorus_middle, chorus_toe).samples == 0 && chorus_middle.size() == music.size();
    Report(middle_kept && reverb_time && tape_speed && chorus_untouched,
           "Expression in the sound: at 50%% 611 plays as kept (%d); Reverb Time's tail %.2f x at the toe, %.2f x at the heel; 511's first echo %.1f ms, %.1f ms at the toe (2 x), %.1f ms at the heel (0.5 x); 011 has no mark and stays the same (%d)",
           middle_kept, long_tail / kept_tail, short_tail / kept_tail, tape_middle, tape_long, tape_short, chorus_untouched);

    // The project: where it stands and the user's macros, in an EX01 record at the end - none at 50% without macros.
    {
        Instance plugin;
        if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
            Report(false, "Expression: create processor");
            return;
        }
        auto* controller = plugin.controller;
        auto* view = controller->lpVtbl->createView(controller, "editor");
        Frame frame;
        frame.window = MakeHostWindow(1120, 700);
        const auto close = [&]() {
            if (view) {
                view->lpVtbl->removed(view);
                view->lpVtbl->setFrame(view, nullptr);
                view->lpVtbl->release(view);
            }
            DestroyWindow(frame.window);
            plugin.Stop();
            plugin.Free();
        };
        if (!view || !frame.window) {
            Report(false, "Expression: create window");
            close();
            return;
        }
        void* scale_face = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->attached(view, frame.window, "HWND");
        HWND child = GetWindow(frame.window, GW_CHILD);
        if (!child) {
            Report(false, "Expression: window");
            close();
            return;
        }
        const auto save = [&](const char* name) {
            const Picture pic = PictureOf(child, false);
            png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
            return pic;
        };
        const auto feed = [&]() {
            float in[512], left[512], right[512];
            for (int i = 0; i < 512; ++i) in[i] = 0.0f;
            for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
            SendMessageW(child, WM_TIMER, 1, 0);
        };
        const auto expression = [&]() { return controller->lpVtbl->getParamNormalized(controller, kExpressionParameter); };
        const auto ends_with_record = [&](const std::vector<unsigned char>& state) {
            return state.size() >= 12 && std::memcmp(state.data() + state.size() - 12, "EX01", 4) == 0;
        };
        Pump(100);
        const std::vector<unsigned char> plain_state = plugin.State();
        // Expert Wide: the Macros page, its head the Expression strip (from x 458 to 878 at y 98..123), the EXP marks at
        // the cards' top right.
        ClickAt(child, 940, 31);
        feed();
        DragFrom(child, 298, 720, 338, 720);
        feed();
        const double dragged = expression();
        const Picture reverb_page = save("expression_reverb.png");
        DoubleClickAt(child, 298, 720);
        feed();
        const double reset = expression();
        TurnWheelAt(child, 298, 720, 3);
        feed();
        const double turned = expression();
        const std::vector<unsigned char> moved_state = plugin.State();
        // 011 has no mark from the start: a click on the EXP mark of FEEDBACK's card (the fifth, at 576, 261) gives it to Expression.
        plugin.Recall(PlaceOfName("011"));
        feed();
        ClickAt(child, StripPlaces{1}.mark(4));
        feed();
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter, 0.63, text);
        const std::string tagged = Narrow(text);
        save("expression_tagged.png");
        const std::vector<unsigned char> tagged_state = plugin.State();
        Instance other;
        bool carried = false;
        if (other.Make(module, host, nullptr) && other.RecallState(tagged_state)) {
            Steinberg_Vst_String128 again = {};
            other.controller->lpVtbl->getParamStringByValue(other.controller, kExpressionParameter, 0.63, again);
            carried = Narrow(again) == "Feedback 63%";
        }
        other.Free();
        ClickAt(child, StripPlaces{1}.mark(4));                   // and back
        feed();
        controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter, 0.63, text);
        const std::string untagged = Narrow(text);
        // Vintage shows the preset's pedal under its name.
        plugin.Recall(PlaceOfName("611"));
        ClickAt(child, 940, 31);                    // the panel closed
        ClickAt(child, 1040, 30);
        ClickAt(child, 1040, 165);
        Pump(50);
        feed();
        save("expression_vintage.png");
        const bool ui = std::fabs(dragged - 0.7) < 0.03 && reset == 0.5 && std::fabs(turned - 0.53) < 0.001 && tagged == "Feedback 63%"
            && untagged == "63%" && carried && reverb_page.width == 1120;
        const bool kept = !ends_with_record(plain_state) && ends_with_record(moved_state) && ends_with_record(tagged_state);
        Report(ui && kept,
               "Expression in the window: dragged to %.2f, double-click %.2f, three notches %.2f; 011 tagged FEEDBACK: \"%s\", carried to another plug-in %d, untagged \"%s\"; the project's record only when used %d",
               dragged, reset, turned, tagged.c_str(), carried, untagged.c_str(), kept);
        close();
    }
}

void CheckCompare(Module& module, HostContext& host, const Paths& paths, bool recall_only = false) {
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Compare: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Compare: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto sized = [&](int width, int height) {
        Steinberg_ViewRect size = {};
        RECT rect = {};
        return GetClientRect(child, &rect) && rect.right == width && rect.bottom == height
            && view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk && size.right == width && size.bottom == height;
    };
    if (!child || !sized(1120, 700)) {
        Report(false, "Compare: default view size 1120 x 700");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    Pump(100);
    const auto initial = plugin.State();
    const auto tap3 = [&]() {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) return edit.second.band[2];
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[2];
    };
    const auto press = [&](int x) { ClickAt(child, x, 31); };
    const auto lock = [&](int index) {
        press(737);
        ClickAt(child, 751, 69 + 24 * index);
    };
    const auto ctrl_z = [&](bool redo) {
        return view->lpVtbl->onKeyDown(view, u'z', 0, redo ? 5 : 4) == Steinberg_kResultTrue;
    };
    const auto feed = [&]() {
        float in[512], left[512], right[512];
        for (int i = 0; i < 512; ++i) in[i] = 0.2f;
        for (int i = 0; i < 32; ++i) plugin.Play(in, in, left, right, 512);
        SendMessageW(child, WM_TIMER, 1, 0);
        return std::fabs(left[511]) + std::fabs(right[511]);
    };
    // A manual load reads the stored patch; history and DAW state restore the actual sound.
    const auto current_number = [&]() { return TakeNumber(plugin.State().data() + 8); };
    const float original_feedback = tap3().feedback;
    DragFrom(child, 444, 390, 444, 350);
    feed();
    const float changed_feedback = tap3().feedback;
    const auto unsaved = plugin.State();
    press(166);  // 54, Simple Flanger
    feed();
    const auto saved_while_away = plugin.State();
    const bool away = current_number() == 533 && EditedIn(saved_while_away) == 0;
    const bool immediate_undo = ctrl_z(false) && plugin.State() == unsaved;
    const bool immediate_redo = ctrl_z(true) && plugin.State() == saved_while_away;
    press(194);  // 55, Reverb 1, by ordinary navigation
    feed();
    const float on_return = tap3().feedback;
    const bool returned = changed_feedback != original_feedback && on_return == original_feedback && plugin.State() == initial;
    const bool back = ctrl_z(false) && plugin.State() == saved_while_away;
    const bool back_again = ctrl_z(false) && plugin.State() == unsaved;
    const bool undo_change = ctrl_z(false) && plugin.State() == initial && !ctrl_z(false);
    const bool forward = ctrl_z(true) && plugin.State() == unsaved && ctrl_z(true) && plugin.State() == saved_while_away
        && ctrl_z(true) && plugin.State() == initial && !ctrl_z(true);
    Report(away && immediate_undo && immediate_redo && returned && back && back_again && undo_change && forward,
           "Recall: 55 feedback %.2f to %.2f, 54 and back %.2f; direct undo/redo %d/%d, full traversal %d/%d/%d/%d",
           original_feedback, changed_feedback, on_return, immediate_undo, immediate_redo, back, back_again, undo_change, forward);
    const bool restore_current = plugin.RecallState(unsaved) && plugin.State() == unsaved && !ctrl_z(false);
    feed();
    press(310);
    ClickAt(child, 640, 68);  // explicit Revert in the preset browser
    view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
    feed();
    const bool revert_ok = plugin.State() == initial && ctrl_z(false) && plugin.State() == unsaved;
    press(310);
    ClickAt(child, 319, 162 + 8 * 27 + 12); // marked row: select 55 again
    feed();
    const bool same_row = plugin.State() == initial && ctrl_z(false) && plugin.State() == unsaved;
    const bool restore_away = plugin.RecallState(saved_while_away) && current_number() == 533 && !ctrl_z(false);
    feed();
    press(194);
    feed();
    Report(restore_current && revert_ok && same_row && restore_away && plugin.State() == initial,
           "Recall: project on edited 55 %d, Revert %d, explicit selection of 55 %d, project on 54 %d", restore_current, revert_ok, same_row, restore_away);

    // Older projects could carry edited inactive presets. Do not discard them on project open;
    // an explicit load of one, however, must read the factory value rather than that draft.
    auto legacy = unsaved;
    legacy[8] = static_cast<unsigned char>(533 & 255);
    legacy[9] = static_cast<unsigned char>(533 >> 8);
    const bool legacy_read = plugin.RecallState(legacy) && plugin.State() == legacy;
    feed();
    view->lpVtbl->onKeyDown(view, 0, kKeyDown, 0);
    feed();
    const bool legacy_load = plugin.State() == initial;
    Report(legacy_read && legacy_load, "Recall: legacy project retains its data %d; selecting 55 with keyboard loads stored version %d", legacy_read, legacy_load);

    plugin.RecallState(unsaved);
    feed();
    press(540);  // B begins as a copy of edited A
    press(166);
    feed();
    const auto on_b = plugin.State();
    const bool b_clean = current_number() == 533 && EditedIn(on_b) == 0;
    const bool b_recalled = plugin.RecallState(on_b) && plugin.State() == on_b;
    feed();
    press(500);
    feed();
    const bool a_modified = current_number() == 611 && tap3().feedback == changed_feedback;
    press(540);
    feed();
    const bool b_intact = plugin.State() == on_b;
    press(194); // explicitly load 55 on side B, independently of edited side A
    feed();
    const bool b_factory = current_number() == 611 && tap3().feedback == original_feedback;
    press(500);
    feed();
    const bool a_intact = current_number() == 611 && tap3().feedback == changed_feedback;
    Report(b_clean && b_recalled && a_modified && b_intact && b_factory && a_intact,
           "Recall: A/B across project load %d/%d, A edited %d, B unchanged %d, B stored 55 %d, A still edited %d",
           b_clean, b_recalled, a_modified, b_intact, b_factory, a_intact);
    if (recall_only) {
        close();
        return;
    }
    // The two full-width footers share four tracks. Test real pointer gestures through the editor.
    const auto check_footer = [&](const char* layout) {
        plugin.Recall(PlaceOfName("611"));
        feed();
        const auto patch = [&]() {
            std::vector<std::pair<int, ud::Patch>> edits;
            EditedIn(plugin.State(), &edits);
            for (const auto& p : edits) {
                if (p.first == 611) return p.second;
            }
            return ud::kPedalPatches.patch[PlaceOfName("611")];
        };
        const auto base = plugin.State();
        DragFrom(child, 96, 674, 96, 615);
        const bool up = patch().effect_level == 10 && ctrl_z(false) && plugin.State() == base;
        DragFrom(child, 285, 674, 285, 733);
        const bool down = patch().direct_level == 5 && ctrl_z(false) && plugin.State() == base;
        DragFrom(child, 368, 674, 368, 615);
        const bool up_pan = patch().direct_pan == 10 && ctrl_z(false) && plugin.State() == base;
        DragFrom(child, 542, 674, 542, 733);
        const bool down_db = patch().level_db == -13 && ctrl_z(false) && plugin.State() == base;
        const bool vertical = up && down && up_pan && down_db;
        DragFrom(child, 96, 674, 155, 698);
        const bool right = patch().effect_level == 10 && ctrl_z(false) && plugin.State() == base && !ctrl_z(false);
        DragFrom(child, 96, 674, 155, 674, MK_SHIFT);
        const float fine = patch().effect_level;
        DragFrom(child, 285, 674, 226, 674);
        DragFrom(child, 368, 674, 309, 674);
        DragFrom(child, 542, 674, 483, 674);
        const auto mixed = patch();
        const bool moved = fine == 7 && mixed.direct_level == 5 && mixed.direct_pan == -10 && mixed.level_db == -13;
        ClickAt(child, 84, 674);
        ClickAt(child, 368, 674);
        ClickAt(child, 569, 674);
        const auto clicked = patch();
        const bool seek = clicked.effect_level == 5 && clicked.direct_pan == 0 && clicked.level_db == 6;
        Report(vertical && right && moved && seek,
               "Footer %s: vertical %d, right and one undo %d, Shift %.1f, direct %.1f, pan %.1f, dB %.1f, click %d",
               layout, vertical, right, fine, mixed.direct_level, mixed.direct_pan, mixed.level_db, seek);
    };
    press(1040);
    ClickAt(child, 1040, 141);
    check_footer("Modern");
    press(1040);
    ClickAt(child, 1040, 117);
    check_footer("Matrix");
    press(1040);
    ClickAt(child, 1040, 69);
    plugin.Recall(PlaceOfName("611"));
    feed();
    const auto before = tap3();
    DragFrom(child, 444, 390, 444, 350);
    const auto edited = plugin.State();
    const auto a = tap3();
    const bool undo = ctrl_z(false) && plugin.State() == initial;
    const bool redo = ctrl_z(true) && plugin.State() == edited;
    press(635);
    const bool one = plugin.State() == initial;
    press(671);
    Report(undo && redo && one && a.feedback > before.feedback && plugin.State() == edited,
           "Compare: eight drag moves as one gesture, Ctrl+Z %d Ctrl+Shift+Z %d, toolbar %d", undo, redo, one);
    press(540);                                    // first B is a copy of A
    const bool clone = tap3().feedback == a.feedback;
    DragFrom(child, 444, 390, 444, 320);
    const auto b = tap3();
    const auto saved_b = plugin.State();
    press(500);
    const bool back_a = tap3().feedback == a.feedback;
    press(540);
    const bool back_b = plugin.State() == saved_b;
    press(583);                                    // overwrite A, undo the copy
    press(635);
    const bool copy_undo = plugin.State() == saved_b;
    const bool restored = plugin.RecallState(saved_b) && plugin.State() == saved_b && !ctrl_z(false);
    press(500);
    const bool restored_a = tap3().feedback == a.feedback;
    press(540);
    Report(clone && b.feedback > a.feedback && back_a && back_b && copy_undo && restored && restored_a && tap3().feedback == b.feedback,
           "Compare: clone %d, independent A/B %d %d, undo copy %d, project restores B %d A %d", clone, back_a, back_b, copy_undo, restored, restored_a);
    auto broken = saved_b;
    broken.pop_back();
    Report(!plugin.RecallState(broken) && plugin.State() == saved_b,
           "Compare: incomplete extension rejected without replacing the current sound");
    RightClickAt(child, 584, 31);
    ClickAt(child, 603, 141);                      // swap: follow the sound
    const bool swap = tap3().feedback == b.feedback && PixelIs(PictureOf(child, false), 490, 30, RGB(106,241,207));
    press(540);
    const bool swapped_b = tap3().feedback == a.feedback;
    press(166);                                    // Simple Flanger
    const bool different = TakeNumber(plugin.State().data() + 8) == 533;
    press(500);
    const bool first = TakeNumber(plugin.State().data() + 8) == 611 && tap3().feedback == b.feedback;
    press(540);
    Report(swap && swapped_b && different && first && TakeNumber(plugin.State().data() + 8) == 533,
           "Compare: swap %d %d and two different programs %d %d", swap, swapped_b, different, first);
    plugin.Recall(PlaceOfName("611"));
    feed();
    const auto mix = [&]() { return PartOf(PictureOf(child, false), 16, 641, 377, 683); };
    const auto reverb = mix();
    lock(1);
    press(166);
    feed();
    const auto kept = plugin.State();
    const bool hold = mix().Same(reverb) && EditedIn(kept) == 0;
    const bool loaded = plugin.RecallState(kept) && plugin.State() == kept;
    feed();
    const bool kept_mix = mix().Same(reverb);
    lock(0);
    feed();
    const bool free_mix = !mix().Same(reverb) && EditedIn(plugin.State()) == 0;
    Report(hold && loaded && kept_mix && free_mix, "Compare: Mix Lock across presets %d, recalled %d/%d, Off restores preset %d", hold, loaded, kept_mix, free_mix);
    plugin.Recall(PlaceOfName("611"));
    feed();
    DragFrom(child, 135, 658, 135, 950);
    // Clear old echoes before measuring the dry path in isolation.
    plugin.Stop();
    plugin.Start(48000.0);
    const float dry = feed();
    lock(2);
    const float send = feed();
    lock(0);
    const float again = feed();
    Report(dry > 0.01f && send < 0.00001f && std::fabs(dry - again) < 0.0001f,
           "Compare: dry %.6f, Send %.6f, unlocked %.6f", dry, send, again);
    plugin.Recall(PlaceOfName("611"));
    feed();
    for (int i = 0; i < 105; ++i) {
        TurnWheelAt(child, 444, 390, i % 2 ? -1 : 1);
    }
    int steps = 0;
    while (steps < 105 && ctrl_z(false)) {
        ++steps;
    }
    const bool redo_available = ctrl_z(true);
    TurnWheelAt(child, 444, 390, 1);
    Report(steps == 100 && redo_available && !ctrl_z(true),
           "Compare: bounded history (%d steps), new edit clears redo", steps);
    plugin.Recall(PlaceOfName("611"));
    feed();
    controller->lpVtbl->setParamNormalized(controller, kLevelParameter, NormalizedOfLevel(35));
    Changes gain;
    gain.Level(35);
    plugin.Play(nullptr, nullptr, nullptr, nullptr, 0, &gain);
    const bool no_step = !ctrl_z(false);
    press(540);
    press(500);
    Report(no_step && controller->lpVtbl->getParamNormalized(controller, kLevelParameter) == NormalizedOfLevel(35),
           "Compare: host automation outside undo, global output shared by A/B");
    plugin.Recall(PlaceOfName("611"));
    feed();
    press(540);
    DragFrom(child, 444, 390, 444, 351);
    lock(1);
    DragFrom(child, 444, 390, 444, 310);
    press(635);
    feed();
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    save("compare.png");
    press(738);
    save("compare_lock.png");
    press(738);
    RightClickAt(child, 634, 31);
    save("compare_history.png");
    press(634);
    const auto common = plugin.State();
    for (int i = 0; i < 4; ++i) {
        press(1040);
        ClickAt(child, 1040, 93 + 24 * i);
        if (i == 0) {
            ClickAt(child, 260, 25);
            save("compare_compact.png");
            ClickAt(child, 260, 25);
            DoubleClickAt(child, kViewButtonX, kTopMiddle);
        } else if (i == 1) {
            save("compare_matrix.png");
        } else if (i == 2) {
            save("compare_modern.png");
        } else {
            save("compare_vintage.png");
        }
    }
    Report(common == plugin.State(), "Compare: switching layouts does not change A/B or locks");
    plugin.Recall(PlaceOfName("011"));
    feed();
    press(1035);
    save("view_menu_vintage.png");
    ClickAt(child, 1035, 155);                     // Vintage menu starts below the pedal keys: Modern
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    ClickAt(child, 336, 30);
    save("modern_legacy.png");

    const auto keyboard = [&](int code) { view->lpVtbl->onKeyDown(view, 0, code, 0); };
    const auto entry = [&](int x, int y) {
        SendMessageW(child, WM_LBUTTONDOWN, MK_CONTROL | MK_LBUTTON, MAKELPARAM(x,y));
        SendMessageW(child, WM_LBUTTONUP, MK_CONTROL, MAKELPARAM(x,y));
    };
    const auto untouched = plugin.State();
    ClickAt(child, 665, 103); // Legacy
    ClickAt(child, 405, 139); // Chorus
    ClickAt(child, 324, 102);
    TypeKeys(view, "Chor");
    ClickAt(child, 800, 202);
    ClickAt(child, 800, 256);
    ClickAt(child, 800, 337);
    save("browser.png");
    ClickAt(child, 490, 101);
    keyboard(kKeyEscape);
    press(330);
    save("favorites.png");
    const bool stars_saved = plugin.State() == untouched && GetFileAttributesA((paths.bank + ".favorites").c_str()) != INVALID_FILE_ATTRIBUTES;
    ClickAt(child, 350, 175);
    feed();
    const unsigned first_star = TakeNumber(plugin.State().data() + 8);
    Report(stars_saved && first_star == 12, "Browser: filter and stars preserve sound, favorites persisted %d, first result %d (012)", stars_saved, first_star);
    view->lpVtbl->onKeyDown(view, u'f', 0, 4);
    TypeKeys(view, "zzzz");
    keyboard(kKeyReturn);
    const bool empty_safe = TakeNumber(plugin.State().data() + 8) == first_star;
    ClickAt(child, 791, 103);
    ClickAt(child, 300, 102);
    TypeKeys(view, "reverb 1");
    keyboard(kKeyReturn);
    feed();
    const int searched = TakeNumber(plugin.State().data() + 8);
    Report(empty_safe && searched == 611, "Browser: empty search inert %d, text search found %d (611)", empty_safe, searched);
    // The search field edits at the caret: Home puts typed text before what is there; End and Backspace act at the end.
    // "verb 1x" becomes "reverb 1", which finds 611 again, starting from 011.
    plugin.Recall(PlaceOfName("011"));
    feed();
    view->lpVtbl->onKeyDown(view, u'f', 0, 4);
    TypeKeys(view, "verb 1x");
    keyboard(kKeyHome);
    TypeKeys(view, "re");
    keyboard(kKeyEnd);
    keyboard(1);                                    // Backspace
    keyboard(kKeyReturn);
    feed();
    const int caret_search = TakeNumber(plugin.State().data() + 8);
    Report(caret_search == 611, "Browser: search edits at the caret (Home, End, Backspace), found %d (611)", caret_search);
    keyboard(kKeyEscape);
    plugin.Recall(PlaceOfName("611"));
    feed();
    ClickAt(child, 858, 132);
    const auto check_axes = [&](int x, int y, int value_x, int value_y, int travel, const char* layout) {
        const auto start = plugin.State();
        const float initial_fb = tap3().feedback;
        const auto try_move = [&](int px, int py, int dx, int dy, WPARAM keys) {
            DragFrom(child, px, py, px + dx, py + dy, keys);
            const float delta = tap3().feedback - initial_fb;
            const bool back = ctrl_z(false) && plugin.State() == start;
            return back ? delta : -100.f;
        };
        const float right = try_move(x, y, travel, 0, 0);
        const float up = try_move(value_x, value_y, 0, -travel, 0);
        const float fine = try_move(x, y, travel, 0, MK_SHIFT);
        const float diagonal = try_move(x, y, travel, -travel, 0);
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        const auto move = [&](int dx, int dy, WPARAM keys = 0) {
            SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON | keys, MAKELPARAM(x + dx, y + dy));
            return tap3().feedback - initial_fb;
        };
        const int half = travel / 2;
        const float across = move(half, 0);
        const float corner = move(half, -half); // right edge: only Y can change
        const float retreat = move(0, -half);  // top edge: only X can change
        const float origin = move(0, 0);
        const float neutral = move(travel, travel); // opposing axes, exactly diagonal
        const float dominant_x = move(2 * travel, travel + half);
        const float dominant_y = move(2 * travel + half, 2 * travel + half);
        const float up_first = move(2 * travel + half, 2 * travel);
        const float then_right = move(3 * travel, 2 * travel);
        const float fine_up = move(3 * travel, travel, MK_SHIFT);
        SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(x + 3 * travel, y + travel));
        const bool single = ctrl_z(false) && plugin.State() == start;
        const auto near_value = [](float value, float expected) { return std::fabs(value - expected) < 0.001f; };
        const bool bends = near_value(across, 1) && near_value(corner, 2) && near_value(retreat, 1) && near_value(origin, 0)
            && near_value(up_first, 1) && near_value(then_right, 2);
        const bool angles = near_value(diagonal, 2) && near_value(neutral, 0) && near_value(dominant_x, 2) && near_value(dominant_y, 0);
        Report(near_value(right, 2) && up == right && near_value(fine, 0.4f) && near_value(fine_up, 2.4f) && bends && angles && single,
               "Travel %s: horizontal %.2f vertical %.2f, turns %d, diagonals %d, Shift %.2f / %.2f, undo %d",
               layout, right, up, bends, angles, fine, fine_up, single);
    };
    const auto check_headers = [&](int first, int pitch, int y, const char* layout) {
        const auto before = plugin.State();
        int unchanged = 0;
        for (int i = 0; i < 8; ++i) {
            ClickAt(child, first + pitch * i, y);
            if (plugin.State() == before) ++unchanged;
        }
        const auto row = [&]() { return PartOf(PictureOf(child, false), first - 21, y - 10, first + 21, y + 10); };
        const auto unselected = row();
        ClickAt(child, first, y);
        const bool selected = !row().Same(unselected);
        const int third = first + pitch * 2;
        ClickAt(child, third, y);
        const bool on = tap3().on && plugin.State() == before;
        DoubleClickAt(child, third, y);
        const auto muted = plugin.State();
        const bool off = !tap3().on && muted != before;
        ClickAt(child, first, y);
        ClickAt(child, third, y);
        const bool still_off = !tap3().on && muted == plugin.State();
        const bool undo = ctrl_z(false) && tap3().on && plugin.State() == before;
        Report(unchanged == 8 && selected && on && off && still_off && undo,
               "Headers %s: unchanged %d/8, selection %d, on %d, double-click off %d, remains off %d, undo %d",
               layout, unchanged, selected, on, off, still_off, undo);
    };
    check_axes(810, 279, 1065, 255, 62, "Modern");
    ClickAt(child, 810, 195);
    TypeKeys(view, "123,45");
    save("numeric.png");
    keyboard(kKeyReturn);
    feed();
    const float ms = tap3().time_ms;
    const bool once_back = ctrl_z(false) && std::fabs(tap3().time_ms - 151.f) < 0.001f;
    Report(std::fabs(ms - 123.45f) < 0.001f && once_back, "Numeric: entered %.4f ms, single undo %d", ms, once_back);
    const auto before_input = plugin.State();
    entry(840, 384);
    TypeKeys(view, "L3.5");
    keyboard(kKeyEscape);
    const bool cancelled = plugin.State() == before_input;
    press(1040);
    ClickAt(child, 1040, 195); // tips off: validation is still required
    ClickAt(child, 1063, 254);
    TypeKeys(view, "11");
    keyboard(kKeyReturn);
    save("invalid.png");
    ClickAt(child, 1063, 310); // invalid input must keep focus on feedback
    const bool rejected = plugin.State() == before_input;
    TypeKeys(view, "2.75");
    keyboard(kKeyReturn);
    feed();
    const float typed_fb = tap3().feedback;
    press(1040);
    ClickAt(child, 1040, 195);
    Report(cancelled && rejected && std::fabs(typed_fb - 2.75f) < 0.001f, "Numeric: Esc %d, invalid input rejected %d, feedback %.4f", cancelled, rejected, typed_fb);
    entry(810, 195);
    TypeKeys(view, "1/8T");
    keyboard(kKeyReturn);
    feed();
    const float triplet = tap3().time_ms;
    entry(810, 195);
    TypeKeys(view, "321.25");
    keyboard(kKeyReturn);
    feed();
    const float absolute = tap3().time_ms;
    const bool restored_note = ctrl_z(false) && std::fabs(tap3().time_ms - triplet) < 0.001f;
    Report(std::fabs(triplet - 166.6667f) < 0.01f && std::fabs(absolute - 321.25f) < 0.001f && restored_note,
           "Numeric: beat %.4f ms, absolute %.4f ms, undo %d", triplet, absolute, restored_note);
    // The value field edits at the caret: "125", Home, Delete gives "25"; End and "0" give "250"; Left twice and
    // Shift+Right select the "5", and "1" replaces it: 210 ms.
    entry(810, 195);
    TypeKeys(view, "125");
    keyboard(kKeyHome);
    keyboard(22);                                   // Delete
    keyboard(kKeyEnd);
    TypeKeys(view, "0");
    keyboard(11);                                   // Left
    keyboard(11);
    view->lpVtbl->onKeyDown(view, 0, 13, 1);        // Shift+Right
    TypeKeys(view, "1");
    keyboard(kKeyReturn);
    feed();
    const float caret_ms = tap3().time_ms;
    const bool caret_undone = ctrl_z(false);
    feed();
    Report(std::fabs(caret_ms - 210.f) < 0.001f && caret_undone,
           "Numeric: edits at the caret (Home, Delete, End, Left, Shift+Right), %.4f ms (210)", caret_ms);

    const auto exact = [&](int x, int y, const char* text) {
        entry(x, y);
        TypeKeys(view, text);
        keyboard(kKeyReturn);
        feed();
    };
    exact(840, 384, "L3,5");
    const bool left_pan = std::fabs(tap3().pan + 3.5f) < 0.001f;
    exact(840, 384, "C");
    const bool centered_pan = tap3().pan == 0;
    RightClickAt(child, 840, 30);
    for (const char c : std::string("-3.5 dB")) SendMessageW(child, WM_CHAR, c, 0);
    SendMessageW(child, WM_KEYDOWN, VK_RETURN, 0);
    const auto output = [&]() { return controller->lpVtbl->getParamNormalized(controller, kLevelParameter); };
    const bool db_ok = output() == NormalizedOfLevel(33);
    exact(840, 30, "-2.2");
    const bool step_ok = output() == NormalizedOfLevel(33);
    keyboard(kKeyEscape);
    Report(left_pan && centered_pan && db_ok && step_ok,
           "Numeric: pan left/center %d/%d, Win32 dB %d, fractional step rejected %d", left_pan, centered_pan, db_ok, step_ok);
    press(940);
    const auto pre_macro = plugin.State();
    ClickAt(child, kStrip.auto_map()); // fill free lanes
    const auto centered = plugin.State();
    const auto lane_value = [&](int i) { return controller->lpVtbl->getParamNormalized(controller, kFirstControlParameter + i); };
    bool neutral = true;
    for (int i = 0; i < 8; ++i) neutral &= lane_value(i) == 0.5;
    feed();
    exact(80, 813, "17.5%");
    const auto macro_sound = plugin.State();
    const bool typed_macro = std::fabs(lane_value(0) - 0.175) < .0001;
    save("macros.png");
    const Stereo macro_input = TestSound(48000.0, 3.0);
    const auto hear = [&](const std::vector<unsigned char>& state) {
        Instance sound;
        Stereo out;
        if (!sound.Make(module, host, nullptr)) return out;
        if (sound.RecallState(state) && sound.Start(48000.0)) {
            out = Through(sound, macro_input, {512}, {});
            sound.Stop();
        }
        sound.Free();
        return out;
    };
    const auto unmapped_sound = hear(pre_macro);
    const auto neutral_sound = hear(centered);
    const auto active_sound = hear(macro_sound);
    const auto same_audio = Compare(unmapped_sound, neutral_sound);
    const auto changed_audio = Compare(unmapped_sound, active_sound);
    Report(unmapped_sound.size() == macro_input.size() && active_sound.size() == macro_input.size() &&
           AllNumbers(active_sound) && same_audio.samples == 0 && changed_audio.largest > 0.00001,
           "Macros audio: neutral %zu different samples; active %zu, peak delta %.5f", same_audio.samples,
           changed_audio.samples, changed_audio.largest);
    ClickAt(child, kStrip.center());
    feed();
    const bool reset_macro = plugin.State() == centered;
    const bool undo_macro = ctrl_z(false) && plugin.State() == macro_sound;
    const bool recall_macro = plugin.RecallState(macro_sound) && plugin.State() == macro_sound;
    Report(neutral && typed_macro && reset_macro && undo_macro && recall_macro,
           "Macros: neutral %d typed %d centered %d undo %d recall %d", neutral, typed_macro, reset_macro, undo_macro, recall_macro);
    plugin.RecallState(pre_macro);
    feed();
    const auto current_design = [&]() {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) return edit.second;
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")];
    };
    OpenPage(child, 1);
    const auto pre_design = plugin.State();
    int valid_patterns = 0;
    for (int kind = 0; kind < 6; ++kind) {
        ClickAt(child, kStrip.pattern(kind));
        if (kind == 2) save("patterns.png");
        bool valid = plugin.State() == pre_design;
        ClickAt(child, kStrip.pattern(12));
        valid &= std::isfinite(feed());
        const auto patch = current_design();
        for (int i = 0; i < 8; ++i) {
            const auto& b = patch.band[i];
            valid &= b.on && b.input_on && !b.connect && b.group_first == i + 1 && b.group_last == i + 1 && b.tap == 100.f;
            valid &= b.feedback <= 4.f && b.time_ms <= 697.f && b.time_ms > (i ? patch.band[i - 1].time_ms : 0.f);
        }
        if (kind == 0) valid &= patch.band[0].pan == -10 && patch.band[1].pan == 10;
        if (kind == 1 || kind == 5) valid &= patch.band[0].pan == (kind == 1 ? -10 : 10);
        if (kind == 3) valid &= std::fabs(patch.band[3].time_ms / patch.band[4].time_ms - 0.618034f) < .0001f;
        if (kind == 4) valid &= patch.band[7].time_ms - patch.band[0].time_ms < 50;
        const auto applied = plugin.State();
        valid &= ctrl_z(false) && plugin.State() == pre_design && ctrl_z(true) && plugin.State() == applied;
        valid &= ctrl_z(false) && plugin.State() == pre_design;
        if (valid) ++valid_patterns;
    }
    Report(valid_patterns == 6, "Patterns: %d/6 preview, eight voices, bounds, audio, undo & redo", valid_patterns);
    OpenPage(child, 0);
    OpenPage(child, 2);
    const auto before_variation = plugin.State();
    const auto original_patch = current_design();
    ClickAt(child, kStrip.lock_all());
    ClickAt(child, kStrip.randomize());
    const bool all_held = plugin.State() == before_variation;
    ClickAt(child, kStrip.unlock_all());
    ClickAt(child, kStrip.lock_value(0)); // all times
    ClickAt(child, kStrip.lock_tap(0)); // all of tap 1
    ClickAt(child, kStrip.values());
    ClickAt(child, kStrip.cell(4, 3)); // pan of tap 3, in the table
    ClickAt(child, kStrip.randomize());
    const bool played = std::isfinite(feed());
    save("randomize.png");
    const auto varied = current_design();
    bool safe = played && varied.band[2].pan == original_patch.band[2].pan && varied.effect_level == original_patch.effect_level;
    safe &= varied.band[0].level == original_patch.band[0].level && varied.band[0].feedback == original_patch.band[0].feedback;
    for (int i = 0; i < 8; ++i) {
        const auto& b = varied.band[i];
        safe &= b.time_ms == original_patch.band[i].time_ms && b.connect == original_patch.band[i].connect;
        safe &= b.feedback >= 0 && b.feedback <= 8 && b.depth >= 0 && b.depth <= 10 && std::fabs(b.pan) <= 10;
    }
    const auto variant = plugin.State();
    const bool history = variant != before_variation && ctrl_z(false) && plugin.State() == before_variation && ctrl_z(true)
        && plugin.State() == variant && ctrl_z(false) && plugin.State() == before_variation;
    Report(all_held && safe && history, "Randomize: all locked %d, row, tap and cell protection + audio %d, undo/redo %d", all_held, safe, history);
    ClickAt(child, kStrip.unlock_all());
    OpenPage(child, 0);
    // Pin the edited program and a new, parallel Ping Pong layout.
    const auto before_morph = plugin.State();
    const auto a_patch = current_design();
    OpenPage(child, 3);
    ClickAt(child, kStrip.morph(0));
    OpenPage(child, 1);
    ClickAt(child, kStrip.pattern(0));
    ClickAt(child, kStrip.pattern(12));
    feed();
    const auto b_patch = current_design();
    OpenPage(child, 3);
    ClickAt(child, kStrip.morph(1));
    const auto both_pins = plugin.State();
    DragFrom(child, kStrip.bar(0.92), kStrip.bar(0.5));
    const bool finite_blend = std::isfinite(feed());
    const auto half = current_design();
    const bool mid = std::fabs(half.band[2].pan - .5f * (a_patch.band[2].pan + b_patch.band[2].pan)) < .0001f;
    const bool route = a_patch.band[2].connect != b_patch.band[2].connect && half.band[2].connect == b_patch.band[2].connect;
    save("morph.png");
    const auto middle = plugin.State();
    // The drag is no step of Undo (the author's decision of 21.12.2026, variant 3): Ctrl+Z undoes Capture B - one end
    // is left, so the draft of before it (B's design) plays - and leaves Morph where it was dragged; Redo brings B's end
    // back and the blend at that place with it.
    const auto morph_now = [&]() { return controller->lpVtbl->getParamNormalized(controller, kExpressionParameter + 1); };
    const double dragged_to = morph_now();
    bool one_step = ctrl_z(false) && plugin.State() != both_pins && morph_now() == dragged_to;
    const auto undone = current_design();
    one_step = one_step && undone.band[2].pan == b_patch.band[2].pan && undone.band[2].connect == b_patch.band[2].connect
        && ctrl_z(true) && plugin.State() == middle;
    const bool round_trip = plugin.RecallState(middle) && plugin.State() == middle;
    feed();
    ClickAt(child, kStrip.morph(6)); // At end
    ClickAt(child, kStrip.bar(0.79));
    const bool held_a = current_design().band[2].connect == a_patch.band[2].connect;
    ClickAt(child, kStrip.bar(0.998));
    DragFrom(child, kStrip.bar(0.998), kStrip.bar(1.02));
    const auto at_b = current_design();
    const bool endpoint = at_b.band[2].pan == b_patch.band[2].pan && at_b.band[2].connect == b_patch.band[2].connect;
    ClickAt(child, kStrip.morph(7)); // 0.5 s
    const auto at_start = plugin.State();
    ClickAt(child, kStrip.morph(11)); // To A
    Pump(670);
    const bool sweep_audio = std::isfinite(feed());
    const auto at_a = current_design();
    const bool swept = at_a.band[2].pan == a_patch.band[2].pan && at_a.band[2].connect == a_patch.band[2].connect;
    // The sweep is no step of Undo either: Ctrl+Z undoes the 0.5 s before it and leaves Morph at A.
    const auto swept_state = plugin.State();
    const bool timer_undo = ctrl_z(false) && plugin.State() != swept_state && plugin.State() != at_start && morph_now() == 0.0
        && current_design().band[2].pan == a_patch.band[2].pan;
    Report(finite_blend && mid && route && one_step && round_trip && held_a && endpoint && swept && sweep_audio && timer_undo,
           "Morph: mid %d switch %d undo %d recall %d hold %d B %d sweep A %d undo %d audio %d",
           mid, route, one_step, round_trip, held_a, endpoint, swept, timer_undo, finite_blend && sweep_audio);
    {
        // M08: what the window does with Morph is the host's parameter 12 - a drag is one gesture (begin, perform, end)
        // and marks the project changed, but is no step of Undo (the author's decision of 21.12.2026, variant 3); the host
        // playing its lane is none of that; Capture tells the host Morph's new value without writing automation.
        Handler handler;
        controller->lpVtbl->setComponentHandler(controller, handler.AsHandler());
        const auto morph_value = [&]() { return controller->lpVtbl->getParamNormalized(controller, kExpressionParameter + 1); };
        ClickAt(child, kStrip.morph(9));                  // 8 s: a step of Undo before the drag
        const auto before_drag = plugin.State();
        const double value_before = morph_value();
        const int dirty_before = handler.dirty;
        handler.Forget();
        DragFrom(child, kStrip.bar(0.998), kStrip.bar(0.5));
        const bool gesture = handler.begun == 1 && handler.ended == 1 && handler.performed >= 1 && handler.in_order
            && handler.last_id == kExpressionParameter + 1 && handler.dirty > dirty_before && morph_value() != value_before;
        const auto dragged = plugin.State();
        const double dragged_value = morph_value();
        // Ctrl+Z undoes the step before the drag (8 s) and leaves Morph where it was dragged, telling the host nothing;
        // Redo brings that step back.
        const int restarts_undo = handler.restarts;
        const bool one_undo = ctrl_z(false) && plugin.State() != dragged && plugin.State() != before_drag && morph_value() == dragged_value
            && ctrl_z(true) && plugin.State() == dragged && handler.restarts == restarts_undo;
        handler.Forget();
        const int dirty_played = handler.dirty;
        controller->lpVtbl->setParamNormalized(controller, kExpressionParameter + 1, 0.25);
        Pump(60);
        const bool played = handler.begun == 0 && handler.dirty == dirty_played && morph_value() == 0.25;
        const int restarts_before = handler.restarts;
        handler.Forget();
        ClickAt(child, kStrip.morph(0));                   // Capture A
        const bool told = handler.restarts > restarts_before && handler.begun == 0 && morph_value() == 0.0;
        Report(gesture && one_undo && played && told,
               "M08 Morph in the window: a drag is one gesture of parameter 12 and marks the project changed %d, no step of Undo of its own %d; "
               "the host's lane neither %d; Capture tells the host the new value %d",
               gesture, one_undo, played, told);

        // M10: sweeps of 0.5, 2 and 8 s and of 1, 2, 4 and 8 bars at 120 BPM end within 60 ms of their length, each
        // one whole gesture of the host's.
        struct Length {
            int key;
            double seconds;
            const char* name;
        };
        const Length lengths[] = {{7, 0.5, "0.5 s"}, {8, 2.0, "2 s"}, {9, 8.0, "8 s"},
                                  {14, 2.0, "1 bar"}, {15, 4.0, "2 bars"}, {16, 8.0, "4 bars"},
                                  {17, 16.0, "8 bars"}};
        save("morph_bars.png");
        int on_time = 0;
        std::string timings;
        LARGE_INTEGER frequency = {};
        QueryPerformanceFrequency(&frequency);
        for (const Length& length : lengths) {
            ClickAt(child, kStrip.morph(length.key));
            const double target = morph_value() < 0.5 ? 1.0 : 0.0;
            handler.Forget();
            LARGE_INTEGER start = {}, now = {};
            QueryPerformanceCounter(&start);
            ClickAt(child, kStrip.morph(target == 1.0 ? 12 : 11));
            double elapsed = -1.0;
            for (;;) {
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                QueryPerformanceCounter(&now);
                const double seconds = static_cast<double>(now.QuadPart - start.QuadPart) / static_cast<double>(frequency.QuadPart);
                if (handler.ended > 0 && morph_value() == target) {
                    elapsed = seconds;
                    break;
                }
                if (seconds > length.seconds + 2.0) break;
                Sleep(1);
            }
            const bool whole = handler.begun == 1 && handler.ended == 1 && handler.in_order && handler.last_id == kExpressionParameter + 1;
            on_time += elapsed >= 0.0 && std::fabs(elapsed - length.seconds) <= 0.06 && whole ? 1 : 0;
            char one[64];
            std::snprintf(one, sizeof(one), "%s%s %.3f s%s", timings.empty() ? "" : ", ", length.name, elapsed, whole ? "" : " (gesture?)");
            timings += one;
        }
        Report(on_time == 7,
               "M10 sweeps of 0.5, 2 and 8 s and of 1, 2, 4 and 8 bars at 120 BPM: %d/7 end within 60 ms, each one whole gesture "
               "of the host's (%s)",
               on_time, timings.c_str());
        // Expression -> Morph in the window (M13): the switch in the Macros page's EXPRESSION strip is a step of Undo
        // and marks the project changed; Morph's text then says what moves it. Switched on, Morph and the sound stay and
        // Expression goes to where Morph stands (EX-01, 23.12.2026; before, Morph went to the pedal); Undo gives the
        // project back as it was; Redo brings the switch back.
        OpenPage(child, 0);                    // Macros
        const auto before_switch = plugin.State();
        const double morph_before = morph_value();
        const auto design_before = current_design();
        const int dirty_switch = handler.dirty;
        const auto same_design = [](const ud::Patch& one, const ud::Patch& other) {
            bool same = true;
            for (int b = 0; b < 8; ++b) {
                same &= one.band[b].time_ms == other.band[b].time_ms && one.band[b].feedback == other.band[b].feedback
                    && one.band[b].pan == other.band[b].pan && one.band[b].connect == other.band[b].connect;
            }
            return same;
        };
        SwitchExpressionMorph(child);                   // -> Morph
        Steinberg_Vst_String128 morph_text = {}, expression_text = {};
        controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter + 1, 0.5, morph_text);
        controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter, 0.63, expression_text);
        const auto switched_on = plugin.State();
        const double morph_on = morph_value();
        const auto design_on = current_design();
        const bool stayed = morph_on == morph_before && same_design(design_on, design_before)
            && controller->lpVtbl->getParamNormalized(controller, kExpressionParameter) == morph_on;
        save("expression_morph.png");
        const bool texts = Narrow(morph_text) == "by Expression" && Narrow(expression_text) == "Morph 63%";
        bool undone = switched_on != before_switch && handler.dirty > dirty_switch && ctrl_z(false);
        Steinberg_Vst_String128 undone_text = {};
        controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter, 0.63, undone_text);
        undone = undone && plugin.State() == before_switch && Narrow(undone_text) != "Morph 63%" && morph_value() == morph_on;
        const bool step = undone && ctrl_z(true) && plugin.State() == switched_on;
        SwitchExpressionMorph(child);                   // off again
        const bool off = plugin.State() != switched_on;
        OpenPage(child, 3);                    // back to Morph
        Report(texts && stayed && step && off,
               "M13 Expression -> Morph in the window: Morph \"%s\", Expression \"%s\" %d; Morph and the sound stay, Expression goes "
               "there %d; one step of Undo that marks the project changed and gives it back %d; off again %d",
               Narrow(morph_text).c_str(), Narrow(expression_text).c_str(), texts, stayed, step, off);
        controller->lpVtbl->setComponentHandler(controller, nullptr);
        plugin.RecallState(at_start);
        feed();
    }
    auto damaged_pins = middle;
    damaged_pins.pop_back();
    const auto before_bad = plugin.State();
    const bool intact = !plugin.RecallState(damaged_pins) && plugin.State() == before_bad;
    plugin.RecallState(on_b);
    feed();
    ClickAt(child, kStrip.morph(2)); // Use A/B, with 611 on A and 533 on B
    const auto linked = plugin.State();
    ClickAt(child, kStrip.bar(0.0));
    feed();
    std::vector<std::pair<int, ud::Patch>> imported;
    EditedIn(plugin.State(), &imported);
    bool same_a = false;
    for (const auto& edit : imported) {
        if (edit.first == 533) same_a = edit.second.band[2].feedback == changed_feedback;
    }
    // The click on the bar is no step of its own (variant 3): Undo and Redo of Use A/B before it leave Morph and its
    // draft where the click put them.
    const auto clicked = plugin.State();
    const bool independent = current_number() == 533 && clicked != linked && ctrl_z(false) && ctrl_z(true) && plugin.State() == clicked;
    Report(intact && same_a && independent && linked != on_b, "Morph: A/B pins %d, edited draft only %d, truncated state rejected %d",
           same_a, independent, intact);
    plugin.RecallState(before_morph);
    feed();
    // Open the new drawer via the preset list; check the same path as a player.
    CloseStrip(child);
    press(335);
    save("afterhours-browser.png");
    ClickAt(child, 420, 104);
    const auto before_show = plugin.State();
    int cards = 0;
    int scenes_same = 0, scenes_finite = 0, scenes_moved = 0;
    double scenes_click = 0.0;
    std::string scenes_apart;
    for (int index = 0; index < 12; ++index) {
        ClickAt(child, kStrip.demo(index));
        feed();
        const auto selected = plugin.State();
        const int tag = static_cast<int>(selected.size()) - 8;
        bool ok = tag >= 0 && std::memcmp(selected.data() + tag, "SC01", 4) == 0 && selected[tag + 4] == index + 1
            && selected[tag + 6] == index + 1 && selected[tag + 7] == index + 1;
        if (!ok) break;
        for (int lane = 0; lane < 8; ++lane) ok &= lane_value(lane) == .5;
        if (index == 2) save("afterhours.png");
        ok &= current_number() == 611 && ctrl_z(false) && plugin.State() == before_show;
        ok &= ctrl_z(true) && plugin.State() == selected;
        ok &= plugin.RecallState(selected) && plugin.State() == selected;
        feed();
        {
            // M04, M06: the demo's two ends, Morph drawn 0 to 100 % in 4 s on the host's lane.
            const MorphSweep sweep = SweepMorph(module, host, selected, 0.5, 4.0, 5.0);
            scenes_same += sweep.same == 5 ? 1 : 0;
            scenes_finite += sweep.finite ? 1 : 0;
            scenes_moved += sweep.moved > 0 ? 1 : 0;
            scenes_click = std::fmax(scenes_click, sweep.click);
            if (sweep.same != 5) scenes_apart += " [D" + std::to_string(index + 1) + " " + sweep.apart + "]";
            // The project, for morph_check's measure of what Morph costs on the demos.
            char name[32];
            std::snprintf(name, sizeof(name), "morph-D%02d.state", index + 1);
            if (std::FILE* file = std::fopen((paths.folder + kSeparator + name).c_str(), "wb")) {
                std::fwrite(selected.data(), 1, selected.size(), file);
                std::fclose(file);
            }
        }
        const auto clean = hear(selected);
        OpenPage(child, 3); // the tab beside it
        DragFrom(child, kStrip.bar(0.0), kStrip.bar(1.02));
        feed();
        const auto transformed = plugin.State();
        const auto wide_audio = hear(transformed);
        const auto diff = Compare(clean, wide_audio);
        const auto peak = std::fmax(Peak(clean), Peak(wide_audio));
        ok &= AllNumbers(clean) && AllNumbers(wide_audio) && diff.largest > .0001 && peak > .0001;
        ok &= plugin.RecallState(transformed) && plugin.State() == transformed;
        if (index == 2) save("afterhours-morph.png");
        // Optional musical DI supplied to this test host, never read by the plug-in.
        const auto suffix = std::to_string(index + 1) + ".wav";
        const auto input = paths.folder + "\\..\\..\\dry-" + suffix;
        if (GetFileAttributesA(input.c_str()) != INVALID_FILE_ATTRIBUTES) {
            wav::Sound dry, take;
            std::string error;
            const bool loaded = wav::Read(input, dry, error) && dry.sample_rate == 48000 && dry.right.size() == dry.left.size();
            ok &= loaded;
            if (loaded) {
                plugin.Stop();
                ok &= plugin.RecallState(selected) && plugin.Start(48000);
                take.left.resize(dry.left.size());
                take.right.resize(dry.left.size());
                double high = 0;
                const int stride = 480;
                SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(kStrip.bar(0.0).x, kStrip.bar(0.0).y));
                for (int at = 0; at < static_cast<int>(dry.left.size()); at += stride) {
                    const int count = static_cast<int>(dry.left.size()) - at < stride ? static_cast<int>(dry.left.size()) - at : stride;
                    const double t = static_cast<double>(at) / dry.left.size();
                    const double u = std::fmin(1., std::fmax(0., (t - .25) / .43));
                    const Place axis = kStrip.bar(u * u * (3 - 2 * u));
                    SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(axis.x, axis.y));
                    ok &= plugin.Play(dry.left.data() + at, dry.right.data() + at, take.left.data() + at, take.right.data() + at, count) == Steinberg_kResultOk;
                    for (int j = at; j < at + count; ++j) {
                        ok &= std::isfinite(take.left[j]) && std::isfinite(take.right[j]);
                        high = std::fmax(high, std::fmax(std::fabs(take.left[j]), std::fabs(take.right[j])));
                    }
                }
                SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(kStrip.bar(1.0).x, kStrip.bar(1.0).y));
                ok &= high > .0001 && high < 1 && wav::Write(paths.folder + "\\scene-" + suffix, take);
            }
        }
        Report(ok, "Afterhours D%02d: A/B peak %.4f, change %.4f, endpoints and history %d", index + 1, peak, diff.largest, ok);
        if (ok) ++cards;
        OpenPage(child, 4);
        plugin.RecallState(before_show);
        feed();
    }
    Report(cards == 12 && plugin.State() == before_show, "Afterhours: %d/12 demos, 24 endpoints, program numbering intact", cards);
    Report(scenes_same == 12 && scenes_finite == 12 && scenes_moved == 12 && scenes_click <= 1.5,
           "M04/M06 Morph drawn 0 to 100 %% in 4 s between the ends of the 12 Afterhours demos: the same bits in blocks of 1, 64, "
           "127, 512 and 2048 and offline (%d/12), numbers only (%d/12), the sound moves (%d/12); the largest step x%.2f of A's "
           "or B's standing still (at most x1.5)%s",
           scenes_same, scenes_finite, scenes_moved, scenes_click, scenes_apart.c_str());
    plugin.RecallState(before_morph);
    feed();
    OpenPage(child, 0);
    OpenPage(child, 5); // the original routing
    exact(kStrip.control(0, 4).middle().x, kStrip.control(0, 4).middle().y, "37.5%");
    const double c1 = controller->lpVtbl->getParamNormalized(controller, kFirstControlParameter);
    Report(std::fabs(c1 - 0.375) < 0.0001, "Numeric: free control 1 at %.4f", c1);
    CloseStrip(child);
    exact(631, 646, "100 bpm");
    exact(810, 195, "1/8D");
    const float dotted = tap3().time_ms;
    Report(std::fabs(dotted - 450.f) < 0.001f, "Numeric: dotted eighth at 100 bpm, %.4f ms", dotted);
    press(1040);
    ClickAt(child, 1040, 69);
    check_headers(193, 120, 301, "Expert Wide");
    check_axes(405, 389, 463, 390, 40, "Expert Wide");
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(405, 389));
    Sleep(400);
    SendMessageW(child, WM_TIMER, 1, 0);
    save("inline_track_tip.png");
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(463, 389));
    Sleep(400);
    SendMessageW(child, WM_TIMER, 1, 0);
    save("inline_number_tip.png");
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    const auto before_inline = plugin.State();
    ClickAt(child, 414, 389);
    const bool sought = tap3().feedback == 5.f && ctrl_z(false) && plugin.State() == before_inline;
    ClickAt(child, 463, 390);
    save("inline_selected.png");
    TypeKeys(view, "3.11");
    save("inline_wide.png");
    view->lpVtbl->onKeyDown(view, 0, 2, 0); // Tab to the next tap in the same row
    feed();
    const float wide_fb = tap3().feedback;
    TypeKeys(view, "4.77");
    view->lpVtbl->onKeyDown(view, 0, 2, 1); // Shift+Tab back
    TypeKeys(view, "3.05");
    ClickAt(child, 461, 495); // outside accepts the first entry and selects the other one
    keyboard(kKeyEscape);
    feed();
    std::vector<std::pair<int, ud::Patch>> by_tab;
    EditedIn(plugin.State(), &by_tab);
    bool next_tap = false;
    for (const auto& change : by_tab) {
        if (change.first == 611) next_tap = std::fabs(change.second.band[3].feedback - 4.77f) < 0.001f;
    }
    const bool previous_tap = std::fabs(tap3().feedback - 3.05f) < 0.001f;
    DoubleClickAt(child, 463, 390);
    feed();
    const bool reset = tap3().feedback == ud::kPedalPatches.patch[PlaceOfName("611")].band[2].feedback;
    Report(sought && next_tap && previous_tap && reset, "Inline: seek %d, Tab %d, reverse and outside %d, double-click %d",
           sought, next_tap, previous_tap, reset);
    press(1040);
    ClickAt(child, 1040, 93);
    check_headers(110, 66, 285, "Expert Compact");
    check_axes(CellX(2), CellY(kFeedbackRow), CellX(2), CellY(kFeedbackRow), 40, "Expert Compact");
    ClickAt(child, CellX(2), CellY(kFeedbackRow));
    TypeKeys(view, "3.22");
    keyboard(kKeyReturn);
    feed();
    const float compact_fb = tap3().feedback;
    DoubleClickAt(child, kViewButtonX, kTopMiddle);
    press(1040);
    ClickAt(child, 1040, 117);
    check_headers(237, 114, 88, "Matrix");
    check_axes(443, 245, 500, 245, 40, "Matrix");
    DragFrom(child, 500, 245, 510, 245, MK_SHIFT);
    const float precise = tap3().feedback;
    const bool back_to_typed = ctrl_z(false) && std::fabs(tap3().feedback - 3.22f) < 0.0001f;
    Report(std::fabs(precise - 3.32f) < 0.0001f && back_to_typed,
           "Inline: typed 3.22, fine drag to %.4f, exact undo %d", precise, back_to_typed);
    ClickAt(child, 500, 245);
    TypeKeys(view, "3.33");
    save("inline_matrix.png");
    keyboard(kKeyReturn);
    feed();
    const float matrix_fb = tap3().feedback;
    press(1040);
    ClickAt(child, 1040, 165);
    ClickAt(child, 348, 253);
    check_axes(293, 409, 293, 476, 40, "Vintage");
    ClickAt(child, 293, 476);
    TypeKeys(view, "3.44");
    keyboard(kKeyReturn);
    feed();
    const float pedal_fb = tap3().feedback;
    Report(std::fabs(wide_fb - 3.11f) < 0.001f && std::fabs(compact_fb - 3.22f) < 0.001f &&
           std::fabs(matrix_fb - 3.33f) < 0.001f && std::fabs(pedal_fb - 3.44f) < 0.001f,
           "Numeric: same parameter in Wide %.3f, Compact %.3f, Matrix %.3f, Vintage %.3f", wide_fb, compact_fb, matrix_fb, pedal_fb);
    view->lpVtbl->onKeyDown(view, u'f', 0, 4);
    TypeKeys(view, "55");
    save("browser_vintage.png");
    keyboard(kKeyEscape);


    close();
}

void CheckVintage(Module& module, HostContext& host, const Paths& paths) {
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Vintage: create processor");
        return;
    }
    auto* controller = plugin.controller;
    auto* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(1120, 700);
    const auto close = [&]() {
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    };
    if (!view || !frame.window) {
        Report(false, "Vintage: create window");
        close();
        return;
    }
    void* scale_face = nullptr;
    if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
        auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
        dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
        dpi->lpVtbl->release(dpi);
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    const auto sized = [&](int width, int height) {
        Steinberg_ViewRect size = {};
        RECT rect = {};
        return GetClientRect(child, &rect) && rect.right == width && rect.bottom == height
            && view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk && size.right == width && size.bottom == height;
    };
    if (!child || !sized(1120, 700)) {
        Report(false, "Vintage: default view size 1120 x 700");
        close();
        return;
    }
    const auto save = [&](const char* name) {
        const Picture pic = PictureOf(child, false);
        png::WriteRgb(paths.folder + "\\" + name, pic.rgb.data(), pic.width, pic.height);
        return pic;
    };
    Pump(100);
    const auto initial = plugin.State();
    ClickAt(child, 392, 326);                        // TIME of tap 3
    ClickAt(child, 1040, 30);
    ClickAt(child, 1040, 165);                       // fifth item: Vintage
    Stream layout;
    controller->lpVtbl->getState(controller, layout.AsStream());
    const bool pedal = layout.bytes.size() == 60 && TakeNumber(layout.bytes.data() + 24) == 4;
    Report(pedal && initial == plugin.State(), "Vintage: switching views preserves the patch");
    if (!pedal) {
        save("vintage_error.png");
        close();
        return;
    }
    const auto play = [&]() {
        float in[512], left[512], right[512];
        for (int b = 0; b < 26; ++b) {
            for (int n = 0; n < 512; ++n) {
                in[n] = 0.37f * static_cast<float>(std::sin((b * 512 + n) * 0.031));
            }
            plugin.Play(in, in, left, right, 512);
        }
        SendMessageW(child, WM_TIMER, 1, 0);
    };
    play();
    const auto live = save("vintage_play.png");
    {
        const auto before_about = plugin.State();
        ClickAt(child, 130, 45);                   // the wordmark
        const bool shown = AboutShown(save("about_vintage.png"));
        const bool escaped = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue
            && !AboutShown(PictureOf(child, false));
        Report(shown && escaped && plugin.State() == before_about, "Vintage: About opens from the wordmark %d, Escape closes it %d", shown, escaped);
    }
    const COLORREF mint = RGB(106,241,207);
    Report(PixelIs(live, 880, 136, mint) && PixelIs(live, 880, 144, mint) && PixelIs(live, 880, 170, mint)
        && PixelIs(live, 880, 178, mint), "Vintage: stereo input and output");
    const auto pedal_tip = [&]() {
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(880,622));
        Sleep(400);
        SendMessageW(child, WM_TIMER, 1, 0);
        const auto picture = PictureOf(child, false);
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
        for (int x = 200; x < 1000; ++x) {
            if (PixelIs(picture, x, 490, RGB(255,196,99))) {
                return true;
            }
        }
        return false;
    };
    const bool hints = pedal_tip();
    ClickAt(child, 1020, 46);
    save("vintage_menu.png");
    ClickAt(child, 1020, 204);
    const bool hidden = !pedal_tip();
    ClickAt(child, 1020, 46);
    ClickAt(child, 1020, 204);
    ClickAt(child, 882, 46);
    save("vintage_controls.png");
    ClickAt(child, 882, 46);
    ClickAt(child, 184, 137);
    save("vintage_presets.png");
    ClickAt(child, 765, 336);
    Report(hints && hidden && initial == plugin.State(), "Vintage: visible tap tempo tip %d, disabled %d, popups leave patch unchanged", hints, hidden);
    ClickAt(child, 787, 40);
    ClickAt(child, 1030, 252);
    play();
    const auto edit = save("vintage_edit.png");
    const auto solo3 = [](const Picture& frame) { return PixelIs(frame, 347, 276, RGB(255,203,80)); };
    ClickAt(child, 68, 255);
    ClickAt(child, 153, 253);
    ClickAt(child, 346, 253);
    Report(solo3(edit) && !solo3(PictureOf(child, false)) && plugin.State() == initial,
           "Vintage: selected tap, Solo, Clear Solo and page changes are non-destructive");
    const auto tap3 = [&]() {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) {
                return edit.second.band[2];
            }
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[2];
    };
    const auto before = tap3();
    DragFrom(child, 293, 408, 293, 380);
    const auto filter = tap3();
    ClickAt(child, 1000, 450);
    const bool input = tap3().input_on != before.input_on;
    ClickAt(child, 700, 42);
    DragFrom(child, 293, 408, 293, 380);
    const bool feedback = tap3().feedback > before.feedback;
    ClickAt(child, 940, 254);
    const bool off = !tap3().on;
    ClickAt(child, 940, 254);
    Report(filter.low_cut > before.low_cut && input && feedback && off && tap3().on,
           "Vintage: Edit filter %d, input %d, Play feedback %d, on/off %d", filter.low_cut > before.low_cut, input, feedback, off);
    {
        ClickAt(child, 153, 253);                      // tap 1 selected
        const bool single_keeps = tap3().on;
        DoubleClickAt(child, 346, 253);                // tap 3 key
        const auto key_off = PictureOf(child, false);
        const bool key_toggled = !tap3().on;
        const bool lamp_dark = !PixelIs(key_off, 336, 256, RGB(255,239,187)) && !PixelIs(key_off, 336, 256, RGB(138,227,195));
        DoubleClickAt(child, 346, 253);
        const bool key_back = tap3().on;
        Report(single_keeps && key_toggled && lamp_dark && key_back,
               "Vintage: tap key click keeps %d, double click off %d (lamp %d), again on %d",
               single_keeps, key_toggled, lamp_dark, key_back);
    }
    ClickAt(child, 1020, 620);
    const bool bypass = handler.last_id == kBypassParameter && handler.last_value == 1.0;
    ClickAt(child, 1020, 620);
    const bool active = handler.last_id == kBypassParameter && handler.last_value == 0.0;
    DragFrom(child, 712, 600, 712, 630);
    const bool level = handler.last_id == kLevelParameter && handler.last_value == NormalizedOfLevel(kLevelZeroStep - 10);
    DoubleClickAt(child, 712, 600);
    Report(bypass && active && level && handler.last_value == NormalizedOfLevel(kLevelZeroStep) && handler.in_order,
           "Vintage: VST3 Active/bypass %d/%d, vertical output %d and double click reset", active, bypass, level);
    ClickAt(child, 880, 620);
    Sleep(400);
    SendMessageW(child, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(880, 620));
    SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(880, 620));
    const auto tempo = TempoIn(plugin.State(), 611);
    const float bpm = tempo.size() >= 4 ? TakeFloat(tempo.data()) : 0;
    const auto manual = plugin.State();
    ClickAt(child, 700, 178);
    const auto synced = plugin.State();
    ClickAt(child, 880, 620);
    Sleep(300);
    ClickAt(child, 880, 620);
    Report(bpm > 125 && bpm < 165 && synced == plugin.State() && synced != manual,
           "Vintage: two taps including WM_LBUTTONDBLCLK (%.1f BPM), Host sync locks tap tempo", bpm);
    ClickAt(child, 700, 178);
    // The LED is a beat clock, not just mouse feedback. No audio callbacks here.
    const auto green = [](const Picture& pic, int x, int y) {
        return pic.rgb.empty() ? -1 : static_cast<int>(pic.rgb[(pic.width * y + x) * 3 + 1]);
    };
    const auto light = [&](const Picture& pic) { return green(pic, 880, 562); };
    const auto tick = [&]() { SendMessageW(child, WM_TIMER, 1, 0); };
    const auto tap_clock = [&]() {
        ClickAt(child, 880, 620);
        const auto started = GetTickCount64();
        const int pressed = light(PictureOf(child, false));
        Sleep(215);
        tick();
        const int dim = light(PictureOf(child, false));
        const auto until = started + static_cast<ULONGLONG>(60000.0 / bpm + 20);
        const auto now = GetTickCount64();
        if (now < until) {
            Sleep(static_cast<DWORD>(until - now));
        }
        tick();
        const int again = light(PictureOf(child, false));
        Report(pressed > 200 && dim < 100 && again > 150, "Vintage clock: tap / release / next beat %d %d %d", pressed, dim, again);
    };
    tap_clock();
    // Compare a full turn and tile re-rasterisation with a small allowance for subpixel
    // coverage and the engine's fixed-point phase counter. A one-pixel shift still fails.
    const auto same_scope = [](const Picture& a, const Picture& b) {
        if (a.width != b.width || a.height != b.height || a.width < 608 || a.height < 187) {
            return false;
        }
        int total = 0;
        for (int y = 131; y < 187; ++y) {
            const int at = (a.width * y + 456) * 3;
            for (int i = at; i < at + 152 * 3; ++i) {
                const int diff = std::abs(static_cast<int>(a.rgb[i]) - b.rgb[i]);
                if (diff > 4) {
                    return false;
                }
                total += diff;
            }
        }
        return total < 2500;
    };
    const auto scope_height = [&](const Picture& pic) {
        int height = 0;
        for (int y = 130; y < 189; ++y) {
            for (int x = 458; x < 606; ++x) {
                if (green(pic, x, y) > 160 && std::abs(y - 159) > height) {
                    height = std::abs(y - 159);
                }
            }
        }
        return height;
    };
    DragFrom(child, 471, 410, 471, 310);           // speed 5; depth still zero
    tick();
    const auto flat = PictureOf(child, false);
    Sleep(130);
    tick();
    const bool no_depth = same_scope(flat, PictureOf(child, false)) && scope_height(flat) <= 1;
    DragFrom(child, 649, 410, 649, 370);           // depth 2
    const auto low = scope_height(PictureOf(child, false));
    DragFrom(child, 649, 410, 649, 280);           // depth 8.5
    const auto high = PictureOf(child, false);
    Sleep(145);
    tick();
    const bool running = !same_scope(high, PictureOf(child, false));
    ClickAt(child, 153, 253);                      // tap 1 still has no depth
    const bool selected = same_scope(flat, PictureOf(child, false));
    ClickAt(child, 346, 253);
    DragFrom(child, 471, 410, 471, 510);           // speed zero holds the phase
    tick();
    const auto stopped = PictureOf(child, false);
    Sleep(100);
    tick();
    const bool still = same_scope(stopped, PictureOf(child, false));
    Report(no_depth && low > 4 && scope_height(high) > low && running && selected && still,
           "Vintage scope: zero depth %d, excursion %d -> %d, motion %d, selection %d, zero speed %d",
           no_depth, low, scope_height(high), running, selected, still);

    // One LFO period per half note, two lamp pulses. Play a real 48 kHz stream in blocks of 480.
    DoubleClickAt(child, 471, 410);
    ClickAt(child, 75, 167);                       // 1/2 in the Wide note picker
    ClickAt(child, 700, 178);                      // Host sync
    Steinberg_Vst_ProcessContext ctx = {};
    ctx.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid
        | Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid
        | Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
    ctx.sampleRate = 48000;
    ctx.tempo = 120;
    float tone[480], out_l[480], out_r[480];
    for (int n = 0; n < 480; ++n) {
        tone[n] = 0.36f * static_cast<float>(std::sin(n * 6.28318530718 / 120.0));
    }
    const auto at_beat = [&](double end) {
        for (int b = 4; b > 0; --b) {
            ctx.projectTimeMusic = end - b * ctx.tempo / 6000.0;
            plugin.Play(tone, tone, out_l, out_r, 480, nullptr, nullptr, &ctx);
        }
        tick();
    };
    for (int i = -24; i < 0; ++i) {
        at_beat(i * 0.08 + 0.001);
    }
    const auto steady = plugin.State();
    int correct = 0;
    bool travelling = false, same_period = false, partial = true;
    Picture start;
    for (int i = 0; i <= 25; ++i) {
        at_beat(i * 0.08 + 0.001);
        char name[48];
        std::snprintf(name, sizeof(name), "vintage_motion_%02d.png", i);
        const auto frame_pic = save(name);
        if (i == 0) {
            start = frame_pic;
        } else if (i == 6) {
            travelling = !same_scope(start, frame_pic);
        } else if (i == 25) {
            same_period = same_scope(start, frame_pic);
        }
        if (i == 0 || i == 4 || i == 12 || i == 13 || i == 18 || i == 25) {
            const bool bright = i == 0 || i == 13 || i == 25;
            correct += (bright ? light(frame_pic) > 160 : light(frame_pic) < 100) ? 1 : 0;
        }
        if (i == 3 || i == 13) {
            const auto update = PictureOf(child, false, true);
            const bool matched = same_scope(update, frame_pic) && light(frame_pic) == light(update);
            if (!matched) {
                std::snprintf(name, sizeof(name), "vintage_tiles_%02d.png", i);
                png::WriteRgb(paths.folder + "\\" + name, update.rgb.data(), update.width, update.height);
            }
            partial = partial && matched;
        }
    }
    ctx.tempo = 90;
    at_beat(31.51);
    const int off_beat = light(PictureOf(child, false));
    at_beat(-1.999);
    const int downbeat = light(PictureOf(child, false));
    Report(travelling && same_period && correct == 6 && partial && off_beat < 100 && downbeat > 200 && steady == plugin.State(),
           "Vintage transport: LFO %d, period %d, LED %d/6, partial paints %d, seek %d -> %d, audio state unchanged %d",
           travelling, same_period, correct, partial, off_beat, downbeat, steady == plugin.State());
    ClickAt(child, 700, 178);
    Steinberg_ViewRect larger = {0,0,1400,875};
    view->lpVtbl->onSize(view, &larger);
    Stream kept;
    controller->lpVtbl->getState(controller, kept.AsStream());
    const bool prefs = kept.bytes.size() == 60 && TakeNumber(kept.bytes.data() + 24) == 4
        && TakeFloat(kept.bytes.data() + 52) == 1.25f && TakeFloat(kept.bytes.data() + 36) == 1.0f;
    DoubleClickAt(child, 1275, 52);
    const bool old_size = sized(1120, 700);
    DoubleClickAt(child, 1040, 30);
    const bool own_size = sized(1400, 875);
    Instance fresh;
    bool recalled = fresh.Make(module, host, nullptr) && prefs;
    if (recalled) {
        auto* other = fresh.controller;
        Stream previous, restored, upgraded;
        kept.at = 0;
        recalled = other->lpVtbl->setState(other, kept.AsStream()) == Steinberg_kResultOk;
        other->lpVtbl->getState(other, restored.AsStream());
        previous.bytes = kept.bytes;
        previous.bytes.resize(52);
        previous.bytes[4] = 7;
        previous.bytes[24] = 3;
        recalled = recalled && restored.bytes == kept.bytes && other->lpVtbl->setState(other, previous.AsStream()) == Steinberg_kResultOk;
        other->lpVtbl->getState(other, upgraded.AsStream());
        recalled = recalled && upgraded.bytes.size() == 60 && TakeNumber(upgraded.bytes.data() + 24) == 3
            && TakeFloat(upgraded.bytes.data() + 52) == 1.0f;
    }
    fresh.Free();
    Report(prefs && old_size && own_size && recalled, "Vintage: independent zoom %d, view history %d/%d, v9 round trip and v7 upgrade %d",
           prefs, old_size, own_size, recalled);
    close();
}

/// Sync to host as a state keeps it: the last four bytes.
bool SyncIn(const std::vector<unsigned char>& state) { return state.size() >= 4 && TakeNumber(state.data() + state.size() - 4) == 1; }

/// A note's length at a tempo, as the plug-in works it out.
float NoteMsAt(double wholes, double bpm) { return static_cast<float>(wholes * 4.0 * 60000.0 / bpm); }

int NoteX(int index) { return 12 + 4 + (index / 14) * 99 + 45; }
int NoteY(int index) { return 46 + 24 + (index % 14) * 14 + 7; }
constexpr int kSpeedRow = 5, kWholeY = 584, kPatchLevelX = 411, kTempoX = 503, kSyncX = 574;
constexpr int kEighth = 10, kQuarter = 7, kHalf = 4, kNineSixtyFourths = 29;     // their places in the notes' list

void CheckTempo(Module& module, HostContext& host, const Paths& paths) {
    const int place = PlaceOfName("011");

    // The window: TIME of band 5 by a double click - the notes' list over the graph -, 1/8 clicked; the patch's tempo by
    // the wheel; the note dragged and turned; SPEED of band 6 a note; Sync to host.
    {
        Handler handler;
        Instance plugin;
        if (!plugin.Make(module, host, &handler) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
            Report(false, "the tempo: the plug-in starts");
            return;
        }
        Audio audio;
        handler.forward_to = &audio.wanted;
        handler.forward_level_to = &audio.wanted_level;
        handler.forward_controls_to = audio.wanted_control;
        audio.Start(plugin);
        Steinberg_Vst_IEditController* controller = plugin.controller;
        LoadCompact(controller);
        Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
        Steinberg_ViewRect size = {};
        if (view == nullptr || view->lpVtbl->getSize(view, &size) != Steinberg_kResultOk) {
            Report(false, "the tempo: a view");
            audio.Stop();
            plugin.Stop();
            plugin.Free();
            return;
        }
        Frame frame;
        frame.window = MakeHostWindow(size.right, size.bottom);
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->attached(view, frame.window, "HWND");
        HWND child = GetWindow(frame.window, GW_CHILD);
        const auto close = [&]() {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
            DestroyWindow(frame.window);
            audio.Stop();
            plugin.Stop();
            return plugin.Free() == 0 && handler.holds == 1 && frame.holds == 1;
        };
        if (child == nullptr || size.right != kViewWidth) {
            Note("the screen is not at a scale of 1: the tempo's window is not checked here");
            close();
        } else {
            Pump(300);
            DoubleClickAt(child, CellX(4), CellY(kTimeRow));
            Pump(150);
            const Picture notes = PictureOf(frame.window, true);
            png::WriteRgb(paths.folder + "\\window_notes.png", notes.rgb.data(), notes.width, notes.height);
            ClickAt(child, NoteX(kEighth), NoteY(kEighth));
            std::vector<std::pair<int, ud::Patch>> edited;
            EditedIn(plugin.State(), &edited);
            const bool picked = TempoIn(plugin.State(), 11) == TempoBytes(120.0f, 4, kEighth) && edited.size() == 1
                && edited[0].second.band[4].time_ms == 250.0f;
            TurnWheelAt(child, kTempoX, kWholeY, 10);
            const bool tempo_moved = TempoIn(plugin.State(), 11) == TempoBytes(130.0f, 4, kEighth);
            DragFrom(child, CellX(4), CellY(kTimeRow), CellX(4), CellY(kTimeRow) - 12);
            const bool dragged = TempoIn(plugin.State(), 11) == TempoBytes(130.0f, 4, kNineSixtyFourths);
            TurnWheelAt(child, CellX(4), CellY(kTimeRow), -1);
            const bool turned = TempoIn(plugin.State(), 11) == TempoBytes(130.0f, 4, kEighth);
            DoubleClickAt(child, CellX(5), CellY(kSpeedRow));
            ClickAt(child, NoteX(kHalf), NoteY(kHalf));
            const bool speed_note = TempoIn(plugin.State(), 11) == TempoBytes(130.0f, 4, kEighth, 5, kHalf);
            const bool sync_off = !SyncIn(plugin.State());
            ClickAt(child, kSyncX, kWholeY);
            const bool synced = SyncIn(plugin.State());
            TurnWheelAt(child, kTempoX, kWholeY, 5);  // the host's tempo now: the wheel moves nothing
            const bool held = TempoIn(plugin.State(), 11) == TempoBytes(130.0f, 4, kEighth, 5, kHalf);
            Pump(150);
            const Picture after = PictureOf(frame.window, true);
            png::WriteRgb(paths.folder + "\\window_tempo.png", after.rgb.data(), after.width, after.height);
            const bool gone = close();
            Report(picked && tempo_moved && dragged && turned && speed_note && sync_off && synced && held && gone,
                   "the tempo in the window: a double click on TIME of band 5 opens the notes' list, 1/8 clicked - the band's TIME is that note (250 ms at 120, kept as a number too); the wheel over TEMPO: 130; the note dragged up: the next longer (9/64), the wheel down: 1/8 again; SPEED of band 6: 1/2; Sync to host on, kept in the project - and TEMPO then the host's, the wheel moves nothing");
        }
    }

    // The sound. 011 from a project: band 5's TIME 1/8 at the patch's 130 - the bits of the pedal given 011 with band 5 at
    // exactly that (230.77 ms).
    Stereo in = TestSound(48000.0, 4.0);
    in.Resize(5 * 48000);
    std::vector<ud::Patch> table(ud::kPedalPatches.patch, ud::kPedalPatches.patch + kFactoryPlaces);
    ud::Patch kept = table[place];
    kept.band[4].time_ms = 250.0f;                  // as it was when the note was chosen at 120
    std::vector<ud::Patch> expected = table;
    expected[place].band[4].time_ms = NoteMsAt(0.125, 130.0);
    Instance timed;
    bool timed_ok = false, timed_kept = false;
    Difference to_note = {}, to_number = {};
    const std::vector<unsigned char> timed_state = StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, kept}}, 6, 404, {}, false,
                                                              {TempoBytes(130.0f, 4, kEighth)});
    if (timed.Make(module, host, nullptr) && timed.RecallState(timed_state) && timed.Start(48000.0)) {
        const Stereo out = Through(timed, in, {512}, {});
        timed_kept = timed.State() == timed_state;
        timed.Stop();
        to_note = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, expected.data()));
        std::vector<ud::Patch> as_number = table;
        as_number[place] = kept;
        to_number = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, as_number.data()));
        timed_ok = AllNumbers(out);
    }
    timed.Free();

    // SPEED of band 6 a quarter note at 120: a turn in 0.5 s - the bits of the pedal asked for 2 Hz on that band (the
    // engine's own pace, not one of SPEED's steps).
    Instance paced;
    bool paced_ok = false;
    Difference to_pace = {}, to_speed = {};
    if (paced.Make(module, host, nullptr)
        && paced.RecallState(StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, table[place]}}, 6, 404, {}, false,
                                        {TempoBytes(120.0f, -1, 0, 5, kQuarter)}))
        && paced.Start(48000.0)) {
        const Stereo out = Through(paced, in, {512}, {});
        paced.Stop();
        ud::Request rate;
        rate.kind = ud::Request::Kind::SetRate;
        rate.number = 5;
        rate.value = 2.0f;
        Event at_start{0, -1};
        at_start.asks = {rate};
        to_pace = Compare(out, Reference(48000.0, place, in, {at_start}, true, true, kLevelZeroStep, table.data()));
        to_speed = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, table.data()));
        paced_ok = AllNumbers(out);
    }
    paced.Free();
    Report(timed_ok && timed_kept && to_note.samples == 0 && to_number.samples > 0 && paced_ok && to_pace.samples == 0 && to_speed.samples > 0,
           "011 from a project, band 5's TIME 1/8 at the patch's tempo 130: the bits of the pedal given band 5 at 230.77 ms (%zu samples differ), not at the 250 kept as a number (%zu differ); the state comes back the same. SPEED of band 6 a quarter note at 120: the bits of the pedal asked for a turn every 0.5 s (%zu differ), not of SPEED 3.8 (%zu differ)",
           to_note.samples, to_number.samples, to_pace.samples, to_speed.samples);

    // Sync to host: band 5 alone, without modulation, its TIME 1/8; the host plays at 100, then at 120 from the second
    // second. A click at 0.5 s comes back 300 ms later, one at 1.5 s 250 ms later - to the sample. (The patch's own 130
    // would have it at 230.77 ms.)
    ud::Patch alone = table[place];
    for (int band = 0; band < ud::kBands; ++band) {
        alone.band[band].on = band == 4;
    }
    alone.band[4].depth = 0.0f;
    alone.band[4].feedback = 0.0f;
    alone.band[4].pan = 0.0f;
    alone.band[4].time_ms = 250.0f;
    alone.direct_level = 0.0f;
    Instance synced;
    std::size_t first_echo = 0, second_echo = 0;
    bool synced_ok = false;
    if (synced.Make(module, host, nullptr)
        && synced.RecallState(StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, alone}}, 6, 404, {}, true,
                                         {TempoBytes(130.0f, 4, kEighth)}))
        && synced.Start(48000.0)) {
        const std::size_t frames = 3 * 48000;
        Stereo click, out;
        click.Resize(frames);
        out.Resize(frames);
        click.left[24000] = click.right[24000] = 0.5f;
        click.left[72000] = click.right[72000] = 0.5f;
        Steinberg_Vst_ProcessContext context = {};
        context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
        context.sampleRate = 48000.0;
        bool all_ok = true;
        for (std::size_t at = 0; at < frames; at += 512) {
            const int count = static_cast<int>(frames - at < 512 ? frames - at : 512);
            context.tempo = at < 48000 ? 100.0 : 120.0;
            all_ok = all_ok && synced.Play(click.left.data() + at, click.right.data() + at, out.left.data() + at, out.right.data() + at, count,
                                           nullptr, nullptr, &context) == Steinberg_kResultOk;
        }
        const auto loudest = [&](std::size_t from, std::size_t to) {
            std::size_t where = from;
            for (std::size_t n = from; n < to; ++n) {
                where = std::fabs(out.left[n]) > std::fabs(out.left[where]) ? n : where;
            }
            return where;
        };
        first_echo = loudest(24001, 72000);
        second_echo = loudest(72001, frames);
        synced_ok = all_ok && AllNumbers(out);
        synced.Stop();
    }
    synced.Free();
    Report(synced_ok && first_echo == 24000 + 300 * 48 && second_echo == 72000 + 250 * 48,
           "Sync to host, band 5's TIME 1/8: at the host's 100 a click comes back %.2f ms later (300), after the host went to 120 %.2f ms later (250) - not at the patch's own 130 (230.77)",
           (static_cast<double>(first_echo) - 24000.0) / 48.0, (static_cast<double>(second_echo) - 72000.0) / 48.0);
}


// ---- checks: Host sync's menu (0.8, 3.8, G12; the author's decision 17, UI-01) --------------------------------------------
// A right click on Host sync opens a menu of its own in every layout: In time, Snap to grid (its step in brackets), the
// caption Grid, the grid's steps 1/4 .. 1/64 with the one in use marked, and Triplet. Its rows are 24 high in the
// 1120-wide layouts and 20 in Compact, from 3 under the menu's top; the caption 20 and 17, with a rule's 6 above it. The
// menu opens at the click, or higher where it would not fit under it, and keeps inside the window on the right. What
// In time and Snap to grid did is said over the graph, on the paper of a menu, for a while.

struct SyncMenuLayout {
    unsigned mode;                                  // as the view's state has it
    const char* name;
    int width, height;                              // the window at a scale of 1
    int x, y;                                       // the middle of Host sync
    int notice_x, notice_y;                         // a point of the line over the graph that no words reach
    int tempo_x, tempo_y;                           // TEMPO
    int name_x, name_y;                             // the preset's name
};

constexpr SyncMenuLayout kSyncMenuLayouts[] = {
    {0, "compact", 628, 608, 574, 584, 603, 57, 503, 584, 200, 25},
    {1, "wide", 1120, 700, 1024, 662, 700, 73, 844, 662, 330, 31},  // (Modern's panel on the right has a menu's paper itself)
    {2, "matrix", 1120, 700, 764, 640, 700, 73, 645, 640, 330, 31},
    {3, "modern", 1120, 700, 764, 640, 700, 73, 645, 640, 330, 31},
    {4, "vintage", 1120, 700, 705, 177, 700, 73, 704, 128, 220, 120},
};

enum SyncMenuItem { kInTimeItem, kSnapItem, kGridCaption, kGrid4, kGrid8, kGrid16, kGrid32, kGrid64, kTripletItem };

/// A point inside one row of Host sync's menu opened by a right click on Host sync.
POINT SyncMenuPoint(const SyncMenuLayout& layout, int item) {
    const bool wide = layout.mode != 0;
    const int row = wide ? 24 : 20, caption = wide ? 20 : 17, rule = 6;
    const int height = 3 + 2 * row + rule + caption + 6 * row + 3;
    const int top = layout.y + height > layout.height ? layout.height - height : layout.y;
    int y = top + 3;
    if (item <= kSnapItem) {
        y += item * row + row / 2;
    } else if (item == kGridCaption) {
        y += 2 * row + rule + caption / 2;
    } else {
        y += 2 * row + rule + caption + (item - kGrid4) * row + row / 2;
    }
    return POINT{std::min(layout.x + 40, layout.width - 60), y};
}

COLORREF ColourAt(const Picture& picture, int x, int y) {
    if (x < 0 || y < 0 || x >= picture.width || y >= picture.height || picture.rgb.empty()) {
        return CLR_INVALID;
    }
    const std::uint8_t* pixel = picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
    return RGB(pixel[0], pixel[1], pixel[2]);
}

/// The share of the pixels two pictures of the same size do not have alike (1: not the same size).
double ShareApart(const Picture& one, const Picture& other) {
    if (one.width != other.width || one.height != other.height || one.rgb.empty()) {
        return 1.0;
    }
    std::size_t differ = 0;
    for (std::size_t at = 0; at < one.rgb.size(); at += 3) {
        differ += one.rgb[at] != other.rgb[at] || one.rgb[at + 1] != other.rgb[at + 1] || one.rgb[at + 2] != other.rgb[at + 2] ? 1 : 0;
    }
    return static_cast<double>(differ) / static_cast<double>(one.rgb.size() / 3);
}

/// In each layout, on 732 from a project with line 4's TAP at 3 % of its loop of 1/2 (a number, kept at 120 without
/// notes, as 0.6 and 0.7 keep an edit): the menu opens and changes nothing; the grid's step goes into the view's state;
/// In time and Snap to grid are one step of Undo each and say what they did. Then (G15, 3.9) a double click on TEMPO
/// gives the tempo 732 keeps - the factory's, not 120 - and the preset's menu reverts it to the factory, one step each;
/// in Compact "The factory's value" on TIME gives the factory's note back, and a note that does not fit at the tempo
/// (3.5) is named in TIME's tip. Pictures are left in the folder for the author (G12).
void CheckSyncMenu(Module& module, HostContext& host, const Paths& paths) {
    const int rhythm = PlaceOfName("732");
    ud::Patch tapped = ud::kPedalPatches.patch[rhythm];
    tapped.band[3].tap = 3.0f;                      // on 1/16 the nearest step would be the direct sound: it takes 12.5 %
    const std::vector<unsigned char> project = StateBytes(732, false, 0, std::vector<ControlBytes>(8), {{732, tapped}});
    for (const SyncMenuLayout& layout : kSyncMenuLayouts) {
        Handler handler;
        Instance plugin;
        Stream view_state;
        view_state.bytes = ViewStateBytes(layout.mode);
        if (!plugin.Make(module, host, &handler) || !plugin.Start(48000.0)
            || plugin.controller->lpVtbl->setState(plugin.controller, view_state.AsStream()) != Steinberg_kResultOk
            || !plugin.RecallState(project)) {
            Report(false, "G12 %s: the plug-in starts with 732 from a project", layout.name);
            plugin.Free();
            continue;
        }
        auto* controller = plugin.controller;
        auto* view = controller->lpVtbl->createView(controller, "editor");
        Frame frame;
        frame.window = MakeHostWindow(layout.width, layout.height);
        const auto close = [&]() {
            if (view) {
                view->lpVtbl->removed(view);
                view->lpVtbl->setFrame(view, nullptr);
                view->lpVtbl->release(view);
            }
            DestroyWindow(frame.window);
            plugin.Stop();
            return plugin.Free() == 0;
        };
        if (!view || !frame.window) {
            Report(false, "G12 %s: a window", layout.name);
            close();
            continue;
        }
        void* scale_face = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->attached(view, frame.window, "HWND");
        HWND child = GetWindow(frame.window, GW_CHILD);
        RECT client = {};
        if (!child || !GetClientRect(child, &client) || client.right != layout.width || client.bottom != layout.height) {
            Note("the screen is not at a scale of 1: Host sync's menu is not checked here");
            close();
            continue;
        }
        const std::string prefix = paths.folder + "\\sync_";
        const auto save = [&](const char* what, const Picture& picture) {
            png::WriteRgb(prefix + what + "_" + layout.name + ".png", picture.rgb.data(), picture.width, picture.height);
        };
        const auto view_bytes = [&]() {
            Stream bytes;
            controller->lpVtbl->getState(controller, bytes.AsStream());
            return bytes.bytes;
        };
        const auto grid_is = [&](std::uint32_t denominator, bool triplet) {
            const auto bytes = view_bytes();
            if (denominator == 16 && !triplet) {
                return bytes.size() == 60;
            }
            return bytes.size() == 72 && std::memcmp(bytes.data() + 60, "GS01", 4) == 0 && TakeNumber(bytes.data() + 64) == denominator
                && TakeNumber(bytes.data() + 68) == (triplet ? 1u : 0u);
        };
        const auto choose = [&](int item) {
            RightClickAt(child, layout.x, layout.y);
            const POINT at = SyncMenuPoint(layout, item);
            ClickAt(child, at.x, at.y);
        };
        const auto ctrl_z = [&]() { return view->lpVtbl->onKeyDown(view, u'z', 0, 4) == Steinberg_kResultTrue; };
        const auto let_time_pass = [&](int ticks) {
            for (int tick = 0; tick < ticks; ++tick) {
                SendMessageW(child, WM_TIMER, 1, 0);
            }
        };
        Pump(100);
        const auto initial = plugin.State();
        const Picture closed = PictureOf(child, false);

        // The menu opens and changes nothing; Escape closes it.
        RightClickAt(child, layout.x, layout.y);
        const Picture opened = PictureOf(child, false);
        save("menu", opened);
        const POINT caption = SyncMenuPoint(layout, kGridCaption);
        const COLORREF paper = ColourAt(opened, caption.x + 30, caption.y);
        const bool opens = ShareApart(closed, opened) > 0.01 && plugin.State() == initial && grid_is(16, false);
        const bool escapes = view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0) == Steinberg_kResultTrue
            && ShareApart(closed, PictureOf(child, false)) < 0.001;

        // The grid's step: a setting of the plug-in's, kept with the view.
        choose(kGrid8);
        const bool eighth = grid_is(8, false);
        choose(kTripletItem);
        const bool eighth_triplet = grid_is(8, true);
        RightClickAt(child, layout.x, layout.y);
        save("menu_triplet", PictureOf(child, false));
        view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
        choose(kGrid16);
        const bool sixteenth_triplet = grid_is(16, true);
        choose(kTripletItem);
        const bool sixteenth = grid_is(16, false);
        const bool patch_kept = plugin.State() == initial;

        // In time: 732's loops onto its notes (the factory's, its milliseconds being the factory's) - one step of Undo.
        choose(kInTimeItem);
        const auto timed = plugin.State();
        const auto tempo = TempoIn(timed, 732);
        bool notes = false;
        for (std::size_t at = 4; at < 12 && tempo.size() == 28; ++at) {
            notes = notes || tempo[at] != 0;
        }
        std::vector<std::pair<int, ud::Patch>> timed_edits;
        EditedIn(timed, &timed_edits);
        const bool taps_kept = timed_edits.size() == 1 && timed_edits[0].second.band[3].tap == 3.0f;   // In time keeps TAPs
        const bool in_time = timed != initial && notes && TakeFloat(tempo.data()) != 120.0f && taps_kept;
        const float design_bpm = tempo.size() == 28 ? TakeFloat(tempo.data()) : 0.0f;   // 732's, the factory's
        const Picture said = PictureOf(child, false);
        save("in_time", said);
        const bool said_in_time = paper != CLR_INVALID && ColourAt(said, layout.notice_x, layout.notice_y) == paper;
        let_time_pass(130);
        const bool time_said_gone = ColourAt(PictureOf(child, false), layout.notice_x, layout.notice_y) != paper;
        const bool in_time_undone = ctrl_z() && plugin.State() == initial;

        // Snap to grid on 1/16: line 4's TAP 3 % -> 12.5 % of its loop, the loop onto its note first - one step.
        choose(kSnapItem);
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        const bool snapped = edits.size() == 1 && edits[0].first == 732 && edits[0].second.band[3].tap == 12.5f;
        const Picture snap_said = PictureOf(child, false);
        save("snap", snap_said);
        const bool said_snap = ColourAt(snap_said, layout.notice_x, layout.notice_y) == paper;
        let_time_pass(130);
        const bool snap_undone = ctrl_z() && plugin.State() == initial;

        // A double click on TEMPO: the tempo the preset keeps - for 732 the factory's - not 120; one step of Undo.
        DoubleClickAt(child, layout.tempo_x, layout.tempo_y);
        const auto doubled = TempoIn(plugin.State(), 732);
        const bool kept_tempo = doubled.size() == 28 && design_bpm != 0.0f && TakeFloat(doubled.data()) == design_bpm;
        view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);          // whatever the click may have opened
        const bool tempo_undone = ctrl_z() && plugin.State() == initial;

        // The preset's own menu, the fourth item: "Revert to factory" - the factory's patch, tempo and notes; one step.
        RightClickAt(child, layout.name_x, layout.name_y);
        save("revert_menu", PictureOf(child, false));
        const int row = layout.mode == 0 ? 20 : 24;
        ClickAt(child, std::min(layout.name_x + 40, layout.width - 60), layout.name_y + 3 + 3 * row + row / 2);
        const bool reverted = EditedIn(plugin.State()) == 0;
        const bool revert_undone = ctrl_z() && plugin.State() == initial;

        // Compact: "The factory's value" on line 1's TIME (the head of its group of eight) - the factory's note 1/2, not
        // its milliseconds alone; one step. Then the line on a whole note: 2000 ms at 120 fits the group's 5890 ms, 6000
        // at 40 does not - it plays halved, and TIME's tip says so (a longer tip than the plain one). R-32: with the pedal at the
        // heel TIME shows the note that plays, 1/4 - whole, so the plain tip.
        bool factory_note = true, factory_undone = true, half_tip = true;
        if (layout.mode == 0) {
            RightClickAt(child, CellX(0), CellY(kTimeRow));
            const POINT factory_item = MenuItemOf(CellX(0), CellY(kTimeRow), kControls, kControls + 4);
            save("factory_value_menu", PictureOf(child, false));
            ClickAt(child, factory_item.x, factory_item.y);
            const auto restored = TempoIn(plugin.State(), 732);
            factory_note = restored.size() == 28 && restored[4] == kHalf;
            factory_undone = ctrl_z() && plugin.State() == initial;
            DoubleClickAt(child, CellX(0), CellY(kTimeRow));
            ClickAt(child, NoteX(1), NoteY(1));                        // the whole note
            const auto tip_share = [&](const char* name) {
                SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(CellX(0), CellY(kTimeRow)));
                const Picture plain = PictureOf(child, false);
                Sleep(400);
                let_time_pass(1);
                const Picture tipped = PictureOf(child, false);
                save(name, tipped);
                SendMessageW(child, WM_MOUSELEAVE, 0, 0);
                SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(5, 5));
                return ShareApart(plain, tipped);
            };
            const double fits = tip_share("time_tip_fits");
            TurnWheelAt(child, kTempoX, kWholeY, -80);                 // 120 -> 40
            const double halved = tip_share("time_tip_half");
            const auto pedal_to = [&](double expression) {
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kExpressionParameter, expression);
                let_time_pass(1);
            };
            pedal_to(0.0);
            const double moved = tip_share("time_tip_moved");
            pedal_to(0.5);
            DoubleClickAt(child, CellX(0), CellY(kTimeRow));
            save("notes_half", PictureOf(child, false));
            view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
            half_tip = fits > 0.0 && halved > 1.3 * fits && moved > 0.0 && moved < 1.15 * fits;
            Note("TIME's tip on a whole note: %.4f of the window at 120 BPM, %.4f at 40, %.4f there with the pedal at the heel", fits, halved, moved);
        }

        // The tip over Host sync (it names the right click): it comes after 350 ms of the clock; a picture for the author.
        SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(layout.x, layout.y));
        const Picture hovered = PictureOf(child, false);
        Sleep(400);
        let_time_pass(1);
        const Picture tipped = PictureOf(child, false);
        save("tip", tipped);
        const bool tip = ShareApart(hovered, tipped) > 0.002;
        const bool sync_off = !SyncIn(plugin.State());
        const bool gone = close();
        Report(opens && escapes && eighth && eighth_triplet && sixteenth_triplet && sixteenth && patch_kept && in_time && said_in_time
                   && time_said_gone && in_time_undone && snapped && said_snap && snap_undone && tip && sync_off && gone,
               "G12 %s: a right click on Host sync opens its menu and changes nothing (%d), Escape closes it (%d); Grid 1/8, Triplet, "
               "1/16, Triplet: the step in the view's state - 1/8 %d, 1/8 triplet %d, 1/16 triplet %d, 1/16 with 0.7's bytes alone %d -, "
               "the project's patches untouched (%d); In time: 732's tempo and notes in the project, line 4's TAP still 3 %% (%d), said over the graph (%d) "
               "for a while (%d), one Ctrl+Z gives the project back to the bit (%d); Snap to grid: line 4's TAP 3 %% -> 12.5 %% (%d), "
               "said (%d), one Ctrl+Z (%d); the tip over Host sync (%d); Host sync still off (%d); nothing left (%d)",
               layout.name, opens, escapes, eighth, eighth_triplet, sixteenth_triplet, sixteenth, patch_kept, in_time, said_in_time,
               time_said_gone, in_time_undone, snapped, said_snap, snap_undone, tip, sync_off, gone);
        Report(kept_tempo && tempo_undone && reverted && revert_undone && factory_note && factory_undone && half_tip,
               "G15 %s: a double click on TEMPO gives 732's own tempo %.2f, not 120 (%d), one Ctrl+Z (%d); the preset's menu, "
               "Revert to factory: the factory's patch, tempo and notes (%d), one Ctrl+Z (%d); Compact alone: The factory's value on "
               "TIME gives the factory's note 1/2 (%d), one Ctrl+Z (%d), a whole note at 40 BPM named halved in TIME's tip, moved by the pedal not (%d)",
               layout.name, static_cast<double>(design_bpm), kept_tempo, tempo_undone, reverted, revert_undone, factory_note,
               factory_undone, half_tip);
    }
}


// ---- checks: a preset chosen by MIDI is shown (0.8, M13) ---------------------------------------------------------------------
// CC70 chooses the factory's 45th while the window is open and the host tells the controller nothing: the window shows it at
// its next tick (a host that takes the Patch reported with the block tells the controller as well).
void CheckMidiWindow(Module& module, HostContext& host) {
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Start(48000.0)) {
        Report(false, "M13 the window: the plug-in starts");
        plugin.Free();
        return;
    }
    Steinberg_Vst_IEditController* controller = plugin.controller;
    LoadCompact(controller);
    Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
    Frame frame;
    frame.window = MakeHostWindow(kViewWidth, kViewHeight);
    if (view == nullptr || frame.window == nullptr) {
        Report(false, "M13 the window: a view");
        if (view != nullptr) view->lpVtbl->release(view);
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
        return;
    }
    view->lpVtbl->setFrame(view, frame.AsFrame());
    view->lpVtbl->attached(view, frame.window, "HWND");
    HWND child = GetWindow(frame.window, GW_CHILD);
    Pump(100);
    const std::string before = ShownName(child);
    float silence[64] = {}, left[64], right[64];
    Changes changes;
    changes.Add(kFactoryByCc, 44.0 / 127.0);
    plugin.Play(silence, silence, left, right, 64, &changes);
    SendMessageW(child, WM_TIMER, 1, 0);
    Pump(50);
    const std::string after = ShownName(child);
    const double patch = controller->lpVtbl->getParamNormalized(controller, kPatchParameter);
    // M11: a program change in bank 0 to program 20 - the list's 21 - is shown the same way.
    const int program_place = PlaceShownAt(21);
    Changes program;
    program.Add(kBankByCc0, 0.0);
    program.Add(kProgramParameter, 20.0 / static_cast<double>(kPrograms - 1));
    plugin.Play(silence, silence, left, right, 64, &program);
    SendMessageW(child, WM_TIMER, 1, 0);
    Pump(50);
    const std::string after_program = ShownName(child);
    const double program_patch = controller->lpVtbl->getParamNormalized(controller, kPatchParameter);
    view->lpVtbl->removed(view);
    view->lpVtbl->setFrame(view, nullptr);
    view->lpVtbl->release(view);
    DestroyWindow(frame.window);
    plugin.Stop();
    plugin.Free();
    Report(after == LabelOf(44) && before != after && patch == NormalizedOf(44),
           "M13 the window open, CC70 for the factory's 45th, the host telling the controller nothing: the window shows \"%s\" (was \"%s\"), "
           "Patch on the controller %d", after.c_str(), before.c_str(), patch == NormalizedOf(44));
    Report(after_program == LabelOf(program_place) && program_patch == NormalizedOf(program_place),
           "M11 the window open, program 20 in bank 0, the host telling the controller nothing: the window shows \"%s\", Patch on "
           "the controller %d", after_program.c_str(), program_patch == NormalizedOf(program_place));
}

// ---- checks: notes and numbers from a value's menu (0.8, UI-02, the author's decision 22.12.2026) --------------------------
// TIME, TAP and SPEED can be a note or a number in every layout, and the right click on the value says so: its menu ends
// with "Notes..." - the notes' list, in Modern and Vintage too - and "Milliseconds" (for TAP "Percent", for SPEED "Free
// speed"), which lets go of the note and keeps the value as it sounds. On 732, line 1's TIME (the loop of its group of
// eight, 1/2 at the factory's 104.35): Milliseconds gives 1150 ms, Notes... and 1/4 gives the quarter; one step of Undo each.

struct ValueMenuLayout {
    unsigned mode;                                  // as the view's state has it
    const char* name;
    int width, height;                              // the window at a scale of 1
    int x, y;                                       // line 1's TIME
};

constexpr ValueMenuLayout kValueMenuLayouts[] = {
    {0, "compact", 628, 608, 121, 305},
    {1, "wide", 1120, 700, 200, 326},
    {2, "matrix", 1120, 700, 249, 125},
    {3, "modern", 1120, 700, 836, 199},
    {4, "vintage", 1120, 700, 115, 405},
};

/// A point inside item `item` of a value's menu of `count` items opened by a right click at (x, y).
POINT ValueMenuPoint(const ValueMenuLayout& layout, int item, int count) {
    const int row = layout.mode == 0 ? 20 : 24;
    const int height = count * row + 6;
    const int top = layout.y + height > layout.height ? layout.height - height : layout.y;
    return POINT{std::min(layout.x + 40, layout.width - 60), top + 3 + item * row + row / 2};
}

/// The middle of entry `index` of the notes' list: 0 "a number", then the notes, a column after another.
POINT NoteEntryPoint(const ValueMenuLayout& layout, int index) {
    if (layout.mode == 0) {
        return POINT{NoteX(index), NoteY(index)};
    }
    return POINT{16 + 4 + (index / 10) * 135 + 60, 62 + 24 + (index % 10) * 18 + 9};
}

void CheckValueNotes(Module& module, HostContext& host, const Paths& paths) {
    const int rhythm = PlaceOfName("732");
    const ud::Patch factory = ud::kPedalPatches.patch[rhythm];
    constexpr int kTimeMenuItems = kControls + 4;   // Control 1-8, the factory's value, Enter value, Notes..., Milliseconds
    constexpr int kNotesItem = kControls + 2, kNumberItem = kControls + 3;
    for (const ValueMenuLayout& layout : kValueMenuLayouts) {
        Handler handler;
        Instance plugin;
        Stream view_state;
        view_state.bytes = ViewStateBytes(layout.mode);
        if (!plugin.Make(module, host, &handler) || !plugin.Start(48000.0)
            || plugin.controller->lpVtbl->setState(plugin.controller, view_state.AsStream()) != Steinberg_kResultOk
            || !plugin.Recall(rhythm)) {
            Report(false, "UI-02 %s: the plug-in starts with 732", layout.name);
            plugin.Free();
            continue;
        }
        auto* controller = plugin.controller;
        auto* view = controller->lpVtbl->createView(controller, "editor");
        Frame frame;
        frame.window = MakeHostWindow(layout.width, layout.height);
        const auto close = [&]() {
            if (view) {
                view->lpVtbl->removed(view);
                view->lpVtbl->setFrame(view, nullptr);
                view->lpVtbl->release(view);
            }
            DestroyWindow(frame.window);
            plugin.Stop();
            return plugin.Free() == 0;
        };
        if (!view || !frame.window) {
            Report(false, "UI-02 %s: a window", layout.name);
            close();
            continue;
        }
        void* scale_face = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->attached(view, frame.window, "HWND");
        HWND child = GetWindow(frame.window, GW_CHILD);
        RECT client = {};
        if (!child || !GetClientRect(child, &client) || client.right != layout.width || client.bottom != layout.height) {
            Note("the screen is not at a scale of 1: the value's menu is not checked here");
            close();
            continue;
        }
        const std::string prefix = paths.folder + "\\value_";
        const auto save = [&](const char* what, const Picture& picture) {
            png::WriteRgb(prefix + what + "_" + layout.name + ".png", picture.rgb.data(), picture.width, picture.height);
        };
        const auto ctrl_z = [&]() { return view->lpVtbl->onKeyDown(view, u'z', 0, 4) == Steinberg_kResultTrue; };
        const auto time_note = [&]() {
            const auto tempo = TempoIn(plugin.State(), 732);
            return tempo.size() == 28 ? static_cast<int>(tempo[4]) : -1;
        };
        Pump(100);
        const auto initial = plugin.State();
        const Picture closed = PictureOf(child, false);

        // Milliseconds: the note let go of, the loop as it sounds - 1150 ms -, the preset edited; one Ctrl+Z.
        RightClickAt(child, layout.x, layout.y);
        save("menu", PictureOf(child, false));
        const POINT number_item = ValueMenuPoint(layout, kNumberItem, kTimeMenuItems);
        ClickAt(child, number_item.x, number_item.y);
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        const bool to_number = time_note() == 0 && edits.size() == 1 && edits[0].first == 732
            && edits[0].second.band[0].time_ms == factory.band[0].time_ms;
        const bool number_undone = ctrl_z() && plugin.State() == initial;

        // Notes...: the notes' list over the window, in every layout; 1/4 from it; one Ctrl+Z.
        RightClickAt(child, layout.x, layout.y);
        const POINT notes_item = ValueMenuPoint(layout, kNotesItem, kTimeMenuItems);
        ClickAt(child, notes_item.x, notes_item.y);
        const Picture listed = PictureOf(child, false);
        save("notes", listed);
        const double list_share = ShareApart(closed, listed);
        const POINT quarter = NoteEntryPoint(layout, kQuarter);
        ClickAt(child, quarter.x, quarter.y);
        const bool to_quarter = time_note() == kQuarter;
        const bool quarter_undone = ctrl_z() && plugin.State() == initial;

        // For the author: does a double click on TIME open the notes' list in this layout?
        view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
        DoubleClickAt(child, layout.x, layout.y);
        const double doubled_share = ShareApart(closed, PictureOf(child, false));
        view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
        view->lpVtbl->onKeyDown(view, 0, kKeyEscape, 0);
        Note("UI-02 %s: a double click on TIME changes %.3f of the window (the notes' list: %.3f)", layout.name, doubled_share, list_share);
        const bool unchanged = plugin.State() == initial;
        const bool gone = close();
        Report(to_number && number_undone && list_share > 0.05 && to_quarter && quarter_undone && unchanged && gone,
               "UI-02 %s: right click on line 1's TIME of 732 - Milliseconds lets go of the note 1/2 and keeps 1150 ms (%d), one Ctrl+Z (%d); "
               "Notes... opens the notes' list (%.3f of the window), 1/4 from it (%d), one Ctrl+Z (%d); nothing left (%d)",
               layout.name, to_number, number_undone, list_share, to_quarter, quarter_undone, unchanged && gone);
    }
}

// ---- checks: TEMPO is the preset's or the host's, never the pedal's (0.8, the author's decision 24 of 23.12.2026) ------------
// The author, live: with Host sync and Expression off its middle TEMPO said 104, not the host's 90 (22.12.2026); and a pedal
// that moves the tempo is nothing one expects. Modern, 732 and 511, the host at 90, Expression 0.5 and 0.8: TEMPO the same
// picture at both, with Host sync and without; Expression's strip says "80%" in both presets - one model for all.

void CheckTempoShown(Module& module, HostContext& host, const Paths& paths) {
    constexpr int kWidth = 1120, kHeight = 700;
    const RECT tempo_cell = {584, 596, 706, 684};
    const RECT strip_value = {374, 708, 416, 733};
    const auto crop = [](const Picture& picture, const RECT& box) {
        Picture part;
        part.width = box.right - box.left;
        part.height = box.bottom - box.top;
        if (picture.rgb.empty() || box.right > picture.width || box.bottom > picture.height) {
            return part;
        }
        part.rgb.resize(static_cast<std::size_t>(part.width) * part.height * 3);
        for (int y = 0; y < part.height; ++y) {
            std::memcpy(part.rgb.data() + static_cast<std::size_t>(y) * part.width * 3,
                        picture.rgb.data() + (static_cast<std::size_t>(box.top + y) * picture.width + box.left) * 3,
                        static_cast<std::size_t>(part.width) * 3);
        }
        return part;
    };
    struct Seen {
        Picture tempo, strip;
        bool ok = false;
    };
    const auto look = [&](int number, bool sync, double expression, const char* name) {
        Seen seen;
        Handler handler;
        Instance plugin;
        Stream view_state;
        view_state.bytes = ViewStateBytes(3);
        if (!plugin.Make(module, host, &handler) || !plugin.Start(48000.0)
            || plugin.controller->lpVtbl->setState(plugin.controller, view_state.AsStream()) != Steinberg_kResultOk
            || !plugin.RecallState(StateBytes(number, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, sync))) {
            plugin.Free();
            return seen;
        }
        auto* controller = plugin.controller;
        auto* view = controller->lpVtbl->createView(controller, "editor");
        Frame frame;
        frame.window = MakeHostWindow(kWidth, kHeight);
        if (view != nullptr && frame.window != nullptr) {
            void* scale_face = nullptr;
            if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
                auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
                dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
                dpi->lpVtbl->release(dpi);
            }
            view->lpVtbl->setFrame(view, frame.AsFrame());
            view->lpVtbl->attached(view, frame.window, "HWND");
            HWND child = GetWindow(frame.window, GW_CHILD);
            RECT client = {};
            if (child != nullptr && GetClientRect(child, &client) && client.right == kWidth && client.bottom == kHeight) {
                Steinberg_Vst_ProcessContext context = {};
                context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
                context.sampleRate = 48000.0;
                context.tempo = 90.0;
                float silence[512] = {}, left[512], right[512];
                for (int block = 0; block < 8; ++block) {
                    Changes changes;
                    if (block == 0) changes.Add(kExpressionParameter, expression);
                    plugin.Play(silence, silence, left, right, 512, &changes, nullptr, &context);
                }
                controller->lpVtbl->setParamNormalized(controller, kExpressionParameter, expression);
                ClickAt(child, 938, 31);            // Macros: the panel with Expression's strip
                for (int tick = 0; tick < 3; ++tick) {
                    SendMessageW(child, WM_TIMER, 1, 0);
                }
                Pump(50);
                const Picture picture = PictureOf(child, false);
                png::WriteRgb(paths.folder + "\\tempo_shown_" + name + ".png", picture.rgb.data(), picture.width, picture.height);
                seen.tempo = crop(picture, tempo_cell);
                seen.strip = crop(picture, strip_value);
                seen.ok = !seen.tempo.rgb.empty() && !seen.strip.rgb.empty();
            } else {
                Note("the screen is not at a scale of 1: TEMPO is not checked here");
            }
        }
        if (view) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
        }
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
        return seen;
    };
    const Seen middle = look(732, true, 0.5, "732_sync_middle"), toe = look(732, true, 0.8, "732_sync_toe");
    const Seen free_middle = look(732, false, 0.5, "732_free_middle"), free_toe = look(732, false, 0.8, "732_free_toe");
    const Seen tape = look(511, true, 0.8, "511_sync_toe");
    const bool ok = middle.ok && toe.ok && free_middle.ok && free_toe.ok && tape.ok;
    const double tempo_synced = ShareApart(middle.tempo, toe.tempo), tempo_free = ShareApart(free_middle.tempo, free_toe.tempo);
    const double strip_apart = ShareApart(toe.strip, tape.strip);
    Report(ok && tempo_synced == 0.0 && tempo_free == 0.0 && strip_apart == 0.0,
           "EX-03 Modern, 732, the host at 90: TEMPO the same with Expression at 0.5 and 0.8 - with Host sync (%.3f apart), without "
           "(%.3f apart) -, and Expression's strip says the same in 732 and 511 (%.3f apart)",
           tempo_synced, tempo_free, strip_apart);
}

// ---- checks: Delay Time and Expression go from note to note (0.8, the author's decision 24 of 23.12.2026) ----------------------
// Expression moves the macros marked EXP - in 25 factory presets one is marked from the start -, never the tempo. Delay Time
// on a loop that is a note goes in five equal parts of the way: half as long, dotted of the half, as it is, dotted, twice as
// long. 732 from a project, one line alone (band 5, its TIME 1/8 at the patch's 130), a click: with Host sync and the host at
// 120 it comes back 125, 187.5, 250, 375 and 500 ms later; without, at the preset's 130, 115.38 to 461.54. The host's text of
// Expression says "Delay Time". And every factory preset with a mark sounds apart at the heel and the toe, the others the same.
void CheckExpressionNotes(Module& module, HostContext& host) {
    const double rate = 48000.0;
    ud::Patch alone = ud::kPedalPatches.patch[PlaceOfName("011")];
    for (int band = 0; band < ud::kBands; ++band) {
        alone.band[band].on = band == 4;
    }
    alone.band[4].depth = 0.0f;
    alone.band[4].feedback = 0.0f;
    alone.band[4].pan = 0.0f;
    alone.band[4].time_ms = 250.0f;
    alone.direct_level = 0.0f;
    const auto echo_after = [&](bool sync, double expression, std::string* expression_text) {
        Instance plugin;
        double delay = -1.0;
        if (plugin.Make(module, host, nullptr)
            && plugin.RecallState(StateBytes(732, false, 0, std::vector<ControlBytes>(8), {{732, alone}}, 6, 404, {}, sync,
                                             {TempoBytes(130.0f, 4, kEighth)}))
            && plugin.Start(rate)) {
            const std::size_t frames = static_cast<std::size_t>(1.5 * rate);
            Stereo click, out;
            click.Resize(frames);
            out.Resize(frames);
            click.left[24000] = click.right[24000] = 0.5f;
            Steinberg_Vst_ProcessContext context = {};
            context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
            context.sampleRate = rate;
            context.tempo = 120.0;
            for (std::size_t at = 0; at < frames; at += 512) {
                const int count = static_cast<int>(std::min<std::size_t>(512, frames - at));
                Changes changes;
                if (at == 0) changes.Add(kExpressionParameter, expression);
                plugin.Play(click.left.data() + at, click.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes,
                            nullptr, &context);
            }
            std::size_t loudest = 24001;
            for (std::size_t n = 24001; n < frames; ++n) {
                loudest = std::fabs(out.left[n]) > std::fabs(out.left[loudest]) ? n : loudest;
            }
            delay = (static_cast<double>(loudest) - 24000.0) / 48.0;
            if (expression_text != nullptr) {
                Steinberg_Vst_String128 text = {};
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kExpressionParameter, expression);
                plugin.controller->lpVtbl->getParamStringByValue(plugin.controller, kExpressionParameter, expression, text);
                *expression_text = Narrow(text);
            }
            plugin.Stop();
        }
        plugin.Free();
        return delay;
    };
    // An eighth at `bpm` at each of the five steps, and on both sides of a step's edge; to within a sample either way.
    struct Stop {
        double expression, factor;
    };
    constexpr Stop kStops[] = {{0.0, 0.5}, {0.19, 0.5}, {0.2, 0.75}, {0.21, 0.75}, {0.3, 0.75}, {0.4, 1.0}, {0.41, 1.0}, {0.5, 1.0}, {0.59, 1.0}, {0.6, 1.5},
                                {0.7, 1.5}, {0.79, 1.5}, {0.8, 2.0}, {0.81, 2.0}, {1.0, 2.0}};       // a step begins at its left edge (R-36)
    std::string toe_text, unsynced_text;
    for (const bool sync : {true, false}) {
        int right = 0, stops = 0;
        std::string heard;
        for (const Stop& stop : kStops) {
            std::string* const text = stop.expression == 1.0 ? (sync ? &toe_text : &unsynced_text) : nullptr;
            const double expected = 30000.0 / (sync ? 120.0 : 130.0) * stop.factor;
            const double measured = echo_after(sync, stop.expression, text);
            ++stops;
            right += std::fabs(measured - expected) <= 1.0 / 48.0 + 1e-9 ? 1 : 0;
            char line[48];
            std::snprintf(line, sizeof(line), " %.2f:%.2f", stop.expression, measured);
            heard += line;
        }
        const std::string& text = sync ? toe_text : unsynced_text;
        Report(right == stops && text == "Delay Time 100%",
               "EX-03 732's Expression %s: band 5's 1/8 goes from note to note - x0.5, 0.75, 1, 1.5, 2 in five equal parts of the way - "
               "%d/%d (ms after a click:%s); the host reads \"%s\"",
               sync ? "with Host sync, the host at 120" : "without Host sync, the preset at 130", right, stops, heard.c_str(), text.c_str());
    }

    // SY-01 (decision 24, as the author settled it on 23.12.2026): a new instance plays the preset's own tempo - Host sync is
    // off until it is switched on, the click that puts a preset in time; a project keeps its own. 712, the host at 90: the new
    // instance plays the bits of the project without Host sync, not of the one with it.
    {
        const Stereo music = TestSound(rate, 2.0);
        const auto play = [&](const std::vector<unsigned char>* state, double host_bpm, bool* saved_sync) {
            Instance plugin;
            Stereo out;
            bool ready = plugin.Make(module, host, nullptr);
            if (ready && state != nullptr) ready = plugin.RecallState(*state);
            if (ready && plugin.Start(rate)) {      // 712 chosen by the host with the first block, in all three alike
                out.Resize(music.size());
                Steinberg_Vst_ProcessContext context = {};
                context.state = host_bpm > 0.0 ? Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid : 0;
                context.sampleRate = rate;
                context.tempo = host_bpm;
                for (std::size_t at = 0; at < music.size(); at += 512) {
                    const int count = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                    Changes changes;
                    if (at == 0) changes.Add(kPatchParameter, NormalizedOf(PlaceOfName("712")));
                    plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes,
                                nullptr, &context);
                }
                if (saved_sync != nullptr) {        // the settings are the last eight bytes: their length 4, Host sync
                    const auto saved = plugin.State();
                    *saved_sync = saved.size() > 8 && TakeNumber(saved.data() + saved.size() - 8) == 4
                        && TakeNumber(saved.data() + saved.size() - 4) == 1;
                }
                plugin.Stop();
            }
            plugin.Free();
            return out;
        };
        const auto on = StateBytes(11, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, true);
        const auto off = StateBytes(11, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, false);
        bool new_saves = true, on_saves = false, off_saves = true;
        const Stereo fresh = play(nullptr, 90.0, &new_saves), synced = play(&on, 90.0, &on_saves), own = play(&off, 90.0, &off_saves);
        const bool its_own = fresh.size() > 0 && Compare(fresh, own).samples == 0 && Compare(fresh, synced).samples > 0;
        Report(its_own && !new_saves && on_saves && !off_saves,
               "SY-01 a new instance has Host sync off: 712 at the host's 90 plays the bits of a project without it, not of one with it "
               "(%d), and saves it off (%d); a project keeps its own, on (%d) or off (%d)",
               its_own, !new_saves, on_saves, !off_saves);
    }

    // Every factory preset as the factory has it, without Host sync: the pedal at the heel and at the toe.
    const Stereo music = TestSound(rate, 1.5);
    int marked = 0, moving_marked = 0, still_others = 0;
    std::string not_moving, moving_without;
    for (int place = 0; place < kFactoryPlaces; ++place) {
        const auto sweep = [&](double expression, bool* has_mark) {
            Instance plugin;
            Stereo out;
            if (plugin.Make(module, host, nullptr) && plugin.Recall(place) && plugin.Start(rate)) {
                out.Resize(music.size());
                for (std::size_t at = 0; at < music.size(); at += 512) {
                    const int count = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                    Changes changes;
                    if (at == 0) changes.Add(kExpressionParameter, expression);
                    plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count,
                                &changes);
                }
                if (has_mark != nullptr) {
                    Steinberg_Vst_String128 text = {};
                    plugin.controller->lpVtbl->getParamStringByValue(plugin.controller, kExpressionParameter, 0.5, text);
                    const std::string said = Narrow(text);
                    *has_mark = !said.empty() && (said[0] < '0' || said[0] > '9');
                }
                plugin.Stop();
            }
            plugin.Free();
            return out;
        };
        bool has_mark = false;
        const Stereo at_heel = sweep(0.0, &has_mark), at_toe = sweep(1.0, nullptr);
        const bool moved = Compare(at_heel, at_toe).samples > 0;
        marked += has_mark ? 1 : 0;
        moving_marked += has_mark && moved ? 1 : 0;
        still_others += !has_mark && !moved ? 1 : 0;
        if (has_mark && !moved) not_moving += " " + LabelOf(place);
        if (!has_mark && moved) moving_without += " " + LabelOf(place);
    }
    Report(marked == 25 && moving_marked == 25 && still_others == kFactoryPlaces - 25,
           "EX-03 the factory's presets without Host sync, Expression at the heel and the toe: %d with a mark EXP from the start, %d of "
           "them sound apart (not:%s); %d without, %d of them the same (apart:%s)",
           marked, moving_marked, not_moving.empty() ? " none" : not_moving.c_str(), kFactoryPlaces - marked, still_others,
           moving_without.empty() ? " none" : moving_without.c_str());

    // The same tempo, from the host or the preset's own, plays the same at the heel. And a step longer than the memory is not
    // taken: 66 Rhythm Delay 3 (713), its loop of 1 Dot at 98.09 BPM 3670 ms of the group's 4412, has none longer - the toe
    // plays the middle, in time, rather than a loop cut at the end of the memory.
    const auto heel_713 = [&](bool sync, double expression = 0.0) {
        Instance plugin;
        Stereo out;
        const int place = PlaceOfName("713");
        const float own = static_cast<float>(factory_tempo::RecordOf(713)->bpm);
        if (plugin.Make(module, host, nullptr) && plugin.RecallState(StateBytes(713, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, sync))
            && plugin.Start(rate)) {
            const Stereo long_in = TestSound(rate, 4.0);
            out.Resize(long_in.size());
            Steinberg_Vst_ProcessContext context = {};
            context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
            context.sampleRate = rate;
            context.tempo = static_cast<double>(own);
            for (std::size_t from = 0; from < long_in.size(); from += 512) {
                const int count = static_cast<int>(std::min<std::size_t>(512, long_in.size() - from));
                Changes changes;
                if (from == 0) changes.Add(kExpressionParameter, expression);
                plugin.Play(long_in.left.data() + from, long_in.right.data() + from, out.left.data() + from, out.right.data() + from, count,
                            &changes, nullptr, &context);
            }
            plugin.Stop();
        }
        plugin.Free();
        (void)place;
        return out;
    };
    const Stereo heel_synced = heel_713(true), heel_free = heel_713(false), middle_free = heel_713(false, 0.5), toe_free = heel_713(false, 1.0);
    const auto heel_apart = Compare(heel_synced, heel_free);
    const auto heel_moves = Compare(heel_free, middle_free);
    const auto toe_stays = Compare(toe_free, middle_free);
    Report(!heel_synced.left.empty() && heel_apart.samples == 0 && heel_moves.samples > 0 && toe_stays.samples == 0,
           "EX-03 66 Rhythm Delay 3 at the heel: from the host's 98.09 and from its own the same (%zu samples apart), apart from the "
           "middle (%zu samples); at the toe, twice its 1 Dot too long for the memory, the middle's bits (%zu apart)",
           heel_apart.samples, heel_moves.samples, toe_stays.samples);

    // The macro C2, Delay Time, goes by the same steps: at 0.7 on the line alone above, its 1/8 at the patch's 130 without Host
    // sync, the dotted 1/8, 346.15 ms. And the 16 rhythmic factory presets on their notes: C2 at 0 and at 1 sound apart.
    const auto c2_at = [](float position) {
        std::vector<ControlBytes> controls(8);
        controls[1].position = position;
        controls[1].target = static_cast<ud::ControlTarget>(32 + 1);
        controls[1].band = 1;
        return controls;
    };
    double c2_note = -1.0;
    {
        Instance plugin;
        if (plugin.Make(module, host, nullptr)
            && plugin.RecallState(StateBytes(732, false, 0, c2_at(0.7f), {{732, alone}}, 6, 404, {}, false, {TempoBytes(130.0f, 4, kEighth)}))
            && plugin.Start(rate)) {
            const std::size_t frames = static_cast<std::size_t>(1.5 * rate);
            Stereo click, out;
            click.Resize(frames);
            out.Resize(frames);
            click.left[24000] = click.right[24000] = 0.5f;
            for (std::size_t at = 0; at < frames; at += 512) {
                const int count = static_cast<int>(std::min<std::size_t>(512, frames - at));
                plugin.Play(click.left.data() + at, click.right.data() + at, out.left.data() + at, out.right.data() + at, count);
            }
            std::size_t loudest = 24001;
            for (std::size_t n = 24001; n < frames; ++n) {
                loudest = std::fabs(out.left[n]) > std::fabs(out.left[loudest]) ? n : loudest;
            }
            c2_note = (static_cast<double>(loudest) - 24000.0) / 48.0;
            plugin.Stop();
        }
        plugin.Free();
    }
    const double c2_expected = 30000.0 / 130.0 * 1.5;
    int rhythmic = 0, moved_by_c2 = 0;
    std::string c2_still;
    const Stereo long_music = TestSound(rate, 4.0);  // 62 Long Stereo Delay: its first TAP 2.9 s in at the heel
    for (int place = 0; place < kFactoryPlaces; ++place) {
        if (factory_tempo::RecordOf(NumberOf(place)) == nullptr) {
            continue;
        }
        ++rhythmic;
        const auto at = [&](float position) {
            Instance plugin;
            Stereo out;
            if (plugin.Make(module, host, nullptr) && plugin.RecallState(StateBytes(NumberOf(place), false, 0, c2_at(position)))
                && plugin.Start(rate)) {
                out.Resize(long_music.size());
                for (std::size_t from = 0; from < long_music.size(); from += 512) {
                    const int count = static_cast<int>(std::min<std::size_t>(512, long_music.size() - from));
                    plugin.Play(long_music.left.data() + from, long_music.right.data() + from, out.left.data() + from,
                                out.right.data() + from, count);
                }
                plugin.Stop();
            }
            plugin.Free();
            return out;
        };
        const bool moved = Compare(at(0.0f), at(1.0f)).samples > 0;
        moved_by_c2 += moved ? 1 : 0;
        if (!moved) c2_still += " " + LabelOf(place);
    }
    Report(std::fabs(c2_note - c2_expected) <= 1.0 / 48.0 + 1e-9 && rhythmic == 16 && moved_by_c2 == 16,
           "EX-03 Delay Time on notes: C2 at 0.7 on a line on 1/8 at 130 - the echo %.2f ms after the click (%.2f: 1/8 dotted); "
           "the %d rhythmic factory presets, C2 at 0 and 1: %d sound apart (not:%s)",
           c2_note, c2_expected, rhythmic, moved_by_c2, c2_still.empty() ? " none" : c2_still.c_str());
}

// ---- checks: the patch's LEVEL ---------------------------------------------------------------------------------------------
// The pedal's LEVEL, -20 .. +6 dB, kept with the patch (0.6.1): to even out the patches' loudness. In the window the cell
// in the row under the grid; the wheel moves it 0.5 dB a notch.

void CheckPatchLevel(Module& module, HostContext& host, const Paths& paths) {
    const int place = PlaceOfName("011");
    std::vector<ud::Patch> table(ud::kPedalPatches.patch, ud::kPedalPatches.patch + kFactoryPlaces);
    Stereo in = TestSound(48000.0, 2.0);
    in.Resize(3 * 48000);

    // The window: 12 notches down over LEVEL - the patch's LEVEL at -6 dB, the patch edited, kept in the project. The
    // sound meanwhile: the window's edit reaches the processor with the next block - the bits of the pedal asked for
    // LEVEL -6 dB at that sample (SetLevel), as the firmware's menu would ask.
    bool window_ok = false, live_ok = false, skipped = false;
    Difference live = {}, unmoved = {};
    {
        Handler handler;
        Instance plugin;
        if (!plugin.Make(module, host, &handler) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
            Report(false, "the patch's LEVEL: the plug-in starts");
            return;
        }
        Steinberg_Vst_IEditController* controller = plugin.controller;
        LoadCompact(controller);
        Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
        Steinberg_ViewRect size = {};
        if (view == nullptr || view->lpVtbl->getSize(view, &size) != Steinberg_kResultOk) {
            Report(false, "the patch's LEVEL: a view");
            plugin.Stop();
            plugin.Free();
            return;
        }
        Frame frame;
        frame.window = MakeHostWindow(size.right, size.bottom);
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->attached(view, frame.window, "HWND");
        HWND child = GetWindow(frame.window, GW_CHILD);
        if (child != nullptr && size.right == kViewWidth) {
            Pump(200);
            const std::size_t split = 48000;
            Stereo first, second;
            first.Resize(split);
            second.Resize(in.size() - split);
            for (std::size_t n = 0; n < in.size(); ++n) {
                (n < split ? first.left[n] : second.left[n - split]) = in.left[n];
                (n < split ? first.right[n] : second.right[n - split]) = in.right[n];
            }
            const Stereo before = Through(plugin, first, {512}, {});
            TurnWheelAt(child, kPatchLevelX, kWholeY, -12);
            Pump(50);
            const Stereo after = Through(plugin, second, {512}, {});
            std::vector<std::pair<int, ud::Patch>> edited;
            EditedIn(plugin.State(), &edited);
            window_ok = edited.size() == 1 && edited[0].first == 11 && edited[0].second.level_db == -6.0f;
            Pump(100);
            const Picture shown = PictureOf(frame.window, true);
            png::WriteRgb(paths.folder + "\\window_patch_level.png", shown.rgb.data(), shown.width, shown.height);
            Stereo out;
            out.Resize(in.size());
            for (std::size_t n = 0; n < in.size(); ++n) {
                out.left[n] = n < split ? before.left[n] : after.left[n - split];
                out.right[n] = n < split ? before.right[n] : after.right[n - split];
            }
            ud::Request level;
            level.kind = ud::Request::Kind::SetLevel;
            level.value = -6.0f;
            Event at_split{split, -1};
            at_split.asks = {level};
            live = Compare(out, Reference(48000.0, place, in, {at_split}, true, true, kLevelZeroStep, table.data()));
            unmoved = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, table.data()));
            live_ok = AllNumbers(out);
        } else {
            Note("the screen is not at a scale of 1: the patch's LEVEL in the window is not checked here");
            window_ok = live_ok = skipped = true;
        }
        view->lpVtbl->removed(view);
        view->lpVtbl->setFrame(view, nullptr);
        view->lpVtbl->release(view);
        DestroyWindow(frame.window);
        plugin.Stop();
        plugin.Free();
    }
    Report(window_ok && live_ok && live.samples == 0 && (skipped || unmoved.samples > 0),
           "the patch's LEVEL in the window: 12 notches of the wheel down - 011 at -6 dB, edited, kept in the project; heard from the next block on: the bits of the pedal asked for LEVEL -6 dB there (%zu samples differ), not of one left at 0 dB (%zu differ)",
           live.samples, unmoved.samples);

    // From a project: 011 with its LEVEL at +3.5 dB - the bits of the pedal given that patch, not the factory's 0 dB; the
    // state comes back the same; the bypass still lets the input through to the bit.
    ud::Patch louder = table[place];
    louder.level_db = 3.5f;
    std::vector<ud::Patch> expected = table;
    expected[place] = louder;
    const std::vector<unsigned char> state = StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, louder}}, 6, 404, {}, false,
                                                        {TempoBytes(120.0f)});
    Instance kept;
    bool kept_ok = false, state_same = false;
    Difference to_patch = {}, to_factory = {};
    if (kept.Make(module, host, nullptr) && kept.RecallState(state) && kept.Start(48000.0)) {
        const Stereo out = Through(kept, in, {512}, {});
        state_same = kept.State() == state;
        kept.Stop();
        to_patch = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, expected.data()));
        to_factory = Compare(out, Reference(48000.0, place, in, {}, true, true, kLevelZeroStep, table.data()));
        kept_ok = AllNumbers(out);
    }
    kept.Free();
    Report(kept_ok && state_same && to_patch.samples == 0 && to_factory.samples > 0,
           "011 from a project with its LEVEL at +3.5 dB: the bits of the pedal given that patch (%zu samples differ), not the factory's at 0 dB (%zu differ); the state comes back the same",
           to_patch.samples, to_factory.samples);
}
#endif  // _WIN32: the checks that drive a Win32 window

// ---- checks: the time it takes ---------------------------------------------------------------------------------------------

void CheckSpeed(Module& module, HostContext& host) {
    // A burst of sound and then silence for a minute: the delays die away to numbers ever smaller.
    const int place = PlaceOfName("611");
    Stereo in = TestSound(48000.0, 4.0);
    in.Resize(64 * 48000);
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
        Report(false, "the time it takes: the plug-in starts");
        return;
    }
    Stereo out;
    out.Resize(in.size());
    const int block = 512;
    double first_seconds = 0.0, last_seconds = 0.0, slowest_block = 0.0;
    const std::size_t part = 4 * 48000;
    for (std::size_t at = 0; at + block <= in.size(); at += block) {
        const auto started = std::chrono::steady_clock::now();
        plugin.Play(in.left.data() + at, in.right.data() + at, out.left.data() + at, out.right.data() + at, block);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        first_seconds += at < part ? took : 0.0;
        last_seconds += at >= in.size() - part ? took : 0.0;
        slowest_block = took > slowest_block ? took : slowest_block;
    }
    plugin.Stop();
    plugin.Free();
    const double real_time = 4.0;
    const double block_time = block / 48000.0;
    Report(first_seconds < 0.25 * real_time && last_seconds < 0.25 * real_time && AllNumbers(out),
           "patch 611 at 48 kHz takes %.2f %% of one processor core while the sound plays and %.2f %% after a minute of silence; the slowest block of 512: %.0f %% of its time",
           100.0 * first_seconds / real_time, 100.0 * last_seconds / real_time, 100.0 * slowest_block / block_time);
}

// ---- another program, unseen -------------------------------------------------------------------------------------------

#if defined(_WIN32)
/// Windows can have more desktops than the one on the screen. A program started on another one makes its windows
/// there: they are created, sized and sent their messages like any, and no one sees them. `minutes`: after that
/// long the program is stopped. Returns its exit code; -1 when it could not be started, -2 when it was stopped.
int RunUnseen(const std::string& command_line, const std::string& output_path, int minutes) {
    char desktop_name[] = "MultiTapCheck";
    HDESK desktop = CreateDesktopA(desktop_name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (desktop == nullptr) {
        return -1;
    }
    SECURITY_ATTRIBUTES inherit = {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE output = CreateFileA(output_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOA start = {};
    start.cb = sizeof(start);
    start.lpDesktop = desktop_name;
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdOutput = output;
    start.hStdError = output;
    PROCESS_INFORMATION process = {};
    std::vector<char> line(command_line.begin(), command_line.end());
    line.push_back('\0');
    int code = -1;
    if (CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &process)) {
        if (WaitForSingleObject(process.hProcess, static_cast<DWORD>(minutes) * 60000u) == WAIT_OBJECT_0) {
            DWORD exit_code = 0;
            GetExitCodeProcess(process.hProcess, &exit_code);
            code = static_cast<int>(exit_code);
        } else {
            TerminateProcess(process.hProcess, 2);
            WaitForSingleObject(process.hProcess, 5000);
            code = -2;
        }
        CloseHandle(process.hProcess);
        CloseHandle(process.hThread);
    }
    if (output != INVALID_HANDLE_VALUE) {
        CloseHandle(output);
    }
    CloseDesktop(desktop);
    return code;
}
#endif  // _WIN32: the checks that drive a Win32 window

/// A compare record (AB01): `patch` as the other sound of `other`'s place, or none (patch nullptr) - as PutCompare
/// writes it. Also a Morph end (MR01 is followed by two of them).
void PushCompareRecord(std::vector<unsigned char>& to, int other, const ud::Patch* patch) {
    to.insert(to.end(), {'A', 'B', '0', '1'});
    PushNumber(to, 0);                          // side B
    PushNumber(to, 0);                          // Mix Lock: nothing held ...
    for (const float value : {0.0f, 0.0f, 0.0f, 0.0f, 120.0f}) PushFloat(to, value);
    PushNumber(to, 0);                          // ... and its sync
    const std::size_t sound = to.size();
    PushNumber(to, static_cast<std::uint32_t>(patch != nullptr ? other : 0));
    PushNumber(to, 0);                          // the sound's sync
    PushPatch(to, patch != nullptr ? *patch : ud::BlankPatch());
    PushFloat(to, 120.0f);                      // its tempo, no notes
    to.insert(to.end(), 24, 0);
    if (patch == nullptr) {                     // no sound: the rest of the record stays 0
        to.insert(to.end(), 8 * 20, 0);
        std::fill(to.begin() + static_cast<std::ptrdiff_t>(sound), to.end(), 0);
        return;
    }
    for (int control = 0; control < 8; ++control) {
        PushFloat(to, 0.0f);
        PushNumber(to, 0);
        PushNumber(to, 1);
        PushFloat(to, 0.0f);
        PushFloat(to, 10.0f);
    }
}

/// A project with Morph's two ends: the patch at `number` as the list has it, A and B as Morph's ends, Morph at
/// `position`, the switches at the middle, the sweep `duration` (0..2: 0.5, 2, 8 s; 3..6: 1, 2, 4, 8 bars) and the
/// demos' ids of SC01 (`scenes`: the preset's, Compare's, A's, B's). The bytes are put together here from the
/// description (PutCompare, PutMorph; 0.7: MS01 after SC01, SC01 then always there, MR01 the nearest seconds).
std::vector<unsigned char> MorphStateBytes(int number, const ud::Patch& a, const ud::Patch& b, float position, unsigned duration = 1,
                                           std::array<unsigned char, 4> scenes = {0, 0, 0, 0}, float expression = 0.5f,
                                           std::uint32_t expression_macros = 0) {
    std::vector<unsigned char> bytes = StateBytes(number, false, 0, std::vector<ControlBytes>(8));
    bytes.resize(bytes.size() - 8);                 // StateBytes ends with the settings: length 4, Sync to host
    const auto compare = PushCompareRecord;
    std::vector<unsigned char> settings;
    PushNumber(settings, 0);                        // Sync to host: off
    compare(settings, 0, nullptr);
    settings.insert(settings.end(), {'M', 'R', '0', '1'});
    PushFloat(settings, position);
    PushNumber(settings, 1);                        // switches at the middle
    const unsigned nearest[7] = {0, 1, 2, 1, 1, 2, 2};
    PushNumber(settings, nearest[duration < 7 ? duration : 1]);
    compare(settings, number, &a);
    compare(settings, number, &b);
    const bool bars = duration >= 3 && duration < 7;
    if (bars || scenes[0] || scenes[1] || scenes[2] || scenes[3]) {
        settings.insert(settings.end(), {'S', 'C', '0', '1'});
        settings.insert(settings.end(), scenes.begin(), scenes.end());
    }
    if (bars) {
        settings.insert(settings.end(), {'M', 'S', '0', '1'});
        PushNumber(settings, duration);
    }
    if (expression != 0.5f || expression_macros != 0) {      // EX01, the last record; bit 8: Expression moves Morph (0.7)
        settings.insert(settings.end(), {'E', 'X', '0', '1'});
        PushFloat(settings, expression);
        PushNumber(settings, expression_macros);
    }
    PushNumber(bytes, static_cast<std::uint32_t>(settings.size()));
    bytes.insert(bytes.end(), settings.begin(), settings.end());
    return bytes;
}

/// A host's lane, block by block: the points it sends with the block that starts at stream frame `at` and has `count`
/// samples (offsets within the block; at most 128).
using LanePoints = std::function<std::vector<std::pair<Steinberg_int32, double>>(std::size_t at, int count)>;

/// How a lane is played: the block, offline or not, whose lane (Morph's or Expression's), the transport - rolling
/// from the song's sample `song_start` at 120 BPM in 4/4, or no context at all - and what the host does before a
/// block (`before_block`: a project recalled, ...).
struct LanePlay {
    int block = 512;
    bool offline = false;
    Steinberg_Vst_ParamID id = kExpressionParameter + 1;
    bool rolling = false;
    std::int64_t song_start = 0;
    std::function<void(Instance&, std::size_t)> before_block;
    std::function<void(Instance&, std::size_t, int)> after_block;      // the block's first frame and its length
};

/// `music` through a plug-in given `state`, the lane played as `play` says. `saved`: the project the host saves at
/// the end, if wanted. The host tells the processor alone of the lane - as process() does; the controller hears
/// nothing of it (setParamNormalized is the host's own business).
Stereo RenderLane(Module& module, HostContext& host, const std::vector<unsigned char>& state, const Stereo& music, double rate,
                  const LanePlay& play, const LanePoints& lane, std::vector<unsigned char>* saved = nullptr) {
    Instance plugin;
    Stereo out;
    if (plugin.Make(module, host, nullptr) && plugin.RecallState(state) && plugin.Start(rate, play.block)) {
        out.Resize(music.size());
        for (std::size_t at = 0; at < music.size(); at += static_cast<std::size_t>(play.block)) {
            const int count = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(play.block), music.size() - at));
            if (play.before_block) {
                play.before_block(plugin, at);
            }
            Changes changes;
            if (lane) {
                const auto points = lane(at, count);
                if (!points.empty()) {
                    changes.Line(play.id, points);
                }
            }
            Steinberg_Vst_ProcessContext context = {};
            if (play.rolling) {
                const std::int64_t song = play.song_start + static_cast<std::int64_t>(at);
                context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying | Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid
                    | Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid | Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid;
                context.sampleRate = rate;
                context.tempo = 120.0;
                context.timeSigNumerator = 4;
                context.timeSigDenominator = 4;
                context.projectTimeSamples = song;
                context.projectTimeMusic = static_cast<double>(song) / rate * 2.0;
            }
            plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes,
                        nullptr, play.rolling ? &context : nullptr, play.offline);
            if (play.after_block) {
                play.after_block(plugin, at, count);
            }
        }
        if (saved != nullptr) {
            *saved = plugin.State();
        }
        plugin.Stop();
    }
    if (plugin.component != nullptr) plugin.Free();
    return out;
}

/// Morph's lane as the 0.7 review found it wanting (S-01, S-02, S-03, O-01, O-03): every point a host sends counts
/// however many a block brings; the lane is heard in the very block a recalled project switches Expression -> Morph
/// off; a song that starts before zero (a pre-roll) is played on the grid like any other; a lane standing still where
/// Morph stands changes nothing; and a host that tells only the processor of the lane saves what plays.
void CheckMorphLanes(Module& module, HostContext& host) {
    const double rate = 48000.0;
    const ud::Patch a = ud::kPedalPatches.patch[PlaceOfName("611")];
    ud::Patch b = a;
    for (ud::BandParams& band : b.band) {
        band.time_ms *= 0.5f;
        band.feedback *= 0.5f;
        band.depth *= 0.5f;
        band.pan = -band.pan;
    }
    b.effect_level *= 0.8f;
    const auto with_ends = MorphStateBytes(611, a, b, 0.0f);
    const LanePoints nothing;

    // S-02: a dense lane - a point every 9 samples of the stream on a curve there and back, 115 of them in a block of
    // 1024, where the grid has points at 512 and 768 too - plays the same bits in blocks of 1, 512 and 1024 and offline
    // as in blocks of 64 (never more than 64 points): every point counts, however many a block brings.
    {
        const Stereo music = TestSound(rate, 3.0);
        constexpr std::size_t kApart = 9;
        const auto curve = [rate](std::size_t frame) {
            const double u = (static_cast<double>(frame) / rate - 0.5) / 2.0;
            return u <= 0.0 || u >= 1.0 ? 0.0 : 0.5 - 0.5 * std::cos(6.283185307179586 * u);
        };
        // The lane is the line through the curve's points; the host also sends where it stands at each block's last
        // sample, on that line - so a block that ends between two points knows the way on.
        const auto on_line = [&](std::size_t frame) {
            const std::size_t before = frame / kApart * kApart;
            const double share = static_cast<double>(frame - before) / static_cast<double>(kApart);
            return share == 0.0 ? curve(before) : curve(before) + (curve(before + kApart) - curve(before)) * share;
        };
        const LanePoints dense = [&](std::size_t at, int count) {
            std::vector<std::pair<Steinberg_int32, double>> points;
            for (std::size_t frame = (at + kApart - 1) / kApart * kApart; frame < at + static_cast<std::size_t>(count); frame += kApart) {
                points.push_back({static_cast<Steinberg_int32>(frame - at), curve(frame)});
            }
            const std::size_t last = at + static_cast<std::size_t>(count) - 1;
            if (last % kApart != 0) {
                points.push_back({count - 1, on_line(last)});
            }
            return points;
        };
        std::size_t most = 0;
        for (std::size_t at = 0; at < music.size(); at += 1024) {
            most = std::max(most, dense(at, static_cast<int>(std::min<std::size_t>(1024, music.size() - at))).size());
        }
        LanePlay by_64;
        by_64.block = 64;
        const Stereo dense_64 = RenderLane(module, host, with_ends, music, rate, by_64, dense);
        int same = 0;
        std::string apart;
        for (const int block : {1, 512, 1024, -1024}) {
            LanePlay other;
            other.block = block < 0 ? -block : block;
            other.offline = block < 0;
            const auto difference = Compare(dense_64, RenderLane(module, host, with_ends, music, rate, other, dense));
            if (dense_64.size() > 0 && difference.samples == 0) {
                ++same;
            } else {
                apart += std::string(apart.empty() ? "" : ", ") + (other.offline ? std::string("offline") : std::to_string(block)) + ": "
                    + std::to_string(difference.samples);
            }
        }
        const bool moved = Compare(dense_64, RenderLane(module, host, with_ends, music, rate, by_64, nothing)).samples > 0;
        Report(most > 64 && same == 4 && moved && AllNumbers(dense_64),
               "S-02 a dense lane on Morph, a point every 9 samples (%zu in a block of 1024): the same bits in blocks of 1, 512 and 1024 "
               "and offline as in blocks of 64 (%d/4%s%s); the sound moves %d",
               most, same, apart.empty() ? "" : "; apart ", apart.c_str(), moved);
    }

    // S-03: Expression -> Morph switched off by a project recalled on the running plug-in; Morph's lane gives B in that
    // very block only: it is heard - the bits of the lane giving B from that block on - and it moves the sound.
    {
        const ud::Patch end_a = ud::kPedalPatches.patch[PlaceOfName("431")];
        ud::Patch end_b = end_a;
        for (ud::BandParams& band : end_b.band) {
            band.time_ms *= 0.5f;
            band.feedback *= 0.5f;
            band.pan = -band.pan;
        }
        constexpr std::uint32_t kToMorph = 1u << 8;
        const auto switched = MorphStateBytes(431, end_a, end_b, 0.0f, 1, {0, 0, 0, 0}, 0.0f, kToMorph);
        const auto plain_ends = MorphStateBytes(431, end_a, end_b, 0.0f);
        const Stereo music = TestSound(rate, 3.0);
        constexpr std::size_t kRecalled = 94 * 512;
        LanePlay recall;
        recall.before_block = [&](Instance& plugin, std::size_t at) {
            if (at == kRecalled) plugin.RecallState(plain_ends);
        };
        const LanePoints once = [](std::size_t at, int) {
            return at == kRecalled ? std::vector<std::pair<Steinberg_int32, double>>{{0, 1.0}} : std::vector<std::pair<Steinberg_int32, double>>{};
        };
        const LanePoints kept = [](std::size_t at, int) {
            return at >= kRecalled ? std::vector<std::pair<Steinberg_int32, double>>{{0, 1.0}} : std::vector<std::pair<Steinberg_int32, double>>{};
        };
        const Stereo heard_once = RenderLane(module, host, switched, music, rate, recall, once);
        const auto against_kept = Compare(heard_once, RenderLane(module, host, switched, music, rate, recall, kept));
        const bool moved = Compare(heard_once, RenderLane(module, host, switched, music, rate, recall, nothing)).samples > 0;
        Report(heard_once.size() > 0 && against_kept.samples == 0 && moved,
               "S-03 Expression -> Morph switched off by a project recalled while playing: Morph's point in that very block is heard - "
               "the bits of the lane holding it on (%zu samples apart) - and moves the sound %d",
               against_kept.samples, moved);
    }

    // O-01: the transport rolls from before the song's start (a pre-roll, 0.75 s, an odd sample), Morph drawn on the
    // song's time from -0.5 s to 1.5 s - points at each block's first and last sample and at the line's corners, as a
    // host sends them: the same bits in blocks of 1, 64 and 512 and offline.
    {
        const Stereo music = TestSound(rate, 3.0);
        constexpr std::int64_t kStart = -36011;
        const auto line = [rate](std::int64_t song) {
            const double t = (static_cast<double>(song) + 0.5 * rate) / (2.0 * rate);
            return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
        };
        const LanePoints drawn = [&](std::size_t at, int count) {
            const std::int64_t song = kStart + static_cast<std::int64_t>(at);
            std::vector<std::pair<Steinberg_int32, double>> points = {{0, line(song)}};
            for (const std::int64_t corner : {static_cast<std::int64_t>(-0.5 * rate), static_cast<std::int64_t>(1.5 * rate)}) {
                if (corner > song && corner < song + count - 1) {
                    points.push_back({static_cast<Steinberg_int32>(corner - song), line(corner)});
                }
            }
            if (count > 1) {
                points.push_back({count - 1, line(song + count - 1)});
            }
            return points;
        };
        LanePlay rolling;
        rolling.rolling = true;
        rolling.song_start = kStart;
        const Stereo by_512 = RenderLane(module, host, with_ends, music, rate, rolling, drawn);
        int same = 0;
        std::string apart;
        for (const int block : {1, 64, 512}) {
            LanePlay other = rolling;
            other.block = block;
            other.offline = block == 512;
            const auto difference = Compare(by_512, RenderLane(module, host, with_ends, music, rate, other, drawn));
            if (by_512.size() > 0 && difference.samples == 0) {
                ++same;
            } else {
                apart += std::string(apart.empty() ? "" : ", ") + (other.offline ? std::string("offline") : std::to_string(block)) + ": "
                    + std::to_string(difference.samples);
            }
        }
        const bool moved = Compare(by_512, RenderLane(module, host, with_ends, music, rate, rolling, nothing)).samples > 0;
        Report(same == 3 && moved,
               "O-01 the transport rolling from before the song's start, Morph drawn across zero: the same bits in blocks of 1 and 64 "
               "and offline (%d/3%s%s); the sound moves %d",
               same, apart.empty() ? "" : "; apart ", apart.c_str(), moved);
    }

    // O-03: a lane standing still on 0.3 - a value a float cannot hold - where the project has Morph at 0.3 changes
    // nothing: the bits of no lane at all.
    {
        const Stereo music = TestSound(rate, 2.0);
        const auto at_03 = MorphStateBytes(611, a, b, 0.3f);
        const LanePoints still = [](std::size_t, int count) {
            return std::vector<std::pair<Steinberg_int32, double>>{{0, 0.3}, {count - 1, 0.3}};
        };
        LanePlay by_512;
        const auto difference = Compare(RenderLane(module, host, at_03, music, rate, by_512, still),
                                        RenderLane(module, host, at_03, music, rate, by_512, nothing));
        Report(difference.samples == 0, "O-03 a lane standing still on 0.3 where the project has Morph: the bits of no lane (%zu apart)",
               difference.samples);
    }

    // S-01: a host that tells only the processor of Morph's lane (B from the start): the project it saves then is what
    // plays - opened again, it plays the bits of a project of B.
    {
        Stereo late = TestSound(rate, 3.0), quiet_first;
        quiet_first.Resize(late.size() + 48000);
        std::copy(late.left.begin(), late.left.end(), quiet_first.left.begin() + 48000);
        std::copy(late.right.begin(), late.right.end(), quiet_first.right.begin() + 48000);
        const LanePoints at_b = [](std::size_t, int count) {
            return std::vector<std::pair<Steinberg_int32, double>>{{0, 1.0}, {count - 1, 1.0}};
        };
        Stereo second;
        second.Resize(48000);
        std::vector<unsigned char> saved;
        LanePlay by_512;
        RenderLane(module, host, with_ends, second, rate, by_512, at_b, &saved);
        const auto as_b = StateBytes(611, false, 0, std::vector<ControlBytes>(8), {{611, b}});
        const Stereo reopened = RenderLane(module, host, saved, quiet_first, rate, by_512, nothing);
        const auto difference = Compare(reopened, RenderLane(module, host, as_b, quiet_first, rate, by_512, nothing));
        Report(!saved.empty() && reopened.size() > 0 && difference.samples == 0 && Peak(reopened) > 0.0001,
               "S-01 Morph's lane told only to the processor: the project saved then plays B when opened again - the bits of a "
               "project of B (%zu apart)",
               difference.samples);
    }

    // R-03 (review of the fixes): a project recalled on the running plug-in, then the host gives Morph = B in a flush (a
    // call with no samples) before the next block - with Expression -> Morph switched off by the recall, and without
    // the switch: the point is heard, the bits of B given with the next block.
    {
        const ud::Patch end_a = ud::kPedalPatches.patch[PlaceOfName("431")];
        ud::Patch end_b = end_a;
        for (ud::BandParams& band : end_b.band) {
            band.time_ms *= 0.5f;
            band.feedback *= 0.5f;
            band.pan = -band.pan;
        }
        constexpr std::uint32_t kToMorph = 1u << 8;
        const auto switched = MorphStateBytes(431, end_a, end_b, 0.0f, 1, {0, 0, 0, 0}, 0.0f, kToMorph);
        const auto plain_ends = MorphStateBytes(431, end_a, end_b, 0.0f);
        const Stereo music = TestSound(rate, 3.0);
        constexpr std::size_t kRecalled = 94 * 512;
        // how: 0 - B in a flush before the block; 1 - B with the block; 2 - no B at all.
        const auto render = [&](const std::vector<unsigned char>& first, int how) {
            Instance plugin;
            Stereo out;
            if (plugin.Make(module, host, nullptr) && plugin.RecallState(first) && plugin.Start(rate, 512)) {
                out.Resize(music.size());
                for (std::size_t at = 0; at < music.size(); at += 512) {
                    const int count = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                    Changes changes;
                    if (at == kRecalled) {
                        plugin.RecallState(plain_ends);
                        if (how == 0) {
                            Changes flush;
                            flush.Line(kExpressionParameter + 1, {{0, 1.0}});
                            plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, 0,
                                        &flush);
                        } else if (how == 1) {
                            changes.Line(kExpressionParameter + 1, {{0, 1.0}});
                        }
                    }
                    plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count,
                                &changes);
                }
                plugin.Stop();
            }
            if (plugin.component != nullptr) plugin.Free();
            return out;
        };
        std::size_t apart[2] = {0, 0};
        bool moved[2] = {false, false};
        for (int way = 0; way < 2; ++way) {
            const auto& first = way == 0 ? switched : plain_ends;
            const Stereo flushed = render(first, 0);
            apart[way] = flushed.size() > 0 ? Compare(flushed, render(first, 1)).samples : 1;
            moved[way] = Compare(flushed, render(first, 2)).samples > 0;
        }
        Report(apart[0] == 0 && apart[1] == 0 && moved[0] && moved[1],
               "R-03 a project recalled while playing, then Morph = B in a flush (no samples): heard - the bits of B with the next "
               "block, with Expression -> Morph switched off by the recall (%zu apart) and without (%zu apart); the sound moves %d %d",
               apart[0], apart[1], moved[0], moved[1]);
    }

    // F-08: Morph between a preset's own sound (431, whose sheet gives Expression a recipe) and a demo's (no recipe), the
    // pedal at 90 %: a host that tells only the processor of the lane plays the bits of one that tells the controller
    // too - the demo the blend belongs to goes with it on the grid, not with the window.
    {
        const ud::Patch end_a = ud::kPedalPatches.patch[PlaceOfName("431")];
        ud::Patch end_b = end_a;
        for (ud::BandParams& band : end_b.band) {
            band.time_ms *= 0.5f;
            band.pan = -band.pan;
        }
        const auto scenes = MorphStateBytes(431, end_a, end_b, 0.0f, 1, {0, 0, 0, 3}, 0.9f);
        const Stereo music = TestSound(rate, 4.0);
        const auto line = [rate](std::size_t frame) {
            const double t = (static_cast<double>(frame) / rate - 0.5) / 2.0;
            return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
        };
        const LanePoints drawn = [&](std::size_t at, int count) {
            std::vector<std::pair<Steinberg_int32, double>> points = {{0, line(at)}};
            if (count > 1) points.push_back({count - 1, line(at + static_cast<std::size_t>(count) - 1)});
            return points;
        };
        LanePlay processor_only;
        LanePlay both = processor_only;             // the controller hears where the block has left the lane
        both.after_block = [&](Instance& plugin, std::size_t at, int count) {
            plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kExpressionParameter + 1,
                                                          line(at + static_cast<std::size_t>(count) - 1));
        };
        const Stereo alone = RenderLane(module, host, scenes, music, rate, processor_only, drawn);
        const auto difference = Compare(alone, RenderLane(module, host, scenes, music, rate, both, drawn));
        const bool moved = Compare(alone, RenderLane(module, host, scenes, music, rate, processor_only, nothing)).samples > 0;
        Report(alone.size() > 0 && difference.samples == 0 && moved,
               "F-08 Morph from a preset's sound (Expression's mark) to a demo's, the pedal at 90 %%: the lane told only to the "
               "processor plays the bits of the lane told to the controller too (%zu apart); the sound moves %d",
               difference.samples, moved);
    }
}

// ---- checks: MIDI in (0.8; Atavachron-MIDI-Input-Spec-RU.md: M02, M03, M07, M13) -------------------------------------------
// One event bus in, "MIDI In", 16 channels. IMidiMapping maps a fixed table on every channel of it: CC11 and CC4 to
// Expression, CC1 to Morph, CC20-27 to Control 1-8, and CC70 and CC71 to parameters of their own - 14 and 15 - whose
// value n = round(127 v) chooses a preset: the list's n+1 (CC70) or U(n+1) (CC71), of which 90..127 are nothing; CC0 and CC32,
// the bank of a program change, to 16 and 17 (M11, CheckProgramChange; 13 is the program change's own). No other CC is
// mapped: not 7 and 10 (a MIDI track's volume and pan), 64, 120-127, aftertouch, pitch bend. Those two parameters are not automated and not hidden - as JUCE's for MIDI CC, so that
// a host may set them -, 127 steps, 1.0 (nothing) at first. A preset they choose is chosen as Patch's automation chooses
// it - the same again reloads nothing - and the host is told Patch's new value with the block (outputParameterChanges).
// Events in a block - notes, data, MIDI CC out, on any bus - change nothing. MIDI neither marks the project changed nor
// tells the host of an edit nor writes the bank (M07).
constexpr Steinberg_Vst_ParamID kNotMapped = 0xFFFFFFFFu;

Steinberg_Vst_ParamID MappedTo(int cc) {
    if (cc == 11 || cc == 4) return kExpressionParameter;
    if (cc == 1) return kExpressionParameter + 1;                     // Morph
    if (cc >= 20 && cc <= 27) return kFirstControlParameter + static_cast<Steinberg_Vst_ParamID>(cc - 20);
    if (cc == 70) return kFactoryByCc;
    if (cc == 71) return kUserByCc;
    if (cc == 0) return kBankByCc0;                                    // M11: the bank of a program change ...
    if (cc == 32) return kBankLowByCc32;                               // ... and its low byte, taken and not heard
    return kNotMapped;
}

void CheckMidi(Module& module, HostContext& host, const Paths& paths) {
    const auto bank_before = FileBytes(paths.bank);
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler) || !plugin.Start(48000.0)) {
        Report(false, "MIDI: the plug-in starts");
        plugin.Free();
        return;
    }
    Steinberg_Vst_IComponent* component = plugin.component;
    Steinberg_Vst_IEditController* controller = plugin.controller;

    // M02: the bus.
    Steinberg_Vst_BusInfo bus = {}, no_bus = {};
    const auto activate = [&](Steinberg_Vst_BusDirection direction, int index, bool on) {
        return component->lpVtbl->activateBus(component, Steinberg_Vst_MediaTypes_kEvent, direction, index, on ? 1 : 0) == Steinberg_kResultOk;
    };
    const bool bus_ok = component->lpVtbl->getBusCount(component, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput) == 1
        && component->lpVtbl->getBusCount(component, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kOutput) == 0
        && component->lpVtbl->getBusInfo(component, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput, 0, &bus) == Steinberg_kResultOk
        && component->lpVtbl->getBusInfo(component, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput, 1, &no_bus) != Steinberg_kResultOk
        && component->lpVtbl->getBusInfo(component, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kOutput, 0, &no_bus) != Steinberg_kResultOk
        && bus.mediaType == Steinberg_Vst_MediaTypes_kEvent && bus.direction == Steinberg_Vst_BusDirections_kInput && bus.channelCount == 16
        && Narrow(bus.name) == "MIDI In" && bus.busType == Steinberg_Vst_BusTypes_kMain && (bus.flags & Steinberg_Vst_BusInfo_BusFlags_kDefaultActive) != 0
        && activate(Steinberg_Vst_BusDirections_kInput, 0, false) && activate(Steinberg_Vst_BusDirections_kInput, 0, true)
        && !activate(Steinberg_Vst_BusDirections_kInput, 1, true) && !activate(Steinberg_Vst_BusDirections_kOutput, 0, true);

    // M02: the table, on all 16 channels; nothing on another bus or channel, nothing without a place to write.
    void* object = nullptr;
    Steinberg_Vst_IMidiMapping* mapping = nullptr;
    if (controller->lpVtbl->queryInterface(controller, Steinberg_Vst_IMidiMapping_iid, &object) == Steinberg_kResultOk && object != nullptr) {
        mapping = static_cast<Steinberg_Vst_IMidiMapping*>(object);
    }
    int right = 0, all = 0;
    std::string wrong;
    bool elsewhere_none = false;
    if (mapping != nullptr) {
        for (int channel = 0; channel < 16; ++channel) {
            for (int cc = 0; cc <= Steinberg_Vst_ControllerNumbers_kCtrlProgramChange; ++cc) {
                Steinberg_Vst_ParamID id = kNotMapped;
                const Steinberg_tresult result = mapping->lpVtbl->getMidiControllerAssignment(mapping, 0, static_cast<Steinberg_int16>(channel),
                                                                                                static_cast<Steinberg_Vst_CtrlNumber>(cc), &id);
                const Steinberg_Vst_ParamID wanted = MappedTo(cc);
                const bool good = wanted == kNotMapped ? result == Steinberg_kResultFalse : result == Steinberg_kResultOk && id == wanted;
                ++all;
                right += good ? 1 : 0;
                if (!good && wrong.size() < 60) {
                    wrong += " " + std::to_string(channel + 1) + "/CC" + std::to_string(cc);
                }
            }
        }
        Steinberg_Vst_ParamID id = 0;
        elsewhere_none = mapping->lpVtbl->getMidiControllerAssignment(mapping, 1, 0, 11, &id) == Steinberg_kResultFalse
            && mapping->lpVtbl->getMidiControllerAssignment(mapping, 0, 16, 11, &id) == Steinberg_kResultFalse
            && mapping->lpVtbl->getMidiControllerAssignment(mapping, 0, 0, 11, nullptr) != Steinberg_kResultOk;
        mapping->lpVtbl->release(mapping);
    }
    Report(bus_ok && mapping != nullptr && right == all && elsewhere_none,
           "M02 MIDI In: one event bus in (\"%s\", %d channels, main, active at first; none out), switched off and on; IMidiMapping "
           "(%d): %d/%d CCs of 16 channels as the table - CC11 and CC4 Expression, CC1 Morph, CC20-27 Control 1-8, CC70 and CC71 "
           "presets, CC0 and CC32 the bank (16, 17), none other (7, 10, 64, 120-127, aftertouch, pitch bend)%s; another bus or channel, or no place for the "
           "answer: nothing (%d)",
           Narrow(bus.name).c_str(), bus.channelCount, mapping != nullptr, right, all, wrong.c_str(), elsewhere_none);

    // M02: the two parameters for CC70 and CC71.
    Steinberg_Vst_ParameterInfo factory_info = {}, user_info = {};
    const auto text_of = [&](Steinberg_Vst_ParamID id, double value) {
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, id, value, text);
        return Narrow(text);
    };
    const double patch_before = controller->lpVtbl->getParamNormalized(controller, kPatchParameter);
    const bool parameters = controller->lpVtbl->getParameterCount(controller) == kParameters + kMidiParameters
        && controller->lpVtbl->getParameterInfo(controller, kParameters, &factory_info) == Steinberg_kResultOk
        && controller->lpVtbl->getParameterInfo(controller, kParameters + 1, &user_info) == Steinberg_kResultOk
        && factory_info.id == kFactoryByCc && user_info.id == kUserByCc && factory_info.flags == 0 && user_info.flags == 0
        && factory_info.stepCount == 0 && user_info.stepCount == 127 && factory_info.defaultNormalizedValue == kNoCcYet
        && user_info.defaultNormalizedValue == 1.0 && factory_info.unitId == Steinberg_Vst_kRootUnitId
        && controller->lpVtbl->getParamNormalized(controller, kFactoryByCc) == kNoCcYet && controller->lpVtbl->getParamNormalized(controller, kUserByCc) == 1.0
        && controller->lpVtbl->normalizedParamToPlain(controller, kFactoryByCc, 44.0 / 127.0) == 44.0
        && controller->lpVtbl->plainParamToNormalized(controller, kUserByCc, 6.0) == 6.0 / 127.0
        && text_of(kFactoryByCc, 44.0 / 127.0) == LabelOf(44) && text_of(kUserByCc, 6.0 / 127.0) == LabelOf(kFactoryPlaces + 6)
        && text_of(kFactoryByCc, kNoCcYet) == "None" && text_of(kFactoryByCc, 1.0) == ListLabelOf(128)
        && text_of(kUserByCc, 90.0 / 127.0) == "None"
        && controller->lpVtbl->setParamNormalized(controller, kFactoryByCc, 44.0 / 127.0) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kFactoryByCc) == 44.0 / 127.0
        && controller->lpVtbl->getParamNormalized(controller, kPatchParameter) == patch_before
        && controller->lpVtbl->setParamNormalized(controller, kNewPatchParameter + 1, 0.5) != Steinberg_kResultOk;   // 19: none
    Report(parameters,
           "M02 CC70's and CC71's parameters: \"%s\" and \"%s\" (14 and 15), not automated, not hidden; CC71's 127 steps, 1.0 at first, "
           "CC70's - each value a preset - no steps and between two of them at first; a value's text the preset it chooses or None; set by the host on the "
           "controller they move nothing else",
           Narrow(factory_info.title).c_str(), Narrow(user_info.title).c_str());

    // M13: every value of CC70 and CC71 chooses its preset, told to the host as Patch - CC70's of the new ones as New Patch (CheckNewPrograms) -;
    // CC71's 90..127 nothing, nor what the two stand at first, handed over with everything else; the same again nothing.
    float silence[64] = {}, left[64], right_out[64];
    const auto number = [&]() {
        const auto state = plugin.State();
        return state.size() >= 12 ? static_cast<int>(TakeNumber(state.data() + 8)) : -1;
    };
    bool played = true;
    const auto send = [&](Steinberg_Vst_ParamID id, int value, Reported* reported) {
        Changes changes;
        changes.Add(id, static_cast<double>(value) / 127.0);
        played = played && plugin.Play(silence, silence, left, right_out, 64, &changes, nullptr, nullptr, false, nullptr, reported) == Steinberg_kResultOk
            && changes.holds == 1 && (reported == nullptr || reported->holds == 1);
    };
    send(kUserByCc, 5, nullptr);                    // from U6: every factory preset after it is a change
    int factory_right = 0, user_right = 0, told_right = 0, of_the_original = 0;
    for (int n = 0; n < 128; ++n) {
        const int place = PlaceShownAt(n + 1);
        if (place < 0) continue;                    // a new one's number, or an empty one
        ++of_the_original;
        Reported reported;
        send(kFactoryByCc, n, &reported);
        factory_right += number() == NumberOf(place) ? 1 : 0;
        told_right += reported.count == 1 && reported.Last(kPatchParameter) == NormalizedOf(place) ? 1 : 0;
    }
    for (int n = 0; n < 90; ++n) {
        Reported reported;
        send(kUserByCc, n, &reported);
        user_right += number() == NumberOf(kFactoryPlaces + n) ? 1 : 0;
        told_right += reported.count == 1 && reported.Last(kPatchParameter) == NormalizedOf(kFactoryPlaces + n) ? 1 : 0;
    }
    send(kFactoryByCc, 44, nullptr);
    int beyond_right = 0;
    for (int n = 90; n <= 127; ++n) {
        Reported reported;
        send(kUserByCc, n, &reported);
        beyond_right += number() == NumberOf(44) && reported.count == 0 ? 1 : 0;
    }
    {
        Changes changes;
        changes.Add(kFactoryByCc, factory_info.defaultNormalizedValue);
        changes.Add(kUserByCc, user_info.defaultNormalizedValue);
        Reported reported;
        plugin.Play(silence, silence, left, right_out, 64, &changes, nullptr, nullptr, false, nullptr, &reported);
        beyond_right += number() == NumberOf(44) && reported.count == 0 ? 1 : 0;
    }
    Reported again;
    send(kFactoryByCc, 44, &again);
    const bool same_quiet = again.count == 0 && number() == NumberOf(44);
    Report(played && of_the_original == 87 && factory_right == 87 && user_right == 90 && told_right == 177 && beyond_right == 39 && same_quiet,
           "M13 CC70 n: the list's preset n+1, the original's 87 in it - Blank by 127 - (%d/%d); CC71 0..89: U1..U90 (%d/90); each told to the host as Patch with "
           "the block (%d/177); 90..127 of CC71, and what the two parameters are at first: nothing, nothing told (%d/39); the same value again: nothing (%d)",
           factory_right, of_the_original, user_right, told_right, beyond_right, same_quiet);
    plugin.Stop();

    // M07: none of it is an edit.
    const bool not_edits = handler.dirty == 0 && handler.performed == 0 && handler.begun == 0 && FileBytes(paths.bank) == bank_before;
    Report(not_edits, "M07 presets chosen by MIDI: the project not marked changed (%d), no edit told the host (%d), the bank as it was",
           handler.dirty, handler.performed);
    plugin.Free();

    // M13: the same value again reloads nothing - 011's echoes go on to the bit; another value does reload. M03: events of
    // every kind in the blocks, on the bus and beside it, and empty lists, play the bits of blocks with none.
    const int holdsworth = PlaceOfName("011");
    static const Steinberg_uint8 sysex[] = {0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7};
    const auto render = [&](int value_at_40, bool events) {
        constexpr int kBlocks = 188;                // about a second in blocks of 256
        Stereo out;
        out.Resize(kBlocks * 256);
        Instance one;
        if (!one.Make(module, host, nullptr) || !one.Start(48000.0)) {
            one.Free();
            return out;
        }
        float in[256], l[256], r[256];
        for (int block = 0; block < kBlocks; ++block) {
            Changes changes;
            if (block == 0) changes.Add(kFactoryByCc, holdsworth / 127.0);
            if (block == 40 && value_at_40 >= 0) changes.Add(kFactoryByCc, value_at_40 / 127.0);
            for (int n = 0; n < 256; ++n) {
                in[n] = block >= 2 && block < 6 ? 0.3f * static_cast<float>(std::sin((block * 256 + n) * 0.05)) : 0.0f;
            }
            EventList list;
            if (events && block % 2 == 1) {
                Steinberg_Vst_Event event = {};
                event.sampleOffset = 17;
                event.type = Steinberg_Vst_Event_EventTypes_kNoteOnEvent;
                event.Steinberg_Vst_Event_noteOn.pitch = 60;
                event.Steinberg_Vst_Event_noteOn.velocity = 0.8f;
                list.events.push_back(event);
                event.type = Steinberg_Vst_Event_EventTypes_kNoteOffEvent;
                event.Steinberg_Vst_Event_noteOff.pitch = 60;
                list.events.push_back(event);
                event.type = Steinberg_Vst_Event_EventTypes_kPolyPressureEvent;
                event.Steinberg_Vst_Event_polyPressure.pressure = 0.5f;
                list.events.push_back(event);
                event.type = Steinberg_Vst_Event_EventTypes_kDataEvent;
                event.Steinberg_Vst_Event_data.type = Steinberg_Vst_DataEvent_DataTypes_kMidiSysEx;
                event.Steinberg_Vst_Event_data.size = sizeof(sysex);
                event.Steinberg_Vst_Event_data.bytes = sysex;
                list.events.push_back(event);
                event.type = Steinberg_Vst_Event_EventTypes_kLegacyMIDICCOutEvent;
                event.Steinberg_Vst_Event_midiCCOut.controlNumber = 11;
                event.Steinberg_Vst_Event_midiCCOut.value = 64;
                list.events.push_back(event);
                event.busIndex = 1;                 // a bus it does not have
                list.events.push_back(event);
            }
            one.Play(in, in, l, r, 256, &changes, nullptr, nullptr, false, events ? &list : nullptr);
            std::memcpy(out.left.data() + block * 256, l, sizeof(l));
            std::memcpy(out.right.data() + block * 256, r, sizeof(r));
        }
        one.Stop();
        one.Free();
        return out;
    };
    const Stereo plain = render(-1, false);
    const Difference same_again = Compare(plain, render(holdsworth, false));
    const Difference another = Compare(plain, render(holdsworth + 1, false));
    const Difference with_events = Compare(plain, render(-1, true));
    Report(Peak(plain) > 0.0f && same_again.samples == 0 && another.samples > 0,
           "M13 011 chosen by CC70, its echoes ringing: CC70 for 011 again reloads nothing - the bits of no message (%zu apart); "
           "CC70 for the next preset changes the sound (%zu apart)",
           same_again.samples, another.samples);
    Report(with_events.samples == 0, "M03 notes on and off, poly pressure, SysEx, MIDI CC out, an event on another bus and empty lists in the "
           "blocks: the bits of blocks with no events (%zu apart)", with_events.samples);
}

// ---- checks: Program Change (0.8, M11; Atavachron-MIDI-Input-Spec-RU.md 3.1, the author's decision of 22.12.2026) ---------
// VST3 hands a program change to an effect only as a parameter flagged kIsProgramChange whose unit has a program list
// (IUnitInfo): here "Program", 13 - not automated, 127 steps, in the root unit, whose one list has MIDI's 128 programs,
// the list's 1 .. 128 as the window shows it (the author's decisions of 22.12.2026 and 29 of 26.12.2026). Its value
// p/127 chooses a preset as Patch's automation chooses it - the same again reloads nothing, the host is told with
// the block: in bank 0 (CC0 = 0, as at first) program p is the list's p+1, in bank 1 U(p+1), programs 90..127 there nothing, in
// any other bank nothing. CC0 is the bank, a parameter of its own (16) as CC70's is; it holds until
// the next CC0, and one in the same block counts for a program at its sample or after it. CC32 is taken (17) and heard by
// nothing: there is one bank of each kind, as the pedal has it. Patch keeps its ID, flags and steps, and no other
// parameter is a program change. A program change sounds as Patch's automation to the same place; none of it is an edit
// or writes the bank. (Cubase 16 sent PC n as n/stepCount, CC0 before it: the reconnaissance of 22.12.2026.)
void CheckProgramChange(Module& module, HostContext& host, const Paths& paths) {
    const auto bank_before = FileBytes(paths.bank);
    Handler handler;
    Instance plugin;
    if (!plugin.Make(module, host, &handler) || !plugin.Start(48000.0)) {
        Report(false, "M11 Program Change: the plug-in starts");
        plugin.Free();
        return;
    }
    Steinberg_Vst_IEditController* controller = plugin.controller;
    const auto program_of = [](int program) { return static_cast<double>(program) / static_cast<double>(kPrograms - 1); };
    const auto place_of_program = [](int program) { return PlaceShownAt(program + 1); };       // -1: a new one's
    // A program's name in the list and its value's text: the preset as Patch names it, or as the new ones' table does.
    const auto program_name = [&](int program) { return ListLabelOf(program + 1); };

    // The parameters: Program, CC0's and CC32's after CC70's and CC71's; Patch as it was; one program change of them all.
    Steinberg_Vst_ParameterInfo program_info = {}, high_info = {}, low_info = {}, patch_info = {};
    const bool listed = controller->lpVtbl->getParameterCount(controller) == kParameters + kMidiParameters
        && controller->lpVtbl->getParameterInfo(controller, kParameters + 2, &program_info) == Steinberg_kResultOk
        && controller->lpVtbl->getParameterInfo(controller, kParameters + 3, &high_info) == Steinberg_kResultOk
        && controller->lpVtbl->getParameterInfo(controller, kParameters + 4, &low_info) == Steinberg_kResultOk
        && controller->lpVtbl->getParameterInfo(controller, 0, &patch_info) == Steinberg_kResultOk;
    int flagged = 0;
    for (int index = 0; index < kParameters + kMidiParameters; ++index) {
        Steinberg_Vst_ParameterInfo info = {};
        if (controller->lpVtbl->getParameterInfo(controller, index, &info) == Steinberg_kResultOk
            && (info.flags & Steinberg_Vst_ParameterInfo_ParameterFlags_kIsProgramChange) != 0) {
            ++flagged;
        }
    }
    const bool program_right = program_info.id == kProgramParameter && Narrow(program_info.title) == "Program"
        && program_info.flags == Steinberg_Vst_ParameterInfo_ParameterFlags_kIsProgramChange
        && program_info.stepCount == kPrograms - 1 && program_info.defaultNormalizedValue == 0.0
        && program_info.unitId == Steinberg_Vst_kRootUnitId;
    const bool banks_right = high_info.id == kBankByCc0 && low_info.id == kBankLowByCc32 && high_info.flags == 0 && low_info.flags == 0
        && high_info.stepCount == 127 && low_info.stepCount == 127 && high_info.defaultNormalizedValue == 0.0
        && low_info.defaultNormalizedValue == 0.0;
    const bool patch_right = patch_info.id == kPatchParameter && patch_info.stepCount == kPlaces - 1
        && patch_info.flags == (Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate | Steinberg_Vst_ParameterInfo_ParameterFlags_kIsList);
    Report(listed && program_right && banks_right && patch_right && flagged == 1,
           "M11 the parameters: \"%s\" (13) a program change, flags %d, not automated, %d steps, in the root unit (%d); \"%s\" and "
           "\"%s\" (16, 17) not automated, not hidden, 127 steps, 0 at first (%d); Patch as it was - ID 0, %d steps, automated, a "
           "list (%d); of %d parameters %d a program change",
           Narrow(program_info.title).c_str(), static_cast<int>(program_info.flags), static_cast<int>(program_info.stepCount),
           program_right, Narrow(high_info.title).c_str(), Narrow(low_info.title).c_str(), banks_right,
           static_cast<int>(patch_info.stepCount), patch_right, kParameters + kMidiParameters, flagged);

    // The program list: one unit, the root, and its one list - the list's 128 by their names.
    void* object = nullptr;
    Steinberg_Vst_IUnitInfo* units = nullptr;
    if (controller->lpVtbl->queryInterface(controller, Steinberg_Vst_IUnitInfo_iid, &object) == Steinberg_kResultOk && object != nullptr) {
        units = static_cast<Steinberg_Vst_IUnitInfo*>(object);
    }
    bool unit_right = false, list_right = false, beyond_none = false;
    int names_right = 0;
    Steinberg_Vst_ProgramListInfo list = {};
    if (units != nullptr) {
        Steinberg_Vst_UnitInfo unit = {}, no_unit = {};
        Steinberg_Vst_ProgramListInfo no_list = {};
        unit_right = units->lpVtbl->getUnitCount(units) == 1 && units->lpVtbl->getUnitInfo(units, 0, &unit) == Steinberg_kResultOk
            && unit.id == Steinberg_Vst_kRootUnitId && unit.parentUnitId == Steinberg_Vst_kNoParentUnitId
            && units->lpVtbl->getUnitInfo(units, 1, &no_unit) != Steinberg_kResultOk;
        list_right = units->lpVtbl->getProgramListCount(units) == 1
            && units->lpVtbl->getProgramListInfo(units, 0, &list) == Steinberg_kResultOk && list.id == unit.programListId
            && list.id != Steinberg_Vst_kNoProgramListId && list.programCount == kPrograms
            && units->lpVtbl->getProgramListInfo(units, 1, &no_list) != Steinberg_kResultOk;
        for (int program = 0; program < kPrograms; ++program) {
            Steinberg_Vst_String128 name = {};
            names_right += units->lpVtbl->getProgramName(units, list.id, program, name) == Steinberg_kResultOk
                && Narrow(name) == program_name(program) ? 1 : 0;
        }
        Steinberg_Vst_String128 name = {};
        beyond_none = units->lpVtbl->getProgramName(units, list.id, kPrograms, name) != Steinberg_kResultOk
            && units->lpVtbl->getProgramName(units, list.id, -1, name) != Steinberg_kResultOk
            && units->lpVtbl->getProgramName(units, list.id + 1, 0, name) != Steinberg_kResultOk;
        units->lpVtbl->release(units);
    }
    Report(units != nullptr && unit_right && list_right && names_right == kPrograms && beyond_none,
           "M11 IUnitInfo (%d): one unit, the root, with a program list (%d); one list of %d programs (%d); program p named as the "
           "list's preset p+1, by Patch or by the new ones' table (%d/128); no program 128, -1 or of another "
           "list (%d)",
           units != nullptr, unit_right, static_cast<int>(list.programCount), list_right, names_right, beyond_none);

    // The controller: texts and plain values; set by the host, the values are kept and move nothing else.
    const auto text_of = [&](Steinberg_Vst_ParamID id, double value) {
        Steinberg_Vst_String128 text = {};
        controller->lpVtbl->getParamStringByValue(controller, id, value, text);
        return Narrow(text);
    };
    int program_texts = 0;
    for (int program = 0; program < kPrograms; ++program) {
        double back = -1.0;
        std::vector<char16_t> label = Wide(program_name(program));
        program_texts += text_of(kProgramParameter, program_of(program)) == program_name(program)
            && controller->lpVtbl->normalizedParamToPlain(controller, kProgramParameter, program_of(program)) == program
            && controller->lpVtbl->plainParamToNormalized(controller, kProgramParameter, program) == program_of(program)
            && controller->lpVtbl->getParamValueByString(controller, kProgramParameter, label.data(), &back) == Steinberg_kResultOk
            && back == program_of(program) ? 1 : 0;
    }
    double back = -1.0, refused = -1.0;
    std::vector<char16_t> user_label = Wide(LabelOf(kFactoryPlaces + 4)), one = Wide("1");
    const double patch_before = controller->lpVtbl->getParamNormalized(controller, kPatchParameter);
    const bool bank_texts = text_of(kBankByCc0, 1.0 / 127.0) == "1" && text_of(kBankLowByCc32, 0.0) == "0"
        && controller->lpVtbl->normalizedParamToPlain(controller, kBankByCc0, 2.0 / 127.0) == 2.0
        && controller->lpVtbl->plainParamToNormalized(controller, kBankLowByCc32, 5.0) == 5.0 / 127.0
        && controller->lpVtbl->getParamValueByString(controller, kBankByCc0, one.data(), &back) == Steinberg_kResultOk
        && back == 1.0 / 127.0
        && controller->lpVtbl->getParamValueByString(controller, kProgramParameter, user_label.data(), &refused) != Steinberg_kResultOk;
    const bool controller_kept = controller->lpVtbl->getParamNormalized(controller, kProgramParameter) == 0.0
        && controller->lpVtbl->getParamNormalized(controller, kBankByCc0) == 0.0
        && controller->lpVtbl->setParamNormalized(controller, kProgramParameter, program_of(5)) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kProgramParameter) == program_of(5)
        && controller->lpVtbl->setParamNormalized(controller, kBankByCc0, 1.0 / 127.0) == Steinberg_kResultOk
        && controller->lpVtbl->getParamNormalized(controller, kBankByCc0) == 1.0 / 127.0
        && controller->lpVtbl->getParamNormalized(controller, kPatchParameter) == patch_before;
    Report(program_texts == kPrograms && bank_texts && controller_kept,
           "M11 the controller: program p's text its name in the list, p its plain value, the name read back to it (%d/128), a "
           "user preset's name not a program; the banks' texts and values their numbers (%d); set by the host, kept "
           "and Patch not moved (%d)",
           program_texts, bank_texts, controller_kept);

    // The processor.
    float silence[64] = {}, left[64], right_out[64];
    const auto number = [&]() {
        const auto state = plugin.State();
        return state.size() >= 12 ? static_cast<int>(TakeNumber(state.data() + 8)) : -1;
    };
    bool played = true;
    const auto run = [&](Changes& changes, Reported* reported) {
        played = played && plugin.Play(silence, silence, left, right_out, 64, &changes, nullptr, nullptr, false, nullptr, reported) == Steinberg_kResultOk
            && changes.holds == 1 && (reported == nullptr || reported->holds == 1);
    };
    // One block whose queues are these, in this order: (parameter, sample, value).
    const auto play = [&](std::initializer_list<std::tuple<Steinberg_Vst_ParamID, Steinberg_int32, double>> points, Reported* reported) {
        Changes changes;
        for (const auto& point : points) {
            changes.Line(std::get<0>(point), {{std::get<1>(point), std::get<2>(point)}});
        }
        run(changes, reported);
    };
    const auto chose = [&](const Reported& reported, int place) {
        return number() == NumberOf(place) && reported.count == 1 && reported.Last(kPatchParameter) == NormalizedOf(place);
    };
    const auto nothing = [&](const Reported& reported, int place) { return number() == NumberOf(place) && reported.count == 0; };

    // Bank 0, as at first: the original's presets by their numbers in the list. Bank 1: U1..U90. CC0 alone chooses nothing.
    play({{kPatchParameter, 0, NormalizedOf(kFactoryPlaces + 5)}}, nullptr);      // from U6: every factory preset is a change
    int factory_right = 0, user_right = 0, of_the_original = 0;
    for (int program = 0; program < kPrograms; ++program) {
        if (place_of_program(program) < 0) continue;
        ++of_the_original;
        Reported reported;
        play({{kProgramParameter, 0, program_of(program)}}, &reported);
        factory_right += chose(reported, place_of_program(program)) ? 1 : 0;
    }
    Reported bank_alone;
    play({{kBankByCc0, 0, 1.0 / 127.0}}, &bank_alone);
    const bool bank_quiet = nothing(bank_alone, kBlankPlace);
    for (int program = 0; program < kUserPlaces; ++program) {
        Reported reported;
        play({{kProgramParameter, 0, program_of(program)}}, &reported);
        user_right += chose(reported, kFactoryPlaces + program) ? 1 : 0;
    }
    // Programs 90..127 in bank 1: nothing. In bank 0 the new presets by their numbers, told to the host as New Patch, Patch left at U90 - in a
    // project 931 stands in for them (CheckNewPrograms) -; an empty number nothing.
    int empty_right = 0, new_right = 0;
    for (int program = kUserPlaces; program < kPrograms; ++program) {
        Reported reported;
        play({{kProgramParameter, 0, program_of(program)}}, &reported);
        empty_right += nothing(reported, kPlaces - 1) ? 1 : 0;
    }
    play({{kBankByCc0, 0, 0.0}}, nullptr);
    for (const int shown : NewNumbers()) {
        Reported reported;
        play({{kProgramParameter, 0, program_of(shown - 1)}}, &reported);
        const bool there = programs::Find(shown) != nullptr;
        new_right += there ? number() == 931 && reported.count == 1 && reported.Last(kNewPatchParameter) == NewPatchOf(shown) : reported.count == 0;
    }
    play({{kNewPatchParameter, 0, 0.0}}, nullptr);  // Follow Patch: U90 again
    // Banks 2, 3, 64 and 127: nothing.
    int other_right = 0;
    for (const int bank : {2, 3, 64, 127}) {
        Reported alone, reported;
        play({{kBankByCc0, 0, bank / 127.0}}, &alone);
        play({{kProgramParameter, 0, program_of(5)}}, &reported);
        other_right += nothing(alone, kPlaces - 1) && nothing(reported, kPlaces - 1) ? 1 : 0;
    }
    // CC32 is not heard: bank 1 with CC32 at 5 is bank 1, bank 0 with CC32 at 1 bank 0.
    Reported low_user, low_factory;
    play({{kBankByCc0, 0, 1.0 / 127.0}, {kBankLowByCc32, 0, 5.0 / 127.0}}, nullptr);
    play({{kProgramParameter, 0, program_of(3)}}, &low_user);
    const bool low_user_right = chose(low_user, kFactoryPlaces + 3);
    play({{kBankByCc0, 0, 0.0}, {kBankLowByCc32, 0, 1.0 / 127.0}}, nullptr);
    play({{kProgramParameter, 0, program_of(3)}}, &low_factory);
    const bool low_unheard = low_user_right && chose(low_factory, place_of_program(3));
    // CC0 and a program in one block, whichever queue comes first: at the same sample the program is in the bank named; a CC0
    // later in the block is for the next program. Two values of CC0 around the program: the one before it.
    std::string block_cases;
    const auto mark = [&](bool right) {
        block_cases += right ? "1" : "0";
        return right;
    };
    Reported together, reversed, later, next, around;
    play({{kBankByCc0, 0, 1.0 / 127.0}, {kProgramParameter, 0, program_of(10)}}, &together);
    mark(chose(together, kFactoryPlaces + 10));
    play({{kProgramParameter, 0, program_of(11)}, {kBankByCc0, 0, 0.0}}, &reversed);
    mark(chose(reversed, place_of_program(11)));
    play({{kProgramParameter, 0, program_of(12)}, {kBankByCc0, 32, 1.0 / 127.0}}, &later);
    mark(chose(later, place_of_program(12)));
    play({{kProgramParameter, 0, program_of(13)}}, &next);
    mark(chose(next, kFactoryPlaces + 13));
    {
        Changes changes;
        changes.Line(kBankByCc0, {{0, 0.0}, {40, 1.0 / 127.0}});
        changes.Line(kProgramParameter, {{20, program_of(14)}});
        run(changes, &around);
    }
    const bool around_right = mark(chose(around, place_of_program(14)));
    const bool same_block = block_cases == "11111" && around_right;
    // The same program again: nothing. The bank after `around` is 1: program 14 there is U15, a change.
    Reported again, other_bank;
    play({{kBankByCc0, 0, 0.0}, {kProgramParameter, 0, program_of(14)}}, &again);
    const bool again_quiet = nothing(again, place_of_program(14));
    play({{kBankByCc0, 0, 1.0 / 127.0}, {kProgramParameter, 0, program_of(14)}}, &other_bank);
    const bool same_quiet = again_quiet && chose(other_bank, kFactoryPlaces + 14);
    plugin.Stop();
    Report(played && of_the_original == 87 && factory_right == 87 && user_right == kUserPlaces && bank_quiet && empty_right == kPrograms - kUserPlaces
               && new_right == kNewPrograms && other_right == 4,
           "M11 programs in bank 0 (CC0 = 0, as at first): the original's 87 presets of the list by its numbers, Blank by 127 (%d/%d); "
           "CC0 = 1 alone chooses nothing (%d), then programs 0..89: U1..U90 (%d/90); each told to the host as Patch with the "
           "block; programs 90..127 in bank 1: nothing (%d/38), in bank 0 the new ones' 81 and 87..126, told as New Patch (%d/41); banks 2, 3, 64 and 127: "
           "nothing chosen, nothing told (%d/4)",
           factory_right, of_the_original, bank_quiet, user_right, empty_right, new_right, other_right);
    Report(played && low_unheard && same_block && same_quiet,
           "M11 CC32 heard by nothing: bank 1 with CC32 = 5 gives U4, bank 0 with CC32 = 1 the factory's 4th (%d); CC0 and a program "
           "in one block, either queue first: the program in the bank named, a CC0 later in the block for the next program, of "
           "two CC0s the one before the program (%d: %s); the same program again nothing, in the other bank a change (%d, %d)",
           low_unheard, same_block, block_cases.c_str(), again_quiet, same_quiet);
    const bool not_edits = handler.dirty == 0 && handler.performed == 0 && handler.begun == 0 && FileBytes(paths.bank) == bank_before;
    Report(not_edits, "M11 presets chosen by a program change: the project not marked changed (%d), no edit told the host (%d), the "
           "bank as it was", handler.dirty, handler.performed);
    plugin.Free();

    // The sound: a program change while 011's echoes ring plays the bits of Patch's automation to the same place, at the same
    // block - the factory's 431 in bank 0, U3 in bank 1.
    const int holdsworth = PlaceOfName("011");
    const int factory_place = PlaceOfName("431");
    int factory_program = -1;
    for (int program = 0; program < kFactoryPlaces; ++program) {
        factory_program = place_of_program(program) == factory_place ? program : factory_program;
    }
    const auto render = [&](bool by_program, int place, int bank, int program) {
        constexpr int kBlocks = 188;                // about a second in blocks of 256
        Stereo out;
        out.Resize(kBlocks * 256);
        Instance one;
        if (!one.Make(module, host, nullptr) || !one.Start(48000.0)) {
            one.Free();
            return out;
        }
        float in[256], l[256], r[256];
        for (int block = 0; block < kBlocks; ++block) {
            Changes changes;
            if (block == 0) changes.Set(holdsworth);
            if (block == 40 && !by_program) changes.Set(place);
            if (block == 40 && by_program) {
                changes.Add(kBankByCc0, bank / 127.0);
                changes.Add(kProgramParameter, program_of(program));
            }
            for (int n = 0; n < 256; ++n) {
                in[n] = block >= 2 && block < 6 ? 0.3f * static_cast<float>(std::sin((block * 256 + n) * 0.05)) : 0.0f;
            }
            one.Play(in, in, l, r, 256, &changes);
            std::memcpy(out.left.data() + block * 256, l, sizeof(l));
            std::memcpy(out.right.data() + block * 256, r, sizeof(r));
        }
        one.Stop();
        one.Free();
        return out;
    };
    const Stereo by_patch = render(false, factory_place, 0, 0);
    const Difference factory_apart = Compare(by_patch, render(true, factory_place, 0, factory_program));
    const Difference user_apart = Compare(render(false, kFactoryPlaces + 2, 0, 0), render(true, kFactoryPlaces + 2, 1, 2));
    const Difference unchanged = Compare(by_patch, render(false, holdsworth, 0, 0));
    Report(Peak(by_patch) > 0.0f && factory_program >= 0 && factory_apart.samples == 0 && user_apart.samples == 0 && unchanged.samples > 0,
           "M11 011's echoes ringing, a program change to 431 (program %d, bank 0) plays the bits of Patch's automation to it (%zu "
           "apart), program 2 in bank 1 those of Patch to U3 (%zu apart); staying on 011 sounds otherwise (%zu apart)",
           factory_program, factory_apart.samples, user_apart.samples, unchanged.samples);
}

// ---- checks: the new presets (0.8, the author's decision 27, his answer to the design of 24.12.2026 and decision 29) -----------
// Patch stays as it was - 180 steps, the same values. A second parameter, "New Patch" (18), has 42: "Follow Patch", then the new presets'
// numbers in the list, 82 and 88 .. 127. What plays is a function of the two and of nothing else: Follow Patch - the preset of Patch; a program
// - that program, Patch being remembered meanwhile and heard again with Follow Patch. No event wins over another, so that a
// song sounds the same from wherever it is started, looped or exported. A preset chosen in the window or by MIDI sets
// both: a program its own parameter, any other preset Patch and Follow Patch.
// A project keeps such a preset by a number every version knows, with the whole patch as its edit, and the true numbers
// behind the settings, where 0.7 and before never read: "NP01", its length, the number that stands in, the preset that
// plays, Patch's, the other side's of Compare, Morph's ends' - 0 where that is none of the new -, then the edits that
// are the new presets' own, and the stand-in's.

/// A host asks what every parameter is. That it does, or does not, may change nothing (R-39, CheckChoiceSides).
void KnowParameters(Instance& plugin) {
    const int count = plugin.controller->lpVtbl->getParameterCount(plugin.controller);
    for (int index = 0; index < count; ++index) {
        Steinberg_Vst_ParameterInfo info = {};
        plugin.controller->lpVtbl->getParameterInfo(plugin.controller, index, &info);
    }
}

void CheckNewPrograms(Module& module, HostContext& host, const Paths& paths) {
    const auto bank_before = FileBytes(paths.bank);
    // The parameter, and the texts.
    int filled = 0;
    std::vector<std::string> names(kPrograms + 1);
    {
        Handler handler;
        Instance plugin;
        if (!plugin.Make(module, host, &handler) || !plugin.Start(48000.0)) {
            Report(false, "NP the plug-in starts");
            plugin.Free();
            return;
        }
        Steinberg_Vst_IEditController* controller = plugin.controller;
        Steinberg_Vst_ParameterInfo info = {}, patch = {};
        const int count = controller->lpVtbl->getParameterCount(controller);
        controller->lpVtbl->getParameterInfo(controller, 0, &patch);
        const bool there = count == kParameters + kMidiParameters && controller->lpVtbl->getParameterInfo(controller, count - 1, &info) == Steinberg_kResultOk;
        const bool described = there && info.id == kNewPatchParameter && Narrow(info.title) == "New Patch" && info.stepCount == kNewPrograms
            && info.defaultNormalizedValue == 0.0 && info.unitId == Steinberg_Vst_kRootUnitId
            && info.flags == (Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate | Steinberg_Vst_ParameterInfo_ParameterFlags_kIsList);
        const bool patch_kept = patch.id == kPatchParameter && patch.stepCount == kPlaces - 1 && Narrow(patch.title) == "Patch";
        Report(described && patch_kept, "NP \"%s\", ID %u of %d parameters, the last: automated, a list of %d steps, 0 at first (%d); Patch with its %d steps (%d)",
               Narrow(info.title).c_str(), static_cast<unsigned>(info.id), count, static_cast<int>(info.stepCount), described, static_cast<int>(patch.stepCount), patch_kept);
        const auto text_of = [&](Steinberg_Vst_ParamID id, double value) {
            Steinberg_Vst_String128 text = {};
            controller->lpVtbl->getParamStringByValue(controller, id, value, text);
            return Narrow(text);
        };
        void* object = nullptr;
        controller->lpVtbl->queryInterface(controller, Steinberg_Vst_IUnitInfo_iid, &object);
        auto* units = static_cast<Steinberg_Vst_IUnitInfo*>(object);
        int alike = 0, back_right = 0, plain_right = 0;
        for (const int program : NewNumbers()) {
            Steinberg_Vst_String128 listed = {};
            if (units != nullptr) units->lpVtbl->getProgramName(units, 1, program - 1, listed);
            const std::string name = Narrow(listed);
            names[static_cast<std::size_t>(program)] = name;
            const std::string number = std::to_string(program) + " ";
            const bool empty = name == number + "(empty)";
            filled += empty ? 0 : 1;
            const double cc = (program - 1) / 127.0;
            alike += name.rfind(number, 0) == 0 && text_of(kNewPatchParameter, NewPatchOf(program)) == name && text_of(kProgramParameter, cc) == name
                && text_of(kFactoryByCc, cc) == (empty ? "None" : name) ? 1 : 0;
            int read = 0;
            for (const std::string& words : {name, std::to_string(program)}) {
                auto wide = Wide(words.c_str());
                double value = -1.0;
                read += controller->lpVtbl->getParamValueByString(controller, kNewPatchParameter, wide.data(), &value) == Steinberg_kResultOk && value == NewPatchOf(program) ? 1 : 0;
                value = -1.0;
                read += controller->lpVtbl->getParamValueByString(controller, kProgramParameter, wide.data(), &value) == Steinberg_kResultOk
                    && static_cast<int>(std::lround(value * 127.0)) == program - 1 ? 1 : 0;
            }
            back_right += read == 4 ? 1 : 0;
            plain_right += controller->lpVtbl->normalizedParamToPlain(controller, kNewPatchParameter, NewPatchOf(program)) == NewStepOf(program)
                && controller->lpVtbl->plainParamToNormalized(controller, kNewPatchParameter, NewStepOf(program)) == NewPatchOf(program) ? 1 : 0;
        }
        if (units != nullptr) units->lpVtbl->release(units);
        auto follow = Wide("follow patch"), old_name = Wide("45"), new_name = Wide("91"), blank = Wide("128"), left_out = Wide("Loop Sampling 1");
        double value = -1.0, refused = -1.0;
        const bool follows = text_of(kNewPatchParameter, 0.0) == "Follow Patch"
            && controller->lpVtbl->getParamValueByString(controller, kNewPatchParameter, follow.data(), &value) == Steinberg_kResultOk && value == 0.0
            && controller->lpVtbl->getParamValueByString(controller, kNewPatchParameter, old_name.data(), &refused) != Steinberg_kResultOk
            && controller->lpVtbl->getParamValueByString(controller, kNewPatchParameter, blank.data(), &refused) != Steinberg_kResultOk
            && controller->lpVtbl->getParamValueByString(controller, kProgramParameter, left_out.data(), &refused) != Steinberg_kResultOk
            && controller->lpVtbl->getParamValueByString(controller, kFactoryByCc, left_out.data(), &refused) != Steinberg_kResultOk
            && controller->lpVtbl->getParamValueByString(controller, kPatchParameter, new_name.data(), &refused) != Steinberg_kResultOk;
        // Blank is a program by its new number, and CC70's too: 127.
        double by_program = -1.0, by_cc = -1.0;
        const bool blank_there = controller->lpVtbl->getParamValueByString(controller, kProgramParameter, blank.data(), &by_program) == Steinberg_kResultOk && by_program == 1.0
            && controller->lpVtbl->getParamValueByString(controller, kFactoryByCc, blank.data(), &by_cc) == Steinberg_kResultOk && by_cc == 1.0;
        Report(filled > 0 && alike == kNewPrograms && back_right == kNewPrograms && plain_right == kNewPrograms && follows && blank_there,
               "NP the numbers 82 and 88..127, %d of them presets: the program list, Program, CC70's and the parameter's text name them alike (%d/41), read back (%d/41), "
               "plain values 1..41 (%d/41); 0 is \"Follow Patch\", 45 and 128 no values of it, 91 none of Patch, Loop Sampling no program (%d); 128 is Blank's (%d)", filled, alike,
               back_right, plain_right, follows, blank_there);
        plugin.Stop();
        plugin.Free();
    }
    const auto present = PresentPrograms();
    Report(filled == static_cast<int>(present.size()) && filled >= 2, "NP the plug-in has the presets of the table, %d of %zu, the ones the checks choose from", filled, present.size());
    if (filled != static_cast<int>(present.size()) || filled < 2) return;
    const int first = present.front(), middle = present[present.size() / 2], last = present.back();
    const auto is_preset = [&](int program) { return names[static_cast<std::size_t>(program)].find("(empty)") == std::string::npos; };
    const auto playing_of = [&](int patch_place, int program) {
        return program != 0 && is_preset(program) ? 2000 + program : NumberOf(patch_place);
    };
    float silence[4096] = {}, left[4096], right[4096];

    // The rule: 3000 moves of the two by the host, one or both in a block, either queue first, to any value; and after each the
    // state, and the controller told the same in either order, say the preset of the two values.
    {
        Instance plugin;
        plugin.Make(module, host, nullptr);
        KnowParameters(plugin);
        plugin.Start(48000.0);
        std::uint32_t seed = 20261224u;
        const auto draw = [&](int below) {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<int>((seed >> 8) % static_cast<std::uint32_t>(below));
        };
        int place = 0, program = 0, right_after = 0, remembered = 0, shown = 0, untagged = 0;
        constexpr int kMoves = 3000;
        for (int move = 0; move < kMoves; ++move) {
            const int which = draw(3);              // Patch, the other, both
            const bool patch_first = draw(2) == 0;
            if (which != 1) place = draw(kPlaces);
            if (which != 0) program = draw(3) == 0 ? 0 : NewNumbers()[static_cast<std::size_t>(draw(kNewPrograms))];
            Changes changes;
            if (which != 1 && patch_first) changes.Set(place);
            if (which != 0) changes.Add(kNewPatchParameter, NewPatchOf(program));
            if (which != 1 && !patch_first) changes.Set(place);
            Reported reported;
            plugin.Play(silence, silence, left, right, 64, &changes, nullptr, nullptr, false, nullptr, &reported);
            if (which != 1) plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kPatchParameter, NormalizedOf(place));
            if (which != 0) plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kNewPatchParameter, NewPatchOf(program));
            const Presets kept = PresetsIn(plugin.State());
            const int expected = playing_of(place, program);
            right_after += kept.Playing() == expected && reported.count == 0 ? 1 : 0;
            remembered += kept.Patch() == NumberOf(place) ? 1 : 0;
            untagged += kept.tagged == (program != 0) ? 1 : 0;
            shown += plugin.controller->lpVtbl->getParamNormalized(plugin.controller, kPatchParameter) == NormalizedOf(place)
                && plugin.controller->lpVtbl->getParamNormalized(plugin.controller, kNewPatchParameter) == NewPatchOf(program) ? 1 : 0;
        }
        plugin.Stop();
        plugin.Free();
        Report(right_after == kMoves && remembered == kMoves && shown == kMoves && untagged == kMoves,
               "NP the rule, 3000 moves of Patch and New Patch by the host, in any order: what plays is the program, or with Follow Patch the preset of Patch "
               "(%d); Patch remembered meanwhile (%d), both values as the host set them (%d), NP01 only with a program chosen (%d)", right_after, remembered, shown, untagged);
    }

    // Lanes: a song of eight bars. From every bar, looped, offline, in blocks of three sizes, either lane first: the same preset
    // in each bar; and the last bar's sound the same as when the song is played from its start.
    {
        ud::Patch plain = ud::BlankPatch();
        plain.band[0].on = true;
        plain.band[0].time_ms = 90.0f;
        plain.band[0].feedback = 0.0f;
        const auto project = StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{1007, plain}}, 6, 404, {{1007, u"Seven"}});
        const int seven = kFactoryPlaces + 6;
        struct Song {
            std::vector<std::pair<int, int>> patch, program;     // (bar, place) and (bar, program): 0 - Follow Patch
        };
        const Song songs[] = {
            {{{1, 0}, {5, seven}}, {{1, first}, {5, 0}}},                                           // the author's
            {{{1, 44}, {2, 30}, {5, 12}, {7, seven}}, {{1, 0}, {2, first}, {3, 0}, {4, middle}, {6, 0}, {7, last}, {8, 0}}},
            {{{1, seven}}, {{3, first}, {6, 0}}}, {{{2, 44}, {8, seven}}, {}},
        };
        const auto at_bar = [](const std::vector<std::pair<int, int>>& lane, int bar, int before) {
            for (const auto& point : lane) before = point.first <= bar ? point.second : before;
            return before;
        };
        constexpr int kBar = 12000;
        // Bars `from`..8, or with `loop` 5..8 once more after them; a click in the middle of the last bar - a preset that comes on its
        // first beat is there by then. The bars where another preset plays than the two lanes say, and the last bar's sound.
        const auto play = [&](const Song& song, int from, bool loop, bool offline, int block, bool program_first, std::vector<int>* wrong) {
            Instance plugin;
            plugin.Make(module, host, nullptr);
            KnowParameters(plugin);
            plugin.RecallState(project);
            plugin.Start(48000.0, 4096);
            std::vector<int> bars;
            for (int bar = from; bar <= 8; ++bar) bars.push_back(bar);
            for (int bar = 5; loop && bar <= 8; ++bar) bars.push_back(bar);
            Stereo last;
            for (std::size_t index = 0; index < bars.size(); ++index) {
                const int bar = bars[index];
                const bool start = index == 0 || bar != bars[index - 1] + 1;                        // the host looks up where the lanes stand
                for (int done = 0; done < kBar;) {
                    const int frames = std::min(block, kBar - done);
                    Changes changes;
                    const auto lane = [&](bool program) {
                        const auto& points = program ? song.program : song.patch;
                        bool here = start;
                        for (const auto& point : points) here = here || point.first == bar;
                        if (done != 0 || points.empty() || !here) return;
                        const int value = at_bar(points, bar, program ? 0 : -1);
                        if (value < 0) return;
                        changes.Add(program ? kNewPatchParameter : kPatchParameter, program ? NewPatchOf(value) : NormalizedOf(value));
                    };
                    lane(program_first);
                    lane(!program_first);
                    const int click = kBar / 2 - done;
                    const bool clicks = index + 1 == bars.size() && click >= 0 && click < frames;
                    if (clicks) silence[click] = 0.5f;
                    plugin.Play(silence, silence, left, right, frames, &changes, nullptr, nullptr, offline);
                    if (clicks) silence[click] = 0.0f;
                    if (index + 1 == bars.size()) {
                        last.left.insert(last.left.end(), left, left + frames);
                        last.right.insert(last.right.end(), right, right + frames);
                    }
                    done += frames;
                }
                const int expected = playing_of(at_bar(song.patch, bar, 0), at_bar(song.program, bar, 0));
                if (PresetsIn(plugin.State()).Playing() != expected && wrong != nullptr) wrong->push_back(bar);
            }
            plugin.Stop();
            plugin.Free();
            return last;
        };
        int runs = 0, same_presets = 0, same_sound = 0;
        for (const Song& song : songs) {
            std::vector<int> wrong;
            const Stereo whole = play(song, 1, false, false, 512, false, &wrong);
            same_presets += wrong.empty() ? 1 : 0;
            same_sound += Peak(whole) > 0.01 ? 1 : 0;
            ++runs;
            for (int from = 1; from <= 8; ++from) {
                for (const int variant : {0, 1, 2, 3}) {
                    wrong.clear();
                    const Stereo part = play(song, from, variant == 1, variant == 2, variant == 3 ? 4096 : variant == 0 ? 64 : 480, from % 2 == 0, &wrong);
                    same_presets += wrong.empty() ? 1 : 0;
                    const Difference apart = Compare(part, whole);
                    same_sound += apart.samples == 0 || apart.largest < 1e-6 ? 1 : 0;
                    ++runs;
                }
            }
        }
        Report(same_presets == runs && same_sound == runs,
               "NP lanes: four songs of eight bars, the author's first - %d in bar 1, U7 and Follow Patch in bar 5 -, started from each bar, looped, offline, in blocks of 64, "
               "480 and 4096, either lane first: every bar its preset (%d/%d), the last bar's sound the song's (%d/%d)", first, same_presets, runs, same_sound, runs);
    }

    // MIDI: a program chooses its preset in bank 0, by CC70 too, and tells the host its own parameter; any other preset Patch, and
    // Follow Patch where a program stood. Empty programs and bank 1 beyond U90 nothing.
    {
        Handler handler;
        Instance plugin;
        plugin.Make(module, host, &handler);
        KnowParameters(plugin);
        plugin.Start(48000.0);
        const auto send = [&](std::initializer_list<std::pair<Steinberg_Vst_ParamID, double>> points, Reported& reported) {
            Changes changes;
            for (const auto& point : points) changes.Add(point.first, point.second);
            plugin.Play(silence, silence, left, right, 64, &changes, nullptr, nullptr, false, nullptr, &reported);
            return PresetsIn(plugin.State());
        };
        int by_program = 0, by_cc = 0, back = 0, nothing = 0, user = 0;
        const int origin = PlaceOfName("611");
        for (const int program : NewNumbers()) {
            for (const bool cc : {false, true}) {
                Reported set_up, chosen, returned;
                send({{kPatchParameter, NormalizedOf(origin)}, {kNewPatchParameter, 0.0}}, set_up);
                const Presets one = send({{cc ? kFactoryByCc : kProgramParameter, (program - 1) / 127.0}}, chosen);
                const bool right_one = is_preset(program)
                    ? one.playing == 2000 + program && one.patch == NumberOf(origin) && chosen.count == 1 && chosen.Last(kNewPatchParameter) == NewPatchOf(program)
                    : one.Playing() == NumberOf(origin) && chosen.count == 0;
                (cc ? by_cc : by_program) += right_one ? 1 : 0;
                // Back by CC70 to the preset Patch has all the while: Follow Patch alone; and to another: both.
                const Presets same = send({{kFactoryByCc, origin / 127.0}}, returned);
                Reported again, other;
                send({{kProgramParameter, (program - 1) / 127.0}}, again);
                const Presets moved = send({{kFactoryByCc, 3 / 127.0}}, other);
                back += same.head == NumberOf(origin) && !same.tagged && moved.head == NumberOf(3) && !moved.tagged
                    && (!is_preset(program) || (returned.count == 1 && returned.Last(kNewPatchParameter) == 0.0 && other.count == 2
                                                && other.Last(kPatchParameter) == NormalizedOf(3) && other.Last(kNewPatchParameter) == 0.0)) ? 1 : 0;
            }
        }
        for (int n = kUserPlaces; n < kPrograms; ++n) {
            Reported bank, none, by_user;
            const Presets quiet = send({{kBankByCc0, 1 / 127.0}, {kProgramParameter, n / 127.0}}, none);
            const Presets still = send({{kUserByCc, n / 127.0}}, by_user);
            send({{kBankByCc0, 0.0}}, bank);
            nothing += quiet.head == NumberOf(3) && still.head == NumberOf(3) && none.count == 0 && by_user.count == 0 ? 1 : 0;
        }
        for (const int slot : {0, 45, 89}) {
            Reported by_lane, by_foot;
            send({{kNewPatchParameter, NewPatchOf(first)}}, by_lane);
            const Presets one = send({{kUserByCc, slot / 127.0}}, by_foot);
            user += one.head == 1001 + slot && !one.tagged && by_foot.Last(kNewPatchParameter) == 0.0 ? 1 : 0;
        }
        // A lane and a program change in one block: the player's foot wins, as with Patch before.
        Reported both;
        const Presets foot = send({{kPatchParameter, NormalizedOf(20)}, {kProgramParameter, (first - 1) / 127.0}, {kNewPatchParameter, 0.0}}, both);
        Reported by_cc_first;
        const Presets toe = send({{kFactoryByCc, (middle - 1) / 127.0}, {kPatchParameter, NormalizedOf(21)}, {kNewPatchParameter, 0.0}}, by_cc_first);
        const bool foot_wins = foot.playing == 2000 + first && foot.patch == NumberOf(20) && toe.playing == 2000 + middle && toe.patch == NumberOf(21);
        plugin.Stop();
        plugin.Free();
        Report(by_program == kNewPrograms && by_cc == kNewPrograms && back == 2 * kNewPrograms && nothing == kPrograms - kUserPlaces && user == 3 && foot_wins && handler.dirty == 0
                   && FileBytes(paths.bank) == bank_before,
               "NP MIDI: programs 81 and 87..126 in bank 0 (%d/41) and the same of CC70 (%d/41) choose 82 and 88..127 and tell the host that parameter alone; a preset of Patch's tells Patch and "
               "Follow Patch, or Follow Patch alone (%d/82); 90..127 of bank 1 and CC71 nothing (%d/38), U1, U46 and U90 by CC71 (%d/3); over lanes in the same block (%d); no edit, the "
               "bank as it was (%d)", by_program, by_cc, back, nothing, user, foot_wins, handler.dirty == 0 && FileBytes(paths.bank) == bank_before);
    }

    // The project: each preset kept and opened again byte for byte, with its name and no star; and it sounds as the same patch in U1.
    {
        const Stereo music = TestSound(48000.0, 1.0);
        int kept = 0, named = 0, stands = 0, same = 0, synced = 0, followed = 0, presets = 0;
        std::string wrong;
        const auto render = [&](const std::vector<unsigned char>& state) {
            Instance plugin;
            Stereo out;
            if (plugin.Make(module, host, nullptr) && plugin.RecallState(state) && plugin.Start(48000.0, 512)) {
                out.Resize(music.size());
                Steinberg_Vst_ProcessContext context = {};
                context.sampleRate = 48000.0;
                context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
                context.tempo = 97.0;
                for (std::size_t at = 0; at < music.size(); at += 512) {
                    const int frames = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                    plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, frames, nullptr, nullptr, &context);
                }
                plugin.Stop();
            }
            plugin.Free();
            return out;
        };
        for (const int program : NewNumbers()) {
            if (!is_preset(program)) continue;
            ++presets;
            Instance plugin;
            plugin.Make(module, host, nullptr);
            KnowParameters(plugin);
            plugin.Start(48000.0);
            Changes changes;
            changes.Set(PlaceOfName("511"));
            changes.Add(kNewPatchParameter, NewPatchOf(program));
            plugin.Play(silence, silence, left, right, 64, &changes);
            const auto state = plugin.State();
            plugin.Stop();
            plugin.Free();
            const Presets one = PresetsIn(state);
            stands += one.whole && one.playing == 2000 + program && one.patch == 511 && one.head == 931 && one.stand_in == 931 && one.main_edits == 1 && one.own.empty()
                && one.stand_in_record.size() == 400 ? 1 : 0;
            Instance again;
            again.Make(module, host, nullptr);
            KnowParameters(again);
            const bool opened = again.RecallState(state);
            Steinberg_Vst_String128 text = {};
            again.controller->lpVtbl->getParamStringByValue(again.controller, kNewPatchParameter,
                                                            again.controller->lpVtbl->getParamNormalized(again.controller, kNewPatchParameter), text);
            named += opened && Narrow(text) == names[static_cast<std::size_t>(program)]
                && again.controller->lpVtbl->getParamNormalized(again.controller, kPatchParameter) == NormalizedOf(PlaceOfName("511")) ? 1 : 0;
            kept += opened && again.State() == state ? 1 : 0;
            // Follow Patch in the project opened again: 511 as the factory has it, nothing of the new preset left.
            again.Start(48000.0);
            Changes follow;
            follow.Add(kNewPatchParameter, 0.0);
            again.Play(silence, silence, left, right, 64, &follow);
            followed += again.State() == StateBytes(511, false, 0, std::vector<ControlBytes>(8)) ? 1 : 0;
            again.Stop();
            again.Free();
            if (one.stand_in_record.size() == 400) {
                for (const bool sync : {false, true}) {
                    auto as_user = StateBytes(1001, false, 0, std::vector<ControlBytes>(8), {{1001, ud::BlankPatch()}}, 6, 404, {{1001, u"Twin"}}, sync);
                    std::copy(one.stand_in_record.begin(), one.stand_in_record.end(), as_user.begin() + 28 + 160 + 8 + 4);
                    auto own = state;
                    own[one.end - 4] = sync ? 1 : 0;
                    const Stereo mine = render(own);
                    const bool equal = Peak(mine) > 0.001 && Compare(mine, render(as_user)).samples == 0;
                    (sync ? synced : same) += equal ? 1 : 0;
                    if (!equal) wrong += " " + std::to_string(program) + (sync ? " synced" : "");
                }
            }
        }
        Report(kept == presets && named == presets && stands == presets && followed == presets,
               "NP a project with each: 931 stands in with the whole patch, NP01 has 20nn and Patch's 511 (%d/%d); opened again its name, Patch (%d) and bytes (%d); Follow Patch then "
               "leaves 511 as the factory has it (%d)", stands, presets, named, kept, followed);
        Report(same == presets && synced == presets, "NP each sounds as the same patch in U1, to the bit: %d/%d without Host sync, %d/%d with it at the host's 97%s%s", same, presets,
               synced, presets, wrong.empty() ? "" : " - not:", wrong.c_str());
    }
}

// ---- checks: the two sides of the choice (the review of def1169..1e712f4, 24.12.2026: R-38 .. R-41, R-43, R-45) -----------------
// The processor has Patch and New Patch, the controller - the window's side - has them too, and nobody says when a host tells
// the one and when the other. What plays, what is kept and what is shown have to come to the same pair, and only the two values
// decide it: not what the host has asked before, nor in which order it speaks to the two sides.

/// The pair as the processor keeps it and as the controller shows it.
struct Sides {
    int kept_patch = 0, kept_program = 0, shown_patch = 0, shown_program = 0, playing = 0;
    bool Agree() const { return kept_patch == shown_patch && kept_program == shown_program; }
};
Sides SidesOf(Instance& plugin) {
    const auto shown = [&](Steinberg_Vst_ParamID id, int steps) {
        return static_cast<int>(std::lround(plugin.controller->lpVtbl->getParamNormalized(plugin.controller, id) * steps));
    };
    const Presets kept = PresetsIn(plugin.State());
    Sides sides;
    sides.playing = kept.Playing();
    sides.kept_patch = kept.Patch();
    sides.kept_program = kept.playing != 0 ? kept.playing - 2000 : 0;
    sides.shown_patch = NumberOf(shown(kPatchParameter, kPlaces - 1));
    const int step = shown(kNewPatchParameter, kNewPrograms);
    sides.shown_program = step == 0 ? 0 : NewNumbers()[static_cast<std::size_t>(step - 1)];
    return sides;
}

void CheckChoiceSides(Module& module, HostContext& host) {
    const auto present = PresentPrograms();
    if (!EnoughPrograms(present, 3, "R-38 .. R-45")) return;
    const int first = present.front(), second = present[present.size() / 2], last = present.back();
    float silence[4096] = {}, left[4096], right[4096];
    const auto project = [&](int step, int program) {
        Instance plugin;
        plugin.Make(module, host, nullptr);
        plugin.Start(48000.0);
        Changes changes;
        changes.Set(step);
        changes.Add(kNewPatchParameter, NewPatchOf(program));
        plugin.Play(silence, silence, left, right, 64, &changes);
        const auto state = plugin.State();
        plugin.Stop();
        plugin.Free();
        return state;
    };
    const auto tail = [&](Instance& plugin, bool offline) {
        const Stereo music = TestSound(48000.0, 1.0);
        Stereo out;
        out.Resize(music.size());
        for (std::size_t at = 0; at < music.size(); at += 512) {
            const int frames = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
            plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, frames, nullptr, nullptr, nullptr, offline);
        }
        return out;
    };

    // R-39: what a host has asked the plug-in says nothing about what plays. One project, one lane; a host that asks what every parameter
    // is, one that asks of Patch alone, one that asks nothing - it knows them from another instance -, one that reads their values.
    {
        const auto state = project(0, first);
        int same = 0, runs = 0;
        std::string found;
        for (const bool offline : {false, true}) {
            Stereo asked;
            for (int habit = 0; habit < 5; ++habit) {
                Handler handler;
                Instance plugin;
                plugin.Make(module, host, habit == 4 ? &handler : nullptr);
                Steinberg_Vst_ParameterInfo info = {};
                if (habit == 0) KnowParameters(plugin);
                if (habit == 1) plugin.controller->lpVtbl->getParameterInfo(plugin.controller, 0, &info);
                plugin.RecallState(state);
                if (habit == 3) plugin.controller->lpVtbl->getParamNormalized(plugin.controller, kNewPatchParameter);
                plugin.Start(48000.0);
                Changes lane;
                lane.Set(44);
                Steinberg_Vst_ProcessContext rolling = {};
                rolling.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
                plugin.Play(silence, silence, left, right, 64, &lane, nullptr, &rolling, offline);
                plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kPatchParameter, NormalizedOf(44));
                const Sides sides = SidesOf(plugin);
                const Stereo sound = tail(plugin, offline);
                if (habit == 0) asked = sound;
                ++runs;
                same += sides.playing == 2000 + first && sides.kept_patch == NumberOf(44) && sides.Agree() && Peak(sound) > 0.001 && Compare(asked, sound).samples == 0 ? 1 : 0;
                found += " " + std::to_string(sides.playing);
                plugin.Stop();
                plugin.Free();
            }
        }
        Report(same == runs, "R-39 %d under a lane of Patch in a host that has asked for every parameter, for Patch alone, for none, that only reads its value, and that has a handler "
               "for its edits and asks nothing, in real time and offline: the program plays, Patch is remembered, the same bits (%d/%d) -%s", first, same, runs, found.c_str());
    }

    // R-38: hosts of every habit - the controller told before the block, after it or some blocks late, what the plug-in reports passed on to
    // it or not -, lanes of both parameters and MIDI in any order, the editor closed. Once all is said, both sides have one pair: the
    // one these events come to.
    {
        std::uint32_t seed = 20261226u;
        const auto draw = [&](int below) {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<int>((seed >> 8) % static_cast<std::uint32_t>(below));
        };
        constexpr int kHosts = 600, kBlocks = 24;
        int agree = 0, right_pair = 0;
        std::string wrong;
        for (int one = 0; one < kHosts; ++one) {
            const bool passes_on = draw(2) == 0, before_the_block = draw(2) == 0;
            const int late = draw(4);               // blocks a value takes to the controller
            Instance plugin;
            plugin.Make(module, host, nullptr);
            plugin.RecallState(project(0, 0));
            plugin.Start(48000.0);
            struct Said {
                int due;
                Steinberg_Vst_ParamID id;
                double value;
            };
            std::vector<Said> to_controller;
            const auto tell = [&](int block, bool all) {
                for (std::size_t at = 0; at < to_controller.size();) {
                    if (!all && to_controller[at].due > block) {
                        ++at;
                        continue;
                    }
                    plugin.controller->lpVtbl->setParamNormalized(plugin.controller, to_controller[at].id, to_controller[at].value);
                    to_controller.erase(to_controller.begin() + static_cast<std::ptrdiff_t>(at));
                }
            };
            int patch = 0, program = 0;             // what the events come to: the lanes of a block, then its CC70
            for (int block = 0; block < kBlocks; ++block) {
                Changes changes;
                const int what = draw(6);
                if (what == 1 || what == 3) {
                    patch = draw(kPlaces);
                    changes.Set(patch);
                    to_controller.push_back({block + late, kPatchParameter, NormalizedOf(patch)});
                }
                if (what == 2 || what == 3) {
                    program = draw(3) == 0 ? 0 : present[static_cast<std::size_t>(draw(static_cast<int>(present.size())))];
                    changes.Add(kNewPatchParameter, NewPatchOf(program));
                    to_controller.push_back({block + late, kNewPatchParameter, NewPatchOf(program)});
                }
                if (what >= 3 && what <= 4) {
                    const bool of_patch = draw(2) == 0;
                    int number = present[static_cast<std::size_t>(draw(static_cast<int>(present.size())))], place = -1;
                    while (of_patch && (place < 0 || NumberShown(place) == 0)) place = draw(kFactoryPlaces);
                    if (of_patch) number = NumberShown(place);
                    changes.Add(kFactoryByCc, (number - 1) / 127.0);
                    if (!of_patch) {
                        program = number;
                    } else {
                        patch = place;
                        program = 0;
                    }
                }
                if (before_the_block) tell(block, false);
                Reported reported;
                plugin.Play(silence, silence, left, right, 64, &changes, nullptr, nullptr, false, nullptr, &reported);
                for (const Steinberg_Vst_ParamID id : {kPatchParameter, kNewPatchParameter}) {
                    if (passes_on && reported.Last(id) >= 0.0) to_controller.push_back({block + late, id, reported.Last(id)});
                }
                if (!before_the_block) tell(block, false);
            }
            tell(kBlocks, true);
            const Sides sides = SidesOf(plugin);
            agree += sides.Agree() ? 1 : 0;
            const bool good = sides.kept_patch == NumberOf(patch) && sides.kept_program == program;
            right_pair += good ? 1 : 0;
            if (!sides.Agree() && wrong.size() < 200) {
                wrong += " [" + std::string(passes_on ? "passes on" : "keeps") + ", " + std::to_string(late) + " late: kept " + std::to_string(sides.kept_patch) + "/"
                    + std::to_string(sides.kept_program) + ", shown " + std::to_string(sides.shown_patch) + "/" + std::to_string(sides.shown_program) + "]";
            }
            plugin.Stop();
            plugin.Free();
        }
        Report(agree == kHosts && right_pair == kHosts, "R-38 %d hosts with lanes and MIDI in any order, the controller told early or late, the editor closed: the project keeps the pair "
               "these come to (%d), the controller shows it (%d)%s", kHosts, right_pair, agree, wrong.c_str());
    }

    // R-41: CC70's parameter by plain values: every CC there and back, and the place between that is none.
    {
        Instance plugin;
        plugin.Make(module, host, nullptr);
        plugin.Start(48000.0);
        auto* controller = plugin.controller;
        const auto back = [&](double value) {
            return controller->lpVtbl->plainParamToNormalized(controller, kFactoryByCc, controller->lpVtbl->normalizedParamToPlain(controller, kFactoryByCc, value));
        };
        int there = 0, quiet = 0;
        for (int n = 0; n <= 127; ++n) {
            there += controller->lpVtbl->normalizedParamToPlain(controller, kFactoryByCc, n / 127.0) == n && back(n / 127.0) == n / 127.0 ? 1 : 0;
        }
        const double none = controller->lpVtbl->getParamNormalized(controller, kFactoryByCc);
        const std::vector<double> ways = {none, back(none), static_cast<double>(static_cast<float>(none)), std::round(none * 1000.0) / 1000.0, std::round(none * 100.0) / 100.0,
                                          static_cast<double>(static_cast<float>(static_cast<float>(none) * 127.0f) / 127.0f)};
        for (const double value : ways) {
            Changes changes;
            changes.Add(kFactoryByCc, value);
            plugin.Play(silence, silence, left, right, 64, &changes);
            quiet += PresetsIn(plugin.State()).Playing() == NumberOf(0) ? 1 : 0;
        }
        plugin.Stop();
        plugin.Free();
        Report(there == 128 && back(none) == none && quiet == static_cast<int>(ways.size()),
               "R-41 CC70's parameter: 0..127 to plain values and back (%d/128); what it stands at first, %.4f, comes back too (%d), and handed over as it is, by its plain value, in "
               "float or rounded to two or three places chooses nothing (%d/%zu)", there, none, back(none) == none, quiet, ways.size());
    }

    // R-45: what the host is told is what the block has come to.
    {
        Instance plugin;
        plugin.Make(module, host, nullptr);
        plugin.RecallState(project(0, first));
        plugin.Start(48000.0);
        const auto send = [&](std::initializer_list<std::pair<Steinberg_Vst_ParamID, double>> points, Reported& reported) {
            Changes changes;
            for (const auto& point : points) changes.Add(point.first, point.second);
            plugin.Play(silence, silence, left, right, 64, &changes, nullptr, nullptr, false, nullptr, &reported);
        };
        Reported same, both, old;
        send({{kFactoryByCc, (second - 1) / 127.0}, {kProgramParameter, (first - 1) / 127.0}}, same);
        const Sides stayed = SidesOf(plugin);
        send({{kFactoryByCc, 7 / 127.0}, {kProgramParameter, (last - 1) / 127.0}}, both);
        const Sides moved = SidesOf(plugin);
        send({{kFactoryByCc, (first - 1) / 127.0}, {kProgramParameter, 9 / 127.0}}, old);
        const Sides settled = SidesOf(plugin);
        plugin.Stop();
        plugin.Free();
        const bool quiet = same.count == 0 && stayed.playing == 2000 + first;
        const bool told = both.count == 2 && both.Last(kPatchParameter) == NormalizedOf(7) && both.Last(kNewPatchParameter) == NewPatchOf(last) && moved.playing == 2000 + last;
        const bool back = old.count == 2 && old.Last(kPatchParameter) == NormalizedOf(PlaceShownAt(10)) && old.Last(kNewPatchParameter) == 0.0
            && settled.kept_program == 0;
        Report(quiet && told && back, "R-45 CC70 and a program change in one block: away from %d and back again tells the host nothing (%d told, %d); %d over preset 8 both parameters (%d), a "
               "preset of Patch's at the end both, too (%d)", first, same.count, quiet, last, told, back);
    }

    // R-40: a lane's point plays from the start of the block it lies in - as Patch's always have -: the same bits as with the point put
    // there, other bits than with it a block later; and to the sample where the host begins a block at it. A sound that goes on all the while.
    {
        const auto state = project(0, first);
        constexpr int kPoint = 96034, kLength = 120000;
        std::vector<float> signal(kLength);
        for (int at = 0; at < kLength; ++at) signal[static_cast<std::size_t>(at)] = static_cast<float>(0.24 * std::sin(at * 0.057) + 0.18 * std::sin(at * 0.102));
        enum class Points { None, There, AtTheStart, ABlockLater };
        const auto play = [&](int block, Points points, bool split = false, bool program_first = false, bool offline = false) {
            Instance plugin;
            plugin.Make(module, host, nullptr);
            plugin.RecallState(state);
            plugin.Start(48000.0, 4096);
            Stereo out;
            out.Resize(kLength);
            const int start = kPoint / block * block;
            const int point = points == Points::AtTheStart ? start : points == Points::ABlockLater ? start + block : kPoint;
            for (int at = 0; at < kLength;) {
                int frames = std::min(block, kLength - at);
                if (split && at < kPoint && kPoint < at + frames) frames = kPoint - at;
                Changes changes;
                if (points != Points::None && point >= at && point < at + frames) {
                    if (program_first) changes.Line(kNewPatchParameter, {{point - at, 0.0}});
                    changes.Line(kPatchParameter, {{point - at, NormalizedOf(44)}});
                    if (!program_first) changes.Line(kNewPatchParameter, {{point - at, 0.0}});
                }
                Steinberg_Vst_ProcessContext context = {};
                context.sampleRate = 48000.0;
                context.projectTimeSamples = at;
                context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
                plugin.Play(signal.data() + at, signal.data() + at, out.left.data() + at, out.right.data() + at, frames, &changes, nullptr, &context, offline);
                at += frames;
            }
            const bool arrived = PresetsIn(plugin.State()).Playing() == (points != Points::None ? NumberOf(44) : 2000 + first);
            plugin.Stop();
            plugin.Free();
            return std::pair<Stereo, bool>{out, arrived};
        };
        const auto first_apart = [&](const Stereo& one, const Stereo& other) {
            for (int at = 0; at < kLength; ++at) {
                const auto place = static_cast<std::size_t>(at);
                if (one.left[place] != other.left[place] || one.right[place] != other.right[place]) return at;
            }
            return kLength;
        };
        int blocks = 0, at_start = 0, told_apart = 0, exact = 0, alike = 0;
        std::string at_words;
        Stereo exact_sound;
        for (const int block : {64, 128, 480, 1024, 4096}) {
            const Stereo still = play(block, Points::None).first;
            const auto live = play(block, Points::There);
            const auto split = play(block, Points::There, true, true, true);
            const int from = first_apart(live.first, still), split_from = first_apart(split.first, still);
            if (exact_sound.size() == 0) exact_sound = split.first;
            ++blocks;
            at_start += live.second && from >= kPoint / block * block && Compare(live.first, play(block, Points::AtTheStart).first).samples == 0 ? 1 : 0;
            told_apart += Compare(live.first, play(block, Points::ABlockLater).first).samples > 0 && Compare(live.first, still).samples > 0 ? 1 : 0;
            exact += split.second && split_from >= kPoint && Compare(split.first, exact_sound).samples == 0 ? 1 : 0;
            alike += Compare(play(block, Points::There, false, true, true).first, live.first).samples == 0 ? 1 : 0;
            at_words += " " + std::to_string(block) + ":" + std::to_string(from - kPoint);
        }
        Report(blocks == at_start && blocks == told_apart && blocks == exact && blocks == alike, "R-40 from %d to Patch 45 and Follow Patch at sample %d, inside a block, under a steady "
               "sound: the bits of the points put at the block's start (%d/%d, first heard, by block:%s samples from the point), not those of a block later (%d); where the host begins a block "
               "there, to the sample and the same bits (%d); offline with the lanes the other way round the same (%d)", first, kPoint, at_start, blocks, at_words.c_str(), told_apart, exact, alike);
    }

    // R-51: a day of lanes with nobody looking. However many values the processor has heard - here as many as once made two of them pass for the same time
    // -, the controller comes to what plays, at the latest with a second of sound.
    {
        Instance plugin;
        plugin.Make(module, host, nullptr);
        plugin.Start(48000.0);
        Changes changes;
        changes.Add(kNewPatchParameter, NewPatchOf(first));
        Steinberg_Vst_ProcessData data = {};
        data.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        data.inputParameterChanges = changes.AsChanges();
        for (std::uint32_t turn = 0; turn < 1u << 25; ++turn) {
            changes.queues[0].values[0] = NewPatchOf((turn & 1u) != 0 ? second : first);
            plugin.processor->lpVtbl->process(plugin.processor, &data);
        }
        for (int block = 0; block < 110; ++block) plugin.Play(silence, silence, left, right, 512);
        const Sides sides = SidesOf(plugin);
        plugin.Stop();
        plugin.Free();
        Report(sides.playing == 2000 + second && sides.Agree(), "R-51 New Patch moved %u times and nobody looking, then a second of sound: %d plays, the controller shows it (%d)", 1u << 25,
               sides.playing - 2000, sides.shown_program);
    }

    // R-38 again: a host that tells the controller where its lanes stand with every block, seconds long. A program MIDI chose meanwhile is what plays, and
    // what is shown all the while. And of a lane's two values in one block the first, told the controller late, is an old one.
    {
        Instance plugin;
        plugin.Make(module, host, nullptr);
        plugin.Start(48000.0);
        const auto say = [&](Steinberg_Vst_ParamID id, double value) { plugin.controller->lpVtbl->setParamNormalized(plugin.controller, id, value); };
        const auto block = [&](Steinberg_Vst_ParamID id, const std::vector<std::pair<Steinberg_int32, double>>& points) {
            Changes changes;
            changes.Line(id, points);
            plugin.Play(silence, silence, left, right, 512, &changes);
        };
        int steady = 0, blocks = 0;
        const auto stand = [&](int patch, int program) {
            for (int turn = 0; turn < 300; ++turn) {
                say(kPatchParameter, NormalizedOf(44));
                say(kNewPatchParameter, 0.0);
                const Sides sides = SidesOf(plugin);
                ++blocks;
                steady += sides.Agree() && sides.shown_patch == patch && sides.shown_program == program ? 1 : 0;
                plugin.Play(silence, silence, left, right, 512);
            }
        };
        block(kPatchParameter, {{0, NormalizedOf(44)}});
        stand(NumberOf(44), 0);
        block(kFactoryByCc, {{0, (first - 1) / 127.0}});
        stand(NumberOf(44), first);
        block(kFactoryByCc, {{0, 5 / 127.0}});
        stand(NumberOf(5), 0);
        block(kPatchParameter, {{3, NormalizedOf(20)}, {47, NormalizedOf(30)}});
        say(kPatchParameter, NormalizedOf(20));
        const Sides sides = SidesOf(plugin);
        plugin.Stop();
        plugin.Free();
        Report(blocks == 900 && steady == blocks && sides.Agree() && sides.shown_patch == NumberOf(30),
               "R-38 a host that says with every block, for 3 s at a time, that its lanes are at Patch 45 and Follow Patch: 45 is shown, then %d and 6, as MIDI chose them (%d/%d blocks); of a "
               "lane's 21 and 31 in one block the controller is told 21, late: %s", first, steady, blocks, sides.Agree() ? "31 stays" : "21 is shown");
    }
}

// ---- checks: MIDI's commands within a block (R-47, the review of b98a90d, 24.12.2026) -------------------------------------------
// A block brings MIDI's commands with their samples, a queue for each parameter, the queues in any order. What they choose is what they
// come to one after the other - the program, and the preset of Patch under it -, as it would be in blocks of one sample. At the same
// sample CC0 is first, then CC70, CC71 and the program change. The lanes of the block come before all of them.

struct MidiCommand {
    Steinberg_Vst_ParamID id;
    int at, value;
};
constexpr Steinberg_Vst_ParamID kMidiByRank[4] = {kBankByCc0, kFactoryByCc, kUserByCc, kProgramParameter};
int RankOf(const MidiCommand& command) { return static_cast<int>(std::find(std::begin(kMidiByRank), std::end(kMidiByRank), command.id) - std::begin(kMidiByRank)); }

/// The pair the commands come to from `step` and `program`, worked out here apart from the plug-in.
struct MidiPair {
    int step = 0, program = 0, bank = 0;
    void Hear(const MidiCommand& command) {
        const int value = command.value;
        const auto old_one = [&](int place) {
            step = place;
            program = 0;
        };
        const auto of_the_list = [&](int number) {
            if (PlaceShownAt(number) >= 0) old_one(PlaceShownAt(number));
            else if (programs::Find(number) != nullptr) program = number;
        };
        if (command.id == kBankByCc0) {
            bank = value;
        } else if (command.id == kFactoryByCc) {
            of_the_list(value + 1);
        } else if (command.id == kUserByCc) {
            if (value < kUserPlaces) old_one(kFactoryPlaces + value);
        } else if (bank == 0) {
            of_the_list(value + 1);
        } else if (bank == 1 && value < kUserPlaces) {
            old_one(kFactoryPlaces + value);
        }
    }
};

void CheckMidiOrder(Module& module, HostContext& host) {
    const auto present = PresentPrograms();
    if (!EnoughPrograms(present, 2, "R-47")) return;
    constexpr int kFrames = 256;
    float silence[kFrames] = {}, left[kFrames], right[kFrames];
    Instance plugin;
    plugin.Make(module, host, nullptr);
    plugin.Start(48000.0);
    struct Heard {
        Sides sides;
        std::vector<unsigned char> state;
        Reported told;                              // by the first block
    };
    // The commands in blocks that begin at `cuts`, the parameters' queues in the order `order`, from Patch at `from` and Follow Patch or a program.
    const auto play = [&](const std::vector<MidiCommand>& commands, const MidiPair& from, const std::vector<int>& cuts, const std::array<int, 4>& order, bool offline, Heard& heard) {
        Changes start;
        start.Set(from.step);
        start.Add(kNewPatchParameter, NewPatchOf(from.program));
        start.Add(kBankByCc0, 0.0);
        plugin.Play(silence, silence, left, right, 64, &start, nullptr, nullptr, offline);
        for (std::size_t block = 0; block < cuts.size(); ++block) {
            const int begin = cuts[block], end = block + 1 < cuts.size() ? cuts[block + 1] : kFrames;
            Changes changes;
            for (const int rank : order) {
                std::vector<std::pair<Steinberg_int32, double>> points;
                for (const MidiCommand& command : commands) {
                    if (RankOf(command) == rank && command.at >= begin && command.at < end) points.push_back({command.at - begin, command.value / 127.0});
                }
                changes.Line(kMidiByRank[rank], points);
            }
            plugin.Play(silence, silence, left, right, end - begin, &changes, nullptr, nullptr, offline, nullptr, block == 0 ? &heard.told : nullptr);
        }
        heard.sides = SidesOf(plugin);
        heard.state = plugin.State();
    };
    const auto come_to = [](std::vector<MidiCommand>& commands, const MidiPair& from) {
        std::stable_sort(commands.begin(), commands.end(), [](const MidiCommand& one, const MidiCommand& other) {
            return one.at != other.at ? one.at < other.at : RankOf(one) < RankOf(other);
        });
        MidiPair pair = from;
        for (const MidiCommand& command : commands) pair.Hear(command);
        return pair;
    };
    const auto is = [](const Heard& heard, const MidiPair& pair) {
        return heard.sides.kept_patch == NumberOf(pair.step) && heard.sides.kept_program == pair.program && heard.sides.Agree();
    };
    const std::array<int, 4> forth = {0, 1, 2, 3}, back = {3, 2, 1, 0};

    // The review's sequences, two commands at samples 3 and 47 of a block of 64 - and CC0 at 1 -: either order of the queues, and cut at 32.
    {
        const int first = present[0], second = present[1];
        struct Named {
            const char* what;
            std::vector<MidiCommand> commands;
            int patch, program;
        };
        const Named sequences[] = {
            {"CC70 then CC71", {{kFactoryByCc, 3, first - 1}, {kUserByCc, 47, 6}}, 1007, 0},
            {"CC71 then CC70", {{kUserByCc, 3, 6}, {kFactoryByCc, 47, first - 1}}, 1007, first},
            {"PC then CC70", {{kProgramParameter, 3, second - 1}, {kFactoryByCc, 47, first - 1}}, 11, first},
            {"CC70 then PC", {{kFactoryByCc, 3, first - 1}, {kProgramParameter, 47, second - 1}}, 11, second},
            {"CC71, then one that chooses nothing", {{kUserByCc, 3, 6}, {kUserByCc, 47, 127}}, 1007, 0},
            {"bank 1, PC, then CC70", {{kBankByCc0, 1, 1}, {kProgramParameter, 3, 6}, {kFactoryByCc, 47, first - 1}}, 1007, first},
            {"CC70 twice", {{kFactoryByCc, 3, 6}, {kFactoryByCc, 47, first - 1}}, NumberOf(6), first},
            {"bank 1, PC, then one that chooses nothing", {{kBankByCc0, 1, 1}, {kProgramParameter, 3, 6}, {kProgramParameter, 47, 127}}, 1007, 0},
        };
        int right_ones = 0, all = 0;
        std::string wrong;
        for (const Named& one : sequences) {
            int good = 0;
            std::vector<unsigned char> state;
            for (const bool offline : {false, true}) {
                for (int variant = 0; variant < 3; ++variant) {
                    Heard heard;
                    play(one.commands, MidiPair{}, variant == 2 ? std::vector<int>{0, 32} : std::vector<int>{0}, variant == 1 ? back : forth, offline, heard);
                    if (state.empty()) state = heard.state;
                    good += heard.sides.kept_patch == one.patch && heard.sides.kept_program == one.program && heard.state == state ? 1 : 0;
                    if (variant < 2 && !offline && (heard.sides.kept_patch != one.patch || heard.sides.kept_program != one.program)) {
                        wrong += std::string(" [") + one.what + (variant == 1 ? ", the queues the other way: " : ": ") + std::to_string(heard.sides.kept_patch) + "/"
                            + std::to_string(heard.sides.kept_program) + "]";
                    }
                }
            }
            ++all;
            right_ones += good == 6 ? 1 : 0;
        }
        Report(right_ones == all, "R-47 two commands of MIDI in one block: what they come to one after the other - the preset, and Patch's under it -, the project the same bytes, with the queues in "
               "either order, the block cut between them, offline (%d/%d)%s", right_ones, all, wrong.c_str());
    }

    // Any commands: up to eight in a block, some at the same sample; the queues in six orders, the block cut in five ways. The host is told of what
    // has moved, once, and of nothing else.
    {
        std::uint32_t seed = 20261224u;
        const auto draw = [&](int below) {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<int>((seed >> 8) % static_cast<std::uint32_t>(below));
        };
        constexpr int kSongs = 500;
        int right_ones = 0, by_order = 0, by_cut = 0, told = 0, orders = 0, cuts_tried = 0, moved = 0;
        for (int song = 0; song < kSongs; ++song) {
            std::vector<MidiCommand> commands;
            const int many = 1 + draw(8);
            while (static_cast<int>(commands.size()) < many) {
                MidiCommand command{kMidiByRank[draw(4)], draw(3) == 0 ? 32 * draw(8) : draw(kFrames), draw(128)};
                if (command.id == kBankByCc0) command.value = draw(4) == 0 ? draw(128) : draw(2);
                const bool there = std::any_of(commands.begin(), commands.end(), [&](const MidiCommand& other) { return other.id == command.id && other.at == command.at; });
                if (!there) commands.push_back(command);
            }
            MidiPair from;
            from.step = draw(kPlaces);
            from.program = draw(2) == 0 ? 0 : present[static_cast<std::size_t>(draw(static_cast<int>(present.size())))];
            const MidiPair pair = come_to(commands, from);
            Heard whole;
            play(commands, from, {0}, forth, false, whole);
            right_ones += is(whole, pair) ? 1 : 0;
            const bool patch_moved = pair.step != from.step, program_moved = pair.program != from.program;
            moved += patch_moved || program_moved ? 1 : 0;
            told += whole.told.count == (patch_moved ? 1 : 0) + (program_moved ? 1 : 0) && whole.told.Last(kPatchParameter) == (patch_moved ? NormalizedOf(pair.step) : -1.0)
                && whole.told.Last(kNewPatchParameter) == (program_moved ? NewPatchOf(pair.program) : -1.0) ? 1 : 0;
            std::array<int, 4> order = forth;
            for (int turn = 0; turn < 6; ++turn) {
                for (int at = 3; at > 0; --at) std::swap(order[static_cast<std::size_t>(at)], order[static_cast<std::size_t>(draw(at + 1))]);
                Heard heard;
                play(commands, from, {0}, order, turn % 2 == 1, heard);
                ++orders;
                by_order += is(heard, pair) && heard.state == whole.state && heard.told.count == whole.told.count ? 1 : 0;
            }
            std::vector<int> eight, sixty_four;
            for (int at = 0; at < kFrames; at += 8) eight.push_back(at);
            for (int at = 0; at < kFrames; at += 64) sixty_four.push_back(at);
            const int one = 1 + draw(kFrames - 1);
            for (const std::vector<int>& cuts : {std::vector<int>{0, 128}, sixty_four, eight, std::vector<int>{0, one}, std::vector<int>{0, 1, 255}}) {
                Heard heard;
                play(commands, from, cuts, order, false, heard);
                ++cuts_tried;
                by_cut += is(heard, pair) && heard.state == whole.state ? 1 : 0;
            }
        }
        plugin.Stop();
        plugin.Free();
        Report(right_ones == kSongs && by_order == orders && by_cut == cuts_tried && told == kSongs && moved > kSongs / 2,
               "R-47 %d times up to eight commands of CC0, CC70, CC71 and program changes in one block, some at one sample: what they come to one after the other (%d); the queues in any order the "
               "same project, byte for byte (%d/%d), and in shorter blocks (%d/%d); the host is told once of what has moved, and of nothing else (%d)",
               kSongs, right_ones, by_order, orders, by_cut, cuts_tried, told);
    }
}

// ---- checks: the modulation wheel let go of Morph (0.8, M14; the author's decision 23 of 23.12.2026) -----------------------
// CC1 moves Morph only while "Mod wheel (CC1) moves Morph" is on - an item of the right-click menu of Morph's bar. On at
// first, and in every project saved without it. Off: getMidiControllerAssignment gives CC1 nothing on any of the 16
// channels, every other CC what it had; the host is told by restartComponent(kMidiCCAssignmentChanged) - when the item is
// switched, by Undo and Redo, and when a project with it off comes back, whichever of the handler and the state comes
// first; never while nothing about it has changed. Kept in the controller's state, after 0.7's 60 bytes and the grid's
// step: a record "MW01" and the number 0, written only when off - on, the bytes are those there were. The records are
// read by their names, in either order.

/// The view state with the records asked for: the grid's step 1/8 triplet, the mod wheel off; `wheel_first`: the other
/// order than the plug-in writes.
std::vector<unsigned char> ViewWithRecords(const std::vector<unsigned char>& view, bool grid, bool wheel_off, bool wheel_first = false) {
    std::vector<unsigned char> bytes = view;
    const auto put_grid = [&]() {
        bytes.insert(bytes.end(), {'G', 'S', '0', '1'});
        PushNumber(bytes, 8u);
        PushNumber(bytes, 1u);
    };
    const auto put_wheel = [&]() {
        bytes.insert(bytes.end(), {'M', 'W', '0', '1'});
        PushNumber(bytes, 0u);
    };
    if (wheel_off && wheel_first) put_wheel();
    if (grid) put_grid();
    if (wheel_off && !wheel_first) put_wheel();
    return bytes;
}

/// The view state with the strip open under the window (UI-03): the record "SP01", the last, and its tab (UI-04) - 1 Macros,
/// 2..6 Patterns, Randomize, Morph, Demos and Routing.
[[maybe_unused]] std::vector<unsigned char> ViewWithStrip(std::vector<unsigned char> view, std::uint32_t tab = 1u) {
    view.insert(view.end(), {'S', 'P', '0', '1'});
    PushNumber(view, tab);
    return view;
}

/// The CCs of the 16 channels that are mapped as they should be; `wheel`: CC1 moves Morph. CC1 on every channel and all
/// the others apart.
struct CcTable {
    int wheel_right = 0, others_right = 0, others = 0;
    bool Right() const { return wheel_right == 16 && others > 0 && others_right == others; }
};
CcTable CcTableOf(Steinberg_Vst_IEditController* controller, bool wheel) {
    CcTable table;
    void* object = nullptr;
    if (controller->lpVtbl->queryInterface(controller, Steinberg_Vst_IMidiMapping_iid, &object) != Steinberg_kResultOk || object == nullptr) {
        return table;
    }
    auto* mapping = static_cast<Steinberg_Vst_IMidiMapping*>(object);
    for (int channel = 0; channel < 16; ++channel) {
        for (int cc = 0; cc <= Steinberg_Vst_ControllerNumbers_kCtrlProgramChange; ++cc) {
            Steinberg_Vst_ParamID id = kNotMapped;
            const Steinberg_tresult result = mapping->lpVtbl->getMidiControllerAssignment(mapping, 0, static_cast<Steinberg_int16>(channel),
                                                                                            static_cast<Steinberg_Vst_CtrlNumber>(cc), &id);
            const Steinberg_Vst_ParamID wanted = cc == 1 && !wheel ? kNotMapped : MappedTo(cc);
            const bool good = wanted == kNotMapped ? result == Steinberg_kResultFalse : result == Steinberg_kResultOk && id == wanted;
            if (cc == 1) {
                table.wheel_right += good ? 1 : 0;
            } else {
                ++table.others;
                table.others_right += good ? 1 : 0;
            }
        }
    }
    mapping->lpVtbl->release(mapping);
    return table;
}

std::vector<unsigned char> ViewOf(Steinberg_Vst_IEditController* controller) {
    Stream kept;
    controller->lpVtbl->getState(controller, kept.AsStream());
    return kept.bytes;
}
bool GiveView(Steinberg_Vst_IEditController* controller, const std::vector<unsigned char>& view) {
    Stream given;
    given.bytes = view;
    return controller->lpVtbl->setState(controller, given.AsStream()) == Steinberg_kResultOk;
}

void CheckModWheel(Module& module, HostContext& host, const Paths& paths) {
    const auto bank_before = FileBytes(paths.bank);
    const std::vector<unsigned char> view = ViewStateBytes(3);

    // On at first and in a project without the record; the host is told nothing.
    {
        Handler handler;
        Instance plugin;
        const bool made = plugin.Make(module, host, &handler, true);
        const CcTable fresh = made ? CcTableOf(plugin.controller, true) : CcTable{};
        const auto fresh_view = made ? ViewOf(plugin.controller) : std::vector<unsigned char>{};
        const bool given = made && GiveView(plugin.controller, view) && GiveView(plugin.controller, ViewWithRecords(view, true, false));
        const CcTable kept = made ? CcTableOf(plugin.controller, true) : CcTable{};
        Report(made && fresh.Right() && fresh_view.size() == 60 && given && kept.Right() && handler.midi_changes == 0,
               "M14 the mod wheel moves Morph at first and in projects without the item: CC1 on %d/16 channels in a new instance, "
               "%d/16 after a view of 0.7 and one with the grid's step, the other CCs as the table %d/%d; a new instance's view 0.7's "
               "60 bytes (%zu); the host told nothing of CCs (%d)",
               fresh.wheel_right, kept.wheel_right, kept.others_right, kept.others, fresh_view.size(), handler.midi_changes);
        if (plugin.component != nullptr) plugin.Free();
    }

    // Off in a project: CC1 nothing on any channel, the rest as it was; the host told, the project not marked changed.
    {
        Handler handler;
        Instance plugin;
        const bool made = plugin.Make(module, host, &handler);
        const auto off_view = ViewWithRecords(view, false, true);
        const auto state_before = made ? plugin.State() : std::vector<unsigned char>{};
        const bool given = made && GiveView(plugin.controller, off_view);
        const CcTable off = made ? CcTableOf(plugin.controller, false) : CcTable{};
        const int told_off = handler.midi_changes;
        const bool kept = made && ViewOf(plugin.controller) == off_view && plugin.State() == state_before && handler.dirty == 0;
        const bool back = made && GiveView(plugin.controller, view);
        const CcTable on = made ? CcTableOf(plugin.controller, true) : CcTable{};
        const int told_on = handler.midi_changes;
        const bool back_kept = made && ViewOf(plugin.controller) == view;
        const bool again = made && GiveView(plugin.controller, view);
        Report(given && off.Right() && told_off == 1 && kept && back && on.Right() && told_on == 2 && back_kept && again
                   && handler.midi_changes == 2,
               "M14 a project with the item off: CC1 mapped on none of the channels (%d/16), the other CCs as before (%d/%d); "
               "restartComponent(kMidiCCAssignmentChanged) %d time; its bytes kept, the component's state and \"changed\" untouched "
               "(%d). A project with it on after it: CC1 back (%d/16), the host told (%d), the bytes without a record (%d); the same "
               "again: nothing told (%d)",
               off.wheel_right, off.others_right, off.others, told_off, kept, on.wheel_right, told_on, back_kept, handler.midi_changes);
        if (plugin.component != nullptr) plugin.Free();
    }

    // The state before the handler, and a handler after another: the host hears of it; with the item on, it does not.
    {
        Handler first, second, on_handler;
        Instance plugin, plain;
        const bool made = plugin.Make(module, host, nullptr) && GiveView(plugin.controller, ViewWithRecords(view, true, true));
        if (made) plugin.controller->lpVtbl->setComponentHandler(plugin.controller, first.AsHandler());
        const int told_first = first.midi_changes;
        if (made) plugin.controller->lpVtbl->setComponentHandler(plugin.controller, second.AsHandler());
        const int told_second = second.midi_changes;
        if (made) plugin.controller->lpVtbl->setComponentHandler(plugin.controller, nullptr);
        const bool made_plain = plain.Make(module, host, nullptr) && GiveView(plain.controller, view);
        if (made_plain) plain.controller->lpVtbl->setComponentHandler(plain.controller, on_handler.AsHandler());
        Report(made && told_first == 1 && told_second == 1 && first.dirty == 0 && made_plain && on_handler.midi_changes == 0,
               "M14 the project's view given before the host's handler: the item off is told as the handler comes (%d), and a second "
               "handler too (%d); on, nothing (%d)", told_first, told_second, on_handler.midi_changes);
        if (made_plain) plain.controller->lpVtbl->setComponentHandler(plain.controller, nullptr);
        if (plugin.component != nullptr) plugin.Free();
        if (plain.component != nullptr) plain.Free();
    }

    // The records in every combination, in either order; a number not known is the item on; a record cut short too.
    {
        struct Case { bool grid, off, wheel_first; };
        const Case cases[] = {{false, false, false}, {true, false, false}, {false, true, false}, {true, true, false}, {true, true, true}};
        int right = 0;
        std::string wrong;
        for (const Case& one : cases) {
            Instance plugin;
            const auto given = ViewWithRecords(view, one.grid, one.off, one.wheel_first);
            const bool good = plugin.Make(module, host, nullptr) && GiveView(plugin.controller, given)
                && ViewOf(plugin.controller) == ViewWithRecords(view, one.grid, one.off) && CcTableOf(plugin.controller, !one.off).Right();
            right += good ? 1 : 0;
            if (!good) wrong += std::string(" ") + (one.grid ? "grid" : "-") + "/" + (one.off ? "off" : "on") + (one.wheel_first ? "/first" : "");
            if (plugin.component != nullptr) plugin.Free();
        }
        auto unknown = ViewWithRecords(view, true, true);
        unknown[unknown.size() - 4] = 7;            // not 0: a number of some later version
        auto cut = ViewWithRecords(view, true, true);
        cut.resize(cut.size() - 2);
        int odd_right = 0;
        for (const auto& odd : {unknown, cut}) {
            Instance plugin;
            odd_right += plugin.Make(module, host, nullptr) && GiveView(plugin.controller, ViewWithRecords(view, false, true))
                && GiveView(plugin.controller, odd) && ViewOf(plugin.controller) == ViewWithRecords(view, true, false)
                && CcTableOf(plugin.controller, true).Right() ? 1 : 0;
            if (plugin.component != nullptr) plugin.Free();
        }
        Report(right == 5 && odd_right == 2,
               "M14 the grid's step and the item in the view's state: neither, one, the other, both, both in the other order - each read, "
               "and kept as the plug-in writes them (%d/5%s); a number not known or a record cut short: the item on, the step kept (%d/2)",
               right, wrong.c_str(), odd_right);
    }
    Report(FileBytes(paths.bank) == bank_before, "M14 the bank as it was");
}

// ---- checks: CC's seven bits (0.8, M05) ---------------------------------------------------------------------------------------
// A pedal on MIDI sweeps Expression 0 -> 1 in 1 s and in 5 s. As a host sends a CC: 128 steps, each a point where the sweep
// crosses it. As a host sends its automation of the same line: a point at each block's first and last sample. Through 511
// (Tape Speed), 431 (Delay Time), 421 (Long Delay Feedback), 631 (Tempo) and Morph led by Expression (431 to its own times
// halved), a steady chord of 220 and 330 Hz (faded in over 0.1 s). A click: a sample from 0.5 s on whose second difference
// stands over three times the most the chord has there without the pedal moving. As the spec's M05 asks, the CC's clicks
// are no more than those of automation of the same line on 128 steps, and its sharpest no sharper (5 %) - taking the worse
// of two such automations, the values rounded and the values the step below (where a host puts the steps is chance, and
// both are seven bits of the same line). Automation that is not stepped is measured beside them, for what seven bits
// cost at all.
std::size_t ClicksOf(const Stereo& sound, double threshold, std::size_t from = 2) {
    std::size_t clicks = 0;
    for (std::size_t n = from < 2 ? 2 : from; n < sound.size(); ++n) {
        const double left = sound.left[n] - 2.0 * sound.left[n - 1] + sound.left[n - 2];
        const double right = sound.right[n] - 2.0 * sound.right[n - 1] + sound.right[n - 2];
        clicks += std::fabs(left) > threshold || std::fabs(right) > threshold ? 1 : 0;
    }
    return clicks;
}
double SharpestOf(const Stereo& sound, std::size_t from = 2) {
    double most = 0.0;
    for (std::size_t n = from < 2 ? 2 : from; n < sound.size(); ++n) {
        most = std::fmax(most, std::fabs(sound.left[n] - 2.0 * sound.left[n - 1] + sound.left[n - 2]));
        most = std::fmax(most, std::fabs(sound.right[n] - 2.0 * sound.right[n - 1] + sound.right[n - 2]));
    }
    return most;
}

void CheckMidiSteps(Module& module, HostContext& host) {
    const double rate = 48000.0;
    const double pi = 3.14159265358979323846;
    Stereo chord;
    chord.Resize(static_cast<std::size_t>(7.0 * rate));
    for (std::size_t n = 0; n < chord.size(); ++n) {
        const double t = static_cast<double>(n) / rate;
        const double fade = t < 0.1 ? 0.5 - 0.5 * std::cos(pi * t / 0.1) : 1.0;     // in over 0.1 s: no step of its own
        chord.left[n] = static_cast<float>(fade * (0.2 * std::sin(2.0 * pi * 220.0 * t) + 0.15 * std::sin(2.0 * pi * 330.0 * t)));
        chord.right[n] = static_cast<float>(fade * (0.2 * std::sin(2.0 * pi * 220.0 * t + 0.5) + 0.15 * std::sin(2.0 * pi * 330.0 * t + 0.3)));
    }
    const ud::Patch long_a = ud::kPedalPatches.patch[PlaceOfName("431")];
    ud::Patch long_b = long_a;
    for (ud::BandParams& band : long_b.band) {
        band.time_ms *= 0.5f;
    }
    struct Case {
        const char* name;
        std::vector<unsigned char> state;
    };
    const std::vector<Case> cases = {
        {"511", StateBytes(511, false, 0)},
        {"431", StateBytes(431, false, 0)},
        {"421", StateBytes(421, false, 0)},
        {"631", StateBytes(631, false, 0)},
        {"Morph by Expression", MorphStateBytes(431, long_a, long_b, 0.0f, 1, {0, 0, 0, 0}, 0.5f, 1u << 8)},
    };
    LanePlay play;
    play.id = kExpressionParameter;
    const double start = 1.0;                       // the sweep starts after a second of the chord
    bool all_ok = true;
    std::string seen;
    for (const Case& one : cases) {
        for (const double seconds : {1.0, 5.0}) {
            const auto line = [&](std::size_t frame) {
                const double t = (static_cast<double>(frame) / rate - start) / seconds;
                return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
            };
            const LanePoints automation = [&](std::size_t at, int count) {
                std::vector<std::pair<Steinberg_int32, double>> points = {{0, line(at)}};
                if (count > 1) points.push_back({count - 1, line(at + static_cast<std::size_t>(count) - 1)});
                return points;
            };
            const auto seven_bits = [](double value) { return std::round(value * 127.0) / 127.0; };
            const LanePoints quantized = [&](std::size_t at, int count) {   // the same line, its values on 128 steps
                std::vector<std::pair<Steinberg_int32, double>> points = {{0, seven_bits(line(at))}};
                if (count > 1) points.push_back({count - 1, seven_bits(line(at + static_cast<std::size_t>(count) - 1))});
                return points;
            };
            const auto seven_bits_down = [](double value) { return std::floor(value * 127.0 + 1e-9) / 127.0; };
            const LanePoints quantized_down = [&](std::size_t at, int count) {   // the same, each value the step below it
                std::vector<std::pair<Steinberg_int32, double>> points = {{0, seven_bits_down(line(at))}};
                if (count > 1) points.push_back({count - 1, seven_bits_down(line(at + static_cast<std::size_t>(count) - 1))});
                return points;
            };
            const LanePoints cc = [&](std::size_t at, int count) {
                std::vector<std::pair<Steinberg_int32, double>> points;
                if (at == 0) points.push_back({0, 0.0});
                for (int step = 1; step <= 127; ++step) {
                    const std::size_t frame = static_cast<std::size_t>(std::llround((start + seconds * step / 127.0) * rate));
                    if (frame >= at && frame < at + static_cast<std::size_t>(count)) {
                        points.push_back({static_cast<Steinberg_int32>(frame - at), step / 127.0});
                    }
                }
                return points;
            };
            const LanePoints still = [&](std::size_t at, int) {
                return at == 0 ? std::vector<std::pair<Steinberg_int32, double>>{{0, 0.0}} : std::vector<std::pair<Steinberg_int32, double>>{};
            };
            const Stereo quiet = RenderLane(module, host, one.state, chord, rate, play, still);
            const Stereo by_automation = RenderLane(module, host, one.state, chord, rate, play, automation);
            const Stereo by_cc = RenderLane(module, host, one.state, chord, rate, play, cc);
            const Stereo by_quantized = RenderLane(module, host, one.state, chord, rate, play, quantized);
            const Stereo by_quantized_down = RenderLane(module, host, one.state, chord, rate, play, quantized_down);
            const std::size_t from = static_cast<std::size_t>(0.5 * rate);
            const double threshold = 3.0 * SharpestOf(quiet, from) + 1e-6;
            const std::size_t automation_clicks = ClicksOf(by_automation, threshold, from), cc_clicks = ClicksOf(by_cc, threshold, from);
            const std::size_t quantized_clicks = std::max(ClicksOf(by_quantized, threshold, from), ClicksOf(by_quantized_down, threshold, from));
            const double quantized_sharpest = std::fmax(SharpestOf(by_quantized, from), SharpestOf(by_quantized_down, from));
            const bool moved = Compare(quiet, by_cc).samples > 0 && Compare(quiet, by_automation).samples > 0;
            const bool ok = moved && AllNumbers(by_cc) && cc_clicks <= quantized_clicks && SharpestOf(by_cc, from) <= quantized_sharpest * 1.05 + 1e-6;
            all_ok = all_ok && ok;
            Note("M05 %s %.0f s: clicks CC %zu, on 128 steps %zu, smooth %zu; sharpest %.4f / %.4f / %.4f, still %.4f%s%s", one.name, seconds,
                 cc_clicks, quantized_clicks, automation_clicks, SharpestOf(by_cc, from), quantized_sharpest, SharpestOf(by_automation, from),
                 SharpestOf(quiet, from), moved ? "" : ", did not move", ok ? "" : " - MORE");
            seen += ok ? "" : std::string(" ") + one.name;
        }
    }
    Report(all_ok, "M05 a pedal on MIDI (128 steps of CC) sweeping Expression in 1 s and 5 s through 511, 431, 421, 631 and Morph led by "
           "Expression clicks no more than automation of the same line on 128 steps (each case above)%s%s", seen.empty() ? "" : "; more in:",
           seen.c_str());
}

/// Morph (0.7), the host's parameter 12: what it says of itself; a line drawn on its lane plays the same bits in blocks
/// of any size and offline (the plug-in blends on a grid of its own, not the host's block); a lane that stands still,
/// and one with no ends to blend, leave the sound exactly as without them.
void CheckMorph(Module& module, HostContext& host) {
    const int place = PlaceOfName("611");
    // A: the patch as the list has it; B: the same edited - half the times, feedback and depth, the pans the other way.
    const ud::Patch a = ud::kPedalPatches.patch[place];
    ud::Patch b = a;
    for (ud::BandParams& band : b.band) {
        band.time_ms *= 0.5f;
        band.feedback *= 0.5f;
        band.depth *= 0.5f;
        band.pan = -band.pan;
    }
    b.effect_level *= 0.8f;
    const auto with_ends = MorphStateBytes(611, a, b, 0.0f);
    const auto without_ends = StateBytes(611, false, 0, std::vector<ControlBytes>(8));

    // What it says of itself, with and without its ends.
    bool described = false, texts = false, typed = false, recalled = false, recall_taken = false;
    std::string none_text, shown_texts;
    {
        Instance plugin;
        if (plugin.Make(module, host, nullptr)) {
            auto* controller = plugin.controller;
            Steinberg_Vst_ParameterInfo info = {};
            described = controller->lpVtbl->getParameterInfo(controller, kParameters - 1, &info) == Steinberg_kResultOk
                && info.id == kExpressionParameter + 1 && Narrow(info.title) == "Morph" && Narrow(info.units) == "%"
                && info.stepCount == 0 && info.defaultNormalizedValue == 0.0
                && info.flags == Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate
                && controller->lpVtbl->getParamNormalized(controller, info.id) == 0.0;
            const auto text_of = [&](double value) {
                Steinberg_Vst_String128 text = {};
                controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter + 1, value, text);
                return text[0] == u'\u2014' && text[1] == 0 ? std::string("\xE2\x80\x94") : Narrow(text);
            };
            none_text = text_of(0.5);
            recall_taken = plugin.RecallState(with_ends);
            const auto back = plugin.State();
            recalled = recall_taken && back == with_ends;
            if (!recalled) {
                std::size_t at = 0;
                while (at < back.size() && at < with_ends.size() && back[at] == with_ends[at]) {
                    ++at;
                }
                std::printf("note  Morph state: %zu bytes back of %zu, first apart at %zu\n", back.size(), with_ends.size(), at);
            }
            shown_texts = text_of(0.0) + " " + text_of(0.37) + " " + text_of(1.0);
            texts = none_text == "\xE2\x80\x94" && shown_texts == "A 37% B";
            const auto value_of = [&](const char* text) {
                std::vector<char16_t> wide = Wide(text);
                double value = -1.0;
                return controller->lpVtbl->getParamValueByString(controller, kExpressionParameter + 1, wide.data(), &value) == Steinberg_kResultOk
                    ? value : -1.0;
            };
            typed = value_of("B") == 1.0 && value_of("a") == 0.0 && value_of("25%") == 0.25 && value_of("x") < 0.0;
            plugin.Free();
        }
    }

    // 0.7's sweep in bars: MS01 after SC01 (with no demo, ids of 0), MR01 the nearest seconds; kept as it was given.
    int bars_kept = 0;
    for (unsigned duration = 3; duration < 7; ++duration) {
        Instance plugin;
        const unsigned char demo = duration == 6 ? 3 : 0;
        const auto bars = MorphStateBytes(611, a, b, 0.25f, duration, {0, 0, demo, demo});
        if (plugin.Make(module, host, nullptr) && plugin.RecallState(bars) && plugin.State() == bars) ++bars_kept;
        if (plugin.component != nullptr) plugin.Free();
    }
    Report(bars_kept == 4, "Morph's sweep of 1, 2, 4 and 8 bars: kept in MS01 after SC01, the project read back byte for byte (%d/4)",
           bars_kept);

    // M05: Morph at 0 % plays end A, at 100 % end B - once the glides have settled: here a second of silence first.
    bool m05_a = false, m05_b = false;
    std::size_t m05_apart = 0;
    {
        Stereo late = TestSound(48000.0, 3.0), quiet_first;
        quiet_first.Resize(late.size() + 48000);
        std::copy(late.left.begin(), late.left.end(), quiet_first.left.begin() + 48000);
        std::copy(late.right.begin(), late.right.end(), quiet_first.right.begin() + 48000);
        MorphLane at_b;
        at_b.kind = MorphLane::Kind::Still;
        at_b.still = 1.0;
        const auto as_b = StateBytes(611, false, 0, std::vector<ControlBytes>(8), {{611, b}});
        const Stereo morph_b = RenderMorph(module, host, with_ends, quiet_first, 48000.0, 512, false, at_b);
        const Stereo plain_b = RenderMorph(module, host, as_b, quiet_first, 48000.0, 512, false, MorphLane{});
        const Stereo morph_a = RenderMorph(module, host, with_ends, quiet_first, 48000.0, 512, false, MorphLane{});
        const Stereo plain_a = RenderMorph(module, host, without_ends, quiet_first, 48000.0, 512, false, MorphLane{});
        m05_a = morph_a.size() > 0 && Compare(morph_a, plain_a).samples == 0;
        m05_apart = Compare(morph_b, plain_b).samples;
        m05_b = morph_b.size() > 0 && m05_apart == 0 && Peak(morph_b) > 0.0001;
    }
    Report(m05_a && m05_b, "M05 Morph at 0 %% plays end A %d, at 100 %% end B %d - the bits of a project of each (%zu samples apart)",
           m05_a, m05_b, m05_apart);

    // M07: Morph at B by its lane; Patch to 431 and back to 611 ends its hold - 611's draft (A) plays again, the bits of a
    // project without Morph given the same Patch changes - and the lane standing still does not take it back; the lane
    // moving does. Meanwhile the controls and Expression stay where they are, and the host hears of no edit.
    bool m07_released = false, m07_again = false, m07_still = false;
    {
        const double rate = 48000.0;
        const Stereo music = TestSound(rate, 5.0);
        const auto render = [&](const std::vector<unsigned char>& state, bool morph, bool mirror, Handler* handler, bool* untouched) {
            Instance plugin;
            Stereo out;
            if (plugin.Make(module, host, handler) && plugin.RecallState(state) && plugin.Start(rate, 512)) {
                double before[kControls + 1];
                for (int i = 0; i <= kControls; ++i) {
                    before[i] = plugin.controller->lpVtbl->getParamNormalized(plugin.controller,
                                                                              i < kControls ? kFirstControlParameter + i : kExpressionParameter);
                }
                out.Resize(music.size());
                for (std::size_t at = 0; at < music.size(); at += 512) {
                    const int count = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                    Changes changes;
                    if (at == 48128) changes.Set(PlaceOfName("431"));        // ~1 s: another patch ...
                    if (at == 96256) changes.Set(PlaceOfName("611"));        // ~2 s: ... and back
                    if (morph) {
                        // At B to 3 s, then back towards A by 4 s; as a host, the controller hears of it too.
                        const auto value = [&](std::size_t frame) {
                            const double t = static_cast<double>(frame) / rate;
                            return t < 3.0 ? 1.0 : (t > 4.0 ? 0.5 : 1.0 - 0.5 * (t - 3.0));
                        };
                        changes.Ramp(kExpressionParameter + 1, value(at), count - 1, value(at + static_cast<std::size_t>(count) - 1));
                        if (mirror) plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kExpressionParameter + 1, value(at));
                    }
                    plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes);
                }
                if (untouched != nullptr) {
                    *untouched = true;
                    for (int i = 0; i <= kControls; ++i) {
                        *untouched = *untouched && before[i] == plugin.controller->lpVtbl->getParamNormalized(
                                                                   plugin.controller, i < kControls ? kFirstControlParameter + i : kExpressionParameter);
                    }
                }
                plugin.Stop();
            }
            if (plugin.component != nullptr) plugin.Free();
            return out;
        };
        // A host that tells the controller of the lane: the draft follows the blend (B), and 611's draft is B then. One
        // that does not: the draft is still A.
        Handler handler;
        bool untouched = false;
        const Stereo morphed = render(with_ends, true, true, &handler, &untouched);
        const Stereo reference = render(StateBytes(611, false, 0, std::vector<ControlBytes>(8), {{611, b}}), false, false, nullptr, nullptr);
        const Stereo unmirrored = render(with_ends, true, false, nullptr, nullptr);
        const Stereo reference_a = render(without_ends, false, false, nullptr, nullptr);
        // From just after the return to 611 (the patch change has emptied the memory) to 3 s: the same bits.
        const auto segment = [](const Stereo& sound, std::size_t from, std::size_t to) {
            Stereo part;
            if (sound.size() >= to) {
                part.left.assign(sound.left.begin() + static_cast<std::ptrdiff_t>(from), sound.left.begin() + static_cast<std::ptrdiff_t>(to));
                part.right.assign(sound.right.begin() + static_cast<std::ptrdiff_t>(from), sound.right.begin() + static_cast<std::ptrdiff_t>(to));
            }
            return part;
        };
        const Stereo released = segment(morphed, 110000, 144000), plain_then = segment(reference, 110000, 144000);
        const Stereo released_a = segment(unmirrored, 110000, 144000), plain_a = segment(reference_a, 110000, 144000);
        m07_released = released.size() > 0 && Compare(released, plain_then).samples == 0 && Peak(released) > 0.0001
            && released_a.size() > 0 && Compare(released_a, plain_a).samples == 0;
        m07_again = Compare(segment(morphed, 150000, 240000), segment(reference, 150000, 240000)).samples > 0
            && Compare(segment(unmirrored, 150000, 240000), segment(reference_a, 150000, 240000)).samples > 0;
        m07_still = untouched && handler.begun == 0 && handler.performed == 0;
    }
    Report(m07_released && m07_again && m07_still,
           "M07 Patch away and back ends Morph's hold: the preset's draft plays (B with a host that tells the controller, else A), "
           "the bits of no Morph %d; the lane moving takes "
           "it back %d; the controls and Expression stay, no edit for the host %d",
           m07_released, m07_again, m07_still);

    // M13: Expression -> Morph on patch 431, whose sheet gives Expression a recipe (Delay Time). Expression drawn 0 to
    // 100 % with the switch on plays the bits of Morph drawn so - the recipe does nothing meanwhile; without Morph's two
    // ends the switch changes nothing; the project keeps it.
    bool m13_same = false, m13_recipe_off = false, m13_no_ends = false, m13_kept = false;
    {
        const ud::Patch end_a = ud::kPedalPatches.patch[PlaceOfName("431")];
        ud::Patch end_b = end_a;
        for (ud::BandParams& band : end_b.band) {
            band.time_ms *= 0.5f;
            band.feedback *= 0.5f;
            band.pan = -band.pan;
        }
        constexpr std::uint32_t kToMorph = 1u << 8;
        const auto switched = MorphStateBytes(431, end_a, end_b, 0.0f, 1, {0, 0, 0, 0}, 0.0f, kToMorph);
        const auto plain_ends = MorphStateBytes(431, end_a, end_b, 0.0f);
        const Stereo sound = TestSound(48000.0, 5.0);
        MorphLane by_expression;
        by_expression.kind = MorphLane::Kind::Line;
        by_expression.ramp = 4.0;
        by_expression.id = kExpressionParameter;
        MorphLane by_morph = by_expression;
        by_morph.id = kExpressionParameter + 1;
        const Stereo moved_by_expression = RenderMorph(module, host, switched, sound, 48000.0, 512, false, by_expression);
        m13_same = moved_by_expression.size() > 0 && Compare(moved_by_expression, RenderMorph(module, host, plain_ends, sound, 48000.0, 512, false, by_morph)).samples == 0;
        // The same Expression lane with the switch off: the recipe moves Delay Time and Morph stays at A - another sound.
        const auto recipe_on = MorphStateBytes(431, end_a, end_b, 0.0f, 1, {0, 0, 0, 0}, 0.0f, 0);
        m13_recipe_off = Compare(moved_by_expression, RenderMorph(module, host, recipe_on, sound, 48000.0, 512, false, by_expression)).samples > 0;
        // No ends: Expression does what it always did - the bits with the switch and without.
        std::vector<unsigned char> alone = StateBytes(431, false, 0);
        alone.resize(alone.size() - 8);
        PushNumber(alone, 4 + 12);
        PushNumber(alone, 0);
        auto alone_switched = alone;
        for (auto* bytes : {&alone, &alone_switched}) {
            bytes->insert(bytes->end(), {'E', 'X', '0', '1'});
            PushFloat(*bytes, 0.0f);
            PushNumber(*bytes, bytes == &alone_switched ? kToMorph : 0u);
        }
        const Stereo without = RenderMorph(module, host, alone, sound, 48000.0, 512, false, by_expression);
        m13_no_ends = without.size() > 0 && Compare(without, RenderMorph(module, host, alone_switched, sound, 48000.0, 512, false, by_expression)).samples == 0;
        // Kept: EX01 is the last record with bit 8 set, and the project saved again reads back byte for byte. (The
        // list's 431 is not byte for byte what the plug-in keeps of it: it sets its groups right when it reads it.)
        Instance keeper;
        if (keeper.Make(module, host, nullptr) && keeper.RecallState(switched)) {
            const auto back = keeper.State();
            const std::size_t record = back.size() >= 12 ? back.size() - 12 : 0;
            m13_kept = back.size() == switched.size() && std::memcmp(back.data() + record, "EX01", 4) == 0
                && TakeNumber(back.data() + record + 8) == kToMorph && keeper.RecallState(back) && keeper.State() == back;
        }
        if (keeper.component != nullptr) keeper.Free();
    }
    Report(m13_same && m13_recipe_off && m13_no_ends && m13_kept,
           "M13 Expression -> Morph (431, its recipe Delay Time): Expression drawn 0 to 100 %% plays the bits of Morph drawn so %d, "
           "not those of the recipe %d; without Morph's ends the switch changes nothing %d; the project keeps it %d",
           m13_same, m13_recipe_off, m13_no_ends, m13_kept);

    // M04, M06: 0 to 100 % in 4 s on each of the eight patches the sound checks use - A as the list has it, B the same
    // edited as above.
    int patches_same = 0, patches_finite = 0, patches_moved = 0;
    double worst_click = 0.0;
    std::string patches_apart;
    for (const char* number : {"011", "222", "231", "313", "431", "533", "611", "923"}) {
        const ud::Patch end_a = ud::kPedalPatches.patch[PlaceOfName(number)];
        ud::Patch end_b = end_a;
        for (ud::BandParams& band : end_b.band) {
            band.time_ms *= 0.5f;
            band.feedback *= 0.5f;
            band.depth *= 0.5f;
            band.pan = -band.pan;
        }
        end_b.effect_level *= 0.8f;
        const MorphSweep sweep = SweepMorph(module, host, MorphStateBytes(std::atoi(number), end_a, end_b, 0.0f), 0.5, 4.0, 5.0);
        patches_same += sweep.same == 5 ? 1 : 0;
        patches_finite += sweep.finite ? 1 : 0;
        patches_moved += sweep.moved > 0 ? 1 : 0;
        worst_click = std::fmax(worst_click, sweep.click);
        if (sweep.same != 5) patches_apart += std::string(" [") + number + " " + sweep.apart + "]";
    }

    // Standing still: a lane that does not move, one with no ends to blend, ends that never move.
    const double rate = 48000.0;
    const Stereo music = TestSound(rate, 3.0);
    const auto same = [](const Stereo& one, const Stereo& other) {
        return one.size() > 0 && one.size() == other.size() && Compare(one, other).samples == 0;
    };
    MorphLane line;
    line.kind = MorphLane::Kind::Line;
    MorphLane flat;
    flat.kind = MorphLane::Kind::Still;
    const Stereo plain = RenderMorph(module, host, with_ends, music, rate, 512, false, MorphLane{});
    const Stereo plain_alone = RenderMorph(module, host, without_ends, music, rate, 512, false, MorphLane{});
    const bool still = same(RenderMorph(module, host, with_ends, music, rate, 512, false, flat), plain);
    const bool idle_alone = same(RenderMorph(module, host, without_ends, music, rate, 512, false, line), plain_alone);
    const bool as_before = same(plain, plain_alone);
    Report(described && texts && typed && recalled,
           "Morph, parameter 12: automatable, 0..100 %% from 0, \"A\" / \"37%%\" / \"B\" and \"\xE2\x80\x94\" without ends, typed A, B and %% read back (%d %d %d %d; taken %d; \"%s\", \"%s\")",
           described, texts, typed, recalled, recall_taken, none_text.c_str(), shown_texts.c_str());
    Report(patches_same == 8 && patches_finite == 8 && patches_moved == 8 && worst_click <= 1.5,
           "M04/M06 Morph drawn 0 to 100 %% in 4 s on 8 patches: the same bits in blocks of 1, 64, 127, 512 and 2048 and offline "
           "(%d/8), numbers only (%d/8), the sound moves (%d/8); the largest step x%.2f of A's or B's standing still (at most "
           "x1.5)%s",
           patches_same, patches_finite, patches_moved, worst_click, patches_apart.c_str());
    Report(still && idle_alone && as_before,
           "Morph standing still: a lane that does not move, a lane with no ends to blend and ends that never move play the bits of none at all (%d %d %d)",
           still, idle_alone, as_before);
    CheckMorphLanes(module, host);
}

#if defined(_WIN32)
/// An instance with its window open in Modern on the strip's tab Morph, a host's handler that counts its edits
/// - for Morph's commands in the window (0.7 review: F-01, F-02, F-03, F-10, S-01).
struct MorphWindow {
    Instance plugin;
    Handler handler;
    Steinberg_IPlugView* view = nullptr;
    Frame frame;
    HWND child = nullptr;

    /// `mode`: another layout than Modern - then nothing is clicked; `tab`: the strip saved open (UI-03) on this one, 1..6;
    /// `zoom`: the layout's size.
    bool Open(Module& module, HostContext& host, const std::vector<unsigned char>& state, int mode = -1, std::uint32_t tab = 0, float zoom = 1.0f) {
        if (!plugin.Make(module, host, &handler)) return false;
        Stream modern;
        modern.bytes = ViewStateBytes(mode < 0 ? 3u : static_cast<unsigned>(mode));
        constexpr std::size_t zoom_at[5] = {8, 16, 32, 36, 52};
        std::memcpy(modern.bytes.data() + zoom_at[mode < 0 ? 3 : mode], &zoom, 4);
        if (tab != 0) modern.bytes = ViewWithStrip(modern.bytes, tab);
        plugin.controller->lpVtbl->setState(plugin.controller, modern.AsStream());
        if (!plugin.RecallState(state) || !plugin.Start(48000.0, 512)) return false;
        view = plugin.controller->lpVtbl->createView(plugin.controller, "editor");
        Steinberg_ViewRect size = {};
        if (view == nullptr || view->lpVtbl->getSize(view, &size) != Steinberg_kResultOk) return false;
        frame.window = MakeHostWindow(size.right - size.left, size.bottom - size.top);
        void* scale_face = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->attached(view, frame.window, "HWND");
        child = GetWindow(frame.window, GW_CHILD);
        Pump(150);
        if (child == nullptr) return false;
        if (mode >= 0) return true;
        ClickAt(child, 938, 31);                    // Macros: the strip under the window
        OpenPage(child, 3);                         // its key Morph
        return true;
    }
    double Morph() { return plugin.controller->lpVtbl->getParamNormalized(plugin.controller, kExpressionParameter + 1); }
    bool Undo() { return view->lpVtbl->onKeyDown(view, u'z', 0, 4) == Steinberg_kResultTrue; }
    bool Redo() { return view->lpVtbl->onKeyDown(view, u'z', 0, 5) == Steinberg_kResultTrue; }
    /// `music` in blocks of 512; the host's lane (`id`) standing at `lane` with each block, or none (below 0). Only
    /// the processor hears of it.
    Stereo Play(const Stereo& music, double lane = -1.0, Steinberg_Vst_ParamID id = kExpressionParameter + 1,
                Steinberg_Vst_ProcessContext* context = nullptr) {
        Stereo out;
        out.Resize(music.size());
        for (std::size_t at = 0; at < music.size(); at += 512) {
            const int count = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
            Changes changes;
            if (lane >= 0.0) changes.Ramp(id, lane, count - 1, lane);
            plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes,
                        nullptr, context);
        }
        return out;
    }
    /// The window goes away, as a user closes it; the instance plays on.
    void CloseView() {
        if (view != nullptr) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
            view = nullptr;
        }
        if (frame.window != nullptr) {
            DestroyWindow(frame.window);
            frame.window = nullptr;
        }
    }
    void Close() {
        if (view != nullptr) {
            view->lpVtbl->removed(view);
            view->lpVtbl->setFrame(view, nullptr);
            view->lpVtbl->release(view);
            view = nullptr;
        }
        if (frame.window != nullptr) {
            DestroyWindow(frame.window);
            frame.window = nullptr;
        }
        if (plugin.component != nullptr) {
            plugin.Stop();
            plugin.Free();
        }
    }
};

/// Morph's commands in the window (0.7 review). Each runs twice the same way, then the host's lane is left silent in
/// one and stands where the window put Morph in the other: the same bits - the processor went where the window shows.
/// F-01: Capture A, a pattern, Capture B; Use A/B after the host's lane had Morph at B; a demo after another one that
/// the lane had moved. F-02: Undo of a drag goes back for the processor and tells the host. F-03: a sweep is ended for
/// the host when its ends go away (Clear, or a project recalled). S-01: the window follows a lane told only to the
/// processor. F-10: Capture with Expression -> Morph on shows where the pedal stands.
void CheckMorphWindow(Module& module, HostContext& host) {
    const ud::Patch a = ud::kPedalPatches.patch[PlaceOfName("611")];
    ud::Patch b = a;
    for (ud::BandParams& band : b.band) {
        band.time_ms *= 0.5f;
        band.feedback *= 0.5f;
        band.depth *= 0.5f;
        band.pan = -band.pan;
    }
    b.effect_level *= 0.8f;
    const auto with_ends = MorphStateBytes(611, a, b, 0.0f);
    const Stereo music = TestSound(48000.0, 2.0);
    Stereo silence;
    silence.Resize(512 * 20);
    // One run: `steps` in the window, then `music` with the lane at `lane` (below 0: none). `shown`: Morph's value then.
    const auto run = [&](const std::vector<unsigned char>& state, const std::function<void(MorphWindow&)>& steps, double lane,
                         double* shown) {
        MorphWindow window;
        Stereo out;
        if (window.Open(module, host, state)) {
            steps(window);
            Pump(100);
            if (shown != nullptr) *shown = window.Morph();
            out = window.Play(music, lane);
        }
        window.Close();
        return out;
    };
    const auto same_both_ways = [&](const std::vector<unsigned char>& state, const std::function<void(MorphWindow&)>& steps,
                                    double where, double* shown) {
        const Stereo left_alone = run(state, steps, -1.0, shown);
        const Stereo held = run(state, steps, where, nullptr);
        return left_alone.size() > 0 && Compare(left_alone, held).samples == 0 && Peak(left_alone) > 0.0001;
    };

    // F-01: Capture A, a pattern applied, Capture B - Morph's parameter never moved by the host.
    double capture_shown = -1.0;
    const auto capture = [](MorphWindow& window) {
        ClickAt(window.child, kStrip.morph(0));            // Capture A
        OpenPage(window.child, 1);             // Patterns
        ClickAt(window.child, kStrip.pattern(0));            // Ping Pong
        ClickAt(window.child, kStrip.pattern(12));           // Apply
        OpenPage(window.child, 3);             // Morph
        ClickAt(window.child, kStrip.morph(1));           // Capture B
    };
    const bool captured = same_both_ways(StateBytes(611, false, 0), capture, 1.0, &capture_shown) && capture_shown == 1.0;
    // Use A/B (A the draft, B Compare's other sound) after the host's lane had Morph at B, with no ends yet.
    std::vector<unsigned char> with_other = StateBytes(611, false, 0);
    with_other.resize(with_other.size() - 8);
    {
        std::vector<unsigned char> settings;
        PushNumber(settings, 0);
        PushCompareRecord(settings, 611, &b);
        PushNumber(with_other, static_cast<std::uint32_t>(settings.size()));
        with_other.insert(with_other.end(), settings.begin(), settings.end());
    }
    double use_shown = -1.0;
    const auto use_ab = [&](MorphWindow& window) {
        window.Play(silence, 1.0);
        window.plugin.controller->lpVtbl->setParamNormalized(window.plugin.controller, kExpressionParameter + 1, 1.0);
        ClickAt(window.child, kStrip.morph(2));            // Use A/B
    };
    const bool used = same_both_ways(with_other, use_ab, 0.0, &use_shown) && use_shown == 0.0;
    // A demo, Morph moved to B by the lane, then the next demo: Morph at its A.
    double demo_shown = -1.0;
    const auto demos = [&](MorphWindow& window) {
        OpenPage(window.child, 4);             // Demos
        ClickAt(window.child, kStrip.demo(0));            // 01
        window.Play(silence, 1.0);
        ClickAt(window.child, kStrip.demo(1));            // 02
    };
    const bool demoed = same_both_ways(StateBytes(611, false, 0), demos, 0.0, &demo_shown) && demo_shown == 0.0;
    Report(captured && used && demoed,
           "F-01 Morph put by the window plays there with no value from the host - the bits of the host's lane holding it: Capture A, "
           "a pattern, Capture B %d (shown %.2f); Use A/B after the lane had B %d (%.2f); a demo after another the lane moved %d (%.2f)",
           captured, capture_shown, used, use_shown, demoed, demo_shown);

    // F-02 (the author's decision of 21.12.2026, variant 3): a drag of Morph's bar is no step of Undo. Ctrl+Z after it
    // undoes the step before (the sweep's length, 8 s) and leaves Morph where it was dragged - in the window, and in the
    // processor too: the lane standing there plays the bits of no lane at all - and tells the host nothing.
    int undo_restarts = -1, undo_edits = -1;
    bool undid_before = false;
    double undo_shown = -1.0, dragged_to = -1.0;
    const auto drag_then_undo = [&](MorphWindow& window) {
        ClickAt(window.child, kStrip.morph(9));           // 8 s: a step of Undo
        DragFrom(window.child, kStrip.bar(0.0), kStrip.bar(0.5));
        dragged_to = window.handler.last_value;
        window.Play(silence, dragged_to);           // the host gives the processor the drag's value
        Pump(150);
        const auto dragged = window.plugin.State();
        const int restarts = window.handler.restarts;
        window.handler.Forget();
        undid_before = window.Undo() && window.plugin.State() != dragged;
        undo_restarts = window.handler.restarts - restarts;
        undo_edits = window.handler.begun + window.handler.performed;
    };
    const Stereo drag_left = run(with_ends, drag_then_undo, -1.0, &undo_shown);
    const bool drag_kept = undid_before && undo_shown == dragged_to && undo_restarts == 0 && undo_edits == 0;
    const Stereo drag_held = run(with_ends, drag_then_undo, dragged_to, nullptr);
    const bool undone = drag_kept && undid_before && drag_left.size() > 0 && Compare(drag_left, drag_held).samples == 0
        && Peak(drag_left) > 0.0001;
    Report(undone, "F-02 a drag of Morph is no step of Undo: Ctrl+Z undoes the step before it %d and leaves Morph where it was "
                   "dragged (shown %.2f, dragged %.2f) - the processor too: the lane there plays the bits of no lane - and tells "
                   "the host nothing (%d restart(s), %d edit(s))",
           undid_before, undo_shown, dragged_to, undo_restarts, undo_edits);

    // F-03: a 2 s sweep to B; 0.4 s in, Clear - or the host recalls a project without ends. The host's gesture ends.
    std::string sweeps;
    int closed = 0;
    for (int way = 0; way < 2; ++way) {
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            ClickAt(window.child, kStrip.morph(8));        // 2 s
            window.handler.Forget();
            ClickAt(window.child, kStrip.morph(12));        // To B
            Pump(400);
            const int begun = window.handler.begun, ended_mid = window.handler.ended;
            if (way == 0) {
                ClickAt(window.child, kStrip.morph(3));    // Clear
            } else {
                window.plugin.RecallState(StateBytes(611, false, 0));
            }
            Pump(500);
            const bool whole = begun == 1 && ended_mid == 0 && window.handler.begun == 1 && window.handler.ended == 1 && window.handler.in_order;
            closed += whole ? 1 : 0;
            char one[96];
            std::snprintf(one, sizeof(one), "%s%s: begun %d ended %d", sweeps.empty() ? "" : ", ", way == 0 ? "Clear" : "recalled",
                          window.handler.begun, window.handler.ended);
            sweeps += one;
        }
        window.Close();
    }
    Report(closed == 2, "F-03 a sweep whose ends go away is ended for the host: %d/2 (%s)", closed, sweeps.c_str());

    // S-01: the host's lane told only to the processor (B): the window follows - no edit, the project not changed.
    bool follows = false;
    double followed = -1.0;
    {
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            window.handler.Forget();
            const int dirty = window.handler.dirty;
            window.Play(silence, 1.0);
            Pump(150);
            followed = window.Morph();
            follows = followed == 1.0 && window.handler.begun == 0 && window.handler.performed == 0 && window.handler.dirty == dirty;
        }
        window.Close();
    }
    // F-10: Expression -> Morph on, the pedal at 50 %; Capture B: Morph is shown where the pedal stands.
    double by_pedal = -1.0;
    {
        constexpr std::uint32_t kToMorph = 1u << 8;
        MorphWindow window;
        if (window.Open(module, host, MorphStateBytes(611, a, b, 0.0f, 1, {0, 0, 0, 0}, 0.5f, kToMorph))) {
            ClickAt(window.child, kStrip.morph(1));       // Capture B
            Pump(100);
            by_pedal = window.Morph();
        }
        window.Close();
    }
    Report(follows && by_pedal == 0.5,
           "S-01 the window follows Morph's lane told only to the processor (shown %.2f), no edit for the host %d; F-10 Capture with "
           "Expression -> Morph shows where the pedal stands (%.2f)",
           followed, follows, by_pedal);
    // ---- the review of the fixes (9f8b3c8..9c29d8b) -----------------------------------------------------------------
    const auto apply_pattern = [](MorphWindow& window) {
        OpenPage(window.child, 1);             // Patterns
        ClickAt(window.child, kStrip.pattern(0));            // Ping Pong
        ClickAt(window.child, kStrip.pattern(12));           // Apply
        OpenPage(window.child, 3);             // Morph
    };
    // R-01: an edit by hand (a pattern applied) over Morph at A, then a point of the lane where Morph stands - told only to
    // the processor with the window open, the same with the window closed and the project saved at once, or told only
    // to the controller: the edit stays - the sound and the project of no point at all.
    int edits_kept = 0;
    bool edit_heard = false;
    std::string edit_apart;
    {
        // mode 0: no point; 1: processor, window open; 2: processor, window closed, saved at once; 3: controller; 4: no
        // edit and no point.
        const auto edit_then_point = [&](int mode, std::vector<unsigned char>* saved) {
            MorphWindow window;
            Stereo out;
            if (window.Open(module, host, with_ends)) {
                if (mode != 4) apply_pattern(window);
                Pump(150);
                if (mode == 2) window.CloseView();
                window.Play(silence, mode == 1 || mode == 2 ? 0.0 : -1.0);
                if (mode == 3) window.plugin.controller->lpVtbl->setParamNormalized(window.plugin.controller, kExpressionParameter + 1, 0.0);
                if (mode != 2) Pump(300);
                *saved = window.plugin.State();
                out = window.Play(music);
            }
            window.Close();
            return out;
        };
        std::vector<unsigned char> saved_none, saved;
        const Stereo none = edit_then_point(0, &saved_none);
        for (int mode = 1; mode <= 3; ++mode) {
            const Stereo after = edit_then_point(mode, &saved);
            const std::size_t apart = none.size() > 0 && after.size() > 0 ? Compare(none, after).samples : 1;
            edits_kept += apart == 0 && saved == saved_none ? 1 : 0;
            edit_apart += std::string(edit_apart.empty() ? "" : ", ") + std::to_string(apart) + (saved == saved_none ? "" : " (project differs)");
        }
        edit_heard = Compare(none, edit_then_point(4, &saved)).samples > 0;
    }
    Report(edits_kept == 3 && edit_heard,
           "R-01 an edit by hand over Morph stays when a point of the lane comes where Morph stands - told to the processor with "
           "the window open or closed and saved at once, or to the controller: %d/3 the sound and project of no point (%s); the "
           "edit is heard %d",
           edits_kept, edit_apart.c_str(), edit_heard);

    // R-02: the sweep set to 8 s (a step of Undo), then the host's lane takes Morph to B (the processor alone), then Undo:
    // Morph stays where the lane has it (B) - the host hears nothing - and the lane at A then plays the bits of the lane
    // at A without the Undo.
    bool unrelated_kept = false;
    double unrelated_shown = -1.0;
    int unrelated_restarts = -1;
    {
        const auto undo_after_lane = [&](bool undo) {
            MorphWindow window;
            Stereo out;
            if (window.Open(module, host, with_ends)) {
                ClickAt(window.child, kStrip.morph(9));   // 8 s
                Pump(100);
                window.Play(silence, 1.0);
                Pump(300);
                const int restarts = window.handler.restarts;
                const bool undone = !undo || window.Undo();
                Pump(150);
                if (undo) {
                    unrelated_shown = undone ? window.Morph() : -1.0;
                    unrelated_restarts = window.handler.restarts - restarts;
                }
                out = window.Play(music, 0.0);
            }
            window.Close();
            return out;
        };
        const Stereo undone = undo_after_lane(true);
        unrelated_kept = undone.size() > 0 && Compare(undone, undo_after_lane(false)).samples == 0 && unrelated_shown == 1.0 && unrelated_restarts == 0;
    }
    Report(unrelated_kept,
           "R-02 Undo of a step that is not Morph's after the lane took Morph to B: Morph stays at B (shown %.2f, host told %d time(s)); "
           "the lane at A then plays the bits of the lane at A without Undo",
           unrelated_shown, unrelated_restarts);

    // R-04 and F-10 for a demo: Expression -> Morph on, a demo card - Morph shown where the pedal stands (50 %); at the heel,
    // the window then follows Expression's lane (the processor alone) without telling the host anything.
    double card_shown = -1.0, heel_followed = -1.0;
    int heel_restarts = -1;
    {
        constexpr std::uint32_t kToMorph = 1u << 8;
        for (const float pedal : {0.5f, 0.0f}) {
            MorphWindow window;
            if (window.Open(module, host, MorphStateBytes(611, a, b, 0.0f, 1, {0, 0, 0, 0}, pedal, kToMorph))) {
                OpenPage(window.child, 4);     // Demos
                ClickAt(window.child, kStrip.demo(0));    // 01
                Pump(150);
                if (pedal == 0.5f) {
                    card_shown = window.Morph();
                } else {
                    const int restarts = window.handler.restarts;
                    window.Play(silence, 0.6, kExpressionParameter);
                    Pump(300);
                    heel_restarts = window.handler.restarts - restarts;
                    heel_followed = window.Morph();
                }
            }
            window.Close();
        }
    }
    Report(card_shown == 0.5 && heel_restarts == 0 && std::fabs(heel_followed - 0.6) < 1e-6,
           "R-04/F-10 a demo card with Expression -> Morph: Morph shown where the pedal stands (%.2f); at the heel the window "
           "follows Expression's lane (%.2f) and tells the host nothing (%d)",
           card_shown, heel_followed, heel_restarts);

    // R-05: a sweep to B; 0.4 s in, the host recalls a project with ends and an edit by hand: the sweep's gesture ends with
    // no value, and what is saved and plays then is the recalled project - as when no sweep ran.
    bool recall_kept = false;
    int recall_values = -1;
    {
        std::vector<unsigned char> edited;
        {
            MorphWindow window;
            if (window.Open(module, host, with_ends)) {
                apply_pattern(window);
                Pump(150);
                edited = window.plugin.State();
            }
            window.Close();
        }
        std::vector<unsigned char> saved[2];
        Stereo out[2];
        bool whole = false;
        for (int sweep = 0; sweep < 2; ++sweep) {
            MorphWindow window;
            if (window.Open(module, host, with_ends)) {
                ClickAt(window.child, kStrip.morph(8));    // 2 s
                window.handler.Forget();
                if (sweep == 1) ClickAt(window.child, kStrip.morph(12));    // To B
                Pump(400);
                const int performed = window.handler.performed;
                window.plugin.RecallState(edited);
                Pump(600);
                if (sweep == 1) {
                    recall_values = window.handler.performed - performed;
                    whole = window.handler.begun == 1 && window.handler.ended == 1 && window.handler.in_order;
                }
                saved[sweep] = window.plugin.State();
                out[sweep] = window.Play(music);
            }
            window.Close();
        }
        recall_kept = !edited.empty() && whole && recall_values == 0 && saved[1] == saved[0] && out[1].size() > 0
            && Compare(out[1], out[0]).samples == 0;
    }
    Report(recall_kept,
           "R-05 a project with ends and an edit recalled during a sweep: the gesture ends with no value (%d after the recall), the "
           "project saved and the sound are the recalled one's",
           recall_values);

    // The window's gesture against a lane that overrides it (the processor alone, at B). Nothing here counts the window's
    // ticks: the window waits until the processor has heard the host after the bar's last value.
    // 1. The lane plays while the bar is held: the window keeps the bar's value; let go, it follows the lane at once - the
    //    processor has heard it after the bar's last value.
    // 2. The lane's blend held B before the drag, and nothing comes from the host after the bar is let go: the window keeps
    //    the bar's value however long it looks; with the lane's next block it follows.
    bool held = false, waited = false, followed_lane = false, followed_late = false;
    {
        Stereo one_block;
        one_block.Resize(512);
        const auto drag_to_middle = [](MorphWindow& window) {
            SendMessageW(window.child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(kStrip.bar(0.0).x, kStrip.bar(0.0).y));
            for (int step = 1; step <= 8; ++step) {
                SendMessageW(window.child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(kStrip.bar(step / 16.0).x, kStrip.bar(0.0).y));
            }
            return window.Morph();
        };
        for (int way = 0; way < 2; ++way) {
            MorphWindow window;
            if (window.Open(module, host, with_ends)) {
                if (way == 1) {
                    window.Play(one_block, 1.0);    // the lane's blend holds B
                    Pump(150);
                }
                const double dragged = drag_to_middle(window);
                const bool middle = dragged > 0.4 && dragged < 0.6;
                if (way == 0) {
                    window.Play(silence, 1.0);      // the lane, while the bar is held
                    Pump(200);
                    held = middle && window.Morph() == dragged;
                }
                SendMessageW(window.child, WM_LBUTTONUP, 0, MAKELPARAM(kStrip.bar(0.5).x, kStrip.bar(0.0).y));
                const bool whole_so_far = window.handler.begun == 1 && window.handler.ended == 1 && window.handler.in_order;
                if (way == 0) {
                    Pump(150);
                    followed_lane = whole_so_far && window.Morph() == 1.0;
                } else {
                    Pump(500);
                    waited = middle && window.Morph() == dragged;
                    window.Play(one_block, 1.0);
                    Pump(150);
                    followed_late = whole_so_far && window.Morph() == 1.0 && window.handler.begun == 1;
                }
            }
            window.Close();
        }
    }
    Report(held && followed_lane && waited && followed_late,
           "Morph's bar against a lane that overrides it: held, the window keeps its value %d; let go after the lane was heard, it "
           "follows the lane %d; let go with nothing heard since the bar's last value, it keeps that value %d until the lane's next "
           "block %d; one whole gesture for the host each time",
           held, followed_lane, waited, followed_late);

    // The host gives the controller another handler during a sweep: the new one gets a whole gesture (X5 of the review).
    bool handed_over = false;
    {
        Handler second;
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            ClickAt(window.child, kStrip.morph(8));        // 2 s
            ClickAt(window.child, kStrip.morph(12));        // To B
            Pump(500);
            window.plugin.controller->lpVtbl->setComponentHandler(window.plugin.controller, second.AsHandler());
            Pump(2500);
            handed_over = second.begun == 1 && second.ended == 1 && second.in_order;
        }
        window.Close();
    }
    Report(handed_over, "another handler during a sweep gets one whole gesture of Morph's");

    // S-04: Host sync on, the host's time signature 3/4 at 120 BPM: a sweep of 1 bar takes 1.5 s; when the host gives no
    // time signature any more, 2 s (4/4).
    double in_three = -1.0, in_four = -1.0;
    {
        auto synced = with_ends;
        synced[StateBytes(611, false, 0, std::vector<ControlBytes>(8)).size() - 4] = 1;     // Sync to host: on
        MorphWindow window;
        if (window.Open(module, host, synced)) {
            Stereo one_block;
            one_block.Resize(512);
            Steinberg_Vst_ProcessContext context = {};
            context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid | Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid;
            context.sampleRate = 48000.0;
            context.tempo = 120.0;
            context.timeSigNumerator = 3;
            context.timeSigDenominator = 4;
            LARGE_INTEGER frequency = {};
            QueryPerformanceFrequency(&frequency);
            const auto sweep = [&](int key, double target) {
                LARGE_INTEGER start = {}, now = {};
                window.handler.Forget();
                QueryPerformanceCounter(&start);
                ClickAt(window.child, kStrip.morph(key));
                for (;;) {
                    MSG message;
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                    QueryPerformanceCounter(&now);
                    const double seconds = static_cast<double>(now.QuadPart - start.QuadPart) / static_cast<double>(frequency.QuadPart);
                    if (window.handler.ended > 0 && window.Morph() == target) return seconds;
                    if (seconds > 4.0) return -1.0;
                    Sleep(1);
                }
            };
            window.Play(one_block, -1.0, kExpressionParameter + 1, &context);
            ClickAt(window.child, kStrip.morph(14));        // 1 bar
            in_three = sweep(12, 1.0);              // To B
            context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
            window.Play(one_block, -1.0, kExpressionParameter + 1, &context);
            in_four = sweep(11, 0.0);               // To A
        }
        window.Close();
    }
    Report(std::fabs(in_three - 1.5) <= 0.1 && std::fabs(in_four - 2.0) <= 0.1,
           "S-04 a sweep of 1 bar at 120 BPM with Host sync: in the host's 3/4 %.3f s (1.5), once it gives no time signature %.3f s (2)",
           in_three, in_four);

    // ---- the third round (the reviews of c18f10a): who leads Morph's position - the table in the spec, section 9 ------
    // Projects opened anew and played from scratch: a second of silence, then the test sound.
    Stereo late_music;
    {
        const Stereo late = TestSound(48000.0, 2.0);
        late_music.Resize(late.size() + 48000);
        std::copy(late.left.begin(), late.left.end(), late_music.left.begin() + 48000);
        std::copy(late.right.begin(), late.right.end(), late_music.right.begin() + 48000);
    }
    LanePlay by_512;
    const LanePoints no_lane;
    const auto reopened = [&](const std::vector<unsigned char>& saved) {
        return saved.empty() ? Stereo{} : RenderLane(module, host, saved, late_music, 48000.0, by_512, no_lane);
    };
    const auto bits_same = [](const Stereo& one, const Stereo& other) {
        return one.size() > 0 && one.size() == other.size() && Compare(one, other).samples == 0 && Peak(one) > 0.0001;
    };
    const auto apart = [](const Stereo& one, const Stereo& other) {
        return one.size() == 0 || one.size() != other.size() ? std::string("-") : std::to_string(Compare(one, other).samples);
    };
    const auto saved_morph = [](const std::vector<unsigned char>& state) {
        for (std::size_t at = 0; at + 8 <= state.size(); ++at) {
            if (std::memcmp(state.data() + at, "MR01", 4) == 0) {
                float position = 0.0f;
                std::memcpy(&position, state.data() + at + 4, 4);
                return position;
            }
        }
        return -1.0f;
    };
    const Stereo project_a = reopened(with_ends);
    const Stereo project_b = reopened(StateBytes(611, false, 0, std::vector<ControlBytes>(8), {{611, b}}));
    Stereo lane_block;
    lane_block.Resize(512);

    // X8 (R-10): the lane takes Morph to B (the processor alone) and stops; right away the window hands over something
    // that does not touch Morph (the sweep's length); the host plays on with blocks of no point. The window still follows
    // the blend that plays: shown at B, and the project saved opens playing B.
    double x8_shown = -1.0;
    std::vector<unsigned char> x8_saved;
    {
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            window.Play(silence, 1.0);
            ClickAt(window.child, kStrip.morph(9));       // 8 s
            window.Play(silence);
            Pump(300);
            window.Play(silence);
            Pump(300);
            x8_shown = window.Morph();
            x8_saved = window.plugin.State();
        }
        window.Close();
    }
    const Stereo x8_played = reopened(x8_saved);
    Report(x8_shown == 1.0 && bits_same(x8_played, project_b),
           "X8 the lane takes Morph to B and stops, the window hands over something else (8 s) before it looks: it follows still "
           "(shown %.2f), the project saved plays B (%s apart)",
           x8_shown, apart(x8_played, project_b).c_str());

    // X9 (R-09; the author's decision of 21.12.2026, variant 3 - Undo and Redo never move Morph): an edit by hand at A
    // (Ping Pong), the lane takes Morph to B, Undo. Morph stays at B (shown 1, the host told nothing) and the blend at B
    // plays: the bits of Morph at B with no Undo; the lane at A then plays the bits of the lane at A with no Undo; the
    // project saved after the Undo is at B and plays B. The same with Undo before the window has looked at the lane, and
    // for Redo: the edit undone at A, the lane to B, Redo.
    struct Stepped {
        double shown = -1.0;
        int restarts = -1, edits = -1;
        bool done = false;
        std::vector<unsigned char> saved;
        Stereo out;
    };
    // way 0: no Undo; 1: Undo once the window has looked; 2: Undo before it looks; 3: Undo at A, the lane to B, Redo.
    const auto edit_lane_undo = [&](int way, double after) {
        MorphWindow window;
        Stepped step;
        if (window.Open(module, host, with_ends)) {
            apply_pattern(window);
            Pump(150);
            if (way == 3) {
                step.done = window.Undo();
                Pump(150);
            }
            window.Play(silence, 1.0);
            if (way != 2) Pump(300);
            const int restarts = window.handler.restarts;
            window.handler.Forget();
            if (way == 1 || way == 2) step.done = window.Undo();
            if (way == 3) step.done = step.done && window.Redo();
            Pump(150);
            step.shown = window.Morph();
            step.restarts = window.handler.restarts - restarts;
            step.edits = window.handler.begun + window.handler.performed;
            step.saved = window.plugin.State();
            step.out = window.Play(music, after);
        }
        window.Close();
        return step;
    };
    const Stepped x9_stay_b = edit_lane_undo(0, -1.0), x9_lane_a = edit_lane_undo(0, 0.0);
    int x9_kept = 0;
    std::string x9_said;
    for (int way = 1; way <= 3; ++way) {
        const Stepped quiet = edit_lane_undo(way, -1.0);
        const Stepped to_a = edit_lane_undo(way, 0.0);
        const Stereo saved_played = reopened(quiet.saved);
        const bool kept = quiet.done && quiet.shown == 1.0 && quiet.restarts == 0 && quiet.edits == 0 && bits_same(quiet.out, x9_stay_b.out)
            && to_a.done && bits_same(to_a.out, x9_lane_a.out) && saved_morph(quiet.saved) == 1.0f && bits_same(saved_played, project_b);
        x9_kept += kept ? 1 : 0;
        char said[256];
        std::snprintf(said, sizeof(said), "%s%s: shown %.2f, told %d, against B %s, the lane at A against A %s, saved at %.2f plays B %s",
                      x9_said.empty() ? "" : "; ", way == 1 ? "Undo" : way == 2 ? "Undo before a look" : "Redo", quiet.shown,
                      quiet.restarts, apart(quiet.out, x9_stay_b.out).c_str(), apart(to_a.out, x9_lane_a.out).c_str(),
                      saved_morph(quiet.saved), apart(saved_played, project_b).c_str());
        x9_said += said;
    }
    Report(x9_kept == 3, "X9 an edit by hand at A, the lane takes Morph to B, then Undo or Redo: Morph stays at B, the host hears "
                         "nothing, the blend at B plays (%d/3: %s)",
           x9_kept, x9_said.c_str());

    // D1 (R-01 of the parallel review): Capture A (the draft is end A), the switches from the middle to the end (a step),
    // the lane takes Morph to B, Undo - or Undo and Redo: Morph stays with the lane (B), the host hears nothing, and the
    // lane at A then plays the bits of the same with no Undo (the switches never changed; the switch kept).
    // way 0: no switch step; 1: the step, Undo; 2: the step, Undo, Redo; 3: the step kept.
    const auto switches_then_lane = [&](int way) {
        MorphWindow window;
        Stepped step;
        if (window.Open(module, host, with_ends)) {
            ClickAt(window.child, kStrip.morph(0));        // Capture A
            if (way != 0) ClickAt(window.child, kStrip.morph(6));     // At end
            Pump(100);
            window.Play(silence, 1.0);
            Pump(300);
            const int restarts = window.handler.restarts;
            window.handler.Forget();
            step.done = way == 0 || way == 3 || window.Undo();
            if (way == 2) step.done = step.done && window.Redo();
            Pump(150);
            step.shown = window.Morph();
            step.restarts = window.handler.restarts - restarts;
            step.out = window.Play(music, 0.0);
        }
        window.Close();
        return step;
    };
    const Stepped d1_never = switches_then_lane(0), d1_undo = switches_then_lane(1), d1_redo = switches_then_lane(2),
                  d1_kept = switches_then_lane(3);
    const bool d1_undone = d1_undo.done && d1_undo.shown == 1.0 && d1_undo.restarts == 0 && bits_same(d1_undo.out, d1_never.out);
    const bool d1_redone = d1_redo.done && d1_redo.shown == 1.0 && d1_redo.restarts == 0 && bits_same(d1_redo.out, d1_kept.out);
    Report(d1_undone && d1_redone,
           "D1 the switches to the end (a step), the lane takes Morph to B, Undo: Morph stays at B (%.2f), the host told %d, the lane at A "
           "plays the bits of never switching (%s apart); Redo: %.2f, told %d, the bits of the switch kept (%s apart)",
           d1_undo.shown, d1_undo.restarts, apart(d1_undo.out, d1_never.out).c_str(), d1_redo.shown, d1_redo.restarts,
           apart(d1_redo.out, d1_kept.out).c_str());

    // D2 (R-01 of the parallel review): the lane at 0.3, Capture B (a step), the lane at 0.6, Undo - or Undo and Redo:
    // Morph stays with the lane (0.6), the host hears nothing, and the lane at 0.3 then plays the bits of the same with no
    // Undo (no Capture at all; the Capture kept).
    const auto capture_then_lane = [&](int way) {
        MorphWindow window;
        Stepped step;
        if (window.Open(module, host, with_ends)) {
            window.Play(silence, 0.3);
            Pump(300);
            if (way != 0) ClickAt(window.child, kStrip.morph(1));    // Capture B
            Pump(100);
            window.Play(silence, 0.6);
            Pump(300);
            const int restarts = window.handler.restarts;
            window.handler.Forget();
            step.done = way == 0 || way == 3 || window.Undo();
            if (way == 2) step.done = step.done && window.Redo();
            Pump(150);
            step.shown = window.Morph();
            step.restarts = window.handler.restarts - restarts;
            step.out = window.Play(music, 0.3);
        }
        window.Close();
        return step;
    };
    const Stepped d2_never = capture_then_lane(0), d2_undo = capture_then_lane(1), d2_redo = capture_then_lane(2),
                  d2_kept = capture_then_lane(3);
    const auto at_lane = [](double shown) { return std::fabs(shown - 0.6) < 1e-6; };
    const bool d2_undone = d2_undo.done && at_lane(d2_undo.shown) && d2_undo.restarts == 0 && bits_same(d2_undo.out, d2_never.out);
    const bool d2_redone = d2_redo.done && at_lane(d2_redo.shown) && d2_redo.restarts == 0 && bits_same(d2_redo.out, d2_kept.out);
    Report(d2_undone && d2_redone,
           "D2 the lane at 0.3, Capture B (a step), the lane at 0.6, Undo: Morph stays at 0.6 (%.2f), the host told %d, the lane at 0.3 "
           "plays the bits of no Capture (%s apart); Redo: %.2f, told %d, the bits of the Capture kept (%s apart)",
           d2_undo.shown, d2_undo.restarts, apart(d2_undo.out, d2_never.out).c_str(), d2_redo.shown, d2_redo.restarts,
           apart(d2_redo.out, d2_kept.out).c_str());

    // D3 (R-02 of the parallel review): the bar dragged to the middle, the window closed at once, the lane (the processor
    // alone) takes Morph to B, the project saved right away - with no save before, or after three: it is saved at B and
    // opens playing B, however seldom the window has looked and however often the host has saved.
    int d3_kept = 0;
    std::string d3_said;
    for (const int saves : {0, 3}) {
        std::vector<unsigned char> saved;
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            DragFrom(window.child, kStrip.bar(0.0), kStrip.bar(0.5));
            window.CloseView();
            window.Play(silence, 1.0);
            for (int save = 0; save < saves; ++save) window.plugin.State();
            saved = window.plugin.State();
        }
        window.Close();
        const Stereo played = reopened(saved);
        d3_kept += saved_morph(saved) == 1.0f && bits_same(played, project_b) ? 1 : 0;
        char said[96];
        std::snprintf(said, sizeof(said), "%s%d save(s) before: at %.2f, against B %s", d3_said.empty() ? "" : "; ", saves, saved_morph(saved),
                      apart(played, project_b).c_str());
        d3_said += said;
    }
    Report(d3_kept == 2, "D3 the bar dragged, the window closed at once, the lane takes Morph to B, the project saved at once: "
                         "saved at B and plays B (%s)",
           d3_said.c_str());

    // Undo of a Capture that leaves fewer than two ends (variant 3): the step's draft plays. Capture A, Ping Pong (the
    // draft), Capture B, the lane to 0.5, Undo: one end left - the Ping Pong draft plays, the bits of never capturing B.
    const auto fewer_ends = [&](bool capture_b) {
        MorphWindow window;
        Stepped step;
        if (window.Open(module, host, StateBytes(611, false, 0))) {
            ClickAt(window.child, kStrip.morph(0));        // Capture A
            apply_pattern(window);
            if (capture_b) ClickAt(window.child, kStrip.morph(1));   // Capture B
            Pump(100);
            window.Play(silence, 0.5);
            Pump(300);
            step.done = !capture_b || window.Undo();
            Pump(150);
            window.Play(silence);                   // what the Undo changed settles
            step.out = window.Play(music);
        }
        window.Close();
        return step;
    };
    const Stepped one_end = fewer_ends(true), never_b = fewer_ends(false);
    Report(one_end.done && bits_same(one_end.out, never_b.out),
           "Undo of Capture B after the lane moved Morph, one end left: the step's draft plays - the bits of never capturing B (%s apart)",
           apart(one_end.out, never_b.out).c_str());

    // N10: Expression -> Morph on, the pedal at the heel (Morph at A); an edit by hand; the host tells the controller
    // Expression's value where Morph stands: nothing moves - the edit stays, in the sound and in the project saved.
    constexpr std::uint32_t kPedalMovesMorph = 1u << 8;
    const auto pedal_still = [&](bool told, std::vector<unsigned char>* saved) {
        MorphWindow window;
        Stereo out;
        if (window.Open(module, host, MorphStateBytes(611, a, b, 0.0f, 1, {0, 0, 0, 0}, 0.0f, kPedalMovesMorph))) {
            apply_pattern(window);
            Pump(150);
            if (told) window.plugin.controller->lpVtbl->setParamNormalized(window.plugin.controller, kExpressionParameter, 0.0);
            Pump(300);
            *saved = window.plugin.State();
            out = window.Play(music);
        }
        window.Close();
        return out;
    };
    std::vector<unsigned char> pedal_told, pedal_untold;
    const Stereo pedal_with = pedal_still(true, &pedal_told), pedal_without = pedal_still(false, &pedal_untold);
    Report(bits_same(pedal_with, pedal_without) && !pedal_told.empty() && pedal_told == pedal_untold,
           "N10 Expression -> Morph, an edit by hand, then Expression's value where Morph stands to the controller: the edit stays (%s "
           "apart, the project %s)",
           apart(pedal_with, pedal_without).c_str(), pedal_told == pedal_untold ? "the same" : "differs");

    // N09: an edit by hand at A, then the lane away to B and back to A within one look of the window: the processor's blend
    // holds A again, so the window and the project follow it - the edit is gone there as from the sound; the project
    // saved plays the project at A.
    double n09_shown = -1.0;
    std::vector<unsigned char> n09_saved;
    {
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            apply_pattern(window);
            Pump(150);
            window.Play(lane_block, 1.0);
            window.Play(lane_block, 0.0);
            Pump(300);
            n09_shown = window.Morph();
            n09_saved = window.plugin.State();
        }
        window.Close();
    }
    const Stereo n09_played = reopened(n09_saved);
    Report(n09_shown == 0.0 && bits_same(n09_played, project_a),
           "N09 an edit by hand at A, the lane to B and back to A between two looks: the window follows the blend (shown %.2f), the "
           "project saved plays A (%s apart)",
           n09_shown, apart(n09_played, project_a).c_str());

    // M18: both ends the same sound (Capture A and Capture B of one draft); the lane at 0.5 (the processor alone); Capture
    // A - the same sound at another place: Morph goes to A for the processor too, the host is told once, and the window
    // stays at A while the host plays on. Then an edit by hand and the lane at 0.5 again: for the processor that is a move
    // from A - the blend takes the sound over, the window follows (0.5) and the project saved plays the ends' sound, not
    // the edit. (The blend at 0.5 is not the captured end to the last field, so this Capture still counts as new ends:
    // the jump of PinMorph with the ends unchanged is not reached here.)
    double m18_shown = -1.0, m18_moved = -1.0;
    int m18_restarts = -1;
    std::vector<unsigned char> m18_saved;
    {
        MorphWindow window;
        if (window.Open(module, host, MorphStateBytes(611, a, a, 0.0f))) {
            ClickAt(window.child, kStrip.morph(0));        // Capture A
            ClickAt(window.child, kStrip.morph(1));       // Capture B: the same draft at both ends
            Pump(100);
            window.Play(lane_block, 0.5);
            Pump(150);
            const int restarts = window.handler.restarts;
            ClickAt(window.child, kStrip.morph(0));        // Capture A
            Pump(100);
            window.Play(silence);
            Pump(300);
            m18_shown = window.Morph();
            m18_restarts = window.handler.restarts - restarts;
            apply_pattern(window);
            Pump(150);
            window.Play(lane_block, 0.5);
            Pump(300);
            m18_moved = window.Morph();
            m18_saved = window.plugin.State();
        }
        window.Close();
    }
    const Stereo m18_played = reopened(m18_saved);
    Report(m18_shown == 0.0 && m18_restarts == 1 && m18_moved == 0.5 && bits_same(m18_played, project_a),
           "M18 both ends the same, the lane at 0.5, Capture A: Morph goes to A for the processor too - the window stays there while "
           "the host plays on (%.2f) - and the host is told once (%d); an edit by hand, the lane at 0.5: Morph moved from A, the "
           "window follows (%.2f), the project saved plays the ends' sound (%s apart)",
           m18_shown, m18_restarts, m18_moved, apart(m18_played, project_a).c_str());

    // The tail of the lane's last ramp: a ramp to B through a whole block reaches B on the grid only in the next one. An
    // edit by hand in between, then a block with no point: the processor's Morph still moves - its blend takes the sound
    // over again -, so the window follows it (B) and the project saved plays B, not the edit.
    double tail_shown = -1.0;
    std::vector<unsigned char> tail_saved;
    {
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            Stereo out;
            out.Resize(512);
            Changes ramp;
            ramp.Ramp(kExpressionParameter + 1, 0.0, 511, 1.0);
            window.plugin.Play(lane_block.left.data(), lane_block.right.data(), out.left.data(), out.right.data(), 512, &ramp,
                               nullptr, nullptr);
            Pump(300);
            apply_pattern(window);
            Pump(150);
            window.Play(lane_block);
            Pump(300);
            tail_shown = window.Morph();
            tail_saved = window.plugin.State();
        }
        window.Close();
    }
    const Stereo tail_played = reopened(tail_saved);
    Report(tail_shown == 1.0 && bits_same(tail_played, project_b),
           "an edit by hand while the lane's last ramp to B ends on the grid in the next block (no point there): the processor's "
           "blend takes the sound over, the window follows (%.2f), the project saved plays B (%s apart)",
           tail_shown, apart(tail_played, project_b).c_str());

    // A step that changes the ends or the switches while Morph stands still (variant 3, as the author's rule has it): an
    // edit by hand at A, the switches to the end (a step), Undo - Morph stays at A, and what plays is the blend of the ends
    // restored there (end A), not the edit; the project saved plays A.
    double switch_shown = -1.0;
    bool switch_undone = false;
    std::vector<unsigned char> switch_saved;
    {
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            apply_pattern(window);
            Pump(150);
            ClickAt(window.child, kStrip.morph(6));        // At end
            Pump(100);
            switch_undone = window.Undo();
            Pump(150);
            switch_shown = window.Morph();
            switch_saved = window.plugin.State();
        }
        window.Close();
    }
    const Stereo switch_played = reopened(switch_saved);
    Report(switch_undone && switch_shown == 0.0 && bits_same(switch_played, project_a),
           "Undo of the switches changed after an edit by hand, Morph standing at A: Morph stays (%.2f), the blend of the ends "
           "restored plays - the project saved plays A (%s apart), not the edit",
           switch_shown, apart(switch_played, project_a).c_str());

    // X11 (R-13 of the review of 7469421): the lane (the processor alone) takes Morph to 0.5 and the window follows; one
    // more block takes it on to 0.8; right then the host recalls a project - Morph at A, an edit by hand - and the window
    // looks before the processor's next block, while the processor still says its blend holds the sound. After a recall
    // the window leads until Morph moves in the processor (PostAll): Morph stays at A, the project saved is the one
    // recalled and plays as the same recall with no lane before it - the blend does not overwrite it.
    std::vector<unsigned char> x11_recalled;
    {
        MorphWindow window;
        if (window.Open(module, host, with_ends)) {
            apply_pattern(window);
            Pump(150);
            x11_recalled = window.plugin.State();
        }
        window.Close();
    }
    struct Recalled {
        double before = -1.0, shown = -1.0;
        std::vector<unsigned char> state;
        Stereo out;
    };
    const auto recall_while_following = [&](bool following) {
        Recalled run;
        MorphWindow window;
        if (!x11_recalled.empty() && window.Open(module, host, with_ends)) {
            window.Play(silence, following ? 0.5 : -1.0);
            Pump(300);
            window.Play(lane_block, following ? 0.8 : -1.0);
            run.before = window.Morph();
            window.plugin.RecallState(x11_recalled);
            Pump(300);
            run.shown = window.Morph();
            run.state = window.plugin.State();
            run.out = window.Play(music);
        }
        window.Close();
        return run;
    };
    const Recalled x11 = recall_while_following(true);
    const Recalled x11_still = recall_while_following(false);
    const bool x11_same_project = !x11.state.empty() && x11.state == x11_still.state;
    Report(x11.before > 0.0 && x11.shown == 0.0 && x11_same_project && bits_same(x11.out, x11_still.out),
           "X11 the window follows the lane (%.2f), one more block to 0.8, the host recalls a project at A with an edit and the window "
           "looks before the next block: Morph stays at A (%.2f), the project saved is the one recalled %d, the sound that of the recall "
           "with no lane before it (%s apart)",
           x11.before, x11.shown, x11_same_project, apart(x11.out, x11_still.out).c_str());
}
#endif

#if defined(_WIN32)
/// The author's report of 23.12.2026 on 0.8 in Cubase 16 (EX-01, EX-02), in Modern, a host that gives the window's edits to
/// process(). EX-01: the key "-> Morph" of the EXPRESSION strip changes no sound - Expression goes to where Morph stands,
/// in one gesture, and Morph stays; Undo gives everything back, Redo the same again; switched off by the key, Expression
/// goes to its middle and Morph stays. Before, Morph jumped to where the pedal stood - from A to 50 %, with B's routing - and
/// neither Undo nor the key brought A back. EX-02 (the author's decision 24): one model in every preset - all eight EXP marks
/// are there, in 712 Delay Time's lit from the start; a click takes it back, another sets one, each a step of Undo; each
/// preset has its own, the project keeps them; while Expression moves Morph they are outlines and still can be clicked.
void CheckExpressionSwitch(Module& module, HostContext& host, const Paths& paths) {
    const ud::Patch a = ud::kPedalPatches.patch[PlaceOfName("011")];
    const ud::Patch b = ud::kPedalPatches.patch[PlaceOfName("712")];
    const Stereo music = TestSound(48000.0, 1.0);
    constexpr Steinberg_Vst_ParamID kMorph = kExpressionParameter + 1;
    const auto value = [](MorphWindow& window, Steinberg_Vst_ParamID id) {
        return window.plugin.controller->lpVtbl->getParamNormalized(window.plugin.controller, id);
    };
    // One run: Morph at `position`, the key pressed `presses` times, then the host's Expression and the music.
    struct Run {
        bool open = false, one_gesture = false;
        double morph = -1.0, expression = -1.0;
        std::vector<unsigned char> state;
        Stereo out;
    };
    const auto run = [&](float position, int presses) {
        Run result;
        MorphWindow window;
        if (window.Open(module, host, MorphStateBytes(712, a, b, position))) {
            result.open = true;
            window.Play(music, position, kMorph);       // Morph's lane at its place: the blend holds the sound
            OpenPage(window.child, 0);             // Macros
            window.handler.Forget();
            for (int press = 0; press < presses; ++press) {
                SwitchExpressionMorph(window.child);        // -> Morph
                window.Play(music, value(window, kExpressionParameter), kExpressionParameter);
            }
            result.one_gesture = window.handler.begun == presses && window.handler.ended == presses && window.handler.in_order;
            if (presses == 0) window.Play(music, value(window, kExpressionParameter), kExpressionParameter);
            if (presses == 1) window.Play(music);       // as long as the run of two
            if (presses == 0) window.Play(music);
            Pump(100);
            result.morph = window.Morph();
            result.expression = value(window, kExpressionParameter);
            result.state = window.plugin.State();
            result.out = window.Play(music);
        }
        window.Close();
        return result;
    };
    int on_right = 0, off_right = 0;
    std::string seen;
    for (const float position : {0.0f, 0.3f, 1.0f}) {
        const Run never = run(position, 0), on = run(position, 1), off = run(position, 2);
        const auto same = [&](const Run& one) {
            return one.open && one.morph == static_cast<double>(position) && one.out.size() > 0 && Compare(one.out, never.out).samples == 0;
        };
        on_right += same(on) && on.one_gesture && on.expression == static_cast<double>(position) ? 1 : 0;
        off_right += same(off) && off.one_gesture && off.expression == 0.5 ? 1 : 0;
        char line[96];
        std::snprintf(line, sizeof(line), " %.1f: on %.2f/%.2f off %.2f/%.2f", static_cast<double>(position), on.morph, on.expression, off.morph, off.expression);
        seen += line;
    }
    Report(on_right == 3 && off_right == 3,
           "EX-01 the menu's Expression moves Morph, Morph at 0, 30 and 100 %%: chosen, Morph stays and Expression goes there in one gesture, the bits "
           "of leaving it (%d/3); chosen again, Morph stays and Expression goes to 50 %%, the same bits (%d/3) - Morph/Expression%s",
           on_right, off_right, seen.c_str());

    // Undo and Redo, the wheel, and a switch without two ends.
    {
        bool undone = false, redone = false, wheel_rests = false, wheel_back = false, alone = false;
        MorphWindow window;
        if (window.Open(module, host, MorphStateBytes(712, a, b, 0.0f))) {
            OpenPage(window.child, 0);
            const auto before = window.plugin.State();
            SwitchExpressionMorph(window.child);
            const auto on = window.plugin.State();
            window.Undo();
            undone = window.plugin.State() == before && value(window, kExpressionParameter) == 0.5 && window.Morph() == 0.0;
            window.Redo();
            redone = window.plugin.State() == on && on != before && value(window, kExpressionParameter) == 0.0 && window.Morph() == 0.0;
            window.Play(music, 0.8, kMorph);            // the wheel, while Expression moves Morph
            Pump(100);
            wheel_rests = window.Morph() == 0.0;
            SwitchExpressionMorph(window.child);
            window.Play(music, 0.8, kMorph);
            Pump(100);
            const bool up = std::fabs(window.Morph() - 0.8) < 1e-6;
            window.Play(music, 0.0, kMorph);
            Pump(100);
            wheel_back = up && window.Morph() == 0.0;
        }
        window.Close();
        MorphWindow bare;
        if (bare.Open(module, host, StateBytes(712, false, 0))) {
            OpenPage(bare.child, 0);
            bare.handler.Forget();
            SwitchExpressionMorph(bare.child);
            alone = bare.handler.performed == 0 && value(bare, kExpressionParameter) == 0.5;
        }
        bare.Close();
        Report(undone && redone && wheel_rests && wheel_back && alone,
               "EX-01 Undo of the switch gives the project back byte for byte, Expression at 50 %% and Morph at A (%d), Redo the switch "
               "again (%d); Morph's lane, the mod wheel, rests while it is on (%d) and brings A back when it is off (%d); without "
               "two ends Expression stays where it is (%d)", undone, redone, wheel_rests, wheel_back, alone);
    }

    // The marks: a mark is there when its place on the card is not plain; lit when it is filled brightly, dimmed when it is
    // filled but far darker: it is set and rests.
    {
        const auto tag = [](int card) { return StripPlaces{3}.mark(card); };
        unsigned dimmed = 0;
        const auto marks = [&](HWND child, unsigned& lit) {
            const Picture picture = PictureOf(child, false);
            const auto apart = [](COLORREF one, COLORREF other) {
                return std::abs(GetRValue(one) - GetRValue(other)) + std::abs(GetGValue(one) - GetGValue(other)) + std::abs(GetBValue(one) - GetBValue(other));
            };
            int there = 0;
            lit = dimmed = 0;
            for (int card = 0; card < 8; ++card) {
                const Place at = tag(card);
                const COLORREF paper = ColourAt(picture, at.x + 24, at.y);      // the card beside the mark
                int other = 0;
                for (int x = -20; x <= 20; ++x) other += ColourAt(picture, at.x + x, at.y) != paper ? 1 : 0;
                there += other > 4 ? 1 : 0;
                const int left = apart(ColourAt(picture, at.x - 15, at.y - 5), paper), right = apart(ColourAt(picture, at.x + 14, at.y + 4), paper);
                if (left > 200 && right > 200) lit |= 1u << card;
                else if (left > 30 && right > 30) dimmed |= 1u << card;
            }
            return there;
        };
        const auto save = [&](HWND child, const char* name) {
            const Picture picture = PictureOf(child, false);
            png::WriteRgb(paths.folder + "\\" + name, picture.rgb.data(), picture.width, picture.height);
        };
        const auto click = [&](HWND child, int card) { ClickAt(child, tag(card).x, tag(card).y); };
        const auto says = [](Instance& plugin) {
            Steinberg_Vst_String128 text = {};
            plugin.controller->lpVtbl->getParamStringByValue(plugin.controller, kExpressionParameter, 0.63, text);
            return Narrow(text);
        };
        const auto choose = [](Instance& plugin, const char* number) {
            plugin.controller->lpVtbl->setParamNormalized(plugin.controller, kPatchParameter, NormalizedOf(PlaceOfName(number)));
        };
        // The project played by a new instance, Expression standing at `expression` from its first block.
        const auto fresh = [&](const std::vector<unsigned char>& state, double expression) {
            Instance plugin;
            Stereo out;
            if (plugin.Make(module, host, nullptr) && plugin.RecallState(state) && plugin.Start(48000.0)) {
                out.Resize(music.size());
                for (std::size_t at = 0; at < music.size(); at += 512) {
                    const int count = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                    Changes changes;
                    if (at == 0) changes.Add(kExpressionParameter, expression);
                    plugin.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes);
                }
                plugin.Stop();
            }
            plugin.Free();
            return out;
        };
        constexpr unsigned kTime = 1u << 1, kSpace = 1u << 0, kFeedback = 1u << 4, kRate = 1u << 6;
        int there[5] = {};
        unsigned lit[5] = {};
        bool undone = false, redone = false, toe_silent = false, toe_moved = false;
        std::string first, released, both, plain, tagged, back;
        std::vector<unsigned char> kept;
        MorphWindow window;
        if (window.Open(module, host, StateBytes(712, false, 0))) {
            OpenPage(window.child, 0);             // Macros
            there[0] = marks(window.child, lit[0]);
            first = says(window.plugin);
            save(window.child, "expression_marks_712.png");
            const auto before = window.plugin.State();
            click(window.child, 1);                     // Delay Time taken back
            there[1] = marks(window.child, lit[1]);
            released = says(window.plugin);
            const auto after = window.plugin.State();
            window.Undo();
            undone = window.plugin.State() == before && after != before && says(window.plugin) == first;
            window.Redo();
            redone = window.plugin.State() == after && says(window.plugin) == released;
            const Stereo toe = fresh(before, 1.0), middle = fresh(before, 0.5), toe_released = fresh(after, 1.0);
            toe_moved = middle.size() > 0 && Compare(toe, middle).samples > 0;
            toe_silent = toe_released.size() > 0 && Compare(toe_released, middle).samples == 0;
            click(window.child, 0);                     // Space and Rate instead
            click(window.child, 6);
            there[2] = marks(window.child, lit[2]);
            both = says(window.plugin);
            choose(window.plugin, "011");               // another preset has its own: none from the start
            window.Play(music);
            Pump(100);
            there[3] = marks(window.child, lit[3]);
            plain = says(window.plugin);
            click(window.child, 4);
            tagged = says(window.plugin);
            choose(window.plugin, "712");
            window.Play(music);
            Pump(100);
            there[4] = marks(window.child, lit[4]);
            back = says(window.plugin);
            kept = window.plugin.State();
        }
        window.Close();
        Report(there[0] == 8 && lit[0] == kTime && first == "Delay Time 63%" && toe_moved && there[1] == 8 && lit[1] == 0 && released == "63%"
                   && toe_silent && undone && redone,
               "EX-02 712 shows %d EXP marks of 8, lit %#x (Delay Time: 0x2), \"%s\", the toe heard (%d); a click takes it back: lit %#x, "
               "\"%s\", the toe plays the middle's bits (%d); a step of Undo (%d) and Redo (%d)",
               there[0], lit[0], first.c_str(), toe_moved, lit[1], released.c_str(), toe_silent, undone, redone);
        std::string kept_first, kept_other;
        {
            Instance other;
            if (!kept.empty() && other.Make(module, host, nullptr) && other.RecallState(kept)) {
                kept_first = says(other);
                choose(other, "011");
                kept_other = says(other);
            }
            other.Free();
        }
        Report(there[2] == 8 && lit[2] == (kSpace | kRate) && both == "Space + Rate 63%" && there[3] == 8 && lit[3] == 0 && plain == "63%"
                   && tagged == "Feedback 63%" && there[4] == 8 && lit[4] == (kSpace | kRate) && back == both && kept_first == both
                   && kept_other == tagged,
               "EX-02 the marks are the preset's: 712 with Space and Rate \"%s\", 011 none \"%s\", then \"%s\", 712 again \"%s\" (lit %#x); "
               "the project keeps both: \"%s\", \"%s\"",
               both.c_str(), plain.c_str(), tagged.c_str(), back.c_str(), lit[4], kept_first.c_str(), kept_other.c_str());

        // At once, in what plays: the pedal at the toe, Delay Time's mark clicked in the window - another sound than without.
        // And Undo of it as well.
        const auto live = [&](bool clicked, bool undo) {
            MorphWindow playing;
            Stereo out;
            if (playing.Open(module, host, StateBytes(712, false, 0))) {
                OpenPage(playing.child, 0);
                playing.Play(music, 1.0, kExpressionParameter);
                if (clicked) click(playing.child, 1);
                out = playing.Play(music);
                if (undo) playing.Undo();
                const Stereo after = playing.Play(music);
                out.left.insert(out.left.end(), after.left.begin(), after.left.end());
                out.right.insert(out.right.end(), after.right.begin(), after.right.end());
            }
            playing.Close();
            return out;
        };
        const auto apart_from = [&](const Stereo& one, const Stereo& other, std::size_t from, std::size_t to) {
            std::size_t samples = 0;
            for (std::size_t n = from; n < to && n < one.size() && n < other.size(); ++n) {
                samples += one.left[n] != other.left[n] || one.right[n] != other.right[n] ? 1 : 0;
            }
            return samples;
        };
        const Stereo live_clicked = live(true, false), live_not = live(false, false), live_undone = live(true, true);
        const std::size_t half = music.size();
        const std::size_t heard = apart_from(live_clicked, live_not, 0, half), undone_before = apart_from(live_clicked, live_undone, 0, half);
        const std::size_t undone_heard = apart_from(live_clicked, live_undone, half, 2 * half);
        Report(live_clicked.size() == 2 * half && heard > 0 && undone_before == 0 && undone_heard > 0,
               "EX-02 712 playing, the pedal at the toe: the click on Delay Time's mark is heard at once (%zu samples apart from no click), "
               "Undo of it too (%zu apart from no Undo, %zu before it)",
               heard, undone_heard, undone_before);

        // While Expression moves Morph the marks rest: the same ones, dimmed (the author, 23.12.2026); clicks still count, and
        // switched off they are lit again.
        int there_led = 0, there_after = 0;
        unsigned lit_led = 0, lit_after = 0, dimmed_led = 0, dimmed_both = 0, dimmed_after = 0;
        bool counted = false;
        MorphWindow led;
        if (led.Open(module, host, MorphStateBytes(712, a, b, 0.0f))) {
            OpenPage(led.child, 0);
            SwitchExpressionMorph(led.child);
            there_led = marks(led.child, lit_led);
            dimmed_led = dimmed;
            save(led.child, "expression_moves_morph.png");
            const auto before = led.plugin.State();
            click(led.child, 4);
            counted = led.plugin.State() != before;
            unsigned none = 0;
            marks(led.child, none);
            dimmed_both = dimmed;
            OpenPage(led.child, 3);                // the Morph page says what moves Morph
            save(led.child, "morph_by_expression.png");
            OpenPage(led.child, 0);
            SwitchExpressionMorph(led.child);
            there_after = marks(led.child, lit_after);
            dimmed_after = dimmed;
            save(led.child, "expression_marks_after_morph.png");
        }
        led.Close();
        Report(there_led == 8 && lit_led == 0u && dimmed_led == kTime && counted && dimmed_both == (kTime | kFeedback) && there_after == 8
                   && lit_after == (kTime | kFeedback) && dimmed_after == 0u,
               "EX-02 while Expression moves Morph the marks rest: %d of 8 shown, lit %#x (none), dimmed %#x (Delay Time: 0x2); a click still "
               "counts (%d), dimmed %#x; switched off, %d of 8, lit again %#x (0x12), dimmed %#x (none)",
               there_led, lit_led, dimmed_led, counted, dimmed_both, there_after, lit_after, dimmed_after);
    }
}

/// R-30 (the review of f2fb5b5, 23.12.2026), as a user does it, in Compact with its mouse and keys: 732 from a project with line
/// 5 alone on 1/8 at 130 (231 ms), the pedal at the toe - its mark makes that 1/4, 462 ms -, Save as ... from the browser, a slot,
/// a name, Return. The bank has the line on 1/4; the host is told of Expression at 50 % in a gesture that is in order; the slot
/// shown sounds as before, and so with the values given back to process() as a host does. One Ctrl+Z: 732 with the pedal at the
/// toe again.
void CheckSaveAsHeard(Module& module, HostContext& host, const Paths& paths) {
    ud::Patch alone = ud::kPedalPatches.patch[PlaceOfName("011")];
    for (int band = 0; band < ud::kBands; ++band) alone.band[band].on = band == 4;
    alone.band[4].depth = alone.band[4].feedback = alone.band[4].pan = 0.0f;
    alone.band[4].time_ms = NoteMsAt(0.125, 130.0);
    alone.direct_level = 0.0f;
    Stereo click;
    click.Resize(512 * 150);
    click.left[24000] = click.right[24000] = 0.5f;
    const auto echo = [](const Stereo& out) {
        std::size_t loudest = 24001;
        for (std::size_t n = loudest; n < out.size(); ++n) {
            loudest = std::fabs(out.left[n]) > std::fabs(out.left[loudest]) ? n : loudest;
        }
        return (static_cast<double>(loudest) - 24000.0) / 48.0;
    };
    MorphWindow window;
    const auto value = [&](Steinberg_Vst_ParamID id) {
        return window.plugin.controller->lpVtbl->getParamNormalized(window.plugin.controller, id);
    };
    int first_empty = 0;
    while (first_empty < 89 && SlotOf(paths.bank, first_empty).used) ++first_empty;
    double before = -1.0, after = -1.0, given_back = -1.0, undone = -1.0, pedal_after = -1.0, pedal_undone = -1.0;
    bool in_bank = false, told = false, shown = false, back = false;
    if (window.Open(module, host, StateBytes(732, false, 0, std::vector<ControlBytes>(8), {{732, alone}}, 6, 404, {}, false,
                                             {TempoBytes(130.0f, 4, kEighth)}), 0)) {
        window.plugin.controller->lpVtbl->setParamNormalized(window.plugin.controller, kExpressionParameter, 1.0);
        before = echo(window.Play(click, 1.0, kExpressionParameter));
        Pump(150);
        window.handler.Forget();
        ClickAt(window.child, kNameX, kTopMiddle);
        ClickAt(window.child, ActionX(1), kActionY);
        ClickRow(window.child, first_empty < 2 ? first_empty : 2);
        TypeKeys(window.view, "Toe");
        window.view->lpVtbl->onKeyDown(window.view, 0, kKeyReturn, 0);
        Pump(150);
        ud::Patch heard = alone;
        heard.band[4].time_ms = NoteMsAt(0.25, 130.0);
        const BankSlot slot = SlotOf(paths.bank, first_empty);
        in_bank = slot.used && slot.name == u"Toe" && slot.patch == PatchBytes(heard) && slot.tempo == TempoBytes(130.0f, 4, kQuarter);
        pedal_after = value(kExpressionParameter);
        shown = value(kPatchParameter) == NormalizedOf(kFactoryPlaces + first_empty);
        told = window.handler.in_order && window.handler.begun == window.handler.ended && window.handler.begun == 2;    // Expression, Patch
        after = echo(window.Play(click, value(kPatchParameter), kPatchParameter));
        given_back = echo(window.Play(click, pedal_after, kExpressionParameter));
        back = window.Undo();
        Pump(100);
        pedal_undone = value(kExpressionParameter);
        back = back && value(kPatchParameter) == NormalizedOf(PlaceOfName("732"));
        window.Play(click, value(kPatchParameter), kPatchParameter);
        undone = echo(window.Play(click, pedal_undone, kExpressionParameter));
    }
    window.Close();
    const auto lasts = [](double ms, double wholes) { return std::fabs(ms - NoteMsAt(wholes, 130.0)) < 0.1; };
    Report(lasts(before, 0.25) && in_bank && told && shown && pedal_after == 0.5 && lasts(after, 0.25) && lasts(given_back, 0.25) && back
               && pedal_undone == 1.0 && lasts(undone, 0.25),
           "R-30 Save as in the window with the pedal at the toe, line 5 on 1/8 at 130: the bank has 1/4 (%d), the host told in order (%d), the slot "
           "shown (%d), Expression at %.2f; %.1f ms before, %.1f after, %.1f with the host's value back; one Ctrl+Z: 732 (%d), Expression at "
           "%.2f, %.1f ms",
           in_bank, told, shown, pedal_after, before, after, given_back, back, pedal_undone, undone);
}
#endif

#if defined(_WIN32)
/// The menu of Morph's bar (M14; UI-04, the author's decision 26): in each layout a right click on the bar, and on no key,
/// opens two lines. "MIDI mod wheel (CC1) moves Morph", ticked at first: a click lets CC1 go - the host told, the project
/// marked changed, one step of Undo that Ctrl+Z and Ctrl+Shift+Z go through, each told -, the sound's state and the bank
/// untouched. "Expression moves Morph": the switch the key -> Morph was - one step, Expression's text "Morph" -, and while it
/// is on the wheel's line is dim, keeps its tick and does nothing. In Modern then, the wheel let go: Capture A, Clear, a
/// demo, its Undo and another preset by the host leave it so.
void CheckModWheelMenu(Module& module, HostContext& host, const Paths& paths) {
    const ud::Patch a = ud::kPedalPatches.patch[PlaceOfName("611")];
    ud::Patch b = a;
    for (ud::BandParams& band : b.band) band.time_ms *= 0.5f;
    const auto project = MorphStateBytes(611, a, b, 0.5f);
    const char* names[5] = {"compact", "wide", "matrix", "modern", "vintage"};
    const auto bank_before = FileBytes(paths.bank);
    for (unsigned mode = 0; mode < 5; ++mode) {
        const StripPlaces at{mode};
        MorphWindow window;
        if (!window.Open(module, host, project, static_cast<int>(mode))) {
            Report(false, "M14 %s: a window", names[mode]);
            window.Close();
            continue;
        }
        Handler& handler = window.handler;
        Instance& plugin = window.plugin;
        auto* controller = plugin.controller;
        Steinberg_IPlugView* view = window.view;
        const HWND child = window.child;
        const auto view_on = ViewStateBytes(mode);
        OpenPage(child, 3, mode);
        const auto save = [&](const char* what, const Picture& picture) {
            png::WriteRgb(paths.folder + "\\morph_menu_" + what + "_" + names[mode] + ".png", picture.rgb.data(), picture.width, picture.height);
        };
        std::uint32_t tab = 4;                          // SP01's number for Morph
        const auto wheel_is = [&](bool on) {
            return CcTableOf(controller, on).Right() && ViewOf(controller) == ViewWithStrip(on ? view_on : ViewWithRecords(view_on, false, true), tab);
        };
        const auto key = [&](int modifiers) { return view->lpVtbl->onKeyDown(view, u'z', 0, static_cast<Steinberg_int16>(modifiers)) == Steinberg_kResultTrue; };
        const auto escape = [&]() { view->lpVtbl->onKeyDown(view, 0, 6, 0); };
        const auto shown = [&]() {
            SendMessageW(child, WM_MOUSELEAVE, 0, 0);
            return PictureOf(child, false);
        };
        const auto menu = [&](const char* what) {
            RightClickAt(child, at.bar(0.5));
            const Picture picture = shown();
            save(what, picture);
            return picture;
        };
        const auto sound = plugin.State();
        const Picture closed = shown();
        const Picture ticked = menu("on");
        escape();
        const double menu_share = ShareApart(closed, ticked);
        RightClickAt(child, at.morph(0).middle());      // Capture A: a key, no menu
        const bool bar_only = ShareApart(closed, shown()) < 0.0005;
        const bool opens = bar_only && menu_share > 0.004 && menu_share < 0.05 && wheel_is(true) && handler.midi_changes == 0;
        const int dirty_before = handler.dirty;
        ChooseInMorphMenu(child, 1, mode);
        const bool off = wheel_is(false) && handler.midi_changes == 1 && handler.dirty > dirty_before && plugin.State() == sound;
        const Picture unticked = menu("off");
        escape();
        const double tick_share = ShareApart(ticked, unticked);
        const bool tick_seen = tick_share > 0.0 && tick_share < 0.002;
        key(4);
        const bool undone = wheel_is(true) && handler.midi_changes == 2;
        key(4);                                         // nothing before it
        const bool one_step = wheel_is(true) && handler.midi_changes == 2;
        key(5);
        const bool redone = wheel_is(false) && handler.midi_changes == 3 && plugin.State() == sound;
        key(4);
        Report(opens && off && tick_seen && undone && one_step && redone && handler.begun == 0 && FileBytes(paths.bank) == bank_before,
               "M14 %s: a right click on Morph's bar (on Capture A none) opens the menu, the wheel ticked, and changes nothing (%d, %.2f %% of the "
               "window); the item lets CC1 go on all channels, tells the host and marks the project changed, the sound's state as it was (%d), "
               "the tick gone (%d); one step of Undo - back on, told (%d, %d), and Redo off, told (%d); no edit of a parameter, no bank written",
               names[mode], opens, 100.0 * menu_share, off, tick_seen, undone, one_step, redone);

        // Expression moves Morph.
        const auto says = [&]() {
            Steinberg_Vst_String128 text = {};
            controller->lpVtbl->getParamStringByValue(controller, kExpressionParameter, 0.63, text);
            return Narrow(text);
        };
        const std::string says_before = says();
        const auto expression = [&]() { return controller->lpVtbl->getParamNormalized(controller, kExpressionParameter); };
        const int dirty_switch = handler.dirty, midi_switch = handler.midi_changes;
        handler.Forget();
        ChooseInMorphMenu(child, 0, mode);
        const auto led = plugin.State();
        const bool switched = led != sound && says() == "Morph 63%" && says_before != "Morph 63%" && handler.dirty > dirty_switch
            && window.Morph() == 0.5 && expression() == 0.5;
        const Picture dim = menu("expression");
        // The dim line: a click does nothing and the menu stays; its tick is there, drawn in the dim ink.
        ClickAt(child, MorphMenuItem(at, 1));
        const bool stays_open = ShareApart(dim, shown()) == 0.0;
        escape();
        const bool rests = stays_open && wheel_is(true) && handler.midi_changes == midi_switch && plugin.State() == led;
        const Place wheel = MorphMenuItem(at, 1);
        const auto brightest = [&](const Picture& picture, int left, int right) {
            int most = 0;
            const COLORREF paper = ColourAt(picture, wheel.x + (at.wide() ? 200 : 170), wheel.y + (at.wide() ? 24 : 20) / 2 - 2);
            for (int y = wheel.y - 7; y <= wheel.y + 7; ++y) {
                for (int x = left; x < right; ++x) {
                    const COLORREF one = ColourAt(picture, x, y);
                    const int apart = std::abs(GetRValue(one) - GetRValue(paper)) + std::abs(GetGValue(one) - GetGValue(paper)) + std::abs(GetBValue(one) - GetBValue(paper));
                    most = apart > most ? apart : most;
                }
            }
            return most;
        };
        const int left = at.bar(0.5).x;
        const int tick_lit = brightest(ticked, left + 3, left + 18), tick_dim = brightest(dim, left + 3, left + 18);
        const int text_lit = brightest(ticked, left + 24, left + 150), text_dim = brightest(dim, left + 24, left + 150);
        const bool dimmed = tick_dim > 60 && 4 * text_dim < 3 * text_lit && tick_lit > 0;
        key(4);
        const bool back = plugin.State() == sound && says() == says_before;
        key(5);
        const bool again = plugin.State() == led && says() == "Morph 63%";
        ChooseInMorphMenu(child, 0, mode);
        const bool off_again = says() == says_before && window.Morph() == 0.5;
        ChooseInMorphMenu(child, 1, mode);              // ... and the wheel's line works again
        const bool wheel_works = wheel_is(false);
        // Where the key -> Morph was, there is Expression's bar: a click there switches nothing.
        const auto before_click = plugin.State();
        ClickAt(child, at.wide() ? 230 : 226, at.top() + 20);
        const bool no_key = plugin.State() == before_click && says() == says_before;
        Report(switched && rests && dimmed && back && again && off_again && wheel_works && no_key,
               "UI-04 %s: \"Expression moves Morph\" in the menu switches it, Morph and Expression where they were (%d); the wheel's line is "
               "then dim (its text %d of %d, its tick %d of %d: %d) and does nothing (%d); one step of Undo (%d) and Redo (%d); off again (%d), the "
               "wheel's line works (%d); no key -> Morph beside EXPRESSION (%d)",
               names[mode], switched, text_dim, text_lit, tick_dim, tick_lit, dimmed, rests, back, again, off_again, wheel_works, no_key);
        if (mode == 3) {
            const int told = handler.midi_changes;
            ClickAt(child, at.morph(0));                // Capture A
            const bool captured = wheel_is(false);
            ClickAt(child, at.morph(3));                // Clear
            const bool cleared = wheel_is(false);
            OpenPage(child, 4);                         // Demos
            tab = 5;
            ClickAt(child, at.demo(0));                 // 01
            const bool demoed = plugin.State() != sound && wheel_is(false);
            key(4);                                     // Undo of the demo
            const bool demo_undone = wheel_is(false);
            controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(PlaceOfName("431")));
            SendMessageW(child, WM_TIMER, 1, 0);
            const bool other_preset = wheel_is(false);
            Report(captured && cleared && demoed && demo_undone && other_preset && handler.midi_changes == told,
                   "M14 modern, the item off: Capture A (%d), Clear (%d), a demo (%d), its Undo (%d) and another preset from the host "
                   "(%d) leave it off, the host told nothing more of CCs (%d)",
                   captured, cleared, demoed, demo_undone, other_preset, handler.midi_changes - told);
        }
        window.Close();
    }
}
#endif

#if defined(_WIN32)
// ---- checks: the macros' strip under the window (0.8, UI-03, the author's decision of 23.12.2026) ------------------------------
// The panel under the Macros button covered most of the parameters: nothing under it could be seen or edited while a macro
// was moved. Now the button opens a strip under the layout, in every layout: Expression, the tabs of the pages (UI-04, the
// author's decision 26) and under them the page, first the eight macros in a row; the window grows by it. Only the table of
// all values that Randomize works on opens in the panel, which its head drags out of the way.

void CheckStrip(Module& module, HostContext& host, const Paths& paths) {
    const char* names[5] = {"compact", "wide", "matrix", "modern", "vintage"};
    const auto part = [](const Picture& picture, int left, int top, int right, int bottom) {
        Picture cut;
        cut.width = right - left;
        cut.height = bottom - top;
        if (picture.rgb.empty() || right > picture.width || bottom > picture.height) return cut;
        cut.rgb.resize(static_cast<std::size_t>(cut.width) * cut.height * 3);
        for (int y = 0; y < cut.height; ++y) {
            std::memcpy(cut.rgb.data() + static_cast<std::size_t>(y) * cut.width * 3,
                        picture.rgb.data() + (static_cast<std::size_t>(top + y) * picture.width + left) * 3, static_cast<std::size_t>(cut.width) * 3);
        }
        return cut;
    };
    for (unsigned mode = 0; mode < 5; ++mode) {
        const StripPlaces at{mode};
        MorphWindow window;
        if (!window.Open(module, host, StateBytes(712, false, 0), mode)) {
            Report(false, "UI-03 %s: a window", names[mode]);
            window.Close();
            continue;
        }
        const HWND child = window.child;
        const auto save = [&](const char* what) {
            const Picture picture = PictureOf(child, false);
            png::WriteRgb(paths.folder + "\\strip_" + what + "_" + names[mode] + ".png", picture.rgb.data(), picture.width, picture.height);
            return picture;
        };
        const auto size_is = [&](int height) {
            RECT client = {};
            GetClientRect(child, &client);
            Steinberg_ViewRect told = {};
            window.view->lpVtbl->getSize(window.view, &told);
            return client.right == at.width() && client.bottom == height && told.right - told.left == at.width() && told.bottom - told.top == height
                && window.frame.width == at.width() && window.frame.height == height;
        };
        // The layout without its top row, whose Macros button is lit while the strip is open, without the arrow that opens the
        // strip and is not there while it is open, and in Vintage without the tempo's lamp, which beats.
        const int below = mode == 4 ? 70 : 52;
        const auto layout = [&](const Picture& picture) {
            Picture cut = part(picture, 0, below, at.width() - 16, at.top());
            if (mode == 4 && !cut.rgb.empty()) {
                for (int y = 540 - below; y < 585 - below; ++y) {
                    std::fill_n(cut.rgb.begin() + (static_cast<std::ptrdiff_t>(y) * cut.width + 850) * 3, 60 * 3, static_cast<unsigned char>(0));
                }
            }
            const Area arrow = at.arrow();
            for (int y = arrow.top - below; y < arrow.bottom - below && !cut.rgb.empty(); ++y) {
                std::fill_n(cut.rgb.begin() + (static_cast<std::ptrdiff_t>(y) * cut.width + arrow.left) * 3, arrow.width() * 3, static_cast<unsigned char>(0));
            }
            return cut;
        };
        // The share of the pixels plainly apart: a window of another height is drawn anew, its hatching a level or so away.
        const auto plainly_apart = [](const Picture& one, const Picture& other) {
            if (one.width != other.width || one.height != other.height || one.rgb.empty()) return 1.0;
            std::size_t differ = 0;
            for (std::size_t byte = 0; byte < one.rgb.size(); ++byte) differ += std::abs(one.rgb[byte] - other.rgb[byte]) > 8 ? 1 : 0;
            return static_cast<double>(differ) / static_cast<double>(one.rgb.size());
        };
        Pump(100);
        const Picture before = save("closed");
        const auto view_before = ViewOf(window.plugin.controller);
        const auto sound = window.plugin.State();
        ClickAt(child, at.button());
        Pump(50);
        const Picture open = save("open");
        const bool grown = size_is(at.top() + at.height());
        const double covered = plainly_apart(layout(before), layout(open));
        const bool kept = ViewOf(window.plugin.controller) == ViewWithStrip(view_before) && window.plugin.State() == sound;

        // The strip works: a mark, a macro dragged, its number typed over, Expression - and a parameter of the layout beside it.
        const auto text_of = [&]() {
            Steinberg_Vst_String128 text = {};
            window.plugin.controller->lpVtbl->getParamStringByValue(window.plugin.controller, kExpressionParameter, 0.63, text);
            return Narrow(text);
        };
        const auto value = [&](Steinberg_Vst_ParamID id) { return window.plugin.controller->lpVtbl->getParamNormalized(window.plugin.controller, id); };
        ClickAt(child, at.mark(4));                 // Feedback too
        const std::string marked = text_of();
        ClickAt(child, at.mark(4));
        ClickAt(child, at.card(0));                 // Space: mapped by the click
        const Place space = at.card(0);
        DragFrom(child, space.x, space.y, space.x + 40, space.y);
        const double dragged = value(kFirstControlParameter);
        TurnWheelAt(child, space.x, space.y, 5);
        const double turned = value(kFirstControlParameter);
        TurnWheelAt(child, at.expression(0.5).x, at.expression(0.5).y, 3);
        const double expression = value(kExpressionParameter);
        const bool works = marked == "Delay Time + Feedback 63%" && std::fabs(dragged - 0.7) < 0.03 && std::fabs(turned - dragged - 0.05) < 1e-6
            && std::fabs(expression - 0.53) < 1e-6;
        const Picture used = save("used");

        // Values... on Randomize opens the table in the panel: the head drags it away - in Modern to the left, off the tap's
        // parameters -, a double click on it brings it back.
        OpenPage(child, 2, mode);
        ClickAt(child, at.values());
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
        const Picture table = save("values");
        constexpr int kHigh = StripPlaces::kPanelHeight;
        const int left = at.panel_left(), top = at.panel_top(), width = at.panel_width();
        const bool page_open = ShareApart(part(used, left, top, left + width, top + kHigh), part(table, left, top, left + width, top + kHigh)) > 0.05;
        DragFrom(child, left + 200, top + 16, left + 200 - (at.wide() ? 430 : 20), top + 16 + 100);
        const Picture moved = save("values_moved");
        const int now_left = left - (at.wide() ? 430 : 20), now_top = top + 100;
        const bool dragged_away = ShareApart(part(table, left + 8, top + 45, left + width - 8, top + kHigh - 10),
                                             part(moved, now_left + 8, now_top + 45, now_left + width - 8, now_top + kHigh - 10)) == 0.0;
        const bool uncovered = !at.wide() || ShareApart(part(used, 690, top, 1100, top + kHigh), part(moved, 690, top, 1100, top + kHigh)) == 0.0;
        // Drawn far beyond the corner it stays within the window, whole.
        DragFrom(child, now_left + 200, now_top + 16, now_left + 200 - 3000, now_top + 16 - 3000);
        const Picture cornered = PictureOf(child, false);
        const bool within = ShareApart(part(table, left + 8, top + 45, left + width - 8, top + kHigh - 10),
                                       part(cornered, 8, 45, width - 8, kHigh - 10)) == 0.0;
        DoubleClickAt(child, 200, 16);
        const bool back = within && ShareApart(part(table, left, top + 45, left + width, top + kHigh),
                                     part(PictureOf(child, false), left, top + 45, left + width, top + kHigh)) == 0.0;
        ClickAt(child, at.values());
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
        const bool closed_page = plainly_apart(layout(used), layout(PictureOf(child, false))) == 0.0;

        // The button goes to Macros, and there gives the window back as it was, the view's state too.
        ClickAt(child, at.button());
        ClickAt(child, at.button());
        Pump(50);
        const bool given_back = size_is(at.top()) && ViewOf(window.plugin.controller) == view_before;
        Report(grown && covered == 0.0 && kept && works && page_open && dragged_away && uncovered && back && closed_page && given_back,
               "UI-03 %s: the Macros button opens the strip under the layout, the window %d higher (%d), nothing of the layout covered (%.4f "
               "apart), kept with the view (%d); a mark \"%s\", a macro dragged to %.2f and turned to %.2f, Expression to %.2f (%d); Values... "
               "opens its table (%d), its head drags it (%d) off what it covered (%d), never out of the window, and a double click puts it "
               "back (%d); closed by its key (%d); the button gives the room back (%d)",
               names[mode], at.height(), grown, covered, kept, marked.c_str(), dragged, turned, expression, works, page_open, dragged_away, uncovered,
               back, closed_page, given_back);

        // A host that gives no room: the same strip over the layout's lower part (UI-04). And one that opens the project with
        // the strip open is told its size at once; the zoom keeps the proportions with it.
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
        const Picture before_refused = PictureOf(child, false);
        window.frame.refuse = true;
        ClickAt(child, at.button());
        Pump(50);
        RECT client = {};
        GetClientRect(child, &client);
        const Picture refused = save("refused");
        const bool over = client.bottom == at.top() && ShareApart(layout(before), layout(refused)) > 0.05 && TabShown(child, mode, true) == 0
            && ViewOf(window.plugin.controller) == ViewWithStrip(view_before);
        const int asked = window.frame.asked;
        ClickAt(child, at.button());
        SendMessageW(child, WM_MOUSELEAVE, 0, 0);
        const bool over_closed = window.frame.asked == asked && ViewOf(window.plugin.controller) == view_before
            && plainly_apart(layout(PictureOf(child, false)), layout(before_refused)) == 0.0;
        window.frame.refuse = false;
        window.Close();
        MorphWindow again;
        bool reopened = false, zoomed = false, gripped = false, switched = mode != 3;
        if (again.Open(module, host, StateBytes(712, false, 0), static_cast<int>(mode), 1)) {
            GetClientRect(again.child, &client);
            reopened = client.right == at.width() && client.bottom == at.top() + at.height();
            Steinberg_ViewRect wanted = {0, 0, at.width() * 5 / 4 - 7, (at.top() + at.height()) * 5 / 4 + 9};
            const bool constrained = again.view->lpVtbl->checkSizeConstraint(again.view, &wanted) == Steinberg_kResultTrue;
            again.view->lpVtbl->onSize(again.view, &wanted);
            GetClientRect(again.child, &client);
            zoomed = constrained && client.right == at.width() * 5 / 4 && std::abs(client.bottom * 4 - 5 * (at.top() + at.height())) <= 4;
            const Picture picture = PictureOf(again.child, false);
            png::WriteRgb(paths.folder + "\\strip_zoom125_" + names[mode] + ".png", picture.rgb.data(), picture.width, picture.height);
            Steinberg_ViewRect whole = {0, 0, at.width(), at.top() + at.height()};
            again.view->lpVtbl->onSize(again.view, &whole);
            // The grip is in the strip's corner: drawn out by a tenth, the window is 110 %.
            DragFrom(again.child, at.width() - 5, at.top() + at.height() - 5, at.width() - 5 + at.width() / 10, at.top() + at.height() - 5);
            GetClientRect(again.child, &client);
            gripped = std::abs(client.right * 10 - 11 * at.width()) <= 10 && std::abs(client.bottom * 10 - 11 * (at.top() + at.height())) <= 20;
            again.view->lpVtbl->onSize(again.view, &whole);
            // Another layout: the strip stays, under that one.
            if (mode == 3) {
                DoubleClickAt(again.child, 1040, 30);
                GetClientRect(again.child, &client);
                const StripPlaces other{client.right == 628 ? 0u : 1u};
                switched = client.bottom == other.top() + other.height() && ViewOf(again.plugin.controller).size() == view_before.size() + 8;
            }
        }
        again.Close();
        Report(over && over_closed && reopened && zoomed && gripped && switched,
               "UI-03 %s: a host that refuses the room gets the same strip over the layout (%d), closed again (%d); a project saved with "
               "the strip opens with it (%d); 125 %% is 125 %% of all of it (%d), the grip in its corner gives 110 %% (%d); another layout "
               "keeps the strip (%d)",
               names[mode], over, over_closed, reopened, zoomed, gripped, switched);
    }
}
#endif

#if defined(_WIN32)
// ---- checks: the pages as tabs in the strip (0.8, UI-04, the author's decision 26) ---------------------------------------------
// The macros made room for themselves, the other pages lay over what the user listens to and edits. Now all six are tabs of
// the strip: the layout stays in sight, everything more is under it.

/// Every band open to every value Randomize can change: on, on its own, no group, no sync, no note.
ud::Patch OpenPatch() {
    ud::Patch patch = ud::kPedalPatches.patch[PlaceOfName("611")];
    for (int number = 0; number < 8; ++number) {
        ud::BandParams& band = patch.band[number];
        band = ud::BandOff(number + 1);
        band.on = true;
        band.time_ms = 60.0f + 45.0f * static_cast<float>(number);
        band.low_cut = 4.0f;
        band.high_cut = 5.0f;
        band.feedback = 3.0f;
        band.tap = 50.0f;
        band.speed = 4.0f;
        band.depth = 4.0f;
        band.pan = number % 2 ? 2.0f : -2.0f;
        band.level = 6.0f;
    }
    return patch;
}

/// The nine values of Randomize's rows in a patch's band.
std::array<float, 9> RowsOf(const ud::BandParams& band) {
    return {band.time_ms, band.tap, band.level, band.pan, band.feedback, band.low_cut, band.high_cut, band.speed, band.depth};
}

void CheckTabs(Module& module, HostContext& host, const Paths& paths) {
    const char* names[5] = {"compact", "wide", "matrix", "modern", "vintage"};
    const char* pages[6] = {"macros", "patterns", "randomize", "morph", "demos", "routing"};
    const ud::Patch open_patch = OpenPatch();
    ud::Patch other_patch = open_patch;
    for (ud::BandParams& band : other_patch.band) {
        band.time_ms *= 0.5f;
        band.pan = -band.pan;
    }
    const auto controls_of = [](float position) {
        std::vector<ControlBytes> controls(8);
        controls[0] = {position, ud::ControlTarget::Feedback, 6, 2.0f, 7.5f};
        controls[1] = {0.5f, ud::ControlTarget::HighCut, 8, 0.0f, 10.0f};
        controls[2] = {0.25f, ud::ControlTarget::Pan, 8, -10.0f, 10.0f};
        controls[3] = {1.0f, ud::ControlTarget::Time, 7, 0.0f, 100.0f};
        controls[4] = {0.5f, ud::ControlTarget::EffectLevel, 1, 0.0f, 10.0f};
        return controls;
    };
    // The project of most of it: the open patch, another sound on side B.
    std::vector<unsigned char> project = StateBytes(611, false, 0, std::vector<ControlBytes>(8), {{611, open_patch}});
    {
        project.resize(project.size() - 8);
        std::vector<unsigned char> settings;
        PushNumber(settings, 0);
        PushCompareRecord(settings, 611, &other_patch);
        PushNumber(project, static_cast<std::uint32_t>(settings.size()));
        project.insert(project.end(), settings.begin(), settings.end());
    }
    const auto controlled = StateBytes(611, false, 0, controls_of(0.4f), {{611, open_patch}});

    for (const float zoom : {1.0f, 1.5f}) {
        const int percent = static_cast<int>(100.0f * zoom);
        for (unsigned mode = 0; mode < 5; ++mode) {
            const auto px = [zoom](int n) { return static_cast<int>(static_cast<float>(n) * zoom + 0.5f); };
            const auto scaled = [&](const Area& area) { return Area{px(area.left), px(area.top), px(area.right), px(area.bottom)}; };
            const auto spot = [&](const Place& place) { return Place{px(place.x), px(place.y)}; };
            const auto part = [&](const Picture& picture, const Area& at_100) {
                const Area area = scaled(at_100);
                Picture cut;
                if (picture.rgb.empty() || area.left < 0 || area.top < 0 || area.right > picture.width || area.bottom > picture.height) return cut;
                cut.width = area.width();
                cut.height = area.height();
                cut.rgb.resize(static_cast<std::size_t>(cut.width) * cut.height * 3);
                for (int y = 0; y < cut.height; ++y) {
                    std::memcpy(cut.rgb.data() + static_cast<std::size_t>(y) * cut.width * 3,
                                picture.rgb.data() + (static_cast<std::size_t>(area.top + y) * picture.width + area.left) * 3,
                                static_cast<std::size_t>(cut.width) * 3);
                }
                return cut;
            };
            const StripPlaces at{mode};
            const auto shown = [](HWND child) {
                SendMessageW(child, WM_MOUSELEAVE, 0, 0);
                return PictureOf(child, false);
            };
            const auto height_is = [&](HWND child, int height) {
                RECT client = {};
                GetClientRect(child, &client);
                return client.right == px(at.width()) && std::abs(client.bottom - px(height)) <= 1;
            };
            const auto told_is = [](MorphWindow& window) {      // ... and what the host is told of it
                RECT client = {};
                GetClientRect(window.child, &client);
                Steinberg_ViewRect told = {};
                window.view->lpVtbl->getSize(window.view, &told);
                return told.right - told.left == client.right && told.bottom - told.top == client.bottom;
            };
            const auto press = [&](HWND child, const Area& area) { ClickAt(child, spot(area.middle())); };
            // A key is lit: the line along its lower edge.
            const auto lit = [&](const Picture& picture, const Area& at_100) {
                const Area area = scaled(at_100);
                const int x = area.middle().x;
                return ColourAt(picture, x, area.bottom - 1) != ColourAt(picture, x, area.top + 1);
            };
            // The table of all values is open: it lies over most of what was there.
            const auto table_open = [&](const Picture& without, const Picture& now) { return ShareApart(part(without, at.panel()), part(now, at.panel())) > 0.3; };

            // 1. Each tab: the window's height and the layout as with Macros, and in the strip nothing beside the parts it should
            // have, no text up to the edge of its box - with a plain preset, and with a demo of long names, Morph moved by
            // Expression and controls assigned.
            struct Label {
                Area area;
                int side;                           // the text stands at its left (0), in its middle (1), at its right (2)
            };
            const auto places_of = [&](int page, std::vector<Area>& keys, std::vector<Area>& frames, std::vector<Label>& labels) {
                keys = {at.expression_strip()};
                for (int tab = 0; tab < StripPlaces::kTabs; ++tab) keys.push_back(at.tab(tab));
                frames = {at.close()};
                labels.clear();
                const int first = at.first();
                switch (page) {
                    case 0:
                        keys.push_back(at.auto_map());
                        keys.push_back(at.center());
                        for (int card = 0; card < 8; ++card) keys.push_back(at.card_box(card));
                        break;
                    case 1:
                        for (int key = 0; key < 13; ++key) keys.push_back(at.pattern(key));
                        frames.push_back(at.preview());
                        if (at.wide()) labels.push_back({at.at(16, 104, 557, 22), 0});
                        break;
                    case 2:
                        for (int key = 0; key < 3; ++key) keys.push_back(at.intensity(key));
                        keys.insert(keys.end(), {at.lock_all(), at.unlock_all(), at.values(), at.randomize()});
                        for (int row = 0; row < 9; ++row) keys.push_back(at.lock_value(row));
                        for (int tap = 0; tap < 8; ++tap) keys.push_back(at.lock_tap(tap));
                        if (at.wide()) labels.insert(labels.end(), {{at.at(16, 73, 92, 25), 0}, {at.at(16, 103, 92, 25), 0}});
                        break;
                    case 3:
                        for (int key = 0; key < 18; ++key) {
                            if (key != 10) keys.push_back(at.morph(key));
                        }
                        frames.push_back(at.at(at.morph(10).left - 5, first, at.morph(10).width() + 10, at.wide() ? 32 : 26));
                        if (at.wide()) {
                            labels.insert(labels.end(), {{at.at(16, 74, 266, 20), 0}, {at.at(286, 74, 180, 20), 1}, {at.at(470, 74, 265, 20), 2},
                                                         {at.at(157, 100, 141, 27), 0}, {at.at(750, 42, 354, 15), 0}});
                        } else {
                            labels.insert(labels.end(), {{at.at(12, 95, 206, 15), 0}, {at.at(222, 95, 184, 15), 1}, {at.at(410, 95, 206, 15), 2},
                                                         {at.at(12, 135, 50, 22), 0}});
                        }
                        break;
                    case 4:
                        for (int index = 0; index < 12; ++index) keys.push_back(at.demo(index));
                        break;
                    default:
                        for (int card = 0; card < 8; ++card) keys.push_back(at.card_box(card));
                        break;
                }
            };
            const auto faults_of = [&](const Picture& picture, int page) {
                std::vector<Area> keys, frames;
                std::vector<Label> labels;
                places_of(page, keys, frames, labels);
                std::string faults;
                std::vector<bool> inside(static_cast<std::size_t>(picture.width) * picture.height, false);
                const auto cover = [&](const Area& at_100) {
                    const Area area = scaled(at_100);
                    for (int y = std::max(0, area.top - 1); y < std::min(picture.height, area.bottom + 1); ++y) {
                        for (int x = std::max(0, area.left - 1); x < std::min(picture.width, area.right + 1); ++x) {
                            inside[static_cast<std::size_t>(y) * picture.width + x] = true;
                        }
                    }
                };
                for (const auto* some : {&keys, &frames}) {
                    for (const Area& area : *some) cover(area);
                }
                for (const Label& label : labels) cover(label.area);
                cover({at.width() - at.margin(), at.top() + at.height() - at.margin(), at.width(), at.top() + at.height()});    // the grip
                const COLORREF paper = ColourAt(picture, px(3), px(at.top() + 5));
                int stray = 0, stray_x = 0, stray_y = 0;
                for (int y = px(at.top()) + 3; y < picture.height; ++y) {
                    for (int x = 0; x < picture.width; ++x) {
                        if (inside[static_cast<std::size_t>(y) * picture.width + x] || ColourAt(picture, x, y) == paper) continue;
                        ++stray;
                        stray_x = x;
                        stray_y = y;
                    }
                }
                if (stray > 0) faults += " stray " + std::to_string(stray) + " at " + std::to_string(stray_x) + "," + std::to_string(stray_y);
                // The column inside a box's edge is of one colour: its text ends before it.
                const auto edge_clear = [&](const Area& at_100, int inset, int trim, bool left, bool right) {
                    const Area area = scaled(at_100);
                    for (const int x : {area.left + inset, area.right - 1 - inset}) {
                        if (x < area.middle().x ? !left : !right) continue;
                        const COLORREF one = ColourAt(picture, x, area.top + trim);
                        for (int y = area.top + trim; y < area.bottom - trim; ++y) {
                            if (ColourAt(picture, x, y) != one) return false;
                        }
                    }
                    return true;
                };
                for (std::size_t key = 0; key < keys.size(); ++key) {
                    // A card of 88 has names from edge to edge in Compact; cut off they would reach its last column.
                    if (!edge_clear(keys[key], keys[key].height() == 88 ? 0 : 1, 6, true, true)) faults += " key " + std::to_string(key) + " to its edge";
                }
                for (std::size_t label = 0; label < labels.size(); ++label) {
                    if (!edge_clear(labels[label].area, 0, 1, labels[label].side != 0, labels[label].side != 2)) faults += " label " + std::to_string(label) + " to its edge";
                }
                return faults;
            };
            for (const bool busy : {false, true}) {
                MorphWindow window;
                bool opened = window.Open(module, host, busy ? controlled : StateBytes(712, false, 0), static_cast<int>(mode), 0, zoom);
                std::string faults;
                int same = 0, steady = 0, lit_right = 0;
                if (opened) {
                    const HWND child = window.child;
                    press(child, at.arrow());
                    Pump(50);
                    if (busy) {
                        press(child, at.tab(4));
                        press(child, at.demo(8));       // 09 Rain on Mercury, Raindrops and Downpour
                        press(child, at.tab(3));
                        const Place bar = spot(at.bar(0.5));
                        RightClickAt(child, bar);
                        ClickAt(child, Place{bar.x + px(40), bar.y + px(at.wide() ? 15 : 13)});     // Expression moves Morph
                        press(child, at.tab(0));
                    }
                    const Picture macros = shown(child);
                    const int asked = window.frame.asked;
                    // The layout with its top row, but for Vintage's lamp, which beats: the pages change nothing of it.
                    const auto layout = [&](const Picture& picture) {
                        Picture cut = part(picture, {0, 0, at.width(), at.top()});
                        if (mode == 4 && !cut.rgb.empty()) {
                            for (int y = px(540); y < px(585); ++y) {
                                std::fill_n(cut.rgb.begin() + (static_cast<std::ptrdiff_t>(y) * cut.width + px(850)) * 3, px(60) * 3, static_cast<unsigned char>(0));
                            }
                        }
                        return cut;
                    };
                    for (int page : {1, 2, 3, 4, 5, 0}) {
                        press(child, at.tab(page));
                        const Picture picture = shown(child);
                        png::WriteRgb(paths.folder + "\\tabs" + std::to_string(percent) + "_" + names[mode] + "_" + pages[page] + (busy ? "_busy" : "") + ".png",
                                      picture.rgb.data(), picture.width, picture.height);
                        same += ShareApart(layout(macros), layout(picture)) == 0.0 ? 1 : 0;
                        steady += height_is(child, at.top() + at.height()) && told_is(window) && window.frame.asked == asked ? 1 : 0;
                        int lit_tabs = 0;
                        for (int tab = 0; tab < StripPlaces::kTabs; ++tab) lit_tabs |= lit(picture, at.tab(tab)) ? 1 << tab : 0;
                        lit_right += lit_tabs == 1 << page ? 1 : 0;
                        const std::string found = faults_of(picture, page);
                        if (!found.empty()) faults += std::string(" [") + pages[page] + found + "]";
                    }
                    // A second click on the tab that is open: nothing.
                    press(child, at.tab(3));
                    const Picture once = shown(child);
                    press(child, at.tab(3));
                    opened = ShareApart(once, shown(child)) == 0.0;
                }
                window.Close();
                Report(opened && same == 6 && steady == 6 && lit_right == 6 && faults.empty(),
                       "UI-04 %s %d %%, %s: each tab leaves the layout as with Macros, to the pixel (%d/6), and the window as high, the host asked nothing "
                       "(%d/6), its own tab lit (%d/6), a second click on it nothing (%d); nothing drawn beside its parts, no text to the edge of its box%s",
                       names[mode], percent, busy ? "a demo, Expression moves Morph" : "712", same, steady, lit_right, opened, faults.c_str());
            }

            // 2. Every key of every tab, clicked where it is drawn, does what it did on its page before.
            MorphWindow window;
            if (!window.Open(module, host, project, static_cast<int>(mode), 0, zoom)) {
                Report(false, "UI-04 %s %d %%: a window", names[mode], percent);
                window.Close();
                continue;
            }
            const HWND child = window.child;
            const auto state = [&]() { return window.plugin.State(); };
            const auto design = [&]() {
                std::vector<std::pair<int, ud::Patch>> edits;
                EditedIn(state(), &edits);
                for (const auto& edit : edits) {
                    if (edit.first == 611) return edit.second;
                }
                return ud::kPedalPatches.patch[PlaceOfName("611")];
            };
            const auto value = [&](Steinberg_Vst_ParamID id) { return window.plugin.controller->lpVtbl->getParamNormalized(window.plugin.controller, id); };
            press(child, at.arrow());
            Pump(50);
            {
                press(child, at.tab(1));
                const auto before = state();
                const auto applied = [&](std::initializer_list<int> keys) {
                    for (const int key : keys) press(child, at.pattern(key));
                    const bool only_preview = state() == before;
                    press(child, at.pattern(12));
                    const auto after = state();
                    const bool undone = after != before && window.Undo() && state() == before;
                    return only_preview && undone ? after : std::vector<unsigned char>{};
                };
                // What each would lay out, in all shapes and sizes: a tap's time and note stand clear of its neighbours' and of the box.
                int clear = 0;
                std::string crowded;
                for (int shape = 0; shape < 6; ++shape) {
                    for (int size = 6; size < 9; ++size) {
                        press(child, at.pattern(shape));
                        press(child, at.pattern(size));
                        const Picture picture = shown(child);
                        if (zoom == 1.0f && size == 8) {
                            png::WriteRgb(paths.folder + "\\tabs100_" + names[mode] + "_pattern" + std::to_string(shape) + ".png", picture.rgb.data(), picture.width, picture.height);
                        }
                        const Area text = at.wide() ? at.at(594, 93, 400, 33) : at.at(12, 121, 604, 36);
                        bool apart = true;
                        for (int border = 0; border <= 8; ++border) {
                            const int middle = px(text.left + text.width() * border / 8);
                            for (int x = middle - 1; x <= middle; ++x) {
                                for (int y = px(text.top); y < px(text.bottom); ++y) {
                                    if (border == 0 || border == 8) continue;
                                    apart = apart && ColourAt(picture, x, y) == ColourAt(picture, x, px(text.top));
                                }
                            }
                        }
                        clear += apart ? 1 : 0;
                        if (!apart) crowded += " " + std::to_string(shape) + "/" + std::to_string(size - 6);
                    }
                }
                Report(clear == 18, "UI-04 %s %d %%, Patterns: in the preview every tap's time, note and pan stand apart from the next, %d/18 shapes and sizes%s%s",
                       names[mode], percent, clear, crowded.empty() ? "" : " - crowded:", crowded.c_str());
                press(child, at.pattern(7));
                std::vector<std::vector<unsigned char>> shapes, sizes, widths;
                for (int key = 0; key < 6; ++key) shapes.push_back(applied({key, 7, 11}));
                for (int key = 6; key < 9; ++key) sizes.push_back(applied({0, key, 11}));
                for (int key = 9; key < 12; ++key) widths.push_back(applied({0, 7, key}));
                const auto distinct = [](std::vector<std::vector<unsigned char>> some) {
                    if (std::any_of(some.begin(), some.end(), [](const auto& one) { return one.empty(); })) return 0;
                    std::sort(some.begin(), some.end());
                    return static_cast<int>(std::unique(some.begin(), some.end()) - some.begin());
                };
                press(child, at.pattern(0));
                press(child, at.pattern(7));
                press(child, at.pattern(11));
                press(child, at.pattern(12));
                const ud::Patch ping_pong = design();
                const bool panned = ping_pong.band[0].pan == -10.0f && ping_pong.band[1].pan == 10.0f;
                window.Undo();
                const int six = distinct(shapes), three = distinct(sizes), wide = distinct(widths);
                Report(six == 6 && three == 3 && wide == 3 && panned,
                       "UI-04 %s %d %%, Patterns: a shape, a size, a width only show; Apply writes them, one step of Undo each - %d/6 shapes, %d/3 sizes, "
                       "%d/3 widths, Ping Pong panned hard (%d)", names[mode], percent, six, three, wide, panned);
            }
            {
                press(child, at.tab(2));
                const auto before = state();
                const auto rows_changed = [&]() {
                    const ud::Patch now = design();
                    unsigned changed = 0;
                    for (int band = 0; band < 8; ++band) {
                        const auto one = RowsOf(open_patch.band[band]), other = RowsOf(now.band[band]);
                        for (int row = 0; row < 9; ++row) changed |= one[row] != other[row] ? 1u << row : 0u;
                    }
                    return changed;
                };
                const auto taps_changed = [&]() {
                    const ud::Patch now = design();
                    unsigned changed = 0;
                    for (int band = 0; band < 8; ++band) changed |= RowsOf(open_patch.band[band]) != RowsOf(now.band[band]) ? 1u << band : 0u;
                    return changed;
                };
                press(child, at.lock_all());
                press(child, at.randomize());
                const bool all_held = state() == before;
                int rows = 0, taps = 0;
                for (int row = 0; row < 9; ++row) {
                    press(child, at.lock_all());
                    press(child, at.lock_value(row));       // this one let go
                    press(child, at.randomize());
                    rows += rows_changed() == 1u << row ? 1 : 0;
                    window.Undo();
                }
                for (int tap = 0; tap < 8; ++tap) {
                    press(child, at.unlock_all());
                    press(child, at.lock_tap(tap));
                    press(child, at.randomize());
                    taps += taps_changed() == (0xffu & ~(1u << tap)) ? 1 : 0;
                    window.Undo();
                }
                // How far: the times move by less than a sixth of an octave with Subtle, more with Bold (of many draws).
                double reach[3] = {};
                press(child, at.unlock_all());
                for (int key = 0; key < 3; ++key) {
                    press(child, at.intensity(key));
                    for (int draw = 0; draw < 12; ++draw) {
                        press(child, at.randomize());
                        const ud::Patch now = design();
                        for (int band = 0; band < 8; ++band) {
                            reach[key] = std::fmax(reach[key], std::fabs(std::log2(static_cast<double>(now.band[band].time_ms / open_patch.band[band].time_ms))));
                        }
                        window.Undo();
                    }
                }
                press(child, at.intensity(1));
                const bool levels = reach[0] > 0.0 && reach[0] < 0.1 && reach[1] < 0.27 && reach[2] > reach[1] && reach[1] > reach[0];
                Report(all_held && rows == 9 && taps == 8 && levels && state() == before,
                       "UI-04 %s %d %%, Randomize: all locked, nothing moves (%d); one value let go, only it moves (%d/9); a tap locked, only it stays "
                       "(%d/8); Subtle %.3f, Musical %.3f, Bold %.3f octaves of time at most (%d)",
                       names[mode], percent, all_held, rows, taps, reach[0], reach[1], reach[2], levels);

                // The table behind Values...: the same locks, both ways; its ways of closing.
                const Picture without = shown(child);
                press(child, at.lock_value(0));
                press(child, at.values());
                const Picture with = shown(child);
                if (zoom == 1.0f) png::WriteRgb(paths.folder + "\\tabs100_" + names[mode] + "_values.png", with.rgb.data(), with.width, with.height);
                const bool opens = table_open(without, with) && lit(with, at.cell(1, 0)) && !lit(with, at.cell(2, 0)) && lit(with, at.lock_value(0));
                press(child, at.cell(1, 0));            // Time let go in the table
                press(child, at.cell(0, 2));            // tap 2 locked there
                press(child, at.cell(4, 5));            // and the pan of tap 5
                const Picture edited = shown(child);
                const bool follows = !lit(edited, at.lock_value(0)) && lit(edited, at.lock_tap(1)) && !lit(edited, at.lock_tap(4)) && lit(edited, at.cell(0, 2));
                // Now and then chance leaves tap 1's time where it was, on its grid: a few turns, the locks held in each.
                bool heeded = true, moved = false;
                for (int turn = 0; turn < 8 && !moved; ++turn) {
                    press(child, at.randomize());
                    const ud::Patch now = design();
                    heeded = heeded && RowsOf(now.band[1]) == RowsOf(open_patch.band[1]) && now.band[4].pan == open_patch.band[4].pan;
                    moved = now.band[0].time_ms != open_patch.band[0].time_ms;
                    window.Undo();
                }
                heeded = heeded && moved;
                press(child, at.lock_tap(1));           // and let go by the strip: gone from the table
                const bool returns = !lit(shown(child), at.cell(0, 2));
                press(child, at.unlock_all());
                const auto closed = [&]() { return !table_open(without, shown(child)); };
                press(child, at.values());
                const bool by_key = closed();
                press(child, at.values());
                press(child, at.panel_close());
                const bool by_cross = closed();
                press(child, at.values());
                const bool by_escape = window.view->lpVtbl->onKeyDown(window.view, 0, kKeyEscape, 0) == Steinberg_kResultTrue && closed()
                    && height_is(child, at.top() + at.height()) && window.view->lpVtbl->onKeyDown(window.view, 0, kKeyEscape, 0) != Steinberg_kResultTrue
                    && height_is(child, at.top() + at.height());
                press(child, at.values());
                press(child, at.tab(5));
                press(child, at.tab(2));
                const bool by_tab = closed();
                press(child, at.values());
                press(child, at.close());
                press(child, at.arrow());
                const bool by_strip = closed() && height_is(child, at.top() + at.height()) && TabShown(child, mode, false, zoom) == 2;
                Report(opens && follows && heeded && returns && by_key && by_cross && by_escape && by_tab && by_strip && state() == before,
                       "UI-04 %s %d %%, Values...: the table opens with the strip's locks (%d); locks set in it are the strip's (%d) and heeded (%d), let go "
                       "in the strip they are gone there (%d); it closes by its key (%d), its cross (%d), Escape - which leaves the strip open (%d) -, "
                       "another tab (%d) and with the strip (%d)",
                       names[mode], percent, opens, follows, heeded, returns, by_key, by_cross, by_escape, by_tab, by_strip);
            }
            {
                press(child, at.tab(3));
                const auto drag_bar = [&](double from, double to) {
                    window.handler.Forget();
                    DragFrom(child, spot(at.bar(from)), spot(at.bar(to)));
                    return window.handler.begun == 1 && window.handler.ended == 1 && window.handler.in_order && window.handler.last_id == kExpressionParameter + 1;
                };
                const bool rests = !drag_bar(0.1, 0.5);     // no ends yet
                press(child, at.morph(0));              // Capture A
                press(child, at.tab(1));
                press(child, at.pattern(12));
                press(child, at.tab(3));
                press(child, at.morph(1));              // Capture B
                const bool at_b = window.Morph() == 1.0;
                const bool dragged = drag_bar(0.9, 0.5) && std::fabs(window.Morph() - 0.5) < 0.005;
                const ud::Patch half = design();
                const bool blended = half.band[0].time_ms != open_patch.band[0].time_ms;
                std::vector<std::vector<unsigned char>> switches, times;
                for (const int key : {4, 5, 6}) {
                    press(child, at.morph(key));
                    switches.push_back(state());
                }
                for (const int key : {8, 9, 14, 15, 16, 17, 7}) {
                    press(child, at.morph(key));
                    times.push_back(state());
                }
                const auto distinct = [](std::vector<std::vector<unsigned char>> some) {
                    std::sort(some.begin(), some.end());
                    return static_cast<int>(std::unique(some.begin(), some.end()) - some.begin());
                };
                const int three = distinct(switches), seven = distinct(times);
                window.handler.Forget();
                press(child, at.morph(11));             // To A, in 0.5 s
                Pump(700);
                const bool to_a = window.Morph() == 0.0 && window.handler.begun == 1 && window.handler.ended == 1;
                press(child, at.morph(8));              // 2 s
                press(child, at.morph(12));             // To B ...
                Pump(500);
                press(child, at.morph(13));             // ... stopped
                const double stopped = window.Morph();
                Pump(300);
                const bool stops = stopped > 0.0 && stopped < 1.0 && window.Morph() == stopped && window.handler.ended == window.handler.begun;
                press(child, at.morph(3));              // Clear
                const bool cleared = !drag_bar(0.1, 0.5);
                const auto before_use = state();
                press(child, at.morph(2));              // Use A/B
                const bool used = state() != before_use && drag_bar(0.1, 0.98) && std::fabs(design().band[0].time_ms / other_patch.band[0].time_ms - 1.0f) < 0.05f;
                Report(rests && at_b && dragged && blended && three == 3 && seven == 7 && to_a && stops && cleared && used,
                       "UI-04 %s %d %%, Morph: no ends, the bar rests (%d); Capture A, a pattern, Capture B: at B (%d); the bar dragged to the middle is one "
                       "gesture (%d) and blends (%d); %d/3 switches, %d/7 sweep times; To A (%d), Stop at %.2f (%d), Clear (%d), Use A/B (%d)",
                       names[mode], percent, rests, at_b, dragged, blended, three, seven, to_a, stopped, stops, cleared, used);

                // A tap's value and Morph's bar in turn, the strip open all the while.
                const Place cells[5] = {{253, 359}, {463, 390}, {500, 245}, {840, 384}, {293, 476}};
                int turns = 0;
                for (int turn = 0; turn < 3; ++turn) {
                    const Place cell = spot(cells[mode]);
                    const auto one = state();
                    TurnWheelAt(child, cell.x, cell.y, turn % 2 ? -2 : 2);
                    const auto two = state();
                    const bool moved = drag_bar(turn % 2 ? 0.7 : 0.3, 0.5 + 0.1 * turn);
                    turns += two != one && moved && state() != two ? 1 : 0;
                }
                const bool stays = height_is(child, at.top() + at.height()) && TabShown(child, mode, false, zoom) == 3;
                Report(turns == 3 && stays, "UI-04 %s %d %%: a tap's value in the layout and Morph's bar edited in turn, %d/3 times, the strip open on Morph (%d)",
                       names[mode], percent, turns, stays);
            }
            {
                press(child, at.tab(4));
                int loaded = 0;
                for (int index = 0; index < 12; ++index) {
                    press(child, at.demo(index));
                    const auto selected = state();
                    const int tag = static_cast<int>(selected.size()) - 8;
                    loaded += tag >= 0 && std::memcmp(selected.data() + tag, "SC01", 4) == 0 && selected[tag + 4] == index + 1 && selected[tag + 6] == index + 1
                        && selected[tag + 7] == index + 1 ? 1 : 0;
                }
                // Expression on every tab: three notches of the wheel.
                int turned = 0;
                for (int page = 0; page < StripPlaces::kTabs; ++page) {
                    press(child, at.tab(page));
                    const double from = value(kExpressionParameter);
                    const Place bar = spot(at.expression(0.4));
                    TurnWheelAt(child, bar.x, bar.y, page % 2 ? -3 : 3);
                    turned += std::fabs(std::fabs(value(kExpressionParameter) - from) - 0.03) < 1e-6 ? 1 : 0;
                }
                Report(loaded == 12 && turned == 6, "UI-04 %s %d %%, Demos: %d/12 cards load their sound and both ends; EXPRESSION works on %d/6 tabs",
                       names[mode], percent, loaded, turned);
            }
            window.Close();

            // Routing: a control's bar, its number, its two ends, its menu.
            {
                MorphWindow routed;
                bool bar = false, typed = false, least = false, most = false, whole = false, blank = false, let_go = false;
                if (routed.Open(module, host, controlled, static_cast<int>(mode), 6, zoom)) {
                    const HWND inside = routed.child;
                    const auto control = [&]() { return ControlIn(routed.plugin.State(), 0); };
                    const auto stands = [&]() { return routed.plugin.controller->lpVtbl->getParamNormalized(routed.plugin.controller, kFirstControlParameter); };
                    const Area whole_bar = scaled(at.control(0, 4));
                    routed.handler.Forget();
                    ClickAt(inside, Place{whole_bar.left + whole_bar.width() / 8, whole_bar.middle().y});
                    bar = std::fabs(stands() - 0.125) < 0.02 && routed.handler.begun == 1 && routed.handler.ended == 1
                        && routed.handler.last_id == kFirstControlParameter;
                    press(inside, at.control(0, 4));
                    TypeKeys(routed.view, "4.75");
                    routed.view->lpVtbl->onKeyDown(routed.view, 0, kKeyReturn, 0);
                    typed = std::fabs(stands() - 0.5) < 0.001;
                    const Place low = spot(at.control(0, 2).middle()), high = spot(at.control(0, 3).middle());
                    DragFrom(inside, low, Place{low.x + px(20), low.y});
                    least = control().minimum > 2.0f && control().maximum == 7.5f;
                    press(inside, at.control(0, 3));
                    TypeKeys(routed.view, "8.1");
                    routed.view->lpVtbl->onKeyDown(routed.view, 0, kKeyReturn, 0);
                    most = std::fabs(control().maximum - 8.1f) < 0.001f;
                    DoubleClickAt(inside, high.x, high.y);
                    whole = control().minimum == 0.0f && control().maximum == 10.0f;
                    const auto before = routed.plugin.State();
                    press(inside, at.control(7, 1));    // a free one: nothing to change by its name
                    blank = routed.plugin.State() == before;
                    const Place name = spot(at.control(0, 1).middle());
                    RightClickAt(inside, name);
                    ClickAt(inside, Place{name.x + px(40), name.y + px(at.wide() ? 15 : 13)});
                    let_go = control().target == ud::ControlTarget::Off;
                }
                routed.Close();
                Report(bar && typed && least && most && whole && blank && let_go,
                       "UI-04 %s %d %%, Routing: a click in Control 1's bar puts it there in one gesture (%d), a number typed (%d), its lower end dragged (%d), "
                       "its upper typed (%d), a double click gives the whole range (%d), a free control stays (%d), the menu lets go of it (%d)",
                       names[mode], percent, bar, typed, least, most, whole, blank, let_go);
            }

            // 3. The arrow, the Macros button, Escape, the grip beside the arrow - and what the view keeps.
            {
                MorphWindow steps;
                std::string wrong;
                if (steps.Open(module, host, StateBytes(712, false, 0), static_cast<int>(mode), 0, zoom)) {
                    const HWND inside = steps.child;
                    const auto view_closed = ViewOf(steps.plugin.controller);
                    const auto sound = steps.plugin.State();
                    const Picture first = shown(inside);
                    const auto is_open = [&](int page) {
                        return height_is(inside, at.top() + at.height()) && TabShown(inside, mode, false, zoom) == page
                            && ViewOf(steps.plugin.controller) == ViewWithStrip(view_closed, static_cast<std::uint32_t>(page + 1));
                    };
                    const auto is_closed = [&]() { return height_is(inside, at.top()) && ViewOf(steps.plugin.controller) == view_closed; };
                    const auto expect = [&](bool right, const char* what) { wrong += right ? "" : std::string(" ") + what + ";"; };
                    expect(is_closed(), "closed at first");
                    press(inside, at.arrow());
                    expect(is_open(0), "the arrow opens Macros at first");
                    press(inside, at.tab(4));
                    expect(is_open(4), "Demos");
                    press(inside, at.close());
                    expect(is_closed(), "the arrow in the head closes");
                    const Picture again = shown(inside);
                    std::size_t apart = 0;
                    for (std::size_t byte = 0; mode != 4 && byte < again.rgb.size() && again.rgb.size() == first.rgb.size(); ++byte) {
                        apart += std::abs(again.rgb[byte] - first.rgb[byte]) > 8 ? 1 : 0;
                    }
                    expect(apart == 0 && again.rgb.size() == first.rgb.size(), "the window as it was");
                    press(inside, at.arrow());
                    expect(is_open(4), "the arrow opens the last tab, Demos");
                    ClickAt(inside, spot(at.button()));
                    expect(is_open(0), "the button goes to Macros");
                    ClickAt(inside, spot(at.button()));
                    expect(is_closed(), "the button on Macros closes");
                    press(inside, at.arrow());
                    press(inside, at.tab(5));
                    press(inside, at.close());
                    ClickAt(inside, spot(at.button()));
                    expect(is_open(0), "the button opens Macros, whatever the last tab");
                    const bool taken = steps.view->lpVtbl->onKeyDown(steps.view, 0, kKeyEscape, 0) == Steinberg_kResultTrue;
                    expect(!taken && is_open(0), "Escape is the host's and leaves the strip");
                    press(inside, at.tab(3));
                    RightClickAt(inside, spot(at.bar(0.5)));
                    const bool menu_closed = steps.view->lpVtbl->onKeyDown(steps.view, 0, kKeyEscape, 0) == Steinberg_kResultTrue;
                    expect(menu_closed && is_open(3), "Escape closes the menu, not the strip");
                    press(inside, at.close());
                    expect(is_closed() && steps.plugin.State() == sound, "closed again, the sound untouched");
                    if (zoom == 1.0f) {
                        // The grip is right of the arrow and still takes the window's corner; the arrow is where the larger layout has it.
                        DragFrom(inside, at.width() - 5, at.top() - 5, at.width() - 5 + at.width() / 4, at.top() - 5);
                        RECT client = {};
                        GetClientRect(inside, &client);
                        expect(std::abs(client.right * 4 - 5 * at.width()) <= 4 && std::abs(client.bottom * 4 - 5 * at.top()) <= 8, "the grip beside the arrow");
                        const Place arrow = at.arrow().middle();
                        ClickAt(inside, arrow.x * 5 / 4, arrow.y * 5 / 4);
                        GetClientRect(inside, &client);
                        expect(std::abs(client.bottom * 4 - 5 * (at.top() + at.height())) <= 8, "the arrow at 125 %");
                    }
                } else {
                    wrong = " no window;";
                }
                steps.Close();
                Report(wrong.empty(), "UI-04 %s %d %%: the arrow opens the strip on the window's last tab and closes it, the Macros button opens or shows Macros and "
                                      "closes from there, Escape leaves the strip, the grip works beside the arrow, the view keeps the tab only while open%s",
                       names[mode], percent, wrong.empty() ? "" : (" - wrong:" + wrong).c_str());
            }

            // 5. A host that gives no room: the same strip over the layout's lower part, all six tabs.
            {
                MorphWindow tight;
                const StripPlaces over{mode, true};
                int tabs = 0;
                bool works = false, closes = false, steady = false;
                if (tight.Open(module, host, project, static_cast<int>(mode), 0, zoom)) {
                    const HWND inside = tight.child;
                    const auto view_closed = ViewOf(tight.plugin.controller);
                    const Picture first = shown(inside);
                    tight.frame.refuse = true;
                    press(inside, at.arrow());
                    for (int page : {0, 1, 2, 3, 4, 5}) {
                        press(inside, over.tab(page));
                        if (zoom == 1.0f && page == 3) {
                            const Picture picture = shown(inside);
                            png::WriteRgb(paths.folder + "\\tabs_refused_" + names[mode] + ".png", picture.rgb.data(), picture.width, picture.height);
                        }
                        tabs += height_is(inside, at.top()) && told_is(tight) && TabShown(inside, mode, true, zoom) == page
                            && ViewOf(tight.plugin.controller) == ViewWithStrip(view_closed, static_cast<std::uint32_t>(page + 1)) ? 1 : 0;
                    }
                    steady = tight.frame.asked == 1;
                    press(inside, over.tab(3));
                    press(inside, over.morph(0));
                    press(inside, over.tab(1));
                    press(inside, over.pattern(12));
                    press(inside, over.tab(3));
                    press(inside, over.morph(1));
                    DragFrom(inside, spot(over.bar(0.9)), spot(over.bar(0.5)));
                    works = std::fabs(tight.Morph() - 0.5) < 0.005;
                    press(inside, over.close());
                    closes = tight.frame.asked == 1 && ViewOf(tight.plugin.controller) == view_closed && height_is(inside, at.top());
                    for (int undo = 0; undo < 3; ++undo) tight.Undo();
                    Pump(60);
                    if (mode != 4) closes = closes && ShareApart(first, shown(inside)) < 0.02;
                }
                tight.Close();
                Report(tabs == 6 && steady && works && closes,
                       "UI-04 %s %d %%, a host that refuses: the strip over the layout's lower part, %d/6 tabs, the host asked once (%d); Morph and Patterns work in "
                       "it (%d); closed, the layout is back (%d)", names[mode], percent, tabs, steady, works, closes);
            }
        }
    }

    // 4. A project keeps the tab: each number of SP01 opens its own; a number not known leaves the strip closed.
    for (unsigned mode = 0; mode < 5; ++mode) {
        int right = 0, unknown = 0;
        for (std::uint32_t tab = 1; tab <= 6; ++tab) {
            MorphWindow window;
            if (window.Open(module, host, StateBytes(712, false, 0), static_cast<int>(mode), tab)) {
                right += StripIsOpen(window.child, mode) && TabShown(window.child, mode) == static_cast<int>(tab) - 1
                    && ViewOf(window.plugin.controller) == ViewWithStrip(ViewStateBytes(mode), tab) ? 1 : 0;
            }
            window.Close();
        }
        for (const std::uint32_t tab : {7u, 256u, 0xffffffffu}) {
            MorphWindow window;
            if (window.Open(module, host, StateBytes(712, false, 0), static_cast<int>(mode), tab)) {
                unknown += !StripIsOpen(window.child, mode) && ViewOf(window.plugin.controller) == ViewStateBytes(mode) ? 1 : 0;
            }
            window.Close();
        }
        Report(right == 6 && unknown == 3, "UI-04 %s: a project opens the strip on the tab it was saved with (%d/6; 1 is Macros); a number not known leaves it "
                                           "closed (%d/3)", names[mode], right, unknown);
    }
}
#endif

#if defined(_WIN32)
/// R-33 and R-34 (the review of f2fb5b5, 23.12.2026), in the five layouts. R-33: the view's state given to an open window - a host
/// that keeps the window over a recall - is what it shows, and what it shows is what the project keeps: opened, another tab,
/// closed and back; with a host that refuses the room; not while the mouse is down, whose gesture ends first. R-34: a host that
/// says yes and gives less - the window never grows over what it gave: smaller at a zoom of its own, the strip under the layout,
/// where there is room for some of it, and at its old size again once the strip is closed; over the layout, as when the host
/// refuses, where it gave no more than before. The grip likewise.
void CheckStripHost(Module& module, HostContext& host) {
    const char* names[5] = {"compact", "wide", "matrix", "modern", "vintage"};
    for (unsigned mode = 0; mode < 5; ++mode) {
        const StripPlaces at{mode};
        const auto state = StateBytes(712, false, 0);
        const auto give = [&](MorphWindow& window, std::uint32_t tab) {
            Stream view;
            view.bytes = tab == 0 ? ViewStateBytes(mode) : ViewWithStrip(ViewStateBytes(mode), tab);
            const bool taken = window.plugin.controller->lpVtbl->setState(window.plugin.controller, view.AsStream()) == Steinberg_kResultOk;
            Pump(120);
            return taken;
        };
        const auto client_of = [](MorphWindow& window) {
            RECT client = {};
            GetClientRect(window.child, &client);
            Steinberg_ViewRect told = {};
            window.view->lpVtbl->getSize(window.view, &told);
            return told.right - told.left == client.right && told.bottom - told.top == client.bottom ? POINT{client.right, client.bottom} : POINT{-1, -1};
        };
        const auto kept = [&](MorphWindow& window, std::uint32_t tab) {
            return ViewOf(window.plugin.controller) == (tab == 0 ? ViewStateBytes(mode) : ViewWithStrip(ViewStateBytes(mode), tab));
        };
        {
            std::string wrong;
            const auto expect = [&](bool right, const std::string& what) { wrong += right ? "" : " " + what + ";"; };
            MorphWindow window;
            if (window.Open(module, host, state, static_cast<int>(mode))) {
                const auto sound = window.plugin.State();
                const auto shows = [&](std::uint32_t tab) {
                    const POINT size = client_of(window);
                    return size.x == at.width() && size.y == at.top() + (tab == 0 ? 0 : at.height()) && kept(window, tab)
                        && (tab == 0 || TabShown(window.child, mode) == static_cast<int>(tab) - 1);
                };
                window.handler.Forget();
                const int dirty = window.handler.dirty;
                int asked = window.frame.asked;
                for (const std::uint32_t tab : {4u, 6u, 0u, 6u, 1u, 1u, 0u}) {
                    const bool was_open = StripIsOpen(window.child, mode);
                    expect(give(window, tab) && shows(tab), "tab " + std::to_string(tab));
                    asked += was_open != (tab != 0) ? 1 : 0;
                }
                expect(window.frame.asked == asked, "the host asked " + std::to_string(window.frame.asked) + " times, not " + std::to_string(asked));
                expect(window.plugin.State() == sound && window.handler.begun == 0 && window.handler.dirty == dirty && !window.Undo(), "nothing but the view");
                // The mouse down on Expression's bar: the strip stays until it is let go; one whole gesture.
                give(window, 1);
                const Place bar = at.expression(0.5);
                window.handler.Forget();
                SendMessageW(window.child, WM_MOUSEMOVE, 0, MAKELPARAM(bar.x, bar.y));
                SendMessageW(window.child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(bar.x, bar.y));
                SendMessageW(window.child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(bar.x + 20, bar.y));
                give(window, 0);
                const bool held = StripIsOpen(window.child, mode);
                SendMessageW(window.child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(bar.x + 30, bar.y));
                SendMessageW(window.child, WM_LBUTTONUP, 0, MAKELPARAM(bar.x + 30, bar.y));
                Pump(120);
                expect(held && window.handler.begun == 1 && window.handler.ended == 1 && window.handler.in_order && shows(0),
                       "with the mouse down (held " + std::to_string(held) + ", begun " + std::to_string(window.handler.begun) + ", ended "
                           + std::to_string(window.handler.ended) + ", closed after " + std::to_string(shows(0)) + ")");
                // A host that refuses: open, over the layout; closed again, no question. And one that keeps the room.
                window.frame.refuse = true;
                give(window, 5);
                POINT size = client_of(window);
                expect(size.y == at.top() && TabShown(window.child, mode, true) == 4 && kept(window, 5), "refused, over the layout");
                give(window, 0);
                expect(shows(0), "refused, closed");
                window.frame.refuse = false;
                give(window, 2);
                window.frame.refuse = true;
                give(window, 0);
                expect(shows(2), "a host that keeps the room: open, and kept open");
                window.frame.refuse = false;
            } else {
                wrong = " no window;";
            }
            window.Close();
            Report(wrong.empty(), "R-33 %s: the view's state given to the open window - tabs 4, 6, closed, 6, 1, closed, with the mouse down, a host that refuses -: "
                                  "shown is what was given, kept is what is shown, no gesture, no step of Undo%s",
                   names[mode], wrong.empty() ? "" : (" - wrong:" + wrong).c_str());
        }
        {
            std::string wrong;
            const auto expect = [&](bool right, const std::string& what) { wrong += right ? "" : " " + what + ";"; };
            const auto words = [](POINT size) { return " (" + std::to_string(size.x) + " x " + std::to_string(size.y) + ")"; };
            MorphWindow window;
            if (window.Open(module, host, state, static_cast<int>(mode))) {
                // Room for some of it: 90 %, all of it within the room, the strip under the layout.
                const int some = at.top() + at.height() - 60, whole = at.top() + at.height();
                window.frame.room = some;
                ClickAt(window.child, at.arrow());
                Pump(60);
                POINT size = client_of(window);
                expect(size.y > 0 && size.y <= some && size.x <= at.width() && std::abs(size.y * 10 - whole * 9) <= 10 && std::abs(size.x * 10 - at.width() * 9) <= 10,
                       "some room: 90 % within " + std::to_string(some) + words(size));
                expect(TabShown(window.child, mode, false, 0.9) == 0, "some room: Macros under the layout");
                const Area close = at.close();
                ClickAt(window.child, close.middle().x * 9 / 10, close.middle().y * 9 / 10);
                Pump(60);
                size = client_of(window);
                expect(size.x == at.width() && size.y == at.top() && kept(window, 0), "closed: the size it had" + words(size));
                // No more than before: over the layout, as when it refuses.
                window.frame.room = at.top();
                ClickAt(window.child, at.arrow());
                Pump(60);
                size = client_of(window);
                expect(size.x == at.width() && size.y == at.top() && TabShown(window.child, mode, true) == 0 && kept(window, 1), "no room: over the layout" + words(size));
                ClickAt(window.child, StripPlaces{mode, true}.close());
                Pump(60);
                size = client_of(window);
                expect(size.y == at.top() && kept(window, 0), "no room: closed" + words(size));
                // The grip drawn out by a quarter: the window stays within the room.
                DragFrom(window.child, at.width() - 5, at.top() - 5, at.width() - 5 + at.width() / 4, at.top() - 5 + at.top() / 4);
                Pump(60);
                size = client_of(window);
                expect(size.x == at.width() && size.y == at.top() && kept(window, 0), "the grip" + words(size));
                window.frame.room = 0;
                // The host's own size, without asking what fits: within it. A pixel or two short is not another zoom.
                Steinberg_ViewRect low = {0, 0, at.width(), at.top() * 9 / 10 - 20}, nearly = {0, 0, at.width() - 2, at.top() - 2};
                window.view->lpVtbl->onSize(window.view, &nearly);
                Steinberg_ViewRect told = {};
                window.view->lpVtbl->getSize(window.view, &told);
                expect(told.right == at.width() && told.bottom == at.top(), "two pixels short: 100 %");
                window.view->lpVtbl->onSize(window.view, &low);
                window.view->lpVtbl->getSize(window.view, &told);
                expect(told.bottom <= low.bottom && told.bottom > low.bottom * 9 / 10, "a lower size of the host's (" + std::to_string(told.bottom) + " of "
                       + std::to_string(low.bottom) + ")");
            } else {
                wrong = " no window;";
            }
            window.Close();
            Report(wrong.empty(), "R-34 %s: a host that says yes and gives less: the window within what it gave - 90 %% with the strip under the layout, its size back when "
                                  "closed; no more than before: the strip over the layout; the grip and the host's own size stay within%s",
                   names[mode], wrong.empty() ? "" : (" - wrong:" + wrong).c_str());
        }
    }
}
#endif

#if defined(_WIN32)
/// QA pictures (no checks), in each of the five layouts: the strip closed with its arrow, the six tabs, the table behind
/// Values..., the menu of Morph's bar as at first and with Expression moving Morph, and Macros then.
void SaveStripViews(Module& module, HostContext& host, const Paths& paths) {
    const ud::Patch a = ud::kPedalPatches.patch[PlaceOfName("611")];
    ud::Patch b = a;
    for (ud::BandParams& band : b.band) {
        band.time_ms *= 0.5f;
        band.pan = -band.pan;
    }
    std::vector<ControlBytes> controls(8);
    controls[1] = {0.33f, ud::ControlTarget::Feedback, 4, 2.0f, 7.5f};
    controls[2] = {0.75f, ud::ControlTarget::Time, 7, 0.0f, 100.0f};
    controls[4] = {0.25f, ud::ControlTarget::Pan, 8, -10.0f, 10.0f};
    const char* names[5] = {"5-compact", "2-wide", "3-matrix", "1-modern", "4-vintage"};
    const char* pages[6] = {"1-macros", "2-patterns", "3-randomize", "4-morph", "5-demos", "6-routing"};
    for (unsigned mode = 0; mode < 5; ++mode) {
        const StripPlaces at{mode};
        MorphWindow window;
        const auto save = [&](const std::string& name) {
            SendMessageW(window.child, WM_MOUSELEAVE, 0, 0);
            const Picture picture = PictureOf(window.child, false);
            png::WriteRgb(paths.folder + "\\" + names[mode] + "-" + name + ".png", picture.rgb.data(), picture.width, picture.height);
        };
        if (window.Open(module, host, MorphStateBytes(611, a, b, 0.5f, 4), static_cast<int>(mode))) {
            save("0-closed");
            const auto tip = [&](Place place, const char* name) {
                SendMessageW(window.child, WM_MOUSEMOVE, 0, MAKELPARAM(place.x, place.y));
                Sleep(400);                         // no message in between: the pointer is not really there
                SendMessageW(window.child, WM_TIMER, 1, 0);
                const Picture picture = PictureOf(window.child, false);
                png::WriteRgb(paths.folder + "\\" + names[mode] + "-" + name + ".png", picture.rgb.data(), picture.width, picture.height);
            };
            tip(at.arrow().middle(), "0-closed-tip");
            for (int page = 0; page < 5; ++page) {
                OpenPage(window.child, page, mode);
                if (page == 3) tip(at.bar(0.5), "4-morph-tip");
                if (page == 4) tip(at.demo(4).middle(), "5-demos-tip");
                if (page == 2) {
                    ClickAt(window.child, at.lock_value(0));
                    ClickAt(window.child, at.lock_tap(0));
                }
                save(pages[page]);
                if (page == 2) {
                    ClickAt(window.child, at.values());
                    save("3-randomize-values");
                }
            }
            OpenPage(window.child, 3, mode);
            RightClickAt(window.child, at.bar(0.5));
            save("4-morph-menu");
            ClickAt(window.child, MorphMenuItem(at, 0));
            RightClickAt(window.child, at.bar(0.5));
            save("4-morph-menu-expression");
            window.view->lpVtbl->onKeyDown(window.view, 0, kKeyEscape, 0);
            OpenPage(window.child, 0, mode);
            save("1-macros-expression-moves-morph");
            CloseStrip(window.child, mode);
            window.frame.refuse = true;
            ClickAt(window.child, at.button());
            ClickAt(window.child, StripPlaces{mode, true}.tab(3));
            save("7-no-room-from-the-host");
        }
        window.Close();
        MorphWindow routed;
        if (routed.Open(module, host, StateBytes(611, false, 0, controls), static_cast<int>(mode))) {
            OpenPage(routed.child, 0, mode);
            ClickAt(routed.child, at.card(0));      // C1: Space
            OpenPage(routed.child, 5, mode);
            SendMessageW(routed.child, WM_MOUSELEAVE, 0, 0);
            const Picture picture = PictureOf(routed.child, false);
            png::WriteRgb(paths.folder + "\\" + names[mode] + "-" + pages[5] + ".png", picture.rgb.data(), picture.width, picture.height);
        }
        routed.Close();
    }
}
#endif

#if defined(_WIN32)
/// The window between two of its looks (R-38), and a project saved while the host has not yet passed on what was chosen in it (R-43).
void CheckChoiceWindow(Module& module, HostContext& host) {
    const auto listed = PresentRun(true);           // one after the other in the list, from 88 on; before them stands 87
    if (!EnoughPrograms(listed, 5, "R-38, R-43, R-48")) return;
    const int first = listed.front();
    float silence[64] = {}, left[64], right[64];
    const auto clean = StateBytes(NumberOf(0), false, 0, std::vector<ControlBytes>(8));
    const auto play = [&](MorphWindow& window, const std::vector<std::pair<Steinberg_Vst_ParamID, double>>& points, Reported* reported = nullptr) {
        Changes changes;
        for (const auto& point : points) changes.Add(point.first, point.second);
        window.plugin.Play(silence, silence, left, right, 64, &changes, nullptr, nullptr, false, nullptr, reported);
    };
    const auto key = [](MorphWindow& window, int code) {
        window.view->lpVtbl->onKeyDown(window.view, 0, static_cast<Steinberg_int16>(code), 0);
        window.view->lpVtbl->onKeyUp(window.view, 0, static_cast<Steinberg_int16>(code), 0);
    };
    const auto heard = [&](MorphWindow& window) {
        for (int block = 0; block < 60; ++block) play(window, {});
        const Stereo music = TestSound(48000.0, 1.0);
        return window.Play(music);
    };
    // MIDI chooses a program, a lane then moves Patch to 45 on both sides - with a look of the window between the two or none, the program
    // told to the controller by the host or not. Home, before the window has looked or after: 1 is shown, told, kept and heard - the bits of a
    // plug-in given the same blocks and Home's two values by hand, and not those of one that stays at 45.
    {
        int right_one = 0, runs = 0;
        std::string wrong;
        const auto by_hand = [&](bool home) {
            Instance plain;
            plain.Make(module, host, nullptr);
            plain.RecallState(clean);
            plain.Start(48000.0, 512);
            const auto block = [&](const std::vector<std::pair<Steinberg_Vst_ParamID, double>>& points) {
                Changes changes;
                for (const auto& point : points) changes.Add(point.first, point.second);
                plain.Play(silence, silence, left, right, 64, &changes);
            };
            block({{kFactoryByCc, (first - 1) / 127.0}});
            block({{kPatchParameter, NormalizedOf(44)}});
            block({{kPatchParameter, NormalizedOf(home ? 0 : 44)}, {kNewPatchParameter, 0.0}});
            for (int quiet = 0; quiet < 60; ++quiet) block({});
            const Stereo music = TestSound(48000.0, 1.0);
            Stereo out;
            out.Resize(music.size());
            for (std::size_t at = 0; at < music.size(); at += 512) {
                const int frames = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                plain.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, frames);
            }
            plain.Stop();
            plain.Free();
            return out;
        };
        const Stereo at_home = by_hand(true), at_45 = by_hand(false);
        const bool tells = Peak(at_home) > 0.001 && Compare(at_home, at_45).samples > 0;
        for (const bool passes_on : {true, false}) {
            for (const bool look_between : {true, false}) {
                for (const bool look_after : {true, false}) {
                    MorphWindow window;
                    if (!window.Open(module, host, clean, 3)) {
                        window.Close();
                        continue;
                    }
                    KnowParameters(window.plugin);
                    auto* controller = window.plugin.controller;
                    Reported reported;
                    play(window, {{kFactoryByCc, (first - 1) / 127.0}}, &reported);
                    if (passes_on) controller->lpVtbl->setParamNormalized(controller, kNewPatchParameter, reported.Last(kNewPatchParameter));
                    if (look_between) Pump(120);
                    controller->lpVtbl->setParamNormalized(controller, kPatchParameter, NormalizedOf(44));
                    play(window, {{kPatchParameter, NormalizedOf(44)}});
                    if (look_after) Pump(120);
                    window.handler.Forget();
                    key(window, kKeyHome);
                    const auto told = window.handler.told;
                    play(window, told);
                    Pump(120);
                    const Sides sides = SidesOf(window.plugin);
                    const std::string name = ShownName(window.child);
                    const Stereo sound = heard(window);
                    ++runs;
                    const bool good = sides.playing == NumberOf(0) && sides.Agree() && name == LabelOf(0) && told.size() == 2 && Compare(sound, at_home).samples == 0;
                    right_one += good ? 1 : 0;
                    if (!good) {
                        wrong += std::string(" [") + (passes_on ? "told " : "") + (look_between ? "look " : "") + (look_after ? "look " : "") + "shows " + name + ", plays "
                            + std::to_string(sides.playing) + "]";
                    }
                    window.Close();
                }
            }
        }
        Report(tells && runs == 8 && right_one == runs, "R-38 MIDI to %d, a lane of Patch to 45, Home in the window - with and without a look of the window between, the program told the "
               "controller or not: preset 1 is shown, told to the host by both parameters, kept and heard, to the bit (%d/%d; 45 would sound otherwise, %d)%s", first, right_one, runs, tells,
               wrong.c_str());
    }
    // The host stands still: what is chosen in the window reaches the processor with its next block. A project saved before has it
    // already - and what a lane has said since is not lost by it.
    {
        MorphWindow window;
        const bool opened = window.Open(module, host, StateBytes(NumberOf(kBeforeTheRun), false, 0, std::vector<ControlBytes>(8)), 3);
        bool next = false, reopened = false, passed = false, back = false, lane = false;
        if (opened) {
            KnowParameters(window.plugin);
            auto* controller = window.plugin.controller;
            window.handler.Forget();
            key(window, kKeyDown);
            Pump(120);
            const auto saved = window.plugin.State();
            const Presets kept = PresetsIn(saved);
            next = window.handler.told.size() == 1 && kept.playing == 2000 + first && kept.patch == NumberOf(kBeforeTheRun) && ShownName(window.child) == NewLabelOf(first);
            Instance other;
            other.Make(module, host, nullptr);
            reopened = other.RecallState(saved) && SidesOf(other).playing == 2000 + first && other.State() == saved;
            other.Free();
            // A host that tells its controller at once what it was told, the processor later.
            controller->lpVtbl->setParamNormalized(controller, kNewPatchParameter, NewPatchOf(first));
            const bool still = PresetsIn(window.plugin.State()).playing == 2000 + first;
            play(window, window.handler.told);
            passed = still && window.plugin.State() == saved;
            window.handler.Forget();
            key(window, kKeyUp);
            back = PresetsIn(window.plugin.State()).Playing() == NumberOf(kBeforeTheRun) && !PresetsIn(window.plugin.State()).tagged;
            play(window, window.handler.told);
            // The lanes play on and have the last word: chosen in the window, not passed on, then another value from the host.
            window.handler.Forget();
            key(window, kKeyDown);
            play(window, {{kNewPatchParameter, 0.0}, {kPatchParameter, NormalizedOf(20)}});
            lane = PresetsIn(window.plugin.State()).Playing() == NumberOf(20);
        }
        window.Close();
        Report(opened && next && reopened && passed && back && lane, "R-43 87 and, with the host standing still, Down: the project saved now has %d (%d), opens with it (%d), is the same once the "
               "host has passed it on (%d); Up likewise (%d); a lane's later word counts, not the window's (%d)", first, next, reopened, passed, back, lane);
    }

    // What a project sounds like, opened in a plug-in of its own; and the project saved again.
    const auto opened_sound = [&](const std::vector<unsigned char>& state, int* plays, bool* same_bytes) {
        Instance other;
        other.Make(module, host, nullptr);
        const bool taken = other.RecallState(state) && other.Start(48000.0, 512);
        if (plays != nullptr) *plays = SidesOf(other).playing;
        if (same_bytes != nullptr) *same_bytes = taken && other.State() == state;
        const Stereo music = TestSound(48000.0, 3.0);       // longer than any preset's first repeat: two of them are alike before it
        Stereo out;
        out.Resize(music.size());
        for (std::size_t at = 0; at < music.size(); at += 512) {
            const int frames = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
            other.Play(music.left.data() + at, music.right.data() + at, out.left.data() + at, out.right.data() + at, frames);
        }
        other.Stop();
        other.Free();
        return out;
    };
    const auto project_of = [&](int program) {
        Instance maker;
        maker.Make(module, host, nullptr);
        maker.RecallState(StateBytes(NumberOf(kBeforeTheRun), false, 0, std::vector<ControlBytes>(8)));
        maker.Start(48000.0);
        Changes changes;
        changes.Add(kNewPatchParameter, NewPatchOf(program));
        maker.Play(silence, silence, left, right, 64, &changes);
        const auto state = maker.State();
        maker.Stop();
        maker.Free();
        return state;
    };
    const auto say = [&](MorphWindow& window, int program) {
        window.plugin.controller->lpVtbl->setParamNormalized(window.plugin.controller, kNewPatchParameter, NewPatchOf(program));
    };
    const auto kept_program = [](MorphWindow& window) { return SidesOf(window.plugin).kept_program; };
    const auto shows = [&](MorphWindow& window, int program) { return SidesOf(window.plugin).shown_program == program && ShownName(window.child) == NewLabelOf(program); };
    // What the window comes to by its timer, which looks every 40 ms and later on a busy machine, and what it stays at: up to 0.6 s for it, then a look more.
    const auto comes_to = [&](MorphWindow& window, int program) {
        const auto there = [&] { return shows(window, program) && kept_program(window) == program; };
        for (int waited = 0; waited < 600 && !there(); waited += 20) Pump(20);
        Pump(60);
        return there();
    };

    // R-48: two programs by a lane or by MIDI, the host standing still, Down in the window - and only then the host tells the controller of the
    // two, one of them or both, in either order, the window's own choice among them, or of a value nobody has heard. No sound has been played since and the
    // processor has heard nothing new: the window's choice is shown and kept, the project opens with it and sounds as it does. It plays once the host
    // passes it on; a new word of the lane for the processor takes its place.
    {
        const int before = listed[1], now = listed[2], chosen = listed[3], other = listed[4];
        const Stereo as_chosen = opened_sound(project_of(chosen), nullptr, nullptr), as_now = opened_sound(project_of(now), nullptr, nullptr);
        const bool tells = Peak(as_chosen) > 0.001 && Compare(as_chosen, as_now).samples > 0;
        const std::vector<std::vector<int>> late_words = {{},         {now},      {before}, {before, now}, {now, before}, {chosen, before, now}, {before, now, chosen}, {before, before, before},
                                                          {other, now}};
        int right_one = 0, runs = 0, passed_on = 0, lane_counts = 0;
        std::string wrong;
        for (const bool midi : {false, true}) {
            for (const auto& words : late_words) {
                for (const bool lane_after : {false, true}) {
                    MorphWindow window;
                    if (!window.Open(module, host, StateBytes(NumberOf(kBeforeTheRun), false, 0, std::vector<ControlBytes>(8)), 3)) {
                        window.Close();
                        continue;
                    }
                    for (const int program : {before, now}) {
                        play(window, {midi ? std::pair<Steinberg_Vst_ParamID, double>{kFactoryByCc, (program - 1) / 127.0}
                                           : std::pair<Steinberg_Vst_ParamID, double>{kNewPatchParameter, NewPatchOf(program)}});
                    }
                    Pump(120);
                    window.handler.Forget();
                    key(window, kKeyDown);
                    Pump(60);
                    const auto told = window.handler.told;
                    for (const int word : words) say(window, word);
                    Pump(120);
                    const auto saved = window.plugin.State();
                    int plays = 0;
                    bool same_bytes = false;
                    const Stereo sound = opened_sound(saved, &plays, &same_bytes);
                    ++runs;
                    const bool good = told.size() == 1 && shows(window, chosen) && kept_program(window) == chosen && plays == 2000 + chosen && same_bytes
                        && Compare(sound, as_chosen).samples == 0;
                    right_one += good ? 1 : 0;
                    if (!good && wrong.size() < 300) {
                        wrong += std::string(" [") + (midi ? "MIDI, late:" : "lane, late:");
                        for (const int word : words) wrong += " " + std::to_string(word);
                        wrong += ": shows " + ShownName(window.child) + ", opens with " + std::to_string(plays - 2000) + "]";
                    }
                    if (lane_after) {
                        play(window, {{kNewPatchParameter, NewPatchOf(other)}});
                        lane_counts += comes_to(window, other) ? 1 : 0;
                    } else {
                        play(window, told);
                        passed_on += comes_to(window, chosen) ? 1 : 0;
                    }
                    window.Close();
                }
            }
        }
        Report(tells && runs == 36 && right_one == runs && passed_on == runs / 2 && lane_counts == runs / 2,
               "R-48 %d and %d by a lane or MIDI, then %d chosen in the window with the host standing still, and the host's old words for the controller after it: %d is shown, kept, opened and "
               "heard, to the bit (%d/%d; %d would sound otherwise, %d); it plays once passed on (%d), a new word of the lane takes its place (%d)%s",
               before, now, chosen, chosen, right_one, runs, now, tells, passed_on, lane_counts, wrong.c_str());
    }

    // Two choices one after the other, and the host has passed on only the first: the second is on its way still, shown and kept. The same value again is a
    // lane's own, later word.
    {
        const int one = listed[0], two = listed[1];
        MorphWindow window;
        const bool opened = window.Open(module, host, StateBytes(NumberOf(kBeforeTheRun), false, 0, std::vector<ControlBytes>(8)), 3);
        std::string steps;
        const auto note = [&](bool good) { steps += good ? "1" : "0"; };
        if (opened) {
            window.handler.Forget();
            key(window, kKeyDown);
            key(window, kKeyDown);
            Pump(60);
            const auto told = window.handler.told;
            note(told.size() == 2 && shows(window, two) && kept_program(window) == two);
            play(window, {told.front()});
            Pump(60);
            note(shows(window, two) && kept_program(window) == two);
            say(window, one);                       // the host's echo of the first, late
            Pump(60);
            note(shows(window, two) && kept_program(window) == two);
            play(window, {told.front()});
            note(comes_to(window, one));
            play(window, {told.back()});
            note(comes_to(window, two));
        }
        window.Close();
        Report(steps == "11111", "R-48 %d and %d chosen one after the other, the host passes on the first: %d is shown and kept meanwhile, the first's echo changes nothing; %d again is a lane's word and "
               "counts, then the second plays (%s)", one, two, two, one, steps.c_str());
    }

    // Several choices one after the other since the host's last block, and of what each parameter was told it passes on the last alone, as its value at
    // one moment: that plays, and nothing else is waited for. A lane's word after it - in the next block, or in the same - is the lane's, though the
    // host went past the same value a moment ago: shown, kept, the project opened, and heard, the bits of a plug-in that has had the host's blocks alone.
    {
        struct Case {
            std::vector<int> keys;
            int lane;                               // which of the listed the lane is at
            bool one_block;
        };
        const std::vector<Case> cases = {{{kKeyDown, kKeyDown, kKeyUp}, 1, false},
                                         {{kKeyDown, kKeyDown, kKeyUp}, 1, true},
                                         {{kKeyDown, kKeyDown, kKeyDown, kKeyUp, kKeyUp}, 2, false},
                                         {{kKeyDown, kKeyUp, kKeyDown, kKeyUp}, 0, false}};
        const auto start = StateBytes(NumberOf(kBeforeTheRun), false, 0, std::vector<ControlBytes>(8));
        const auto blocks_of = [&](const Case& one, const std::vector<std::pair<Steinberg_Vst_ParamID, double>>& told) {
            std::vector<Changes> blocks(one.one_block ? 1 : 2);
            for (const Steinberg_Vst_ParamID id : {kPatchParameter, kNewPatchParameter}) {
                std::vector<std::pair<Steinberg_int32, double>> points;
                for (const auto& edit : told) {
                    if (edit.first == id) points = {{0, edit.second}};
                }
                const std::pair<Steinberg_int32, double> lane = {one.one_block ? 32 : 0, NewPatchOf(listed[static_cast<std::size_t>(one.lane)])};
                if (id == kNewPatchParameter && one.one_block) points.push_back(lane);
                if (!points.empty()) blocks.front().Line(id, points);
                if (id == kNewPatchParameter && !one.one_block) blocks.back().Line(id, {lane});
            }
            return blocks;
        };
        int right_one = 0;
        std::string wrong;
        for (const Case& one : cases) {
            const int expected = listed[static_cast<std::size_t>(one.lane)];
            MorphWindow window;
            if (!window.Open(module, host, start, 3)) {
                window.Close();
                continue;
            }
            window.handler.Forget();
            for (const int code : one.keys) key(window, code);
            Pump(60);
            auto blocks = blocks_of(one, window.handler.told);
            for (Changes& changes : blocks) window.plugin.Play(silence, silence, left, right, 64, &changes);
            const bool agreed = comes_to(window, expected);
            const auto saved = window.plugin.State();
            int opens = 0;
            const Stereo opened = opened_sound(saved, &opens, nullptr), sound = heard(window);
            Instance plain;
            plain.Make(module, host, nullptr);
            plain.RecallState(start);
            plain.Start(48000.0, 512);
            for (Changes& changes : blocks) plain.Play(silence, silence, left, right, 64, &changes);
            const auto alone = plain.State();
            for (int block = 0; block < 60; ++block) plain.Play(silence, silence, left, right, 64);
            const Stereo music = TestSound(48000.0, 1.0);
            Stereo by_hand;
            by_hand.Resize(music.size());
            for (std::size_t at = 0; at < music.size(); at += 512) {
                const int frames = static_cast<int>(std::min<std::size_t>(512, music.size() - at));
                plain.Play(music.left.data() + at, music.right.data() + at, by_hand.left.data() + at, by_hand.right.data() + at, frames);
            }
            plain.Stop();
            plain.Free();
            const bool good = agreed && opens == 2000 + expected && Peak(sound) > 0.001 && Compare(sound, by_hand).samples == 0 && Compare(opened, opened_sound(alone, nullptr, nullptr)).samples == 0;
            right_one += good ? 1 : 0;
            if (!good) {
                wrong += " [" + std::to_string(one.keys.size()) + " keys" + (one.one_block ? ", one block" : "") + ", the lane at " + std::to_string(expected) + ": shows " + ShownName(window.child) + ", opens with "
                    + std::to_string(opens - 2000) + "]";
            }
            window.Close();
        }
        Report(right_one == static_cast<int>(cases.size()), "R-48 from 87, by keys of the window, there and back between two blocks of the host's, the last alone passed on, then a lane at one of the others: what "
               "the lane says is shown, kept, opened and heard, to the bit (%d/%zu)%s", right_one, cases.size(), wrong.c_str());
    }

    // By the clock: a program a lane has left a moment ago, told the controller late, is an old one for a second from then - it had played for more than a second,
    // heard once; or had come back a moment before. And a lane through every program of the original's in a moment, the host telling the first of them last. What plays
    // is shown - the lane's last, Loop Sampling 3, has no number in the list -, and Down goes on from it: to 88, before which it stood.
    {
        const int before = listed[0], now = listed[1];
        const auto lane = [&](MorphWindow& window, int program) { play(window, {{kNewPatchParameter, NewPatchOf(program)}}); };
        std::string steps;
        for (const bool came_back : {false, true}) {
            MorphWindow window;
            if (window.Open(module, host, StateBytes(NumberOf(kBeforeTheRun), false, 0, std::vector<ControlBytes>(8)), 3)) {
                lane(window, before);
                if (came_back) {
                    Pump(100);
                    lane(window, listed[3]);
                    Pump(250);
                    lane(window, before);
                }
                Pump(came_back ? 80 : 1150);
                lane(window, now);
                Pump(came_back ? 700 : 200);
                say(window, before);
                Pump(60);
                const bool stays = shows(window, now) && kept_program(window) == now;
                key(window, kKeyDown);
                Pump(60);
                steps += stays && shows(window, listed[2]) ? "1" : "0";
            }
            window.Close();
        }
        for (const bool one_block : {true, false}) {
            MorphWindow window;
            if (window.Open(module, host, clean, 3)) {
                std::vector<std::pair<Steinberg_int32, double>> points;
                for (int step = 0; step < kFactoryPlaces; ++step) points.push_back({4 * step, NormalizedOf(step)});
                if (one_block) {
                    float quiet[512] = {}, l[512], r[512];
                    Changes changes;
                    changes.Line(kPatchParameter, points);
                    window.plugin.Play(quiet, quiet, l, r, 512, &changes);
                } else {
                    for (const auto& point : points) play(window, {{kPatchParameter, point.second}});
                }
                Pump(60);
                window.plugin.controller->lpVtbl->setParamNormalized(window.plugin.controller, kPatchParameter, NormalizedOf(0));
                Pump(60);
                const Sides sides = SidesOf(window.plugin);
                const bool stays = sides.Agree() && sides.playing == NumberOf(kFactoryPlaces - 1) && ShownName(window.child) == LabelOf(kFactoryPlaces - 1);
                key(window, kKeyDown);
                Pump(60);
                steps += stays && shows(window, listed[0]) ? "1" : "0";
            }
            window.Close();
        }
        Report(steps == "1111", "R-48 a program a lane has left, told the controller late - it had played over a second, or come back a moment before -, and the first of a lane's %d in a moment, in one block or in as many: what "
               "plays is shown, and Down goes on from it (%s)", kFactoryPlaces, steps.c_str());
    }

    // R-50: Compare's keys play at once, as Undo does, whether the host passes the change on or not - and it is told. A plain choice waits for the host.
    {
        const int a = listed[0], b = listed[1];
        const auto run = [&](bool compare, bool passes_on, std::string& steps) {
            MorphWindow window;
            Stereo sound;
            if (!window.Open(module, host, project_of(a), 1)) {
                window.Close();
                return sound;
            }
            const auto pass_on = [&] {
                play(window, window.handler.told);
                window.handler.Forget();
                Pump(60);
            };
            ClickAt(window.child, 540, 31);         // B, as A so far
            Pump(60);
            pass_on();
            key(window, kKeyDown);
            pass_on();
            steps += kept_program(window) == b ? "1" : "0";
            for (int block = 0; block < 160; ++block) play(window, {});
            window.handler.Forget();
            if (compare) ClickAt(window.child, 500, 31);
            else key(window, kKeyUp);
            Pump(60);
            const auto told = window.handler.told;
            steps += told.size() == 1 && told.front().first == kNewPatchParameter && told.front().second == NewPatchOf(a) && shows(window, a) && kept_program(window) == a ? "1" : "0";
            play(window, passes_on ? told : std::vector<std::pair<Steinberg_Vst_ParamID, double>>{});
            for (int block = 0; block < 60; ++block) play(window, {});
            sound = window.Play(TestSound(48000.0, 3.0));
            Pump(120);
            const int plays = compare || passes_on ? a : b;
            steps += shows(window, plays) && kept_program(window) == plays ? "1" : "0";
            window.Close();
            return sound;
        };
        std::string steps[4];
        const Stereo compared = run(true, false, steps[0]), compared_passed = run(true, true, steps[1]), chosen = run(false, false, steps[2]), chosen_passed = run(false, true, steps[3]);
        const bool at_once = Peak(compared) > 0.001 && Compare(compared, compared_passed).samples == 0, waits = Compare(chosen, chosen_passed).samples > 0;
        Report(at_once && waits && steps[0] == "111" && steps[1] == "111" && steps[2] == "111" && steps[3] == "111",
               "R-50 A is %d, B %d; the key A: %d plays at once, told the host, and goes on playing where the host does not pass it on - the same bits as where it does (%d; %s, %s); Up to %d waits for "
               "the host, and a second of sound later the window is back at what plays (%d; %s, %s)", a, b, a, at_once, steps[0].c_str(), steps[1].c_str(), a, waits, steps[2].c_str(),
               steps[3].c_str());
    }
}

/// The new presets in the window, in each of its five layouts: the arrows and keys go 87, 88 .., the last of them, 128 Blank, U1 and
/// back, and 81, 82, 83; the list has them where their numbers are, the one that plays marked in the middle; a row clicked; Undo. The host
/// is told each preset by its own parameter, in whole gestures, and what it hands to the processor plays. Loop Sampling, which the list
/// leaves out, is there while a project plays it, between 87 and 88, and gone with the next preset.
void CheckNewList(Module& module, HostContext& host, const Paths& paths) {
    const char* names[5] = {"compact", "wide", "matrix", "modern", "vintage"};
    const auto listed = PresentRun(true);
    if (!EnoughPrograms(listed, 5, "NP the window")) return;
    const auto all_listed = PresentPrograms(true);
    const bool has_82 = std::find(all_listed.begin(), all_listed.end(), 82) != all_listed.end();
    const std::size_t half = (listed.size() - 1) / 2;
    const int first = listed.front(), second = listed[1], middle = listed[half], below = listed[half + 1], last = listed.back();
    int right = 0;
    std::string wrong;
    for (int mode = 0; mode < 5; ++mode) {
        const bool wide = mode != 0, vintage = mode == 4;
        const Place previous = vintage ? Place{382, 149} : wide ? Place{165, 31} : Place{22, 25};
        const Place next = vintage ? Place{419, 149} : wide ? Place{195, 31} : Place{44, 25};
        const Place name = vintage ? Place{200, 150} : wide ? Place{330, 31} : Place{200, 25};
        const int rows_top = vintage ? 318 : wide ? 162 : 131, row_height = wide ? 27 : 19, rows = vintage ? 13 : wide ? 18 : 21;
        const int list_left = vintage ? 40 : wide ? 215 : 60;
        MorphWindow window;
        if (!window.Open(module, host, StateBytes(NumberOf(kBeforeTheRun), false, 0, std::vector<ControlBytes>(8)), mode)) {
            window.Close();
            wrong += std::string(" ") + names[mode] + ":closed";
            continue;
        }
        KnowParameters(window.plugin);
        auto* controller = window.plugin.controller;
        using Told = std::vector<std::pair<Steinberg_Vst_ParamID, double>>;
        // The host hands what it was told to the processor, in one block; the window has its time; then all three say the same.
        const auto is = [&](const Told& told, int step, int program) {
            const bool whole = window.handler.told == told && window.handler.in_order && window.handler.begun == window.handler.ended;
            Changes changes;
            for (const auto& one : window.handler.told) changes.Add(one.first, one.second);
            float silence[64] = {}, left[64], out_right[64];
            window.plugin.Play(silence, silence, left, out_right, 64, &changes);
            window.handler.Forget();
            Pump(120);
            const Presets kept = PresetsIn(window.plugin.State());
            return whole && ShownName(window.child) == (program != 0 ? NewLabelOf(program) : LabelOf(step))
                && controller->lpVtbl->getParamNormalized(controller, kPatchParameter) == NormalizedOf(step)
                && controller->lpVtbl->getParamNormalized(controller, kNewPatchParameter) == NewPatchOf(program)
                && kept.Playing() == (program != 0 ? 2000 + program : NumberOf(step)) && kept.Patch() == NumberOf(step);
        };
        const auto key = [&](int code) { return window.view->lpVtbl->onKeyDown(window.view, 0, static_cast<Steinberg_int16>(code), 0) == Steinberg_kResultTrue; };
        const std::pair<Steinberg_Vst_ParamID, double> follow = {kNewPatchParameter, 0.0};
        const auto program = [](int number) { return std::pair<Steinberg_Vst_ParamID, double>{kNewPatchParameter, NewPatchOf(number)}; };
        const auto patch = [](int step) { return std::pair<Steinberg_Vst_ParamID, double>{kPatchParameter, NormalizedOf(step)}; };
        std::string steps;
        const auto note = [&](bool good) { steps += good ? "1" : "0"; };
        window.handler.Forget();
        ClickAt(window.child, next);
        note(is({program(first)}, kBeforeTheRun, first));
        ClickAt(window.child, previous);
        note(is({follow}, kBeforeTheRun, 0));
        note(key(kKeyDown) && is({program(first)}, kBeforeTheRun, first));
        note(key(kKeyDown) && is({program(second)}, kBeforeTheRun, second));
        note(key(kKeyEnd) && is({patch(kPlaces - 1), follow}, kPlaces - 1, 0));
        note(key(kKeyHome) && is({patch(0)}, 0, 0));
        // The host's lane sets the last one: the window follows and tells nobody; after it come 128 Blank and U1.
        controller->lpVtbl->setParamNormalized(controller, kNewPatchParameter, NewPatchOf(last));
        Changes lane;
        lane.Add(kNewPatchParameter, NewPatchOf(last));
        float silence[64] = {}, left[64], out_right[64];
        window.plugin.Play(silence, silence, left, out_right, 64, &lane);
        note(is({}, 0, last));
        ClickAt(window.child, next);
        note(is({patch(kBlankPlace), follow}, kBlankPlace, 0));
        ClickAt(window.child, next);
        note(is({patch(kFactoryPlaces)}, kFactoryPlaces, 0));
        ClickAt(window.child, previous);
        note(is({patch(kBlankPlace)}, kBlankPlace, 0));
        ClickAt(window.child, previous);
        note(is({program(last)}, kBlankPlace, last));
        // The list: one in its middle, the row below it clicked; then Undo.
        controller->lpVtbl->setParamNormalized(controller, kNewPatchParameter, NewPatchOf(middle));
        Pump(120);
        ClickAt(window.child, name);
        Pump(150);
        const Picture list = PictureOf(window.child, false);
        png::WriteRgb(paths.folder + "\\new_list_" + names[mode] + ".png", list.rgb.data(), list.width, list.height);
        const int marked_y = rows_top + (rows / 2 - 1) * row_height + row_height / 2;
        note(ColourAt(list, list_left + 1, marked_y) != ColourAt(list, list_left + 1, marked_y + row_height));
        window.handler.Forget();
        ClickAt(window.child, list_left + 150, marked_y + row_height);
        note(is({program(below)}, kBlankPlace, below));
        note(window.Undo() && is({program(middle)}, kBlankPlace, middle));
        // The rows around 88 with the lines between the kinds, for the eye.
        controller->lpVtbl->setParamNormalized(controller, kNewPatchParameter, NewPatchOf(first));
        Pump(120);
        ClickAt(window.child, name);
        Pump(150);
        const Picture border = PictureOf(window.child, false);
        png::WriteRgb(paths.folder + "\\new_border_" + names[mode] + ".png", border.rgb.data(), border.width, border.height);
        // The row above the first of the run is 87's.
        window.handler.Forget();
        ClickAt(window.child, list_left + 150, marked_y - row_height);
        note(is({patch(kBeforeTheRun), follow}, kBeforeTheRun, 0));
        // The end of the numbers: the last new one, 128 Blank, U1 - the row below Blank's.
        Changes blank;
        blank.Add(kPatchParameter, NormalizedOf(kBlankPlace));
        window.plugin.Play(silence, silence, left, out_right, 64, &blank);
        Pump(120);
        note(ShownName(window.child) == LabelOf(kBlankPlace));
        ClickAt(window.child, name);
        Pump(150);
        const Picture end = PictureOf(window.child, false);
        png::WriteRgb(paths.folder + "\\new_end_" + names[mode] + ".png", end.rgb.data(), end.width, end.height);
        window.handler.Forget();
        ClickAt(window.child, list_left + 150, marked_y + row_height);
        note(is({patch(kFactoryPlaces)}, kFactoryPlaces, 0));
        window.Close();
        // 81, 82, 83: a new one alone among the original's.
        MorphWindow alone;
        const bool opened = alone.Open(module, host, StateBytes(NumberOf(80), false, 0, std::vector<ControlBytes>(8)), mode);
        const auto stands = [&](MorphWindow& one, const std::string& label, int playing) {
            one.plugin.Play(silence, silence, left, out_right, 64);
            Pump(60);
            return ShownName(one.child) == label && PresetsIn(one.plugin.State()).Playing() == playing;
        };
        const auto press = [&](MorphWindow& one, int code) { one.view->lpVtbl->onKeyDown(one.view, 0, static_cast<Steinberg_int16>(code), 0); };
        note(opened && stands(alone, LabelOf(80), NumberOf(80)));
        press(alone, kKeyDown);
        if (has_82) {
            note(stands(alone, NewLabelOf(82), 2082));
            press(alone, kKeyDown);
        } else {
            note(true);
        }
        note(stands(alone, LabelOf(82), NumberOf(82)));
        alone.Close();
        // An old project that plays Loop Sampling 2: its name without a number; it is a row of the list, 88 the next one below; Up is 87, Down 88.
        const int left_out = PlaceOfName("932");
        for (const bool down : {false, true}) {
            MorphWindow old;
            const bool old_opened = old.Open(module, host, StateBytes(932, false, 0, std::vector<ControlBytes>(8)), mode);
            const bool shown = old_opened && stands(old, "Loop Sampling 2", 932) && LabelOf(left_out) == "Loop Sampling 2";
            if (!down && old_opened) {
                ClickAt(old.child, name);
                Pump(150);
                const Picture out = PictureOf(old.child, false);
                png::WriteRgb(paths.folder + "\\left_out_" + names[mode] + ".png", out.rgb.data(), out.width, out.height);
                press(old, kKeyEscape);
                Pump(60);
            }
            press(old, down ? kKeyDown : kKeyUp);
            note(shown && (down ? stands(old, NewLabelOf(first), 2000 + first) : stands(old, LabelOf(kBeforeTheRun), NumberOf(kBeforeTheRun))));
            old.Close();
        }
        const bool good = steps.find('0') == std::string::npos;
        right += good ? 1 : 0;
        if (!good) wrong += std::string(" ") + names[mode] + ":" + steps;
    }
    Report(right == 5, "NP the window, five layouts: arrows, Down, End and Home, a lane of the host's, Blank before U1, a row of the list below the one that plays, the one above 88 and the one below Blank, Undo - each preset told as it "
           "is, New Patch alone for a new one, Patch and Follow Patch for the way back, and the processor plays it; 81, 82, 83; an old project's Loop Sampling 2 between 87 and 88 (%d/5)%s",
           right, wrong.c_str());
}
#endif

/// A new instance, as a host makes one - no view state - opens in Modern, at 100 %, in the Dusk palette; opening its
/// window does not tell the host that the project has changed, and the patch and its sound are untouched. A project's
/// saved view wins over this: the other checks start from a project saved in Expert Wide.
void CheckNewView(Module& module, HostContext& host, const Paths& paths) {
    Instance plugin;
    Handler handler;
    if (!plugin.Make(module, host, &handler, true)) {
        Report(false, "a new instance: made");
        return;
    }
    auto* controller = plugin.controller;
    Stream saved;
    controller->lpVtbl->getState(controller, saved.AsStream());
    const auto& bytes = saved.bytes;
    const bool modern = bytes.size() == 60 && TakeNumber(bytes.data() + 24) == 3 && TakeNumber(bytes.data() + 28) == 0
        && TakeNumber(bytes.data() + 56) == 1 && TakeFloat(bytes.data() + 36) == 1.0f;
    const auto before = plugin.State();
    Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
    Steinberg_ViewRect size = {};
    const bool sized = view != nullptr && view->lpVtbl->getSize(view, &size) == Steinberg_kResultOk
        && size.right - size.left == 1120 && size.bottom - size.top == 700;
    bool as_saved_modern = true;
#if defined(_WIN32)
    // The window of the new instance is that of a project saved in Modern, not of one saved in Expert Wide.
    const auto shown = [&](Steinberg_IPlugView* editor) {
        Frame frame;
        frame.window = MakeHostWindow(1120, 700);
        void* object = nullptr;
        if (editor->lpVtbl->queryInterface(editor, Steinberg_IPlugViewContentScaleSupport_iid, &object) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(object);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        editor->lpVtbl->setFrame(editor, frame.AsFrame());
        editor->lpVtbl->attached(editor, frame.window, "HWND");
        Pump(200);
        const Picture picture = PictureOf(frame.window, true);
        editor->lpVtbl->removed(editor);
        editor->lpVtbl->setFrame(editor, nullptr);
        DestroyWindow(frame.window);
        return picture;
    };
    const auto share_apart = [](const Picture& one, const Picture& other) {
        if (one.rgb.size() != other.rgb.size() || one.rgb.empty()) return 1.0;
        std::size_t differ = 0;
        for (std::size_t at = 0; at < one.rgb.size(); ++at) differ += one.rgb[at] != other.rgb[at] ? 1 : 0;
        return static_cast<double>(differ) / static_cast<double>(one.rgb.size());
    };
    const auto shown_as = [&](unsigned mode) {
        Stream state;
        state.bytes = ViewStateBytes(mode);
        controller->lpVtbl->setState(controller, state.AsStream());
        Steinberg_IPlugView* editor = controller->lpVtbl->createView(controller, "editor");
        Picture picture;
        if (editor != nullptr) {
            picture = shown(editor);
            editor->lpVtbl->release(editor);
        }
        return picture;
    };
    double apart_modern = 1.0, apart_wide = 0.0;
    if (view != nullptr) {
        const Picture fresh = shown(view);
        png::WriteRgb(paths.folder + "\\new_instance.png", fresh.rgb.data(), fresh.width, fresh.height);
        apart_wide = share_apart(fresh, shown_as(1));
        apart_modern = share_apart(fresh, shown_as(3));
    }
    as_saved_modern = apart_modern < 0.005 && apart_wide > 0.10;
#else
    (void)paths;
#endif
    if (view != nullptr) view->lpVtbl->release(view);
    const bool quiet = handler.dirty == 0 && plugin.State() == before;
    plugin.Free();
    Report(modern && sized && as_saved_modern && quiet,
           "a new instance opens in Modern at 100 %% in Dusk (view state %d, 1120 x 700 %d, as a project saved in Modern %d); "
           "the project is not marked changed and the patch is untouched (%d)", modern, sized, as_saved_modern, quiet);
}

#include "vst3_check_window.h"
#if defined(__linux__)
#include "vst3_check_x11.h"
#elif defined(__APPLE__)
#include "vst3_check_mac.h"
#endif

}  // namespace

int main(int count, char** arguments) {
#if defined(_WIN32)
    if (count >= 4 && std::string(arguments[1]) == "unseen") {
        std::string command_line;
        for (int at = 3; at < count; ++at) {         // put together again as one line, each part in quotes that needs them
            const std::string part = arguments[at];
            const bool quoted = part.empty() || part.find(' ') != std::string::npos;
            command_line += std::string(at > 3 ? " " : "") + (quoted ? "\"" + part + "\"" : part);
        }
        const int code = RunUnseen(command_line, arguments[2], 10);
        if (code < 0) {
            std::printf(code == -1 ? "could not start: %s\n" : "stopped after ten minutes: %s\n", command_line.c_str());
        }
        return code;
    }
#endif
    if (count < 3) {
        std::printf("vst3_check <plug-in file> <folder for what it writes> [--ud-host <ud_host.exe> | --check-recall | --check-morph | --check-shared-window | --check-sync-menu | --check-value-notes | --check-tempo-shown | --check-midi | --check-programs | --check-list | --check-midi-steps | --check-tempo-factor | --check-expression-switch | --check-strip | --check-tabs | --strip-views]\n"
                    "vst3_check unseen <file for what it prints> <program> [its arguments ...]\n");
        return 2;
    }
    Paths paths;
    paths.folder = arguments[2];
    for (int at = 3; at + 1 < count; at += 2) {
        if (std::string(arguments[at]) == "--ud-host") {
            paths.ud_host = arguments[at + 1];
        }
    }
#if defined(_WIN32)
    CreateDirectoryA(paths.folder.c_str(), nullptr);
#else
    mkdir(paths.folder.c_str(), 0755);
#endif
    // The user's patches go to a bank of the check's own, empty at the start - never the user's real one.
    paths.bank = paths.folder + kSeparator + "user.bank";
    const bool check_conversion = count == 4 && std::string(arguments[3]) == "--bank-b03";
    if (!check_conversion) {
        std::remove(paths.bank.c_str());
        std::remove((paths.bank + ".new").c_str());
        std::remove((paths.bank + ".favorites").c_str());
        std::remove((paths.bank + ".bak").c_str());
    }
#if defined(_WIN32)
    SetEnvironmentVariableA("MULTITAP_USER_BANK", paths.bank.c_str());
#else
    setenv("MULTITAP_USER_BANK", paths.bank.c_str(), 1);
#endif
    const std::string narrow_path = arguments[1];
#if defined(_WIN32)
    std::wstring path(narrow_path.size(), L' ');
    path.resize(static_cast<std::size_t>(MultiByteToWideChar(CP_ACP, 0, narrow_path.c_str(), static_cast<int>(narrow_path.size()), &path[0],
                                                            static_cast<int>(path.size()))));
    Module module;
    if (!module.Load(path)) {
        Report(false, "%s is loaded and has a factory (Windows says: error %lu)", narrow_path.c_str(), GetLastError());
        return 1;
    }
#else
    Module module;
    if (!module.Load(narrow_path)) {
        const char* why = dlerror();
        Report(false, "%s is loaded and has a factory (%s)", narrow_path.c_str(), why != nullptr ? why : "no factory");
        return 1;
    }
#endif
    Report(module.objects_alive != nullptr && module.objects_alive() == 0, "%s is loaded and gives its factory", narrow_path.c_str());
    {
        HostContext host;
#if defined(_WIN32)
        if (check_conversion) {
            // Read only the isolated synthetic fixture prepared by bank_check, using the DLL under test.
            const auto before = FileBytes(paths.bank);
            Instance reader;
            bool ok = before.size() == 45016 && reader.Make(module, host, nullptr);
            for (int slot : {0, 6, 14}) {
                if (!ok) break;
                const int place = kFactoryPlaces + slot;
                std::vector<std::pair<int, ud::Patch>> patches;
                ok = reader.Recall(place) && EditedIn(reader.State(), &patches) == 1
                    && patches[0].first == 1001 + slot && PatchBytes(patches[0].second) == SlotOf(paths.bank, slot).patch;
                if (slot == 6 && ok) {
                    Steinberg_Vst_String128 name = {};
                    reader.controller->lpVtbl->getParamStringByValue(reader.controller, kPatchParameter, NormalizedOf(place), name);
                    ok = Narrow(name) == "U7 From v1";
                }
            }
            reader.Free();
            Report(ok && FileBytes(paths.bank) == before, "B03 migrated v2: recall U1, U7 and U15, verify patches and U7 title, no writes");
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--strip-views") {
            SaveStripViews(module, host, paths);
            return module.Unload() ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-morph") {
            CheckMorph(module, host);
            CheckMorphWindow(module, host);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-expression-notes") {
            CheckExpressionNotes(module, host);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-midi-steps") {
            CheckMidiSteps(module, host);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-programs") {
            CheckNewPrograms(module, host, paths);
            CheckChoiceSides(module, host);
            CheckMidiOrder(module, host);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
#if defined(_WIN32)
        if (count == 4 && std::string(arguments[3]) == "--check-list") {
            CheckChoiceWindow(module, host);
            CheckNewList(module, host, paths);
            CheckWindow(module, host, paths);
            CheckUserPatches(module, host, paths);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
#endif
        if (count == 4 && std::string(arguments[3]) == "--check-midi") {
            CheckMidi(module, host, paths);
            CheckProgramChange(module, host, paths);
            CheckModWheel(module, host, paths);
#if defined(_WIN32)
            CheckMidiWindow(module, host);
            CheckModWheelMenu(module, host, paths);
#endif
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-expression-switch") {
            CheckExpressionSwitch(module, host, paths);
            CheckSaveAsHeard(module, host, paths);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-strip") {
            CheckStrip(module, host, paths);
            CheckStripHost(module, host);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-tabs") {
            CheckTabs(module, host, paths);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-sync-menu") {
            CheckSyncMenu(module, host, paths);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-value-notes") {
            CheckValueNotes(module, host, paths);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-tempo-shown") {
            CheckTempoShown(module, host, paths);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-recall") {
            CheckCompare(module, host, paths, true);
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        if (count == 4 && std::string(arguments[3]) == "--check-shared-window") {
            CheckSharedWindow(module, host, paths);
            Report(module.objects_alive != nullptr && module.objects_alive() == 0, "the shared window checks leave no plug-in alive");
            return module.Unload() && !checks_failed ? 0 : 1;
        }
        CheckFactory(module);
        CheckGraphSpread();
        CheckFlow(module, host, paths);
        CheckCompare(module, host, paths);
        CheckVintage(module, host, paths);
        CheckModern(module, host, paths);
        CheckMatrix(module, host, paths);
        CheckSolo(module, host, paths);
        CheckMeters(module, host, paths);
        CheckWide(module, host, paths);
        CheckMapNodes(module, host, paths);
        CheckMapBloom(module, host, paths);
        CheckMapLoops(module, host, paths);
        CheckExpression(module, host, paths);
        CheckSupport(module, host, paths);
        CheckMatrixStates(module, host, paths);
        CheckInterfaces(module, host);
        CheckSound(module, host, paths);
        CheckLevel(module, host);
        CheckBlocks(module, host);
        CheckChange(module, host);
        CheckBypass(module, host);
        CheckState(module, host);
        CheckEdits(module, host);
        CheckRates(module, host);
        CheckOddCalls(module, host);
        CheckWindow(module, host, paths);
        CheckEditor(module, host, paths);
        CheckChoiceWindow(module, host);
        CheckNewList(module, host, paths);
        CheckUserPatches(module, host, paths);
        CheckTempo(module, host, paths);
        CheckSyncMenu(module, host, paths);
        CheckValueNotes(module, host, paths);
        CheckTempoShown(module, host, paths);
        CheckPatchLevel(module, host, paths);
        CheckSpeed(module, host);
        CheckBankMove(module, host, paths);
        CheckNewView(module, host, paths);
        CheckMorph(module, host);
        CheckMorphWindow(module, host);
        CheckMidi(module, host, paths);
        CheckProgramChange(module, host, paths);
        CheckNewPrograms(module, host, paths);
        CheckChoiceSides(module, host);
        CheckMidiOrder(module, host);
        CheckModWheel(module, host, paths);
        CheckMidiSteps(module, host);
        CheckMidiWindow(module, host);
        CheckModWheelMenu(module, host, paths);
        CheckExpressionSwitch(module, host, paths);
        CheckSaveAsHeard(module, host, paths);
        CheckExpressionNotes(module, host);
        CheckStrip(module, host, paths);
        CheckStripHost(module, host);
        CheckTabs(module, host, paths);
#else
        // Linux and macOS: everything that does not drive the Win32 window
        CheckFactory(module);
        CheckGraphSpread();
        CheckInterfaces(module, host);
        CheckSound(module, host, paths);
        CheckLevel(module, host);
        CheckBlocks(module, host);
        CheckChange(module, host);
        CheckBypass(module, host);
        CheckState(module, host);
        CheckEdits(module, host);
        CheckRates(module, host);
        CheckOddCalls(module, host);
        CheckSpeed(module, host);
        CheckNewView(module, host, paths);
        CheckMorph(module, host);
        CheckMidi(module, host, paths);
        CheckProgramChange(module, host, paths);
        CheckNewPrograms(module, host, paths);
        CheckChoiceSides(module, host);
        CheckMidiOrder(module, host);
        CheckModWheel(module, host, paths);
        CheckMidiSteps(module, host);
#if defined(__linux__)
        CheckLinuxWindow(module, host, paths);
#elif defined(__APPLE__)
        CheckMacWindow(module, host, paths);
#endif
        CheckSharedWindow(module, host, paths);
#endif
        Report(host.holds == 1 && module.objects_alive != nullptr && module.objects_alive() == 0,
               "at the end nothing is left: no plug-in, no window, no hold on the host (%d objects alive)",
               module.objects_alive != nullptr ? module.objects_alive() : -1);
    }
    Report(module.Unload(), "the file is unloaded");
    std::printf("%d checks passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
