// Cross-version checks: the release candidate side by side with published builds in one host - on Windows, Linux and
// macOS, each with the builds published for it.
//
//   compat_check <candidate> <0.6.0> [<older> [<its name>]] <folder>
//
// <older> is 0.4.5 on Windows (the name, when not given); Linux had 0.5.0 before 0.6.0, macOS nothing. On macOS each
// build is the file inside the bundle, Contents/MacOS/Atavachron.
//
// S: projects saved by the older build and 0.6.0 reopen in the candidate - the same state bytes, the same bits of
//    sound - and a project saved by the candidate reopens in 0.6.0; a project's own U1 and U7 sound without the bank
//    and with another one; the view states travel both ways; Patch automation across user slots plays the same bits
//    with the same bank (and, as documented, not without it).
// R: 0.6.0 updated to the candidate and rolled back in one profile, the candidate writing the bank by its window
//    (on Linux, run it on an X server: xvfb-run).
// NP: the new presets (0.8) in projects the earlier builds open: they sound there as here; and the four of the original's that the
//    list has moved or left out: projects and lanes of the earlier builds play them as ever.
// A: the candidate plays the bits of 0.6.0 at every sample rate, block size, in place, bypassed and offline, and - on
//    Windows, where it is measured - takes no more than 110 % of its processor time.
//
// The checks' machinery (instances, test sound, rendering, comparison) is vst3_check's own.
#define main vst3_check_main
#include "vst3_check.cpp"
#undef main

#include <algorithm>
#include <chrono>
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

/// The view state a build keeps after being given `state`.
std::vector<unsigned char> ResavedView(Build& build, HostContext& host, const std::vector<unsigned char>& state) {
    Instance plugin;
    std::vector<unsigned char> saved;
    if (plugin.Make(build.module, host, nullptr)) {
        Stream given;
        given.bytes = state;
        if (plugin.controller->lpVtbl->setState(plugin.controller, given.AsStream()) == Steinberg_kResultOk) {
            Stream kept;
            plugin.controller->lpVtbl->getState(plugin.controller, kept.AsStream());
            saved = kept.bytes;
        }
    }
    if (plugin.component != nullptr) plugin.Free();
    return saved;
}

struct Run {
    double rate = 48000.0;
    double seconds = 3.0;
    std::vector<int> blocks = {512};
    std::vector<Event> events;
    bool in_place = false;
    bool offline = false;
};

/// The sound of a project with `state`, opened in `build` with `bank`.
Stereo Render(Build& build, HostContext& host, const std::string& bank, const std::vector<unsigned char>& state, const Run& run) {
    Instance plugin;
    Stereo out;
    const int largest = *std::max_element(run.blocks.begin(), run.blocks.end());
    if (MakeWith(build, host, plugin, bank) && plugin.RecallState(state) && plugin.Start(run.rate, largest)) {
        const Stereo in = TestSound(run.rate, run.seconds);
        if (run.offline) {
            out.Resize(in.size());
            for (std::size_t at = 0; at < in.size(); at += static_cast<std::size_t>(largest)) {
                const int count = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(largest), in.size() - at));
                plugin.Play(in.left.data() + at, in.right.data() + at, out.left.data() + at, out.right.data() + at, count, nullptr, nullptr,
                            nullptr, true);
            }
        } else {
            out = Through(plugin, in, run.blocks, run.events, run.in_place);
        }
        plugin.Stop();
    }
    if (plugin.component != nullptr) plugin.Free();
    return out;
}

bool SameBits(const Stereo& one, const Stereo& other) {
    return one.size() > 0 && one.size() == other.size() && Compare(one, other).samples == 0 && Peak(one) > 0.0001;
}

#if defined(_WIN32)
/// Seconds of processor time per second of sound for one build: 60 s of test sound, then 60 s of silence.
std::pair<double, double> Load(Build& build, HostContext& host, const std::string& bank, const std::vector<unsigned char>& state) {
    Instance plugin;
    std::pair<double, double> load = {-1.0, -1.0};
    constexpr int kBlock = 512;
    if (MakeWith(build, host, plugin, bank) && plugin.RecallState(state) && plugin.Start(48000.0, kBlock)) {
        const Stereo sound = TestSound(48000.0, 60.0);
        Stereo silence;
        silence.Resize(sound.size());
        std::vector<float> left(kBlock), right(kBlock);
        const auto play = [&](const Stereo& in) {
            const auto start = std::chrono::steady_clock::now();
            for (std::size_t at = 0; at + kBlock <= in.size(); at += kBlock) {
                plugin.Play(in.left.data() + at, in.right.data() + at, left.data(), right.data(), kBlock);
            }
            const std::chrono::duration<double> spent = std::chrono::steady_clock::now() - start;
            return spent.count() / 60.0;
        };
        load.first = play(sound);
        load.second = play(silence);
        plugin.Stop();
    }
    if (plugin.component != nullptr) plugin.Free();
    return load;
}

double Median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}
#endif

/// A state with the Expression record (0.3.1) after Sync to host: position and the macros it moves.
std::vector<unsigned char> WithExpression(std::vector<unsigned char> state, float position, std::uint32_t macros) {
    state.resize(state.size() - 8);                 // StateBytes ends with the settings: length 4, Sync to host
    PushNumber(state, 4 + 12);
    PushNumber(state, 0);
    state.insert(state.end(), {'E', 'X', '0', '1'});
    PushFloat(state, position);
    PushNumber(state, macros);
    return state;
}

}  // namespace

int main(int count, char** arguments) {
    if (count == 3 && std::string(arguments[1]) == "--write-bank") {
        return PutFile(arguments[2], BankBytes()) ? 0 : 3;        // the bank of these checks, for au_check --step
    }
    if (count < 4 || count > 6) {
        std::printf("compat_check <candidate> <0.6.0> [<older> [<its name>]] <folder>\n"
                    "compat_check --write-bank <file>     a user bank as 0.6.0 writes it: U1 511, U7 431, U15 923, named\n");
        return 2;
    }
    const bool has_older = count >= 5;
    const std::string folder = arguments[count - 1];
    const std::string bank_folder = folder + kSeparator + "bank", empty_folder = folder + kSeparator + "empty";
    std::error_code made;
    std::filesystem::create_directories(bank_folder, made);
    std::filesystem::create_directories(empty_folder, made);
    const std::string bank = bank_folder + kSeparator + "user.bank", empty = empty_folder + kSeparator + "user.bank";
    std::remove(empty.c_str());
    {
        const auto bytes = BankBytes();
        FILE* file = std::fopen(bank.c_str(), "wb");
        if (file == nullptr || std::fwrite(bytes.data(), 1, bytes.size(), file) != bytes.size()) return 3;
        std::fclose(file);
    }
    const auto bank_bytes = FileBytes(bank);

    Build candidate{"candidate", {}}, v060{"0.6.0", {}}, older{count == 6 ? arguments[4] : "0.4.5", {}};
    std::vector<Build*> builds = {&candidate, &v060};
    if (has_older) builds.push_back(&older);
    for (Build* build : builds) {
        const std::string path = arguments[build == &candidate ? 1 : build == &v060 ? 2 : 3];
        Report(LoadBuild(*build, path), "%s is loaded: %s", build->name.c_str(), path.c_str());
    }
    if (checks_failed) return 1;
    HostContext host;

    // ---- the projects ------------------------------------------------------------------------------------------------
    struct Project {
        std::string name;
        std::vector<unsigned char> state;
        bool needs_no_bank = false;                 // it carries its user patches; it must sound the same without the bank
    };
    std::vector<Project> projects;
    for (const char* number : {"011", "222", "231", "313", "431", "533", "611", "923"}) {
        projects.push_back({std::string("patch ") + number, StateBytes(std::atoi(number), false, 0)});
    }
    ud::Patch edited = ud::kPedalPatches.patch[PlaceOfName("011")];
    edited.band[0].time_ms = 100.0f;
    edited.band[0].feedback = 5.0f;
    edited.band[0].connect = 2;
    edited.band[7].on = false;
    edited.direct_level = 8.0f;
    std::vector<ControlBytes> controls(8);
    controls[0] = {0.25f, ud::ControlTarget::Feedback, 6, 0.0f, 10.0f};
    controls[1] = {0.75f, ud::ControlTarget::Time, 1, 0.0f, 10.0f};
    controls[2] = {0.5f, ud::ControlTarget::DirectLevel, 1, 2.0f, 9.0f};
    projects.push_back({"edited 011, three controls, LEVEL -3.5 dB", StateBytes(11, false, -35, controls, {{11, edited}})});
    ud::Patch loud = ud::kPedalPatches.patch[PlaceOfName("222")];
    loud.band[2].pan = -7.5f;
    projects.push_back({"edited 222, bypassed, LEVEL +3.5 dB", StateBytes(222, true, 35, std::vector<ControlBytes>(8), {{222, loud}})});
    ud::Patch u1 = ud::kPedalPatches.patch[PlaceOfName("533")];
    u1.band[1].time_ms = 250.0f;
    ud::Patch u7 = ud::kPedalPatches.patch[PlaceOfName("313")];
    u7.band[3].feedback = 6.5f;
    std::vector<unsigned char> u1_tempo;
    PushFloat(u1_tempo, 96.0f);
    u1_tempo.insert(u1_tempo.end(), 24, 0);
    projects.push_back({"U1 active and U7 edited, both named, U1 at 96 BPM",
                        StateBytes(1001, false, 0, std::vector<ControlBytes>(8), {{1001, u1}, {1007, u7}}, 6, 404,
                                   {{1001, u"Project U1"}, {1007, u"Project U7"}}, false, {u1_tempo}),
                        true});
    projects.push_back({"431 with Sync to host", StateBytes(431, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, true)});
    projects.push_back({"611 with Expression at 80 % on macros 1 and 3", WithExpression(StateBytes(611, false, 0), 0.8f, 5)});
    projects.push_back({"011 with Expression at 80 % on Feedback", WithExpression(StateBytes(11, false, 0), 0.8f, 16)});

    // M02: projects with Morph's ends - at A; moved to 40 % and nothing else (the draft is the blend); moved, then
    // edited. The blend is the candidate's own: Morph's parameter moved, the state read back.
    {
        const ud::Patch end_a = ud::kPedalPatches.patch[PlaceOfName("611")];
        ud::Patch end_b = end_a;
        for (ud::BandParams& band : end_b.band) {
            band.time_ms *= 0.5f;
            band.feedback *= 0.5f;
            band.pan = -band.pan;
        }
        end_b.effect_level *= 0.8f;
        const auto at_a = MorphStateBytes(611, end_a, end_b, 0.0f);
        projects.push_back({"611 with Morph's ends, at A", at_a});
        Instance mover;
        std::vector<unsigned char> moved;
        if (MakeWith(candidate, host, mover, bank) && mover.RecallState(at_a)) {
            mover.controller->lpVtbl->setParamNormalized(mover.controller, kExpressionParameter + 1, 0.4);
            moved = mover.State();
        }
        if (mover.component != nullptr) mover.Free();
        std::vector<std::pair<int, ud::Patch>> drafts;
        EditedIn(moved, &drafts);
        const bool blended = drafts.size() == 1 && drafts[0].first == 611 && moved != at_a;
        Report(blended, "M02 Morph moved to 40 %% by its parameter: the draft of 611 is the blend (%zu draft)", drafts.size());
        projects.push_back({"611 with Morph's ends, moved to 40 %", moved});
        if (blended) {
            ud::Patch edited_after = drafts[0].second;
            edited_after.band[0].feedback = 7.5f;
            auto edited_bytes = moved;
            const auto old_patch = PatchBytes(drafts[0].second), new_patch = PatchBytes(edited_after);
            const auto found = std::search(edited_bytes.begin(), edited_bytes.end(), old_patch.begin(), old_patch.end());
            if (found != edited_bytes.end()) std::copy(new_patch.begin(), new_patch.end(), found);
            projects.push_back({"611 with Morph's ends, moved to 40 %, then edited", edited_bytes});
        }
        // 0.7's own: a demo's ends with a sweep of 4 bars (MS01 after SC01), and Expression -> Morph (bit 8 of EX01).
        // 0.6.0 keeps what it knows of them; the candidate reopens what 0.6.0 saved.
        projects.push_back({"611 with a demo's ends and a sweep of 4 bars (0.7)", MorphStateBytes(611, end_a, end_b, 0.0f, 5, {0, 0, 3, 3})});
        projects.push_back({"611 with Expression -> Morph at 30 % (0.7)",
                            MorphStateBytes(611, end_a, end_b, 0.3f, 1, {0, 0, 0, 0}, 0.3f, 1u << 8)});
    }

    // ---- S01, S02, S05, A01 at 48 kHz: each project as each old build saved it ------------------------------------------
    std::vector<Build*> old_builds = {&v060};
    if (has_older) old_builds.push_back(&older);
    for (Build* old : old_builds) {
        int reopened = 0, same_sound = 0, back = 0;
        std::string differing;
        for (const Project& project : projects) {
            const auto saved = Resaved(*old, host, bank, project.state);
            const std::string& new_bank = project.needs_no_bank ? empty : bank;
            const auto again = Resaved(candidate, host, new_bank, saved);
            const bool kept = !saved.empty() && again == saved;
            reopened += kept ? 1 : 0;
            const bool sound = SameBits(Render(*old, host, bank, saved, Run{}), Render(candidate, host, new_bank, saved, Run{}));
            same_sound += sound ? 1 : 0;
            if (!kept || !sound) differing += " [" + project.name + (kept ? "" : ": state") + (sound ? "" : ": sound") + "]";
            // Back in 0.6.0 with the same bank the candidate had: the names of used slots come from the bank.
            if (old == &v060) back += Resaved(v060, host, new_bank, again) == again && !again.empty() ? 1 : 0;
        }
        const int all = static_cast<int>(projects.size());
        if (old == &v060) {
            Report(reopened == all && same_sound == all && back == all,
                   "S01/S05/A01 projects saved by 0.6.0: %d/%d reopen with the same state bytes, %d/%d play the same bits; "
                   "saved again by the candidate, %d/%d reopen in 0.6.0 unchanged%s",
                   reopened, all, same_sound, all, back, all, differing.c_str());
        } else {
            Report(reopened == all && same_sound == all,
                   "S01 projects saved by %s: %d/%d reopen with the same state bytes, %d/%d play the bits %s played%s",
                   old->name.c_str(), reopened, all, same_sound, all, old->name.c_str(), differing.c_str());
        }
    }
    // ---- EP01 (0.8, the author's decision 24): the marks EXP by preset, a record before EX01 that the old builds step over.
    // 011 with Feedback marked, 712 with its own taken back, Expression at 80 %: the candidate keeps the bytes; each old build
    // opens the project, plays the candidate's bits - EX01 has the marks of the preset that plays - and saves it, without EP01.
    {
        auto marked = StateBytes(11, false, 0);
        marked.resize(marked.size() - 8);
        PushNumber(marked, 4 + 16 + 12);
        PushNumber(marked, 0);
        marked.insert(marked.end(), {'E', 'P', '0', '1'});
        PushNumber(marked, 2);
        PushNumber(marked, 11u | 16u << 16);
        PushNumber(marked, 712u);
        marked.insert(marked.end(), {'E', 'X', '0', '1'});
        PushFloat(marked, 0.8f);
        PushNumber(marked, 16);
        const bool kept = Resaved(candidate, host, empty, marked) == marked;
        const Stereo now = Render(candidate, host, empty, marked, Run{});
        const auto bare = WithExpression(StateBytes(11, false, 0), 0.8f, 16);
        int opened = 0, same = 0;
        for (Build* old : old_builds) {
            opened += Resaved(*old, host, empty, marked) == bare ? 1 : 0;
            same += SameBits(now, Render(*old, host, empty, marked, Run{})) ? 1 : 0;
        }
        const int builds = static_cast<int>(old_builds.size());
        Report(kept && opened == builds && same == builds,
               "EP01 011 with Feedback marked EXP and 712's mark taken back: the candidate keeps the bytes (%d); %d/%d old builds open it "
               "and save the marks of the preset that plays, %d/%d play the same bits", kept, opened, builds, same, builds);
    }

    // ---- S02/G18: a project with U1 active and U7 edited, both named, U1 at 96 BPM, saved by the candidate - opened without
    // a bank and with another computer's, whose U1 and U7 are other patches under other names: the project's names (3.10,
    // LM-02), open - save - open keeps them; with one whose U1 and U7 are the project's own patches under other names:
    // the bank's slots, the bank's names (R-19), open - save - open stable. Everywhere the project's sound; U15, which the
    // project does not carry, the bank's; Patch automated to U7 ------------------------------------------------------------
    {
        const auto carried = StateBytes(1001, false, 0, std::vector<ControlBytes>(8), {{1001, u1}, {1007, u7}}, 6, 404,
                                        {{1001, u"Project U1"}, {1007, u"Project U7"}}, false, {u1_tempo});
        const auto saved = Resaved(candidate, host, empty, carried);          // saved where no bank names U1 or U7
        // The same patches as the project's U1 (at 96 BPM) and U7, under other names; U15 as in the shared bank.
        const std::string same_folder = folder + kSeparator + "same";
        MakeFolder(same_folder);
        const std::string same_bank = same_folder + kSeparator + "user.bank";
        auto same_bytes = BankBytes();
        const auto put_slot = [&](int slot, const char* name, const ud::Patch& patch, const std::vector<unsigned char>& tempo) {
            const std::size_t at = 16 + static_cast<std::size_t>(slot) * 500;
            std::fill(same_bytes.begin() + static_cast<std::ptrdiff_t>(at), same_bytes.begin() + static_cast<std::ptrdiff_t>(at + 500), 0);
            same_bytes[at] = 1;
            for (std::size_t sign = 0; name[sign] != '\0'; ++sign) same_bytes[at + 4 + 2 * sign] = static_cast<unsigned char>(name[sign]);
            const auto patch_bytes = PatchBytes(patch);
            std::copy(patch_bytes.begin(), patch_bytes.end(), same_bytes.begin() + static_cast<std::ptrdiff_t>(at + 100));
            std::copy(tempo.begin(), tempo.end(), same_bytes.begin() + static_cast<std::ptrdiff_t>(at + 472));
        };
        std::vector<unsigned char> plain_tempo;
        PushFloat(plain_tempo, 120.0f);
        plain_tempo.insert(plain_tempo.end(), 24, 0);
        put_slot(0, "Same U1", u1, u1_tempo);
        put_slot(6, "Same U7", u7, plain_tempo);
        PutFile(same_bank, same_bytes);
        Run to_u7;
        to_u7.seconds = 2.0;
        to_u7.events = {{48000, kFactoryPlaces + 6}};
        // What a build shows of U1, U7 and U15 and which it has chosen; whether its state is what was given (open - save)
        // and that state, opened once more, saves the same (open - save - open: `stable`).
        bool stable = false;
        const auto labels = [&](Build& build, const std::string& where, bool& same_state) {
            Instance plugin;
            std::string seen;
            same_state = false;
            stable = false;
            if (MakeWith(build, host, plugin, where) && plugin.RecallState(saved)) {
                const auto once = plugin.State();
                stable = !once.empty() && Resaved(build, host, where, once) == once;
                same_state = !saved.empty() && once == saved && stable;
                seen = PatchLabel(plugin, kFactoryPlaces) + "\" / \"" + PatchLabel(plugin, kFactoryPlaces + 6) + "\" / \""
                    + PatchLabel(plugin, kFactoryPlaces + 14) + "\", U" + std::to_string(ShownPlace(plugin) - kFactoryPlaces + 1) + " shown";
            }
            if (plugin.component != nullptr) plugin.Free();
            return "\"" + seen;
        };
        bool kept_alone = false, kept_other = false, kept_same = false, kept_060 = false;
        const std::string alone = labels(candidate, empty, kept_alone);
        const std::string other = labels(candidate, bank, kept_other);
        const std::string same = labels(candidate, same_bank, kept_same);
        const bool stable_same = stable;
        const std::string other_060 = labels(v060, bank, kept_060);
        const bool names_alone = alone == "\"U1 Project U1\" / \"U7 Project U7\" / \"U15 (empty)\", U1 shown";
        const bool names_other = other == "\"U1 Project U1\" / \"U7 Project U7\" / \"U15 Bank U15\", U1 shown";
        const bool names_same = same == "\"U1 Same U1\" / \"U7 Same U7\" / \"U15 Bank U15\", U1 shown";
        const auto without_bank = Render(candidate, host, empty, saved, to_u7);
        const auto other_bank = Render(candidate, host, bank, saved, to_u7);
        const auto same_names = Render(candidate, host, same_bank, saved, to_u7);
        const auto by_060 = Render(v060, host, bank, saved, to_u7);
        // what the other computer's own U7 would play: the same project without its U7
        const auto bank_u7 = Render(candidate, host, bank,
                                    StateBytes(1001, false, 0, std::vector<ControlBytes>(8), {{1001, u1}}, 6, 404, {{1001, u"Project U1"}},
                                               false, {u1_tempo}),
                                    to_u7);
        const bool from_project = SameBits(without_bank, other_bank) && SameBits(without_bank, same_names)
            && Compare(other_bank, bank_u7).samples > 0;
        const bool by_060_too = SameBits(other_bank, by_060);
        // An old project with U1 active as the bank had it then; the slot renamed in the bank since: the new name (R-19).
        const auto saved_u1 = Resaved(candidate, host, bank, StateBytes(1001, false, 0));
        const std::string renamed_folder = folder + kSeparator + "renamed";
        MakeFolder(renamed_folder);
        const std::string renamed_bank = renamed_folder + kSeparator + "user.bank";
        auto renamed_bytes = BankBytes();
        const char* new_name = "Renamed U1";
        std::fill(renamed_bytes.begin() + 16 + 4, renamed_bytes.begin() + 16 + 100, 0);
        for (std::size_t sign = 0; new_name[sign] != '\0'; ++sign) renamed_bytes[16 + 4 + 2 * sign] = static_cast<unsigned char>(new_name[sign]);
        PutFile(renamed_bank, renamed_bytes);
        std::string renamed_label;
        bool renamed_stable = false;
        {
            Instance plugin;
            if (MakeWith(candidate, host, plugin, renamed_bank) && plugin.RecallState(saved_u1)) {
                renamed_label = PatchLabel(plugin, kFactoryPlaces);
                const auto once = plugin.State();
                renamed_stable = once != saved_u1 && Resaved(candidate, host, renamed_bank, once) == once;
            }
            if (plugin.component != nullptr) plugin.Free();
        }
        const bool renamed_right = renamed_label == "U1 Renamed U1" && renamed_stable && FileBytes(renamed_bank) == renamed_bytes;
        Report(kept_alone && kept_other && !kept_same && stable_same && names_alone && names_other && names_same && from_project && by_060_too
                   && renamed_right && FileBytes(same_bank) == same_bytes,
               "S02/G18 a project with U1 active and U7 edited, named \"Project U1\" and \"Project U7\", U1 at 96 BPM, saved by the "
               "candidate where no bank names them. Without a bank and with another computer's (U1 and U7 other patches, other names): "
               "the project's names - %s (%d), %s (%d) -, open - save - open keeps the state bytes (%d, %d). With a bank holding the same "
               "patches under other names: the bank's slots, the bank's names - %s (%d) -, saved with them, open - save - open stable (%d, "
               "R-19). Patch automated to U7: the project's U7 plays, the same bits in all three (%d); 0.6.0 with the other bank plays the "
               "same bits (%d), its names its own: %s. An old project with U1 active, U1 renamed in the bank since: \"%s\", saved with "
               "it (%d, R-19). No bank written",
               alone.c_str(), names_alone, other.c_str(), names_other, kept_alone, kept_other, same.c_str(), names_same, stable_same && !kept_same,
               from_project, by_060_too, other_060.c_str(), renamed_label.c_str(), renamed_right);
    }
    Report(FileBytes(bank) == bank_bytes && !std::filesystem::exists(empty, made),
           "S01/S02 opening projects writes no bank: the shared bank is byte for byte as it was, the missing one stays missing");

    // ---- S05, U02: the view states, both ways - each layout at a size of its own, tips and the signal flow's animation
    // off in some, the motion's speed and brightness moved; Modern in each of its three palettes with the animation off.
    // The candidate opens its window as the state says: the layout at its size, not the new instance's Modern at 100 %.
    struct ViewCase {
        unsigned mode;
        float zoom;
        bool tips, flow;
        unsigned palette;
    };
    const ViewCase view_cases[] = {{0, 0.75f, false, true, 1}, {1, 1.25f, true, false, 1}, {2, 1.5f, false, true, 1}, {3, 1.75f, true, false, 1},
                                   {4, 2.0f, false, false, 1}, {3, 1.0f, true, false, 0}, {3, 1.0f, true, false, 2}, {3, 1.5f, false, false, 1}};
    const auto view_size = [&](Build& build, const std::vector<unsigned char>& state) {
        Instance plugin;
        Steinberg_ViewRect size = {};
        if (plugin.Make(build.module, host, nullptr, true)) {
            Stream given;
            given.bytes = state;
            plugin.controller->lpVtbl->setState(plugin.controller, given.AsStream());
            Steinberg_IPlugView* view = plugin.controller->lpVtbl->createView(plugin.controller, "editor");
            if (view != nullptr) {
                view->lpVtbl->getSize(view, &size);
                view->lpVtbl->release(view);
            }
        }
        if (plugin.component != nullptr) plugin.Free();
        return std::make_pair(static_cast<int>(size.right - size.left), static_cast<int>(size.bottom - size.top));
    };
    int views_kept = 0, views_back = 0, views_sized = 0;
    const int view_count = static_cast<int>(sizeof(view_cases) / sizeof(view_cases[0]));
    for (const ViewCase& one : view_cases) {
        auto view = ViewStateAt(one.mode, one.zoom);
        view[20] = one.tips ? 1 : 0;
        view[40] = one.flow ? 1 : 0;
        view[44] = 60;                              // motion speed and brightness, off their defaults
        view[48] = 140;
        view[56] = static_cast<unsigned char>(one.palette);
        const auto by_old = ResavedView(v060, host, view);
        const auto by_new = ResavedView(candidate, host, by_old);
        views_kept += !by_old.empty() && by_new == by_old ? 1 : 0;
        views_back += ResavedView(v060, host, by_new) == by_new ? 1 : 0;
        const auto size = view_size(candidate, by_old);
        views_sized += size.first == static_cast<int>(std::lround(LayoutWidth(one.mode) * one.zoom))
            && size.second == static_cast<int>(std::lround(LayoutHeight(one.mode) * one.zoom)) ? 1 : 0;
    }
    // R-24: a view the candidate keeps with Snap to grid's step (1/8 triplet) - 0.7's 60 bytes and the record "GS01": the
    // candidate keeps it as it is; 0.6.0 opens it and keeps its own 60 bytes - the step dropped, nothing else.
    bool grid_kept = false, grid_in_060 = false;
    {
        auto view = ViewStateAt(3, 1.25f);
        view[56] = 1;
        auto with_grid = view;
        for (const unsigned char letter : {'G', 'S', '0', '1'}) with_grid.push_back(letter);
        PushNumber(with_grid, 8u);
        PushNumber(with_grid, 1u);
        grid_kept = ResavedView(candidate, host, with_grid) == with_grid && ResavedView(candidate, host, view) == view;
        grid_in_060 = ResavedView(v060, host, with_grid) == view;
    }
    Report(grid_kept && grid_in_060,
           "S05/G06 (R-24) a view with Snap to grid's step 1/8 triplet after 0.7's 60 bytes: kept by the candidate as it is, and without "
           "it no step written (%d); opened by 0.6.0, its own 60 bytes - the step dropped, nothing else (%d)", grid_kept, grid_in_060);
    // M14 (the author's decision 23): a view the candidate keeps with "Mod wheel (CC1) moves Morph" off - the record "MW01"
    // after the 60 bytes, alone and after the grid's step. The candidate keeps it as it is, the older builds open it as the
    // same view without the records and keep their own 60 bytes.
    {
        auto view = ViewStateAt(3, 1.25f);
        view[56] = 1;
        const auto wheel_off = ViewWithRecords(view, false, true), both = ViewWithRecords(view, true, true);
        const bool wheel_kept = ResavedView(candidate, host, wheel_off) == wheel_off && ResavedView(candidate, host, both) == both
            && ResavedView(candidate, host, view) == view;
        int opened = 0, asked = 0;
        std::string by;
        for (Build* old : old_builds) {
            ++asked;
            const bool same = ResavedView(*old, host, view) == view && ResavedView(*old, host, wheel_off) == view
                && ResavedView(*old, host, both) == view && view_size(*old, both) == view_size(*old, view);
            opened += same ? 1 : 0;
            by += " " + old->name + (same ? " 1" : " 0");
        }
        Report(wheel_kept && opened == asked,
               "S05/M14 a view with the mod wheel let go of Morph, alone and with the grid's step: kept by the candidate as it is, none "
               "written without it (%d); opened by the older builds as the view without it, at the same size (%d/%d:%s)",
               wheel_kept, opened, asked, by.c_str());
    }
    // UI-03 and UI-04 (the author's decisions of 23.12.2026): a view kept with the strip open - the record "SP01", the last,
    // and its tab, 1..6. The candidate keeps each and opens its window higher by the strip, at 125 %; a tab not known is no
    // strip; the older builds open the view without it.
    {
        auto view = ViewStateAt(3, 1.25f);
        view[56] = 1;
        const auto plain_size = view_size(candidate, view);
        int kept = 0, higher = 0, opened = 0, asked = 0;
        for (std::uint32_t tab = 1; tab <= 6; ++tab) {
            const auto strip = ViewWithStrip(view, tab), all = ViewWithStrip(ViewWithRecords(view, true, true), tab);
            kept += ResavedView(candidate, host, strip) == strip && ResavedView(candidate, host, all) == all ? 1 : 0;
            const auto size = view_size(candidate, strip);
            higher += size != plain_size && size == view_size(candidate, ViewWithStrip(view)) ? 1 : 0;
            for (Build* old : old_builds) {
                ++asked;
                opened += ResavedView(*old, host, strip) == view && ResavedView(*old, host, all) == view && view_size(*old, all) == plain_size ? 1 : 0;
            }
        }
        const auto unknown = ViewWithStrip(view, 7);
        const bool none = ResavedView(candidate, host, unknown) == view && view_size(candidate, unknown) == plain_size;
        Report(kept == 6 && higher == 6 && none && opened == asked,
               "S05/UI-04 a view with the strip open on each of its six tabs, alone and with the grid's step and the wheel: kept by the candidate "
               "as it is (%d/6), its window higher by the same (%d/6), a tab not known no strip (%d); opened by the older builds as the view "
               "without it, at the layout's size (%d/%d)",
               kept, higher, none, opened, asked);
    }
    Report(views_kept == view_count && views_back == view_count && views_sized == view_count,
           "S05/U02 view states saved by 0.6.0 - the five layouts at 75, 125, 150, 175 and 200 %%, tips and the flow's animation off in "
           "some, motion moved; Modern in its three palettes with the animation off: kept by the candidate %d/%d, back to 0.6.0 unchanged "
           "%d/%d; the candidate's window opens in the layout and at the size saved %d/%d",
           views_kept, view_count, views_back, view_count, views_sized, view_count);

    // ---- NP: the new presets in the earlier builds (0.8, the author's decision 27 of 23.12.2026) ----------------------------------------
    // They know no such preset and refuse a number they do not know; the project has one they do, with the whole patch (NP01). So each
    // sounds there as here - at its own tempo - also with every preset of the list edited; a project they saved again comes back as
    // it sounded; and Patch is what it was: as many steps, the same values, the same texts but for four (his decision 29 of 26.12.2026).
    if (std::size(programs::kTable) < 4) {          // the author may take presets out, but not all of what is checked here (R-52)
        Report(false, "NP the table has %zu new presets: a project with four of them is needed here", std::size(programs::kTable));
    } else {
        const auto chosen = [&](int program, const std::vector<unsigned char>& from) {
            Instance plugin;
            std::vector<unsigned char> state;
            if (MakeWith(candidate, host, plugin, bank) && plugin.RecallState(from) && plugin.Start(48000.0, 512)) {
                KnowParameters(plugin);
                float silence[64] = {}, left[64], right[64];
                Changes changes;
                changes.Add(kNewPatchParameter, NewPatchOf(program));
                plugin.Play(silence, silence, left, right, 64, &changes);
                state = plugin.State();
                plugin.Stop();
            }
            if (plugin.component != nullptr) plugin.Free();
            return state;
        };
        const auto from_511 = StateBytes(511, false, 0);
        std::vector<std::pair<int, std::vector<unsigned char>>> presets;        // those the table has (R-44)
        std::vector<Stereo> sounds;                                             // ... and their sound here
        for (const programs::Preset& preset : programs::kTable) {
            presets.push_back({preset.program, chosen(preset.program, from_511)});
            sounds.push_back(Render(candidate, host, bank, presets.back().second, Run{}));
        }
        const int count_of = static_cast<int>(presets.size()), first = presets.front().first;

        // Every preset edited: 931 stands in for the first of the new ones, which plays, 931's own edit is NP01's with the others' -
        // written here by hand.
        std::vector<std::pair<int, ud::Patch>> edits;
        std::vector<std::pair<int, std::u16string>> names;
        const auto some_edit = [&](int step) {
            ud::Patch patch = ud::kPedalPatches.patch[PlaceOfName("422")];
            patch.band[0].time_ms = 40.0f + static_cast<float>(step);
            return patch;
        };
        for (int place = 0; place < kPlaces; ++place) {     // in the order the plug-in writes them: the new one after the factory's
            const int number = NumberOf(place);
            if (number != 931) edits.push_back({number, some_edit(place)});
            if (place == kFactoryPlaces - 1) edits.push_back({931, programs::PatchOf(*programs::Find(first))});
            if (place >= kFactoryPlaces) names.push_back({number, u"Slot " + std::u16string(1, static_cast<char16_t>(u'A' + (place % 26)))});
        }
        auto crowded = StateBytes(931, false, 0, std::vector<ControlBytes>(8), edits, 6, 404, names);
        const auto one = PresetsIn(presets.front().second);
        {
            // 931's record as the plug-in itself writes it for the new one: its tempo and notes with it.
            const std::size_t records = 28 + 160 + 8;
            for (std::size_t index = 0; index < edits.size(); ++index) {
                if (edits[index].first == 931 && one.stand_in_record.size() == 400) {
                    std::copy(one.stand_in_record.begin(), one.stand_in_record.end(), crowded.begin() + static_cast<std::ptrdiff_t>(records + index * 404 + 4));
                }
            }
        }
        std::vector<unsigned char> own;
        int own_count = 0;
        const auto put_own = [&](int number, const ud::Patch& patch) {
            PushNumber(own, static_cast<std::uint32_t>(number));
            const auto bytes = PatchBytes(patch);
            own.insert(own.end(), bytes.begin(), bytes.end());
            PushFloat(own, 120.0f);
            own.insert(own.end(), 24, 0);
            ++own_count;
        };
        put_own(931, some_edit(500));
        for (const programs::Preset& preset : programs::kTable) {
            if (preset.program != first) put_own(2000 + preset.program, some_edit(preset.program));
        }
        crowded.insert(crowded.end(), {'N', 'P', '0', '1'});
        PushNumber(crowded, static_cast<std::uint32_t>(32 + own.size()));
        for (const int number : {931, 2000 + first, 511, 0, 0, 0, 404, own_count}) PushNumber(crowded, static_cast<std::uint32_t>(number));
        crowded.insert(crowded.end(), own.begin(), own.end());
        const auto crowded_again = Resaved(candidate, host, bank, crowded);
        const Presets in_crowd = PresetsIn(crowded_again);
        const bool whole = crowded_again == crowded && in_crowd.whole && in_crowd.main_edits == 180 && static_cast<int>(in_crowd.own.size()) == own_count;
        Report(whole, "NP a project with all 90 factory, %d new and 90 user presets edited and %d playing, 931 standing in for it: opened and saved again byte for byte (%d edits "
                "where 0.7 reads, %zu behind)", count_of, first, in_crowd.main_edits, in_crowd.own.size());

        // Four new presets in one project - one that plays, one on Compare's other side, one at each of Morph's ends -, as the plug-in writes
        // it: 931 stands in for each, and each has its own patch there. An earlier build that took one for another would play the wrong one.
        struct Four {
            std::array<std::size_t, 4> of;          // of `presets`: the one that plays, the other side's, Morph's two ends'
            std::vector<unsigned char> state;
        };
        std::vector<Four> fours;
        int fours_kept = 0, fours_apart = 0;
        for (std::size_t one = 0; one < 4; ++one) {
            const std::size_t all = presets.size(), step = std::max<std::size_t>(1, all / 4);
            Four four;
            for (std::size_t role = 0; role < 4; ++role) four.of[role] = (one * 5 + role * step) % all;
            const auto& playing = presets[four.of[0]];
            constexpr std::size_t kSettingsAt = 28 + 160 + 8 + 404 + 8;     // the head, the controls, one edit, no name
            four.state.assign(playing.second.begin(), playing.second.begin() + static_cast<std::ptrdiff_t>(std::min(kSettingsAt, playing.second.size())));
            std::vector<unsigned char> settings;
            PushNumber(settings, 0);                // Host sync off
            const auto side = [&](std::size_t role) {
                const ud::Patch blank = ud::BlankPatch();
                PushCompareRecord(settings, 931, &blank);
                const auto record = PresetsIn(presets[four.of[role]].second).stand_in_record;      // its patch, its tempo and notes
                if (record.size() == 400) std::copy(record.begin(), record.end(), settings.end() - 8 * 20 - 400);
            };
            side(1);
            settings.insert(settings.end(), {'M', 'R', '0', '1'});
            PushFloat(settings, 0.0f);              // Morph at A, the switches at the middle, a sweep of 2 s
            PushNumber(settings, 1);
            PushNumber(settings, 1);
            side(2);
            side(3);
            PushNumber(four.state, static_cast<std::uint32_t>(settings.size()));
            four.state.insert(four.state.end(), settings.begin(), settings.end());
            four.state.insert(four.state.end(), {'N', 'P', '0', '1'});
            PushNumber(four.state, 32);
            for (const int number : {931, 2000 + playing.first, 511, 2000 + presets[four.of[1]].first, 2000 + presets[four.of[2]].first, 2000 + presets[four.of[3]].first,
                                     404, 0}) {
                PushNumber(four.state, static_cast<std::uint32_t>(number));
            }
            fours_kept += Resaved(candidate, host, bank, four.state) == four.state ? 1 : 0;
            fours_apart += !SameBits(sounds[four.of[0]], sounds[four.of[1]]) && !SameBits(sounds[four.of[0]], sounds[four.of[3]]) ? 1 : 0;
            fours.push_back(four);
        }
        Report(fours_kept == 4 && fours_apart == 4, "NP projects with four new presets each - one plays, one on the other side of Compare, two at Morph's ends -, 931 standing in for all: opened "
                "and saved again byte for byte (%d/4), no two of them alike in sound (%d/4)", fours_kept, fours_apart);

        for (Build* old : old_builds) {
            int there = 0, back = 0;
            std::string wrong;
            for (std::size_t index = 0; index < presets.size(); ++index) {
                const auto& state = presets[index].second;
                const bool same = SameBits(sounds[index], Render(*old, host, bank, state, Run{}));
                const auto saved = Resaved(*old, host, bank, state);
                const bool returned = !saved.empty() && SameBits(sounds[index], Render(candidate, host, bank, saved, Run{}));
                there += same ? 1 : 0;
                back += returned ? 1 : 0;
                if (!same || !returned) wrong += " " + std::to_string(presets[index].first);
            }
            const bool crowd = SameBits(Render(candidate, host, bank, crowded, Run{}), Render(*old, host, bank, crowded, Run{}));
            const int crowd_edits = PresetsIn(Resaved(*old, host, bank, crowded)).main_edits;
            Report(there == count_of && back == count_of && crowd && crowd_edits == 180,
                   "NP in %s: %d/%d of the new presets open and sound as here, to the bit, and saved there come back with that sound (%d); with every preset edited, too "
                   "(%d, its %d edits kept there)%s%s",
                   old->name.c_str(), there, count_of, back, crowd, crowd_edits, wrong.empty() ? "" : " - not:", wrong.c_str());

            // R-46: that build at work with the four. On Windows by its own window, in Expert Wide, where 0.4.5 to 0.7 have the keys A and B, the
            // panel Macros and its page Morph; elsewhere the project as it opens.
            int heard = 0;
#if defined(_WIN32)
            int turned = 0, returned = 0, drawn = 0;
            MorphWindow window;
            UseBankFile(bank);
            if (window.Open(old->module, host, fours.front().state, 1)) {
                float silence[64] = {}, left[64], right[64];
                const auto pass_on = [&] {          // the host hands what it was told to the processor, in a block
                    Changes changes;
                    for (const auto& one : window.handler.told) changes.Add(one.first, one.second);
                    window.plugin.Play(silence, silence, left, right, 64, &changes);
                    window.handler.Forget();
                };
                const auto open = [&](const Four& four) {
                    window.plugin.RecallState(four.state);
                    window.handler.Forget();
                    pass_on();
                    Pump(60);
                };
                const auto sounds_as = [&](std::size_t preset) { return SameBits(Render(*old, host, bank, window.plugin.State(), Run{}), sounds[preset]); };
                const auto after = [&](const char* record, std::size_t bytes) {     // the four bytes there: AB01's side, MR01's position
                    const auto state = window.plugin.State();
                    const auto at = std::search(state.begin(), state.end(), record, record + 4);
                    return at != state.end() ? TakeNumber(state.data() + (at - state.begin()) + bytes) : 99u;
                };
                for (const Four& four : fours) {
                    open(four);
                    heard += sounds_as(four.of[0]) ? 1 : 0;
                    ClickAt(window.child, 540, 31);
                    pass_on();
                    turned += after("AB01", 4) == 1 && sounds_as(four.of[1]) ? 1 : 0;
                    ClickAt(window.child, 500, 31);
                    pass_on();
                    returned += after("AB01", 4) == 0 && sounds_as(four.of[0]) ? 1 : 0;
                }
                ClickAt(window.child, 940, 31);
                Pump(80);
                ClickAt(window.child, 798, 72);
                Pump(80);
                std::uint32_t at_b = 0;
                const float whole_way = 1.0f;
                std::memcpy(&at_b, &whole_way, 4);
                for (const Four& four : fours) {
                    open(four);
                    DragFrom(window.child, 480, 197, 1090, 197);
                    pass_on();
                    Pump(60);
                    pass_on();
                    drawn += after("MR01", 4) == at_b && sounds_as(four.of[3]) ? 1 : 0;
                }
            }
            window.Close();
            Report(heard == 4 && turned == 4 && returned == 4 && drawn == 4,
                   "NP/R-46 in %s, four new presets in one project, one number for all: as it opens the one that plays (%d/4), its key B the other side's (%d/4), A the first again "
                   "(%d/4), Morph drawn to its end the one there (%d/4), to the bit", old->name.c_str(), heard, turned, returned, drawn);
#else
            for (const Four& four : fours) heard += SameBits(Render(*old, host, bank, four.state, Run{}), sounds[four.of[0]]) ? 1 : 0;
            Report(heard == 4, "NP/R-46 in %s, four new presets in one project, one number for all: the one that plays is heard, to the bit (%d/4)", old->name.c_str(), heard);
#endif

            // Patch, the host's: its description, each of its steps, and its text. Four of the texts are the list's of 0.8: Blank is 128, not 82, and
            // Loop Sampling 1 .. 3, once 88 .. 90, are called by their names alone. What the earlier build calls a step is read as that step.
            Instance mine, theirs;
            int steps = 0, texts = 0, of_the_list = 0, read = 0;
            Steinberg_Vst_ParameterInfo my_info = {}, their_info = {};
            if (MakeWith(candidate, host, mine, bank) && MakeWith(*old, host, theirs, bank)) {
                mine.controller->lpVtbl->getParameterInfo(mine.controller, 0, &my_info);
                theirs.controller->lpVtbl->getParameterInfo(theirs.controller, 0, &their_info);
                for (int step = 0; step < 180; ++step) {
                    const double value = step / 179.0;
                    Steinberg_Vst_String128 my_text = {}, their_text = {};
                    mine.controller->lpVtbl->getParamStringByValue(mine.controller, 0, value, my_text);
                    theirs.controller->lpVtbl->getParamStringByValue(theirs.controller, 0, value, their_text);
                    const std::string here = Narrow(my_text), there = Narrow(their_text), name = there.substr(there.find(' ') + 1);
                    const bool blank = step == 81, left_out = step >= 87 && step <= 89;
                    if (blank) of_the_list += there == "82 Blank" && here == "128 Blank" ? 1 : 0;
                    else if (left_out) of_the_list += there == std::to_string(step + 1) + " Loop Sampling " + std::to_string(step - 86) && here == name ? 1 : 0;
                    else texts += here == there ? 1 : 0;
                    double typed = -1.0;
                    read += mine.controller->lpVtbl->getParamValueByString(mine.controller, 0, their_text, &typed) == Steinberg_kResultOk && typed == value ? 1 : 0;
                    steps += mine.controller->lpVtbl->normalizedParamToPlain(mine.controller, 0, value) == theirs.controller->lpVtbl->normalizedParamToPlain(theirs.controller, 0, value)
                        && mine.controller->lpVtbl->plainParamToNormalized(mine.controller, 0, step) == theirs.controller->lpVtbl->plainParamToNormalized(theirs.controller, 0, step) ? 1 : 0;
                }
            }
            if (mine.component != nullptr) mine.Free();
            if (theirs.component != nullptr) theirs.Free();
            const bool described = my_info.id == their_info.id && my_info.stepCount == their_info.stepCount && my_info.flags == their_info.flags
                && Narrow(my_info.title) == Narrow(their_info.title) && my_info.defaultNormalizedValue == their_info.defaultNormalizedValue;
            Report(described && steps == 180 && texts == 176 && of_the_list == 4 && read == 180,
                   "NP Patch as %s has it: the same description (%d), %d/180 steps and %d/176 texts; the other four as the list has them now: 128 Blank, Loop Sampling 1 .. 3 without a number (%d/4); "
                   "what it calls a step is that step here (%d/180)", old->name.c_str(), described, steps, texts, of_the_list, read);

            // Those four in what the earlier build saved and played: a project with each of them, and a lane of Patch through them all.
            int kept = 0, heard_as_there = 0;
            for (const int place : {81, 87, 88, 89}) {
                const auto project = Resaved(*old, host, bank, StateBytes(NumberOf(place), false, 0));
                kept += !project.empty() && Resaved(candidate, host, bank, project) == project ? 1 : 0;
                heard_as_there += !project.empty() && SameBits(Render(*old, host, bank, project, Run{}), Render(candidate, host, bank, project, Run{})) ? 1 : 0;
            }
            Run lane;
            lane.seconds = 5.0;
            lane.events = {{0, 81}, {48000, 87}, {96000, 88}, {144000, 89}, {192000, 81}};
            const auto lane_there = Render(*old, host, bank, from_511, lane);
            const bool lane_as_there = Peak(lane_there) > 0.001 && SameBits(lane_there, Render(candidate, host, bank, from_511, lane)) && !SameBits(lane_there, Render(candidate, host, bank, from_511, Run{}));
            Report(kept == 4 && heard_as_there == 4 && lane_as_there,
                   "NP Blank and Loop Sampling 1 .. 3 of %s: a project with each opens and is saved here byte for byte (%d/4) and sounds as there, to the bit (%d/4); so does a lane of Patch through all "
                   "four (%d)", old->name.c_str(), kept, heard_as_there, lane_as_there);
        }
    }

    // ---- S03, S04: Patch automation across user slots -----------------------------------------------------------------
    Run automation;
    automation.seconds = 4.0;
    automation.events = {{0, kFactoryPlaces + 0}, {48000, kFactoryPlaces + 6}, {96000, kFactoryPlaces + 14}, {144000, kFactoryPlaces + 0}};
    const auto start_u1 = StateBytes(1001, false, 0);
    const auto by_old = Render(v060, host, bank, start_u1, automation);
    const auto with_bank = Render(candidate, host, bank, start_u1, automation);
    const auto without_bank = Render(candidate, host, empty, start_u1, automation);
    const auto apart = Compare(by_old, without_bank);
    Report(SameBits(by_old, with_bank) && apart.samples > 0,
           "S03/S04 Patch automated U1 > U7 > U15 > U1: with a copy of the bank the bits of 0.6.0 (%d); without it the slots "
           "the project does not carry sound otherwise (%zu samples differ) - the documented limit",
           SameBits(by_old, with_bank), apart.samples);

    // ---- U01: a new instance, as a host makes one (no view state): the parameters, the state and the sound of 0.6.0's ------
    {
        struct Fresh {
            std::vector<double> values;
            std::vector<unsigned char> state;
            Stereo sound;
        };
        const auto fresh_of = [&](Build& build) {
            Fresh fresh;
            Instance plugin;
            UseBankFile(empty);
            if (plugin.Make(build.module, host, nullptr, true)) {
                for (Steinberg_Vst_ParamID id = 0; id < 12; ++id) {
                    fresh.values.push_back(plugin.controller->lpVtbl->getParamNormalized(plugin.controller, id));
                }
                fresh.state = plugin.State();
                if (plugin.Start(48000.0, 512)) {
                    fresh.sound = Through(plugin, TestSound(48000.0, 3.0), {512}, {}, false);
                    plugin.Stop();
                }
            }
            if (plugin.component != nullptr) plugin.Free();
            return fresh;
        };
        const Fresh by_candidate = fresh_of(candidate), by_060 = fresh_of(v060);
        const bool same_values = by_candidate.values.size() == 12 && by_candidate.values == by_060.values;
        const bool same_state = !by_candidate.state.empty() && by_candidate.state == by_060.state;
        Report(same_values && same_state && SameBits(by_candidate.sound, by_060.sound),
               "U01 a new instance as 0.6.0's: the 12 parameters 0.6.0 has - patch, LEVEL, bypass, the controls, Expression - the same (%d), "
               "the same state bytes (%d), 3 s of the test sound the same bits (%d)",
               same_values, same_state, SameBits(by_candidate.sound, by_060.sound));
    }

    // ---- S04: the project as the candidate saves it keeps U1, active when saved; U7 and U15, not edited in it, come from
    // the computer's bank - with that bank, without one, and with one whose U7 and U15 are other patches ----------------
    {
        const auto saved_u1 = Resaved(candidate, host, bank, start_u1);
        std::vector<std::pair<int, ud::Patch>> carried;
        EditedIn(saved_u1, &carried);
        const bool keeps_u1 = carried.size() == 1 && carried[0].first == 1001
            && PatchBytes(carried[0].second) == PatchBytes(ud::kPedalPatches.patch[PlaceOfName("511")]);
        const std::string other_folder = folder + kSeparator + "other";
        MakeFolder(other_folder);
        const std::string other_bank = other_folder + kSeparator + "user.bank";
        auto other_bytes = BankBytes();
        for (const auto& slot : {std::make_pair(6, "611"), std::make_pair(14, "222")}) {
            const auto patch = PatchBytes(ud::kPedalPatches.patch[PlaceOfName(slot.second)]);
            std::memcpy(other_bytes.data() + 16 + static_cast<std::size_t>(slot.first) * 500 + 100, patch.data(), patch.size());
        }
        PutFile(other_bank, other_bytes);
        const auto with_own = Render(candidate, host, bank, saved_u1, automation);
        const auto with_other = Render(candidate, host, other_bank, saved_u1, automation);
        const auto with_none = Render(candidate, host, empty, saved_u1, automation);
        const auto first_second = [](const Stereo& one, const Stereo& other) {
            if (one.size() < 48000 || other.size() < 48000) return false;
            for (std::size_t at = 0; at < 48000; ++at) {
                if (one.left[at] != other.left[at] || one.right[at] != other.right[at]) return false;
            }
            return true;
        };
        const bool u1_from_project = first_second(with_own, with_other) && first_second(with_own, with_none) && Peak(with_none) > 0.0001;
        const bool rest_from_bank = Compare(with_own, with_other).samples > 0 && Compare(with_own, with_none).samples > 0;
        Report(keeps_u1 && u1_from_project && rest_from_bank && FileBytes(other_bank) == other_bytes,
               "S04 saved by the candidate with U1 active, Patch automated U1 > U7 > U15 > U1: the project keeps U1 (%d) and its first "
               "second plays the same with the bank, with another whose U7 and U15 are other patches, and without one (%d); U7 and U15 "
               "come from the computer's bank - the other bank and none sound otherwise (%d); no bank written",
               keeps_u1, u1_from_project, rest_from_bank);
    }

    // ---- R03: 0.6.0 updated to the candidate and back again, in one profile -------------------------------------------
    // The project 0.6.0 saved is opened by the candidate, which saves its edited 011 to U2 by its window as a user does;
    // 0.6.0 put back reads that bank and the candidate's project; the candidate, updated again, reads what 0.6.0 left.
    {
        const std::string profile = folder + kSeparator + "r03";
        MakeFolder(profile);
        const std::string r03_bank = profile + kSeparator + "user.bank", original = profile + kSeparator + "original.bank";
        for (const char* tail : {"", ".bak", ".new", ".lock", ".favorites"}) std::remove((r03_bank + tail).c_str());
        PutFile(r03_bank, BankBytes());
        PutFile(original, BankBytes());
        const auto project = StateBytes(11, false, -35, controls, {{11, edited}});
        const auto by_060 = Resaved(v060, host, r03_bank, project);
        const auto sound_060 = Render(v060, host, r03_bank, by_060, Run{});
        bool opened = false, shown = false;
        std::vector<unsigned char> by_candidate;
        {
            std::unique_ptr<WindowDriver> driver = MakeWindowDriver();
            Instance plugin;
            if (driver != nullptr && driver->Ready() && MakeWith(candidate, host, plugin, r03_bank) && plugin.RecallState(by_060)) {
                opened = !by_060.empty() && plugin.State() == by_060;
                Steinberg_IPlugView* view = OpenIn(*driver, plugin, 0);
                shown = view != nullptr;
                if (shown) {
                    SaveByList(*driver, view, 0, 1, "R03 Update");
                    CloseView(*driver, view);
                }
                by_candidate = plugin.State();
            }
            if (plugin.component != nullptr) plugin.Free();
        }
        const auto updated_bank = FileBytes(r03_bank);
        const BankSlot u2 = SlotOf(r03_bank, 1);
        const bool written = u2.read && u2.used && u2.name == u"R03 Update" && u2.patch == PatchBytes(edited);
        bool others_kept = true;
        for (int slot = 0; slot < 90; ++slot) {
            if (slot == 1) continue;
            const BankSlot now = SlotOf(r03_bank, slot), was = SlotOf(original, slot);
            others_kept = others_kept && now.read && now.used == was.used && now.name == was.name && now.patch == was.patch
                && now.tempo == was.tempo;
        }
        Report(opened && shown && written && others_kept,
               "R03 updated from 0.6.0: the candidate opens 0.6.0's project with the same state bytes (%d) and saves its edited 011 "
               "to U2 by its window (%d): the bank's U2 holds it as \"R03 Update\" (%d), the other 89 slots as 0.6.0's bank had them (%d)",
               opened, shown, written, others_kept);

        // Rolled back: 0.6.0 again, in the same profile.
        const int u2_place = kFactoryPlaces + 1;
        const auto read_u2 = [&](Build& build, bool& named, bool& same_patch) {
            Instance plugin;
            named = same_patch = false;
            if (MakeWith(build, host, plugin, r03_bank) && plugin.Recall(u2_place)) {
                std::vector<std::pair<int, ud::Patch>> patches;
                EditedIn(plugin.State(), &patches);
                named = PatchLabel(plugin, u2_place) == "U2 R03 Update" && PatchLabel(plugin, kFactoryPlaces) == "U1 Bank U1";
                same_patch = patches.size() == 1 && patches[0].first == 1002 && PatchBytes(patches[0].second) == PatchBytes(edited);
            }
            if (plugin.component != nullptr) plugin.Free();
        };
        bool old_named = false, old_patch = false;
        read_u2(v060, old_named, old_patch);
        const auto u2_project = StateBytes(1002, false, 0);
        const bool u2_same = SameBits(Render(v060, host, r03_bank, u2_project, Run{}), Render(candidate, host, r03_bank, u2_project, Run{}));
        const bool project_back = !by_candidate.empty() && Resaved(v060, host, r03_bank, by_candidate) == by_candidate
            && SameBits(Render(v060, host, r03_bank, by_candidate, Run{}), Render(candidate, host, r03_bank, by_candidate, Run{}));
        const bool own_again = SameBits(sound_060, Render(v060, host, r03_bank, by_060, Run{}));
        const bool nothing_written = FileBytes(r03_bank) == updated_bank;
        Report(old_named && old_patch && u2_same && project_back && own_again && nothing_written,
               "R03 rolled back to 0.6.0 in the same profile: U2 and U1 read with their names (%d), U2's patch (%d), U2 plays the "
               "candidate's bits (%d); the candidate's project reopens unchanged and plays the same (%d); 0.6.0's own project plays "
               "as before (%d); reading wrote nothing to the bank (%d)",
               old_named, old_patch, u2_same, project_back, own_again, nothing_written);

        // Updated again: the candidate reads the bank as 0.6.0 left it.
        bool new_named = false, new_patch = false;
        read_u2(candidate, new_named, new_patch);
        Report(new_named && new_patch && FileBytes(r03_bank) == updated_bank,
               "R03 updated again: the candidate reads U2 and U1 with their names (%d) and U2's patch (%d), and writes nothing (%d)",
               new_named, new_patch, FileBytes(r03_bank) == updated_bank);
    }

    // ---- A01: other sample rates; A02: block sizes, in place, bypass, offline ------------------------------------------
    int rates_same = 0;
    for (const char* number : {"011", "431"}) {
        for (const double rate : {44100.0, 88200.0, 96000.0, 192000.0}) {
            Run run;
            run.rate = rate;
            run.seconds = 2.0;
            const auto state = StateBytes(std::atoi(number), false, 0);
            rates_same += SameBits(Render(v060, host, bank, state, run), Render(candidate, host, bank, state, run)) ? 1 : 0;
        }
    }
    Report(rates_same == 8, "A01 patches 011 and 431 at 44.1, 88.2, 96 and 192 kHz: the bits of 0.6.0 in %d/8", rates_same);

    const auto p611 = StateBytes(611, false, 0);
    std::vector<Run> ways;
    for (const int block : {1, 64, 127, 512, 2048}) {
        Run run;
        run.seconds = block == 1 ? 1.0 : 2.0;
        run.blocks = {block};
        ways.push_back(run);
    }
    Run in_place;
    in_place.in_place = true;
    ways.push_back(in_place);
    Run bypass;
    bypass.events = {{24000, -1, 1}, {72000, -1, 0}};
    ways.push_back(bypass);
    Run offline;
    offline.offline = true;
    ways.push_back(offline);
    int ways_same = 0;
    for (const Run& run : ways) {
        ways_same += SameBits(Render(v060, host, bank, p611, run), Render(candidate, host, bank, p611, run)) ? 1 : 0;
    }
    Report(ways_same == static_cast<int>(ways.size()),
           "A02 patch 611 in blocks of 1, 64, 127, 512 and 2048, in place, bypassed on and off while playing, offline: "
           "the bits of 0.6.0 in %d/%zu", ways_same, ways.size());

    // ---- A04: processor time, five alternating passes - on Windows: shared Linux and macOS runners are not quiet enough -
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    std::vector<double> new_sound, old_sound, new_quiet, old_quiet;
    for (int pass = 0; pass < 5; ++pass) {
        const auto by_candidate = Load(candidate, host, bank, p611);
        const auto by_060 = Load(v060, host, bank, p611);
        new_sound.push_back(by_candidate.first);
        new_quiet.push_back(by_candidate.second);
        old_sound.push_back(by_060.first);
        old_quiet.push_back(by_060.second);
    }
    const double sound_ratio = Median(new_sound) / Median(old_sound), quiet_ratio = Median(new_quiet) / Median(old_quiet);
    Report(sound_ratio <= 1.10 && quiet_ratio <= 1.10,
           "A04 patch 611, 48 kHz, blocks of 512, medians of 5 alternating passes: sound %.2f %% of a core (0.6.0 %.2f %%, x%.3f), "
           "silence %.2f %% (0.6.0 %.2f %%, x%.3f)",
           100.0 * Median(new_sound), 100.0 * Median(old_sound), sound_ratio, 100.0 * Median(new_quiet), 100.0 * Median(old_quiet),
           quiet_ratio);
#endif

    for (Build* build : builds) {
        Report(build->module.objects_alive == nullptr || build->module.objects_alive() == 0, "%s holds nothing at the end",
               build->name.c_str());
        build->module.Unload();
    }
    std::printf("%d checks passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
