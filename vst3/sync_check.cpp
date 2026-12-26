// sync_check: 0.8's actions of time on the plug-in's own code, without its window - In time (3.2, G05), Snap to grid
// (3.3, G06), the rule of memory (3.5, G07), Revert of a factory patch (3.9, G15) and Host sync switched on in the
// window (3.4, G17), what the window says of In time and Snap to grid (3.8, G12), and the names of the user patches a
// project brings (3.10, G18 - LM-02). What the plug-in should choose is worked out here again, by this check's own
// means. The rule of memory halves every note too long - the factory's, a user's, a project's (the author's decision
// 5.11).
//
//   sync_check <folder>        (its own user bank in <folder>; the user's real one is never touched)
#define ATAVACHRON_BANK_CHECK
#include "multitap_vst3.cpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

int passed = 0, failed = 0;
void Report(bool good, const char* format, ...) {
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    std::printf("%s  %s\n", good ? "ok  " : "FAIL", line);
    std::fflush(stdout);
    (good ? passed : failed) += 1;
}

struct Fraction {
    int numerator, denominator;
    double Wholes() const { return static_cast<double>(numerator) / denominator; }
};

/// The notes In time may choose, by this check's reading of 3.2: straight, dotted and triplet from 1 to 1/64, 2, 3, 4,
/// and the multiples of the grid's step up to a whole note.
std::vector<Fraction> MusicalNotes(Fraction step) {
    std::vector<Fraction> notes = {{2, 1}, {3, 1}, {4, 1}};
    for (int denominator = 1; denominator <= 64; denominator *= 2) {
        notes.push_back({1, denominator});
        notes.push_back({3, 2 * denominator});
        notes.push_back({2, 3 * denominator});
    }
    for (int k = 1; static_cast<double>(k) * step.Wholes() <= 1.0 + 1e-12; ++k) {
        notes.push_back({k * step.numerator, step.denominator});
    }
    return notes;
}

/// The nearest of them to `ms` at `bpm` by ratio, no longer than `longest`.
Fraction Nearest(double ms, double bpm, Fraction step, double longest) {
    Fraction best{0, 1};
    double distance = 1e9;
    for (const Fraction& note : MusicalNotes(step)) {
        const double length = note.Wholes() * 240000.0 / bpm;
        const double apart = std::fabs(std::log(length / ms));
        if (length <= longest && apart < distance - 1e-12) {
            best = note;
            distance = apart;
        }
    }
    return best;
}

int IndexOf(Fraction note) { return NoteOfFraction(note.numerator, note.denominator); }

bool SameDraft(Plugin& plugin, int place, const ud::Patch& patch, const Tempo& tempo) {
    return SamePatch(plugin.patch_view(place), patch) && SameTempo(plugin.tempo_view(place), tempo);
}

ud::Patch PatchOf(const char* number) { return FactoryPatch(PlaceOfNumber(std::atoi(number))); }

/// A stream in memory, as a host hands one to setState and getState.
struct MemoryStream {
    Steinberg_IBStream face;
    std::vector<unsigned char> bytes;
    std::size_t at = 0;
    static MemoryStream& Of(void* self) { return *static_cast<MemoryStream*>(self); }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void*, const Steinberg_TUID, void** object) {
        *object = nullptr;
        return Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Count(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Read(void* self, void* buffer, Steinberg_int32 count, Steinberg_int32* got) {
        MemoryStream& stream = Of(self);
        const std::size_t room = stream.bytes.size() - stream.at;
        const std::size_t taken = count < 0 ? 0 : std::min<std::size_t>(room, static_cast<std::size_t>(count));
        std::memcpy(buffer, stream.bytes.data() + stream.at, taken);
        stream.at += taken;
        if (got != nullptr) *got = static_cast<Steinberg_int32>(taken);
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Write(void* self, void* buffer, Steinberg_int32 count, Steinberg_int32* written) {
        MemoryStream& stream = Of(self);
        const auto* from = static_cast<const unsigned char*>(buffer);
        stream.bytes.insert(stream.bytes.end(), from, from + count);
        stream.at = stream.bytes.size();
        if (written != nullptr) *written = count;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Seek(void* self, Steinberg_int64 position, Steinberg_int32, Steinberg_int64* result) {
        Of(self).at = static_cast<std::size_t>(position);
        if (result != nullptr) *result = position;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Tell(void* self, Steinberg_int64* position) {
        *position = static_cast<Steinberg_int64>(Of(self).at);
        return Steinberg_kResultOk;
    }
    MemoryStream() {
        static Steinberg_IBStreamVtbl table = {&Query, &Count, &Count, &Read, &Write, &Seek, &Tell};
        face.lpVtbl = &table;
    }
};

/// A host's component handler that counts what the plug-in says has changed in the project (IComponentHandler2::
/// setDirty) and that the CCs' table has (M14), and writes down what it is told of Expression - "[", each value, "]" - and of
/// Patch and New Patch - "P" and "N" with the step -; other edits and restarts it takes and forgets.
struct DirtyCounter {
    Face face, second;
    int dirty = 0;
    int midi = 0;                                   // restartComponent(kMidiCCAssignmentChanged)
    std::string pedal;                              // beginEdit, performEdit and endEdit of Expression
    std::string presets;                            // performEdit of Patch and of New Patch ...
    std::vector<std::pair<Steinberg_Vst_ParamID, double>> told;    // ... the same as values
    DirtyCounter() : face{&kTable, this}, second{&kSecondTable, this} {}
    Steinberg_Vst_IComponentHandler* AsHandler() { return reinterpret_cast<Steinberg_Vst_IComponentHandler*>(&face); }
    static DirtyCounter& Self(void* face) { return *static_cast<DirtyCounter*>(static_cast<Face*>(face)->self); }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        DirtyCounter& counter = Self(face);
        Face* found = nullptr;
        if (std::memcmp(iid, Steinberg_FUnknown_iid, 16) == 0 || std::memcmp(iid, Steinberg_Vst_IComponentHandler_iid, 16) == 0) {
            found = &counter.face;
        } else if (std::memcmp(iid, Steinberg_Vst_IComponentHandler2_iid, 16) == 0) {
            found = &counter.second;
        }
        *object = found;
        return found != nullptr ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Count(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Begin(void* face, Steinberg_Vst_ParamID id) {
        if (id == kExpressionParameter) Self(face).pedal += "[";
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE End(void* face, Steinberg_Vst_ParamID id) {
        if (id == kExpressionParameter) Self(face).pedal += "]";
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Perform(void* face, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue value) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.3f", value);
        if (id == kExpressionParameter) Self(face).pedal += text;
        if (id == kPatchParameter) Self(face).presets += " P" + std::to_string(StepOf(value));
        if (id == kNewPatchParameter) Self(face).presets += " N" + std::to_string(NewStepOf(value));
        if (id == kPatchParameter || id == kNewPatchParameter) Self(face).told.push_back({id, value});
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Restart(void* face, Steinberg_int32 flags) {
        Self(face).midi += (flags & Steinberg_Vst_RestartFlags_kMidiCCAssignmentChanged) != 0 ? 1 : 0;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetDirty(void* face, Steinberg_TBool state) {
        Self(face).dirty += state ? 1 : 0;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE OpenEditor(void*, Steinberg_FIDString) { return Steinberg_kResultFalse; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Group(void*) { return Steinberg_kResultOk; }
    static const Steinberg_Vst_IComponentHandlerVtbl kTable;
    static const Steinberg_Vst_IComponentHandler2Vtbl kSecondTable;
};
const Steinberg_Vst_IComponentHandlerVtbl DirtyCounter::kTable = {&Query, &Count, &Count, &Begin, &Perform, &End, &Restart};
const Steinberg_Vst_IComponentHandler2Vtbl DirtyCounter::kSecondTable = {&Query, &Count, &Count, &SetDirty, &OpenEditor, &Group, &Group};

/// The plug-in given a host's component handler.
void Attach(Plugin& plugin, DirtyCounter& counter) {
    Face face{nullptr, &plugin};
    Plugin::SetComponentHandler(&face, counter.AsHandler());
}

/// ... and taken from it again: the handler goes before the plug-in does.
void LetGoOf(Plugin& plugin) {
    Face face{nullptr, &plugin};
    Plugin::SetComponentHandler(&face, nullptr);
}

/// The window's view as a project keeps it (the controller's state), and given back.
std::vector<unsigned char> TakeView(Plugin& plugin) {
    Face face{nullptr, &plugin};
    MemoryStream stream;
    return Plugin::GetControllerState(&face, &stream.face) == Steinberg_kResultOk ? stream.bytes : std::vector<unsigned char>{};
}
bool GiveView(Plugin& plugin, const std::vector<unsigned char>& view) {
    Face face{nullptr, &plugin};
    MemoryStream stream;
    stream.bytes = view;
    return Plugin::SetControllerState(&face, &stream.face) == Steinberg_kResultOk;
}

/// A project's state given to `plugin`, as a host gives it (setState, then the controller's setComponentState).
bool GiveComponentState(Plugin& plugin, const std::vector<unsigned char>& state) {
    Face face{nullptr, &plugin};
    MemoryStream stream;
    stream.bytes = state;
    return Plugin::SetState(&face, &stream.face) == Steinberg_kResultOk;
}
bool GiveControllerThat(Plugin& plugin, const std::vector<unsigned char>& state) {
    Face face{nullptr, &plugin};
    MemoryStream stream;
    stream.bytes = state;
    return Plugin::SetComponentState(&face, &stream.face) == Steinberg_kResultOk;
}
bool GiveState(Plugin& plugin, const std::vector<unsigned char>& state) { return GiveComponentState(plugin, state) && GiveControllerThat(plugin, state); }

/// The state `plugin` keeps: what a project saved now holds.
std::vector<unsigned char> TakeState(Plugin& plugin) {
    Face face{nullptr, &plugin};
    MemoryStream stream;
    return Plugin::GetState(&face, &stream.face) == Steinberg_kResultOk ? stream.bytes : std::vector<unsigned char>{};
}

/// The state `kept` is written as.
std::vector<unsigned char> StateOf(const Kept& kept) {
    MemoryStream stream;
    return WriteState(&stream.face, kept) ? stream.bytes : std::vector<unsigned char>{};
}

/// The user names a state carries, place by place.
std::vector<std::pair<int, std::wstring>> NamesIn(const std::vector<unsigned char>& state) {
    MemoryStream stream;
    stream.bytes = state;
    Kept kept;
    std::vector<std::pair<int, std::wstring>> names;
    if (ReadState(&stream.face, kept)) {
        for (std::size_t at = 0; at < kept.named_places.size(); ++at) names.push_back({kept.named_places[at], kept.names[at]});
    }
    return names;
}

std::vector<unsigned char> FileOf(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<unsigned char>(std::istreambuf_iterator<char>(input), {});
}

/// The plug-in made to sound at 48 kHz, in blocks of 512.
void StartSound(Plugin& plugin) {
    Face face{nullptr, &plugin};
    Steinberg_Vst_ProcessSetup setup{};
    setup.sampleRate = 48000;
    setup.maxSamplesPerBlock = 512;
    Plugin::SetupProcessing(&face, &setup);
    Plugin::SetActive(&face, true);
}

/// What a plug-in that sounds answers a click with, its left side from the click on for 1.6 s; before the click it settles
/// for 0.64 s. `host_bpm`: the tempo the host gives.
std::vector<float> AnswerOf(Plugin& plugin, double host_bpm) {
    constexpr int kBlock = 512, kSettle = 60, kHeard = 150;
    Face face{nullptr, &plugin};
    std::vector<float> in[2] = {std::vector<float>(kBlock), std::vector<float>(kBlock)}, out[2] = {in[0], in[0]};
    float* from[] = {in[0].data(), in[1].data()};
    float* to[] = {out[0].data(), out[1].data()};
    Steinberg_Vst_AudioBusBuffers input{}, output{};
    input.numChannels = output.numChannels = 2;
    input.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = from;
    output.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = to;
    Steinberg_Vst_ProcessContext context{};
    context.sampleRate = 48000;
    context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
    context.tempo = host_bpm;
    Steinberg_Vst_ProcessData data{};
    data.processContext = &context;
    data.inputs = &input;
    data.outputs = &output;
    data.numInputs = data.numOutputs = 1;
    data.numSamples = kBlock;
    std::vector<float> answer;
    for (int block = 0; block < kSettle + kHeard; ++block) {
        in[0][0] = in[1][0] = block == kSettle ? 0.5f : 0.0f;
        Plugin::Process(&face, &data);
        if (block >= kSettle) answer.insert(answer.end(), out[0].begin(), out[0].end());
    }
    return answer;
}

/// When the loudest of an answer comes, in ms after the click; -1: silence.
double EchoMs(const std::vector<float>& answer) {
    std::size_t at = 0;
    for (std::size_t sample = 1; sample < answer.size(); ++sample) {
        if (std::fabs(answer[sample]) > std::fabs(answer[at])) at = sample;
    }
    return answer.empty() || std::fabs(answer[at]) < 1e-3f ? -1.0 : static_cast<double>(at) / 48.0;
}
/// Whether two answers are the same sound: nowhere apart by more than a hundredth of the louder one's peak.
bool SameAnswer(const std::vector<float>& one, const std::vector<float>& other) {
    float peak = 0.0f, apart = 0.0f;
    for (std::size_t sample = 0; sample < one.size() && sample < other.size(); ++sample) {
        peak = std::max({peak, std::fabs(one[sample]), std::fabs(other[sample])});
        apart = std::max(apart, std::fabs(one[sample] - other[sample]));
    }
    return one.size() == other.size() && peak > 1e-3f && apart <= 0.01f * peak;
}

std::string Narrow(const std::wstring& wide) {
    std::string narrow;
    for (const wchar_t letter : wide) narrow.push_back(letter < 128 ? static_cast<char>(letter) : '?');
    return narrow;
}

/// One block of a host: values of parameters, whether the song rolls; the values the plug-in reports back.
struct HostBlock {
    struct Queue {
        Face face;
        Steinberg_Vst_ParamID id = 0;
        double value = 0.0;
        std::vector<double> earlier;                // the points before the last one
    };
    Face face, out_face;
    std::vector<Queue> queues;
    std::vector<std::unique_ptr<Queue>> reported;
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE None(void*, const Steinberg_TUID, void**) { return Steinberg_kNoInterface; }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE One(void*) { return 1; }
    static HostBlock& Self(void* face) { return *static_cast<HostBlock*>(static_cast<Face*>(face)->self); }
    static Queue& Line(void* face) { return *static_cast<Queue*>(static_cast<Face*>(face)->self); }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE Count(void* face) { return static_cast<Steinberg_int32>(Self(face).queues.size()); }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE At(void* face, Steinberg_int32 index) {
        return reinterpret_cast<Steinberg_Vst_IParamValueQueue*>(&Self(face).queues[static_cast<std::size_t>(index)].face);
    }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE NoMore(void*, const Steinberg_Vst_ParamID*, Steinberg_int32*) { return nullptr; }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE Report(void* face, const Steinberg_Vst_ParamID* id, Steinberg_int32*) {
        Self(face).reported.push_back(std::make_unique<Queue>());
        Queue& queue = *Self(face).reported.back();
        queue.id = *id;
        queue.face = Face{&kQueueTable, &queue};
        return reinterpret_cast<Steinberg_Vst_IParamValueQueue*>(&queue.face);
    }
    static Steinberg_Vst_ParamID SMTG_STDMETHODCALLTYPE Id(void* face) { return Line(face).id; }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE Points(void* face) { return static_cast<Steinberg_int32>(Line(face).earlier.size()) + 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Point(void* face, Steinberg_int32 index, Steinberg_int32* offset, Steinberg_Vst_ParamValue* value) {
        const Queue& queue = Line(face);
        *offset = 0;
        *value = static_cast<std::size_t>(index) < queue.earlier.size() ? queue.earlier[static_cast<std::size_t>(index)] : queue.value;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Put(void* face, Steinberg_int32, Steinberg_Vst_ParamValue value, Steinberg_int32*) {
        Line(face).value = value;
        return Steinberg_kResultOk;
    }
    static inline const Steinberg_Vst_IParamValueQueueVtbl kQueueTable = {&None, &One, &One, &Id, &Points, &Point, &Put};
    static inline const Steinberg_Vst_IParameterChangesVtbl kInTable = {&None, &One, &One, &Count, &At, &NoMore};
    static inline const Steinberg_Vst_IParameterChangesVtbl kOutTable = {&None, &One, &One, &Count, &At, &Report};
    void Play(Plugin& plugin, bool rolling, int frames = 0) {
        for (Queue& queue : queues) queue.face = Face{&kQueueTable, &queue};
        face = Face{&kInTable, this};
        out_face = Face{&kOutTable, this};
        Steinberg_Vst_ProcessContext context{};
        context.state = rolling ? Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying : 0;
        Steinberg_Vst_ProcessData data{};
        data.numSamples = frames;                   // and nothing to put sound into
        data.processContext = &context;
        data.inputParameterChanges = reinterpret_cast<Steinberg_Vst_IParameterChanges*>(&face);
        data.outputParameterChanges = reinterpret_cast<Steinberg_Vst_IParameterChanges*>(&out_face);
        Face plugin_face{nullptr, &plugin};
        Plugin::Process(&plugin_face, &data);
    }
    /// A point more of a parameter in this block.
    void AddPoint(Steinberg_Vst_ParamID id, double value) {
        for (Queue& queue : queues) {
            if (queue.id != id) continue;
            queue.earlier.push_back(queue.value);
            queue.value = value;
            return;
        }
        Add(id, value);
    }
    void Add(Steinberg_Vst_ParamID id, double value) {
        Queue queue;
        queue.id = id;
        queue.value = value;
        queues.push_back(queue);
    }
};

}  // namespace

int main(int count, char** arguments) {
    if (count != 2) {
        std::printf("sync_check <folder>\n");
        return 2;
    }
    const fs::path folder = fs::absolute(arguments[1]);
    fs::create_directories(folder);
    const fs::path bank = folder / "user.bank";
    fs::remove(bank);
    fs::remove(fs::path(bank.string() + ".bak"));
#if defined(_WIN32)
    SetEnvironmentVariableW(L"MULTITAP_USER_BANK", bank.wstring().c_str());
#else
    setenv("MULTITAP_USER_BANK", bank.string().c_str(), 1);
#endif

    // The bank: U1 eight single lines in milliseconds at 120 (422's), one of them 50 ms - shorter than 1/32; U2 712's
    // loop of 2400 ms at 100 BPM (a whole note there) and its five TAPs; U3 one line of 333.3 ms at 120 (a quarter
    // triplet); U4 mixed - a loop on a note, another in milliseconds.
    ud::Patch u1 = PatchOf("422");
    u1.band[7].time_ms = 50.0f;
    ud::Patch u3 = PatchOf("422");
    for (int band = 1; band < ud::kBands; ++band) u3.band[band].on = false;
    u3.band[0].time_ms = 333.33334f;
    ud::Patch u4 = PatchOf("721");
    Tempo tempo_120;
    Tempo tempo_100;
    tempo_100.bpm = 100.0f;
    Tempo mixed;
    mixed.bpm = 140.0f;
    mixed.time[0] = static_cast<std::uint8_t>(NoteOfFraction(1, 2));
    u4.band[2].time_ms = 432.0f;
    {
        UserBank written;
        bool known = false;
        std::uint64_t stamp = 0;
        const struct { int index; const wchar_t* name; const ud::Patch& patch; const Tempo& tempo; } slots[] = {
            {0, L"Eight lines", u1, tempo_120}, {1, L"Whole loop", PatchOf("712"), tempo_100}, {2, L"Triplet", u3, tempo_120}, {3, L"Mixed", u4, mixed}};
        bool all = true;
        for (const auto& slot : slots) {
            UserSlot request{true, slot.name, slot.patch, slot.tempo};
            all = all && ChangeBank(bank.wstring(), known, slot.index, UserSlot{}, BankAction::Save, request, written, stamp) == BankResult::Ok;
        }
        Report(all, "the check's own bank written: U1 eight lines in ms, U2 712's loop at 100 BPM, U3 a quarter triplet, U4 mixed");
    }
    auto plugin = std::make_unique<Plugin>();
    const int user1 = kUserFirst, user2 = kUserFirst + 1, user3 = kUserFirst + 2, user4 = kUserFirst + 3;
    const auto load = [&](int place) {
        plugin->LoadPresetInWindow(place);
        plugin->EndStep();
        return plugin->shown_place() == place;
    };

    // ---- G05: In time on a user patch ----------------------------------------------------------------------------------
    {
        load(user1);
        const ud::Patch before = plugin->patch_view(user1);
        const Tempo tempo_before = plugin->tempo_view(user1);
        const bool clean = !plugin->edited(user1);
        const auto change = plugin->InTimeInWindow();
        plugin->EndStep();
        const Tempo& tempo = plugin->tempo_view(user1);
        int right = 0, short_kept = 0;
        std::string notes;
        for (int band = 0; band < ud::kBands; ++band) {
            const double ms = before.band[band].time_ms;
            if (ms < 62.5) {
                short_kept += tempo.time[band] == 0 && plugin->patch_view(user1).band[band].time_ms == before.band[band].time_ms ? 1 : 0;
                continue;
            }
            const Fraction want = Nearest(ms, 120.0, {1, 16}, LongestTimeMs(before, band));
            right += tempo.time[band] == IndexOf(want) ? 1 : 0;
            char one[48];
            std::snprintf(one, sizeof(one), " %.0f>%d/%d", ms, want.numerator, want.denominator);
            notes += one;
        }
        const bool edited = plugin->edited(user1);
        const bool undone = plugin->Traverse(false) && SameDraft(*plugin, user1, before, tempo_before) && !plugin->edited(user1);
        const bool redone = plugin->Traverse(true) && SameTempo(plugin->tempo_view(user1), tempo);
        plugin->Traverse(false);
        Report(clean && right == 7 && short_kept == 1 && edited && change.lines == 7 && undone && redone,
               "G05 In time on U1 (eight lines in ms at 120 BPM): the seven loops of 1/32 or longer on the nearest musical notes at the "
               "patch's tempo (%d/7:%s), the one of 50 ms kept (%d); the preset edited (%d); %d lines moved, at most %.1f ms; one Undo "
               "gives it back as it was, to the bit (%d); Redo again (%d)",
               right, notes.c_str(), short_kept, edited, change.lines, static_cast<double>(change.largest_ms), undone, redone);
    }

    // ---- G06: Snap to grid ---------------------------------------------------------------------------------------------
    {
        load(user2);
        const ud::Patch before = plugin->patch_view(user2);
        const Tempo tempo_before = plugin->tempo_view(user2);
        plugin->GridInWindow(16, false);
        const auto change = plugin->SnapInWindow();
        plugin->EndStep();
        const ud::Patch& after = plugin->patch_view(user2);
        const Tempo& tempo = plugin->tempo_view(user2);
        int exact = 0, kept = 0, sounding = 0;
        std::string taps;
        for (int band = 0; band < ud::kBands; ++band) {
            if (!before.band[band].on) continue;
            const float tap = before.band[band].tap;
            if (tap <= 0.0f || tap >= 100.0f) {
                kept += after.band[band].tap == tap ? 1 : 0;
                continue;
            }
            ++sounding;
            const int k = static_cast<int>(std::lround(tap / 100.0 * 16.0));
            exact += after.band[band].tap == static_cast<float>(100.0 * k / 16.0) && tempo.tap[band] == 0 ? 1 : 0;
            char one[40];
            std::snprintf(one, sizeof(one), " %.1f>%d/16", static_cast<double>(tap), k);
            taps += one;
        }
        const bool loop_note = tempo.time[0] == IndexOf({1, 1}) && tempo.bpm == 100.0f;
        const bool undone = plugin->Traverse(false) && SameDraft(*plugin, user2, before, tempo_before);
        plugin->GridInWindow(8, true);              // a grid of 1/8 triplets: 1/12 - a whole holds 12
        plugin->SnapInWindow();
        plugin->EndStep();
        int triplets = 0;
        for (int band = 0; band < ud::kBands; ++band) {
            const float tap = before.band[band].tap;
            if (!before.band[band].on || tap <= 0.0f || tap >= 100.0f) continue;
            triplets += plugin->patch_view(user2).band[band].tap == static_cast<float>(100.0 * std::lround(tap / 100.0 * 12.0) / 12.0) ? 1 : 0;
        }
        plugin->Traverse(false);
        // A loop of a quarter triplet on a grid of 1/16: no whole number of steps - refused, nothing changed, no step.
        load(user3);
        const ud::Patch triplet_before = plugin->patch_view(user3);
        const Tempo triplet_tempo = plugin->tempo_view(user3);
        plugin->GridInWindow(16, false);
        const bool could_undo = plugin->CanUndo();
        const int steps_before = plugin->HistoryCount(false);
        const auto refused = plugin->SnapInWindow();
        plugin->EndStep();
        const bool refused_well = refused.refused != nullptr && SameDraft(*plugin, user3, triplet_before, triplet_tempo)
            && plugin->HistoryCount(false) == steps_before && could_undo == plugin->CanUndo();
        Report(loop_note && exact == sounding && sounding == 4 && kept == 1 && change.lines >= 4 && undone && triplets == 4 && refused_well,
               "G06 Snap to grid on U2 (712's loop, 2400 ms at 100 BPM): the loop onto a whole note first (%d), the TAPs on k/16 of it "
               "exactly %d/%d (%s), 0 %% kept (%d); one Undo gives it back (%d); on 1/8 triplets k/12 %d/4; a loop of a quarter triplet "
               "on 1/16: refused - \"%ls\" - nothing changed, no step (%d)",
               loop_note, exact, sounding, taps.c_str(), kept, undone, triplets, refused.refused != nullptr ? refused.refused : L"-", refused_well);
    }

    // ---- G06, R-23 and R-24: no echo on the direct sound; the grid's step kept in the project --------------------------
    {
        // 732's line 4 at 3 % of its loop of 1/2: on 1/16 (eight steps) the nearest would be 0 % - the direct sound; it
        // takes the first step, 12.5 %.
        const int rhythm5 = PlaceOfNumber(732);
        load(rhythm5);
        plugin->EditInWindow(3, Field::Tap, 3.0f, true, true);
        plugin->EndStep();
        const float set = plugin->patch_view(rhythm5).band[3].tap;
        plugin->GridInWindow(16, false);
        plugin->SnapInWindow();
        plugin->EndStep();
        const float snapped = plugin->patch_view(rhythm5).band[3].tap;
        const bool first_step = set == 3.0f && snapped == 12.5f;
        plugin->RevertInWindow(rhythm5);
        plugin->EndStep();
        // The step, when not 1/16 straight, in the view's state after 0.7's bytes; given back, the same step. 1/16 straight:
        // nothing more than 0.7 writes. A view without it (0.7's, 0.6's) and a step not known: 1/16 straight. A new step
        // tells the host the project has changed; the same again, nothing.
        DirtyCounter counter;
        auto keeper = std::make_unique<Plugin>();
        Attach(*keeper, counter);
        keeper->GridInWindow(8, true);
        const int dirty_once = counter.dirty;
        keeper->GridInWindow(8, true);
        const bool dirty_right = dirty_once == 1 && counter.dirty == 1;
        const auto with_step = TakeView(*keeper);
        keeper->GridInWindow(16, false);
        const auto plain = TakeView(*keeper);
        keeper.reset();
        auto reader = std::make_unique<Plugin>();
        reader->GridInWindow(32, false);
        const bool step_back = GiveView(*reader, with_step) && reader->grid_denominator() == 8 && reader->grid_triplet();
        const bool plain_back = GiveView(*reader, plain) && reader->grid_denominator() == 16 && !reader->grid_triplet();
        auto odd = with_step;
        if (odd.size() >= 72) odd[64] = 12;         // 1/12: not a step of the grid
        reader->GridInWindow(32, false);
        const bool odd_back = GiveView(*reader, odd) && reader->grid_denominator() == 16 && !reader->grid_triplet();
        reader.reset();
        const bool sizes = plain.size() == 60 && with_step.size() == 72 && std::equal(plain.begin(), plain.end(), with_step.begin())
            && std::memcmp(with_step.data() + 60, "GS01", 4) == 0;
        Report(first_step && sizes && step_back && plain_back && odd_back && dirty_right,
               "G06 (R-23) 732's TAP at 3 %% of its loop of 1/2 snapped to 1/16: %.2f %% - the first step, not the direct sound (%d). "
               "(R-24) the step 1/8 triplet kept in the view's state - 0.7's 60 bytes and a record of 12 (%d) - and given back (%d); "
               "1/16 straight: 0.7's bytes alone, given back 1/16 (%d); a step not known: 1/16 (%d); a new step marks the project "
               "changed once (%d)",
               static_cast<double>(snapped), first_step, sizes, step_back, plain_back, odd_back, dirty_right);
    }

    // ---- G12: what the window says of In time and Snap to grid (3.8): the lines moved and the most any moved ---------------
    {
        using Change = Plugin::TimeChange;
        load(user1);
        const auto first = plugin->InTimeInWindow();
        plugin->EndStep();
        wchar_t expected[128];
        std::swprintf(expected, 128, L"In time: %d lines moved by up to %.1f ms.", first.lines, static_cast<double>(first.largest_ms));
        const std::wstring moved = first.Words(L"In time", L"on notes");
        const auto again = plugin->InTimeInWindow();
        plugin->EndStep();
        const std::wstring nothing = again.Words(L"In time", L"on notes");
        plugin->Traverse(false);
        load(user3);
        plugin->GridInWindow(16, false);
        const std::wstring refused = plugin->SnapInWindow().Words(L"Snap to grid", L"on the grid");
        plugin->EndStep();
        Change one;
        one.changed = true;
        one.lines = 1;
        one.largest_ms = 12.5f;
        Change tiny = one;
        tiny.lines = 2;
        tiny.largest_ms = 0.04f;
        Change still;
        still.changed = true;
        const bool right = first.changed && first.lines == 7 && moved == expected && !again.changed && nothing == L"In time: nothing to change."
            && refused == L"A loop is no whole number of grid steps: choose another grid."
            && one.Words(L"Snap to grid", L"on the grid") == L"Snap to grid: 1 line moved by 12.5 ms."
            && tiny.Words(L"In time", L"on notes") == L"In time: 2 lines moved by less than 0.1 ms."
            && still.Words(L"In time", L"on notes") == L"In time: on notes now, nothing moved."
            && still.Words(L"Snap to grid", L"on the grid") == L"Snap to grid: on the grid now, nothing moved.";
        Report(right,
               "G12 the words over the graph: In time on U1 \"%ls\"; again \"%ls\"; a loop of a quarter triplet on 1/16 \"%ls\"; one line "
               "\"%ls\"; under 0.1 ms \"%ls\"; on notes with nothing moved \"%ls\"",
               moved.c_str(), nothing.c_str(), refused.c_str(), one.Words(L"Snap to grid", L"on the grid").c_str(),
               tiny.Words(L"In time", L"on notes").c_str(), still.Words(L"In time", L"on notes").c_str());
    }

    // ---- G15, G07 and G12 in the window's words: Revert to factory (3.9), the notes' list and TIME's tip (3.5), the kept
    // value of a parameter with its note -------------------------------------------------------------------------------------
    {
        const int rhythm5 = PlaceOfNumber(732);
        const bool revert_words = RevertWords(rhythm5, false) == L"Revert to factory" && RevertWords(rhythm5, true) == L"Revert 71 to factory"
            && RevertWords(user1, false) == L"U1 back to the saved" && RevertWords(user1, true) == L"U1 back to the saved"
            && std::wstring(RevertTip(rhythm5)) == L"Discard edits and restore the factory preset."
            && std::wstring(RevertTip(user1)) == L"Discard edits and restore the stored preset.";

        // The notes' list: a whole note on TIME at 40 BPM is 6000 ms, more than a group of eight holds (5890): halved,
        // as it plays - Resolve gives the same 3000 ms. On a group of two (1430) three times: 750 ms, "1/8". At 120 it
        // fits. A TAP's note longer than its loop stays as it was: grey, not halved.
        const ud::Patch rhythm = PatchOf("732");
        Tempo whole;
        whole.bpm = 40.0f;
        whole.time[0] = static_cast<std::uint8_t>(NoteOfFraction(1, 1));
        const float played = Resolve(rhythm, whole, 40.0, rhythm5).band[0].time_ms;
        const NoteWords slow = WordsOfNote(Field::Time, NoteOfFraction(1, 1), 40.0, LongestTimeMs(rhythm, 0));
        const NoteWords short_group = WordsOfNote(Field::Time, NoteOfFraction(1, 1), 40.0, 1430.0f);
        const NoteWords fits = WordsOfNote(Field::Time, NoteOfFraction(1, 1), 120.0, LongestTimeMs(rhythm, 0));
        const NoteWords tap = WordsOfNote(Field::Tap, NoteOfFraction(1, 1), 120.0, 1000.0f);
        const bool list_words = played == 3000.0f && slow.halvings == 1 && std::wstring(slow.name) == L"1  \u00bd"
            && std::wstring(slow.amount) == L"3000" && !slow.too_long && short_group.halvings == 3
            && std::wstring(short_group.name) == L"1  1/8" && std::wstring(short_group.amount) == L"750" && fits.halvings == 0
            && std::wstring(fits.name) == L"1" && std::wstring(fits.amount) == L"2000" && tap.halvings == 0 && tap.too_long
            && std::wstring(tap.name) == L"1" && HalvedMark(2) == L"\u00bc"
            && std::wstring(kHalvedTip).rfind(L"\u00bd - does not fit at this tempo", 0) == 0;

        // The kept value of a parameter (the right button's "The factory's value"): 732's TIME, made a number, gets the
        // factory's note 1/2 back - 732 as the factory has it; a TAP made a note gets its number back, no note; FEEDBACK
        // as before. One step of Undo each.
        load(rhythm5);
        plugin->NoteInWindow(0, Field::Time, 0);
        plugin->EndStep();
        const bool made_number = plugin->tempo_view(rhythm5).time[0] == 0 && plugin->edited(rhythm5);
        const int steps = plugin->HistoryCount(false);
        plugin->StoredInWindow(0, Field::Time);
        plugin->EndStep();
        const bool note_back = plugin->tempo_view(rhythm5).time[0] == NoteOfFraction(1, 2) && !plugin->edited(rhythm5)
            && plugin->HistoryCount(false) == steps + 1;
        plugin->NoteInWindow(3, Field::Tap, NoteOfFraction(1, 8));
        plugin->EndStep();
        const bool tap_note = plugin->tempo_view(rhythm5).tap[3] != 0;
        plugin->StoredInWindow(3, Field::Tap);
        plugin->EndStep();
        const bool number_back = tap_note && plugin->tempo_view(rhythm5).tap[3] == 0 && !plugin->edited(rhythm5)
            && plugin->patch_view(rhythm5).band[3].tap == FactoryPatch(rhythm5).band[3].tap;
        plugin->EditInWindow(0, Field::Feedback, 5.0f, true, true);    // the group's FEEDBACK: its head's, line 1
        plugin->EndStep();
        const float set_feedback = plugin->patch_view(rhythm5).band[0].feedback;
        plugin->StoredInWindow(0, Field::Feedback);
        plugin->EndStep();
        const float factory_feedback = FactoryPatch(rhythm5).band[0].feedback;
        const bool plain_back = set_feedback == 5.0f && factory_feedback != 5.0f && !plugin->edited(rhythm5)
            && plugin->patch_view(rhythm5).band[0].feedback == factory_feedback;
        const bool undone = plugin->Traverse(false) && plugin->patch_view(rhythm5).band[0].feedback == 5.0f;
        plugin->RevertInWindow(rhythm5);
        plugin->EndStep();
        Report(revert_words && list_words && made_number && note_back && number_back && plain_back && undone,
               "G15 Revert's words: \"%ls\" on 732, \"%ls\" in its row, \"%ls\" on U1; tips by kind (%d). G07 the notes' list: a whole "
               "note at 40 BPM halved %d time(s), marked 1/2, %ls ms - as it plays, %.0f ms; on a group of two \"%ls\" %ls; at 120 \"%ls\" %ls; a TAP longer "
               "than its loop grey (%d) (%d). The factory's value: 732's TIME made a number gets its note 1/2 back, the preset as the "
               "factory's, one step (%d); a TAP's note its number (%d); FEEDBACK (%d); Undo (%d)",
               RevertWords(rhythm5, false).c_str(), RevertWords(rhythm5, true).c_str(), RevertWords(user1, false).c_str(), revert_words,
               slow.halvings, slow.amount, static_cast<double>(played), short_group.name, short_group.amount, fits.name, fits.amount,
               tap.too_long, list_words, made_number && note_back, number_back, plain_back, undone);
    }

    // ---- G07: the rule of memory, on the factory's notes -----------------------------------------------------------------
    {
        int halved = 0, all = 0, fits = 0, fits_all = 0;
        std::string seen;
        for (int at = 0; at < factory_tempo::kRecordCount; ++at) {
            const factory_tempo::Record& record = factory_tempo::kRecords[at];
            const int place = PlaceOfNumber(record.number);
            const ud::Patch& patch = FactoryPatch(place);
            const Tempo tempo = FactoryTempo(place);
            for (const double bpm : {30.0, 40.0, 60.0, 80.0, 100.0, 140.0, 180.0}) {
                const ud::Patch played = Resolve(patch, tempo, bpm, place);
                for (int loop = 0; loop < record.loops; ++loop) {
                    const int band = record.loop[loop].band;
                    const double note = 240000.0 * record.loop[loop].numerator / record.loop[loop].denominator / bpm;
                    const double longest = LongestTimeMs(patch, band);
                    if (note <= longest) {
                        ++fits_all;
                        fits += played.band[band].time_ms == static_cast<float>(note) ? 1 : 0;
                        continue;
                    }
                    ++all;
                    double want = note;
                    int halvings = 0;
                    while (want > longest) {
                        want *= 0.5;
                        ++halvings;
                    }
                    const bool good = played.band[band].time_ms == static_cast<float>(want);
                    halved += good ? 1 : 0;
                    if (!good || seen.size() < 140) {
                        char one[64];
                        std::snprintf(one, sizeof(one), " %d@%.0f:%.0f/%d", record.number, bpm, note, 1 << halvings);
                        if (!good || record.number == 713 || record.number == 632) seen += one;
                    }
                }
            }
        }
        // A TAP on a note keeps its place in the loop halved: 713 at 60 BPM, its loop of a dotted whole (6000 ms) halved to
        // 3000, a TAP of a quarter (1000 ms) halved with it to 500 - a sixth of the loop, as a quarter is of a dotted whole.
        const int rhythm3 = PlaceOfNumber(713);
        Tempo tap_note = FactoryTempo(rhythm3);
        tap_note.tap[1] = static_cast<std::uint8_t>(NoteOfFraction(1, 4));
        const ud::Patch with_tap = Resolve(FactoryPatch(rhythm3), tap_note, 60.0, rhythm3);
        const bool tap_halved = with_tap.band[0].time_ms == 3000.0f && with_tap.band[1].tap == static_cast<float>(100.0 * 500.0 / 3000.0);
        // A user's note too long is halved too (the author's decision 5.11): U4's loop of 1/2 at 30 BPM - 4000 ms, its group
        // of two holding 1430 - plays 1000 ms; at 90 BPM (1333 ms) it fits.
        const ud::Patch u4_slow = Resolve(u4, mixed, 30.0, user4);
        const ud::Patch u4_fits = Resolve(u4, mixed, 90.0, user4);
        const bool user_halved = u4_slow.band[0].time_ms == 1000.0f && u4_fits.band[0].time_ms == static_cast<float>(240000.0 / 2.0 / 90.0);
        Report(halved == all && all > 0 && fits == fits_all && tap_halved && user_halved,
               "G07 the factory's loops on notes at 30 ... 180 BPM: a note too long for its group's memory halved until it fits %d/%d "
               "(%s ...), the others the note itself %d/%d; a TAP on a note halved with its loop (713 at 60: loop %.1f ms, TAP %.4f %%) (%d); "
               "a user's note too long halved too - U4's 1/2 at 30 BPM %.1f ms, at 90 %.1f (%d)",
               halved, all, seen.c_str(), fits, fits_all, static_cast<double>(with_tap.band[0].time_ms), static_cast<double>(with_tap.band[1].tap),
               tap_halved, static_cast<double>(u4_slow.band[0].time_ms), static_cast<double>(u4_fits.band[0].time_ms), user_halved);
    }

    // ---- 3.2: In time on an edit of a rhythmic factory patch kept by an old project (120, no notes), and on one of
    // Allan Holdsworth's patches - saved to a user slot, the factory's data untouched (G02) --------------------------------
    {
        const int rhythm5 = PlaceOfNumber(732);
        load(rhythm5);
        plugin->NoteInWindow(0, Field::Time, 0);    // what a project of 0.6 or 0.7 keeps of it: no notes - its loop at
        plugin->EndStep();                          // 1150 ms, as a number ...
        plugin->TempoInWindow(120.0f);              // ... and 120
        plugin->EndStep();
        const bool as_old = plugin->edited(rhythm5) && plugin->tempo_view(rhythm5).time[0] == 0 && plugin->patch_view(rhythm5).band[0].time_ms == 1150.0f;
        plugin->InTimeInWindow();
        plugin->EndStep();
        const Tempo factory_tempo = FactoryTempo(rhythm5);
        const bool factory_again = SameDraft(*plugin, rhythm5, FactoryPatch(rhythm5), factory_tempo) && !plugin->edited(rhythm5)
            && Resolve(plugin->patch_view(rhythm5), plugin->tempo_view(rhythm5), factory_tempo.bpm, rhythm5).band[0].time_ms == 1150.0f;
        // 732 with a note of the user's (1/4 instead of its 1/2): in time already - In time changes nothing, no step.
        plugin->NoteInWindow(0, Field::Time, NoteOfFraction(1, 4));
        plugin->EndStep();
        const ud::Patch own_note = plugin->patch_view(rhythm5);
        const Tempo own_tempo = plugin->tempo_view(rhythm5);
        const int steps_before = plugin->HistoryCount(false);
        plugin->InTimeInWindow();
        plugin->EndStep();
        const bool own_note_kept = own_tempo.time[0] == NoteOfFraction(1, 4) && SameDraft(*plugin, rhythm5, own_note, own_tempo)
            && plugin->HistoryCount(false) == steps_before;
        plugin->RevertInWindow(rhythm5);
        plugin->EndStep();
        // 732 with its loop set by the user to 860 ms at its own tempo (104.35 BPM): In time gives the nearest note - a
        // dotted quarter, 862.5 ms -, not the factory's 1/2, and the tempo stays; the same when Host sync is switched on
        // (R-22). The factory's 1/2 and tempo are for a loop of the factory's 1150 ms, as above.
        const auto own_loop = [&]() {
            load(rhythm5);
            plugin->NoteInWindow(0, Field::Time, 0);
            plugin->EndStep();
            plugin->EditInWindow(0, Field::Time, 860.0f, true, true);
            plugin->EndStep();
            return plugin->patch_view(rhythm5).band[0].time_ms == 860.0f && plugin->tempo_view(rhythm5).time[0] == 0
                && plugin->tempo_view(rhythm5).bpm == factory_tempo.bpm;
        };
        const auto nearest_kept = [&]() {
            const Tempo& now = plugin->tempo_view(rhythm5);
            return now.time[0] == NoteOfFraction(3, 8) && now.bpm == factory_tempo.bpm
                && plugin->patch_view(rhythm5).band[0].time_ms == static_cast<float>(NoteMs(NoteOfFraction(3, 8), factory_tempo.bpm));
        };
        const bool set_860 = own_loop();
        plugin->InTimeInWindow();
        plugin->EndStep();
        const bool in_time_860 = set_860 && nearest_kept();
        const bool set_again = own_loop();
        plugin->SyncInWindow(true);
        plugin->EndStep();
        const bool sync_860 = set_again && nearest_kept();
        plugin->SyncInWindow(false);
        plugin->EndStep();
        // The same loop at the user's tempo of 110 BPM: the nearest note there (3/8, 818.2 ms), 110 kept.
        const bool set_110 = own_loop();
        plugin->TempoInWindow(110.0f);
        plugin->EndStep();
        plugin->InTimeInWindow();
        plugin->EndStep();
        const Tempo& at_110 = plugin->tempo_view(rhythm5);
        const bool own_tempo_kept = set_110 && at_110.bpm == 110.0f && at_110.time[0] == NoteOfFraction(3, 8)
            && plugin->patch_view(rhythm5).band[0].time_ms == static_cast<float>(NoteMs(NoteOfFraction(3, 8), 110.0));
        plugin->RevertInWindow(rhythm5);
        plugin->EndStep();

        int holdsworth = -1;
        for (int place = 0; place < 27 && holdsworth < 0; ++place) {
            const ud::Patch& patch = FactoryPatch(place);
            for (int band = 0; band < ud::kBands; ++band) {
                if (ud::GroupHead(patch, band) == band && GroupSounds(patch, band) && patch.band[band].time_ms >= 62.5f) holdsworth = place;
            }
        }
        bool applied = false, saved = false, untouched = false;
        if (holdsworth >= 0) {
            const ud::Patch factory = FactoryPatch(holdsworth);
            load(holdsworth);
            const auto change = plugin->InTimeInWindow();
            plugin->EndStep();
            applied = change.lines > 0 && plugin->edited(holdsworth) && AnyNote(plugin->tempo_view(holdsworth));
            const Tempo with_notes = plugin->tempo_view(holdsworth);
            const ud::Patch with_patch = plugin->patch_view(holdsworth);
            const int slot = kUserFirst + 9;
            saved = plugin->SaveInWindow(holdsworth, slot, L"In time") && plugin->user_used(slot)
                && SameTempo(plugin->StoredTempo(slot), with_notes) && SamePatch(plugin->Stored(slot), with_patch);
            load(holdsworth);
            untouched = SamePatch(FactoryPatch(holdsworth), factory) && SameDraft(*plugin, holdsworth, factory, Tempo{}) && !plugin->edited(holdsworth);
        }
        Report(as_old && factory_again && own_note_kept && in_time_860 && sync_860 && own_tempo_kept && holdsworth >= 0 && applied && saved
                   && untouched,
               "3.2 In time on 732 kept by an old project (120 BPM, its loop 1150 ms as a number) (%d): the factory's note and tempo again, "
               "1150 ms at that tempo, not edited (%d); on 732 with the user's note 1/4: nothing changes, no step (%d); on 732 with the user's "
               "loop of 860 ms at 104.35 BPM: the nearest note, a dotted quarter (862.5 ms), the tempo kept - In time (%d), Host sync "
               "switched on (%d); at the user's 110 BPM: 3/8 there, 110 kept (%d) (R-22); on Holdsworth's %d: its loops onto notes, "
               "edited (%d), saved to U10 with them (%d), the factory's patch as it was - no tempo, no notes (%d)",
               as_old, factory_again, own_note_kept, in_time_860, sync_860, own_tempo_kept, holdsworth >= 0 ? NumberOf(holdsworth) : 0, applied,
               saved, untouched);
    }

    // ---- G15: Revert of a factory patch ------------------------------------------------------------------------------------
    {
        const int rhythm5 = PlaceOfNumber(732);
        load(rhythm5);
        const ud::Patch factory = FactoryPatch(rhythm5);
        const Tempo factory_tempo = FactoryTempo(rhythm5);
        const bool loaded_as_factory = SameDraft(*plugin, rhythm5, factory, factory_tempo) && !plugin->edited(rhythm5);
        plugin->EditInWindow(3, Field::Tap, 40.0f, true, true);       // snapped back to 37.5 % below ...
        plugin->EndStep();
        plugin->EditInWindow(0, Field::Feedback, 7.0f, true, true);   // ... this edit stays
        plugin->EndStep();
        plugin->GridInWindow(32, false);
        plugin->SnapInWindow();
        plugin->EndStep();
        const ud::Patch edited = plugin->patch_view(rhythm5);
        const Tempo edited_tempo = plugin->tempo_view(rhythm5);
        const bool was_edited = plugin->edited(rhythm5);
        plugin->RevertInWindow(rhythm5);
        plugin->EndStep();
        const bool reverted = SameDraft(*plugin, rhythm5, factory, factory_tempo) && !plugin->edited(rhythm5);
        const bool one_step = plugin->Traverse(false) && SameDraft(*plugin, rhythm5, edited, edited_tempo);
        plugin->Traverse(true);
        Report(loaded_as_factory && was_edited && reverted && one_step,
               "G15 732 loaded: the factory's patch, its tempo %.2f and note (%d); a TAP and FEEDBACK edited, snapped to 1/32 (%d); Revert: the "
               "factory's values, tempo and notes, not edited (%d); one Undo back to the edit (%d)",
               static_cast<double>(factory_tempo.bpm), loaded_as_factory, was_edited, reverted, one_step);
    }

    // ---- G17: Host sync switched on in the window ------------------------------------------------------------------------
    {
        plugin->GridInWindow(16, false);
        load(user1);
        const ud::Patch before = plugin->patch_view(user1);
        const Tempo tempo_before = plugin->tempo_view(user1);
        const bool sync_before = plugin->sync_host();
        plugin->SyncInWindow(true);
        plugin->EndStep();
        int on_notes = 0;
        for (int band = 0; band < ud::kBands; ++band) {
            if (before.band[band].time_ms >= 62.5f) on_notes += plugin->tempo_view(user1).time[band] != 0 ? 1 : 0;
        }
        const bool short_kept = plugin->tempo_view(user1).time[7] == 0;
        const bool synced = plugin->sync_host();
        const bool undone = plugin->Traverse(false) && SameDraft(*plugin, user1, before, tempo_before) && plugin->sync_host() == sync_before;
        // Nothing moves: loaded with Host sync on, another preset chosen, Host sync off.
        plugin->SyncInWindow(true);
        plugin->EndStep();
        load(user4);
        const bool mixed_kept = SameTempo(plugin->tempo_view(user4), mixed) && plugin->patch_view(user4).band[2].time_ms == 432.0f;
        const Tempo user1_now = plugin->tempo_view(user1);
        plugin->SyncInWindow(false);
        plugin->EndStep();
        const bool off_keeps = SameTempo(plugin->tempo_view(user1), user1_now) && SameTempo(plugin->tempo_view(user4), mixed);
        // An edit of 732 on its notes at a tempo of the user's (110): in time already - Host sync on moves nothing, the
        // tempo stays the user's.
        const int rhythm5 = PlaceOfNumber(732);
        load(rhythm5);
        plugin->TempoInWindow(110.0f);
        plugin->EndStep();
        const ud::Patch at_110 = plugin->patch_view(rhythm5);
        const Tempo tempo_110 = plugin->tempo_view(rhythm5);
        plugin->SyncInWindow(true);
        plugin->EndStep();
        const bool user_tempo_kept = tempo_110.bpm == 110.0f && SameDraft(*plugin, rhythm5, at_110, tempo_110);
        plugin->SyncInWindow(false);
        plugin->EndStep();
        plugin->RevertInWindow(rhythm5);
        plugin->EndStep();
        // The factory's others stay: 011 (Holdsworth) and 732 (already on its notes).
        bool factory_kept = true;
        std::string moved;
        for (const int number : {11, 233, 732, 711, 431}) {
            const int place = PlaceOfNumber(number);
            load(place);
            const ud::Patch patch = plugin->patch_view(place);
            const Tempo tempo = plugin->tempo_view(place);
            plugin->SyncInWindow(true);
            plugin->EndStep();
            const bool kept = SameDraft(*plugin, place, patch, tempo) && !plugin->edited(place);
            if (!kept) {
                moved += " " + std::to_string(number) + (SamePatch(plugin->patch_view(place), patch) ? "" : ": patch")
                    + (SameTempo(plugin->tempo_view(place), tempo) ? "" : ": tempo") + (plugin->edited(place) ? ": edited" : "");
            }
            factory_kept = factory_kept && kept;
            plugin->SyncInWindow(false);
            plugin->EndStep();
        }
        Report(!sync_before && synced && on_notes == 7 && short_kept && undone && mixed_kept && off_keeps && user_tempo_kept && factory_kept,
               "G17 Host sync switched on in the window on U1 (ms): its seven loops of 1/32 or longer onto notes, the short one kept "
               "(%d/7, %d); one Undo gives back Host sync off and the milliseconds (%d); loading U4 with Host sync on moves nothing (%d); "
               "Host sync off moves nothing (%d); 732 on its notes at the user's 110 BPM: nothing moves, the tempo stays (%d); 011, 233, "
               "732, 711 and 431 stay as they are (%d%s)",
               on_notes, short_kept, undone, mixed_kept, off_keeps, user_tempo_kept, factory_kept, moved.c_str());
    }


    // ---- G18 (3.10, LM-02): the user patches a project brings keep the project's names ---------------------------------
    // Another computer's bank: U1 511 "Bank U1", U7 431 "Bank U7", U15 923 "Bank U15". The project: U1 active, its own patch
    // at 96 BPM, and U7 edited - named "Project U1" and "Project U7".
    {
        const fs::path other_bank = folder / "g18" / "user.bank";
        fs::create_directories(other_bank.parent_path());
        fs::remove(other_bank);
        fs::remove(fs::path(other_bank.string() + ".bak"));
        const int u1 = kUserFirst, u7 = kUserFirst + 6, u15 = kUserFirst + 14;
        {
            UserBank written;
            bool known = false;
            std::uint64_t stamp = 0;
            const struct { int index; const wchar_t* name; const char* patch; } slots[] = {{0, L"Bank U1", "511"}, {6, L"Bank U7", "431"}, {14, L"Bank U15", "923"}};
            for (const auto& slot : slots) {
                ChangeBank(other_bank.wstring(), known, slot.index, UserSlot{}, BankAction::Save, UserSlot{true, slot.name, PatchOf(slot.patch), Tempo{}},
                           written, stamp);
            }
        }
#if defined(_WIN32)
        SetEnvironmentVariableW(L"MULTITAP_USER_BANK", other_bank.wstring().c_str());
#else
        setenv("MULTITAP_USER_BANK", other_bank.string().c_str(), 1);
#endif
        ud::Patch project_u1 = PatchOf("533");
        project_u1.band[1].time_ms = 250.0f;
        ud::Patch project_u7 = PatchOf("313");
        project_u7.band[3].feedback = 6.5f;
        Tempo at_96;
        at_96.bpm = 96.0f;
        const auto project_of = [&](const ud::Patch& one, const Tempo& one_tempo, const ud::Patch& seven) {
            Kept kept;
            kept.place = u1;
            kept.edited_places = {u1, u7};
            kept.edited_patches = {one, seven};
            kept.edited_tempos = {one_tempo, Tempo{}};
            kept.named_places = {u1, u7};
            kept.names = {L"Project U1", L"Project U7"};
            return StateOf(kept);
        };
        const auto project = project_of(project_u1, at_96, project_u7);
        const auto bank_before = FileOf(other_bank);
        const std::vector<std::pair<int, std::wstring>> project_names = {{u1, L"Project U1"}, {u7, L"Project U7"}};

        // Opened: the project's names and patches; U15 the bank's; the bank not written. Saved: the project's names;
        // opened again, the same state.
        DirtyCounter g_counter;                     // outlives g, which holds it once attached
        auto g = std::make_unique<Plugin>();
        const bool given = GiveState(*g, project);
        const bool shown = g->UserName(u1) == L"Project U1" && g->UserName(u7) == L"Project U7" && g->UserName(u15) == L"Bank U15";
        const bool sounds = SamePatch(g->patch_view(u1), project_u1) && SameTempo(g->tempo_view(u1), at_96) && SamePatch(g->patch_view(u7), project_u7);
        const bool starred = g->edited(u1) && g->edited(u7) && !g->edited(u15);
        const auto saved = TakeState(*g);
        auto reopened = std::make_unique<Plugin>();
        const bool cycle = GiveState(*reopened, saved) && TakeState(*reopened) == saved && NamesIn(saved) == project_names;
        reopened.reset();
        Report(given && shown && sounds && starred && cycle && FileOf(other_bank) == bank_before,
               "G18 a project with U1 active and U7 edited, named \"Project U1\" and \"Project U7\", opened with a bank whose U1 and U7 are "
               "other patches named \"Bank U1\" and \"Bank U7\": shown \"%s\", \"%s\", U15 \"%s\" from the bank (%d); the project's patches "
               "and tempo (%d); U1 and U7 edited, U15 not (%d); saved with the project's names, opened again the same state (%d); the bank "
               "not written (%d)",
               Narrow(g->UserName(u1)).c_str(), Narrow(g->UserName(u7)).c_str(), Narrow(g->UserName(u15)).c_str(), shown, sounds, starred, cycle,
               FileOf(other_bank) == bank_before);

        // The bank's own U1 and U7 under other names in the project: the bank's slots - its names, no edits; saved, the bank's
        // name for U1 (active), U7 not kept at all; an edit then shows the bank's name, starred (R-19).
        auto same = std::make_unique<Plugin>();
        const auto same_project = project_of(same->Stored(u1), same->StoredTempo(u1), same->Stored(u7));
        const bool same_given = GiveState(*same, same_project);
        const bool same_shown = same->UserName(u1) == L"Bank U1" && same->UserName(u7) == L"Bank U7" && !same->edited(u1) && !same->edited(u7);
        const std::vector<std::pair<int, std::wstring>> bank_u1 = {{u1, L"Bank U1"}};
        const bool same_kept = NamesIn(TakeState(*same)) == bank_u1;
        same->EditInWindow(0, Field::Feedback, 7.3f, true, true);
        same->EndStep();
        const bool edited_bank_name = same->UserName(u1) == L"Bank U1" && same->edited(u1);
        same.reset();
        Report(same_given && same_shown && same_kept && edited_bank_name,
               "G18 the bank's own U1 and U7 under the project's names: the bank's slots - \"Bank U1\", \"Bank U7\", no edits (%d); saved "
               "with the bank's name, U7 not kept (%d); U1 edited then: \"Bank U1\", starred (%d) (R-19)",
               same_shown, same_kept, edited_bank_name);
        // An old project whose active U1 is the bank's patch under the name it had then, "Old U1"; the slot renamed in the
        // bank since, "Bank U1": the bank's new name, no edit, saved with it (R-19).
        {
            auto old = std::make_unique<Plugin>();
            Kept kept;
            kept.place = u1;
            kept.edited_places = {u1};
            kept.edited_patches = {old->Stored(u1)};
            kept.edited_tempos = {old->StoredTempo(u1)};
            kept.named_places = {u1};
            kept.names = {L"Old U1"};
            const bool old_given = GiveState(*old, StateOf(kept));
            const std::wstring shown_old = old->UserName(u1);
            const bool old_right = old_given && shown_old == L"Bank U1" && !old->edited(u1) && NamesIn(TakeState(*old)) == bank_u1;
            Report(old_right,
                   "G18 an old project opened after its active slot was renamed in the bank (\"Old U1\" then, \"Bank U1\" now, the same "
                   "patch): \"%s\", no edit, saved with the bank's new name (%d) (R-19)",
                   Narrow(shown_old).c_str(), old_right);
        }

        // A/B and the history keep the name with the patch: U1 compared with U15 chosen on B, back to A; U15 chosen in the
        // browser, then Undo.
        g->SelectSide(true);
        g->EndStep();
        g->LoadPresetInWindow(u15);
        g->EndStep();
        const bool b_reset = g->UserName(u1) == L"Bank U1";
        g->SelectSide(false);
        g->EndStep();
        const bool back_on_a = g->shown_place() == u1 && g->UserName(u1) == L"Project U1" && SamePatch(g->patch_view(u1), project_u1) && g->edited(u1);
        g->LoadPresetInWindow(u15);
        g->EndStep();
        const bool left = g->UserName(u1) == L"Bank U1" && !g->edited(u1);
        const bool undone = g->Traverse(false) && g->shown_place() == u1 && g->UserName(u1) == L"Project U1" && SamePatch(g->patch_view(u1), project_u1);
        Report(b_reset && back_on_a && left && undone,
               "G18 the name goes with the project's patch: U1 left for U15 on B is the bank's again (%d), back on A the project's patch and "
               "name (%d); U15 chosen in the browser - U1 the bank's (%d) -, one Undo: the project's U1 and its name (%d)",
               b_reset, back_on_a, left, undone);

        // Revert: the bank's patch, tempo and name, one step of Undo; Redo again. Save: the bank gets the project's patch,
        // tempo and name, its .bak made. Rename of U7, still edited: the name shown is the new one.
        g->RevertInWindow(u1);
        g->EndStep();
        const bool reverted = g->UserName(u1) == L"Bank U1" && SamePatch(g->patch_view(u1), PatchOf("511")) && !g->edited(u1);
        const bool revert_undone = g->Traverse(false) && g->UserName(u1) == L"Project U1" && SamePatch(g->patch_view(u1), project_u1) && g->edited(u1);
        const bool revert_redone = g->Traverse(true) && g->UserName(u1) == L"Bank U1" && !g->edited(u1);
        g->Traverse(false);
        const bool saved_ok = g->SaveInWindow(u1, u1, g->UserName(u1));
        const UserSlot in_bank = g->SavedSlot(u1);
        const bool bank_has = saved_ok && in_bank.name == L"Project U1" && SamePatch(in_bank.patch, project_u1) && SameTempo(in_bank.tempo, at_96)
            && fs::exists(fs::path(other_bank.string() + ".bak")) && g->UserName(u1) == L"Project U1" && !g->edited(u1);
        Attach(*g, g_counter);
        const int dirty_before_rename = g_counter.dirty;
        const bool renamed = g->RenameInWindow(u7, L"Renamed U7") && g->UserName(u7) == L"Renamed U7" && g->SavedSlot(u7).name == L"Renamed U7"
            && g->edited(u7) && SamePatch(g->patch_view(u7), project_u7);
        const bool rename_dirty = g_counter.dirty > dirty_before_rename;     // the project keeps U7's version, renamed (R-20)
        const int dirty_before_plain = g_counter.dirty;
        const bool plain_renamed = g->RenameInWindow(u15, L"Renamed U15") && g->UserName(u15) == L"Renamed U15" && !g->edited(u15)
            && g_counter.dirty == dirty_before_plain;                         // the bank's alone: the project has not changed
        // The project's U7 - its own name still - saved under another name: that name is shown, and it is no edit any more.
        auto saver = std::make_unique<Plugin>();
        const bool saved_as = GiveState(*saver, project) && saver->UserName(u7) == L"Project U7" && saver->SaveInWindow(u7, u7, L"Saved U7")
            && saver->UserName(u7) == L"Saved U7" && saver->SavedSlot(u7).name == L"Saved U7" && !saver->edited(u7);
        saver.reset();
        g->RefreshBank(true);
        Report(reverted && revert_undone && revert_redone && bank_has && renamed && rename_dirty && plain_renamed && saved_as,
               "G18 Revert of U1: the bank's patch and name \"Bank U1\", not edited (%d); one Undo: the project's again (%d); Redo (%d). Save "
               "of U1: the bank holds the project's patch, 96 BPM and \"Project U1\", .bak made, not edited (%d). Rename of U7: \"Renamed U7\" "
               "shown and in the bank, the project's patch still an edit (%d), the project marked changed (%d, R-20); Rename of U15, as the "
               "bank has it: not marked (%d); U7 saved as \"Saved U7\": that name shown, no edit (%d)",
               reverted, revert_undone, revert_redone, bank_has, renamed, rename_dirty, plain_renamed, saved_as);

        // On the computer that saved it: U1 as the bank has it, under the bank's name - no edit. Renamed in the bank by another
        // copy of the plug-in: this one follows, its name too. In another copy, the project's own version of U1 under the
        // bank's name: an edit, U1 renamed there, the edit undone - the version under its new name, not an old one.
        {
            const auto as_the_bank = [&](Plugin& one) {
                Kept kept;
                kept.place = u1;
                kept.edited_places = {u1};
                kept.edited_patches = {one.Stored(u1)};
                kept.edited_tempos = {one.StoredTempo(u1)};
                kept.named_places = {u1};
                kept.names = {one.UserName(u1)};
                return GiveState(one, StateOf(kept)) && !one.edited(u1);
            };
            auto there = std::make_unique<Plugin>();
            const std::wstring bank_name = there->UserName(u1);
            const bool opened_there = as_the_bank(*there) && there->UserName(u1) == bank_name;
            UserBank written;
            bool known = false;
            std::uint64_t stamp = 0;
            UserSlot request;
            request.name = L"Elsewhere U1";
            const bool elsewhere = ChangeBank(other_bank.wstring(), known, 0, there->SavedSlot(u1), BankAction::Rename, request, written, stamp)
                == BankResult::Ok;
            there->RefreshBank(true);
            const bool follows = elsewhere && there->UserName(u1) == L"Elsewhere U1" && !there->edited(u1);
            const std::wstring followed = there->UserName(u1);
            there.reset();
            // The project's own version of U1 - FEEDBACK changed - under the bank's name of now.
            auto here = std::make_unique<Plugin>();
            Kept edited_kept;
            ud::Patch own_u1 = here->Stored(u1);
            own_u1.band[0].feedback = 7.3f;
            edited_kept.place = u1;
            edited_kept.edited_places = {u1};
            edited_kept.edited_patches = {own_u1};
            edited_kept.edited_tempos = {here->StoredTempo(u1)};
            edited_kept.named_places = {u1};
            edited_kept.names = {here->UserName(u1)};
            const bool opened_here = GiveState(*here, StateOf(edited_kept)) && here->UserName(u1) == L"Elsewhere U1" && here->edited(u1);
            here->EditInWindow(0, Field::Feedback, 3.0f, true, true);
            here->EndStep();
            const bool renamed_here = here->RenameInWindow(u1, L"Here U1");
            const bool undone_here = renamed_here && here->Traverse(false) && here->UserName(u1) == L"Here U1" && here->edited(u1)
                && here->patch_view(u1).band[0].feedback == 7.3f;
            Report(opened_there && follows && opened_here && undone_here,
                   "G18 on the computer that saved it: U1 as the bank has it, its name \"%s\", no edit (%d); renamed in the bank by another "
                   "copy, it follows: \"%s\", no edit (%d); the project's own U1 under the bank's name: an edit, U1 renamed here, the edit "
                   "undone - the version before it under the new name \"%s\", starred (%d)",
                   Narrow(bank_name).c_str(), opened_there, Narrow(followed).c_str(), follows, Narrow(here->UserName(u1)).c_str(),
                   opened_here && undone_here);
        }

        g.reset();
    }

    // ---- EX-03 (the author's decision 24 of 23.12.2026): Delay Time goes from note to note; the window shows the note that
    // plays; Save as keeps it. 732, its loop on 1/2 at 104.35 - 1150 ms: C2 (Delay Time) in the five parts of its way shows and
    // saves 1/4, 1/4 Dot, 1/2, 1/2 Dot and 1 - notes still, at the preset's tempo. Expression alone, 712: the same steps shown,
    // the tempo untouched; both together their product. A loop in milliseconds (631) goes smoothly.
    {
        auto saver = std::make_unique<Plugin>();
        const int rhythm = PlaceOfNumber(732);
        const int u5 = kUserFirst + 4;
        struct Step {
            float position;
            double wholes;
            float ms;
        };
        constexpr Step kSteps[] = {{0.1f, 0.25, 575.0f}, {0.3f, 0.375, 862.5f}, {0.5f, 0.5, 1150.0f}, {0.7f, 0.75, 1725.0f}, {0.9f, 1.0, 2300.0f}};
        int shown = 0, saved_right = 0;
        std::string heard_words;
        for (const Step& step : kSteps) {
            saver->LoadPresetInWindow(rhythm);
            saver->EndStep();
            saver->SetupMacros(true);
            saver->ControlInWindow(1, step.position, true, true);
            saver->EndStep();
            Seen seen;
            saver->Look(seen);
            const bool shows = std::fabs(NoteWholes(seen.heard_note[0]) - step.wholes) < 1e-9 && std::fabs(seen.patch.band[0].time_ms - step.ms) < 0.02f
                && seen.bpm == seen.tempo.bpm;
            shown += shows ? 1 : 0;
            const bool saved = saver->SaveInWindow(rhythm, u5, L"Heard");
            const UserSlot heard = saver->SavedSlot(u5);
            saved_right += saved && std::fabs(NoteWholes(heard.tempo.time[0]) - step.wholes) < 1e-9
                && std::fabs(heard.patch.band[0].time_ms - step.ms) < 0.02f ? 1 : 0;
            heard_words += " " + std::to_string(NoteWholes(heard.tempo.time[0])).substr(0, 5) + "/" + std::to_string(heard.patch.band[0].time_ms).substr(0, 6);
        }
        Report(shown == 5 && saved_right == 5,
               "EX-03 732 with Delay Time (C2) in the five parts of its way: the window shows the note that plays (%d/5), Save as keeps it "
               "as a note (%d/5) - wholes/ms%s", shown, saved_right, heard_words.c_str());

        const int rhythm2 = PlaceOfNumber(712), smooth = PlaceOfNumber(631);
        saver->LoadPresetInWindow(rhythm2);
        saver->SetupMacros(false);
        saver->EndStep();
        const auto look = [&](float expression, float c2) {
            saver->ExpressionInWindow(expression, true, true);
            saver->ControlInWindow(1, c2, true, true);
            Seen seen;
            saver->Look(seen);
            return seen;
        };
        const Seen middle = look(0.5f, 0.5f), toe = look(1.0f, 0.5f), dotted = look(0.7f, 0.5f), product = look(0.3f, 0.7f);
        const bool notes = NoteWholes(middle.heard_note[0]) == 1.0 && NoteWholes(toe.heard_note[0]) == 2.0 && NoteWholes(dotted.heard_note[0]) == 1.5
            && std::fabs(toe.patch.band[0].time_ms / middle.patch.band[0].time_ms - 2.0f) < 1e-5f && product.heard_note[0] == 0
            && std::fabs(product.patch.band[0].time_ms / middle.patch.band[0].time_ms - 1.125f) < 1e-5f;
        const bool tempo_stays = middle.bpm == toe.bpm && middle.bpm == saver->tempo_view(rhythm2).bpm;
        saver->ControlInWindow(1, 0.5f, true, true);
        saver->LoadPresetInWindow(smooth);
        saver->EndStep();
        const Seen ms_middle = look(0.5f, 0.5f), ms_up = look(0.7f, 0.5f);
        const bool smoothly = std::fabs(ms_up.patch.band[0].time_ms / ms_middle.patch.band[0].time_ms - std::exp2(0.4f)) < 1e-4f && ms_up.heard_note[0] == 0;
        Report(notes && tempo_stays && smoothly,
               "EX-03 712 by Expression: 1, 1 Dot, 2 and, with C2, a length no note has (9/8: in ms) - %d; TEMPO stays %.1f (%d); 631 in "
               "milliseconds goes smoothly, %.1f -> %.1f ms (%d)",
               notes, static_cast<double>(toe.bpm), tempo_stays, static_cast<double>(ms_middle.patch.band[0].time_ms),
               static_cast<double>(ms_up.patch.band[0].time_ms), smoothly);
        saver.reset();
    }

    // ---- R-30, R-32 (the review of f2fb5b5, 23.12.2026): Save as writes what is heard ---------------------------------------
    // 732 with line 5 alone, at 120: a click's echo is timed before Save as, in the slot shown right after - the macros and
    // Expression are then in their middle: a shift that is in the patch is not made twice - and in another instance that has
    // the slot from the bank. R-30: what Expression does by its marks counts as what the macros do. R-32: a note halved to fit
    // the memory and moved by Delay Time is kept as the note that plays: the slot follows another tempo.
    {
        const int rhythm = PlaceOfNumber(732), slot = kUserFirst + 5;
        const int fourth = NoteOfFraction(1, 4), eighth = NoteOfFraction(1, 8), sixteenth = NoteOfFraction(1, 16);
        struct Setup {
            int note = 0;                           // line 5's TIME ...
            float ms = 250.0f;                      // ... or its milliseconds
            float c2 = 0.5f, expression = 0.5f;
            int tap = 0;                            // not 0: line 6 in its group, its TAP this note
            bool sync = false;
            int marks = -1;                         // of 732; -1: its own, Delay Time
            bool sounds = true;                     // false: no sound runs, the window works out what it shows
        };
        const auto single = [&](const Setup& setup) {
            auto plugin = std::make_unique<Plugin>();
            Kept kept;
            kept.place = rhythm;
            kept.expression = setup.expression;
            kept.sync = setup.sync;
            for (float& position : kept.position) position = 0.5f;
            if (setup.marks >= 0) kept.expression_marks[rhythm] = static_cast<std::uint16_t>(kMarksOwn | static_cast<unsigned>(setup.marks));
            ud::Patch patch = PatchOf("011");
            for (int band = 0; band < ud::kBands; ++band) {
                patch.band[band].on = band == 4 || (band == 5 && setup.tap != 0);
                patch.band[band].depth = patch.band[band].feedback = patch.band[band].pan = 0.0f;
                patch.band[band].tap = 100.0f;
                patch.band[band].group_first = patch.band[band].group_last = static_cast<std::uint8_t>(band + 1);
            }
            patch.band[4].time_ms = setup.ms;
            patch.direct_level = 0.0f;
            Tempo tempo;
            tempo.time[4] = static_cast<std::uint8_t>(setup.note);
            if (setup.tap != 0) {
                patch.band[4].group_last = 6;
                patch.band[5].group_first = 5;
                patch.band[5].group_last = 6;
                patch.band[5].level = 0.8f * patch.band[4].level;
                tempo.tap[5] = static_cast<std::uint8_t>(setup.tap);
            }
            kept.edited_places = {rhythm};
            kept.edited_patches = {patch};
            kept.edited_tempos = {tempo};
            GiveState(*plugin, StateOf(kept));
            plugin->SetupMacros(true);
            plugin->EndStep();
            plugin->ControlInWindow(1, setup.c2, true, true);
            plugin->EndStep();
            if (setup.sounds) StartSound(*plugin);
            return plugin;
        };
        /// Another instance with the slot as the bank has it, Host sync as given.
        const auto opened = [&](bool sync) {
            auto plugin = std::make_unique<Plugin>();
            Kept kept;
            kept.sync = sync;
            for (float& position : kept.position) position = 0.5f;
            GiveState(*plugin, StateOf(kept));
            plugin->LoadPresetInWindow(slot);
            plugin->EndStep();
            StartSound(*plugin);
            return plugin;
        };
        /// Save as in the window: the slot written, then shown, one step of Undo.
        const auto save_as = [&](Plugin& plugin) {
            const bool written = plugin.SaveInWindow(rhythm, slot, L"As heard");
            plugin.LoadPresetInWindow(slot);
            plugin.EndStep();
            return written;
        };

        struct Row {
            float c2, expression;
            int note;                               // that plays, and is to be kept
            double ms;                              // at 120
        };
        // The third is back where it was set: kept as that, with the milliseconds of then.
        const Row kRows[] = {{1.0f, 0.5f, fourth, 500.0}, {0.5f, 1.0f, fourth, 500.0}, {0.0f, 1.0f, eighth, 250.0}};
        for (const double host : {0.0, 120.0, 96.0}) {                      // 0: without Host sync
            int heard = 0, kept_right = 0, here = 0, elsewhere = 0, centred = 0, undone = 0, redone = 0, goes_on = 0;
            std::string words;
            for (const Row& row : kRows) {
                Setup setup;
                setup.note = eighth;
                setup.c2 = row.c2;
                setup.expression = row.expression;
                setup.sync = host > 0.0;
                const double bpm = host > 0.0 ? host : 120.0, ms = row.ms * 120.0 / bpm;
                auto plugin = single(setup);
                const auto before = AnswerOf(*plugin, bpm);
                Seen seen;
                plugin->Look(seen);
                heard += seen.heard_note[4] == row.note && std::fabs(EchoMs(before) - ms) < 1.0 ? 1 : 0;
                const bool written = save_as(*plugin);
                const UserSlot& saved = plugin->SavedSlot(slot);
                kept_right += written && saved.tempo.time[4] == row.note
                    && std::fabs(saved.patch.band[4].time_ms - (row.note == eighth ? 250.0 : ms)) < 0.01 ? 1 : 0;
                centred += plugin->shown_expression() == 0.5f && plugin->shown_position(1) == 0.5f ? 1 : 0;
                const auto after = AnswerOf(*plugin, bpm);
                here += SameAnswer(before, after) ? 1 : 0;
                const auto from_bank = AnswerOf(*opened(setup.sync), bpm);
                elsewhere += SameAnswer(before, from_bank) ? 1 : 0;
                words += " " + std::to_string(EchoMs(before)).substr(0, 5) + "/" + std::to_string(EchoMs(after)).substr(0, 5) + "/"
                    + std::to_string(EchoMs(from_bank)).substr(0, 5);
                // One Undo: the preset of before, its macros and Expression where they stood; Redo: the slot again.
                const bool back = plugin->Traverse(false) && plugin->shown_place() == rhythm && plugin->shown_expression() == row.expression
                    && plugin->shown_position(1) == row.c2;
                undone += back && SameAnswer(before, AnswerOf(*plugin, bpm)) ? 1 : 0;
                const bool forth = plugin->Traverse(true) && plugin->shown_place() == slot && plugin->shown_expression() == 0.5f;
                redone += forth && SameAnswer(before, AnswerOf(*plugin, bpm)) ? 1 : 0;
                // The slot has the mark: the heel halves its loop.
                plugin->ExpressionInWindow(0.0f, true, true);
                goes_on += std::fabs(EchoMs(AnswerOf(*plugin, bpm)) - 0.5 * ms) < 1.0 ? 1 : 0;
            }
            Report(heard == 3 && kept_right == 3 && here == 3 && elsewhere == 3 && centred == 3 && undone == 3 && redone == 3 && goes_on == 3,
                   "R-30 a 1/8 moved by C2 up, by Expression up, by C2 down and Expression up, %s: heard and shown (%d/3), kept as that note "
                   "(%d/3), the slot shown sounds the same (%d/3), macros and Expression in the middle (%d/3), from the bank elsewhere the "
                   "same (%d/3), Undo (%d/3) and Redo (%d/3), the pedal goes on in the slot (%d/3) - ms before/after/elsewhere%s",
                   host == 0.0 ? "without Host sync" : host == 120.0 ? "the host at 120" : "the host at 96", heard, kept_right, here, centred,
                   elsewhere, undone, redone, goes_on, words.c_str());
        }

        // What else its marks move goes along: FEEDBACK (C5) and DEPTH (C3) - and nothing where it moves nothing, or moves Morph.
        {
            Setup setup;
            setup.note = eighth;
            setup.expression = 0.8f;
            setup.marks = 1 << 4 | 1 << 2;
            auto plugin = single(setup);
            const auto before = AnswerOf(*plugin, 120.0);
            Seen seen;
            plugin->Look(seen);
            const float feedback = seen.patch.band[4].feedback, depth = seen.patch.band[4].depth;
            const bool written = save_as(*plugin);
            const UserSlot saved = plugin->SavedSlot(slot);
            const bool both = written && feedback > 1.0f && depth > 1.0f && std::fabs(saved.patch.band[4].feedback - feedback) < 1e-4f
                && std::fabs(saved.patch.band[4].depth - depth) < 1e-4f && saved.tempo.time[4] == eighth
                && plugin->shown_expression() == 0.5f;
            const float heard_elsewhere = opened(false)->patch_view(slot).band[4].feedback;

            setup.marks = 0;
            auto idle = single(setup);
            const ud::Patch own = idle->patch_view(rhythm);
            const bool untouched = save_as(*idle) && SamePatch(idle->SavedSlot(slot).patch, own) && idle->shown_expression() == 0.8f;

            // Expression moves Morph, between two ends that are the same sound: its marks shape nothing, none of it is kept.
            setup.marks = -1;
            setup.expression = 1.0f;
            auto led = single(setup);
            for (const int end : {0, 1}) {
                led->PinMorph(end);
                led->EndStep();
            }
            led->MorphInWindow(0.25f, true, true);
            led->EndStep();
            led->ToggleExpressionMorph();
            led->EndStep();
            const float morph = led->morph_position(), pedal = led->shown_expression();
            const double led_ms = EchoMs(AnswerOf(*led, 120.0));
            const bool led_written = led->SaveInWindow(rhythm, slot, L"Led");
            const UserSlot led_saved = led->SavedSlot(slot);
            const bool led_right = led_written && led->ExpressionMorphShown() && std::fabs(led_ms - 250.0) < 1.0 && morph == 0.25f && pedal == 0.25f
                && led_saved.tempo.time[4] == eighth && std::fabs(led_saved.patch.band[4].time_ms - 250.0f) < 0.01f
                && led->shown_expression() == pedal && led->morph_position() == morph;
            Report(both && heard_elsewhere == saved.patch.band[4].feedback && untouched && led_right,
                   "R-30 FEEDBACK and DEPTH moved by Expression are kept as heard, %.2f and %.2f (%d); marks that move nothing: the patch as it "
                   "is, Expression left alone (%d); while it moves Morph: nothing of it kept, Morph and Expression stay at %.2f (%d)",
                   static_cast<double>(feedback), static_cast<double>(depth), both, untouched, static_cast<double>(pedal), led_right);
        }

        // R-31, taken so by the author on 23.12.2026: Expression moves Morph switched on with the pedal up and both ends the same
        // sound - Morph stays to the bit, Expression goes to it, what the mark did goes (500 ms to 250); Undo and Redo likewise.
        {
            Setup setup;
            setup.note = eighth;
            setup.expression = 1.0f;
            auto plugin = single(setup);
            for (const int end : {0, 1}) {
                plugin->PinMorph(end);
                plugin->EndStep();
            }
            plugin->MorphInWindow(0.25f, true, true);
            plugin->EndStep();
            std::string words;
            int right = 0;
            const auto stands = [&](float pedal, double ms) {
                const double echo = EchoMs(AnswerOf(*plugin, 120.0));
                words += " " + std::to_string(echo).substr(0, 5);
                right += plugin->morph_position() == 0.25f && plugin->shown_expression() == pedal && std::fabs(echo - ms) < 1.0 ? 1 : 0;
            };
            stands(1.0f, 500.0);
            plugin->ToggleExpressionMorph();
            plugin->EndStep();
            stands(0.25f, 250.0);
            plugin->Traverse(false);
            stands(1.0f, 500.0);
            plugin->Traverse(true);
            stands(0.25f, 250.0);
            plugin->ToggleExpressionMorph();
            plugin->EndStep();
            stands(0.5f, 250.0);
            Report(right == 5, "R-31 Expression moves Morph switched on with the pedal up, both ends one sound; Undo, Redo, switched off: Morph stays at 0.25, "
                   "the mark's doing goes and comes (%d/5) - ms%s", right, words.c_str());
        }

        // The host: Expression goes to its middle in one gesture, not silently - and is told of nothing when it need not go. The
        // slot saved over itself: the sound at once, before the host has given the value back to the processor. 1/16, so that the
        // memory has room for the pedal's doing a second time.
        {
            Setup setup;
            setup.note = sixteenth;
            auto plugin = single(setup);
            save_as(*plugin);
            plugin->ExpressionInWindow(1.0f, true, true);
            DirtyCounter counter;
            Attach(*plugin, counter);
            const auto before = AnswerOf(*plugin, 120.0);
            const bool written = plugin->SaveInWindow(slot, slot, L"As heard");
            plugin->EndStep();
            const std::string first = counter.pedal;
            const auto after = AnswerOf(*plugin, 120.0);
            const bool again = plugin->SaveInWindow(slot, slot, L"As heard");
            plugin->EndStep();
            Report(written && again && first == "[0.500]" && counter.pedal == first && std::fabs(EchoMs(before) - 250.0) < 1.0 && SameAnswer(before, after)
                       && plugin->SavedSlot(slot).tempo.time[4] == eighth,
                   "R-30 a slot saved over itself with the pedal up: the host told \"%s\" once, the second time nothing more (\"%s\"), %.1f ms before and "
                   "%.1f after, kept as 1/8 (%d)",
                   first.c_str(), counter.pedal.c_str(), EchoMs(before), EchoMs(after), plugin->SavedSlot(slot).tempo.time[4] == eighth);
            plugin.reset();
        }

        // R-32: notes too long for line 5's memory (697 ms), halved, then moved.
        {
            struct Long {
                int note;
                float c2, expression;
                int plays;
                double ms;                          // at 120
            };
            const int half = NoteOfFraction(1, 2), whole = NoteOfFraction(1, 1), dotted = NoteOfFraction(3, 16);
            const Long kLong[] = {{half, 0.0f, 0.5f, eighth, 250.0}, {half, 0.5f, 0.0f, eighth, 250.0}, {half, 0.3f, 0.5f, dotted, 375.0},
                                  {whole, 0.0f, 0.5f, eighth, 250.0}, {whole, 0.0f, 0.0f, sixteenth, 125.0}};
            int shown = 0, kept_right = 0, same = 0, follows = 0, by_host = 0;
            std::string words;
            for (const Long& row : kLong) {
                Setup setup;
                setup.note = row.note;
                setup.c2 = row.c2;
                setup.expression = row.expression;
                auto plugin = single(setup);
                const auto before = AnswerOf(*plugin, 120.0);
                Seen seen;
                plugin->Look(seen);
                shown += seen.heard_note[4] == row.plays && std::fabs(EchoMs(before) - row.ms) < 1.0 ? 1 : 0;
                const bool written = save_as(*plugin);
                kept_right += written && plugin->SavedSlot(slot).tempo.time[4] == row.plays ? 1 : 0;
                auto elsewhere = opened(false);
                same += SameAnswer(before, AnswerOf(*elsewhere, 120.0)) ? 1 : 0;
                elsewhere->TempoInWindow(100.0f);
                elsewhere->EndStep();
                const double slower = EchoMs(AnswerOf(*elsewhere, 120.0));
                follows += std::fabs(slower - 1.2 * row.ms) < 1.0 ? 1 : 0;
                by_host += std::fabs(EchoMs(AnswerOf(*opened(true), 100.0)) - 1.2 * row.ms) < 1.0 ? 1 : 0;
                words += " " + std::to_string(EchoMs(before)).substr(0, 5) + "->" + std::to_string(slower).substr(0, 5);
            }
            Report(shown == 5 && kept_right == 5 && same == 5 && follows == 5 && by_host == 5,
                   "R-32 1/2 and 1 at 120 on line 5, halved to fit, then moved by C2, Expression and both: the note that plays shown (%d/5) and kept "
                   "(%d/5), the same from the bank elsewhere (%d/5); at 100 a fifth later, by the preset's tempo (%d/5) and the host's (%d/5) - ms%s",
                   shown, kept_right, same, follows, by_host, words.c_str());

            // Not moved: the note as it was set and its milliseconds stay, halved or not - of every factory preset too.
            Setup setup;
            setup.note = half;
            auto still = single(setup);
            Seen seen;
            still->Look(seen);
            const UserSlot kept = still->CaptureForSave(rhythm);
            const bool still_half = seen.heard_note[4] == half && kept.tempo.time[4] == half && SamePatch(kept.patch, still->patch_view(rhythm))
                && SameTempo(kept.tempo, still->tempo_view(rhythm));
            still->ControlInWindow(1, 1.0f, true, true);        // no room for a step up: it stays
            still->Look(seen);
            const UserSlot full = still->CaptureForSave(rhythm);
            const bool no_room = seen.heard_note[4] == half && full.tempo.time[4] == half && full.patch.band[4].time_ms == still->patch_view(rhythm).band[4].time_ms;
            int factory = 0;
            auto all = std::make_unique<Plugin>();
            for (int place = 0; place < kFactoryPlaces; ++place) {
                all->LoadPresetInWindow(place);
                all->EndStep();
                const UserSlot one = all->CaptureForSave(place);
                factory += SamePatch(one.patch, all->patch_view(place)) && SameTempo(one.tempo, all->tempo_view(place)) ? 1 : 0;
            }
            Report(still_half && no_room && factory == kFactoryPlaces,
                   "R-32 what Delay Time does not move is kept as set: 1/2 halved (%d), and with no room for a step up (%d); the factory presets %d/%d",
                   still_half, no_room, factory, kFactoryPlaces);
        }

        // R-36: each step begins at its left edge, for C2 and for Expression alike - 20, 40, 60 and 80 % and the numbers next to them
        // are the step to the right, a tenth of a per cent less is the one to the left.
        {
            struct Edge {
                float at;
                double left, right;
            };
            const Edge kEdges[] = {{0.2f, 0.5, 0.75}, {0.4f, 0.75, 1.0}, {0.6f, 1.0, 1.5}, {0.8f, 1.5, 2.0}};
            Setup setup;
            setup.note = eighth;
            setup.sounds = false;
            auto plugin = single(setup);
            int right = 0;
            std::string wrong;
            for (const bool pedal : {false, true}) {
                for (const Edge& edge : kEdges) {
                    const std::pair<float, double> stops[] = {{edge.at - 0.001f, edge.left}, {std::nextafter(edge.at, 0.0f), edge.right}, {edge.at, edge.right},
                                                              {std::nextafter(edge.at, 1.0f), edge.right}, {edge.at + 0.001f, edge.right}};
                    for (const auto& stop : stops) {
                        plugin->ControlInWindow(1, pedal ? 0.5f : stop.first, true, true);
                        plugin->EndStep();
                        plugin->ExpressionInWindow(pedal ? stop.first : 0.5f, true, true);
                        Seen seen;
                        plugin->Look(seen);
                        const bool good = std::fabs(seen.patch.band[4].time_ms - 250.0 * stop.second) < 0.01;
                        right += good ? 1 : 0;
                        if (!good) wrong += std::string(pedal ? " Expression " : " C2 ") + std::to_string(stop.first) + ":" + std::to_string(seen.patch.band[4].time_ms).substr(0, 6);
                    }
                }
            }
            Report(right == 40, "R-36 a step of Delay Time begins at 20, 40, 60 and 80 %%, by C2 and by Expression (%d/40)%s%s", right, wrong.empty() ? "" : " - wrong:",
                   wrong.c_str());
        }

        // With a TAP on a note in the group: where it sounds in the loop, at another tempo too; a loop in milliseconds likewise.
        {
            struct Group {
                int note, tap;
                float ms, c2, expression;
                int plays;
                double loop, tapped;                // where the two echoes come at 120
            };
            const Group kGroups[] = {{eighth, sixteenth, 250.0f, 0.5f, 1.0f, fourth, 500.0, 250.0},
                                     {NoteOfFraction(1, 1), NoteOfFraction(1, 2), 250.0f, 0.0f, 0.5f, 0, 0.0, 0.0},
                                     {0, sixteenth, 300.0f, 0.5f, 1.0f, 0, 600.0, 250.0}};
            int same = 0, kept_right = 0, follows = 0;
            std::string words;
            for (Group row : kGroups) {
                Setup setup;
                setup.note = row.note;
                setup.ms = row.ms;
                setup.tap = row.tap;
                setup.c2 = row.c2;
                setup.expression = row.expression;
                auto plugin = single(setup);
                if (row.loop == 0.0) {              // the group's memory, its own: 1 whole halved to fit it, then by C2
                    double loop = 2000.0;
                    int below = 1;
                    while (loop > LongestTimeMs(plugin->patch_view(rhythm), 4)) {
                        loop *= 0.5;
                        below *= 2;
                    }
                    row.plays = NoteOfFraction(1, 2 * below);
                    row.loop = 0.5 * loop;
                    row.tapped = 0.25 * loop;
                }
                const auto before = AnswerOf(*plugin, 120.0);
                const auto at = [](const std::vector<float>& answer, double ms) {
                    float peak = 0.0f;
                    for (int sample = -96; sample <= 96; ++sample) {
                        peak = std::max(peak, std::fabs(answer[static_cast<std::size_t>(ms * 48.0 + sample)]));
                    }
                    return peak;
                };
                const float loud = at(before, row.loop), soft = at(before, row.tapped);
                const bool heard = std::fabs(EchoMs(before) - row.loop) < 1.0 && soft > 0.3f * loud;
                const bool written = save_as(*plugin);
                const UserSlot saved = plugin->SavedSlot(slot);
                kept_right += heard && written && saved.tempo.time[4] == row.plays && saved.tempo.tap[5] == 0
                    && std::fabs(saved.patch.band[5].tap - 100.0 * row.tapped / row.loop) < 0.01 ? 1 : 0;
                auto elsewhere = opened(false);
                same += SameAnswer(before, AnswerOf(*plugin, 120.0)) && SameAnswer(before, AnswerOf(*elsewhere, 120.0)) ? 1 : 0;
                elsewhere->TempoInWindow(100.0f);
                elsewhere->EndStep();
                const auto slower = AnswerOf(*elsewhere, 120.0);
                const double by = row.plays != 0 ? 1.2 : 1.0;
                follows += std::fabs(EchoMs(slower) - by * row.loop) < 1.0 && at(slower, by * row.tapped) > 0.3f * at(slower, by * row.loop) ? 1 : 0;
                words += " " + std::to_string(row.tapped).substr(0, 5) + "+" + std::to_string(EchoMs(before)).substr(0, 5) + "->"
                    + std::to_string(EchoMs(slower)).substr(0, 5);
            }
            Report(kept_right == 3 && same == 3 && follows == 3,
                   "R-30, R-32 a group with a TAP on a note - moved by Expression; halved and moved by C2; its loop in milliseconds: the loop's note and the "
                   "TAP's place kept (%d/3), the same after and elsewhere (%d/3), at 100 in proportion (%d/3) - ms%s",
                   kept_right, same, follows, words.c_str());
        }
    }

    // ---- EX-02 (the author's decision 24): the marks EXP are each preset's own ----------------------------------------------
    // From the start: 25 factory presets have some, the other 65 and the user's 90 none, a demo loaded over one none. Set and
    // taken back in any; Undo; Revert to factory gives the factory's back; Save as takes them along; an emptied slot has none.
    {
        auto pedal = std::make_unique<Plugin>();
        int with = 0, users = 0;
        for (int place = 0; place < kPlaces; ++place) {
            const bool any = pedal->expression_plan(place).marks != 0;
            with += any && !IsUser(place) ? 1 : 0;
            users += any && IsUser(place) ? 1 : 0;
        }
        const int rhythm = PlaceOfNumber(712), chorus = PlaceOfNumber(11), u8 = kUserFirst + 7;
        const auto marks = [&](int place) { return pedal->expression_plan(place).marks; };
        pedal->LoadPresetInWindow(rhythm);
        pedal->EndStep();
        const bool first = with == 25 && users == 0 && marks(rhythm) == kMarkDelayTime && marks(chorus) == 0;
        pedal->ToggleExpressionMark(1);
        pedal->EndStep();
        pedal->ToggleExpressionMark(6);
        pedal->EndStep();
        const bool set = marks(rhythm) == kMarkRate && marks(chorus) == 0;
        pedal->Traverse(false);
        const bool one_back = marks(rhythm) == 0;
        pedal->Traverse(false);
        const bool both_back = marks(rhythm) == kMarkDelayTime;
        pedal->Traverse(true);
        pedal->Traverse(true);
        const bool again = marks(rhythm) == kMarkRate;
        const bool saved = pedal->SaveInWindow(rhythm, u8, L"With its pedal") && marks(u8) == kMarkRate && marks(rhythm) == kMarkRate;
        pedal->LoadPresetInWindow(rhythm);
        pedal->EndStep();
        pedal->RevertInWindow(rhythm);
        pedal->EndStep();
        const bool reverted = marks(rhythm) == kMarkDelayTime;
        pedal->Traverse(false);
        const bool revert_undone = marks(rhythm) == kMarkRate;
        pedal->Traverse(true);
        pedal->LoadShow(1);
        pedal->EndStep();
        const bool demo = marks(rhythm) == 0;
        pedal->Traverse(false);
        const bool demo_gone = marks(rhythm) == kMarkDelayTime;
        const bool emptied = pedal->ClearInWindow(u8) && marks(u8) == 0;
        Report(first && set && one_back && both_back && again && saved && reverted && revert_undone && demo && demo_gone && emptied,
               "EX-02 marks from the start in %d factory presets, %d of the user's (%d); set in 712 alone (%d), Undo one by one (%d, %d), "
               "Redo (%d); Save as takes them along (%d); Revert to factory gives the factory's (%d), Undo of it the user's (%d); a demo "
               "has none (%d), gone with it (%d); an emptied slot has none (%d)",
               with, users, first, set, one_back, both_back, again, saved, reverted, revert_undone, demo, demo_gone, emptied);
        pedal.reset();
    }

    // ---- BK-01: a slot saved in this window can be saved again, renamed and emptied in it - from every factory preset -------
    // Before, 732 (and any whose silent bands have groups of their own on the panel) was "changed elsewhere" from the second
    // change on: the memory held the groups otherwise than the file gives them back.
    {
        auto writer = std::make_unique<Plugin>();
        const int u9 = kUserFirst + 8;
        int right = 0;
        std::string refused;
        for (int place = 0; place < kFactoryPlaces; ++place) {
            writer->LoadPresetInWindow(place);
            writer->EndStep();
            const bool all = writer->SaveInWindow(place, u9, L"Once") && !writer->edited(u9) && writer->SaveInWindow(place, u9, L"Twice")
                && writer->RenameInWindow(u9, L"Thrice") && !writer->edited(u9) && writer->ClearInWindow(u9);
            right += all ? 1 : 0;
            if (!all) {
                refused += " " + std::to_string(NumberOf(place));
                writer->RefreshBank(true);
                writer->ClearInWindow(u9);
            }
        }
        Report(right == kFactoryPlaces,
               "BK-01 each factory preset saved to a slot, saved there again, the slot renamed and emptied, in one window: %d/%d (refused:%s)",
               right, kFactoryPlaces, refused.empty() ? " none" : refused.c_str());
        writer.reset();
    }

    // ---- EP01: the project keeps the marks by preset; 0.7's one set of them opens and is written back as it was -------------
    {
        const auto write = [](const Kept& kept) {
            MemoryStream stream;
            WriteState(&stream.face, kept);
            return stream.bytes;
        };
        const auto read = [](std::vector<unsigned char> bytes) {
            Kept kept;
            MemoryStream stream;
            stream.bytes = std::move(bytes);
            ReadState(&stream.face, kept);
            return kept;
        };
        const auto has = [](const std::vector<unsigned char>& bytes, const char* name) {
            return std::search(bytes.begin(), bytes.end(), name, name + 4) != bytes.end();
        };
        const int rhythm = PlaceOfNumber(712), chorus = PlaceOfNumber(11), u3 = kUserFirst + 2;
        Kept none;
        none.place = rhythm;
        const auto plain = write(none);
        const bool untouched = !has(plain, "EP01") && !has(plain, "EX01");
        Kept some = none;
        some.expression_marks[rhythm] = kMarksOwn;                          // taken back: none
        some.expression_marks[u3] = kMarksOwn | kMarkSpread;
        const auto marked = write(some);
        const Kept back = read(marked);
        const bool kept = has(marked, "EP01") && has(marked, "EX01") && std::equal(back.expression_marks, back.expression_marks + kPlaces, some.expression_marks)
            && write(back) == marked;
        // As 0.7 writes it: EX01 alone, Feedback marked for all that have no recipe.
        std::vector<unsigned char> old = plain;
        old.resize(old.size() - 8);
        const auto number = [&](std::uint32_t value) {
            unsigned char four[4];
            PutNumber(four, value);
            old.insert(old.end(), four, four + 4);
        };
        number(16);
        number(0);
        old.insert(old.end(), {'E', 'X', '0', '1', 0, 0, 0, 0x3F});
        number(kMarkFeedback);
        const Kept opened = read(old);
        const bool legacy = MarksOf(chorus, 0, opened.expression_marks[chorus]) == kMarkFeedback && MarksOf(u3, 0, opened.expression_marks[u3]) == kMarkFeedback
            && MarksOf(rhythm, 0, opened.expression_marks[rhythm]) == kMarkDelayTime && write(opened) == old;
        Report(untouched && kept && legacy,
               "EP01 a project without marks of the user's has no record (%d); with some, each preset's come back, the same bytes again "
               "(%d); 0.7's one set is every preset's but the 25, written back byte for byte (%d)", untouched, kept, legacy);

        // R-35 (the review of f2fb5b5): a record that is there and makes no sense is not a project without one - EX01's marks, those
        // of the preset that plays, stay with that preset and go to no other. A record not known, before EP01 or after it, is
        // no harm to the presets it does not name.
        Kept two;
        two.place = chorus;
        two.expression = 0.75f;
        two.expression_marks[chorus] = kMarksOwn | kMarkFeedback;
        two.expression_marks[u3] = kMarksOwn | kMarkSpread;
        const auto whole = write(two);
        const std::size_t settings = kSettingsBytes + kMarksHeadBytes + 2 * kMarksEntryBytes + kExpressionBytes;
        const std::size_t length_at = whole.size() - settings - 4, record_at = whole.size() - kExpressionBytes - kMarksHeadBytes - 2 * kMarksEntryBytes;
        const auto marked_places = [&](const std::vector<unsigned char>& bytes, bool other_kept) {
            const Kept got = read(bytes);
            int elsewhere = 0;
            for (int place = 0; place < kPlaces; ++place) elsewhere += place != chorus && place != u3 && got.expression_marks[place] != 0 ? 1 : 0;
            return got.place == chorus && got.expression == 0.75f && elsewhere == 0 && MarksOf(chorus, 0, got.expression_marks[chorus]) == kMarkFeedback
                && MarksOf(u3, 0, got.expression_marks[u3]) == (other_kept ? static_cast<unsigned>(kMarkSpread) : 0u);
        };
        int damaged = 0, unknown = 0;
        std::string spread;
        const auto count_other = [&](const std::vector<unsigned char>& bytes) {
            const Kept got = read(bytes);
            spread += " " + std::to_string(std::count_if(got.expression_marks, got.expression_marks + kPlaces, [](std::uint16_t marks) { return marks != 0; }));
        };
        for (const std::uint32_t count : {999u, 0xffffffffu, 3u, 1u, 0u}) {
            auto bytes = whole;
            PutNumber(bytes.data() + record_at + 4, count);
            damaged += marked_places(bytes, false) ? 1 : 0;
            count_other(bytes);
        }
        const auto with_record = [&](std::size_t before) {
            auto bytes = whole;
            const unsigned char record[] = {'Z', 'Z', '0', '1', 7, 0, 0, 0};
            bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(before), record, record + sizeof(record));
            PutNumber(bytes.data() + length_at, static_cast<std::uint32_t>(settings + sizeof(record)));
            return bytes;
        };
        const bool found_length = TakeNumber(whole.data() + length_at) == settings && std::memcmp(whole.data() + record_at, "EP01", 4) == 0;
        for (const bool after : {true, false}) {
            const auto bytes = with_record(after ? whole.size() - kExpressionBytes : record_at);
            unknown += marked_places(bytes, after) ? 1 : 0;
            count_other(bytes);
        }
        Report(found_length && marked_places(whole, true) && damaged == 5 && unknown == 2,
               "R-35 a project with two presets marked (%d): EP01's count 999, 4294967295, 3, 1 or 0 (%d/5), a record not known behind it or before it "
               "(%d/2) - the preset that plays has its marks, no other gets them; presets marked:%s",
               found_length && marked_places(whole, true), damaged, unknown, spread.c_str());
    }

    // ---- NP: the new presets (the author's decisions 27 and 29, and his answer of 24.12.2026) -------------------------------------
    // Which of them go before 0.8 is out is the author's to say, and one may be taken out of the browser: no check needs one of them in
    // particular (R-44). There are `present`, of which the browser has `listed_new`; two of those from 88 on - `run_new`, neighbours in
    // the list - stand for all.
    std::vector<int> present, listed_new, run_new;
    for (int place = kFactoryPlaces; place < kUserFirst; ++place) {
        if (HasPreset(place)) present.push_back(place);
        if (HasPreset(place) && !IsHidden(place)) listed_new.push_back(place);
        if (HasPreset(place) && !IsHidden(place) && place > kFactoryPlaces) run_new.push_back(place);
    }
    Report(run_new.size() >= 3, "NP %zu new presets, %zu of them in the browser, %zu from 88 on", present.size(), listed_new.size(), run_new.size());
    if (run_new.size() < 3) return 1;
    const int new_one = run_new[0], next_new = run_new[1];
    const auto step_of_new = [](int place) { return place - kFactoryPlaces + 1; };     // of New Patch
    // The numbers the author gave them, said here again and not asked of the plug-in: 82, then 88 .. 127.
    const auto number_of_new = [](int place) { return place == kFactoryPlaces ? 82 : place - kFactoryPlaces + 87; };
    const auto in_browser = [] {
        int many = 0;
        for (int place = 0; place < kPlaces; ++place) many += HasPreset(place) && !IsHidden(place) ? 1 : 0;
        return many;
    };
    // The table: each entry comes to a patch the pedal plays as it is - through the bytes of a project, too -, its notes are of the
    // list, no line of it carries an EXP mark, its number and place find each other, and the browser's kinds are its own.
    {
        int plays = 0, numbers = 0, tagged = 0, presets = 0;
        std::string wrong;
        for (int place = kFactoryPlaces; place < kUserFirst; ++place) {
            const programs::Preset* preset = NewPreset(place);
            if (preset == nullptr) continue;
            ++presets;
            const ud::Patch& patch = FactoryPatch(place);
            const Tempo tempo = FactoryTempo(place);
            unsigned char bytes[kPatchBytes + kTempoBytes] = {};
            PutPatch(bytes, patch);
            PutTempo(bytes + kPatchBytes, tempo);
            int lines = 0, on = 0;
            for (const programs::Line& line : preset->lines) lines += line.line != 0 ? 1 : 0;
            for (const ud::BandParams& band : patch.band) on += band.on ? 1 : 0;
            const bool good = SamePatch(Sane(patch), patch) && SamePatch(TakePatch(bytes, place), patch) && SameTempo(TakeTempo(bytes + kPatchBytes), tempo)
                && lines == on && lines > 0 && tempo.bpm == preset->bpm;
            plays += good ? 1 : 0;
            if (!good) wrong += " " + std::to_string(preset->program);
            numbers += preset->program == number_of_new(place) && NumberOf(place) == 2000 + preset->program && PlaceOfNumber(2000 + preset->program) == place
                && std::string(NameOf(place)) == preset->name && FirstMarks(place, 0) == 0 && MacroName(1, place) == std::wstring(L"Delay Time") ? 1 : 0;
            tagged += PresetLibrary::Types(place, L"reverb chorus delay") == preset->kind ? 1 : 0;
        }
        int nobodys = 0;                            // numbers that are no preset's in a project: those beside the new ones', and the list's own
        for (const int number : {2000, 2081, 2083, 2087, 2128, 2129, 91, 82}) nobodys += PlaceOfNumber(number) < 0 && !IsNewNumber(number) ? 1 : 0;
        Report(presets > 0 && plays == presets && numbers == presets && tagged == presets && nobodys == 8,
               "NP the table: %d presets, each a patch the pedal and a project keep as it is (%d), found by its number, no marks EXP (%d), its kinds the browser's (%d); no number of a project "
               "beside theirs is a preset's (%d/8)%s%s",
               presets, plays, numbers, tagged, nobodys, wrong.empty() ? "" : " - not:", wrong.c_str());
    }

    // What a project says of its presets, read by this check's own means: the numbers where 0.7 reads, and NP01's.
    struct Numbers {
        std::vector<int> main, main_names, own;
        int head = 0, other = 0, pin[2] = {0, 0}, stand_in = 0, playing = 0;
        std::size_t settings_end = 0;
        bool tail = false;
    };
    const auto numbers_in = [](const std::vector<unsigned char>& state) {
        Numbers found;
        const auto number = [&](std::size_t at) { return at + 4 <= state.size() ? TakeNumber(state.data() + at) : 0u; };
        found.head = static_cast<int>(number(8));
        std::size_t at = 28 + 20 * 8;
        for (std::vector<int>* list : {&found.main, &found.main_names}) {
            const std::size_t record = number(at), many = number(at + 4);
            for (std::size_t index = 0; index < many; ++index) list->push_back(static_cast<int>(number(at + 8 + index * record)));
            at += 8 + record * many;
        }
        const std::size_t settings = at + 8;
        found.settings_end = at + 4 + number(at);
        if (found.settings_end >= settings + 604 && std::memcmp(state.data() + settings, "AB01", 4) == 0) found.other = static_cast<int>(number(settings + 36));
        if (found.settings_end >= settings + 604 + 1224 && std::memcmp(state.data() + settings + 604, "MR01", 4) == 0) {
            for (int end = 0; end < 2; ++end) found.pin[end] = static_cast<int>(number(settings + 604 + 16 + static_cast<std::size_t>(end) * 604 + 36));
        }
        if (found.settings_end + 8 <= state.size() && std::memcmp(state.data() + found.settings_end, "NP01", 4) == 0) {
            found.tail = true;
            const std::size_t tail = found.settings_end + 8;
            found.stand_in = static_cast<int>(number(tail));
            found.playing = static_cast<int>(number(tail + 4));
            for (std::uint32_t index = 0; index < number(tail + 28); ++index) found.own.push_back(static_cast<int>(number(tail + 32 + index * 404)));
        }
        return found;
    };
    const auto known_before = [](int number) { return ud::PedalPlace(ud::kPedalPatches, number) >= 0 || (number > 1000 && number <= 1090); };
    const auto read_state = [](const std::vector<unsigned char>& bytes, Kept& kept) {
        MemoryStream stream;
        stream.bytes = bytes;
        return ReadState(&stream.face, kept);
    };
    const auto same_kept = [](const Kept& one, const Kept& other) {
        const auto edits = [](const Kept& kept) {
            std::vector<std::pair<int, std::size_t>> list;
            for (std::size_t index = 0; index < kept.edited_places.size(); ++index) list.push_back({kept.edited_places[index], index});
            std::sort(list.begin(), list.end());
            return list;
        };
        const auto a = edits(one), b = edits(other);
        bool same = one.place == other.place && one.choice == other.choice && one.scene == other.scene && a.size() == b.size() && one.sync == other.sync
            && SameSound(one.compare.other, other.compare.other) && SameSound(one.compare.morph.pin[0], other.compare.morph.pin[0])
            && SameSound(one.compare.morph.pin[1], other.compare.morph.pin[1])
            && std::equal(one.expression_marks, one.expression_marks + kPlaces, other.expression_marks) && one.named_places == other.named_places;
        for (std::size_t index = 0; same && index < a.size(); ++index) {
            same = a[index].first == b[index].first && SamePatch(one.edited_patches[a[index].second], other.edited_patches[b[index].second])
                && SameTempo(one.edited_tempos[a[index].second], other.edited_tempos[b[index].second]);
        }
        return same;
    };
    std::uint32_t seed = 20261225u;
    const auto draw = [&](int below) {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<int>((seed >> 8) % static_cast<std::uint32_t>(below));
    };
    // A project out of the plug-in's own patches: `most` - how many of a hundred places are edited, 100 every one.
    const auto drawn_project = [&](int most) {
        const auto some_patch = [&]() {
            ud::Patch patch = FactoryPatch(draw(kUserFirst));
            patch.effect_level = static_cast<float>(1 + draw(99)) / 10.0f;
            return Sane(patch);
        };
        const auto some_tempo = [&]() {
            Tempo tempo = FactoryTempo(draw(kUserFirst));
            tempo.bpm = static_cast<float>(60 + draw(100));
            return tempo;
        };
        Kept kept;
        kept.choice = Choice{draw(kPatchSteps), draw(3) == 0 ? 0 : 1 + draw(kNewPlaces)};
        kept.place = kept.choice.Place();
        const int under = PlaceOfStep(kept.choice.step);
        for (int place = 0; place < kPlaces; ++place) {
            const bool always = (IsUser(place) && place == under) || (IsNew(place) && place == kept.place);
            if ((draw(100) >= most && !always) || !HasPreset(place)) continue;
            kept.edited_places.push_back(place);
            kept.edited_patches.push_back(some_patch());
            kept.edited_tempos.push_back(some_tempo());
            if (IsUser(place)) {
                kept.named_places.push_back(place);
                kept.names.push_back(L"Slot " + std::to_wstring(UserIndex(place) + 1));
            }
        }
        const auto any_preset = [&]() {
            int place = draw(kPlaces);
            while (!HasPreset(place)) place = draw(kPlaces);
            return place;
        };
        const auto slot = [&](SoundSlot& sound) {
            if (draw(3) == 0) return;
            sound.place = any_preset();
            sound.patch = some_patch();
            sound.tempo = some_tempo();
            for (ud::ControlSetting& control : sound.control) {
                control.band = 1;
                control.minimum = 0.0f;
                control.maximum = 10.0f;
            }
        };
        slot(kept.compare.other);
        slot(kept.compare.morph.pin[0]);
        slot(kept.compare.morph.pin[1]);
        kept.scene = draw(8) == 0 ? 1 + draw(kShowCount) : 0;
        if (draw(2) == 0) kept.expression_marks[any_preset()] = static_cast<std::uint16_t>(kMarksOwn | 1u << draw(7));
        return kept;
    };
    const auto has_new = [](const Kept& kept) {
        bool any = kept.choice.program != 0 || IsNew(kept.compare.other.place) || IsNew(kept.compare.morph.pin[0].place) || IsNew(kept.compare.morph.pin[1].place);
        for (const int place : kept.edited_places) any = any || IsNew(place);
        return any;
    };
    {
        // 4000 projects, a quarter of them with every preset edited: read back they are what was written, byte for byte again; the part
        // 0.7 reads has numbers it knows, each once and no more than its 180; without a new preset there is no NP01.
        constexpr int kProjects = 4000;
        int back = 0, again = 0, known = 0, tails = 0, largest = 0, crowded = 0, crowded_own = 0;
        for (int index = 0; index < kProjects; ++index) {
            const int most = index % 4 == 0 ? 100 : index % 4 == 1 ? 90 : index % 4 == 2 ? 5 : 0;
            const Kept kept = drawn_project(most);
            const auto bytes = StateOf(kept);
            Kept got;
            back += read_state(bytes, got) && same_kept(kept, got) ? 1 : 0;
            again += StateOf(got) == bytes ? 1 : 0;
            const Numbers said = numbers_in(bytes);
            auto once = said.main;
            std::sort(once.begin(), once.end());
            const bool each_once = std::adjacent_find(once.begin(), once.end()) == once.end();
            const bool all_known = std::all_of(once.begin(), once.end(), known_before) && known_before(said.head)
                && std::all_of(said.main_names.begin(), said.main_names.end(), known_before) && (said.other == 0 || known_before(said.other))
                && (said.pin[0] == 0 || known_before(said.pin[0])) && (said.pin[1] == 0 || known_before(said.pin[1]));
            const bool there = !IsNew(kept.place) || std::binary_search(once.begin(), once.end(), said.head);
            known += each_once && all_known && there && once.size() <= 180 ? 1 : 0;
            largest = std::max(largest, static_cast<int>(once.size()));
            tails += said.tail == has_new(kept) && (said.tail || said.settings_end == bytes.size()) ? 1 : 0;
            if (most == 100 && IsNew(kept.place)) {
                ++crowded;
                crowded_own += said.stand_in == 931 && said.head == 931 && std::count(said.own.begin(), said.own.end(), 931) == 1
                    && said.own.size() == present.size() ? 1 : 0;
            }
        }
        Report(back == kProjects && again == kProjects && known == kProjects && tails == kProjects && largest == 180 && crowded > 5 * static_cast<int>(present.size()) && crowded_own == crowded,
               "NP %d projects with any presets edited, on the other side and at Morph's ends: read back as written (%d), the same bytes again (%d); what 0.7 reads "
               "has only numbers it knows, each once, at most %d of 180 (%d); NP01 only with a new preset (%d); with all %zu edited and a new one playing 931 stands in and "
               "its own edit is NP01's (%d/%d)", kProjects, back, again, largest, known, tails, 180 + present.size(), crowded_own, crowded);
    }
    {
        // Which number stands in: 931, or with it edited the next of the eight, or any with no pedal and no tail of its own.
        std::string order;
        Kept kept;
        kept.choice = Choice{0, step_of_new(new_one)};
        kept.place = kept.choice.Place();
        const auto edit = [&](int place) {
            kept.edited_places.push_back(place);
            kept.edited_patches.push_back(FactoryPatch(place));
            kept.edited_tempos.push_back(Tempo{});
        };
        edit(kept.place);
        for (int round = 0; round < 8; ++round) {
            const int number = numbers_in(StateOf(kept)).stand_in;
            order += " " + std::to_string(number);
            edit(PlaceOfNumber(number));
        }
        int plain = 0, others = 0;
        for (;; ++others) {
            const int number = numbers_in(StateOf(kept)).stand_in, place = PlaceOfNumber(number);
            if (std::count(kept.edited_places.begin(), kept.edited_places.end(), place) != 0) break;
            plain += ExpressionDefaultOf(number) == nullptr && !TailProgram(place) ? 1 : 0;
            edit(place);
        }
        Kept playing;                               // the stand-in for the other side alone is not the preset that plays itself
        playing.choice = Choice{StepOfPlace(PlaceOfNumber(931)), 0};
        playing.place = PlaceOfNumber(931);
        playing.compare.other.place = new_one;
        playing.compare.other.patch = FactoryPatch(new_one);
        for (ud::ControlSetting& control : playing.compare.other.control) control.band = 1;
        const Numbers beside = numbers_in(StateOf(playing));
        Report(order == " 931 932 933 922 923 921 912 913" && others > 40 && plain == others && beside.head == 931 && beside.stand_in == 932 && beside.other == 932 && beside.playing == 0,
               "NP what stands in, as one after the other is edited:%s, then %d more, none with a pedal or a tail (%d); 931 playing itself, 932 for the other side (%d)",
               order.c_str(), others, plain, beside.stand_in);
    }
    {
        // A tail that is cut or damaged: the project opens as 0.7 reads it, or as what the tail still says - never refused, never a place that
        // is not there or a value the pedal cannot play. Cut at every byte, and each of its numbers put wrong: as 0.7 reads it.
        int cut = 0, cuts = 0, opened = 0, sane = 0, damaged = 0, wrong = 0, wrongs = 0;
        constexpr int kDamaged = 20000;
        const Kept kept = [&] {
            for (;;) {
                Kept drawn = drawn_project(90);
                if (IsNew(drawn.place) && IsNew(drawn.compare.other.place) && IsNew(drawn.compare.morph.pin[1].place)) return drawn;
            }
        }();
        const auto whole = StateOf(kept);
        const std::size_t end = numbers_in(whole).settings_end;
        const std::vector<unsigned char> without(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(end));
        Kept plain;
        read_state(without, plain);
        for (std::size_t length = end; length < whole.size(); length += length < end + 64 ? 1 : 97) {
            Kept got;
            ++cuts;
            cut += read_state({whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(length)}, got) && same_kept(got, plain) ? 1 : 0;
        }
        for (const std::pair<std::size_t, std::uint32_t>& put : std::initializer_list<std::pair<std::size_t, std::uint32_t>>{
                 {0, 0x3130504Eu ^ 1u}, {4, 0}, {4, 31}, {4, 0xFFFFFFFFu}, {8, 611}, {8, 999}, {8, 0}, {8, 1001}, {8, 2091}, {12, 45}, {12, 2087}, {12, 2128}, {12, 0xFFFFFFFFu},
                 {16, 0}, {16, 2092}, {16, 999}, {20, 45}, {20, 1001}, {28, 931}, {32, 403}, {32, 0}, {32, 65537}, {36, 40}, {36, 0xFFFFFFFFu}}) {
            auto bytes = whole;
            PutNumber(bytes.data() + end + put.first, put.second);
            Kept got;
            ++wrongs;
            wrong += read_state(bytes, got) && same_kept(got, plain) ? 1 : 0;
        }
        {
            // The other side and Morph's ends named where there are none, or others than the one that stands in.
            Kept alone;
            alone.choice = Choice{44, step_of_new(new_one)};
            alone.place = new_one;
            alone.edited_places = {alone.place};
            alone.edited_patches = {FactoryPatch(alone.place)};
            alone.edited_tempos = {FactoryTempo(alone.place)};
            Kept beside = alone;
            beside.compare.other.place = 44;
            beside.compare.other.patch = FactoryPatch(44);
            for (ud::ControlSetting& control : beside.compare.other.control) control.band = 1;
            for (const Kept* one : {&alone, &beside}) {
                const auto state = StateOf(*one);
                const std::size_t tail = numbers_in(state).settings_end;
                Kept as_before;
                read_state({state.begin(), state.begin() + static_cast<std::ptrdiff_t>(tail)}, as_before);
                for (const std::size_t at : {20u, 24u, 28u}) {
                    auto bytes = state;
                    PutNumber(bytes.data() + tail + at, static_cast<std::uint32_t>(NumberOf(next_new)));
                    Kept got;
                    ++wrongs;
                    wrong += read_state(bytes, got) && same_kept(got, as_before) ? 1 : 0;
                }
            }
        }
        for (int index = 0; index < kDamaged; ++index) {
            auto bytes = whole;
            const int many = 1 + draw(4);
            for (int flip = 0; flip < many; ++flip) {
                const std::size_t span = draw(2) == 0 ? 40 : bytes.size() - end;
                bytes[end + static_cast<std::size_t>(draw(static_cast<int>(span)))] = static_cast<unsigned char>(draw(256));
            }
            Kept got;
            opened += read_state(bytes, got) ? 1 : 0;
            bool good = HasPreset(got.place) && got.choice.Place() == got.place && got.edited_places.size() == got.edited_patches.size()
                && got.edited_places.size() == got.edited_tempos.size() && (got.compare.other.place < 0 || HasPreset(got.compare.other.place));
            for (std::size_t at = 0; good && at < got.edited_places.size(); ++at) {
                good = HasPreset(got.edited_places[at]) && SamePatch(Sane(got.edited_patches[at]), got.edited_patches[at])
                    && SameTempo(SaneTempo(got.edited_tempos[at]), got.edited_tempos[at]);
            }
            sane += good ? 1 : 0;
            damaged += same_kept(got, kept) ? 0 : 1;
        }
        Report(cut == cuts && wrong == wrongs && opened == kDamaged && sane == kDamaged && damaged > kDamaged / 4,
               "NP NP01 cut short at %d places (%d) or with a number that cannot be (%d/%d): the project as 0.7 reads it; damaged at random %d times (%d changed what is read): "
               "always opened (%d), only places and values there are (%d)", cuts, cut, wrong, wrongs, kDamaged, damaged, opened, sane);
    }
    {
        // A program this version does not have - taken out since, or of a later one: it plays on in its stand-in; a lane, MIDI and the arrows
        // find nothing there; and a project that has the empty program's number in New Patch keeps it.
        const std::size_t among = run_new.size() / 2;
        const int place = run_new[among], before = run_new[among - 1], after = run_new[among + 1], program = number_of_new(place);
        const int all_listed = in_browser();
        Kept kept;
        kept.choice = Choice{44, step_of_new(place)};
        kept.place = place;
        kept.edited_places = {place};
        kept.edited_patches = {FactoryPatch(place)};
        kept.edited_tempos = {FactoryTempo(place)};
        const auto bytes = StateOf(kept);
        const ud::Patch was = FactoryPatch(place);
        empty_for_check[place] = true;
        Kept got;
        const bool opened = read_state(bytes, got) && got.place == PlaceOfNumber(931) && got.choice == (Choice{StepOfPlace(PlaceOfNumber(931)), 0})
            && got.edited_places == std::vector<int>{got.place} && SamePatch(got.edited_patches[0], was);
        const bool nothing = PlaceOfNumber(2000 + program) < 0 && PlaceOfProgramChange(0, program - 1) < 0 && PlaceOfPresetCc(kFactoryByCcParameter, (program - 1) / 127.0) < 0
            && kept.choice.Place() == 44 && StepPlace(before, 1) == after && StepPlace(after, -1) == before;
        auto plugin = std::make_unique<Plugin>();
        const bool named = plugin->ProgramName(program - 1) == std::to_wstring(program) + L" (empty)";
        plugin->LoadPresetInWindow(place);
        plugin->EndStep();
        const bool stays = plugin->shown_place() == 0 && !plugin->CanUndo();
        PresetLibrary library;
        library.Build(*plugin, false);
        const bool not_listed = library.count == all_listed - 1 && library.Index(place) < 0;
        Kept lane;
        lane.choice = kept.choice;
        lane.place = 44;
        const auto lane_bytes = StateOf(lane);
        Kept lane_got;
        const bool lane_kept = read_state(lane_bytes, lane_got) && lane_got.choice == lane.choice && lane_got.place == 44 && numbers_in(lane_bytes).head == NumberOf(44)
            && numbers_in(lane_bytes).stand_in == 0 && StateOf(lane_got) == lane_bytes;
        empty_for_check[place] = false;
        Kept later;
        const bool later_plays = read_state(lane_bytes, later) && later.place == place && later.choice == lane.choice;
        Report(opened && nothing && named && stays && not_listed && lane_kept && later_plays,
               "NP a program that is empty here, %d: a project with it plays its patch on in 931 (%d); MIDI, a lane and the arrows find nothing there (%d), its name \"(empty)\" (%d), "
               "not loaded, not listed (%d, %d); a lane's value on it is kept (%d), and is the preset once there is one (%d)",
               program, opened, nothing, named, stays, not_listed, lane_kept, later_plays);
    }

    // The window: what the host is told as presets are chosen, taken back and done again. Steps of Patch behind P, of New Patch
    // behind N. A new preset moves its own parameter alone; the way back Patch - where it is another - and Follow Patch.
    const int p45 = 44;
    const auto choose = [](Plugin& plugin, int place) {
        plugin.LoadPresetInWindow(place);
        plugin.EndStep();
    };
    const auto ask_parameters = [](Plugin& plugin) {
        Face face{nullptr, &plugin};
        for (int index = 0; index < Plugin::GetParameterCount(&face); ++index) {
            Steinberg_Vst_ParameterInfo info{};
            Plugin::GetParameterInfo(&face, index, &info);
        }
    };
    {
        DirtyCounter counter;
        auto plugin = std::make_unique<Plugin>();
        Attach(*plugin, counter);
        ask_parameters(*plugin);
        choose(*plugin, p45);
        choose(*plugin, new_one);
        choose(*plugin, next_new);
        choose(*plugin, p45);
        choose(*plugin, new_one);
        choose(*plugin, user3);
        const std::string chosen = counter.presets;
        counter.presets.clear();
        plugin->Traverse(false);
        plugin->Traverse(true);
        plugin->Traverse(false);
        plugin->Traverse(false);
        const std::string undone = counter.presets;
        const bool there = plugin->shown_place() == p45 && plugin->shown_choice() == (Choice{44, 0});
        const std::string one = " N" + std::to_string(step_of_new(new_one)), next = " N" + std::to_string(step_of_new(next_new));
        Report(chosen == " P44" + one + next + " N0" + one + " P92 N0" && undone == one + " P44 P92 N0" + one + " P44 N0" && there,
               "NP the window tells the host of 45, %d, %d, 45, %d and U3:%s; Undo, Redo, Undo, Undo:%s - Patch under the new preset put back, too (%d)",
               number_of_new(new_one), number_of_new(next_new), number_of_new(new_one), chosen.c_str(), undone.c_str(), there);
    }
    {
        // Undo and Redo give the whole project back, a draft of a new preset with it; a preset left loses its draft, as any.
        auto plugin = std::make_unique<Plugin>();
        choose(*plugin, p45);
        std::vector<std::vector<unsigned char>> states = {TakeState(*plugin)};
        const auto step = [&]() {
            plugin->EndStep();
            states.push_back(TakeState(*plugin));
        };
        plugin->LoadPresetInWindow(new_one);
        step();
        plugin->EditInWindow(0, Field::Feedback, 7.0f, true, true);
        step();
        plugin->ToggleExpressionMark(4);
        step();
        plugin->LoadPresetInWindow(next_new);
        step();
        const bool draft_gone = !plugin->edited(new_one);
        plugin->LoadPresetInWindow(user2);
        step();
        plugin->SelectSide(true);
        step();
        plugin->LoadPresetInWindow(new_one);
        step();
        plugin->SelectSide(false);
        step();
        plugin->PinMorph(0);
        step();
        plugin->SelectSide(true);
        step();
        int back = 0, forth = 0;
        for (std::size_t at = states.size() - 1; at > 0; --at) {
            back += plugin->Traverse(false) && TakeState(*plugin) == states[at - 1] ? 1 : 0;
        }
        for (std::size_t at = 1; at < states.size(); ++at) {
            forth += plugin->Traverse(true) && TakeState(*plugin) == states[at] ? 1 : 0;
        }
        int opened = 0;
        for (const auto& state : states) {
            auto other = std::make_unique<Plugin>();
            opened += GiveState(*other, state) && TakeState(*other) == state ? 1 : 0;
        }
        const Numbers last = numbers_in(states.back());
        const int steps = static_cast<int>(states.size()) - 1;
        Report(draft_gone && opened == steps + 1 && last.tail && last.other != 0 && back == steps && forth == steps,
               "NP %d steps in the window with new presets - an edit and a mark of %d, left and loaded again, both sides of Compare, Morph's A: Undo %d and Redo %d "
               "give the project back byte for byte, each opens elsewhere as it is (%d/%d); a preset left loses its draft (%d)", steps, number_of_new(new_one), back, forth, opened, steps + 1, draft_gone);
    }
    {
        // A user's preset under a new one is in the project as it was when it played: with its patch and name - Follow Patch in another
        // computer, whose bank has none, plays it.
        auto plugin = std::make_unique<Plugin>();
        plugin->SaveInWindow(PlaceOfNumber(722), user2, L"Under it");
        choose(*plugin, user2);
        const UserSlot slot = plugin->SavedSlot(user2);
        choose(*plugin, new_one);
        const auto state = TakeState(*plugin);
        const Numbers said = numbers_in(state);
        plugin->ClearInWindow(user2);
        auto other = std::make_unique<Plugin>();
        const bool given = GiveState(*other, state) && !other->user_used(user2) && other->shown_place() == new_one;
        Face face{nullptr, other.get()};
        Plugin::SetParamNormalized(&face, kNewPatchParameter, 0.0);
        const bool follows = other->shown_place() == user2 && SameDraft(*other, user2, slot.patch, slot.tempo) && other->UserName(user2) == L"Under it";
        Report(slot.used && std::count(said.main.begin(), said.main.end(), 1002) == 1 && said.main_names == std::vector<int>{1002} && given && follows,
               "NP U2 under %d is in the project, its name too (%zu edits, %zu names); opened where the bank has none, Follow Patch plays it (%d, %d)",
               number_of_new(new_one), said.main.size(), said.main_names.size(), given, follows);
    }
    {
        // Each: Host sync switched on moves nothing; saved to a slot, it is the same patch, tempo and notes, and sounds the same; a line of
        // it let go to milliseconds is no edit's loss - Revert to factory brings the preset back.
        int still = 0, saved = 0, heard = 0, sounds = 0, reverted = 0, presets = 0;
        const int u9 = kUserFirst + 8;
        for (int place = kFactoryPlaces; place < kUserFirst; ++place) {
            if (!HasPreset(place)) continue;
            ++presets;
            auto plugin = std::make_unique<Plugin>();
            choose(*plugin, place);
            plugin->SyncInWindow(true);
            plugin->EndStep();
            still += !plugin->edited(place) && SameDraft(*plugin, place, FactoryPatch(place), FactoryTempo(place)) ? 1 : 0;
            plugin->Traverse(false);
            const bool written = plugin->SaveInWindow(place, u9, L"A new one");
            const UserSlot slot = plugin->SavedSlot(u9);
            saved += written && SamePatch(slot.patch, FactoryPatch(place)) && SameTempo(slot.tempo, FactoryTempo(place)) ? 1 : 0;
            if (presets % 5 == 1) {
                ++heard;
                StartSound(*plugin);
                const auto as_new = AnswerOf(*plugin, 120.0);
                auto other = std::make_unique<Plugin>();
                choose(*other, u9);
                StartSound(*other);
                sounds += as_new == AnswerOf(*other, 120.0) ? 1 : 0;
            }
            plugin->NoteInWindow(0, Field::Time, 0);
            plugin->EditInWindow(0, Field::Level, 3.0f, true, true);
            plugin->EndStep();
            const bool edited = plugin->edited(place);
            plugin->RevertInWindow(place);
            plugin->EndStep();
            reverted += edited && !plugin->edited(place) && SameDraft(*plugin, place, FactoryPatch(place), FactoryTempo(place)) ? 1 : 0;
            plugin->ClearInWindow(u9);
        }
        Report(still == presets && saved == presets && heard > 0 && sounds == heard && reverted == presets,
               "NP each new preset: Host sync switched on moves no line of it (%d/%d); saved to U9 with its tempo and notes (%d), the same sound (%d/%d heard); edited and "
               "reverted (%d)", still, presets, saved, sounds, heard, reverted);
    }
    {
        // An Audio Unit - made by its wrapper, whose handler marks it -: it has no New Patch, the window tells it only of Patch. What is
        // chosen plays at once; Patch's own value on its way back does not undo a new preset chosen since; what the host says of Patch
        // plays - in the song and standing, its present value, too -, but the project's own value given again with the first block after
        // it. What was on its way when a project came is no longer awaited (R-42).
        audio_unit_for_check = &DirtyCounter::kTable;
        now_for_check = 1000000;
        DirtyCounter counter;
        auto plugin = std::make_unique<Plugin>();
        Attach(*plugin, counter);
        StartSound(*plugin);
        Face face{nullptr, plugin.get()};
        const auto block = [&](int patch, bool rolling) {
            HostBlock host;
            if (patch >= 0) host.Add(kPatchParameter, NormalizedOf(patch));
            host.Play(*plugin, rolling);
            plugin->FollowChoice();
            const int playing = numbers_in(TakeState(*plugin)).playing;
            return playing != 0 ? playing - 2000 : -1 - StepOfPlace(plugin->shown_place());
        };
        const int program = number_of_new(new_one);
        Kept over_two;
        over_two.choice = Choice{1, step_of_new(new_one)};
        over_two.place = new_one;
        over_two.edited_places = {new_one};
        over_two.edited_patches = {FactoryPatch(new_one)};
        over_two.edited_tempos = {FactoryTempo(new_one)};
        const auto project = StateOf(over_two);
        std::string steps;
        const auto note = [&](bool good) { steps += good ? "1" : "0"; };
        choose(*plugin, user3);
        choose(*plugin, new_one);
        note(numbers_in(TakeState(*plugin)).playing == 2000 + program && plugin->shown_place() == new_one);
        note(block(92, true) == program);           // U3's own value back, with the first block of the song
        note(block(92, false) == -1 - 92);          // U3 again, from the host's menu, the song standing
        choose(*plugin, new_one);
        note(block(-1, true) == program && block(92, true) == -1 - 92);     // a lane that stands at U3
        choose(*plugin, next_new);
        note(block(20, false) == -1 - 20 && plugin->shown_place() == 20);
        choose(*plugin, user3);                     // at the wrapper the host's 20 comes over it: it never comes
        note(block(20, false) == -1 - 20);
        choose(*plugin, user3);
        block(92, false);
        choose(*plugin, new_one);
        note(block(92, false) == -1 - 92);          // U3 by the host
        const std::string alone = steps;
        steps.clear();
        for (const bool pending : {false, true}) {
            for (const bool rolling : {true, false}) {
                choose(*plugin, 5);
                block(5, false);
                if (pending) choose(*plugin, 1);    // told the host, which passes it on no more: a project comes
                note(GiveState(*plugin, project) && plugin->shown_place() == new_one);
                now_for_check += 1500;              // the host gives it after a while: to the controller by the wrapper's timer, too
                Plugin::SetParamNormalized(&face, kPatchParameter, NormalizedOf(1));
                note(block(1, rolling) == (rolling ? -1 - 1 : program) && plugin->shown_place() == (rolling ? 1 : new_one));
                note(block(1, false) == -1 - 1);
                note(GiveState(*plugin, project));      // given again, and then a choice in the window: with the first block that value is an old one
                Plugin::SetParamNormalized(&face, kPatchParameter, NormalizedOf(1));
                choose(*plugin, next_new);
                note(block(1, rolling) == number_of_new(next_new));
            }
        }
        // The timer, about to tell something else as the project came, tells its Patch, a block later; and the host's own words around a project: another preset with a block, then the project's Patch from
        // the menu, or that after a choice in the window and no block - each plays at once.
        std::string around;
        const auto tick = [&](int patch) { Plugin::SetParamNormalized(&face, kPatchParameter, NormalizedOf(patch)); };
        const auto at_once = [&](const Choice& pair) {
            Kept kept;
            return plugin->shown_choice() == pair && read_state(TakeState(*plugin), kept) && kept.choice == pair;
        };
        now_for_check += 1500;
        GiveState(*plugin, project);
        block(-1, false);
        tick(1);
        around += at_once(over_two.choice) && block(-1, false) == program ? "1" : "0";
        GiveState(*plugin, project);
        now_for_check += 900;
        tick(1);
        around += at_once(over_two.choice) ? "1" : "0";
        around += block(20, false) == -1 - 20 ? "1" : "0";
        tick(20);
        now_for_check += 200;
        tick(1);
        around += at_once(Choice{1, 0}) ? "1" : "0";
        GiveState(*plugin, project);
        choose(*plugin, 5);
        now_for_check += 1100;
        tick(1);
        around += at_once(Choice{1, 0}) && block(1, false) == -1 - 1 ? "1" : "0";
        // The project's Patch told by the timer, then another preset - the host's or the window's - and a new one in the window, no block yet: the project's is an old
        // word, and Patch under the new one is that other preset.
        for (const bool in_the_window : {false, true}) {
            now_for_check += 1500;
            GiveState(*plugin, project);
            tick(1);
            if (in_the_window) choose(*plugin, 41);
            else tick(33);
            choose(*plugin, next_new);
            around += at_once(Choice{in_the_window ? 41 : 33, step_of_new(next_new)}) ? "1" : "0";
        }
        LetGoOf(*plugin);
        audio_unit_for_check = nullptr;
        now_for_check = 0;
        // The same host's handler, but not the wrapper's: a VST3 host. Patch is remembered, whatever comes.
        auto plain = std::make_unique<Plugin>();
        Attach(*plain, counter);
        StartSound(*plain);
        const bool given = GiveState(*plain, project);
        HostBlock host;
        host.Add(kPatchParameter, NormalizedOf(20));
        host.Play(*plain, true);
        plain->FollowChoice();
        const bool remembered = given && plain->shown_place() == new_one && plain->shown_choice() == (Choice{20, step_of_new(new_one)});
        LetGoOf(*plain);
        Report(alone == "1111111" && steps.find('0') == std::string::npos && around == "1111111" && remembered,
               "NP, R-42 an Audio Unit, without New Patch: U3 and %d in the window - %d at once and with U3's value back; U3 from the host's menu, a lane at U3, another preset play, "
               "and U3 again after one of the window's that never came (%s); a project of %d over 2, with a choice of the window's on its way or none: Patch 2 plays, but given again with its first block while the song stands, or before a choice in the window (%s), or told by the timer a block later; another preset, and Patch 2 from the menu, play at once, and are what Patch has under a new one chosen next (%s); the same "
               "handler in a VST3 host: Patch is remembered (%d)", program, program, alone.c_str(), program, steps.c_str(), around.c_str(), remembered);
    }
    {
        // What one side says for the other to hear (Words), against a plain list of the last 64: found first said first, heard with all before it,
        // no more once its time is over; outdated, it is not waited for, but found; a hundred thousand of them, so that the ring's turns
        // come round. And from one thread to another, a hundred thousand in their order: each is heard, none twice.
        Words ring;
        struct Said {
            int value;
            std::uint64_t when;
            bool heard, past;
        };
        std::vector<Said> list;
        std::uint64_t now = 5;
        int differ = 0, found = 0, gone = 0, past = 0;
        differ += ring.Last(0, 10) >= 0 || ring.Find(0, 0, 10) ? 1 : 0;
        for (int turn = 0; turn < 100000; ++turn) {
            now += static_cast<std::uint64_t>(draw(3));
            const std::uint64_t within = static_cast<std::uint64_t>(5 + draw(60));
            const int value = draw(20);
            const auto open = [&](const Said& said) { return !said.heard && now - said.when <= within; };
            if (draw(5) != 0) {
                ring.Say(value, now);
                list.push_back({value, now, false, false});
                if (list.size() > 64) list.erase(list.begin());
            }
            const auto first = std::find_if(list.begin(), list.end(), [&](const Said& said) { return said.value == value && open(said); });
            const auto at = ring.Find(value, now, within);
            differ += at.has_value() != (first != list.end()) || ring.Last(now, within) != (!list.empty() && open(list.back()) && !list.back().past ? list.back().value : -1) ? 1 : 0;
            if (at && first != list.end() && draw(4) == 0) {
                ++found;
                ring.HeardTo(*at);
                for (auto said = list.begin(); said <= first; ++said) said->heard = true;
            } else if (draw(50) == 0) {
                ++gone;
                ring.Forget();
                for (Said& said : list) said.heard = true;
            } else if (draw(20) == 0) {
                ++past;
                ring.Outdate();
                for (Said& said : list) said.past = true;
            }
        }
        Words between;
        std::atomic<int> heard{0};
        std::atomic<bool> lost{false};              // a word that did not come in half a minute
        constexpr int kMany = 100000;
        std::thread hearer([&] {
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            for (int next = 0; next < kMany && !lost.load();) {
                if (const auto at = between.Find(next % kPatchSteps, 0, 0)) {
                    between.HeardTo(*at);
                    heard.store(++next);
                } else {
                    std::this_thread::yield();
                    if (std::chrono::steady_clock::now() > end) lost.store(true);
                }
            }
        });
        for (int next = 0; next < kMany && !lost.load(); ++next) {
            while (next - heard.load() > 60 && !lost.load()) std::this_thread::yield();
            between.Say(next % kPatchSteps, 0);
        }
        hearer.join();
        Report(differ == 0 && found > 1000 && gone > 100 && past > 100 && heard.load() == kMany && between.Last(0, 0) < 0,
               "R-48 what is said on one side for the other: as a plain list of the last 64 has it, %d heard, %d times all outdated and %d times forgotten in 100000 turns (%d differ); from "
               "thread to thread %d in their order, none left", found, past, gone, differ, heard.load());
    }
    {
        // R-38, R-43, R-48: hosts of every habit, with the window: presets chosen in it, Undo and Redo, projects opened, lanes, MIDI, the song
        // standing. The host brings the processor the window's and the lanes' values at once or a block or two late, one a block, all of
        // them or the last alone; it tells the controller of them before the processor, with it, later, out of order, again at every block, or
        // never. Followed here by what each word is, which no plug-in can see. Always: what is chosen in the window is shown and kept till
        // the processor hears another word - whatever the controller is told; else kept is what plays; and shown is what is kept, unless the
        // host has told the controller of something the processor has yet to hear. In the end all is one.
        constexpr int kHosts = 500, kBlocks = 60, kFrames = 256;
        struct Word {
            int half, value, hears, shows;          // the blocks it comes to the processor and to the controller in
            bool window, heard, shown;
            bool dropped = false;                   // the host gave the processor a later one in its place
            int came = -1;                          // the block it came to the processor in, or was dropped in
        };
        int in_the_end = 0, droppers = 0, choices = 0, waits = 0, looks = 0, early_looks = 0, knobs = 0, counted = 0;
        int lost = 0, strange = 0, apart = 0, unseen = 0;
        std::string wrong;
        for (int one = 0; one < kHosts; ++one) {
            const int window_late = draw(3), lane_late = draw(2), lane_shown = draw(4), midi_shown = draw(4), echo = draw(3);
            const bool passes_on = draw(3) != 0, again = draw(2) == 0, one_by_one = draw(4) == 0, drops = !one_by_one && draw(2) == 0, shown_first = draw(2) == 0;
            const bool narrow = draw(2) == 0;       // five presets alone: what is said is said again
            const int few[] = {new_one, next_new, run_new[2], 40, 41};
            const auto any_place = [&] {
                int place = narrow ? few[draw(5)] : draw(kPlaces);
                while (!HasPreset(place)) place = draw(kPlaces);
                return place;
            };
            now_for_check = 1000000;
            DirtyCounter counter;
            auto plugin = std::make_unique<Plugin>();
            Attach(*plugin, counter);
            StartSound(*plugin);
            Face face{nullptr, plugin.get()};
            std::vector<Word> words;
            Choice plays;
            bool waiting[2] = {false, false};       // the window's last choice of the half: neither it nor another word has come to the processor since
            int chosen_last[2] = {-1, -1};          // ... and its value: once that plays, whichever of the window's words it was, no more is waited for
            bool mixed[2] = {false, false};         // a lane said what the window did, too, before that came: which is which, the plug-in cannot tell
            bool confused[2] = {false, false};      // ... and the host dropped the window's words for it: the last of them is waited for a second
            std::vector<bool> been(static_cast<std::size_t>(kPatchSteps), false);
            been[0] = true;                         // a new instance's
            int lane_now[2] = {-1, -1};             // the lanes' values as the controller was told them last: which words they are, ...
            Word lane_word[2] = {};                 // ... or were before a project came
            bool ahead_for_good = false;            // told the controller, dropped on the way to the processor: the host has it, the plug-in never
            std::vector<unsigned char> project;
            int project_due = -1, still = 0;
            droppers += drops ? 1 : 0;
            const auto tell = [&](int half, int value) {
                Plugin::SetParamNormalized(&face, half == 0 ? kPatchParameter : kNewPatchParameter, half == 0 ? NormalizedOf(value) : NormalizedOfNewStep(value));
            };
            const auto window_word = [&](int half) {     // the last of the window's the processor has not heard; -1: none
                for (auto word = words.rbegin(); word != words.rend(); ++word) {
                    if (word->window && !word->heard && word->half == half) return word->value;
                }
                return -1;
            };
            const auto look = [&](const char* when) {
                ++looks;
                Kept kept;
                read_state(TakeState(*plugin), kept);
                plugin->FollowChoice();
                const Choice shown = plugin->shown_choice();
                ahead_for_good = ahead_for_good || std::any_of(words.begin(), words.end(), [](const Word& word) { return !word.window && word.shown && word.dropped; });
                const bool early = ahead_for_good || std::any_of(words.begin(), words.end(), [](const Word& word) { return !word.window && word.shown && !word.heard; });
                been[static_cast<std::size_t>(plays.step)] = been[static_cast<std::size_t>(shown.step)] = true;
                early_looks += early ? 1 : 0;
                bool good = early || shown == kept.choice;
                apart += good ? 0 : 1;
                for (int half = 0; half < 2; ++half) {
                    const int chosen = window_word(half);
                    mixed[half] = mixed[half] && chosen >= 0;
                    if (waiting[half] && chosen >= 0 && !mixed[half]) {
                        ++waits;
                        const bool stays = kept.choice.Half(half) == chosen && shown.Half(half) == chosen;
                        lost += stays ? 0 : 1;
                        good = good && stays;
                    }
                    const bool known = confused[half] || kept.choice.Half(half) == plays.Half(half) || (chosen >= 0 && kept.choice.Half(half) == chosen);
                    strange += known ? 0 : 1;
                    good = good && known;
                }
                if (!good && wrong.size() < 260) {
                    wrong += std::string(" [") + when + ": plays " + std::to_string(plays.step) + "/" + std::to_string(plays.program) + ", keeps " + std::to_string(kept.choice.step) + "/"
                        + std::to_string(kept.choice.program) + ", shows " + std::to_string(shown.step) + "/" + std::to_string(shown.program) + ", host " + std::to_string(one) + "]";
                }
            };
            const auto told = [&](int block) {
                plugin->EndStep();
                for (const auto& edit : counter.told) {
                    const int half = edit.first == kPatchParameter ? 0 : 1;
                    words.push_back({half, half == 0 ? StepOf(edit.second) : NewStepOf(edit.second), block + window_late, block + (echo == 0 ? 0 : lane_shown), true, false, echo == 2});
                    waiting[half] = true;
                    chosen_last[half] = words.back().value;
                }
                counter.told.clear();
            };
            const auto controller = [&](int block) {
                for (std::size_t at = 0; at < words.size(); ++at) {
                    Word& word = words[at];
                    if (word.shown || word.shows > block) continue;
                    word.shown = true;
                    tell(word.half, word.value);
                    if (!word.window) lane_now[word.half] = static_cast<int>(at);
                }
                for (int half = 0; again && half < 2; ++half) {
                    if (lane_now[half] >= 0) lane_word[half] = words[static_cast<std::size_t>(lane_now[half])];
                    if (lane_word[half].shown) tell(half, lane_word[half].value);
                }
            };
            const auto processor = [&](int block, HostBlock& host, int by_midi) {
                bool brought[2] = {false, false};
                const bool waited[2] = {window_word(0) >= 0, window_word(1) >= 0};      // something of the window's was on its way as the block began
                bool fresh[2] = {false, false};     // the last heard is a lane's, of which nothing has been told the controller: it counts over the window's
                Word* before[2] = {};
                for (Word& word : words) {
                    if (word.heard || word.hears > block || (one_by_one && brought[word.half])) continue;
                    word.heard = true;
                    brought[word.half] = true;
                    if (drops && before[word.half] != nullptr) before[word.half]->dropped = true;
                    before[word.half] = &word;
                    const Steinberg_Vst_ParamID id = word.half == 0 ? kPatchParameter : kNewPatchParameter;
                    const double value = word.half == 0 ? NormalizedOf(word.value) : NormalizedOfNewStep(word.value);
                    if (!word.window || word.value == chosen_last[word.half]) waiting[word.half] = false;
                    confused[word.half] = drops && !word.window && (waited[word.half] || confused[word.half]) && std::any_of(words.begin(), words.end(), [&](const Word& other) {
                        return &other != &word && other.half == word.half && other.value == word.value && (!other.heard || other.dropped || other.came == block);
                    });
                    word.came = block;
                    mixed[word.half] = mixed[word.half] || (!word.window && std::any_of(words.begin(), words.end(), [&](const Word& other) {
                        return other.window && !other.heard && other.half == word.half && other.value == word.value;
                    }));
                    host.AddPoint(id, value);
                    plays.Half(word.half) = word.value;
                    fresh[word.half] = !drops && !word.window && !word.shown && std::count_if(words.begin(), words.end(), [&](const Word& other) {
                        return other.half == word.half && other.value == word.value;
                    }) == 1;
                }
                if (drops) {
                    for (HostBlock::Queue& queue : host.queues) queue.earlier.clear();
                }
                host.Play(*plugin, true, kFrames);
                if (by_midi >= 0) {                 // after the lanes, and over the window's
                    plays = plays.With(by_midi);
                    for (int half = IsNew(by_midi) ? 1 : 0; half < 2; ++half) {
                        waiting[half] = confused[half] = false;
                        fresh[half] = true;
                    }
                }
                Kept kept;
                read_state(TakeState(*plugin), kept);
                for (int half = 0; half < 2; ++half) {
                    counted += fresh[half] && window_word(half) >= 0 ? 1 : 0;
                    strange += fresh[half] && kept.choice.Half(half) != plays.Half(half) ? 1 : 0;
                }
                for (const auto& report : host.reported) {
                    const int half = report->id == kPatchParameter ? 0 : 1;
                    if (passes_on) words.push_back({half, half == 0 ? StepOf(report->value) : NewStepOf(report->value), block, block + midi_shown, false, true, false});
                }
            };
            const auto on_the_way = [&] { return std::any_of(words.begin(), words.end(), [](const Word& word) { return !word.heard; }); };
            for (int block = 0; block < kBlocks + 6 || (on_the_way() && block < 2 * kBlocks); ++block) {
                HostBlock host;
                int by_midi = -1;
                if (still == 0 && draw(20) == 0) still = 1 + draw(8);
                const bool stands = still > 0 && block < kBlocks;           // no sound for some steps: the host's window lives on
                still -= stands ? 1 : 0;
                switch (block < kBlocks ? draw(12) : 11) {
                    case 0: case 1: case 2: {
                        const int half = draw(3) == 0 ? 1 : 0, at = any_place();
                        const int value = half == 0 ? (narrow ? 40 + draw(2) : draw(kPatchSteps)) : IsNew(at) ? step_of_new(at) : 0;
                        words.push_back({half, value, block + lane_late, block + lane_shown, false, false, false});
                        break;
                    }
                    case 3: case 4: {
                        const bool own = draw(2) == 0;
                        const int value = own ? draw(90) : draw(128);
                        const Steinberg_Vst_ParamID id = own ? kUserByCcParameter : kFactoryByCcParameter;
                        by_midi = PlaceOfPresetCc(id, value / 127.0);
                        if (!stands) host.Add(id, value / 127.0);
                        break;
                    }
                    case 5: case 6: case 7: {
                        const int place = !narrow && draw(3) == 0 ? StepPlace(plugin->shown_place(), 1) : any_place();
                        plugin->LoadPresetInWindow(place);
                        told(block);
                        ++choices;
                        lost += plugin->shown_place() == place ? 0 : 1;
                        look("chosen");
                        break;
                    }
                    case 8: {
                        plugin->Traverse(draw(2) == 0);
                        const bool moved = !counter.told.empty();
                        told(block);
                        Kept kept;
                        read_state(TakeState(*plugin), kept);
                        if (moved) plays = plugin->shown_choice();         // at once
                        if (moved) confused[0] = confused[1] = false;
                        else if (window_word(0) < 0 && window_word(1) < 0) plays = kept.choice;
                        look("undone");
                        break;
                    }
                    case 9: if (draw(4) == 0) {     // a project: the component at once, the controller now or some blocks on
                        Kept kept;
                        kept.choice = Choice{draw(kFactoryPlaces), draw(2) == 0 ? 0 : 1 + draw(kNewPlaces)};
                        kept.place = kept.choice.Place();
                        for (int half = 0; half < 2; ++half) {
                            if (lane_now[half] >= 0) lane_word[half] = words[static_cast<std::size_t>(lane_now[half])];
                            if (!lane_word[half].heard) lane_word[half].shown = false;      // the new project has lanes of its own
                            lane_now[half] = -1;
                        }
                        words.clear();
                        project = StateOf(kept);
                        project_due = block + draw(3);
                        GiveComponentState(*plugin, project);
                        read_state(project, kept);
                        counter.told.clear();
                        plays = kept.choice;
                        waiting[0] = waiting[1] = confused[0] = confused[1] = false;
                        look("opened");
                    }
                        break;
                    default: break;
                }
                if (block == project_due) GiveControllerThat(*plugin, project);
                if (stands) {
                    // The host's own knob, with no sound to pass it on: shown, where the window's choice does not wait, unless it was the preset a moment ago.
                    if (draw(2) == 0) {
                        const int value = draw(kPatchSteps);
                        const bool had = been[static_cast<std::size_t>(value)]
                            || std::any_of(words.begin(), words.end(), [&](const Word& word) { return word.half == 0 && word.value == value; });
                        words.push_back({0, value, block + 1, block, false, false, true});
                        tell(0, value);
                        lane_now[0] = static_cast<int>(words.size()) - 1;
                        ++knobs;
                        plugin->FollowChoice();
                        unseen += drops || had || window_word(0) >= 0 || plugin->shown_choice().step == value || project_due >= 0 ? 0 : 1;
                    }
                    controller(block);
                    now_for_check += static_cast<std::uint64_t>(1 + draw(100));
                    look("standing");
                    continue;
                }
                if (shown_first) {
                    controller(block);
                    look("told");
                }
                processor(block, host, by_midi);
                look("played");
                if (!shown_first) {
                    controller(block);
                    look("told");
                }
                now_for_check += 5;
            }
            Kept kept;
            const auto one_pair = [&] {
                plugin->FollowChoice();
                return read_state(TakeState(*plugin), kept) && kept.choice == plays && plugin->shown_choice() == plays;
            };
            bool agree = one_pair();
            if (!agree && drops) {                  // what a host has dropped may be waited for a second
                HostBlock().Play(*plugin, true, plugin->sample_rate() + 1);
                agree = one_pair();
            }
            in_the_end += agree ? 1 : 0;
            LetGoOf(*plugin);
        }
        now_for_check = 0;
        Report(in_the_end == kHosts && lost == 0 && strange == 0 && apart == 0 && unseen == 0 && waits > 5000 && counted > 500 && early_looks > 500 && knobs > 100 && droppers > 50,
               "R-38, R-43, R-48 %d hosts of every habit, %d presets chosen in the window among lanes, MIDI, Undo and projects, %d looks: chosen in the window it is shown and kept, whatever "
               "the controller is told (%d times it waited, %d lost), till a lane or MIDI says otherwise (%d); kept is what plays or that choice (%d not); shown is kept unless the host is ahead "
               "(%d not, %d ahead); with no sound the host's own is shown (%d, %d not); in the end one pair (%d)%s",
               kHosts, choices, looks, waits, lost, counted, strange, apart, early_looks, knobs, unseen, in_the_end, wrong.c_str());
    }
    {
        // A word that never comes to the other side: a host that passes nothing on, or gives the controller a value it has taken back since. The
        // host's is shown, the window's shown and kept - it may be on its way; with a second of sound played, and nothing heard of it, what
        // plays is shown and kept. Blocks without sound are no time; and what is passed on late is heard then. A value the processor has had
        // is an old word when the controller hears it within that second - by the clock, here the check's own -, and a new one after it.
        DirtyCounter counter;
        auto plugin = std::make_unique<Plugin>();
        Attach(*plugin, counter);
        StartSound(*plugin);
        Face face{nullptr, plugin.get()};
        const int second = plugin->sample_rate();
        now_for_check = 1000000;
        const auto block = [&](int frames, std::initializer_list<std::pair<Steinberg_Vst_ParamID, double>> points = {}) {
            HostBlock host;
            for (const auto& point : points) host.AddPoint(point.first, point.second);
            host.Play(*plugin, true, frames);
            now_for_check += static_cast<std::uint64_t>(frames) * 1000 / static_cast<std::uint64_t>(second);
        };
        const auto shows = [&](int place) {
            return Plugin::GetParamNormalized(&face, kPatchParameter) == NormalizedOf(StepOfPlace(IsNew(place) ? 0 : place))
                && Plugin::GetParamNormalized(&face, kNewPatchParameter) == NormalizedOfNewStep(IsNew(place) ? step_of_new(place) : 0);
        };
        const auto keeps = [&](int place) {
            const Numbers kept = numbers_in(TakeState(*plugin));
            return IsNew(place) ? kept.playing == NumberOf(place) && kept.head == kept.stand_in : kept.playing == 0 && kept.head == NumberOf(place);
        };
        const auto both = [&](int place) { return shows(place) && keeps(place); };
        const auto say = [&](int step) { Plugin::SetParamNormalized(&face, kPatchParameter, NormalizedOf(step)); };
        std::string host_words, window_words, way_words, old_words;
        const auto note = [](std::string& steps, bool good) { steps += good ? "1" : "0"; };
        say(20);
        note(host_words, shows(20) && keeps(0));
        block(second / 2);
        note(host_words, shows(20) && keeps(0));
        block(second / 2 + 64);
        note(host_words, both(0));
        choose(*plugin, new_one);
        note(window_words, both(new_one));
        block(second / 2);
        note(window_words, both(new_one));
        block(second / 2 + 64);
        note(window_words, both(0));
        choose(*plugin, new_one);
        for (int still = 0; still < 1000; ++still) block(0);
        note(window_words, both(new_one));
        block(64, {{kNewPatchParameter, NormalizedOfNewStep(step_of_new(new_one))}});
        block(2 * second);
        note(window_words, both(new_one));
        // Chosen in the window and on its way: a lane of the other parameter leaves it be, and so does the lane's word before it, told the
        // controller late. Chosen in the window is what the host had told the controller alone: now it is told the host, and kept.
        block(64, {{kPatchParameter, NormalizedOf(5)}, {kNewPatchParameter, 0.0}});
        plugin->FollowChoice();
        choose(*plugin, new_one);
        block(64, {{kPatchParameter, NormalizedOf(33)}});
        plugin->FollowChoice();
        note(way_words, plugin->shown_choice() == (Choice{33, step_of_new(new_one)}) && keeps(new_one));
        block(64, {{kPatchParameter, NormalizedOf(5)}, {kNewPatchParameter, 0.0}});
        plugin->FollowChoice();
        choose(*plugin, 40);
        say(5);
        note(way_words, both(40));
        block(2 * second);
        say(20);
        note(way_words, shows(20) && keeps(5));
        counter.presets.clear();
        choose(*plugin, 20);
        note(way_words, counter.presets == " P20" && both(20));
        block(64, {{kPatchParameter, NormalizedOf(20)}});
        // An old word: the lane's, told the controller after MIDI chose; MIDI's, told the host and by it the controller after the lane moved;
        // the first of a lane's two in one block, which the processor went past.
        block(64, {{kPatchParameter, NormalizedOf(5)}});
        block(64, {{kFactoryByCcParameter, 30 / 127.0}});
        say(5);
        note(old_words, both(30));
        block(64, {{kPatchParameter, NormalizedOf(7)}});
        say(30);
        note(old_words, both(7));
        block(64, {{kPatchParameter, NormalizedOf(11)}, {kPatchParameter, NormalizedOf(12)}});
        say(11);
        note(old_words, both(12));
        block(64, {{kPatchParameter, NormalizedOf(5)}});
        block(64, {{kFactoryByCcParameter, 30 / 127.0}});
        block(second + 64);
        say(5);                                     // a knob of the host's, long after
        note(old_words, shows(5) && keeps(30));
        block(64, {{kPatchParameter, NormalizedOf(5)}});
        note(old_words, both(5));
        // A project for the component, a lane's block, then the same project for the controller: what the lane has made of it is shown.
        Kept kept;
        kept.choice = Choice{20, 0};
        kept.place = 20;
        const auto project = StateOf(kept);
        note(old_words, GiveComponentState(*plugin, project) && both(20));
        block(64, {{kPatchParameter, NormalizedOf(7)}});
        note(old_words, GiveControllerThat(*plugin, project) && both(7));
        say(20);                                    // ... value by value
        note(old_words, both(7));
        Report(host_words == "111" && window_words == "11111" && way_words == "1111" && old_words == "11111111",
               "R-38 what never comes: the host's value for the controller alone is shown for a second of sound, then what plays (%s); chosen in the window and not passed on, it is shown and "
               "kept as long - and for as many blocks without sound as there are -, then what plays; passed on late it plays (%s); on its way it stays under a lane of the other parameter "
               "and an old word of its own, and what the controller alone was told is chosen, told and kept (%s); a value the processor has had - a lane's, MIDI's, one it went past - is old news "
               "within that second, a new word after it, and so is a project a lane has moved on from by the time the controller is given it (%s)",
               host_words.c_str(), window_words.c_str(), way_words.c_str(), old_words.c_str());

        // A host that tells the controller where its lane stands again and again, seconds long: what MIDI or the window chose meanwhile stays shown, also
        // where what they chose is told in between. A value for the controller alone, told again and again, is shown for that second of sound, once.
        // With no sound the last value of the host's own is shown, however often and quickly it is told, and what plays when it is back there.
        std::string again_words, still_words, quick_words;
        const auto repeat = [&](int step, int expected) {
            bool steady = true;
            for (int time = 0; time < 200; ++time) {
                say(step);
                steady = steady && shows(expected);
                block(1024);
                steady = steady && shows(expected);
            }
            return steady && keeps(expected);
        };
        block(64, {{kPatchParameter, NormalizedOf(7)}});
        block(64, {{kPatchParameter, NormalizedOf(5)}});
        for (int time = 0; time < 200; ++time) say(5);
        say(7);                                     // late, after all those
        note(again_words, both(5));
        note(again_words, repeat(5, 5));
        block(64, {{kFactoryByCcParameter, 30 / 127.0}});
        note(again_words, repeat(5, 30));
        say(30);
        note(again_words, repeat(5, 30));
        choose(*plugin, 41);
        note(again_words, both(41));
        block(64, {{kPatchParameter, NormalizedOf(41)}});
        note(again_words, repeat(5, 41));
        int alone = 0;
        for (int frames = 0; frames < 3 * second; frames += 1024) {
            say(60);
            alone += shows(60) ? 1024 : 0;
            block(1024);
        }
        note(again_words, alone >= second && alone <= second + 2048 && both(41));
        for (const int step : {61, 61, 62, 62, 61, 61}) {
            say(step);
            now_for_check += 20;
            note(still_words, shows(step) && keeps(41));
        }
        say(41);
        note(still_words, both(41));
        say(62);
        note(still_words, shows(62) && keeps(41));
        // R-48: in the window two presets quickly, over the host's own that the controller alone was told: of them the first alone comes to the processor, and what the host
        // had told before; the second is shown and kept. Not so over a lane's word - which the window's first, coming after it, does not make old again.
        choose(*plugin, 42);
        choose(*plugin, new_one);
        say(62);
        say(41);
        note(quick_words, plugin->shown_choice() == (Choice{42, step_of_new(new_one)}) && keeps(new_one));
        block(64, {{kPatchParameter, NormalizedOf(62)}});
        note(quick_words, keeps(new_one));
        block(64, {{kPatchParameter, NormalizedOf(42)}});
        note(quick_words, keeps(new_one));
        block(64, {{kNewPatchParameter, NormalizedOfNewStep(step_of_new(new_one))}});
        choose(*plugin, next_new);
        choose(*plugin, run_new[2]);
        block(64, {{kNewPatchParameter, NormalizedOfNewStep(step_of_new(next_new))}});
        note(quick_words, keeps(run_new[2]));
        block(64, {{kNewPatchParameter, NormalizedOfNewStep(step_of_new(new_one))}});
        note(quick_words, keeps(new_one));
        choose(*plugin, next_new);
        note(quick_words, keeps(next_new));
        block(64, {{kNewPatchParameter, NormalizedOfNewStep(step_of_new(run_new[2]))}});
        plugin->FollowChoice();
        note(quick_words, keeps(next_new) && plugin->shown_place() == next_new);
        // What the host tells the controller while the window's choice waits, and then the processor, is from after it: it plays, till that comes.
        block(64, {{kPatchParameter, NormalizedOf(5)}, {kNewPatchParameter, 0.0}});
        choose(*plugin, 50);
        say(63);
        note(quick_words, both(50));
        block(64, {{kPatchParameter, NormalizedOf(63)}});
        note(quick_words, both(63));
        block(64, {{kPatchParameter, NormalizedOf(50)}});
        note(quick_words, both(50));
        // Of several presets chosen in the window since its last block a host may pass on the last alone: it plays, and none of them is waited for any more. A lane that
        // says one of the middle after it, or Follow Patch again, is then a lane like any other: shown and kept is what plays. So it is with a host that passes them on one a block, too.
        std::string last_words, late_words, dense_words;
        const auto from = [&](int step, int place) {
            block(64, {{kPatchParameter, NormalizedOf(step)}, {kNewPatchParameter, NormalizedOfNewStep(IsNew(place) ? step_of_new(place) : 0)}});
            block(2 * second);                      // what was said before is forgotten
            plugin->FollowChoice();
        };
        const auto pair = [&](int step, int place) {
            plugin->FollowChoice();
            return plugin->shown_choice() == Choice{step, IsNew(place) ? step_of_new(place) : 0} && keeps(IsNew(place) ? place : PlaceOfStep(step));
        };
        const double second_new = NormalizedOfNewStep(step_of_new(next_new)), third_new = NormalizedOfNewStep(step_of_new(run_new[2]));
        from(5, new_one);
        for (const int place : {next_new, run_new[2], next_new}) choose(*plugin, place);
        note(last_words, pair(5, next_new));
        block(64, {{kNewPatchParameter, second_new}});
        note(last_words, pair(5, next_new));
        block(64, {{kNewPatchParameter, third_new}});
        note(last_words, pair(5, run_new[2]));
        from(5, new_one);                           // ... the lane's with the last of the window's in one block
        for (const int place : {next_new, run_new[2], next_new}) choose(*plugin, place);
        block(64, {{kNewPatchParameter, second_new}, {kNewPatchParameter, third_new}});
        note(last_words, pair(5, run_new[2]));
        from(5, 0);                                 // ... Patch's, the lane's far from the last
        for (const int place : {40, 41, 42, 40}) choose(*plugin, place);
        block(64, {{kPatchParameter, NormalizedOf(40)}});
        note(last_words, pair(40, 0));
        block(64, {{kPatchParameter, NormalizedOf(41)}});
        note(last_words, pair(41, 0));
        from(5, 0);                                 // ... a new one, an old one, and so again: Follow Patch twice, the last alone passed on
        for (const int place : {new_one, 40, next_new, 41}) choose(*plugin, place);
        block(64, {{kPatchParameter, NormalizedOf(41)}, {kNewPatchParameter, 0.0}});
        note(last_words, pair(41, 0));
        block(64, {{kNewPatchParameter, second_new}});
        note(last_words, pair(41, next_new));
        from(5, new_one);                           // ... one a block: what plays at last is the last
        for (const int place : {next_new, run_new[2], next_new}) choose(*plugin, place);
        for (const double value : {second_new, third_new, second_new}) {
            block(64, {{kNewPatchParameter, value}});
            note(last_words, pair(5, value == third_new ? run_new[2] : next_new));
        }
        // The host's own words, told the controller while no sound ran: the last of several is what it passes on - the others are not waited for -, or they come one after the
        // other, and a lane's word among them counts; MIDI goes past them, and they are old then. Without a host's handler the window's choice goes past them, too.
        std::string ahead_words;
        const auto host_says = [&](std::initializer_list<int> values) {
            from(5, 0);
            for (const int value : values) say(value);
            note(ahead_words, shows(*(values.end() - 1)) && keeps(5));
        };
        host_says({61, 62, 61});
        block(64, {{kPatchParameter, NormalizedOf(61)}});
        note(ahead_words, both(61));
        block(64, {{kPatchParameter, NormalizedOf(62)}});
        note(ahead_words, both(62));
        host_says({61, 62});
        block(64, {{kPatchParameter, NormalizedOf(61)}});
        note(ahead_words, shows(62) && keeps(61));
        block(64, {{kPatchParameter, NormalizedOf(61)}});
        note(ahead_words, both(61));
        host_says({62});
        block(64, {{kFactoryByCcParameter, 30 / 127.0}});
        note(ahead_words, both(30));
        say(62);
        note(ahead_words, both(30));
        say(63);                                    // ... and an old one, late, leaves the newest be
        say(5);
        note(ahead_words, shows(63) && keeps(30));
        {
            auto plain = std::make_unique<Plugin>();
            StartSound(*plain);
            Face plain_face{nullptr, plain.get()};
            Plugin::SetParamNormalized(&plain_face, kPatchParameter, NormalizedOf(62));
            const bool told_62 = plain->shown_place() == 62;
            choose(*plain, 5);
            note(ahead_words, told_62 && plain->shown_place() == 5 && numbers_in(TakeState(*plain)).head == NumberOf(5));
        }
        // What played till a moment ago, told the controller late: old for a second from when it was left, however long it had played and however often it was
        // heard; then it is the host's own word again. Late, or again and again, is old for a second more.
        const auto left_for = [&](std::uint64_t ms, bool again) {      // 7 plays 1200 ms, heard once or twice, then 8 for `ms`: what is told is 7
            from(5, 0);
            block(64, {{kPatchParameter, NormalizedOf(7)}});
            now_for_check += 420;
            if (again) block(64, {{kPatchParameter, NormalizedOf(7)}});
            now_for_check += again ? 40 : 780;
            block(64, {{kPatchParameter, NormalizedOf(8)}});
            now_for_check += ms;
            say(7);
        };
        for (const bool again : {false, true}) {
            for (const std::uint64_t ms : {100, 500, 750, 990}) {
                left_for(ms, again);
                note(late_words, both(8));
            }
            now_for_check += 990;
            say(7);
            note(late_words, both(8));
            left_for(1010, again);
            note(late_words, shows(7) && keeps(8));
        }
        // Whoever moves on from what a lane had at 7 for 1200 ms - MIDI, Undo -, or a project that comes just as it, or MIDI, was heard: 7 is old there, too.
        for (const int mover : {0, 1, 2, 3}) {
            from(5, 0);
            if (mover == 1) {
                choose(*plugin, 7);
                plugin->EndStep();
            }
            if (mover == 3) block(64, {{kFactoryByCcParameter, 7 / 127.0}});
            else block(64, {{kPatchParameter, NormalizedOf(7)}});
            if (mover < 2) now_for_check += 1200;
            if (mover == 0) block(64, {{kFactoryByCcParameter, 30 / 127.0}});
            if (mover == 1) {
                plugin->Traverse(false);            // back to 5, at once, and told
                block(64, {{kPatchParameter, NormalizedOf(5)}});
            }
            Kept given;
            given.choice = Choice{20, 0};
            given.place = 20;
            if (mover >= 2) GiveState(*plugin, StateOf(given));
            say(7);
            note(late_words, both(mover == 0 ? 30 : mover == 1 ? 5 : 20));
        }
        // A lane through every program in a moment, in one block or in one each: whichever of its values the host tells the controller then is old, the last shown and kept.
        for (const bool at_once : {true, false}) {
            from(100, 0);
            HostBlock lane;
            for (int step = 0; step < kFactoryPlaces; ++step) {
                if (at_once) lane.AddPoint(kPatchParameter, NormalizedOf(step));
                else block(64, {{kPatchParameter, NormalizedOf(step)}});
            }
            if (at_once) lane.Play(*plugin, true, 512);
            bool steady = true;
            for (int step = 0; step < kFactoryPlaces; ++step) {
                say(step);
                steady = steady && both(kFactoryPlaces - 1);
            }
            note(dense_words, steady);
        }
        LetGoOf(*plugin);
        now_for_check = 0;
        Report(ahead_words == "11111111111", "R-38, R-48 the host's own words for the controller with no sound: the last of several is shown, and plays when passed on; or they come one after the other, a "
               "lane's word among them counts, MIDI and the window's choice without a handler go past them (%s)", ahead_words.c_str());
        Report(last_words == "11111111111" && late_words == "1111111111111111" && dense_words == "11",
               "R-48 of several presets chosen quickly the last alone passed on: it plays, no other is waited for, and a lane that says one of them, or a new one again, is shown and kept as it plays "
               "(%s); what a lane, MIDI, Undo or a project has moved on from the controller may be told of for a second, however long it had played, and no longer (%s); of a lane through all %d programs in a moment, too (%s)",
               last_words.c_str(), late_words.c_str(), kFactoryPlaces, dense_words.c_str());
        Report(again_words == "1111111" && still_words == "11111111" && quick_words == "1111111111",
               "R-38, R-48 a host that says one thing again and again: what MIDI or the window chose since stays shown (%s, the last: told the controller alone, %d samples of sound long); with no "
               "sound the host's own value is shown, the last of many, and what plays when it says that (%s); two presets chosen quickly: the second is kept with the first alone passed on, or an old "
               "word of the host's, a lane's new one outdates it, and a choice after that one is not outdated by those before (%s)", again_words.c_str(), alone, still_words.c_str(), quick_words.c_str());
    }
    {
        // An Audio Unit's wrapper as au_wrapper.h is: one value of Patch, the last - the host's menu and lanes or the window's -, passed on with the next block; the
        // host's told the controller by a timer, twenty times a second, before that block or after it; the window's never, but by a host that says it back at once.
        // Presets from the host's menu, the present one too, and in the window, a hand's time from one to the same in the other; Undo and Redo; projects, whose Patch the
        // host may give again before the first block, or a lane of the song with it; with blocks, or with none for long. The last chosen is shown and kept at once, and plays.
        audio_unit_for_check = &DirtyCounter::kTable;
        constexpr int kEver = 1 << 30;
        int right = 0, turns = 0, by_menu = 0, by_window = 0, back_and_forth = 0, projects = 0, before_sound = 0;
        std::string wrong;
        for (int one = 0; one < 400; ++one) {
            now_for_check = 1000000;
            DirtyCounter counter;
            auto plugin = std::make_unique<Plugin>();
            Attach(*plugin, counter);
            StartSound(*plugin);
            Face face{nullptr, plugin.get()};
            const bool says_back = draw(3) == 0;
            int value = 0, own = 0;                 // the wrapper's value; the last of the window's
            Choice last;                            // what was chosen last
            int recalled = kEver;                   // Patch of a project, before its first block: that value is not the host's own word ...
            bool given_again = false;               // ... but a lane's, where the song rolls with that block - unless something was chosen since
            std::vector<std::uint64_t> free_at(static_cast<std::size_t>(kPatchSteps), 0);   // when a hand can have come to each in the host's menu
            bool pending = false, to_show = false;
            const auto tick = [&] {
                if (to_show) Plugin::SetParamNormalized(&face, kPatchParameter, NormalizedOf(value));
                to_show = false;
                now_for_check += 50;
            };
            const auto render = [&](bool rolling) {
                HostBlock host;
                if (pending) host.Add(kPatchParameter, NormalizedOf(value));
                if (pending && given_again && rolling) last = Choice{value, 0};
                pending = given_again = false;
                host.Play(*plugin, rolling, 256);
                now_for_check += 5;
                recalled = kEver;
            };
            const auto told = [&] {                 // the window's, or by Undo: the wrapper has it
                plugin->EndStep();
                for (const auto& edit : counter.told) {
                    if (edit.first != kPatchParameter) continue;
                    own = value = StepOf(edit.second);
                    pending = true;
                    to_show = to_show || says_back;
                    free_at[static_cast<std::size_t>(value)] = now_for_check + 300;
                }
                counter.told.clear();
            };
            const auto good = [&] {
                plugin->FollowChoice();
                Kept kept;
                return plugin->shown_choice() == last && read_state(TakeState(*plugin), kept) && kept.choice == last;
            };
            for (int turn = 0; turn < 40; ++turn) {
                std::string what;
                const int kind = draw(12);
                if (kind < 5) {                     // the host's menu: any, the present one, or what the window told it last
                    const int which = draw(4);
                    value = which == 0 ? value : which == 1 ? own : draw(kPatchSteps);
                    if (value == recalled && last.step == value) value = (value + 1) % kPatchSteps;
                    given_again = false;
                    now_for_check = std::max<std::uint64_t>(now_for_check, free_at[static_cast<std::size_t>(value)]);
                    pending = to_show = true;
                    last = Choice{value, 0};
                    ++by_menu;
                    what = "menu " + std::to_string(value);
                    if (draw(3) == 0) render(draw(2) == 0);
                    tick();
                } else if (kind < 10) {
                    int place = draw(2) == 0 ? kFactoryPlaces + draw(kNewPlaces) : draw(kPlaces);
                    while (!HasPreset(place)) place = draw(kPlaces);
                    plugin->LoadPresetInWindow(place);
                    told();
                    given_again = given_again && last == last.With(place);
                    last = last.With(place);
                    ++by_window;
                    what = "window " + std::to_string(NumberOf(place));
                } else if (kind == 10) {
                    plugin->Traverse(draw(2) == 0);
                    told();
                    given_again = given_again && plugin->shown_choice() == last;
                    last = plugin->shown_choice();
                    ++back_and_forth;
                    what = "undo or redo to " + std::to_string(NumberOf(last.Place()));
                } else {
                    Kept kept;
                    kept.choice = Choice{draw(kFactoryPlaces), draw(3) == 0 ? 0 : 1 + draw(kNewPlaces)};
                    kept.place = kept.choice.Place();
                    const auto project = StateOf(kept);
                    GiveComponentState(*plugin, project);
                    GiveControllerThat(*plugin, project);
                    read_state(project, kept);
                    recalled = value = kept.choice.step;
                    pending = false;
                    free_at[static_cast<std::size_t>(value)] = now_for_check + 1010;
                    last = kept.choice;
                    ++projects;
                    const int then = draw(4);       // nothing; its Patch again, told the controller before the first block; or after it; a block without
                    pending = given_again = then == 1 || then == 2;
                    to_show = to_show || pending;   // what the window's was told back a moment ago waits yet: it is the project's now
                    if (then >= 2) render(draw(2) == 0);
                    tick();
                    what = "project " + std::to_string(NumberOf(last.Place())) + " (" + std::to_string(then) + ")";
                }
                const bool at_once = good();
                bool later = true;
                if (draw(3) != 0) {
                    render(draw(2) == 0);
                    tick();
                    later = good();
                } else {
                    ++before_sound;
                }
                ++turns;
                right += at_once && later ? 1 : 0;
                if (!(at_once && later) && wrong.size() < 200) {
                    wrong += " [" + std::to_string(one) + "." + std::to_string(turn) + " " + what + ": shows " + std::to_string(NumberOf(plugin->shown_place())) + " over "
                        + std::to_string(plugin->shown_choice().step) + ", at once " + std::to_string(at_once) + "]";
                }
            }
            LetGoOf(*plugin);
        }
        now_for_check = 0;
        audio_unit_for_check = nullptr;
        Report(right == turns && by_menu > 1000 && by_window > 1000 && back_and_forth > 200 && projects > 200 && before_sound > 500,
               "R-42, R-48 an Audio Unit's wrapper: %d turns - %d presets from the host's menu, the present one and the window's last among them, %d in the window, %d by Undo and Redo, %d projects, "
               "their Patch given again, which plays with the song alone -, %d with no block before the next: the last chosen is shown and kept at once, and plays (%d)%s",
               turns, by_menu, by_window, back_and_forth, projects, before_sound, right, wrong.c_str());
    }
    {
        // The list, in the order the author gave it (his decision 29 of 26.12.2026), said here by places and not asked of the plug-in: 1 .. 81 as ever,
        // 82 the first of the new ones, 83 .. 87 as ever, from 88 on the rest of them, 128 Blank - once 82 -, U1 .. U90; Loop Sampling 1 .. 3, once
        // 88 .. 90, are in none. Its filters, kinds and search; a hidden preset only while it plays or has a star, and the arrows go past it; stars by
        // the preset's own number, kept in the file beside the bank.
        const int blank = 81, before_the_run = 86;
        std::vector<int> expected_order;
        for (int place = 0; place <= before_the_run; ++place) {
            if (place != blank) expected_order.push_back(place);
            else if (listed_new.front() == kFactoryPlaces) expected_order.push_back(kFactoryPlaces);
        }
        expected_order.insert(expected_order.end(), run_new.begin(), run_new.end());
        expected_order.push_back(blank);
        const std::vector<int> expected_factory = expected_order;
        for (int place = kUserFirst; place < kPlaces; ++place) expected_order.push_back(place);
        auto plugin = std::make_unique<Plugin>();
        PresetLibrary library;
        plugin->SaveInWindow(0, user2, L"To be found");
        const auto listed = [&](const wchar_t* query = L"", PresetLibrary::Bank from = PresetLibrary::All, PresetLibrary::Family family = PresetLibrary::Any) {
            library.query = query;
            library.bank = from;
            library.family = family;
            library.Build(*plugin, false);
            return std::vector<int>(library.places, library.places + library.count);
        };
        const auto all = listed(), factory = listed(L"", PresetLibrary::Factory), legacy = listed(L"", PresetLibrary::Legacy);
        const bool whole = static_cast<int>(all.size()) == in_browser() && all == expected_order && factory == expected_factory && legacy.size() == 27;
        // A number typed: the preset of that number in the list, and the original's preset of it; a word of a name, a name's word with the number.
        const std::vector<int> only_u2 = {user2};
        std::size_t by_number = 0, by_name = 0;
        for (const int place : listed_new) {
            const int number = number_of_new(place);
            std::vector<int> expected = {place};
            if (const int original = PlaceOfNumber(number); original >= 0) expected.insert(expected.begin(), original);
            by_number += listed(std::to_wstring(number).c_str()) == expected ? 1 : 0;
            const std::string name = NameOf(place), word = name.substr(name.rfind(' ') + 1);
            by_name += listed((std::wstring(word.begin(), word.end()) + L" " + std::to_wstring(number)).c_str()) == std::vector<int>{place} ? 1 : 0;
        }
        const auto auras = static_cast<std::size_t>(std::count_if(listed_new.begin(), listed_new.end(), [](int place) { return std::strstr(NameOf(place), "Aura") != nullptr; }));
        const bool searched = by_number == listed_new.size() && by_name == listed_new.size() && listed(L"at aura").size() == auras && listed(L"u91").empty() && listed(L"u2") == only_u2;
        int kinds = 0;
        for (const int family : {PresetLibrary::Delay, PresetLibrary::Chorus, PresetLibrary::Reverb, PresetLibrary::Mod, PresetLibrary::Rhythm}) {
            const auto shown = listed(L"", PresetLibrary::Factory, static_cast<PresetLibrary::Family>(family));
            int of_table = 0, there = 0;
            for (const programs::Preset& preset : programs::kTable) of_table += (preset.kind >> family & 1u) != 0 && preset.browser == programs::Listed ? 1 : 0;
            for (const int place : shown) there += IsNew(place) ? 1 : 0;
            kinds += of_table == there ? 1 : 0;
        }
        const int old_one = 40;
        hidden_for_check[old_one] = hidden_for_check[next_new] = true;
        const auto has = [&](int place) {
            const auto places = listed();
            return std::count(places.begin(), places.end(), place) != 0;
        };
        const bool hidden = !has(old_one) && !has(next_new) && StepPlace(old_one - 1, 1) == old_one + 1 && StepPlace(run_new[2], -1) == new_one && StepPlace(new_one, 1) == run_new[2]
            && StepPlace(0, -1) == 0 && StepPlace(kPlaces - 1, 1) == kPlaces - 1 && StepPlace(0, kPlaces) == kPlaces - 1 && StepPlace(kPlaces - 1, -kPlaces) == 0;
        Kept lane;
        lane.choice = Choice{0, step_of_new(next_new)};
        lane.place = next_new;
        const bool called = PlaceOfProgramChange(0, number_of_new(next_new) - 1) == next_new && PlaceOfNumber(NumberOf(next_new)) == next_new && lane.choice.Place() == next_new;
        choose(*plugin, next_new);
        const bool playing = has(next_new);
        choose(*plugin, 0);
        const bool gone = !has(next_new);
        const bool starred = library.SetStar(*plugin, next_new, true) && has(next_new);
        const fs::path stars = PresetLibrary::PathFor(*plugin);
        const auto file = FileOf(stars);
        PresetLibrary again;
        const bool kept = file.size() == 8 && TakeNumber(file.data() + 4) == 2000u + static_cast<std::uint32_t>(number_of_new(next_new)) && again.Load(PresetLibrary::PathFor(*plugin)) && again.star[next_new] && !again.star[new_one];
        library.SetStar(*plugin, next_new, false);
        hidden_for_check[old_one] = hidden_for_check[next_new] = false;
        library.Build(*plugin, true);
        const bool saving = library.count == kUserPlaces && library.places[0] == kUserFirst;
        fs::remove(stars);
        plugin->ClearInWindow(user2);
        Report(whole && searched && kinds == 5 && hidden && called && playing && gone && starred && kept && saving,
               "NP the list: %zu places in the author's order, %zu of them new, Legacy 27 (%d); a number typed finds its preset and the original's, a word of a name with it the one, \"at aura\" "
               "those of the name (%d); the kinds of the table (%d/5); a hidden one not there and stepped over (%d), called as ever (%d), there while it plays (%d, %d) or with its star "
               "(%d), kept by its number (%d); Save as shows the 90 slots (%d)", all.size(), listed_new.size(), whole, searched, kinds, hidden, called, playing, gone, starred, kept, saving);
    }
    {
        // The author's decision 29 number by number, said here again and not asked of the plug-in: 1 .. 81 and 83 .. 87 the original's where they were, 82 and
        // 88 .. 127 the new ones - nothing where one is empty -, 128 Blank. A program change and CC70 choose by it, and its names have it. Loop Sampling
        // 1 .. 3, which it leaves out, are what a project and a lane of Patch play as ever: called by their names alone, in the list while they play,
        // between 87 and 88, and the arrows lead from them to these two. Patch says what it said before 0.8 of all but these four, and reads that, too.
        const int blank = 81, before_the_run = 86, loops[3] = {87, 88, 89};
        const bool has_82 = listed_new.front() == kFactoryPlaces;
        auto plugin = std::make_unique<Plugin>();
        Face face{nullptr, plugin.get()};
        int chosen = 0, named = 0;
        for (int number = 1; number <= 128; ++number) {
            const bool old_one = number <= 87 && number != 82;
            const int place = old_one ? number - 1 : number == 128 ? blank : number == 82 ? kFactoryPlaces : kFactoryPlaces + number - 87;
            const bool there = old_one || number == 128 || HasPreset(place);
            chosen += PlaceOfProgramChange(0, number - 1) == (there ? place : -1) && PlaceOfPresetCc(kFactoryByCcParameter, (number - 1) / 127.0) == (there ? place : -1) ? 1 : 0;
            const std::string name = there ? NameOf(place) : "(empty)";
            named += plugin->ProgramName(number - 1) == std::to_wstring(number) + L" " + std::wstring(name.begin(), name.end()) ? 1 : 0;
        }
        PresetLibrary library;
        const auto listed = [&](const wchar_t* query) {
            library.query = query;
            library.Build(*plugin, false);
            return std::vector<int>(library.places, library.places + library.count);
        };
        const bool found = listed(L"82") == (has_82 ? std::vector<int>{kFactoryPlaces} : std::vector<int>{}) && listed(std::to_wstring(number_of_new(run_new.front())).c_str()) == std::vector<int>{run_new.front()}
            && listed(L"128") == std::vector<int>{blank} && listed(L"911") == std::vector<int>{blank} && listed(L"blank") == std::vector<int>{blank} && listed(L"128 blank") == std::vector<int>{blank};
        int left_out = 0;
        for (int index = 0; index < 3; ++index) {
            const int place = loops[index];
            const std::wstring name = L"Loop Sampling " + std::to_wstring(index + 1), number = std::to_wstring(931 + index);
            bool good = PlaceOfNumber(931 + index) == place && plugin->Label(place) == name && RevertWords(place, true) == L"Revert " + name + L" to factory";
            good = good && listed(L"loop").empty() && listed(number.c_str()).empty() && StepPlace(place, -1) == before_the_run && StepPlace(place, 1) == run_new.front();
            choose(*plugin, place);
            const auto all = listed(L"");
            const auto at = std::find(all.begin(), all.end(), place);
            good = good && at != all.begin() && all.end() - at > 1 && *(at - 1) == before_the_run && *(at + 1) == run_new.front();
            good = good && listed(L"loop") == std::vector<int>{place} && listed(number.c_str()) == std::vector<int>{place};
            choose(*plugin, 0);
            left_out += good && listed(L"loop").empty() ? 1 : 0;
        }
        const int in_order[] = {80, has_82 ? kFactoryPlaces : 82, 82};
        const bool arrows = StepPlace(in_order[0], 1) == in_order[1] && StepPlace(in_order[2], -1) == (has_82 ? kFactoryPlaces : 80) && (!has_82 || (StepPlace(kFactoryPlaces, 1) == 82 && StepPlace(kFactoryPlaces, -1) == 80))
            && StepPlace(before_the_run, 1) == run_new.front() && StepPlace(run_new.front(), -1) == before_the_run && StepPlace(run_new.back(), 1) == blank && StepPlace(blank, -1) == run_new.back()
            && StepPlace(blank, 1) == kUserFirst && StepPlace(kUserFirst, -1) == blank;
        const auto text_of = [&](int step) {
            Steinberg_Vst_String128 text = {};
            Plugin::GetParamStringByValue(&face, kPatchParameter, NormalizedOf(step), text);
            std::string plain;
            for (int at = 0; at < 128 && text[at] != 0; ++at) plain += static_cast<char>(text[at]);
            return plain;
        };
        const auto step_of = [&](const std::string& words) {
            Steinberg_Vst_String128 text = {};
            for (std::size_t at = 0; at < words.size() && at < 127; ++at) text[at] = static_cast<Steinberg_Vst_TChar>(words[at]);
            double value = 0.0;
            return Plugin::GetParamValueByString(&face, kPatchParameter, text, &value) == Steinberg_kResultOk ? StepOf(value) : -1;
        };
        int read_back = 0, as_before = 0, before_read = 0;
        for (int step = 0; step < kPatchSteps; ++step) {
            read_back += step_of(text_of(step)) == step ? 1 : 0;
            if (step >= kFactoryPlaces) continue;
            const std::string before = std::to_string(step + 1) + " " + NameOf(step);
            as_before += text_of(step) == before ? 1 : 0;
            before_read += step_of(before) == step ? 1 : 0;
        }
        const bool four = text_of(blank) == "128 Blank" && text_of(loops[0]) == "Loop Sampling 1" && text_of(loops[1]) == "Loop Sampling 2" && text_of(loops[2]) == "Loop Sampling 3";
        const bool typed = step_of("128") == blank && step_of("911") == blank && step_of("932") == loops[1] && step_of("81") == 80 && step_of("82") < 0 && step_of("88") < 0 && step_of("100") < 0 && step_of("111") == PlaceOfNumber(111);
        Report(chosen == 128 && named == 128 && found && left_out == 3 && arrows && read_back == kPatchSteps && as_before == kFactoryPlaces - 4 && before_read == kFactoryPlaces && four && typed,
               "NP the layout: 82 and 88 .. 127 the new ones, 128 Blank: chosen by program change and CC70 (%d/128), so named (%d/128), found by their numbers (%d); Loop Sampling 1 .. 3 in the list only while they "
               "play, by their names alone, between 87 and 88 (%d/3); the arrows go by it (%d); Patch's texts read back (%d/%d), those of 0.7 but four (%d/%d; %d), all of 0.7's read (%d/%d), typed numbers (%d)",
               chosen, named, found, left_out, arrows, read_back, kPatchSteps, as_before, kFactoryPlaces, four, before_read, kFactoryPlaces, typed);
    }
    {
        // Two threads move the two values, a million times each: neither loses the other's.
        ChoiceCell cell;
        std::thread patch([&] {
            for (int turn = 1; turn <= 1000000; ++turn) cell.Move([&](Choice& now) { now.step = turn % kPatchSteps; });
        });
        for (int turn = 1; turn <= 1000000; ++turn) cell.Move([&](Choice& now) { now.program = turn % (kNewPlaces + 1); });
        patch.join();
        Report(cell.Get() == (Choice{1000000 % kPatchSteps, 1000000 % (kNewPlaces + 1)}), "NP Patch and New Patch moved from two threads: %d and %d, neither lost",
               cell.Get().step, cell.Get().program);
    }

    // ---- M14 (the author's decision 23 of 23.12.2026): the mod wheel let go of Morph - a setting of the instance ----------
    {
        DirtyCounter counter;
        auto wheel = std::make_unique<Plugin>();
        Attach(*wheel, counter);
        const auto cc1 = [&]() {
            Face face{nullptr, wheel.get()};
            int mapped = 0;
            for (Steinberg_int16 channel = 0; channel < 16; ++channel) {
                Steinberg_Vst_ParamID id = kNoParameter;
                mapped += Plugin::GetMidiControllerAssignment(&face, 0, channel, 1, &id) == Steinberg_kResultOk && id == kMorphParameter ? 1 : 0;
            }
            return mapped;
        };
        const auto bank_before = FileOf(bank);
        wheel->LoadPresetInWindow(user1);
        wheel->EndStep();
        const auto sound = TakeState(*wheel);
        const int dirty_before = counter.dirty;
        const bool on_first = wheel->mod_wheel() && cc1() == 16 && counter.midi == 0;
        wheel->ToggleModWheel();
        wheel->EndStep();
        const bool off = !wheel->mod_wheel() && cc1() == 0 && counter.midi == 1 && counter.dirty == dirty_before + 1 && TakeState(*wheel) == sound;
        const bool titled = std::wcscmp(wheel->StepTitle(false), L"Mod wheel to Morph") == 0;
        wheel->Traverse(false);
        const bool undone = wheel->mod_wheel() && cc1() == 16 && counter.midi == 2;
        wheel->Traverse(true);
        const bool redone = !wheel->mod_wheel() && cc1() == 0 && counter.midi == 3 && TakeState(*wheel) == sound;
        Report(on_first && off && titled && undone && redone && FileOf(bank) == bank_before,
               "M14 the item switched: CC1 on 16 channels at first (%d), then on none, the host told once, the project changed once, the "
               "sound's state the same (%d); one step of Undo, \"Mod wheel to Morph\" (%d): undone, told (%d), done again, told (%d)",
               on_first, off, titled, undone, redone);

        // What is not its business leaves it off, and the host is told nothing of CCs: presets, A/B, Capture, demos,
        // Revert, Save as, a project's sound recalled - and Undo and Redo of them.
        std::string moved;
        const auto left = [&](const char* what) {
            wheel->EndStep();
            if (wheel->mod_wheel() || cc1() != 0 || counter.midi != 3) moved += std::string(" ") + what;
        };
        wheel->LoadPresetInWindow(PlaceOfNumber(611));
        left("preset");
        wheel->PinMorph(0);
        left("capture-A");
        wheel->EditInWindow(0, Field::Time, 123.0f, true, true);
        left("edit");
        wheel->PinMorph(1);
        left("capture-B");
        wheel->CopySide();
        left("copy");
        wheel->SelectSide(true);
        left("side-B");
        wheel->SwapSides();
        left("swap");
        wheel->PinMorph(2);
        left("use-A/B");
        wheel->ToggleExpressionMorph();
        left("expression-to-morph");
        wheel->ToggleExpressionMorph();
        left("expression-from-morph");
        wheel->LoadShow(1);
        left("demo");
        wheel->PinMorph(3);
        left("clear");
        wheel->RevertInWindow(wheel->shown_place());
        left("revert");
        const auto project = TakeState(*wheel);
        int back = 0, forth = 0;
        while (back < 100 && std::wcscmp(wheel->StepTitle(false), L"Mod wheel to Morph") != 0 && wheel->Traverse(false)) ++back;
        left("undo-of-all");
        while (forth < back && wheel->Traverse(true)) ++forth;
        left("redo-of-all");
        const bool recalled = GiveState(*wheel, project);
        left("project's-sound");

        // A project's view changes it outside the history: Undo of an older edit does not bring the old one back.
        wheel->EditInWindow(1, Field::Time, 234.0f, true, true);
        wheel->EndStep();
        const auto off_view = TakeView(*wheel);
        const bool given_on = GiveView(*wheel, std::vector<unsigned char>(off_view.begin(), off_view.begin() + 60));
        const int told = counter.midi;
        wheel->Traverse(false);
        const bool stays_on = given_on && wheel->mod_wheel() && cc1() == 16 && told == 4 && counter.midi == 4;
        Report(moved.empty() && recalled && back >= 8 && forth == back && stays_on && FileOf(bank) == bank_before,
               "M14 left as it was by presets, Capture, an edit, A/B, Expression to Morph, a demo, Clear, Revert, %d steps of Undo and "
               "%d of Redo, a project's sound%s%s; switched by a project's view, Undo of an older edit does not switch it back (%d)",
               back, forth, moved.empty() ? "" : " - MOVED BY", moved.c_str(), stays_on);
        wheel.reset();
    }

    plugin.reset();
    std::printf("%d checks passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
