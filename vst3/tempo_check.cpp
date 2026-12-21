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
// G08: what is kept is read as it was kept. Projects saved by 0.7, 0.6.0 and the older build - user patches on notes,
//      in milliseconds and mixed, edited factory patches (a rhythmic one among them, in milliseconds and on notes), and
//      user patches the bank holds - reopen with the same state bytes and play the bits of the build that saved them,
//      with Host sync off and on at 60 ... 180 BPM. The host switching Host sync (a state given back with it switched)
//      moves nothing: the state then is the one given, and back again the first. The candidate's save reopens in
//      0.6.0 unchanged.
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
              bool offline, double rate = 48000.0) {
    Instance plugin;
    Stereo out;
    constexpr int kBlock = 512;
    if (MakeWith(build, host, plugin, bank) && plugin.RecallState(state) && plugin.Start(rate, kBlock)) {
        const Stereo in = TestSound(rate, seconds);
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

    // ---- G03, before the rule of memory (3.5): the rhythmic factory patches on their notes with Host sync - to the bit as
    // 0.7 plays the same patch kept with the same tempo and notes (an edit of a project, Host sync on), the host at 60 ...
    // 180 BPM: each loop its note at the host's tempo, the TAPs their percentages ----------------------------------------
    {
        int same = 0, all = 0;
        std::string apart;
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const factory_tempo::Record& record = factory_tempo::kRecords[at];
            const int place = PlaceOfName(std::to_string(record.number));
            std::array<unsigned char, 8> time = {};
            for (int loop = 0; loop < record.loops; ++loop) {
                time[static_cast<std::size_t>(record.loop[loop].band)] = Note(record.loop[loop].numerator, record.loop[loop].denominator);
            }
            const auto factory = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, true);
            const auto kept = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {{record.number, ud::kPedalPatches.patch[place]}}, 6,
                                         404, {}, true, {NotesBytes(static_cast<float>(record.bpm), time)});
            for (const double bpm : {60.0, 90.0, 120.0, 150.0, 180.0}) {
                ++all;
                const bool bits = SameBits(PlayAt(candidate, host, bank, factory, bpm, 6.0, false), PlayAt(v070, host, bank, kept, bpm, 6.0, false));
                same += bits ? 1 : 0;
                if (!bits) apart += " " + std::to_string(record.number) + "@" + std::to_string(static_cast<int>(bpm));
            }
        }
        Report(same == all, "G03 (before the rule of memory) the %d rhythmic factory patches with Host sync, the host at 60, 90, 120, 150, "
               "180 BPM: on their notes, as 0.7 plays the same patch kept with the same tempo and notes - %d/%d%s",
               factory_tempo::kRecordCount, same, all, apart.c_str());
    }

    // ---- G08: what is kept is read as it was kept ----------------------------------------------------------------------------
    {
        // The projects, as an older build is given them; each saved by it first.
        struct Project {
            std::string name;
            std::vector<unsigned char> state;
            bool notes = false;                     // something of it is a note: no build older than 0.6.0 has notes
        };
        std::vector<Project> projects;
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
            projects.push_back({"U1 mixed" + s, u_bytes(1001, u_mixed, NotesBytes(140.0f, {Note(1, 2)}, {0, Note(1, 8)}, {0, 0, 0, Note(1, 4)}), u"Proj Mixed", sync), true});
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
            projects.push_back({"U3 of the bank, mixed" + s, StateBytes(1003, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, sync), true});
            projects.push_back({"U1 of the bank, in milliseconds" + s, StateBytes(1001, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, sync), false});
        }
        const double tempos[] = {60.0, 90.0, 120.0, 150.0, 180.0};
        std::vector<Build*> savers = {&v070, &v060};
        if (has_older) savers.push_back(&older);
        for (Build* saver : savers) {
            int kept = 0, sounds = 0, sounds_all = 0, switched = 0, switchable = 0, back = 0, opened = 0;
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
                    const bool bits = SameBits(PlayAt(candidate, host, bank, saved, bpm, 6.0, false), PlayAt(*saver, host, bank, saved, bpm, 6.0, false));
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
            Report(kept == opened && sounds == sounds_all && switched == switchable && (saver != &v060 || back == opened),
                   "G08 projects saved by %s (user patches on notes, in ms and mixed, the bank's on notes, mixed and in ms, edited factory "
                   "patches - 732 in ms, on a note, its tempo alone; 011 - Host sync off and on): %d/%d reopen with the same state bytes, the "
                   "bits of %s at 60 ... 180 BPM of the host %d/%d; the host switching Host sync moves nothing %d/%d%s%s",
                   saver->name.c_str(), kept, opened, saver->name.c_str(), sounds, sounds_all, switched, switchable,
                   saver == &v060 ? (std::string("; the candidate's save reopens in 0.6.0 unchanged ") + std::to_string(back) + "/" + std::to_string(opened)).c_str() : "",
                   apart.c_str());
        }
        Report(FileBytes(bank) == bank_bytes && !std::filesystem::exists(empty, made),
               "G08 opening and saving the projects writes no bank: byte for byte as it was, the missing one still missing");
    }

    for (Build* build : builds) {
        Report(build->module.objects_alive == nullptr || build->module.objects_alive() == 0, "%s holds nothing at the end", build->name.c_str());
        build->module.Unload();
    }
    std::printf("%d checks passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
