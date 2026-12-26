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
// G09: Morph drawn between ends on notes of their own, Host sync off and on: the same bits in every size of block and offline, those of
//      0.7 where the notes fit, and at either end those of a project of that end alone.
// G10: the host's tempo jumping or going in a line while the song plays: the bits of 0.7, the echoes a second later where the notes at the
//      new tempo put them, and through the memory's limit the halved note's glide and nothing else.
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
#include <functional>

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

/// A song for G09 and G10. The host's tempo changes only at multiples of kStretch samples, where a block begins whatever its size - 1, 64, 512 or 2048 -, so that
/// the same song can be played in all of them; Morph's lane, if there is one, goes from A to B in a line or stands still.
constexpr std::size_t kStretch = 2048;
struct Song {
    std::function<double(double)> bpm;              // the host's tempo at a second of the song
    MorphLane morph;
    double seconds = 8.0;
};
Song Jumps(std::vector<std::pair<double, double>> tempos, double seconds = 8.0) {     // from each second on, that tempo
    Song song;
    song.seconds = seconds;
    song.bpm = [tempos](double second) {
        double bpm = tempos.front().second;
        for (const auto& one : tempos) bpm = second >= one.first ? one.second : bpm;
        return bpm;
    };
    return song;
}

/// The song through a build given `state`, at 48 kHz: the test sound, or `given`.
Stereo PlaySong(Build& build, HostContext& host, const std::string& bank, const std::vector<unsigned char>& state, const Song& song, int block, bool offline,
                const Stereo* given = nullptr) {
    constexpr double kRate = 48000.0;
    Instance plugin;
    Stereo out;
    if (MakeWith(build, host, plugin, bank) && plugin.RecallState(state) && plugin.Start(kRate, block)) {
        const Stereo in = given != nullptr ? *given : TestSound(kRate, song.seconds);
        out.Resize(in.size());
        std::vector<double> tempo, quarters = {0.0};                    // of each stretch, and where in the song it begins
        for (std::size_t from = 0; from < in.size(); from += kStretch) {
            tempo.push_back(song.bpm(static_cast<double>(from) / kRate));
            quarters.push_back(quarters.back() + static_cast<double>(kStretch) / kRate * tempo.back() / 60.0);
        }
        const std::size_t corners[2] = {static_cast<std::size_t>(song.morph.from * kRate), static_cast<std::size_t>((song.morph.from + song.morph.ramp) * kRate)};
        for (std::size_t at = 0; at < in.size(); at += static_cast<std::size_t>(block)) {
            const int count = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(block), in.size() - at));
            const std::size_t stretch = at / kStretch;
            Steinberg_Vst_ProcessContext context{};
            context.sampleRate = kRate;
            context.projectTimeSamples = static_cast<Steinberg_int64>(at);
            context.tempo = tempo[stretch];
            context.projectTimeMusic = quarters[stretch] + static_cast<double>(at - stretch * kStretch) / kRate * tempo[stretch] / 60.0;
            context.timeSigNumerator = 4;
            context.timeSigDenominator = 4;
            context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying | Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid
                | Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid | Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid;
            Changes changes;
            if (song.morph.kind != MorphLane::Kind::None) {
                std::vector<std::pair<Steinberg_int32, double>> points = {{0, song.morph.At(at, kRate)}};
                for (const std::size_t corner : corners) {
                    if (song.morph.kind == MorphLane::Kind::Line && corner > at && corner + 1 < at + static_cast<std::size_t>(count)) {
                        points.push_back({static_cast<Steinberg_int32>(corner - at), song.morph.At(corner, kRate)});
                    }
                }
                if (count > 1) points.push_back({count - 1, song.morph.At(at + static_cast<std::size_t>(count) - 1, kRate)});
                changes.Line(song.morph.id, points);
            }
            plugin.Play(in.left.data() + at, in.right.data() + at, out.left.data() + at, out.right.data() + at, count, &changes, nullptr, &context, offline);
        }
        plugin.Stop();
    }
    if (plugin.component != nullptr) plugin.Free();
    return out;
}

/// The song in blocks of the sizes given and, for 0, offline in 512: how many of them play the bits of 512 in real time.
int AsIn512(Build& build, HostContext& host, const std::string& bank, const std::vector<unsigned char>& state, const Song& song, const std::vector<int>& blocks) {
    const Stereo by_512 = PlaySong(build, host, bank, state, song, 512, false);
    int same = 0;
    for (const int block : blocks) same += SameBits(by_512, PlaySong(build, host, bank, state, song, block == 0 ? 512 : block, block == 0)) ? 1 : 0;
    return AllNumbers(by_512) ? same : -1;
}

/// A project with Morph's two ends as MorphStateBytes has it, each end with a tempo and notes of its own (NotesBytes), Sync to host as given, the switches of
/// what cannot be mixed at the start (0), the middle (1) or the end (2). What plays till Morph moves is the preset's edit, here A's sound with A's notes.
std::vector<unsigned char> MorphNotesState(int number, const ud::Patch& a, const std::vector<unsigned char>& notes_a, const ud::Patch& b,
                                           const std::vector<unsigned char>& notes_b, bool sync, std::uint32_t switches = 1) {
    const std::vector<unsigned char> with_ends = MorphStateBytes(number, a, b, 0.0f);
    std::vector<unsigned char> bytes = StateBytes(number, false, 0, std::vector<ControlBytes>(8), {{number, a}}, 6, 404, {}, sync, {notes_a});
    bytes.resize(bytes.size() - 8);                                     // its settings, of Sync to host alone: those with the ends in their place
    bytes.insert(bytes.end(), with_ends.begin() + static_cast<std::ptrdiff_t>(StateBytes(number, false, 0).size() - 8), with_ends.end());
    constexpr std::size_t kRecord = 604, kSyncAt = 40, kTempoAt = 416;  // of a record AB01: the sound's Sync to host, its tempo and notes
    const unsigned char mark[4] = {'M', 'R', '0', '1'};
    const auto found = std::search(bytes.begin(), bytes.end(), mark, mark + 4);
    if (bytes.end() - found != static_cast<std::ptrdiff_t>(16 + 2 * kRecord)) return {};
    const std::size_t ends = static_cast<std::size_t>(found - bytes.begin()) + 16;
    const auto put = [&](std::size_t at, std::uint32_t value) {
        for (int byte = 0; byte < 4; ++byte) bytes[at + static_cast<std::size_t>(byte)] = static_cast<unsigned char>(value >> (8 * byte));
    };
    put(ends - 16 - kRecord - 4, sync ? 1u : 0u);                       // the settings' own, before Compare's record
    put(ends - 8, switches);
    for (int end = 0; end < 2; ++end) {
        const std::size_t record = ends + static_cast<std::size_t>(end) * kRecord;
        const auto& notes = end == 0 ? notes_a : notes_b;
        put(record + kSyncAt, sync ? 1u : 0u);
        std::copy(notes.begin(), notes.end(), bytes.begin() + static_cast<std::ptrdiff_t>(record + kTempoAt));
    }
    return bytes;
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
        // Delay Time (C2) as a macro. C2 at the middle: the bits of the build that saved it. C2 at 0.7: the next note, the
        // dotted one (decision 24) - 0.6 and 0.7 left the note where it was. A line alone (011's band 5) on 1/8 at 130:
        // 230.77 ms; at 0.7, 346.15 ms, within a sample.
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
            const double expected = 30000.0 / 130.0 * 1.5;
            for (Build* saver : {&v070, &v060}) {
                const auto middle = Resaved(*saver, host, bank, project_at(0.5f));
                const auto moved = Resaved(*saver, host, bank, project_at(0.7f));
                const bool same_state = !middle.empty() && Resaved(candidate, host, bank, middle) == middle && !moved.empty()
                    && Resaved(candidate, host, bank, moved) == moved;
                const bool middle_bits = SameBits(PlayAt(candidate, host, bank, middle, 120.0, 3.0, false),
                                                  PlayAt(*saver, host, bank, middle, 120.0, 3.0, false));
                const double now_ms = echo_ms(candidate, moved), then_ms = echo_ms(*saver, moved);
                const bool stretched = std::fabs(now_ms - expected) <= 1.0 / 48.0 + 1e-9;
                Report(same_state && middle_bits && stretched,
                       "G08 a project of %s with a line of its own on 1/8 at 130 and Delay Time (C2) as a macro: the same state (%d); C2 at "
                       "the middle, the bits of %s (%d); C2 at 0.7, the echo %.2f ms after a click (%.2f: 1/8 dotted, the author's "
                       "decision 24; %s left it at %.2f)",
                       saver->name.c_str(), same_state, saver->name.c_str(), middle_bits, now_ms, expected, saver->name.c_str(), then_ms);
            }
        }
        Report(FileBytes(bank) == bank_bytes && FileBytes(bank_halved) == halved_bytes && !std::filesystem::exists(empty, made),
               "G08 opening and saving the projects writes no bank: byte for byte as it was, the missing one still missing");
    }

    // ---- G10: the host changes its tempo while the song plays - jumps, and a line of its tempo track -, Host sync on ---------------
    // 0.7 had notes and Host sync, so what it does is the measure: the rhythmic factory patches and patches of the user's, with TAP and
    // SPEED on notes, too, play the bits 0.7 plays of the same notes: no click, no stop that was not there. After a change the
    // echoes are where the notes at the new tempo put them. Through the limit of the memory, where 0.7 cut and 0.8 halves: the halved
    // note is the same note at twice the tempo, so that a jump there plays the bits 0.7 plays with a host jumping to that tempo.
    ud::Patch own_patch = ud::kPedalPatches.patch[PlaceOfName("732")];
    own_patch.band[1].speed = 4.0f;
    own_patch.band[1].depth = 3.0f;
    const auto own_notes = NotesBytes(120.0f, {Note(1, 2)}, {0, 0, Note(1, 8), Note(3, 16)}, {Note(1, 2), Note(1, 4)});
    const auto own_state = StateBytes(732, false, 0, std::vector<ControlBytes>(8), {{732, own_patch}}, 6, 404, {}, true, {own_notes});
    {
        Song line = Jumps({{0.0, 100.0}});
        line.bpm = [](double second) { return second < 1.0 ? 100.0 : second < 4.0 ? 100.0 + (second - 1.0) * 25.0 : second < 7.0 ? 175.0 - (second - 4.0) * 25.0 : 100.0; };
        const Song songs[] = {Jumps({{0.0, 120.0}, {2.0, 90.0}, {4.0, 150.0}, {6.0, 100.0}}), line};
        int same = 0, all = 0, moved = 0;
        std::string apart;
        const auto compare = [&](const std::string& name, const std::vector<unsigned char>& now, const std::vector<unsigned char>& then) {
            for (const Song& song : songs) {
                const Stereo plays = PlaySong(candidate, host, bank, now, song, 512, false);
                const bool bits = SameBits(plays, PlaySong(v070, host, bank, then, song, 512, false));
                ++all;
                same += bits ? 1 : 0;
                moved += Compare(plays, PlaySong(candidate, host, bank, now, Jumps({{0.0, song.bpm(0.0)}}), 512, false)).samples > 0 ? 1 : 0;
                if (!bits) apart += " " + name;
            }
        };
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const factory_tempo::Record& record = factory_tempo::kRecords[at];
            const ud::Patch& patch = ud::kPedalPatches.patch[PlaceOfName(std::to_string(record.number))];
            compare(std::to_string(record.number), StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, true),
                    StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {{record.number, patch}}, 6, 404, {}, true,
                               {NotesBytes(static_cast<float>(record.bpm), FactoryNotes(record, patch))}));
        }
        compare("own", own_state, own_state);
        Report(same == all && moved == all && all == 2 * (factory_tempo::kRecordCount + 1),
               "G10 the host's tempo changed while the song plays, Host sync on - jumps 120, 90, 150, 100 and a line 100 to 175 and back: the %d rhythmic factory patches and one "
               "with TAP and SPEED on notes play the bits of 0.7 %d/%d%s, and each change is heard %d/%d", factory_tempo::kRecordCount, same, all, apart.c_str(), moved, all);
    }
    {
        int measured = 0, all = 0, halved = 0;
        std::string out_of_place;
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const factory_tempo::Record& record = factory_tempo::kRecords[at];
            const ud::Patch& patch = ud::kPedalPatches.patch[PlaceOfName(std::to_string(record.number))];
            const auto probe_state = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {{record.number, Probe(patch)}}, 6, 404, {}, true,
                                                {NotesBytes(static_cast<float>(record.bpm), FactoryNotes(record, patch))});
            for (const double bpm : {40.0, 60.0, 90.0, 150.0, 180.0}) {
                int halvings = 0;
                const std::vector<double> expected = ExpectedEchoes(record, patch, bpm, 48000.0, &halvings);
                halved += halvings > 0 ? 1 : 0;
                const Stereo impulse = Impulse(48000.0, 8.5);           // a second after the jump: the loops have glided there
                const std::string echoes_apart = EchoesApart(Echoes(PlaySong(candidate, host, bank, probe_state, Jumps({{0.0, 120.0}, {1.0, bpm}}), 512, false, &impulse)), expected);
                ++all;
                measured += echoes_apart.empty() ? 1 : 0;
                if (!echoes_apart.empty()) out_of_place += " [" + std::to_string(record.number) + "@" + std::to_string(static_cast<int>(bpm)) + ":" + echoes_apart + "]";
            }
        }
        Report(measured == all && halved > 0, "G10 a second after the host has jumped from 120 to 40, 60, 90, 150 or 180 BPM the echoes of the rhythmic factory patches are where the notes "
               "at the new tempo put them, within a sample, nothing elsewhere: %d/%d, %d of them with a note halved to fit%s", measured, all, halved, out_of_place.c_str());
    }
    {
        // From 120, where every loop fits, to a tempo where every loop of the patch is halved as often - and back.
        int same = 0, all = 0, other_than_cut = 0;
        std::string numbers, apart;
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const factory_tempo::Record& record = factory_tempo::kRecords[at];
            const ud::Patch& patch = ud::kPedalPatches.patch[PlaceOfName(std::to_string(record.number))];
            const auto halvings_at = [&](double bpm) {                  // of all its loops alike; -1: not alike
                int alike = -2;
                for (int loop = 0; loop < record.loops; ++loop) {
                    int halvings = 0;
                    FittedMs(record.loop[loop].numerator, record.loop[loop].denominator, bpm, LongestMs(patch, record.loop[loop].band), &halvings);
                    alike = alike == -2 || alike == halvings ? halvings : -1;
                }
                return alike;
            };
            for (const double slow : {70.0, 50.0, 35.0}) {
                const int halvings = halvings_at(slow);
                if (halvings_at(120.0) != 0 || halvings < 1) continue;
                const double as_fast = std::ldexp(slow, halvings);
                const auto now = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {}, 6, 404, {}, true);
                const auto then = StateBytes(record.number, false, 0, std::vector<ControlBytes>(8), {{record.number, patch}}, 6, 404, {}, true,
                                             {NotesBytes(static_cast<float>(record.bpm), FactoryNotes(record, patch))});
                const Song down_and_up = Jumps({{0.0, 120.0}, {2.0, slow}, {5.0, 120.0}});
                const Stereo plays = PlaySong(candidate, host, bank, now, down_and_up, 512, false);
                const bool bits = SameBits(plays, PlaySong(v070, host, bank, then, Jumps({{0.0, 120.0}, {2.0, as_fast}, {5.0, 120.0}}), 512, false));
                ++all;
                same += bits ? 1 : 0;
                other_than_cut += Compare(plays, PlaySong(v070, host, bank, then, down_and_up, 512, false)).samples > 0 ? 1 : 0;
                numbers += " " + std::to_string(record.number) + "@" + std::to_string(static_cast<int>(slow));
                if (!bits) apart += " " + std::to_string(record.number) + "@" + std::to_string(static_cast<int>(slow));
            }
        }
        Report(all >= 6 && same == all && other_than_cut == all,
               "G10 through the memory's limit and back while the song plays (%s): a note halved there plays the bits 0.7 plays with a host at the tempo of the halved note - its glide, no click "
               "of its own - %d/%d%s; not 0.7's note cut at the memory's end %d/%d", numbers.c_str(), same, all, apart.c_str(), other_than_cut, all);
    }
    {
        // In blocks of one sample 721's two loops do not set off together at a jump of the tempo: from the sample after it on the sound is another than in larger
        // blocks - in 0.7 as in 0.8, to the bit.
        const Song song = Jumps({{0.0, 120.0}, {1.5, 60.0}, {3.0, 150.0}, {4.5, 85.0}}, 6.0), fitting = Jumps({{0.0, 120.0}, {1.5, 150.0}, {3.0, 95.0}}, 5.0);
        const ud::Patch& patch = ud::kPedalPatches.patch[PlaceOfName("721")];
        const auto on_notes = StateBytes(721, false, 0, std::vector<ControlBytes>(8), {{721, patch}}, 6, 404, {}, true, {NotesBytes(150.0f, FactoryNotes(*factory_tempo::RecordOf(721), patch))});
        int same = 0;
        for (const auto& state : {on_notes, own_state}) same += AsIn512(candidate, host, bank, state, song, {64, 2048, 0});
        const Stereo one_by_one = PlaySong(candidate, host, bank, on_notes, fitting, 1, false);
        const bool as_070 = SameBits(one_by_one, PlaySong(v070, host, bank, on_notes, fitting, 1, false));
        Report(same == 6 && as_070, "G10 the same song of changing tempo, a halved note in it, in blocks of 64 and 2048 and offline: the bits of blocks of 512 %d/6; in blocks of one sample the bits of 0.7 (%d)",
               same, as_070);
    }

    // ---- G09: Morph between ends on notes of their own ------------------------------------------------------------------------------------
    // The notes come whole from one end, at the start, the middle or the end of the way; the times are worked out from the tempo of now: the host's
    // with Host sync, else the preset's, which goes from A's to B's. As 0.7 has it, to the bit, where every note fits. Standing at an end it is a project of that
    // end alone - but where the groups are others than those it came from, the lines switched on by it modulate from then on: there the bits of 0.7, too.
    {
        const auto patch_of = [](const char* name) { return ud::kPedalPatches.patch[PlaceOfName(name)]; };
        const auto notes_of = [&](int number) {
            const factory_tempo::Record* record = factory_tempo::RecordOf(number);
            return FactoryNotes(*record, patch_of(std::to_string(number).c_str()));
        };
        struct Pair {
            const char* name;
            int number;
            ud::Patch a, b;
            std::vector<unsigned char> notes_a, notes_b;
            std::uint32_t switches;
            bool same_groups = true;
        };
        ud::Patch softer = patch_of("732");
        for (ud::BandParams& band : softer.band) {
            band.feedback *= 0.5f;
            band.pan = -band.pan;
            band.level *= 0.7f;
        }
        softer.effect_level *= 0.8f;
        const Pair pairs[] = {
            {"1/2 and 1/4 dotted", 732, patch_of("732"), softer, NotesBytes(104.0f, {Note(1, 2)}), NotesBytes(130.0f, {Note(3, 8)}), 1},
            {"the same, switched at the start", 732, patch_of("732"), softer, NotesBytes(104.0f, {Note(1, 2)}), NotesBytes(130.0f, {Note(3, 8)}), 0},
            {"the same, switched at the end", 732, patch_of("732"), softer, NotesBytes(104.0f, {Note(1, 2)}), NotesBytes(130.0f, {Note(3, 8)}), 2},
            {"a note and milliseconds", 732, patch_of("732"), softer, NotesBytes(104.0f, {Note(1, 2)}), NotesBytes(130.0f), 1},
            {"TAP and SPEED on notes", 732, own_patch, softer, own_notes, NotesBytes(140.0f, {Note(1, 3)}, {0, 0, 0, Note(1, 12)}, {0, Note(1, 8)}), 1},
            {"other groups, 721 and 512", 721, patch_of("721"), patch_of("512"), NotesBytes(150.0f, notes_of(721)), NotesBytes(107.0f, notes_of(512)), 1, false},
        };
        const int kinds = static_cast<int>(std::size(pairs));
        Song still = Jumps({{0.0, 110.0}}, 7.0), changing = Jumps({{0.0, 100.0}, {3.0, 140.0}}, 7.0), slow = Jumps({{0.0, 110.0}, {3.0, 45.0}}, 7.0);
        for (Song* song : {&still, &changing, &slow}) {
            song->morph.kind = MorphLane::Kind::Line;
            song->morph.from = 1.0;
            song->morph.ramp = 4.0;
        }
        int same = 0, as_070 = 0, as_070_all = 0, steady = 0, ends = 0, moves = 0;
        std::string apart;
        for (const Pair& pair : pairs) {
            for (const bool sync : {false, true}) {
                const auto state = MorphNotesState(pair.number, pair.a, pair.notes_a, pair.b, pair.notes_b, sync, pair.switches);
                // Every size of block and offline: a tempo that stays, one that changes on the way, and one where notes are halved.
                const int one = AsIn512(candidate, host, bank, state, still, {1, 64, 127, 2048, 0}), two = AsIn512(candidate, host, bank, state, changing, {64, 2048, 0}),
                          three = AsIn512(candidate, host, bank, state, slow, {64, 2048, 0});
                same += one == 5 && two == 3 && three == 3 ? 1 : 0;
                if (one != 5 || two != 3 || three != 3) apart += std::string(" [") + pair.name + (sync ? ", synced: " : ": ") + std::to_string(one) + " " + std::to_string(two) + " " + std::to_string(three) + "]";
                for (const Song* song : {&still, &changing}) {
                    const Stereo plays = PlaySong(candidate, host, bank, state, *song, 512, false);
                    const bool bits = SameBits(plays, PlaySong(v070, host, bank, state, *song, 512, false));
                    ++as_070_all;
                    as_070 += bits ? 1 : 0;
                    if (!bits) apart += std::string(" [0.7: ") + pair.name + (sync ? ", synced]" : "]");
                    Song at_a = *song;
                    at_a.morph.kind = MorphLane::Kind::None;
                    moves += Compare(plays, PlaySong(candidate, host, bank, state, at_a, 512, false)).samples > 0 ? 1 : 0;
                }
                // Standing at either end, after a second of silence, it is a project of that end alone.
                for (const bool at_b : {false, true}) {
                    Stereo quiet_first = TestSound(48000.0, 6.0);
                    std::fill(quiet_first.left.begin(), quiet_first.left.begin() + 96000, 0.0f);
                    std::fill(quiet_first.right.begin(), quiet_first.right.begin() + 96000, 0.0f);
                    Song standing = pair.same_groups ? Jumps({{0.0, 100.0}, {4.0, 45.0}}, 6.0) : Jumps({{0.0, 100.0}, {4.0, 130.0}}, 6.0);
                    const Song alone = standing;
                    standing.morph.kind = MorphLane::Kind::Still;
                    standing.morph.still = at_b ? 1.0 : 0.0;
                    const auto project = StateBytes(pair.number, false, 0, std::vector<ControlBytes>(8), {{pair.number, at_b ? pair.b : pair.a}}, 6, 404, {}, sync, {at_b ? pair.notes_b : pair.notes_a});
                    const Stereo stands = PlaySong(candidate, host, bank, state, standing, 512, false, &quiet_first);
                    const bool end = SameBits(stands, pair.same_groups ? PlaySong(candidate, host, bank, project, alone, 512, false, &quiet_first)
                                                                       : PlaySong(v070, host, bank, state, standing, 512, false, &quiet_first));
                    ends += end ? 1 : 0;
                    if (!end) apart += std::string(" [") + pair.name + (sync ? ", synced" : "") + (at_b ? ", at B]" : ", at A]");
                }
                ++steady;
            }
        }
        Report(same == 2 * kinds && as_070 == as_070_all && ends == 4 * kinds && moves == as_070_all && steady == 2 * kinds,
               "G09 Morph drawn from A to B in 4 s between ends on notes of their own - %d pairs: 1/2 and 1/4 dotted, switched at the start, the middle and the end, a note and milliseconds, TAP and "
               "SPEED on notes, other groups -, Host sync off and on: the same bits in every size of block and offline, the host's tempo steady, jumping on the way and too slow for the memory (%d/%d); the bits "
               "of 0.7 where the notes fit (%d/%d); standing at A or B a project of that end alone, of other groups as 0.7 stands there (%d/%d)%s",
               kinds, same, 2 * kinds, as_070, as_070_all, ends, 4 * kinds, apart.c_str());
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
            return place >= kFactoryPlaces ? place - kFactoryPlaces : NumberShown(place) - 1;      // the list's number less one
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
