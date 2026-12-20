// Standalone bank regression tests. See build.ps1 / build_mac.sh.
#define ATAVACHRON_BANK_CHECK
#include "multitap_vst3.cpp"
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
using os::bank_check::Stage;
using os::bank_check::fault;

namespace {

Bytes BytesOf(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(input), {});
}

bool Write(const fs::path& path, const Bytes& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    return !!output;
}

void Environment(const char* name, const fs::path& path) {
#if defined(_WIN32)
    const std::string variable(name);
    const std::wstring wide(variable.begin(), variable.end());
    SetEnvironmentVariableW(wide.c_str(), path.empty() ? nullptr : path.c_str());
#else
    if (path.empty()) unsetenv(name);
    else setenv(name, path.c_str(), 1);
#endif
}

constexpr int u1 = kFactoryPlaces, u7 = kFactoryPlaces + 6, u15 = kFactoryPlaces + 14, u90 = kPlaces - 1;

bool Change(const fs::path& path, int slot, const wchar_t* name, BankResult& result) {
    UserBank bank;
    UserSlot request;
    request.used = true;
    request.name = name;
    std::uint64_t stamp = 0;
    bool known = false;
    result = ChangeBank(path.wstring(), known, slot, UserSlot{}, BankAction::Save, request, bank, stamp);
    return result == BankResult::Ok;
}

Stage fail_at = Stage::Read;
bool Inject(Stage stage) { return stage == fail_at; }
bool Terminate(Stage stage) {
    if (stage == fail_at) std::_Exit(42);
    return false;
}

struct SlowWrite {
    std::mutex lock;
    std::condition_variable ready;
    bool held = false;
    bool release = false;
    bool timed_out = false;
};

thread_local SlowWrite* current_write = nullptr;
thread_local int audio_bank_calls = 0;

bool StallAtSync(Stage stage) {
    if (stage != Stage::Sync) return false;
    auto& gate = *current_write;
    std::unique_lock<std::mutex> guard(gate.lock);
    gate.held = true;
    gate.ready.notify_all();
    // Timeout makes a regression fail instead of leaving the entire test hanging.
    gate.timed_out = !gate.ready.wait_for(guard, std::chrono::seconds(10), [&] { return gate.release; });
    return gate.timed_out;
}

bool ObserveAudioBankCalls(Stage) {
    ++audio_bank_calls;
    return true;
}

struct AudioPort {
    static constexpr int frames = 128;
    Face face;

    explicit AudioPort(Plugin& plugin) : face{nullptr, &plugin} {}

    bool Start() {
        Steinberg_Vst_ProcessSetup setup = {};
        setup.processMode = Steinberg_Vst_ProcessModes_kRealtime;
        setup.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        setup.maxSamplesPerBlock = frames;
        setup.sampleRate = 48000;
        return Plugin::SetupProcessing(&face, &setup) == Steinberg_kResultOk
            && Plugin::SetActive(&face, 1) == Steinberg_kResultOk
            && Plugin::SetProcessing(&face, 1) == Steinberg_kResultOk;
    }

    bool Render(float (&in)[2][frames], float (&out)[2][frames]) {
        float* input[] = {in[0], in[1]};
        float* output[] = {out[0], out[1]};
        Steinberg_Vst_AudioBusBuffers buses[2] = {};
        buses[0].numChannels = buses[1].numChannels = 2;
        buses[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32 = input;
        buses[1].Steinberg_Vst_AudioBusBuffers_channelBuffers32 = output;
        Steinberg_Vst_ProcessData data = {};
        data.processMode = Steinberg_Vst_ProcessModes_kRealtime;
        data.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        data.numSamples = frames;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &buses[0];
        data.outputs = &buses[1];
        return Plugin::Process(&face, &data) == Steinberg_kResultOk;
    }
};

// Exercise process() on the same instance that is stalled in Rename, not on an idle copy.
bool CheckAudioDuringBankWrite(Plugin& writer, Plugin& contender, Plugin& reference) {
    AudioPort actual(writer), control(reference);
    if (!actual.Start() || !control.Start()) return false;
    SlowWrite gate;
    bool saved = false;
    std::thread controller([&] {
        current_write = &gate;
        fault = StallAtSync;
        saved = writer.RenameInWindow(u7, L"Slow writer");
        fault = nullptr;
        current_write = nullptr;
    });
    bool entered = false;
    {
        std::unique_lock<std::mutex> guard(gate.lock);
        entered = gate.ready.wait_for(guard, std::chrono::seconds(5), [&] { return gate.held; });
    }
    bool busy = false, same = true, signal = false;
    constexpr int blocks = 1024;
    int rendered = 0;
    audio_bank_calls = 0;
    if (entered) {
        busy = !contender.RenameInWindow(u15, L"Conflicting writer") && contender.bank_result() == BankResult::Busy;
        fault = ObserveAudioBankCalls;
        for (int block = 0; block < blocks; ++block) {
            float input[2][AudioPort::frames], expected[2][AudioPort::frames], output[2][AudioPort::frames];
            for (int i = 0; i < AudioPort::frames; ++i) {
                const int n = block * AudioPort::frames + i;
                input[0][i] = static_cast<float>(n % 43 - 21) / 128.f;
                input[1][i] = static_cast<float>(n % 61 - 30) / 128.f;
                expected[0][i] = expected[1][i] = output[0][i] = output[1][i] = std::nanf("");
            }
            if (!control.Render(input, expected) || !actual.Render(input, output)) break;
            same &= std::memcmp(expected, output, sizeof output) == 0;
            for (const auto& channel : output) {
                for (float sample : channel) {
                    same &= std::isfinite(sample);
                    signal |= sample != 0.f;
                }
            }
            ++rendered;
        }
        fault = nullptr;
    }
    {
        std::lock_guard<std::mutex> guard(gate.lock);
        gate.release = true;
    }
    gate.ready.notify_all();
    controller.join();
    const bool retried = saved && contender.RenameInWindow(u15, L"After release");
    std::printf("      B12 stalled=%d busy=%d blocks=%d/%d bit-identical=%d signal=%d bank calls from audio=%d retry=%d\n",
        entered && !gate.timed_out, busy, rendered, blocks, same, signal, audio_bank_calls, retried);
    return entered && !gate.timed_out && busy && rendered == blocks && same && signal && audio_bank_calls == 0 && retried;
}

bool WaitForMarker(const fs::path& path) {
    for (int i = 0; !fs::exists(path) && i < 5000; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return fs::exists(path);
}

int failures = 0;
void Check(bool pass, const char* label) {
    std::printf("%s %s\n", pass ? "ok" : "FAIL", label);
    failures += pass ? 0 : 1;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc == 3 && (std::strcmp(argv[1], "--before-replace") == 0 || std::strcmp(argv[1], "--after-replace") == 0)) {
        fail_at = argv[1][2] == 'b' ? Stage::Replace : Stage::Committed;
        fault = Terminate;
        BankResult result;
        Change(fs::absolute(argv[2]), 6, L"Child", result);
        return 3;
    }
    if (argc == 5 && std::strcmp(argv[1], "--writer") == 0) {
        const fs::path file = fs::absolute(argv[2]), gate = fs::absolute(argv[3]);
        Environment("MULTITAP_USER_BANK", file);
        auto editor = std::make_unique<Plugin>();
        const int slot = argv[4][0] == '0' ? u1 : u7;
        const auto ready = gate.string() + "." + argv[4];
        if (editor->user_used(slot) || !Write(ready, {}) || !WaitForMarker(gate)) return 4;
        for (int i = 0; i < 5000; ++i) {
            if (editor->SaveInWindow(0, slot, slot == u1 ? L"Process A" : L"Process B")) return 0;
            if (editor->bank_result() != BankResult::Busy) return 5;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return 6;
    }
    if (argc == 3 && (std::strcmp(argv[1], "--verify-crash-before") == 0 || std::strcmp(argv[1], "--verify-crash-after") == 0)) {
        Environment("MULTITAP_USER_BANK", fs::absolute(argv[2]));
        auto editor = std::make_unique<Plugin>();
        if (std::strcmp(argv[1], "--verify-crash-before") == 0) return !editor->user_used(u7) ? 0 : 8;
        return editor->UserName(u7) == L"Child" && editor->SaveInWindow(0, u90, L"After restart") ? 0 : 9;
    }
    if (argc == 3 && std::strcmp(argv[1], "--fresh-rename") == 0) {
        Environment("MULTITAP_USER_BANK", fs::absolute(argv[2]));
        auto editor = std::make_unique<Plugin>();
        return editor->RenameInWindow(u7, L"Fresh") ? 0 : 10;
    }
    if (argc == 4 && std::strcmp(argv[1], "--stale-editor") == 0) {
        const auto file = fs::absolute(argv[2]), gate = fs::absolute(argv[3]);
        Environment("MULTITAP_USER_BANK", file);
        auto editor = std::make_unique<Plugin>();
        const auto stamp = BankStamp(file.wstring());
        if (!editor->user_used(u7) || !Write(gate.string() + ".stale", {}) || !WaitForMarker(gate)) return 11;
        if (BankStamp(file.wstring()) != stamp) return 12;
        if (editor->SaveInWindow(u7, u7, L"Stale save") || editor->bank_result() != BankResult::Conflict) return 13;
        if (editor->RenameInWindow(u7, L"Stale rename") || editor->bank_result() != BankResult::Conflict) return 14;
        if (editor->ClearInWindow(u7) || editor->bank_result() != BankResult::Conflict) return 15;
        if (!editor->RefreshBank(true) || editor->UserName(u7) != L"Fresh") return 16;
        return editor->RenameInWindow(u7, L"After review") ? 0 : 17;
    }
    if (argc == 3 && std::strcmp(argv[1], "--verify-writers") == 0) {
        UserBank bank;
        Bytes bytes;
        return ReadBank(fs::absolute(argv[2]).wstring(), bank, bytes) == BankResult::Ok
            && bank.slot[0].name == L"Process A" && bank.slot[6].name == L"Process B" ? 0 : 7;
    }
    if (argc != 2) return 2;
    const fs::path root = fs::absolute(argv[1]);
    // Refuse to use a preexisting directory: the suite writes and removes its own fixtures.
    if (!fs::create_directory(root)) return 2;
    const fs::path path = root / "user.bank", bak = path.wstring() + L".bak", stars = path.wstring() + L".favorites";
    Environment("MULTITAP_USER_BANK", path);
    auto plugin = std::make_unique<Plugin>();
    const auto create = [&] { return std::make_unique<Plugin>(); };
    const auto restore = [&](const Bytes& bytes) { return Write(path, bytes); };

    bool ok = plugin->SaveInWindow(0, u1, L"\u042d\u0445\u043e");
    const Bytes first = BytesOf(path);
    const UserSlot saved_first = plugin->SavedSlot(u1);
    plugin = create();
    bool only_first_used = plugin->user_used(u1);
    for (int place = u1 + 1; place <= u90; ++place) only_first_used &= !plugin->user_used(place);
    Check(ok && plugin->UserName(u1) == L"\u042d\u0445\u043e" && !fs::exists(bak)
        && only_first_used && SameSlot(saved_first, plugin->SavedSlot(u1))
        && first.size() == 16 + kUserPlaces * kSlotBytes && TakeNumber(first.data() + 4) == 2,
        "B01 only U1 created, name, patch and tempo survive reopening; no backup");

    const Bytes favourite = {'A','H','F','1',1,2,3,4};
    ok = Write(stars, favourite) && plugin->SaveInWindow(1, u7, L"Seven") && plugin->SaveInWindow(2, u15, L"Fifteen");
    const Bytes fixture = BytesOf(path);
    auto prior = fixture;
    const auto only_slot = [&](int index, bool name_only) {
        const Bytes now = BytesOf(path);
        if (now.size() != prior.size() || BytesOf(bak) != prior || BytesOf(stars) != favourite) return false;
        const auto offset = static_cast<std::size_t>(16 + index * kSlotBytes + (name_only ? 4 : 0));
        const auto end = offset + (name_only ? 2 * kNameRoom : kSlotBytes);
        for (std::size_t i = 0; i < prior.size(); ++i) {
            if ((i < offset || i >= end) && prior[i] != now[i]) return false;
        }
        const bool changed = prior != now;
        prior = now;
        return changed;
    };
    ok = ok && plugin->SaveInWindow(3, u1, L"New") && only_slot(0, false);
    ok = ok && plugin->SaveInWindow(4, u90, L"Last") && only_slot(89, false);
    ok = ok && plugin->RenameInWindow(u7, L"Renamed") && only_slot(6, true);
    ok = ok && plugin->ClearInWindow(u15) && only_slot(14, false);
    Check(ok, "B02 actual Save, Save As, Rename and Empty preserve outside bytes and favorites");

    ok = restore(fixture);
    plugin = create();
    plugin->LoadPresetInWindow(u1);
    plugin->EditInWindow(0, Field::Time, 317.f, true, true);
    plugin->TempoInWindow(119.f);
    const auto own = plugin->CaptureForSave(u1);
    ok = ok && plugin->edited(u1) && plugin->RenameInWindow(u1, L"Own rename")
        && plugin->SaveInWindow(u1, u1, plugin->UserName(u1));
    plugin = create();
    Check(ok && plugin->UserName(u1) == L"Own rename" && SamePatch(own.patch, plugin->patch_view(u1))
        && SameTempo(own.tempo, plugin->tempo_view(u1)), "B02 own Rename keeps the draft saveable, including tempo");

    Bytes v1(16 + kUserPlaces * kSlotFirstBytes);
    std::copy_n(fixture.begin(), 16, v1.begin());
    PutNumber(v1.data() + 4, 1);
    PutNumber(v1.data() + 12, kSlotFirstBytes);
    for (int i = 0; i < kUserPlaces; ++i) {
        std::copy_n(fixture.begin() + 16 + i * kSlotBytes, kSlotFirstBytes, v1.begin() + 16 + i * kSlotFirstBytes);
    }
    ok = restore(v1);
    plugin = create();
    ok = ok && BytesOf(path) == v1 && plugin->RenameInWindow(u7, L"From v1") && BytesOf(bak) == v1;
    const auto upgraded = BytesOf(path);
    ok = ok && upgraded.size() == fixture.size() && TakeNumber(upgraded.data() + 4) == 2;
    for (int index = 0; ok && index < kUserPlaces; ++index) {
        const auto* old_record = v1.data() + 16 + index * kSlotFirstBytes;
        const auto* record = upgraded.data() + 16 + index * kSlotBytes;
        for (int byte = 0; byte < kSlotFirstBytes; ++byte) {
            if (index == 6 && byte >= 4 && byte < 4 + 2 * kNameRoom) continue;
            ok &= old_record[byte] == record[byte];
        }
        ok &= TakeFloat(record + kSlotFirstBytes) == 120.f;
        for (int byte = kSlotFirstBytes + 4; byte < kSlotBytes; ++byte) ok &= record[byte] == 0;
    }
    // Retain a separate isolated input for vst3_check --bank-b03 against the previous release.
    const auto converted = root / "compatibility";
    ok = ok && fs::create_directory(converted) && Write(converted / "user.bank", upgraded);
    Check(ok && create()->UserName(u7) == L"From v1", "B03 synthetic v1 to v2: all 90 records, tempo and exact backup");

    ok = restore(fixture);
    plugin = create();
    const Bytes saved_backup = BytesOf(bak);
    plugin->LoadPresetInWindow(u7);
    plugin->EditInWindow(0, Field::Time, 317.f, true, true);
    const auto draft_patch = plugin->patch_view(u7);
    const auto draft_tempo = plugin->tempo_view(u7);
    Bytes bad_magic = fixture, bad_size = fixture;
    bad_magic[0] = 'X';
    PutNumber(bad_size.data() + 8, 5000);
    const auto refuse_all = [&](const Bytes& bad) {
        const auto before_name = plugin->UserName(u7);
        return restore(bad) && !plugin->SaveInWindow(u7, u7, L"Self") && !plugin->SaveInWindow(0, u90, L"Copy")
            && !plugin->RenameInWindow(u7, L"Rename") && !plugin->ClearInWindow(u7)
            && BytesOf(path) == bad && BytesOf(bak) == saved_backup && plugin->UserName(u7) == before_name
            && plugin->edited(u7) && SamePatch(plugin->patch_view(u7), draft_patch)
            && SameTempo(plugin->tempo_view(u7), draft_tempo);
    };
    for (const auto& bad : {Bytes{}, Bytes(fixture.begin(), fixture.begin() + 8), Bytes(fixture.begin(), fixture.end() - 1), bad_magic, bad_size}) {
        ok = refuse_all(bad) && ok;
    }
    Check(ok, "B04 every write rejected for five corrupt inputs");
    Bytes future = fixture, extra = fixture, wider = fixture;
    PutNumber(future.data() + 4, 3);
    extra.resize(extra.size() + kSlotBytes);
    PutNumber(extra.data() + 8, kUserPlaces + 1);
    wider.resize(wider.size() + kUserPlaces);
    PutNumber(wider.data() + 12, kSlotBytes + 1);
    Check(refuse_all(future) && refuse_all(extra) && refuse_all(wider), "B05 unknown version, excess and extended records rejected");

    ok = restore(fixture);
    fault = Inject;
    fail_at = Stage::Read;
    ok = ok && !plugin->RenameInWindow(u7, L"No read") && plugin->bank_result() == BankResult::Unreadable && BytesOf(path) == fixture;
    fault = nullptr;
    fs::remove(path);
    ok = ok && !plugin->RefreshBank(true) && plugin->UserName(u7) == L"Seven"
        && !plugin->SaveInWindow(0, u7, L"Missing") && !fs::exists(path) && BytesOf(bak) == saved_backup;
    Check(ok, "B06 injected read denial and vanished file preserve old snapshots and disk");

    ok = true;
    for (Stage failure : {Stage::Backup, Stage::Partial, Stage::Sync, Stage::Replace}) {
        ok = restore(fixture) && ok;
        plugin = create();
        const Bytes old_backup = BytesOf(bak);
        fail_at = failure;
        fault = Inject;
        ok = !plugin->RenameInWindow(u7, L"Failed") && BytesOf(path) == fixture
            && BytesOf(bak) == (failure == Stage::Backup ? old_backup : fixture) && ok;
        fault = nullptr;
        ok = plugin->RenameInWindow(u7, L"Retried") && ok;
    }
    Check(ok, "B07 backup, short-write, sync and replace failures preserve primary and permit retry");

    ok = true;
    for (int cycle = 0; cycle < 100; ++cycle) {
        fs::remove(bak);
        fs::remove(path);
        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        const auto writer = [&](int index, const wchar_t* name, bool& done) {
            ready.fetch_add(1);
            while (!go.load()) std::this_thread::yield();
            BankResult result;
            for (int attempt = 0; attempt < 1000; ++attempt) {
                done = Change(path, index, name, result);
                if (result != BankResult::Busy) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        bool a = false, b = false;
        std::thread first_writer(writer, 0, L"Writer A", std::ref(a));
        std::thread second_writer(writer, 6, L"Writer B", std::ref(b));
        while (ready.load() != 2) std::this_thread::yield();
        go.store(true);
        first_writer.join();
        second_writer.join();
        plugin = create();
        ok = a && b && plugin->UserName(u1) == L"Writer A" && plugin->UserName(u7) == L"Writer B" && ok;
    }
    Check(ok, "B09 100 parallel two-instance transactions preserve both slots");

    ok = restore(fixture);
    auto first_editor = create(), second_editor = create();
    const auto token = first_editor->SavedSlot(u7);
    const auto stamp = fs::last_write_time(path);
    ok = ok && second_editor->RenameInWindow(u7, L"Changed");
    fs::last_write_time(path, stamp);
    ok = ok && !first_editor->SaveInWindow(u7, u7, L"Stale save") && first_editor->bank_result() == BankResult::Conflict;
    ok = ok && !first_editor->RenameInWindow(u7, L"Stale name") && first_editor->bank_result() == BankResult::Conflict;
    ok = ok && !first_editor->ClearInWindow(u7) && first_editor->bank_result() == BankResult::Conflict;
    ok = ok && first_editor->RefreshBank(true) && first_editor->UserName(u7) == L"Changed"
        && !first_editor->RenameInWindow(u7, L"Dialog display", &token)
        && first_editor->RenameInWindow(u7, L"Confirmed");
    Check(ok, "B10 stale target blocked even with unchanged stamp and open rename dialog");

    const auto original = BytesOf(bak);
    Bytes damaged = {'B','a','d'};
    ok = restore(damaged);
    plugin = create();
    ok = ok && !plugin->SaveInWindow(0, u1, L"No") && BytesOf(path) == damaged && BytesOf(bak) == original;
    ok = ok && Write(root / "damaged.bank", damaged) && restore(original);
    plugin = create();
    Check(ok && plugin->UserName(u7) == L"Changed", "B11 no automatic recovery; explicit restoration reads the backup");

    ok = restore(fixture);
    plugin = create();
    {
        os::BankLock lock;
        ok = ok && lock.Try(path.wstring()) == os::LockResult::Acquired
            && !plugin->RenameInWindow(u7, L"Locked") && plugin->bank_result() == BankResult::Busy;
    }
    Check(ok && plugin->RenameInWindow(u7, L"Unlocked"), "B12 lock is nonblocking on controller thread; accepts retry");

    ok = restore(fixture);
    plugin = create();
    first_editor = create();
    second_editor = create();
    Check(ok && CheckAudioDuringBankWrite(*plugin, *first_editor, *second_editor),
        "B12 signal is unchanged on the instance stalled at disk sync and another writer gets Busy");

    ok = restore(fixture);
    first_editor = create();
    second_editor = create();
    first_editor->SaveInWindow(1, u1, L"Temporary seed");
    first_editor->LoadPresetInWindow(u1);
    first_editor->EditInWindow(0, Field::Time, 333.f, true, true);
    const bool draft = first_editor->edited(u1);
    const auto edited_patch = first_editor->patch_view(u1);
    const auto edited_tempo = first_editor->tempo_view(u1);
    const Bytes before_modify = BytesOf(path);
    ok = ok && second_editor->RenameInWindow(u7, L"From B") && before_modify != BytesOf(path);
    const Bytes externally_written = BytesOf(path);
    ok = ok && first_editor->RefreshBank(true) && first_editor->UserName(u7) == L"From B";
    Check(ok && draft && first_editor->edited(u1) && BytesOf(path) == externally_written
        && SamePatch(first_editor->patch_view(u1), edited_patch) && SameTempo(first_editor->tempo_view(u1), edited_tempo),
        "B13 refresh preserves edited draft and does not write bank");

    ok = restore(fixture);
    first_editor = create();
    second_editor = create();
    first_editor->LoadPresetInWindow(u1);
    first_editor->EditInWindow(0, Field::Time, 371.f, true, true);
    const auto preserved = first_editor->patch_view(u1);
    ok = ok && second_editor->RenameInWindow(u1, L"External name") && first_editor->RefreshBank(true)
        && !first_editor->SaveInWindow(u1, u1, L"Stale save") && first_editor->bank_result() == BankResult::Conflict
        && first_editor->RenameInWindow(u1, L"Reviewed name")
        && !first_editor->SaveInWindow(u1, u1, L"Still stale") && first_editor->bank_result() == BankResult::Conflict
        && first_editor->SaveInWindow(u1, u90, L"Recovered draft");
    plugin = create();
    Check(ok && plugin->UserName(u1) == L"Reviewed name" && SamePatch(preserved, plugin->patch_view(u90)),
        "B10 renaming never silently rebases an already stale draft; Save As works");

    ok = restore(fixture);
    first_editor = create();
    second_editor = create();
    first_editor->LoadPresetInWindow(u1);
    first_editor->SetupMacros(true);
    first_editor->ControlInWindow(0, .75f, true, true);
    const auto original_sound = first_editor->CaptureForSave(u1);
    const auto original_base = first_editor->SaveBase(u1);
    const auto dest = first_editor->SavedSlot(u90);
    second_editor->LoadPresetInWindow(u1);
    second_editor->TempoInWindow(137.f);
    second_editor->EditInWindow(0, Field::Time, 397.f, true, true);
    ok = ok && second_editor->SaveInWindow(u1, u1, L"Another sound") && first_editor->RefreshBank(true);
    const auto changed = first_editor->CaptureForSave(u1);
    ok = ok && !SamePatch(original_sound.patch, changed.patch) && changed.tempo.bpm == 137.f
        && !first_editor->SaveInWindow(u1, u1, L"Stale source", &original_base, &original_sound)
        && first_editor->bank_result() == BankResult::Conflict
        && first_editor->SaveInWindow(u1, u90, L"Snapshot", &dest, &original_sound);
    plugin = create();
    Check(ok && SamePatch(original_sound.patch, plugin->patch_view(u90))
        && SameTempo(original_sound.tempo, plugin->tempo_view(u90))
        && SameSlot(second_editor->SavedSlot(u1), plugin->SavedSlot(u1)),
        "B13 Save As keeps captured sound, macros and tempo through source replacement");

    const fs::path config = root / "Config";
#if defined(_WIN32)
    Environment("APPDATA", config);
#elif defined(__APPLE__)
    Environment("HOME", config);
#else
    Environment("XDG_CONFIG_HOME", config);
#endif
    const fs::path actual = os::ConfigFolder();
    const auto old_path = actual / "MultiTap Delay" / "user.bank";
    fs::create_directories(old_path.parent_path());
    ok = Write(old_path, fixture) && Write(old_path.wstring() + L".favorites", favourite);
    Environment("MULTITAP_USER_BANK", {});
    const auto new_dir = actual / "Arcane Harmonics" / "Atavachron";
    for (const auto stage : {Stage::LegacyBank, Stage::LegacyFavorites}) {
        fail_at = stage;
        fault = Inject;
        plugin = create();
        fault = nullptr;
        ok = ok && !fs::exists(new_dir) && !plugin->SaveInWindow(0, u1, L"Cannot replace source")
            && BytesOf(old_path) == fixture && BytesOf(old_path.wstring() + L".favorites") == favourite;
    }
#if defined(_WIN32)
    HANDLE denied = CreateFileW(old_path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (denied == INVALID_HANDLE_VALUE) return 20;
    plugin = create();
    CloseHandle(denied);
    ok = ok && !fs::exists(new_dir) && !plugin->user_used(u1);
#endif
    Check(ok, "B14 failed legacy imports leave both originals intact and no empty destination");
    plugin = create();
    const auto migrated = fs::path(plugin->bank_path());
    ok = ok && BytesOf(migrated) == fixture && BytesOf(migrated.wstring() + L".favorites") == favourite
        && BytesOf(old_path) == fixture && plugin->RenameInWindow(u7, L"New location");
    plugin = create();
    Check(ok && plugin->UserName(u7) == L"New location" && BytesOf(old_path) == fixture, "B14 isolated profile migrates exactly once");
    // Use a different profile: the process test runner needs the original migrated file.
    const auto existing = actual / "Already present";
    fs::create_directories(existing);
    Check(ImportLegacyBank(old_path.wstring(), existing.wstring()) && fs::is_empty(existing),
        "B14 a deliberately empty library is not silently re-imported");
    return failures ? 1 : 0;
}
