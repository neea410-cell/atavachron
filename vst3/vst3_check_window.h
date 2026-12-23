// The window checks Windows, Linux and macOS share: a WindowDriver attaches the plug-in's view to a host's window of
// that system, clicks it as the system sends a user's clicks, gives the host's run loop time and reads the view back as
// a picture. The checks then do the same everywhere: Solo is heard in real time only (A02), the five layouts at four
// sizes, a click where it is drawn, the window closed and opened again (U03), a save the bank refuses and the same
// save again (U04), and a patch saved by the window's list (R03 in compat_check). Part of vst3_check.cpp, inside its
// namespace; the drivers of Linux and macOS are in vst3_check_x11.h and vst3_check_mac.h.

#if !defined(_WIN32)
/// One slot of the user's bank, read from its file as the description has it (multitap_vst3.cpp, "the user's patches").
/// On Windows vst3_check has it with the checks that drive the Win32 window.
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
#endif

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

bool PutFile(const std::string& path, const std::vector<unsigned char>& bytes) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    return std::fclose(file) == 0 && written;
}

void MakeFolder(const std::string& path) {
#if defined(_WIN32)
    CreateDirectoryA(path.c_str(), nullptr);
#else
    mkdir(path.c_str(), 0755);
#endif
}

void RemoveFolder(const std::string& path) {
#if defined(_WIN32)
    RemoveDirectoryA(path.c_str());
#else
    rmdir(path.c_str());
#endif
}

void UseBankFile(const std::string& path) {
#if defined(_WIN32)
    SetEnvironmentVariableA("MULTITAP_USER_BANK", path.c_str());
#else
    setenv("MULTITAP_USER_BANK", path.c_str(), 1);
#endif
}

/// The bank's lock held as another program holds it while it writes the bank (multitap_vst3.cpp, BankLock).
struct HeldLock {
#if defined(_WIN32)
    HANDLE file = INVALID_HANDLE_VALUE;
    bool Hold(const std::string& path) {
        file = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
        OVERLAPPED at = {};
        return file != INVALID_HANDLE_VALUE && LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at);
    }
    void Release() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
#else
    int file = -1;
    bool Hold(const std::string& path) {
        file = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        return file >= 0 && flock(file, LOCK_EX | LOCK_NB) == 0;
    }
    void Release() {
        if (file >= 0) close(file);
        file = -1;
    }
#endif
    ~HeldLock() { Release(); }
};

// ---- the window of a host, on each system --------------------------------------------------------------------------------

/// The view as drawn, RGB, in pixels.
struct Shot {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgb;
    unsigned At(int x, int y) const {
        const std::uint8_t* p = rgb.data() + (static_cast<std::size_t>(y) * width + x) * 3;
        return static_cast<unsigned>(p[0]) << 16 | static_cast<unsigned>(p[1]) << 8 | p[2];
    }
};

/// Something is drawn: many colours, and the paper does not cover nearly all of it.
bool ShotDrawn(const Shot& shot) {
    if (shot.width == 0 || shot.height == 0) return false;
    std::vector<unsigned> seen;
    std::size_t paper = 0, total = 0;
    for (int y = 0; y < shot.height; y += 3) {
        for (int x = 0; x < shot.width; x += 3) {
            const unsigned colour = shot.At(x, y);
            ++total;
            if (colour == shot.At(0, 0)) ++paper;
            if (seen.size() < 400 && std::find(seen.begin(), seen.end(), colour) == seen.end()) seen.push_back(colour);
        }
    }
    return seen.size() > 40 && paper * 10 < total * 9;
}

/// The share of the pixels two pictures differ in, within [left, right) x [top, bottom) of the first's pixels - all
/// of them when the sizes differ.
double ShotsDiffer(const Shot& one, const Shot& other, int left = 0, int top = 0, int right = -1, int bottom = -1) {
    if (one.width != other.width || one.height != other.height || one.width == 0) return 1.0;
    right = right < 0 || right > one.width ? one.width : right;
    bottom = bottom < 0 || bottom > one.height ? one.height : bottom;
    std::size_t changed = 0, all = 0;
    for (int y = top; y < bottom; ++y) {
        for (int x = left; x < right; ++x) {
            changed += one.At(x, y) != other.At(x, y) ? 1 : 0;
            ++all;
        }
    }
    return all == 0 ? 0.0 : static_cast<double>(changed) / static_cast<double>(all);
}

/// A host's window on this system, the view attached to it as that system's hosts attach it. Points are the view's
/// own (y down); pictures are in pixels, `density` of them a point.
struct WindowDriver {
    double density = 1.0;
    virtual ~WindowDriver() = default;
    virtual const char* System() const = 0;
    virtual bool Ready() const = 0;
    /// Attached at the host's scale 1, the host's window as large as the view asks; false when it is not shown.
    virtual bool Open(Steinberg_IPlugView* view) = 0;
    /// removed() and the frame taken back; false when the view's window is still there or the host's run loop is held.
    virtual bool Close(Steinberg_IPlugView* view) = 0;
    /// A click, and time for the view to take it - longer than a double click.
    virtual void Click(int x, int y) = 0;
    virtual void DoubleClick(int x, int y) = 0;
    virtual void Pump(int milliseconds) = 0;
    /// The view's window, in points.
    virtual bool ViewSize(int& width, int& height) = 0;
    /// The view as drawn; empty when it cannot be read back.
    virtual Shot Picture() = 0;
    /// The windows of this program a user would see: a dialog of the plug-in's would be one more.
    virtual int TopWindows() = 0;
    virtual int FrameHolds() const = 0;
};

std::unique_ptr<WindowDriver> MakeWindowDriver();

#if defined(_WIN32)
/// Windows: the transparent host window of the other checks (MakeHostWindow), messages sent as Windows sends them.
struct Win32Driver : WindowDriver {
    Frame frame;
    HWND child = nullptr;

    const char* System() const override { return "Windows"; }
    bool Ready() const override { return true; }
    bool Open(Steinberg_IPlugView* view) override {
        void* object = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &object) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(object);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        Steinberg_ViewRect size = {};
        view->lpVtbl->getSize(view, &size);
        frame.window = MakeHostWindow(size.right - size.left, size.bottom - size.top);
        view->lpVtbl->setFrame(view, frame.AsFrame());
        const bool attached = view->lpVtbl->attached(view, frame.window, "HWND") == Steinberg_kResultOk;
        child = GetWindow(frame.window, GW_CHILD);
        ::Pump(150);
        return attached && child != nullptr;
    }
    bool Close(Steinberg_IPlugView* view) override {
        const bool removed = view->lpVtbl->removed(view) == Steinberg_kResultOk;
        view->lpVtbl->setFrame(view, nullptr);
        const bool gone = child == nullptr || !IsWindow(child);
        DestroyWindow(frame.window);
        frame.window = nullptr;
        child = nullptr;
        return removed && gone;
    }
    void Click(int x, int y) override {
        ClickAt(child, x, y);
        ::Pump(60);
    }
    void DoubleClick(int x, int y) override {
        DoubleClickAt(child, x, y);
        ::Pump(60);
    }
    void Pump(int milliseconds) override { ::Pump(milliseconds); }
    bool ViewSize(int& width, int& height) override {
        RECT client = {};
        const bool known = child != nullptr && GetClientRect(child, &client) != 0;
        width = known ? client.right : 0;
        height = known ? client.bottom : 0;
        return known;
    }
    Shot Picture() override {
        const struct Picture picture = PictureOf(child, false);
        Shot shot;
        shot.width = picture.width;
        shot.height = picture.height;
        shot.rgb = picture.rgb;
        return shot;
    }
    int TopWindows() override {
        struct Count {
            int windows = 0;
        } count;
        EnumWindows([](HWND window, LPARAM into) -> BOOL {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process == GetCurrentProcessId() && IsWindowVisible(window)) ++reinterpret_cast<Count*>(into)->windows;
            return TRUE;
        }, reinterpret_cast<LPARAM>(&count));
        return count.windows;
    }
    int FrameHolds() const override { return static_cast<int>(frame.holds); }
};

std::unique_ptr<WindowDriver> MakeWindowDriver() { return std::unique_ptr<WindowDriver>(new Win32Driver()); }
#endif

// ---- the layouts, where a user clicks ------------------------------------------------------------------------------------

constexpr const char* kLayoutNames[5] = {"compact", "wide", "matrix", "modern", "vintage"};

/// A layout's size at 100 % (multitap_vst3.cpp): Compact 628 x 608, the others 1120 x 700.
int LayoutWidth(unsigned mode) { return mode == 0 ? 628 : 1120; }
int LayoutHeight(unsigned mode) { return mode == 0 ? 608 : 700; }

/// A project's view state in `mode` at `zoom` (ViewStateBytes: each layout keeps a size of its own).
std::vector<unsigned char> ViewStateAt(unsigned mode, float zoom) {
    auto bytes = ViewStateBytes(mode);
    const std::size_t zoom_at[5] = {8, 16, 32, 36, 52};
    std::memcpy(bytes.data() + zoom_at[mode], &zoom, 4);
    return bytes;
}

/// Where the patch's name and its list are in a layout at 100 % (multitap_vst3.cpp: NameBox, ListBox, the list's
/// actions and rows): a click on the name drops the list down, its first action is Save, its rows follow.
struct ListPlaces {
    int name_x, name_y;
    int save_x, save_y;
    int row_x, rows_top, row_height;
    int Row(int row) const { return rows_top + row * row_height + row_height / 2; }
};

ListPlaces ListPlacesOf(unsigned mode) {
    if (mode == 0) return {200, 25, 109, 53, 180, 131, 19};          // Compact: list 476 wide from 60, rows of 19 from 131
    if (mode == 4) return {205, 147, 102, 223, 160, 318, 27};        // Vintage: the name in the display, list from 40, 208
    return {346, 31, 277, 67, 335, 162, 27};                         // Expert Wide, Matrix, Modern: list 610 wide from 215, 52
}

/// The view of `plugin` in `mode` at `zoom`, attached by `driver`; nullptr when it is not shown (and then let go of).
Steinberg_IPlugView* OpenIn(WindowDriver& driver, Instance& plugin, unsigned mode, float zoom = 1.0f) {
    Stream state;
    state.bytes = ViewStateAt(mode, zoom);
    plugin.controller->lpVtbl->setState(plugin.controller, state.AsStream());
    Steinberg_IPlugView* view = plugin.controller->lpVtbl->createView(plugin.controller, "editor");
    if (view == nullptr) {
        return nullptr;
    }
    if (!driver.Open(view)) {
        driver.Close(view);
        view->lpVtbl->release(view);
        return nullptr;
    }
    return view;
}

bool CloseView(WindowDriver& driver, Steinberg_IPlugView*& view) {
    if (view == nullptr) return false;
    const bool closed = driver.Close(view);
    view->lpVtbl->release(view);
    view = nullptr;
    return closed;
}

/// The edited patch saved by the window's list as a user saves it: the name clicked, the list's Save, a row - a user
/// slot -, the name typed as a host passes keys on (IPlugView::onKeyDown), Return; `cancel`: Escape instead.
void SaveByList(WindowDriver& driver, Steinberg_IPlugView* view, unsigned mode, int row, const char* name, bool cancel = false) {
    const ListPlaces at = ListPlacesOf(mode);
    view->lpVtbl->onKeyDown(view, 0, 6, 0);          // Escape first: no list left dropped down
    driver.Pump(50);
    driver.Click(at.name_x, at.name_y);
    driver.Click(at.save_x, at.save_y);
    driver.Click(at.row_x, at.Row(row));
    for (const char* letter = name; *letter != '\0'; ++letter) {
        view->lpVtbl->onKeyDown(view, static_cast<Steinberg_char16>(*letter), *letter == ' ' ? 7 : 0, 0);
    }
    view->lpVtbl->onKeyDown(view, 0, cancel ? 6 : 4, 0);    // VST3's Escape and Return
    driver.Pump(200);
}

std::string PatchLabel(Instance& plugin, int place) {
    Steinberg_Vst_String128 text = {};
    plugin.controller->lpVtbl->getParamStringByValue(plugin.controller, kPatchParameter, NormalizedOf(place), text);
    return Narrow(text);
}

int ShownPlace(Instance& plugin) {
    return static_cast<int>(plugin.controller->lpVtbl->getParamNormalized(plugin.controller, kPatchParameter) * (kPlaces - 1) + 0.5);
}

void SaveShot(const Paths& paths, const std::string& name, const Shot& shot) {
    if (shot.width > 0) png::WriteRgb(paths.folder + kSeparator + name, shot.rgb.data(), shot.width, shot.height);
}

// ---- A02: Solo is heard in real time only ----------------------------------------------------------------------------------

/// A 10 ms tap feeding a 20 ms one (CheckSolo on Windows): the second tap's Solo, clicked in Expert Wide, mutes the dry
/// sound and the first tap in real time; an offline render plays the whole mix meanwhile; clicked again, the mix is back.
void CheckSoloOffline(Module& module, HostContext& host, WindowDriver& driver) {
    Instance plugin;
    auto patch = ud::BlankPatch();
    patch.band[0].on = patch.band[1].on = true;
    patch.band[0].time_ms = 10.0f;
    patch.band[1].time_ms = 20.0f;
    patch.band[0].pan = -10.0f;
    patch.band[1].pan = 10.0f;
    patch.band[1].connect = 1;
    if (!plugin.Make(module, host, nullptr) || !plugin.RecallState(StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, patch}}))
        || !plugin.Start(48000)) {
        Report(false, "A02 %s window, Solo: start", driver.System());
        return;
    }
    Steinberg_IPlugView* view = OpenIn(driver, plugin, 1);
    if (view == nullptr) {
        Report(false, "A02 %s window, Solo: the view in Expert Wide", driver.System());
        plugin.Stop();
        plugin.Free();
        return;
    }
    bool played = true;
    const auto response = [&](bool offline) {
        Stereo out;
        out.Resize(3072);
        float signal[512] = {};
        for (int block = 0; block < 6; ++block) {
            signal[0] = block == 1 ? 0.125f : 0.0f;
            played = played && plugin.Play(signal, signal, out.left.data() + block * 512, out.right.data() + block * 512, 512, nullptr,
                                            nullptr, nullptr, offline) == Steinberg_kResultOk;
        }
        return out;
    };
    const auto impulse = [](const Stereo& signal, int delay_ms) {
        const int index = 512 + delay_ms * 48;
        return std::fabs(signal.left[index]) + std::fabs(signal.right[index]);
    };
    const auto full = response(false);
    driver.Click(366, 301);                          // tap 2's Solo
    const auto second = response(false);
    const auto offline = response(true);
    const auto resumed = response(false);
    driver.Click(366, 301);                          // again: the whole mix
    const auto back = response(false);
    const bool soloed = impulse(full, 0) > 0 && impulse(full, 10) > 0 && impulse(second, 0) == 0 && impulse(second, 10) == 0
        && impulse(second, 20) == impulse(full, 20) && impulse(second, 20) > 0 && impulse(second, 30) == impulse(full, 30);
    const bool offline_whole = Compare(full, offline).samples == 0;
    const bool resumed_solo = Compare(second, resumed).samples == 0;
    const bool restored = Compare(full, back).samples == 0;
    CloseView(driver, view);
    plugin.Stop();
    plugin.Free();
    Report(played && soloed && offline_whole && resumed_solo && restored,
           "A02 %s window: tap 2's Solo mutes the dry sound and tap 1 in real time, its echo of tap 1 kept (%d); an offline render "
           "meanwhile plays the whole mix (%d); real time again soloed (%d); a second click brings the mix back (%d)",
           driver.System(), soloed, offline_whole, resumed_solo, restored);
}

// ---- U03: five layouts, four sizes, clicks where drawn, the window closed and opened again -------------------------------

void CheckViewSizes(Module& module, HostContext& host, const Paths& paths, WindowDriver& driver) {
    Instance plugin;
    const int place = PlaceOfName("611");
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(place) || !plugin.Start(48000.0)) {
        Report(false, "U03 %s window: start", driver.System());
        return;
    }
    const auto feed = [&]() {
        float in[512] = {}, left[512], right[512];
        for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
    };
    // The patch as it sounds: 611's draft if there is one, else the factory's; with the bypass and LEVEL.
    const auto sound_of = [&]() {
        const auto state = plugin.State();
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(state, &edits);
        std::vector<unsigned char> bytes(state.begin(), state.begin() + std::min<std::size_t>(24, state.size()));
        const ud::Patch* patch = &ud::kPedalPatches.patch[place];
        for (const auto& edit : edits) {
            if (edit.first == 611) patch = &edit.second;
        }
        const auto patch_bytes = PatchBytes(*patch);
        bytes.insert(bytes.end(), patch_bytes.begin(), patch_bytes.end());
        return bytes;
    };
    const auto tap_on = [&](int band) {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) return edit.second.band[band].on;
        }
        return ud::kPedalPatches.patch[place].band[band].on;
    };
    const auto sound_before = sound_of();
    const float zooms[4] = {0.75f, 1.0f, 1.5f, 2.0f};
    int shown = 0, clicked = 0, openings = 0;
    std::string wrong;
    for (const float zoom : zooms) {
        for (unsigned mode = 0; mode < 5; ++mode) {
            ++openings;
            const int want_width = static_cast<int>(std::lround(LayoutWidth(mode) * zoom));
            const int want_height = static_cast<int>(std::lround(LayoutHeight(mode) * zoom));
            Steinberg_IPlugView* view = OpenIn(driver, plugin, mode, zoom);
            int width = 0, height = 0;
            Steinberg_ViewRect asked = {};
            if (view != nullptr) view->lpVtbl->getSize(view, &asked);
            const bool sized = view != nullptr && driver.ViewSize(width, height) && width == want_width && height == want_height
                && asked.right - asked.left == want_width && asked.bottom - asked.top == want_height;
            driver.Pump(150);
            const Shot shot = view != nullptr ? driver.Picture() : Shot{};
            const bool drawn = ShotDrawn(shot);
            if (zoom != 1.0f) {
                SaveShot(paths, std::string("u03-") + kLayoutNames[mode] + "-" + std::to_string(std::lround(zoom * 100)) + ".png", shot);
            }
            shown += sized && drawn ? 1 : 0;
            if (!(sized && drawn)) {
                char line[160];
                std::snprintf(line, sizeof(line), " [%s %d %%: %d x %d, drawn %d]", kLayoutNames[mode], static_cast<int>(std::lround(zoom * 100)),
                              width, height, drawn);
                wrong += line;
            }
            // Expert Wide: a double click on tap 8's number where it is drawn at this size switches it off and on.
            if (mode == 1 && view != nullptr) {
                const int x = static_cast<int>(std::lround((194 + 120 * 7) * zoom)), y = static_cast<int>(std::lround(301 * zoom));
                const bool before = tap_on(7);
                driver.DoubleClick(x, y);
                feed();
                const bool off = !tap_on(7);
                driver.DoubleClick(x, y);
                feed();
                clicked += before && off && tap_on(7) ? 1 : 0;
            }
            if (view != nullptr) CloseView(driver, view);
        }
    }
    Report(shown == openings, "U03 %s window: the five layouts at 75, 100, 150 and 200 %%, each opened at the size its project keeps "
           "and drawn: %d/%d%s", driver.System(), shown, openings, wrong.c_str());
    Report(clicked == 4, "U03 %s window: a double click on tap 8's number where Expert Wide draws it at 75, 100, 150 and 200 %% switches "
           "it off and on again: %d/4 - no offset of the click", driver.System(), clicked);

    // The About card (by the wordmark), for the picture of the version; Escape takes it away.
    {
        Steinberg_IPlugView* view = OpenIn(driver, plugin, 1);
        if (view != nullptr) {
            driver.Click(80, 30);
            SaveShot(paths, "about.png", driver.Picture());
            view->lpVtbl->onKeyDown(view, 0, 6, 0);
            driver.Pump(100);
            CloseView(driver, view);
        }
    }

    // Ten times closed and opened again in one instance, as the project left it: Matrix at 150 %.
    Steinberg_IPlugView* first = OpenIn(driver, plugin, 2, 1.5f);
    Stream kept_before;
    plugin.controller->lpVtbl->getState(plugin.controller, kept_before.AsStream());
    bool first_closed = first != nullptr && CloseView(driver, first);
    int again = 0;
    for (int time = 0; time < 10; ++time) {
        Steinberg_IPlugView* view = plugin.controller->lpVtbl->createView(plugin.controller, "editor");
        bool good = view != nullptr && driver.Open(view);
        int width = 0, height = 0;
        good = good && driver.ViewSize(width, height) && width == 1680 && height == 1050;
        driver.Pump(100);
        good = good && ShotDrawn(driver.Picture());
        if (view != nullptr) {
            good = driver.Close(view) && good;
            view->lpVtbl->release(view);
        }
        again += good ? 1 : 0;
    }
    Stream kept_after;
    plugin.controller->lpVtbl->getState(plugin.controller, kept_after.AsStream());
    const bool view_kept = !kept_before.bytes.empty() && kept_before.bytes == kept_after.bytes;
    const bool sound_kept = sound_of() == sound_before;
    plugin.Stop();
    const std::uint32_t left = plugin.Free();
    Report(first_closed && again == 10 && view_kept && sound_kept && left == 0 && driver.FrameHolds() == 1,
           "U03 %s window: closed and opened again 10 times in one instance - Matrix at 150 %% each time (1680 x 1050), drawn: %d/10; "
           "the view state as it was %d; the patch, bypass and LEVEL untouched %d; nothing held at the end (%u, frame %d)",
           driver.System(), again, view_kept, sound_kept, left, driver.FrameHolds());
}

// ---- U04: a save the bank refuses, in every layout --------------------------------------------------------------------------

/// The bank busy (another program holds its lock), damaged (not a bank) or unreadable (a folder where the file should
/// be): the save of the edited 011 to U2 by the list fails, the window says why and what to do - no dialog of its own
/// -, nothing is written and the patch stays edited; the cause taken away, the same save goes through. Escape while
/// the name is typed saves nothing. The pictures are written as u04-<layout>-<cause>.png and ...-again.png. LM-01: the
/// notice goes as soon as the save goes through - the window 6 s later (when it would have gone on its own) is the same.
// A notice's line is 2 - 3 % of a window (0.020 - 0.033 measured with 0.8 before LM-01); what moves in a window at rest -
// Vintage's wave on its display and its TAP TEMPO LED - is some 0.3 %.
constexpr double kNoticeGone = 0.01;
void CheckBankNotices(Module& module, HostContext& host, const Paths& paths, WindowDriver& driver) {
    const std::string folder = paths.folder + kSeparator + "u04";
    MakeFolder(folder);
    const std::string bank = folder + kSeparator + "user.bank";
    const auto good = BankBytes();
    const std::vector<unsigned char> bad = {'B', 'a', 'd'};
    ud::Patch edited = ud::kPedalPatches.patch[PlaceOfName("011")];
    edited.band[4].time_ms = 600.0f;
    const auto project = StateBytes(11, false, 0, std::vector<ControlBytes>(8), {{11, edited}});
    const char* causes[3] = {"busy", "damaged", "unreadable"};
    const int u2 = kFactoryPlaces + 1;
    int refused = 0, cancelled = 0, saved_again = 0, cases = 0, dialogs = 0, cleared = 0;
    double stale = 0.0;
    std::string wrong;
    for (unsigned mode = 0; mode < 5; ++mode) {
        for (int cause = 0; cause < 3; ++cause) {
            ++cases;
            RemoveFolder(bank);
            for (const char* tail : {"", ".bak", ".new", ".lock"}) std::remove((bank + tail).c_str());
            PutFile(bank, good);
            UseBankFile(bank);
            Instance plugin;
            if (!plugin.Make(module, host, nullptr) || !plugin.RecallState(project)) {
                wrong += std::string(" [") + kLayoutNames[mode] + " " + causes[cause] + ": start]";
                if (plugin.component != nullptr) plugin.Free();
                continue;
            }
            Steinberg_IPlugView* view = OpenIn(driver, plugin, mode);
            if (view == nullptr) {
                wrong += std::string(" [") + kLayoutNames[mode] + " " + causes[cause] + ": view]";
                plugin.Free();
                continue;
            }
            const int windows_open = driver.TopWindows();             // the host's with the view in it
            // Escape while naming, once in each layout: nothing written, nothing said.
            if (cause == 0) {
                SaveByList(driver, view, mode, 1, "Not This", true);
                cancelled += FileBytes(bank) == good && PatchLabel(plugin, u2) == "U2 (empty)" ? 1 : 0;
            }
            HeldLock lock;
            bool caused = true;
            if (cause == 0) caused = lock.Hold(bank + ".lock");
            if (cause == 1) caused = PutFile(bank, bad);
            if (cause == 2) {
                std::remove(bank.c_str());
                MakeFolder(bank);
            }
            const Shot before = driver.Picture();
            SaveByList(driver, view, mode, 1, "U04 Saved");
            const Shot failed = driver.Picture();
            const bool no_dialog = driver.TopWindows() == windows_open;
            SaveShot(paths, std::string("u04-") + kLayoutNames[mode] + "-" + causes[cause] + ".png", failed);
            std::vector<std::pair<int, ud::Patch>> drafts;
            EditedIn(plugin.State(), &drafts);
            const bool still_edited = drafts.size() == 1 && drafts[0].first == 11 && PatchBytes(drafts[0].second) == PatchBytes(edited);
            const bool untouched = cause == 0 ? FileBytes(bank) == good : cause == 1 ? FileBytes(bank) == bad : FileBytes(bank).empty();
            const bool said = ShotsDiffer(before, failed) > 0.0005;
            const bool refused_here = caused && untouched && still_edited && said && PatchLabel(plugin, u2) == "U2 (empty)";
            refused += refused_here ? 1 : 0;
            // The cause taken away, the same save again.
            lock.Release();
            if (cause == 1) PutFile(bank, good);
            if (cause == 2) {
                RemoveFolder(bank);
                PutFile(bank, good);
            }
            view->lpVtbl->onKeyDown(view, 0, 6, 0);
            driver.Pump(100);
            SaveByList(driver, view, mode, 1, "U04 Saved");
            const Shot saved = driver.Picture();
            SaveShot(paths, std::string("u04-") + kLayoutNames[mode] + "-" + causes[cause] + "-again.png", saved);
            const BankSlot slot = SlotOf(bank, 1);
            const bool through = slot.read && slot.used && slot.name == u"U04 Saved" && slot.patch == PatchBytes(edited)
                && PatchLabel(plugin, u2) == "U2 U04 Saved" && ShownPlace(plugin) == u2 && ShotsDiffer(failed, saved) > 0.0005;
            saved_again += through ? 1 : 0;
            dialogs += no_dialog && driver.TopWindows() == windows_open ? 0 : 1;
            if (cause == 0) {                       // LM-01, once in each layout
                driver.Pump(6000);
                const double apart = ShotsDiffer(saved, driver.Picture());
                stale = std::max(stale, apart);
                cleared += apart <= kNoticeGone ? 1 : 0;
                if (apart > kNoticeGone) {
                    char line[120];
                    std::snprintf(line, sizeof(line), " [%s: the notice still there, %.4f of the window apart 6 s later]", kLayoutNames[mode], apart);
                    wrong += line;
                    SaveShot(paths, std::string("u04-") + kLayoutNames[mode] + "-later.png", driver.Picture());
                }
            }
            if (!refused_here || !through) {
                char line[200];
                std::snprintf(line, sizeof(line), " [%s %s: caused %d, file as it was %d, still edited %d, said %d; again: slot %d \"%s\", shown U%d]",
                              kLayoutNames[mode], causes[cause], caused, untouched, still_edited, said, slot.used,
                              std::string(slot.name.begin(), slot.name.end()).c_str(), ShownPlace(plugin) - kFactoryPlaces + 1);
                wrong += line;
            }
            CloseView(driver, view);
            plugin.Free();
        }
    }
    RemoveFolder(bank);
    UseBankFile(paths.bank);
    Report(refused == cases && saved_again == cases && cancelled == 5 && dialogs == 0 && cleared == 5,
           "U04 %s window, in each of the five layouts with the bank busy, damaged and unreadable: the save of the edited 011 to U2 "
           "refused with a notice in the window, the file as it was and the patch still edited %d/%d; the cause taken away, the same "
           "save goes through %d/%d - and its notice gone at once (LM-01): the window 6 s later the same %d/5 (at most %.4f of its "
           "pixels apart); Escape while naming saves nothing %d/5; no window of its own %d%s",
           driver.System(), refused, cases, saved_again, cases, cleared, stale, cancelled, dialogs == 0, wrong.c_str());
}

/// UI-03 and UI-04 (0.8), on every system, in each of the five layouts at 100 and 150 %: the arrow left of the grip opens the
/// strip under the layout - the view higher by it (138, in Compact 163) at once, as asked of the host's frame, the layout as
/// it was, the strip drawn. Each of the six tabs, clicked where it is drawn: the view as high, the layout the same to the
/// pixel, its own tab lit, and a key of its page does its work - Space mapped, a pattern applied, the sound varied, an end
/// captured, a demo loaded, a control moved. The Macros button then goes to Macros and from there gives the room back.
void CheckStripWindow(Module& module, HostContext& host, const Paths& paths, WindowDriver& driver) {
    int right = 0, cases = 0;
    std::string wrong;
    std::vector<ControlBytes> controls(8);
    controls[7] = {0.0f, ud::ControlTarget::Feedback, 6, 0.0f, 10.0f};
    for (const float zoom : {1.0f, 1.5f}) {
        for (unsigned mode = 0; mode < 5; ++mode) {
            ++cases;
            Instance plugin;
            const StripPlaces places{mode};
            const auto at = [&](int n) { return static_cast<int>(std::lround(n * zoom)); };
            const auto click = [&](Place place) { driver.Click(at(place.x), at(place.y)); };
            const auto press = [&](const Area& area) { click(area.middle()); };
            // The mouse on nothing: under the page's keys, in the strip's lower margin, or in the layout's top one.
            const auto rest = [&]() { driver.Click(at(3), at(places.top() + places.height() - 3)); };
            Steinberg_IPlugView* view = nullptr;
            if (plugin.Make(module, host, nullptr) && plugin.RecallState(StateBytes(712, false, 0, controls)) && plugin.Start(48000.0)) {
                view = OpenIn(driver, plugin, mode, zoom);
            }
            bool grown = false, kept = false, drawn = false, back = false;
            int steady = 0, same = 0, lit = 0, width = 0, height = 0;
            unsigned worked = 0;
            if (view != nullptr) {
                driver.Pump(150);
                const Shot before = driver.Picture();
                press(places.arrow());
                driver.Pump(150);
                Steinberg_ViewRect told = {};
                view->lpVtbl->getSize(view, &told);
                const auto as_high = [&]() {
                    return driver.ViewSize(width, height) && width == at(places.width()) && std::abs(height - at(places.top() + places.height())) <= 1;
                };
                grown = as_high() && told.right - told.left == width && told.bottom - told.top == height;
                const Shot open = driver.Picture();
                // The layout under its top row, line by line: the same, but for a level or so of its fine lines and the lamp; the
                // arrow that opened the strip is gone.
                const auto pixel = [&](int n) { return static_cast<int>(at(n) * driver.density); };
                std::size_t apart = 0, all = 0;
                for (int y = pixel(80); y < pixel(places.top() - 20) && open.width == before.width && y < open.height && y < before.height; ++y) {
                    for (int x = 0; x < before.width - pixel(20); ++x) {
                        const unsigned one = before.At(x, y), other = open.At(x, y);
                        const auto step = [&](int shift) { return std::abs(static_cast<int>(one >> shift & 0xff) - static_cast<int>(other >> shift & 0xff)); };
                        apart += step(16) > 12 || step(8) > 12 || step(0) > 12 ? 1 : 0;
                        ++all;
                    }
                }
                kept = all > 0 && apart * 1000 < all;
                Shot under;
                under.width = open.width;
                under.height = open.height - pixel(places.top());
                if (under.height > 0) {
                    under.rgb.assign(open.rgb.end() - static_cast<std::ptrdiff_t>(under.height) * under.width * 3, open.rgb.end());
                    drawn = ShotDrawn(under);
                }
                rest();
                const Shot macros = driver.Picture();
                const auto title = [&](int control) {
                    Steinberg_Vst_ParameterInfo info = {};
                    plugin.controller->lpVtbl->getParameterInfo(plugin.controller, static_cast<Steinberg_int32>(kFirstControlParameter) + control, &info);
                    return Narrow(info.title);
                };
                // The key each page is tried by.
                const Area keys[StripPlaces::kTabs] = {places.at(places.card_left(0), places.first() + 40, places.card_width(), 24), places.pattern(12),
                                                       places.randomize(), places.morph(0), places.demo(0),
                                                       places.at(places.card_left(7) + 8, places.first() + 66, 10, 14)};     // the bar beside its number
                for (const int page : {1, 2, 3, 4, 5, 0}) {
                    press(places.tab(page));
                    rest();
                    const Shot shot = driver.Picture();
                    if (zoom == 1.0f) SaveShot(paths, std::string("ui04-") + kLayoutNames[mode] + "-" + std::to_string(page + 1) + ".png", shot);
                    steady += as_high() ? 1 : 0;
                    // Vintage: without the lamp, which beats, and the scope above it.
                    const int left = mode == 4 ? pixel(910) : 0;
                    same += ShotsDiffer(macros, shot, left, pixel(70), pixel(places.width() - 20), pixel(places.top() - 20)) == 0.0 ? 1 : 0;
                    int lit_tabs = 0;
                    for (int tab = 0; tab < StripPlaces::kTabs && shot.width > 0; ++tab) {
                        const Area area = places.tab(tab);
                        const int x = pixel(area.middle().x), y = pixel(area.top + 5), line = pixel(area.bottom) - 1;
                        if (line < shot.height && x < shot.width && shot.At(x, line) != shot.At(pixel(area.left + 5), y)) lit_tabs |= 1 << tab;
                    }
                    lit += lit_tabs == 1 << page ? 1 : 0;
                }
                for (int page = 0; page < StripPlaces::kTabs; ++page) {
                    press(places.tab(page));
                    const auto state = plugin.State();
                    press(keys[page]);
                    const bool did = page == 0 ? title(0) == "Control 1: Space" : plugin.State() != state;
                    worked |= did && as_high() ? 1u << page : 0u;
                }
                click(places.button());
                driver.Pump(150);
                const bool at_macros = as_high();
                click(places.button());
                driver.Pump(150);
                back = at_macros && driver.ViewSize(width, height) && width == at(places.width()) && height == at(places.top());
                CloseView(driver, view);
            }
            plugin.Stop();
            plugin.Free();
            const bool good = grown && kept && drawn && steady == 6 && same == 6 && lit == 6 && worked == 63u && back;
            right += good ? 1 : 0;
            if (!good) {
                char line[200];
                std::snprintf(line, sizeof(line), " [%s %d %%: higher %d, layout %d, drawn %d; tabs: as high %d, layout %d, lit %d, work %#x; back %d]",
                              kLayoutNames[mode], static_cast<int>(std::lround(zoom * 100)), grown, kept, drawn, steady, same, lit, worked, back);
                wrong += line;
            }
        }
    }
    Report(right == cases, "UI-03/UI-04 %s window: the arrow opens the strip under the layout in the five at 100 and 150 %% - the view higher by it, the "
           "layout as it was, the strip drawn -, each of the six tabs leaves both as they are, is lit and does its work where it is drawn, and the "
           "Macros button gives the room back: %d/%d%s", driver.System(), right, cases, wrong.c_str());
}

/// The checks above, in one host window of this system's.
void CheckSharedWindow(Module& module, HostContext& host, const Paths& paths) {
    std::unique_ptr<WindowDriver> driver = MakeWindowDriver();
    if (driver == nullptr || !driver->Ready()) {
        Report(false, "the shared window checks: a host window on this system");
        return;
    }
    CheckSoloOffline(module, host, *driver);
    CheckViewSizes(module, host, paths, *driver);
    CheckStripWindow(module, host, paths, *driver);
    CheckBankNotices(module, host, paths, *driver);
}
