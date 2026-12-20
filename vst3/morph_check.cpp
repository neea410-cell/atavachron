// Morph (0.7) against 0.6.1, on Windows: what Morph costs and that standing still it changes nothing.
//
//   morph_check <candidate> <0.6.1> <folder> [<folder with vst3_check's morph-D01.state ... morph-D12.state>]
//
// M09: patch 611 at 48 kHz in blocks of 512, medians of 5 alternating passes of 60 s. Without Morph's ends, with its
//      ends and Morph standing still, and with a lane that does not move: no more than x1.03 of 0.6.1's processor time
//      and 0.6.1's bits. Morph moving all the time (A to B and back every 8 s): no more than x2.2 of the candidate
//      standing still and under 3 % of a core. After it stops, the cost is that of standing still again.
//
// The checks' machinery (instances, test sound, comparison, Morph's state) is vst3_check's own.
#define main vst3_check_main
#include "vst3_check.cpp"
#undef main

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

std::wstring WidePath(const std::string& path) { return std::wstring(path.begin(), path.end()); }

struct Build {
    const char* name;
    Module module;
};

double Median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

/// Morph's lane: its value at a frame, and the frames where the drawn line turns (a host sends a point there).
struct Lane {
    bool drawn = false;
    std::function<double(std::size_t)> value;
    std::vector<std::size_t> corners;
};

struct Measured {
    double sound = -1.0;                            // seconds of processor time per second of sound, all of it ...
    double after = -1.0;                            // ... and from `after_frame` on
    double slowest = 0.0;                           // the slowest block, as a share of its own time
    Stereo out;
};

/// Plays 60 s of test sound with `state` and `lane` through `build`, timing each block.
Measured Measure(Build& build, HostContext& host, const std::vector<unsigned char>& state, const Lane& lane,
                 std::size_t after_frame = 0) {
    constexpr int kBlock = 512;
    constexpr double kRate = 48000.0;
    Instance plugin;
    Measured measured;
    if (!plugin.Make(build.module, host, nullptr) || !plugin.RecallState(state) || !plugin.Start(kRate, kBlock)) {
        if (plugin.component != nullptr) plugin.Free();
        return measured;
    }
    const Stereo sound = TestSound(kRate, 60.0);
    measured.out.Resize(sound.size());
    LARGE_INTEGER frequency = {};
    QueryPerformanceFrequency(&frequency);
    const double tick = 1.0 / static_cast<double>(frequency.QuadPart);
    double all = 0.0, late = 0.0;
    std::size_t late_frames = 0;
    for (std::size_t at = 0; at + kBlock <= sound.size(); at += kBlock) {
        Changes changes;
        if (lane.drawn) {
            std::vector<std::pair<Steinberg_int32, double>> points = {{0, lane.value(at)}};
            for (const std::size_t corner : lane.corners) {
                if (corner > at && corner < at + kBlock - 1) {
                    points.push_back({static_cast<Steinberg_int32>(corner - at), lane.value(corner)});
                }
            }
            points.push_back({kBlock - 1, lane.value(at + kBlock - 1)});
            changes.Line(kExpressionParameter + 1, points);
        }
        LARGE_INTEGER start = {}, end = {};
        QueryPerformanceCounter(&start);
        plugin.Play(sound.left.data() + at, sound.right.data() + at, measured.out.left.data() + at, measured.out.right.data() + at,
                    kBlock, lane.drawn ? &changes : nullptr);
        QueryPerformanceCounter(&end);
        const double seconds = static_cast<double>(end.QuadPart - start.QuadPart) * tick;
        all += seconds;
        if (at >= after_frame) {
            late += seconds;
            late_frames += kBlock;
        }
        measured.slowest = std::max(measured.slowest, seconds / (kBlock / kRate));
    }
    measured.sound = all / 60.0;
    measured.after = late_frames > 0 ? late / (static_cast<double>(late_frames) / kRate) : -1.0;
    plugin.Stop();
    plugin.Free();
    return measured;
}

bool SameBits(const Stereo& one, const Stereo& other) {
    return one.size() > 0 && one.size() == other.size() && Compare(one, other).samples == 0 && Peak(one) > 0.0001;
}

}  // namespace

int main(int count, char** arguments) {
    if (count != 4 && count != 5) {
        std::printf("morph_check <candidate> <0.6.1> <folder> [<folder with morph-D01.state ...>]\n");
        return 2;
    }
    const std::string folder = arguments[3];
    CreateDirectoryA(folder.c_str(), nullptr);
    const std::string bank = folder + "\\user.bank";
    std::remove(bank.c_str());
    SetEnvironmentVariableA("MULTITAP_USER_BANK", bank.c_str());

    Build candidate{"candidate", {}}, v061{"0.6.1", {}};
    for (Build* build : {&candidate, &v061}) {
        const std::string path = arguments[build == &candidate ? 1 : 2];
        Report(build->module.Load(WidePath(path)), "%s is loaded: %s", build->name, path.c_str());
    }
    if (checks_failed) return 1;
    HostContext host;

    // Patch 611; A as the list has it, B the same edited (as vst3_check's CheckMorph).
    const ud::Patch a = ud::kPedalPatches.patch[PlaceOfName("611")];
    ud::Patch b = a;
    for (ud::BandParams& band : b.band) {
        band.time_ms *= 0.5f;
        band.feedback *= 0.5f;
        band.depth *= 0.5f;
        band.pan = -band.pan;
    }
    b.effect_level *= 0.8f;
    const auto without_ends = StateBytes(611, false, 0);
    const auto with_ends = MorphStateBytes(611, a, b, 0.0f);
    constexpr std::uint32_t kToMorph = 1u << 8;     // EX01: Expression moves Morph (0.7)
    const auto by_expression = MorphStateBytes(611, a, b, 0.5f, 1, {0, 0, 0, 0}, 0.5f, kToMorph);

    Lane none;
    Lane flat;
    flat.drawn = true;
    flat.value = [](std::size_t) { return 0.0; };
    // A to B in 4 s and back in 4 s, over and over.
    constexpr std::size_t kLeg = 4 * 48000;
    Lane moving;
    moving.drawn = true;
    moving.value = [](std::size_t frame) {
        const std::size_t into = frame % (2 * kLeg);
        return into < kLeg ? static_cast<double>(into) / kLeg : static_cast<double>(2 * kLeg - into) / kLeg;
    };
    for (std::size_t corner = kLeg; corner < 61 * 48000; corner += kLeg) moving.corners.push_back(corner);
    // The same for 16 s, then standing at B.
    constexpr std::size_t kStops = 16 * 48000 + kLeg;
    Lane stopping = moving;
    stopping.value = [moving_value = moving.value](std::size_t frame) { return frame < kStops ? moving_value(frame) : 1.0; };
    stopping.corners.erase(std::remove_if(stopping.corners.begin(), stopping.corners.end(), [](std::size_t c) { return c > kStops; }),
                           stopping.corners.end());
    // At B from the first block on: the blend holds the sound, and nothing moves.
    Lane at_b;
    at_b.drawn = true;
    at_b.value = [](std::size_t) { return 1.0; };

    // One core, high priority: the passes alternate builds on the same core, so a move between cores does not show
    // as a difference of a few per cent.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(1) << 1);
    struct Way {
        const char* name;
        const std::vector<unsigned char>* state;
        const Lane* lane;
    };
    const Way still[] = {
        {"without ends", &without_ends, &none},
        {"with ends, Morph standing still", &with_ends, &none},
        {"with ends and a lane that does not move", &with_ends, &flat},
        {"Expression -> Morph, the pedal standing still", &by_expression, &none},
    };
    constexpr int kStill = 4;
    std::vector<double> new_load[kStill], old_load[kStill], move_load, stop_load, stop_after, still_after;
    double slowest_moving = 0.0;
    bool same[kStill] = {true, true, true, true};
    bool finite = true;
    for (int pass = 0; pass < 5; ++pass) {
        for (int way = 0; way < kStill; ++way) {
            const Measured by_new = Measure(candidate, host, *still[way].state, *still[way].lane);
            const Measured by_old = Measure(v061, host, *still[way].state, *still[way].lane);
            new_load[way].push_back(by_new.sound);
            old_load[way].push_back(by_old.sound);
            if (pass == 0) same[way] = SameBits(by_new.out, by_old.out);
        }
        const Measured moved = Measure(candidate, host, with_ends, moving);
        move_load.push_back(moved.sound);
        slowest_moving = std::max(slowest_moving, moved.slowest);
        finite = finite && AllNumbers(moved.out);
        const Measured stopped = Measure(candidate, host, with_ends, stopping, kStops + 48000);
        stop_load.push_back(stopped.sound);
        stop_after.push_back(stopped.after);
        const Measured standing = Measure(candidate, host, with_ends, at_b, kStops + 48000);
        still_after.push_back(standing.after);
    }
    for (int way = 0; way < kStill; ++way) {
        const double ratio = Median(new_load[way]) / Median(old_load[way]);
        Report(ratio <= 1.03 && same[way],
               "M09 %s: %.3f %% of a core (0.6.1 %.3f %%, x%.3f, at most x1.03); the bits of 0.6.1 (%d)",
               still[way].name, 100.0 * Median(new_load[way]), 100.0 * Median(old_load[way]), ratio, same[way]);
    }
    const double standing = Median(new_load[1]);
    const double moving_ratio = Median(move_load) / standing;
    Report(moving_ratio <= 2.2 && Median(move_load) < 0.03 && finite,
           "M09 Morph moving all the time (A to B and back every 8 s): %.3f %% of a core, x%.2f of standing still (at most "
           "x2.2, under 3 %%); the slowest block of 512 took %.1f %% of its time; no NaN or Inf (%d)",
           100.0 * Median(move_load), moving_ratio, 100.0 * slowest_moving, finite);
    const double after_ratio = Median(stop_after) / Median(still_after);
    Report(after_ratio <= 1.03,
           "M09 after Morph stops (moving 20 s, then standing at B): %.3f %% of a core from a second later on, at B from the "
           "start %.3f %% (x%.3f, at most x1.03)",
           100.0 * Median(stop_after), 100.0 * Median(still_after), after_ratio);

    // M03: a project of 0.7 - Morph's ends of a demo (id 3 on both), a sweep of 4 bars, Morph moved to 40 % by its
    // parameter - opens in 0.6.1, which keeps all it knows of it (all but MS01; MR01 says 8 s) and plays its bits.
    {
        Instance mover;
        std::vector<unsigned char> project;
        if (mover.Make(candidate.module, host, nullptr) && mover.RecallState(MorphStateBytes(611, a, b, 0.0f, 5, {0, 0, 3, 3}))) {
            mover.controller->lpVtbl->setParamNormalized(mover.controller, kExpressionParameter + 1, 0.4);
            project = mover.State();
        }
        if (mover.component != nullptr) mover.Free();
        // What 0.6.1 is to keep: the same without MS01's eight bytes.
        std::vector<unsigned char> known = project;
        const unsigned char ms01[4] = {'M', 'S', '0', '1'};
        const auto record = std::search(known.begin(), known.end(), std::begin(ms01), std::end(ms01));
        const unsigned char ab01[4] = {'A', 'B', '0', '1'};
        const auto compare = std::search(known.begin(), known.end(), std::begin(ab01), std::end(ab01));
        bool shaped = record != known.end() && compare != known.end() && compare - known.begin() >= 8;
        if (shaped) {
            const std::size_t length_at = static_cast<std::size_t>(compare - known.begin()) - 8;
            known.erase(record, record + 8);
            const std::uint32_t length = TakeNumber(known.data() + length_at) - 8;
            for (int byte = 0; byte < 4; ++byte) known[length_at + byte] = static_cast<unsigned char>(length >> (8 * byte));
        }
        Instance old;
        std::vector<unsigned char> kept_by_old;
        const bool opened = old.Make(v061.module, host, nullptr) && old.RecallState(project);
        if (opened) kept_by_old = old.State();
        if (old.component != nullptr) old.Free();
        const Stereo music = TestSound(48000.0, 3.0);
        const Stereo by_new = RenderMorph(candidate.module, host, project, music, 48000.0, 512, false, MorphLane{});
        const Stereo by_old = RenderMorph(v061.module, host, project, music, 48000.0, 512, false, MorphLane{});
        Report(shaped && opened && kept_by_old == known && SameBits(by_new, by_old),
               "M03 a project of 0.7 (a demo's ends, a sweep of 4 bars, Morph at 40 %%) in 0.6.1: opens %d, keeps all but MS01 %d, "
               "plays the bits 0.7 plays %d",
               opened, kept_by_old == known, SameBits(by_new, by_old));
    }

    // M13: a project with Expression -> Morph opens in 0.6.1, which keeps it without the switch (bit 8 of EX01's
    // macros): Expression then has its recipe again.
    {
        const auto switched = MorphStateBytes(611, a, b, 0.3f, 1, {0, 0, 0, 0}, 0.3f, kToMorph | 5u);
        auto expected = switched;
        expected[expected.size() - 3] = 0;          // EX01's macros, little end first: bit 8 is the second byte's lowest
        Instance old;
        std::vector<unsigned char> kept_by_old;
        const bool opened = old.Make(v061.module, host, nullptr) && old.RecallState(switched);
        if (opened) kept_by_old = old.State();
        if (old.component != nullptr) old.Free();
        Report(opened && kept_by_old == expected,
               "M13 a project with Expression -> Morph in 0.6.1: opens %d, keeps all of it but the switch %d",
               opened, kept_by_old == expected);
    }

    // The 12 Afterhours demos (the prototype's case), as vst3_check saved them: moving all the time against standing at A.
    if (count == 5) {
        std::string costs;
        double worst = 0.0, worst_core = 0.0;
        int measured = 0;
        for (int demo = 1; demo <= 12; ++demo) {
            char name[32];
            std::snprintf(name, sizeof(name), "\\morph-D%02d.state", demo);
            const auto state = FileBytes(std::string(arguments[4]) + name);
            if (state.empty()) continue;
            std::vector<double> moving_runs, still_runs;
            for (int pass = 0; pass < 3; ++pass) {
                moving_runs.push_back(Measure(candidate, host, state, moving).sound);
                still_runs.push_back(Measure(candidate, host, state, none).sound);
            }
            const double ratio = Median(moving_runs) / Median(still_runs);
            worst = std::max(worst, ratio);
            worst_core = std::max(worst_core, Median(moving_runs));
            char one[48];
            std::snprintf(one, sizeof(one), "%sD%02d x%.2f", measured ? ", " : "", demo, ratio);
            costs += one;
            ++measured;
        }
        Report(measured == 12 && worst <= 2.2 && worst_core < 0.03,
               "M09 the 12 Afterhours demos, Morph moving all the time: at most x%.2f of standing at A and %.3f %% of a core (%s)",
               worst, 100.0 * worst_core, costs.c_str());
    }

    for (Build* build : {&candidate, &v061}) {
        Report(build->module.objects_alive == nullptr || build->module.objects_alive() == 0, "%s holds nothing at the end", build->name);
        build->module.Unload();
    }
    std::printf("%d checks passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
