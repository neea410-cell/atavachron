// Cross-version checks for 0.6.1, on Windows: the release candidate side by side with published builds in one host.
//
//   compat_check <candidate> <0.6.0> <0.4.5> <folder>
//
// S: projects saved by 0.4.5 and 0.6.0 reopen in the candidate - the same state bytes, the same bits of sound - and a
//    project saved by the candidate reopens in 0.6.0; the view states travel both ways; Patch automation across user
//    slots plays the same bits with the same bank (and, as documented, not without it).
// A: the candidate plays the bits of 0.6.0 at every sample rate, block size, in place, bypassed and offline, and takes
//    no more than 110 % of its processor time.
//
// The checks' machinery (instances, test sound, rendering, comparison) is vst3_check's own.
#define main vst3_check_main
#include "vst3_check.cpp"
#undef main

#include <algorithm>

namespace {

std::wstring WidePath(const std::string& path) { return std::wstring(path.begin(), path.end()); }

struct Build {
    const char* name;
    Module module;
};

/// A user bank as 0.6.0 writes it (UDUB 2, 90 slots of 500 bytes): U1 = 511, U7 = 431, U15 = 923, each named.
std::vector<unsigned char> BankBytes() {
    std::vector<unsigned char> bank(16 + 90 * 500, 0);
    const auto put = [&](std::size_t at, std::uint32_t number) {
        for (int byte = 0; byte < 4; ++byte) bank[at + byte] = static_cast<unsigned char>(number >> (8 * byte));
    };
    std::memcpy(bank.data(), "UDUB", 4);
    put(4, 2);
    put(8, 90);
    put(12, 500);
    const struct { int slot; const char* name; const char* patch; } slots[] = {
        {0, "Bank U1", "511"}, {6, "Bank U7", "431"}, {14, "Bank U15", "923"}};
    for (const auto& slot : slots) {
        const std::size_t at = 16 + static_cast<std::size_t>(slot.slot) * 500;
        put(at, 1);
        for (std::size_t sign = 0; slot.name[sign] != '\0'; ++sign) bank[at + 4 + 2 * sign] = static_cast<unsigned char>(slot.name[sign]);
        const auto patch = PatchBytes(ud::kPedalPatches.patch[PlaceOfName(slot.patch)]);
        std::memcpy(bank.data() + at + 100, patch.data(), patch.size());
        const float bpm = 120.0f;
        std::uint32_t bits = 0;
        std::memcpy(&bits, &bpm, 4);
        put(at + 472, bits);
    }
    return bank;
}

bool MakeWith(Build& build, HostContext& host, Instance& plugin, const std::string& bank) {
    SetEnvironmentVariableA("MULTITAP_USER_BANK", bank.c_str());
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
        LARGE_INTEGER frequency = {};
        QueryPerformanceFrequency(&frequency);
        const auto play = [&](const Stereo& in) {
            LARGE_INTEGER start = {}, end = {};
            QueryPerformanceCounter(&start);
            for (std::size_t at = 0; at + kBlock <= in.size(); at += kBlock) {
                plugin.Play(in.left.data() + at, in.right.data() + at, left.data(), right.data(), kBlock);
            }
            QueryPerformanceCounter(&end);
            return static_cast<double>(end.QuadPart - start.QuadPart) / static_cast<double>(frequency.QuadPart) / 60.0;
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
    if (count != 5) {
        std::printf("compat_check <candidate> <0.6.0> <0.4.5> <folder>\n");
        return 2;
    }
    const std::string folder = arguments[4];
    CreateDirectoryA(folder.c_str(), nullptr);
    const std::string bank_folder = folder + "\\bank", empty_folder = folder + "\\empty";
    CreateDirectoryA(bank_folder.c_str(), nullptr);
    CreateDirectoryA(empty_folder.c_str(), nullptr);
    const std::string bank = bank_folder + "\\user.bank", empty = empty_folder + "\\user.bank";
    std::remove(empty.c_str());
    {
        const auto bytes = BankBytes();
        FILE* file = std::fopen(bank.c_str(), "wb");
        if (file == nullptr || std::fwrite(bytes.data(), 1, bytes.size(), file) != bytes.size()) return 3;
        std::fclose(file);
    }
    const auto bank_bytes = FileBytes(bank);

    Build candidate{"candidate", {}}, v060{"0.6.0", {}}, v045{"0.4.5", {}};
    for (Build* build : {&candidate, &v060, &v045}) {
        const std::string path = arguments[build == &candidate ? 1 : build == &v060 ? 2 : 3];
        Report(build->module.Load(WidePath(path)), "%s is loaded: %s", build->name, path.c_str());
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
    for (Build* old : {&v060, &v045}) {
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
                   "S01 projects saved by 0.4.5: %d/%d reopen with the same state bytes, %d/%d play the bits 0.4.5 played%s",
                   reopened, all, same_sound, all, differing.c_str());
        }
    }
    Report(FileBytes(bank) == bank_bytes && GetFileAttributesA(empty.c_str()) == INVALID_FILE_ATTRIBUTES,
           "S01/S02 opening projects writes no bank: the shared bank is byte for byte as it was, the missing one stays missing");

    // ---- S05, U02: the view states, both ways ----------------------------------------------------------------------------
    int views_kept = 0, views_back = 0;
    for (unsigned mode = 0; mode < 5; ++mode) {
        auto view = ViewStateBytes(mode);
        const float zoom = 1.25f;
        const std::size_t zoom_at[] = {8, 16, 32, 36, 52};
        std::memcpy(view.data() + zoom_at[mode], &zoom, 4);
        view[20] = 0;                               // tooltips off
        view[56] = static_cast<unsigned char>(mode % 3);       // the palette
        const auto by_old = ResavedView(v060, host, view);
        const auto by_new = ResavedView(candidate, host, by_old);
        views_kept += !by_old.empty() && by_new == by_old ? 1 : 0;
        views_back += ResavedView(v060, host, by_new) == by_new ? 1 : 0;
    }
    Report(views_kept == 5 && views_back == 5,
           "S05/U02 the view state of each layout (size 125 %%, tips off, three palettes): from 0.6.0 kept %d/5, back to 0.6.0 %d/5",
           views_kept, views_back);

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

    // ---- A04: processor time, five alternating passes ------------------------------------------------------------------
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

    for (Build* build : {&candidate, &v060, &v045}) {
        Report(build->module.objects_alive == nullptr || build->module.objects_alive() == 0, "%s holds nothing at the end", build->name);
        build->module.Unload();
    }
    std::printf("%d checks passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
