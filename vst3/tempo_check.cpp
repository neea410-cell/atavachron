// Checks of 0.8's lines in time: the candidate side by side with 0.7 (the release candidate kept as the reference for
// the bits) and the published builds, in one host - on Windows, Linux and macOS, each with its own builds.
//
//   tempo_check <candidate> <0.7> <0.6.0> [<older> [<its name>]] <folder> [--demos <folder of morph-D01..12.state>]
//
// G01: the factory's 90 patches and the 12 demos without Host sync, at their own tempo, play the bits of 0.7 - offline,
//      with the host giving no tempo and giving 90 BPM. Rhythm Delay 1 (711) is the one exception the author decided:
//      two of its loops 2 and 1 ms shorter (375 and 875 ms); it plays the bits of 0.7 given those two loops.
// G02: Allan Holdsworth's 27 patches (011 - 233) have no tempo of their own in factory_tempo.h and play the bits of 0.7
//      with Host sync off, and on at 60, 90, 120, 150 and 180 BPM of the host.
// G03: the rhythmic factory patches with Host sync at 60 ... 180 BPM play their notes at the host's tempo - the bits 0.7
//      plays given the same notes, a note too long for the memory halved until it fits (3.5) - and each echo, measured
//      on an impulse, is where the note puts it, within a sample.
// G04: 722, 723, 832 and 433 with Host sync: the echoes measured keep the ratios of the factory's times within 0.1 %.
// G07: the factory's notes too long for their memory at 30 ... 80 BPM: the echoes where the halved note puts them, nothing
//      past the memory, not 0.7's note cut at the memory's end.
// G08: what is kept is read as it was kept. Projects saved by 0.7, 0.6.0 and the older build - user patches on notes,
//      in milliseconds and mixed, edited factory patches (a rhythmic one among them, in milliseconds and on notes), and
//      user patches the bank holds - reopen with the same state bytes and play the bits of the build that saved them,
//      with Host sync off and on at 60 ... 180 BPM; a note too long for its memory there (721's 1/2 at 60 BPM) is halved
//      (3.5, the author's decision 5.11): the bits that build plays with the note halved, not its cut. The host switching Host sync (a state given back with it switched)
//      moves nothing: the state then is the one given, and back again the first. The candidate's save reopens in
//      0.6.0 unchanged. And (R-27, the author's decision 19) a project of 0.7 or 0.6.0 with a loop on a note and Delay Time as a macro:
//      at the middle the bits of the build that saved it, at 0.8 the loop longer by 2^0.6.
// M11 (Atavachron-MIDI-Input-Spec-RU.md 3.1): a project of 0.7 with a lane on Patch - factory and user presets - plays
//      the bits of 0.7; the same changes as program changes (CC0 the bank: 0 the factory's, 1 the user's) play them too.
//
// The checks' machinery (instances, test sound, comparison) is vst3_check's own.
#define main vst3_check_main
#include "vst3_check.cpp"
#undef main

#include "factory_tempo.h"

#include <algorithm>
#include <array>
#include <filesystem>

namespace {

struct Build {
    std::string name;
    Module module;
};

bool LoadBuild(Build& build, const std::string& path) {
#if defined(_WIN32)
    return build.module.Load(std::wstring(path.begin(), path.end()));
#else
    return build.module.Load(path);
#endif
}

bool MakeWith(Build& build, HostContext& host, Instance& plugin, const std::string& bank) {
    UseBankFile(bank);
    return plugin.Make(build.module, host, nullptr);
}

/// The state a build keeps after being given `state`: what a project saved by that build holds.
std::vector<unsigned char> Resaved(Build& build, HostContext& host, const std::string& bank, const std::vector<unsigned char>& state) {
    Instance plugin;
    std::vector<unsigned char> saved;
    if (MakeWith(build, host, plugin, bank) && plugin.RecallState(state)) saved = plugin.State();
    if (plugin.component != nullptr) plugin.Free();
    return saved;
}

/// `seconds` of the test sound through a build given `state`, in blocks of 512 at 48 kHz. `bpm` > 0: every block's
/// context gives the host's tempo, its transport rolling from the song's start in 4/4; 0: no context at all.
Stereo PlayAt(Build& build, HostContext& host, const std::string& bank, const std::vector<unsigned char>& state, double bpm, double seconds,
              bool offline, double rate = 48000.0, const Stereo* given = nullptr) {
    Instance plugin;
    Stereo out;
    constexpr int kBlock = 512;
    if (MakeWith(build, host, plugin, bank) && plugin.RecallState(state) && plugin.Start(rate, kBlock)) {
        const Stereo in = given != nullptr ? *given : TestSound(rate, seconds);
        out.Resize(in.size());
        for (std::size_t at = 0; at < in.size(); at += kBlock) {
            const int count = static_cast<int>(std::min<std::size_t>(kBlock, in.size() - at));
            Steinberg_Vst_ProcessContext context{};
            context.sampleRate = rate;
            context.projectTimeSamples = static_cast<Steinberg_int64>(at);
            context.tempo = bpm;
            context.projectTimeMusic = static_cast<double>(at) / rate * bpm / 60.0;
            context.timeSigNumerator = 4;
            context.timeSigDenominator = 4;
            context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying | Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid
                | Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid | Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid;
            plugin.Play(in.left.data() + at, in.right.data() + at, out.left.data() + at, out.right.data() + at, count, nullptr, nullptr,
                        bpm > 0.0 ? &context : nullptr, offline);
        }
        plugin.Stop();
    }
    if (plugin.component != nullptr) plugin.Free();
    return out;
}

bool SameBits(const Stereo& one, const Stereo& other) {
    return one.size() > 0 && one.size() == other.size() && Compare(one, other).samples == 0 && Peak(one) > 0.0001;
}

int NumberAt(int place) { return static_cast<int>(ud::kPedalPatches.number[place]); }

/// A patch's tempo as the state and the bank keep it: the tempo, then the notes of TIME, TAP and SPEED of each band.
std::vector<unsigned char> NotesBytes(float bpm, std::array<unsigned char, 8> time = {}, std::array<unsigned char, 8> tap = {},
                                      std::array<unsigned char, 8> speed = {}) {
    std::vector<unsigned char> bytes;
    PushFloat(bytes, bpm);
    bytes.insert(bytes.end(), time.begin(), time.end());
    bytes.insert(bytes.end(), tap.begin(), tap.end());
    bytes.insert(bytes.end(), speed.begin(), speed.end());
    return bytes;
}

/// The note of the list (multitap_vst3.cpp, kNotes: 1 .. 78) that lasts numerator/denominator of a whole note: straight,
/// dotted and triplet from 1 to 1/64, then 2, 3, 4, 4/3, 5/4, then the 64ths 5/64 ... 63/64 that are not there yet.
unsigned char Note(int numerator, int denominator) {
    struct Value { int numerator, denominator; };
    static const std::vector<Value> list = [] {
        std::vector<Value> made = {{1, 1}, {3, 2}, {2, 3}, {1, 2}, {3, 4}, {1, 3}, {1, 4}, {3, 8}, {1, 6}, {1, 8}, {3, 16}, {1, 12},
                                   {1, 16}, {3, 32}, {1, 24}, {1, 32}, {3, 64}, {1, 48}, {1, 64}, {3, 128}, {1, 96}, {2, 1}, {3, 1}, {4, 1},
                                   {4, 3}, {5, 4}};
        for (int k = 5; k < 64; ++k) {
            bool there = false;
            for (const Value& value : made) there = there || value.numerator * 64 == k * value.denominator;
            if (!there) made.push_back({k, 64});
        }
        return made;
    }();
    for (std::size_t at = 0; at < list.size(); ++at) {
        if (list[at].numerator * denominator == numerator * list[at].denominator) return static_cast<unsigned char>(at + 1);
    }
    return 0;
}

/// The longest loop of the group `head` heads, as the engine has it (ud_engine.h): 743 ms a band, less what it keeps
/// free at the end - 4412 ms for six bands.
double LongestMs(const ud::Patch& patch, int head) {
    return static_cast<double>(static_cast<float>(ud::GroupEnd(patch, head) - head + 1) * ud::kSegmentMs - ud::kMarginMs);
}

/// A loop's note - numerator/denominator of a whole note - at `bpm`, halved as often as it takes to fit `longest`: the
/// rule of memory (3.5), by this check's own reading.
double FittedMs(int numerator, int denominator, double bpm, double longest, int* halvings = nullptr) {
    double ms = 240000.0 * numerator / denominator / bpm;
    int count = 0;
    while (ms > longest && count < 16) {
        ms *= 0.5;
        ++count;
    }
    if (halvings != nullptr) *halvings = count;
    return ms;
}

/// A patch made to show its echoes: no feedback, no modulation, no filters, no dry sound, every line at full level in
/// the middle and taking the input - each sounding line one echo of an impulse, at its TAP of its group's loop.
ud::Patch Probe(ud::Patch patch) {
    for (ud::BandParams& band : patch.band) {
        band.input_on = true;
        band.phase_reverse = false;
        band.feedback = 0.0f;
        band.depth = 0.0f;
        band.low_cut = 0.0f;
        band.high_cut = 0.0f;
        band.pan = 0.0f;
        band.level = 10.0f;
    }
    patch.effect_level = 10.0f;
    patch.direct_level = 0.0f;
    patch.direct_pan = 0.0f;
    return patch;
}

/// Where the impulse goes in: 2 s in at 48 kHz. The patch is loaded at its own tempo and goes to the host's with the
/// first block: its loops glide there (40 ms a step of e, ud_engine.h) and are still long before the impulse.
constexpr int kImpulseAt = 96000;

Stereo Impulse(double rate, double seconds) {
    Stereo in;
    in.Resize(static_cast<std::size_t>(rate * seconds));
    in.left[kImpulseAt] = 0.5f;
    in.right[kImpulseAt] = 0.5f;
    return in;
}

/// The echoes heard: the samples where |left| + |right| peaks above 1 % of its loudest, counted from the impulse.
std::vector<int> Echoes(const Stereo& out) {
    std::vector<double> sum(out.size());
    double loudest = 0.0;
    for (std::size_t at = 0; at < out.size(); ++at) {
        sum[at] = std::fabs(out.left[at]) + std::fabs(out.right[at]);
        loudest = std::max(loudest, sum[at]);
    }
    std::vector<int> echoes;
    for (std::size_t at = 1; at + 1 < sum.size(); ++at) {
        if (sum[at] > 0.01 * loudest && sum[at] >= sum[at - 1] && sum[at] > sum[at + 1]) {
            echoes.push_back(static_cast<int>(at) - kImpulseAt);
        }
    }
    return echoes;
}

/// The echoes a factory patch's lines should give at `bpm` with Host sync, in samples at `rate`: each sounding line's
/// TAP of its group's loop - the note of the loop at that tempo, halved to fit (3.5) - and the halvings of each loop.
std::vector<double> ExpectedEchoes(const factory_tempo::Record& record, const ud::Patch& patch, double bpm, double rate, int* halved = nullptr) {
    std::vector<double> echoes;
    int halvings_all = 0;
    for (int loop = 0; loop < record.loops; ++loop) {
        const int head = record.loop[loop].band;
        int halvings = 0;
        const double ms = FittedMs(record.loop[loop].numerator, record.loop[loop].denominator, bpm, LongestMs(patch, head), &halvings);
        halvings_all += halvings;
        for (int band = head; band <= ud::GroupEnd(patch, head) && band < ud::kBands; ++band) {
            if (patch.band[band].on) echoes.push_back(static_cast<double>(patch.band[band].tap) / 100.0 * ms * rate / 1000.0);
        }
    }
    if (halved != nullptr) *halved = halvings_all;
    return echoes;
}

/// Each echo expected heard within a sample of where it should be, and nothing heard elsewhere: what is out of place.
std::string EchoesApart(const std::vector<int>& heard, const std::vector<double>& expected) {
    std::string apart;
    for (const double want : expected) {
        bool found = false;
        for (const int echo : heard) found = found || std::fabs(echo - want) <= 1.0;
        if (!found) apart += " missing " + std::to_string(static_cast<long long>(std::lround(want)));
    }
    for (const int echo : heard) {
        bool wanted = false;
        for (const double want : expected) wanted = wanted || std::fabs(echo - want) <= 1.5;
        if (!wanted) apart += " stray " + std::to_string(echo);
    }
    return apart;
}

/// The heard echo nearest `want`, in samples.
int NearestEcho(const std::vector<int>& heard, double want) {
    int best = -1;
    for (const int echo : heard) {
        if (best < 0 || std::fabs(echo - want) < std::fabs(best - want)) best = echo;
    }
    return best;
}

/// A factory patch's notes as the state keeps them - the note of each loop's head -, each halved as often as it takes
/// to fit its group's memory at `bpm` (0: not halved); 0 in `missing` when a halved note is not in the list.
std::array<unsigned char, 8> FactoryNotes(const factory_tempo::Record& record, const ud::Patch& patch, double bpm = 0.0, bool* missing = nullptr) {
    std::array<unsigned char, 8> time = {};
    for (int loop = 0; loop < record.loops; ++loop) {
        const int head = record.loop[loop].band;
        int halvings = 0;
        if (bpm > 0.0) FittedMs(record.loop[loop].numerator, record.loop[loop].denominator, bpm, LongestMs(patch, head), &halvings);
        const unsigned char note = Note(record.loop[loop].numerator, record.loop[loop].denominator << halvings);
        if (note == 0 && missing != nullptr) *missing = true;
        time[static_cast<std::size_t>(head)] = note;
    }
    return time;
}

/// The settings at the end of a state of version 6 whose settings are only Sync to host (length 4): switched.
bool WithSync(std::vector<unsigned char>& state, bool on) {
    if (state.size() < 8 || TakeNumber(state.data() + state.size() - 8) != 4) return false;
    const std::uint32_t value = on ? 1u : 0u;
    for (int byte = 0; byte < 4; ++byte) state[state.size() - 4 + byte] = static_cast<unsigned char>(value >> (8 * byte));
    return true;
}

}  // namespace

int main(int count, char** arguments) {
    std::vector<std::string> plain;
    std::string demos;
    for (int at = 1; at < count; ++at) {
        if (std::string(arguments[at]) == "--demos" && at + 1 < count) {
            demos = arguments[++at];
        } else {
            plain.push_back(arguments[at]);
        }
    }
    if (plain.size() < 4 || plain.size() > 6) {
        std::printf("tempo_check <candidate> <0.7> <0.6.0> [<older> [<its name>]] <folder> [--demos <folder>]\n");
        return 2;
    }
    const bool has_older = plain.size() >= 5;
    const std::string folder = plain.back();
    std::error_code made;
    std::filesystem::create_directories(folder + kSeparator + "bank", made);
    std::filesystem::create_directories(folder + kSeparator + "empty", made);
    const std::string bank = folder + kSeparator + "bank" + kSeparator + "user.bank";
    const std::string empty = folder + kSeparator + "empty" + kSeparator + "user.bank";
    std::remove(empty.c_str());

    Build candidate{"candidate", {}}, v070{"0.7", {}}, v060{"0.6.0", {}}, older{plain.size() == 6 ? plain[4] : "0.4.5", {}};
    std::vector<Build*> builds = {&candidate, &v070, &v060};
    if (has_older) builds.push_back(&older);
    for (std::size_t at = 0; at < builds.size(); ++at) {
        Report(LoadBuild(*builds[at], plain[at]), "%s is loaded: %s", builds[at]->name.c_str(), plain[at].c_str());
    }
    if (checks_failed) return 1;
    Report(Note(63, 64) == 78 && Note(7, 16) == 45 && Note(5, 4) == 26, "the notes' list of these checks is the plug-in's: 78, 7/16 the 45th");
    HostContext host;

    // The bank of these checks: 0.6.0's (U1 511, U7 431, U15 923, in milliseconds) and U2 on notes, U3 mixed.
    auto bank_bytes = BankBytes();
    const auto put_slot = [&](int slot, const char* name, const ud::Patch& patch, const std::vector<unsigned char>& tempo) {
        const std::size_t at = 16 + static_cast<std::size_t>(slot) * 500;
        std::fill(bank_bytes.begin() + static_cast<std::ptrdiff_t>(at), bank_bytes.begin() + static_cast<std::ptrdiff_t>(at + 500), 0);
        bank_bytes[at] = 1;
        for (std::size_t sign = 0; name[sign] != '\0'; ++sign) bank_bytes[at + 4 + 2 * sign] = static_cast<unsigned char>(name[sign]);
        const auto patch_bytes = PatchBytes(patch);
        std::copy(patch_bytes.begin(), patch_bytes.end(), bank_bytes.begin() + static_cast<std::ptrdiff_t>(at + 100));
        std::copy(tempo.begin(), tempo.end(), bank_bytes.begin() + static_cast<std::ptrdiff_t>(at + 472));
    };
    const ud::Patch rhythm2 = ud::kPedalPatches.patch[PlaceOfName("712")];
    const ud::Patch rhythm4 = ud::kPedalPatches.patch[PlaceOfName("721")];
    put_slot(1, "Bank U2 notes", rhythm2, NotesBytes(100.0f, {Note(1, 1)}));
    put_slot(2, "Bank U3 mixed", rhythm4, NotesBytes(140.0f, {Note(1, 2)}, {0, Note(1, 8)}, {0, 0, 0, Note(1, 4)}));
    PutFile(bank, bank_bytes);

    // ---- G01: the factory's 90 and the 12 demos, Host sync off, at their own tempo ----------------------------------------
    {
        const int rhythm1 = PlaceOfName("711");
        int same = 0, all = 0;
        std::string apart;
        for (int place = 0; place < kFactoryPlaces; ++place) {
            if (place == rhythm1) continue;
            const auto state = StateBytes(NumberAt(place), false, 0);
            for (const double bpm : {0.0, 90.0}) {
                ++all;
                const bool bits = SameBits(PlayAt(candidate, host, bank, state, bpm, 8.0, true), PlayAt(v070, host, bank, state, bpm, 8.0, true));
                same += bits ? 1 : 0;
                if (!bits) apart += " " + std::to_string(NumberAt(place)) + (bpm > 0.0 ? "@90" : "");
            }
        }
        Report(same == all, "G01 the factory's patches but 711, Host sync off, at their own tempo, offline, 8 s, the host giving no tempo "
               "and 90 BPM: the bits of 0.7 in %d/%d%s", same, all, apart.c_str());

        // At 192 kHz a step of the delay is fine enough to hear a loop worked out from its note off by its last digit
        // (921, 633, 722): at the tempo it was made at a rhythmic patch plays its own milliseconds.
        int fine_same = 0, fine_all = 0;
        std::string fine_apart;
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const int number = factory_tempo::kRecords[at].number;
            if (number == 711) continue;
            const auto state = StateBytes(number, false, 0);
            ++fine_all;
            const bool bits = SameBits(PlayAt(candidate, host, bank, state, 0.0, 8.0, true, 192000.0), PlayAt(v070, host, bank, state, 0.0, 8.0, true, 192000.0));
            fine_same += bits ? 1 : 0;
            if (!bits) fine_apart += " " + std::to_string(number);
        }
        Report(fine_same == fine_all, "G01 the rhythmic factory patches but 711 at 192 kHz, Host sync off, at their own tempo, offline, 8 s: "
               "the bits of 0.7 in %d/%d%s", fine_same, fine_all, fine_apart.c_str());

        // 711: its loops of 377 and 876 ms play 375 (1/8 dotted) and 875 (7/16) at 120 - else as 0.7.
        ud::Patch shifted = ud::kPedalPatches.patch[rhythm1];
        shifted.band[4].time_ms = 375.0f;
        shifted.band[6].time_ms = 875.0f;
        const auto factory_711 = StateBytes(711, false, 0);
        const auto shifted_711 = StateBytes(711, false, 0, std::vector<ControlBytes>(8), {{711, shifted}});
        int shifted_same = 0;
        for (const double bpm : {0.0, 90.0}) {
            const Stereo now = PlayAt(candidate, host, bank, factory_711, bpm, 8.0, true);
            shifted_same += SameBits(now, PlayAt(v070, host, bank, shifted_711, bpm, 8.0, true))
                && Compare(now, PlayAt(v070, host, bank, factory_711, bpm, 8.0, true)).samples > 0 ? 1 : 0;
        }
        Report(shifted_same == 2, "G01 711 (the author's decision 5.2): its loops of 377 and 876 ms play 375 and 875 ms - the bits 0.7 plays "
               "given those two loops, other than 0.7's 711: %d/2", shifted_same);

        int demos_same = 0, demos_all = 0;
        if (!demos.empty()) {
            for (int index = 1; index <= 12; ++index) {
                char name[32];
                std::snprintf(name, sizeof(name), "morph-D%02d.state", index);
                const auto state = FileBytes(demos + kSeparator + name);
                if (state.empty()) continue;
                for (const double bpm : {0.0, 90.0}) {
                    ++demos_all;
                    demos_same += SameBits(PlayAt(candidate, host, bank, state, bpm, 8.0, true), PlayAt(v070, host, bank, state, bpm, 8.0, true)) ? 1 : 0;
                }
            }
        }
        Report(demos_all == 24 && demos_same == 24, "G01 the 12 demos (projects saved by 0.7 with each demo chosen), Host sync off, offline, "
               "8 s, no tempo and 90 BPM: the bits of 0.7 in %d/%d", demos_same, demos_all);
    }

    // ---- G02: Allan Holdsworth's 27 ------------------------------------------------------------------------------------------
    {
        int without_tempo = 0, same = 0, all = 0;
        std::string apart;
        for (int place = 0; place < 27; ++place) {
            without_tempo += factory_tempo::RecordOf(NumberAt(place)) == nullptr ? 1 : 0;
            const auto off = StateBytes(NumberAt(place), false, 0);
            const auto on = StateBytes(NumberAt(place), false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, true);
            for (const double bpm : {0.0, 60.0, 90.0, 120.0, 150.0, 180.0}) {
                const auto& state = bpm == 0.0 ? off : on;
                ++all;
                const bool bits = SameBits(PlayAt(candidate, host, bank, state, bpm, 4.0, false), PlayAt(v070, host, bank, state, bpm, 4.0, false));
                same += bits ? 1 : 0;
                if (!bits) apart += " " + std::to_string(NumberAt(place)) + "@" + std::to_string(static_cast<int>(bpm));
            }
        }
        Report(without_tempo == 27 && same == all, "G02 Allan Holdsworth's 27 (011 - 233): no tempo or notes of their own in factory_tempo.h "
               "%d/27; Host sync off, and on at 60, 90, 120, 150, 180 BPM of the host: the bits of 0.7 in %d/%d%s",
               without_tempo, same, all, apart.c_str());
    }

    // ---- G03: the rhythmic factory patches on their notes with Host sync, the host at 60 ... 180 BPM - to the bit as 0.7
    // plays the same patch kept with the same tempo and notes (an edit of a project, Host sync on), a note too long for
    // its group's memory halved until it fits (3.5); and each echo, measured, where the note at the host's tempo puts it
    // (on a patch made to show its echoes: no feedback, no modulation), within a sample ---------------------------------
    {
        int same = 0, all = 0, halved = 0, measured = 0, measured_all = 0;
        std::string apart, out_of_place;
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const factory_tempo::Record& record = factory_tempo::kRecords[at];
            const int place = PlaceOfName(std::to_string(record.number));
            const ud::Patch& patch = ud::kPedalPatches.patch[place];
            const auto factory = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, true);
            const ud::Patch probe = Probe(patch);
            const auto probe_state = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {{record.number, probe}}, 6, 404, {}, true,
                                                {NotesBytes(static_cast<float>(record.bpm), FactoryNotes(record, patch))});
            for (const double bpm : {60.0, 90.0, 120.0, 150.0, 180.0}) {
                bool missing = false;
                const auto kept = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {{record.number, patch}}, 6, 404, {}, true,
                                             {NotesBytes(static_cast<float>(record.bpm), FactoryNotes(record, patch, bpm, &missing))});
                ++all;
                const bool bits = !missing && SameBits(PlayAt(candidate, host, bank, factory, bpm, 6.0, false), PlayAt(v070, host, bank, kept, bpm, 6.0, false));
                same += bits ? 1 : 0;
                if (!bits) apart += " " + std::to_string(record.number) + "@" + std::to_string(static_cast<int>(bpm));

                int halvings = 0;
                const std::vector<double> expected = ExpectedEchoes(record, patch, bpm, 48000.0, &halvings);
                halved += halvings > 0 ? 1 : 0;
                const Stereo impulse = Impulse(48000.0, 8.5);
                const std::string echoes_apart = EchoesApart(Echoes(PlayAt(candidate, host, bank, probe_state, bpm, 8.5, true, 48000.0, &impulse)), expected);
                ++measured_all;
                measured += echoes_apart.empty() ? 1 : 0;
                if (!echoes_apart.empty()) out_of_place += " [" + std::to_string(record.number) + "@" + std::to_string(static_cast<int>(bpm)) + ":" + echoes_apart + "]";
            }
        }
        Report(same == all && measured == measured_all,
               "G03 the %d rhythmic factory patches with Host sync, the host at 60, 90, 120, 150, 180 BPM: on their notes, as 0.7 plays the same "
               "patch kept with the same tempo and notes, those too long for the memory halved (%d of them) - %d/%d%s; each echo measured where "
               "the note at the host's tempo puts it, within a sample, nothing elsewhere %d/%d%s",
               factory_tempo::kRecordCount, halved, same, all, apart.c_str(), measured, measured_all, out_of_place.c_str());
    }

    // ---- G04: 722, 723, 832 and 433 - patterns of shape, not of a grid - with Host sync: the echoes, measured, keep the
    // ratios of their times as the factory's milliseconds have them, within 0.1 % ---------------------------------------
    {
        int kept = 0, all = 0;
        double worst = 0.0;
        std::string apart;
        for (const int number : {722, 723, 832, 433}) {
            const factory_tempo::Record* record = factory_tempo::RecordOf(number);
            if (record == nullptr) {
                apart += " " + std::to_string(number) + ": no notes";
                continue;
            }
            const ud::Patch& patch = ud::kPedalPatches.patch[PlaceOfName(std::to_string(number))];
            const auto probe_state = StateBytes(number, false, 0, std::vector<ControlBytes>(8), {{number, Probe(patch)}}, 6, 404, {}, true,
                                                {NotesBytes(static_cast<float>(record->bpm), FactoryNotes(*record, patch))});
            for (const double bpm : {60.0, 90.0, 120.0, 150.0, 180.0}) {
                const Stereo impulse = Impulse(48000.0, 6.5);
                const std::vector<int> heard = Echoes(PlayAt(candidate, host, bank, probe_state, bpm, 6.5, true, 48000.0, &impulse));
                // The lines' times in the factory's milliseconds, and as heard: each against the longest.
                std::vector<double> factory_ms, heard_ms;
                const std::vector<double> expected = ExpectedEchoes(*record, patch, bpm, 48000.0);
                for (int loop = 0, line = 0; loop < record->loops; ++loop) {
                    const int head = record->loop[loop].band;
                    for (int band = head; band <= ud::GroupEnd(patch, head) && band < ud::kBands; ++band) {
                        if (!patch.band[band].on) continue;
                        const double want = expected[static_cast<std::size_t>(line++)];
                        if (patch.band[band].tap <= 0.0f) continue;
                        factory_ms.push_back(static_cast<double>(patch.band[band].tap) / 100.0 * static_cast<double>(patch.band[head].time_ms));
                        heard_ms.push_back(NearestEcho(heard, want) / 48.0);
                    }
                }
                const std::size_t longest = static_cast<std::size_t>(std::max_element(factory_ms.begin(), factory_ms.end()) - factory_ms.begin());
                bool good = factory_ms.size() >= 2 && EchoesApart(heard, expected).empty();
                for (std::size_t line = 0; line < factory_ms.size(); ++line) {
                    const double off = std::fabs(heard_ms[line] / heard_ms[longest] / (factory_ms[line] / factory_ms[longest]) - 1.0);
                    worst = std::max(worst, off);
                    good = good && off <= 0.001;
                }
                ++all;
                kept += good ? 1 : 0;
                if (!good) apart += " " + std::to_string(number) + "@" + std::to_string(static_cast<int>(bpm));
            }
        }
        Report(kept == all && all == 20, "G04 722, 723, 832, 433 with Host sync at 60 ... 180 BPM: the echoes measured keep the ratios of the "
               "factory's times within 0.1 %% - %d/%d, at most %.4f %%%s", kept, all, worst * 100.0, apart.c_str());
    }

    // ---- G07: the rule of memory heard - the factory's loops whose notes do not fit below their limit (3.1: 713, 721, 711,
    // 632, 513 ...), at 30, 40, 60 and 80 BPM of the host: every echo where the note halved until it fits puts it, within a
    // sample, nothing past the memory; 0.7 played the note cut at the end of the memory instead -------------------------
    {
        int on_grid = 0, all = 0, unlike_cut = 0;
        std::string seen, apart;
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const factory_tempo::Record& record = factory_tempo::kRecords[at];
            const ud::Patch& patch = ud::kPedalPatches.patch[PlaceOfName(std::to_string(record.number))];
            const ud::Patch probe = Probe(patch);
            const auto probe_state = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {{record.number, probe}}, 6, 404, {}, true,
                                                {NotesBytes(static_cast<float>(record.bpm), FactoryNotes(record, patch))});
            for (const double bpm : {30.0, 40.0, 60.0, 80.0}) {
                int halvings = 0;
                const std::vector<double> expected = ExpectedEchoes(record, patch, bpm, 48000.0, &halvings);
                if (halvings == 0) continue;
                const Stereo impulse = Impulse(48000.0, 8.5);
                const Stereo now = PlayAt(candidate, host, bank, probe_state, bpm, 8.5, true, 48000.0, &impulse);
                const std::string echoes_apart = EchoesApart(Echoes(now), expected);
                ++all;
                on_grid += echoes_apart.empty() ? 1 : 0;
                unlike_cut += Compare(now, PlayAt(v070, host, bank, probe_state, bpm, 8.5, true, 48000.0, &impulse)).samples > 0 ? 1 : 0;
                if (seen.find(std::to_string(record.number)) == std::string::npos) seen += " " + std::to_string(record.number);
                if (!echoes_apart.empty()) apart += " [" + std::to_string(record.number) + "@" + std::to_string(static_cast<int>(bpm)) + ":" + echoes_apart + "]";
            }
        }
        Report(all > 0 && on_grid == all && unlike_cut == all,
               "G07 the factory's notes too long for their memory (%s) at 30, 40, 60, 80 BPM of the host: every echo, measured, where the note "
               "halved until it fits puts it, within a sample, nothing past the memory %d/%d; not 0.7's note cut at the memory's end %d/%d%s",
               seen.c_str(), on_grid, all, unlike_cut, all, apart.c_str());
    }

    // ---- G08: what is kept is read as it was kept ----------------------------------------------------------------------------
    {
        // The projects, as an older build is given them; each saved by it first.
        struct Project {
            std::string name;
            std::vector<unsigned char> state;
            bool notes = false;                     // something of it is a note: no build older than 0.6.0 has notes
            // A loop's note too long for its memory with Host sync below `fits_from` BPM of the host: halved (3.5, the author's
            // decision 5.11), it plays as the build that saved it plays `halved` - the same with that note and its group's TAP
            // notes halved -, or the same state saved by it with the bank whose slot has them halved.
            bool sync = false;
            double fits_from = 0.0;
            std::vector<unsigned char> halved = {};
            bool halved_in_bank = false;
        };
        std::vector<Project> projects;
        // U1 mixed and the bank's U3: 721's two-band loop of 1/2 (1430 ms of memory) - halved below 83.9 BPM of the host.
        const double mixed_fits_from = 240000.0 / 2.0 / LongestMs(rhythm4, 0);
        const auto mixed_notes = NotesBytes(140.0f, {Note(1, 2)}, {0, Note(1, 8)}, {0, 0, 0, Note(1, 4)});
        const auto mixed_halved = NotesBytes(140.0f, {Note(1, 4)}, {0, Note(1, 16)}, {0, 0, 0, Note(1, 4)});
        std::filesystem::create_directories(folder + kSeparator + "bank-halved", made);
        const std::string bank_halved = folder + kSeparator + "bank-halved" + kSeparator + "user.bank";
        auto halved_bytes = bank_bytes;
        std::copy(mixed_halved.begin(), mixed_halved.end(), halved_bytes.begin() + static_cast<std::ptrdiff_t>(16 + 2 * 500 + 472));
        PutFile(bank_halved, halved_bytes);
        const auto u_bytes = [](int number, const ud::Patch& patch, const std::vector<unsigned char>& tempo, const char16_t* name, bool sync) {
            return StateBytes(number, false, 0, std::vector<ControlBytes>(8), {{number, patch}}, 6, 404, {{number, name}}, sync, {tempo});
        };
        ud::Patch u_notes = rhythm2;
        u_notes.band[1].tap = 25.0f;
        ud::Patch u_mixed = rhythm4;
        u_mixed.band[2].time_ms = 432.0f;           // the second loop in milliseconds, the first a note
        ud::Patch holdsworth = ud::kPedalPatches.patch[PlaceOfName("011")];
        holdsworth.band[0].time_ms = 26.5f;
        ud::Patch rhythm5 = ud::kPedalPatches.patch[PlaceOfName("732")];
        rhythm5.band[3].tap = 40.0f;
        for (const bool sync : {false, true}) {
            const std::string s = sync ? ", Host sync on" : ", Host sync off";
            projects.push_back({"U1 on notes" + s, u_bytes(1001, u_notes, NotesBytes(100.0f, {Note(1, 1)}, {0, Note(1, 4)}, {Note(1, 2)}), u"Proj Notes", sync), true});
            projects.push_back({"U1 in milliseconds" + s, u_bytes(1001, rhythm2, NotesBytes(96.0f), u"Proj Ms", sync), false});
            projects.push_back({"U1 mixed" + s, u_bytes(1001, u_mixed, mixed_notes, u"Proj Mixed", sync), true, sync, mixed_fits_from,
                                u_bytes(1001, u_mixed, mixed_halved, u"Proj Mixed", sync), false});
            projects.push_back({"732 edited, 120 without notes (as 0.6 and 0.7 keep it)" + s,
                                StateBytes(732, false, 0, std::vector<ControlBytes>(8), {{732, rhythm5}}, 6, 404, {}, sync), false});
            projects.push_back({"732 not edited, its tempo 100 without notes" + s,
                                StateBytes(732, false, 0, std::vector<ControlBytes>(8), {{732, ud::kPedalPatches.patch[PlaceOfName("732")]}}, 6, 404, {},
                                           sync, {NotesBytes(100.0f)}), false});
            projects.push_back({"732 edited onto a note at 110" + s,
                                StateBytes(732, false, 0, std::vector<ControlBytes>(8), {{732, rhythm5}}, 6, 404, {}, sync,
                                           {NotesBytes(110.0f, {Note(1, 2)})}), true});
            projects.push_back({"011 edited (Holdsworth)" + s,
                                StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, holdsworth}}, 6, 404, {}, sync), false});
            projects.push_back({"U2 of the bank, on notes" + s, StateBytes(1002, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, sync), true});
            projects.push_back({"U3 of the bank, mixed" + s, StateBytes(1003, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, sync), true, sync,
                                mixed_fits_from, {}, true});
            projects.push_back({"U1 of the bank, in milliseconds" + s, StateBytes(1001, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, sync), false});
        }
        const double tempos[] = {60.0, 90.0, 120.0, 150.0, 180.0};
        std::vector<Build*> savers = {&v070, &v060};
        if (has_older) savers.push_back(&older);
        for (Build* saver : savers) {
            int kept = 0, sounds = 0, sounds_all = 0, switched = 0, switchable = 0, back = 0, opened = 0, halved = 0, unlike_cut = 0;
            std::string apart;
            for (const Project& project : projects) {
                if (saver == &older && project.notes) continue;            // no notes before 0.6.0
                const auto saved = Resaved(*saver, host, bank, project.state);
                ++opened;
                const auto again = Resaved(candidate, host, bank, saved);
                const bool same_state = !saved.empty() && again == saved;
                kept += same_state ? 1 : 0;
                bool all_bits = true;
                for (const double bpm : tempos) {
                    ++sounds_all;
                    const Stereo now = PlayAt(candidate, host, bank, saved, bpm, 6.0, false);
                    const Stereo as_saved = PlayAt(*saver, host, bank, saved, bpm, 6.0, false);
                    bool bits = false;
                    if (project.sync && bpm < project.fits_from) {
                        ++halved;
                        // A project keeps the user patch it has chosen: the one with the halved notes is saved with that bank.
                        const Stereo as_halved = project.halved_in_bank
                            ? PlayAt(*saver, host, bank_halved, Resaved(*saver, host, bank_halved, project.state), bpm, 6.0, false)
                            : PlayAt(*saver, host, bank, Resaved(*saver, host, bank, project.halved), bpm, 6.0, false);
                        bits = SameBits(now, as_halved);
                        unlike_cut += Compare(now, as_saved).samples > 0 ? 1 : 0;
                    } else {
                        bits = SameBits(now, as_saved);
                    }
                    sounds += bits ? 1 : 0;
                    all_bits = all_bits && bits;
                }
                // The host switches Host sync: the state given back with it switched, then the first again.
                std::vector<unsigned char> flipped = saved;
                const bool sync_now = !saved.empty() && saved.size() >= 8 && TakeNumber(saved.data() + saved.size() - 4) != 0;
                if (WithSync(flipped, !sync_now)) {
                    ++switchable;
                    Instance plugin;
                    bool moved_nothing = false;
                    if (MakeWith(candidate, host, plugin, bank) && plugin.RecallState(saved)) {
                        moved_nothing = plugin.RecallState(flipped) && plugin.State() == flipped && plugin.RecallState(saved) && plugin.State() == saved;
                    }
                    if (plugin.component != nullptr) plugin.Free();
                    switched += moved_nothing ? 1 : 0;
                }
                if (saver == &v060) back += !again.empty() && Resaved(v060, host, bank, again) == again ? 1 : 0;
                if (!same_state || !all_bits) apart += " [" + project.name + (same_state ? "" : ": state") + (all_bits ? "" : ": sound") + "]";
            }
            Report(kept == opened && sounds == sounds_all && switched == switchable && unlike_cut == halved && (saver != &v060 || back == opened),
                   "G08 projects saved by %s (user patches on notes, in ms and mixed, the bank's on notes, mixed and in ms, edited factory "
                   "patches - 732 in ms, on a note, its tempo alone; 011 - Host sync off and on): %d/%d reopen with the same state bytes, the "
                   "bits of %s at 60 ... 180 BPM of the host %d/%d - of them %d with a note too long for its memory, as %s plays it halved "
                   "(3.5, the author's decision 5.11), not cut as it did %d/%d; the host switching Host sync moves nothing %d/%d%s%s",
                   saver->name.c_str(), kept, opened, saver->name.c_str(), sounds, sounds_all, halved, saver->name.c_str(), unlike_cut, halved,
                   switched, switchable,
                   saver == &v060 ? (std::string("; the candidate's save reopens in 0.6.0 unchanged ") + std::to_string(back) + "/" + std::to_string(opened)).c_str() : "",
                   apart.c_str());
        }
        // R-27 (the review before RC, the author's decision 19): a project of 0.7 or 0.6.0 with a loop of its own on a note and
        // Delay Time (C2) as a macro. C2 at the middle: the bits of the build that saved it. C2 at 0.8: the loop longer by
        // 2^0.6, as one in milliseconds - 0.6 and 0.7 left the note where it was. A line alone (011's band 5) on 1/8 at 130:
        // 230.77 ms; at 0.8, 349.78 ms, within a sample.
        {
            ud::Patch alone = ud::kPedalPatches.patch[PlaceOfName("011")];
            for (int band = 0; band < ud::kBands; ++band) alone.band[band].on = band == 4;
            alone.band[4].depth = 0.0f;
            alone.band[4].feedback = 0.0f;
            alone.band[4].pan = 0.0f;
            alone.band[4].time_ms = 250.0f;
            alone.direct_level = 0.0f;
            const auto project_at = [&](float c2) {
                std::vector<ControlBytes> controls(8);
                controls[1].position = c2;
                controls[1].target = static_cast<ud::ControlTarget>(32 + 1);
                controls[1].band = 1;
                return StateBytes(732, false, 0, controls, {{732, alone}}, 6, 404, {}, false, {NotesBytes(130.0f, {0, 0, 0, 0, Note(1, 8)})});
            };
            Stereo click;
            click.Resize(96000);
            click.left[4800] = click.right[4800] = 0.5f;
            const auto echo_ms = [&](Build& build, const std::vector<unsigned char>& state) {
                const Stereo out = PlayAt(build, host, bank, state, 0.0, 2.0, false, 48000.0, &click);
                std::size_t loudest = 4801;
                for (std::size_t n = 4801; n < out.size(); ++n) {
                    loudest = std::fabs(out.left[n]) > std::fabs(out.left[loudest]) ? n : loudest;
                }
                return out.size() > 0 ? (static_cast<double>(loudest) - 4800.0) / 48.0 : -1.0;
            };
            const double expected = 30000.0 / 130.0 * std::exp2(0.6);
            for (Build* saver : {&v070, &v060}) {
                const auto middle = Resaved(*saver, host, bank, project_at(0.5f));
                const auto moved = Resaved(*saver, host, bank, project_at(0.8f));
                const bool same_state = !middle.empty() && Resaved(candidate, host, bank, middle) == middle && !moved.empty()
                    && Resaved(candidate, host, bank, moved) == moved;
                const bool middle_bits = SameBits(PlayAt(candidate, host, bank, middle, 120.0, 3.0, false),
                                                  PlayAt(*saver, host, bank, middle, 120.0, 3.0, false));
                const double now_ms = echo_ms(candidate, moved), then_ms = echo_ms(*saver, moved);
                const bool stretched = std::fabs(now_ms - expected) <= 1.0 / 48.0 + 1e-9;
                Report(same_state && middle_bits && stretched,
                       "G08 a project of %s with a line of its own on 1/8 at 130 and Delay Time (C2) as a macro: the same state (%d); C2 at "
                       "the middle, the bits of %s (%d); C2 at 0.8, the echo %.2f ms after a click (%.2f: the note's 230.77 x 2^0.6, the "
                       "author's decision 19; %s left it at %.2f)",
                       saver->name.c_str(), same_state, saver->name.c_str(), middle_bits, now_ms, expected, saver->name.c_str(), then_ms);
            }
        }
        Report(FileBytes(bank) == bank_bytes && FileBytes(bank_halved) == halved_bytes && !std::filesystem::exists(empty, made),
               "G08 opening and saving the projects writes no bank: byte for byte as it was, the missing one still missing");
    }

    // ---- M14: a view kept with the mod wheel let go of Morph, opened by 0.7 and 0.6.0 --------------------------------------
    {
        const auto resaved_view = [&](Build& build, const std::vector<unsigned char>& given) {
            Instance plugin;
            std::vector<unsigned char> saved;
            if (MakeWith(build, host, plugin, bank) && GiveView(plugin.controller, given)) saved = ViewOf(plugin.controller);
            if (plugin.component != nullptr) plugin.Free();
            return saved;
        };
        const auto view = ViewStateBytes(3);
        const auto wheel_off = ViewWithRecords(view, false, true), both = ViewWithRecords(view, true, true);
        const bool kept = resaved_view(candidate, wheel_off) == wheel_off && resaved_view(candidate, both) == both;
        const bool in_070 = resaved_view(v070, wheel_off) == view && resaved_view(v070, both) == view;
        const bool in_060 = resaved_view(v060, wheel_off) == view && resaved_view(v060, both) == view;
        Report(kept && in_070 && in_060,
               "M14 a view with \"Mod wheel (CC1) moves Morph\" off, alone and with the grid's step: kept by the candidate (%d); 0.7 opens "
               "it as the view without it and keeps its own 60 bytes (%d), 0.6.0 too (%d)", kept, in_070, in_060);
    }

    // ---- M11: a lane on Patch from a project of 0.7, and the same as program changes ---------------------------------------
    {
        // The project: a new one saved by 0.7. The lane: 011, 533, U3 (mixed, at its own 140), 431, U1 (0.6.0's 511), 922 -
        // a change every 80 blocks of 512, Host sync off, the host giving no tempo.
        std::vector<unsigned char> project;
        {
            Instance plugin;
            if (MakeWith(v070, host, plugin, bank)) project = plugin.State();
            if (plugin.component != nullptr) plugin.Free();
        }
        const std::vector<std::pair<int, int>> lane = {{0, PlaceOfName("011")}, {60, PlaceOfName("533")}, {140, kFactoryPlaces + 2},
                                                       {220, PlaceOfName("431")}, {300, kFactoryPlaces}, {380, PlaceOfName("922")}};
        const auto program_of_place = [](int place, int* bank_of) {
            *bank_of = place >= kFactoryPlaces ? 1 : 0;
            if (place >= kFactoryPlaces) return place - kFactoryPlaces;
            for (int program = 0; program < kFactoryPlaces; ++program) {
                if (ud::PlaceOfProgram(ud::kPedalPatches, program) == place) return program;
            }
            return -1;
        };
        const auto play_lane = [&](Build& build, bool by_program) {
            Instance plugin;
            Stereo out;
            constexpr int kBlock = 512;
            if (MakeWith(build, host, plugin, bank) && plugin.RecallState(project) && plugin.Start(48000.0, kBlock)) {
                const Stereo in = TestSound(48000.0, 5.0);
                out.Resize(in.size());
                for (std::size_t at = 0, block = 0; at < in.size(); at += kBlock, ++block) {
                    const int count = static_cast<int>(std::min<std::size_t>(kBlock, in.size() - at));
                    Changes changes;
                    for (const auto& point : lane) {
                        if (static_cast<std::size_t>(point.first) != block) continue;
                        if (!by_program) {
                            changes.Set(point.second);
                            continue;
                        }
                        int bank_of = 0;
                        const int program = program_of_place(point.second, &bank_of);
                        changes.Add(kBankByCc0, bank_of / 127.0);
                        changes.Add(kProgramParameter, static_cast<double>(program) / static_cast<double>(kPrograms - 1));
                    }
                    plugin.Play(in.left.data() + at, in.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes);
                }
                plugin.Stop();
            }
            if (plugin.component != nullptr) plugin.Free();
            return out;
        };
        const Stereo then = play_lane(v070, false);
        const Stereo now = play_lane(candidate, false);
        const Stereo by_program = play_lane(candidate, true);
        const Difference lane_apart = Compare(now, then), program_apart = Compare(by_program, then);
        Report(!project.empty() && SameBits(now, then) && SameBits(by_program, then),
               "M11 a project of 0.7 with a lane on Patch (011, 533, U3, 431, U1, 922, Host sync off): the bits of 0.7 (%zu apart); "
               "the same changes as program changes - CC0 0 or 1, then the program - the bits of 0.7's lane (%zu apart)",
               lane_apart.samples, program_apart.samples);
    }

    for (Build* build : builds) {
        Report(build->module.objects_alive == nullptr || build->module.objects_alive() == 0, "%s holds nothing at the end", build->name.c_str());
        build->module.Unload();
    }
    std::printf("%d checks passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
