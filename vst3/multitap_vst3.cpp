// Atavachron - 8-line stereo delay, VST3: the original UD-Stomp in a DAW - the firmware's engine and pedal, without the
// board around them - to try the algorithms by ear without the hardware. Windows, 64 bit.
//
//   What plays      host::PedalOnBoard (host\pedal_on_board.h) without its board: the firmware's own ud::Pedal in
//                   its Live mode - the dry sound through the engine at the patch's DIRECT LEVEL and PAN, as in the
//                   original - and what the engine computes is what comes out: no analogue dry path, no converters'
//                   delay, no relays, no ceiling of a DAC (decision of 2026-12-15: the plug-in emulates the
//                   UD-Stomp, not this board). Switched on and played at once, the plug-in gives sample for sample
//                   what "ud_host render <patch> --board none" makes of the same recording. (Switched on is: made
//                   active by the host. That is the pedal's power coming on, and its modulation runs from then - so
//                   in a project the same bars do not sound the same twice, as they would not through the pedal.)
//   Parameters      "Patch": the 90 places of the pedal's list (pedal_patches.h), Yamaha's patches in Yamaha's
//                   order, then the user's 90, U1 .. U90 (a bank of their own, shared by every project). "Level": the output, -20..+6 dB in steps of 0.5 - the pedal's LEVEL, on the same scale,
//                   while the effect is on. "Bypass", the host's: the pedal's effect off, as footswitch 1 switches
//                   it - the input passes as it came. "Control 1" .. "Control 8": the original's assignable
//                   controllers - each can be given one parameter of the patch in the window (ChowMatrix's
//                   "Assign"), and moves it as the firmware's MoveControl does. All can be automated; all are what
//                   a project keeps - with every patch the window has changed.
//   The window      along its top the patch - its list drops down, small arrows step to the one before and
//                   after -, the level and the button of the strip's macros; the parameters of the eight bands as
//                   on the original's panel; CONNECT as a graph. A star marks unsaved edits. Selecting a preset
//                   loads the saved sound. Undo/Redo, A/B and project recall restore the sound including edits.
//                   Save or Save As writes a user preset, shared with other projects.
//
// Stereo in, stereo out, 32-bit floats, any sample rate (the pedal itself runs at 48 kHz; at another rate the
// engine keeps its times and its filters' frequencies). No latency: nothing in it is late.
//
// How it is made. VST3 is a set of interfaces in the manner of COM; they are implemented here against Steinberg's
// C header (reference\vst3_c_api\vst3_c_api.h, one file) and not with the C++ SDK: nothing to build
// first, no VSTGUI, the window is plain Win32. One object is component, processor and controller at once (a
// "single component effect").
//
// Threads. The host's audio thread calls process(); everything else comes from its user-interface thread. The
// pedal is touched by the audio thread alone - and by setActive(), while that thread stands still. What the two
// threads tell each other are single numbers in std::atomic - the patch that is wanted, the controls' positions, the
// pedal's state for the window to draw - and, under a latch the audio thread only ever tries (Latch), the patches
// the window has changed one way and what the pedal plays the other. Nothing in process() waits or takes memory.
//
// Built by build.ps1 with the zig toolchain in toolchain\. vst3_check.cpp loads the result the way a host
// does and checks it.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <new>
#include <optional>
#include <algorithm>
#include <string>
#include <vector>

// The firmware's headers come first: windows.h turns words they use as names (far, small, IN, OUT) into macros.
#include "../host/pedal_on_board.h"
#include "factory_tempo.h"
#include "graph_spread.h"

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
#include <d2d1.h>
#include <dwrite.h>
#else
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sched.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "platform_posix.h"
#if defined(__APPLE__)
#include "platform_mac.h"
#else
#include "platform_x11.h"
#endif
extern char** environ;
#endif
#include "float_mode.h"
#include <cstdarg>
#include <cwchar>
#if defined(__APPLE__)
#include <locale.h>
#include <xlocale.h>
#endif

namespace {

/// swprintf, the same on every system. macOS's C library formats wide text through its multibyte conversion, which in
/// the "C" locale a host leaves fails on anything but ASCII (a minus sign, an arrow, a Cyrillic name) and leaves the
/// buffer as it was: there every call is made in a UTF-8 locale of the calling thread's own, for that call only.
int WideFormat(wchar_t* to, std::size_t room, const wchar_t* format, ...) {
    va_list arguments;
    va_start(arguments, format);
#if defined(__APPLE__)
    static const locale_t utf8 = newlocale(LC_CTYPE_MASK, "UTF-8", nullptr);
    const locale_t before = utf8 != nullptr ? uselocale(utf8) : nullptr;
#endif
    const int written = std::vswprintf(to, room, format, arguments);
#if defined(__APPLE__)
    if (utf8 != nullptr) {
        uselocale(before);
    }
#endif
    va_end(arguments);
    return written;
}

/// A colour as the canvas takes it: 0xRRGGBB (not Win32's COLORREF, which keeps blue in the high byte).
constexpr unsigned Rgb(int r, int g, int b) {
    return static_cast<unsigned>(r) << 16 | static_cast<unsigned>(g) << 8 | static_cast<unsigned>(b);
}

/// Milliseconds on a steady clock: tips, meters' release, animation. Portable, unlike GetTickCount64.
inline std::uint64_t NowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// ---- what the plug-in asks of the operating system ------------------------------------------------------------------------
// Files, folders and the environment, by wide names as Windows takes them (UTF-8 elsewhere); the time slice a waiting
// thread gives away; small letters. Everything else of a platform is the window's (the View) and the canvas'.
namespace os {

enum class Read { Ok, Missing, Failed };
enum class LockResult { Acquired, Busy, Failed };
#ifdef ATAVACHRON_BANK_CHECK
namespace bank_check {
enum class Stage { Read, Backup, Partial, Sync, Replace, Committed, LegacyBank, LegacyFavorites };
thread_local bool (*fault)(Stage) = nullptr;
bool Fault(Stage stage) { return fault && fault(stage); }
}
#endif

// A distinct staging name avoids touching a file left behind by a terminated writer.
std::wstring StageName(const std::wstring& path, unsigned long process) {
    static std::atomic<unsigned> sequence{0};
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    return path + L".txn." + std::to_wstring(process) + L"." + std::to_wstring(tick)
        + L"." + std::to_wstring(sequence.fetch_add(1, std::memory_order_relaxed));
}

#if defined(_WIN32)
constexpr wchar_t kSeparator = L'\\';
constexpr std::size_t kFirstFolder = 3;             // "C:\" is no folder to be made

std::wstring Environment(const wchar_t* name) {
    wchar_t value[MAX_PATH + 64] = {};
    const DWORD length = GetEnvironmentVariableW(name, value, MAX_PATH);
    return length > 0 && length < MAX_PATH ? std::wstring(value) : std::wstring();
}
/// Where a user's settings go: %APPDATA%.
std::wstring ConfigFolder() { return Environment(L"APPDATA"); }
bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
void MakeFolder(const std::wstring& path) { CreateDirectoryW(path.c_str(), nullptr); }      // there already: no matter
bool NewDirectory(const std::wstring& path) { return CreateDirectoryW(path.c_str(), nullptr) != 0; }
bool PublishDirectory(const std::wstring& from, const std::wstring& to) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
}
void RemoveFile(const std::wstring& path) { DeleteFileW(path.c_str()); }
void RemoveEmptyDirectory(const std::wstring& path) { RemoveDirectoryW(path.c_str()); }

/// When the file was written last; zero when there is none.
std::uint64_t Stamp(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA about = {};
    if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &about)) {
        return 0;
    }
    return (static_cast<std::uint64_t>(about.ftLastWriteTime.dwHighDateTime) << 32) | about.ftLastWriteTime.dwLowDateTime;
}

/// A whole file, if it is shorter than `limit` bytes; others may read, write and delete it meanwhile.
Read ReadWhole(const std::wstring& path, std::vector<unsigned char>& bytes, std::size_t limit) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? Read::Missing : Read::Failed;
    }
    LARGE_INTEGER size = {};
    bool read = GetFileSizeEx(file, &size) && size.QuadPart >= 0 && static_cast<std::uint64_t>(size.QuadPart) < limit;
    if (read) {
        bytes.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        read = bytes.empty() || (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) && got == bytes.size());
    }
    CloseHandle(file);
    return read ? Read::Ok : Read::Failed;
}

// The lock lives beside the bank, never on the file replaced by a transaction.
class BankLock {
  public:
    BankLock() = default;
    BankLock(const BankLock&) = delete;
    BankLock& operator=(const BankLock&) = delete;
    ~BankLock() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }
    LockResult Try(const std::wstring& bank) {
        file_ = CreateFileW((bank + L".lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) return LockResult::Failed;
        OVERLAPPED at = {};
        if (LockFileEx(file_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) return LockResult::Acquired;
        return GetLastError() == ERROR_LOCK_VIOLATION ? LockResult::Busy : LockResult::Failed;
    }
  private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
};

/// A file written whole beside its place and then put there, so that a reader finds the old one or the new one, never
/// half of each. The file beside is held alone from Begin on: another writer of the same file fails meanwhile.
class Replacement {
  public:
    ~Replacement() { Abandon(); }
    bool Begin(const std::wstring& path, bool unique = false) {
        path_ = path;
        beside_ = unique ? StageName(path, GetCurrentProcessId()) : path + L".new";
        file_ = CreateFileW(beside_.c_str(), GENERIC_WRITE, 0, nullptr, unique ? CREATE_NEW : CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        return file_ != INVALID_HANDLE_VALUE;
    }
    bool Commit(const unsigned char* bytes, std::size_t count, [[maybe_unused]] bool bank = false) {
        if (file_ == INVALID_HANDLE_VALUE) {
            return false;
        }
        DWORD written = 0;
#ifdef ATAVACHRON_BANK_CHECK
        if (bank && bank_check::Fault(bank_check::Stage::Partial)) {
            WriteFile(file_, bytes, static_cast<DWORD>(count / 2), &written, nullptr);
            return false;
        }
#endif
        const bool whole = WriteFile(file_, bytes, static_cast<DWORD>(count), &written, nullptr) && written == count
#ifdef ATAVACHRON_BANK_CHECK
            && (!bank || !bank_check::Fault(bank_check::Stage::Sync))
#endif
            && FlushFileBuffers(file_);
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
        if (!whole
#ifdef ATAVACHRON_BANK_CHECK
            || (bank && bank_check::Fault(bank_check::Stage::Replace))
#endif
            || !MoveFileExW(beside_.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(beside_.c_str());
            return false;
        }
        return true;
    }
    void Abandon() {
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
            DeleteFileW(beside_.c_str());
        }
    }

  private:
    std::wstring path_, beside_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
};

/// A line appended to a file (the checks' log of the links the window opens).
void AppendLine(const std::wstring& path, const wchar_t* text) {
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    char line[256] = {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, line, sizeof(line) - 2, nullptr, nullptr);
    if (length > 0) {
        line[length - 1] = '\n';
        DWORD written = 0;
        WriteFile(file, line, static_cast<DWORD>(length), &written, nullptr);
    }
    CloseHandle(file);
}

/// A text in small letters, as Windows lowers them.
std::wstring Lower(std::wstring text) {
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}

/// The rest of this thread's time slice to another (a lock that is held for microseconds).
void GiveTime() { SwitchToThread(); }

#else
constexpr wchar_t kSeparator = L'/';
constexpr std::size_t kFirstFolder = 1;             // "/" is no folder to be made

/// Wide (UTF-32) text as UTF-8, and back: file names and the environment are UTF-8 here.
std::string Utf8(const std::wstring& text) {
    std::string out;
    for (const wchar_t wide : text) {
        const std::uint32_t c = static_cast<std::uint32_t>(wide);
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}
std::wstring Wide(const char* text) {
    std::wstring out;
    for (const unsigned char* at = reinterpret_cast<const unsigned char*>(text); at != nullptr && *at != 0;) {
        std::uint32_t c = *at++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= more == 3 ? 0x07 : more == 2 ? 0x0F : more == 1 ? 0x1F : 0x7F;
        for (; more > 0 && (*at & 0xC0) == 0x80; --more) {
            c = (c << 6) | (*at++ & 0x3F);
        }
        out += static_cast<wchar_t>(c);
    }
    return out;
}

std::wstring Environment(const wchar_t* name) {
    const char* value = std::getenv(Utf8(name).c_str());
    return value != nullptr && std::strlen(value) < static_cast<std::size_t>(MAX_PATH) ? Wide(value) : std::wstring();
}
/// Where a user's settings go: on macOS ~/Library/Application Support; on Linux $XDG_CONFIG_HOME, else ~/.config.
std::wstring ConfigFolder() {
    const std::wstring home = Environment(L"HOME");
#if defined(__APPLE__)
    return home.empty() ? std::wstring() : home + L"/Library/Application Support";
#else
    const std::wstring config = Environment(L"XDG_CONFIG_HOME");
    if (!config.empty() && config[0] == L'/') {
        return config;
    }
    return home.empty() ? std::wstring() : home + L"/.config";
#endif
}
bool Exists(const std::wstring& path) {
    struct stat about = {};
    return stat(Utf8(path).c_str(), &about) == 0;
}
void MakeFolder(const std::wstring& path) { mkdir(Utf8(path).c_str(), 0755); }                // there already: no matter

/// When the file was written last; zero when there is none.
std::uint64_t Stamp(const std::wstring& path) {
    struct stat about = {};
    if (path.empty() || stat(Utf8(path).c_str(), &about) != 0) {
        return 0;
    }
#if defined(__APPLE__)
    const struct timespec written = about.st_mtimespec;
#else
    const struct timespec written = about.st_mtim;
#endif
    return static_cast<std::uint64_t>(written.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(written.tv_nsec);
}

/// A whole file, if it is shorter than `limit` bytes.
Read ReadWhole(const std::wstring& path, std::vector<unsigned char>& bytes, std::size_t limit) {
    const int file = open(Utf8(path).c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        return errno == ENOENT || errno == ENOTDIR ? Read::Missing : Read::Failed;
    }
    struct stat about = {};
    bool read_all = fstat(file, &about) == 0 && about.st_size >= 0 && static_cast<std::uint64_t>(about.st_size) < limit;
    if (read_all) {
        bytes.resize(static_cast<std::size_t>(about.st_size));
        std::size_t got = 0;
        while (got < bytes.size()) {
            const ssize_t part = read(file, bytes.data() + got, bytes.size() - got);
            if (part <= 0) {
                if (part < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            got += static_cast<std::size_t>(part);
        }
        read_all = got == bytes.size();
    }
    close(file);
    return read_all ? Read::Ok : Read::Failed;
}

class BankLock {
  public:
    BankLock() = default;
    BankLock(const BankLock&) = delete;
    BankLock& operator=(const BankLock&) = delete;
    ~BankLock() { if (file_ >= 0) close(file_); }
    LockResult Try(const std::wstring& bank) {
        file_ = open(Utf8(bank + L".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (file_ < 0) return LockResult::Failed;
        if (flock(file_, LOCK_EX | LOCK_NB) == 0) return LockResult::Acquired;
        return errno == EWOULDBLOCK || errno == EAGAIN ? LockResult::Busy : LockResult::Failed;
    }
  private:
    int file_ = -1;
};

/// A file written whole beside its place and then put there (rename is atomic), so that a reader finds the old one or
/// the new one, never half of each. The file beside is locked from Begin on: another writer of the same file fails
/// meanwhile, as on Windows.
class Replacement {
  public:
    ~Replacement() { Abandon(); }
    bool Begin(const std::wstring& path, bool unique = false) {
        path_ = Utf8(path);
        beside_ = unique ? Utf8(StageName(path, static_cast<unsigned long>(getpid()))) : path_ + ".new";
        file_ = open(beside_.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (unique ? O_EXCL : 0), 0644);
        if (file_ < 0) {
            return false;
        }
        if (flock(file_, LOCK_EX | LOCK_NB) != 0 || ftruncate(file_, 0) != 0) {
            if (unique) unlink(beside_.c_str());
            close(file_);
            file_ = -1;
            return false;
        }
        return true;
    }
    bool Commit(const unsigned char* bytes, std::size_t count, [[maybe_unused]] bool bank = false) {
        if (file_ < 0) {
            return false;
        }
        std::size_t done = 0;
#ifdef ATAVACHRON_BANK_CHECK
        if (bank && bank_check::Fault(bank_check::Stage::Partial)) {
            write(file_, bytes, count / 2);
            return false;
        }
#endif
        while (done < count) {
            const ssize_t part = write(file_, bytes + done, count - done);
            if (part <= 0) {
                if (part < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            done += static_cast<std::size_t>(part);
        }
        const bool whole = done == count
#ifdef ATAVACHRON_BANK_CHECK
            && (!bank || !bank_check::Fault(bank_check::Stage::Sync))
#endif
            && fsync(file_) == 0
#ifdef ATAVACHRON_BANK_CHECK
            && (!bank || !bank_check::Fault(bank_check::Stage::Replace))
#endif
            && rename(beside_.c_str(), path_.c_str()) == 0;
        if (!whole) {
            unlink(beside_.c_str());
        }
        close(file_);
        file_ = -1;
        return whole;
    }
    void Abandon() {
        if (file_ >= 0) {
            unlink(beside_.c_str());
            close(file_);
            file_ = -1;
        }
    }

  private:
    std::string path_, beside_;
    int file_ = -1;
};

bool NewDirectory(const std::wstring& path) { return mkdir(Utf8(path).c_str(), 0755) == 0; }
bool PublishDirectory(const std::wstring& from, const std::wstring& to) {
    return !Exists(to) && rename(Utf8(from).c_str(), Utf8(to).c_str()) == 0;
}
void RemoveFile(const std::wstring& path) { unlink(Utf8(path).c_str()); }
void RemoveEmptyDirectory(const std::wstring& path) { rmdir(Utf8(path).c_str()); }

/// A line appended to a file (the checks' log of the links the window opens).
void AppendLine(const std::wstring& path, const wchar_t* text) {
    const int file = open(Utf8(path).c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (file < 0) {
        return;
    }
    const std::string line = Utf8(text) + "\n";
    const ssize_t written = write(file, line.data(), line.size());
    (void)written;
    close(file);
}

/// A text in small letters: Latin, Latin-1, Greek and Cyrillic capitals, as Windows lowers them.
std::wstring Lower(std::wstring text) {
    for (wchar_t& sign : text) {
        const std::uint32_t c = static_cast<std::uint32_t>(sign);
        if ((c >= L'A' && c <= L'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3AB && c != 0x3A2)
            || (c >= 0x410 && c <= 0x42F)) {
            sign = static_cast<wchar_t>(c + 0x20);
        } else if (c >= 0x400 && c <= 0x40F) {
            sign = static_cast<wchar_t>(c + 0x50);
        }
    }
    return text;
}

/// The rest of this thread's time slice to another (a lock that is held for microseconds).
void GiveTime() { sched_yield(); }
#endif

}  // namespace os

// ---- what the plug-in is called ---------------------------------------------------------------------------------------

constexpr char kPluginName[] = "Atavachron";
constexpr char kVendor[] = "Arcane Harmonics";
// Where the plug-in can be supported (About, the factory's URL), and the same as a QR code: version 3-M, 29 modules
// square, a row a word, the first module the lowest bit. It reads "https://boosty.to/a_nee/donate?qr=true".
constexpr char kSupportUrl[] = "https://boosty.to/a_nee/donate";
constexpr wchar_t kSupportLink[] = L"https://boosty.to/a_nee/donate";
constexpr int kSupportCodeSize = 29;
constexpr std::uint32_t kSupportCode[kSupportCodeSize] = {
    0x1FC5A57Fu,
    0x10483E41u,
    0x1757565Du,
    0x1740E15Du,
    0x1747E95Du,
    0x105A2541u,
    0x1FD5557Fu,
    0x001ED700u,
    0x13F36BD1u,
    0x1FE5D69Fu,
    0x1156F2EEu,
    0x1AFAA1A6u,
    0x08A3A0EAu,
    0x1FEEE307u,
    0x173581DDu,
    0x1947592Du,
    0x081B7172u,
    0x1BC795B9u,
    0x1514FE50u,
    0x193BB304u,
    0x13F32F6Bu,
    0x111DEB00u,
    0x175A8B7Fu,
    0x09165241u,
    0x0BFBEF5Du,
    0x1020A85Du,
    0x1E1EEE5Du,
    0x1BD29841u,
    0x0B123D7Fu,
};
// Public releases start at 0.1.0. Keep the VST class ID and state schema independent.
constexpr char kVersion[] = "0.8.0";
// Public releases from 0.7: 0.7.0 - Morph as a parameter of the host (not published, part of 0.8); 0.8.0 - the lines in
// time with the host: the factory's rhythmic patches on notes, In time, Snap to grid.
// Historical development numbers before the public baseline:
                                           // 0.1.0: the first, without the bypass; 0.2.0: 100 places, the board's model;
                                           // 0.3.0: the original, LEVEL; 0.4.0: the window edits, the controls;
                                           // 0.4.1: the patch's list drops down, the controls in a panel, no display;
                                           // 0.4.2: the window can be made larger and smaller; 0.4.3: the patches
                                           // counted 1, 2, 3 ... in the window and for the host; 0.5.0: 90 user
                                           // patches U1 .. U90 after the factory's, saved in a bank of their own;
                                           // 0.6.0: the tempo - TIME, TAP and SPEED as notes, Sync to host;
                                           // 0.6.1: the patch's LEVEL in the window, kept with the patch;
                                           // 0.7.0: the plug-in's own name, Legacy labels and Dusk. Class and parameter IDs unchanged.
                                           // 0.7.1: Arcane Harmonics vendor and wordmark. Retain the original bank path.
                                           // 0.8.0: searchable browser, favourites and exact numeric input.
// 0.8.1: horizontal mix faders in Modern and Matrix.
// 0.8.2: preset selection loads the stored sound; Undo, Redo and A/B restore snapshots.
// 0.9.0: inline value editing and dual-axis parameter drags.
// 0.9.1: continuous two-axis gestures and non-destructive tap header selection.
/// The class a host knows the plug-in by. Made once, by chance; a project finds its plug-in by this number, so
/// it is never to change.
const Steinberg_TUID kClassId = SMTG_INLINE_UID(0xFBD469FD, 0xB2D44613, 0x8B3FD40C, 0x2F970A0A);

constexpr Steinberg_Vst_ParamID kPatchParameter = 0;
constexpr Steinberg_Vst_ParamID kBypassParameter = 1;
constexpr Steinberg_Vst_ParamID kLevelParameter = 2;
/// The list: the factory's patches (1 .. 90), then the user's (U1 .. U90) - kept in a file of their own that every
/// project and every copy of the plug-in shares (UserBank, below).
constexpr int kFactoryPlaces = ud::kPedalPatchCount;
constexpr int kUserPlaces = 90;
constexpr int kPlaces = kFactoryPlaces + kUserPlaces;
constexpr int kUserNumberBase = 1000;           // a user patch's number in a project: 1001 is U1
constexpr int kNameRoom = 48;                   // a user patch's name, with the zero that ends it
constexpr bool IsUser(int place) { return place >= kFactoryPlaces; }
constexpr int UserIndex(int place) { return place - kFactoryPlaces; }
/// LEVEL's steps: -20..+6 dB in 0.5 dB (ud_control.h) - 53 of them, 0 dB the 41st.
constexpr int kLevelSteps = static_cast<int>((ud::kLevelHighestDb - ud::kLevelLowestDb) / ud::kLevelStepDb + 0.5f) + 1;
constexpr int kLevelZeroStep = static_cast<int>(-ud::kLevelLowestDb / ud::kLevelStepDb + 0.5f);

/// The pedal in the plug-in: no board around it, the Live mode - and one setting that is not the firmware's default,
/// what "effect off" means. A DAW's bypass is to leave the sound as it came in: "the output buffers are providing a
/// copy of the input buffers", without clicks (VST3's FAQ, "How does Audio Processing Bypass work?"). So the pedal's
/// "Dry" mode: the wet sound fades out in 5 ms and the delays get nothing more - not its "Trails", where they would
/// ring out. The dry sound stays in the engine, at full level: the input itself.
constexpr host::BoardModel PluginBoard() {
    host::BoardModel model;
    model.bypass = ud::BypassMode::Dry;
    model.dry = ud::DryPath::Live;
    model.board = false;
    return model;
}

#if defined(_WIN32)
HINSTANCE module_handle = nullptr;
#endif
std::atomic<int> objects_alive{0};          // plug-ins and windows that exist: the check program asks for it

// ---- small things ---------------------------------------------------------------------------------------------------------

bool SameId(const char* one, const char* other) { return std::memcmp(one, other, sizeof(Steinberg_TUID)) == 0; }

/// Plain ASCII into a field of the host's, `room` characters long with the zero that ends it.
template <typename Character>
void PutText(Character* to, std::size_t room, const char* text) {
    std::size_t at = 0;
    for (; at + 1 < room && text[at] != '\0'; ++at) {
        to[at] = static_cast<Character>(static_cast<unsigned char>(text[at]));
    }
    to[at] = 0;
}

template <typename Character, std::size_t Room>
void PutText(Character (&to)[Room], const char* text) {
    PutText(to, Room, text);
}

/// The parameter is a list: step n of 0..kPlaces-1 is the value n / (kPlaces - 1), and a value belongs to the step
/// it lies in when 0..1 is cut into kPlaces equal parts - VST3's rule for parameters with steps.
int PlaceOf(double normalized) {
    if (!(normalized > 0.0)) {                      // also what is not a number at all
        return 0;
    }
    const double scaled = normalized * kPlaces;
    return scaled >= kPlaces ? kPlaces - 1 : static_cast<int>(scaled);
}

double NormalizedOf(int place) { return static_cast<double>(place) / static_cast<double>(kPlaces - 1); }

/// The bypass is a parameter of one step: on from the middle up, by the same rule.
bool BypassOf(double normalized) { return normalized >= 0.5; }

/// LEVEL: a list of kLevelSteps steps by the same rule; step n is kLevelLowestDb + n * 0.5 dB.
int LevelStepOf(double normalized) {
    if (!(normalized > 0.0)) {
        return 0;
    }
    const double scaled = normalized * kLevelSteps;
    return scaled >= kLevelSteps ? kLevelSteps - 1 : static_cast<int>(scaled);
}
double NormalizedOfLevelStep(int step) { return static_cast<double>(step) / static_cast<double>(kLevelSteps - 1); }
float DbOfLevelStep(int step) { return ud::kLevelLowestDb + static_cast<float>(step) * ud::kLevelStepDb; }
int LevelStepOfDb(double db) {
    const double steps = (db - static_cast<double>(ud::kLevelLowestDb)) / static_cast<double>(ud::kLevelStepDb);
    const int step = static_cast<int>(steps + (steps < 0.0 ? -0.5 : 0.5));
    return step < 0 ? 0 : (step > kLevelSteps - 1 ? kLevelSteps - 1 : step);
}

/// The one word of a host's text, in small letters, into `word` (`room` with its ending zero); spaces around it do
/// not count. False: there is no word, more than one, or a longer one.
bool OneWord(const Steinberg_Vst_TChar* text, char* word, int room) {
    int length = 0;
    bool ended = false;                             // a space has come after the word
    for (int at = 0; text[at] != 0 && at < 128; ++at) {
        const char16_t sign = text[at];
        if (sign == u' ') {
            ended = length > 0;
            continue;
        }
        if (ended || length == room - 1) {
            return false;
        }
        word[length++] = static_cast<char>(sign >= u'A' && sign <= u'Z' ? sign + (u'a' - u'A') : (sign < 128 ? sign : u'?'));
    }
    word[length] = '\0';
    return length > 0;
}

/// The bypass from a text: "On" or "Off" as GetParamStringByValue writes them, in any case, or 1 and 0. False: the
/// text is none of these.
bool BypassOfText(const Steinberg_Vst_TChar* text, bool& bypassed) {
    char word[4] = {};
    if (!OneWord(text, word, sizeof(word))) {
        return false;
    }
    const bool on = std::strcmp(word, "on") == 0 || std::strcmp(word, "1") == 0;
    const bool off = std::strcmp(word, "off") == 0 || std::strcmp(word, "0") == 0;
    if (on || off) {
        bypassed = on;
    }
    return on || off;
}

/// LEVEL as GetParamStringByValue writes it: "-3.5 dB", "0.0 dB", "+6.0 dB".
void LevelText(int step, char* to, std::size_t room) {
    const float db = DbOfLevelStep(step);
    std::snprintf(to, room, db > 0.0f ? "+%.1f dB" : "%.1f dB", static_cast<double>(db));
}

/// LEVEL from a text: a number of decibels, with or without a sign, a point and "dB" behind it; spaces around do not
/// count. It goes to the nearest step within the range. False: the text is no such number.
bool LevelStepOfText(const Steinberg_Vst_TChar* text, int& step) {
    int at = 0;
    while (text[at] == u' ') {
        ++at;
    }
    double sign = 1.0;
    if (text[at] == u'+' || text[at] == u'-') {
        sign = text[at] == u'-' ? -1.0 : 1.0;
        ++at;
    }
    double value = 0.0, scale = 1.0;
    int digits = 0;
    bool after_point = false;
    for (; at < 64 && ((text[at] >= u'0' && text[at] <= u'9') || (text[at] == u'.' && !after_point)); ++at) {
        if (text[at] == u'.') {
            after_point = true;
            continue;
        }
        ++digits;
        if (after_point) {
            scale *= 0.1;
            value += (text[at] - u'0') * scale;
        } else {
            value = value * 10.0 + (text[at] - u'0');
        }
    }
    while (text[at] == u' ') {
        ++at;
    }
    if ((text[at] == u'd' || text[at] == u'D') && (text[at + 1] == u'b' || text[at + 1] == u'B')) {
        at += 2;
    }
    while (text[at] == u' ') {
        ++at;
    }
    if (digits == 0 || text[at] != 0) {
        return false;
    }
    step = LevelStepOfDb(sign * value);
    return true;
}

/// The number a project keeps a patch by: the original's as displayed (11 is 0.1.1), 1001 .. 1090 for U1 .. U90.
int NumberOf(int place) {
    return IsUser(place) ? kUserNumberBase + UserIndex(place) + 1 : static_cast<int>(ud::kPedalPatches.number[place]);
}

/// The place of such a number; -1: the list has none.
int PlaceOfNumber(int number) {
    if (number > kUserNumberBase && number <= kUserNumberBase + kUserPlaces) {
        return kFactoryPlaces + number - kUserNumberBase - 1;
    }
    return ud::PedalPlace(ud::kPedalPatches, number);
}

/// The patch counted in the list as the window shows it: "45", "U12".
void CountOf(int place, wchar_t* to, std::size_t room) {
    if (IsUser(place)) {
        WideFormat(to, room, L"U%d", UserIndex(place) + 1);
    } else {
        WideFormat(to, room, L"%d", place + 1);
    }
}

/// Revert's item (3.9): a factory preset goes back to the factory - its values, tempo and notes: "Revert to factory"
/// ("Revert 71 to factory" in a row of the list, which names its preset); a user preset to what the bank keeps, as
/// before.
std::wstring RevertWords(int place, bool row) {
    wchar_t count[16], line[64];
    CountOf(place, count, 16);
    if (IsUser(place)) {
        WideFormat(line, 64, L"%ls back to the saved", count);
    } else if (row) {
        WideFormat(line, 64, L"Revert %ls to factory", count);
    } else {
        WideFormat(line, 64, L"Revert to factory");
    }
    return line;
}
/// Revert's tip, in the menus and on the list's button.
const wchar_t* RevertTip(int place) {
    return IsUser(place) ? L"Discard edits and restore the stored preset." : L"Discard edits and restore the factory preset.";
}

/// How large the window is drawn against its size for the screen: 75 % .. 200 %, in steps of 5 % - a number beyond
/// that is brought to its end of the range, one that is not a number is 100 %.
constexpr float kZoomLeast = 0.75f, kZoomMost = 2.0f, kZoomSteps = 20.0f;
float ZoomWithin(float zoom) {
    if (std::isnan(zoom)) {
        return 1.0f;
    }
    const float within = zoom < kZoomLeast ? kZoomLeast : (zoom > kZoomMost ? kZoomMost : zoom);
    return std::floor(within * kZoomSteps + 0.5f) / kZoomSteps;
}
// ---- Expression: the macros it moves in each preset --------------------------------------------------------------------
// One model for every preset (the author's decision 24 of 23.12.2026): Expression moves the macros marked EXP, all the way,
// on every line; every mark can be set and taken back by a click. The original's sheet marks 25 patches "(AC: Tape Speed)"
// and the like - a controller moved something while playing: these have a mark set from the start, the others none. At its
// middle Expression changes nothing. (0.3.1 .. 0.7 gave the 25 recipes of their own - other ways, some lines only, a Tempo -
// that no mark showed and no click took back.)
enum Mark : unsigned {
    kMarkSpace = 1u << 0,
    kMarkDelayTime = 1u << 1,
    kMarkModulation = 1u << 2,
    kMarkSpread = 1u << 3,
    kMarkFeedback = 1u << 4,
    kMarkRate = 1u << 6,
};
struct ExpressionDefault {
    int number;                                     // the factory patch, by the original's number
    const char* patch;                              // its name without the sheet's "(AC: ...)"
    unsigned marks;                                 // the macros marked EXP from the start
};
constexpr ExpressionDefault kExpressionDefaults[] = {
    //                                                                       the sheet's controller
    {321, "8-Band Chorus 1", kMarkSpread},                                // Stereo Effect
    {323, "Rotary Chorus", kMarkRate},                                    // Rotary Speed
    {331, "Flanger Chorus", kMarkFeedback},                               // Flanger Feedback
    {421, "Short + Long Delay for Distortion Solo", kMarkFeedback},       // Long Delay Feedback
    {431, "Multi Tap Pan Delay", kMarkDelayTime},                         // Delay Time
    {433, "Volume Style Delay", kMarkDelayTime},                          // Delay Time
    {511, "3-Head Monaural Tape Echo", kMarkDelayTime},                   // Tape Speed
    {512, "4-Head Monaural Tape Echo", kMarkDelayTime},                   // Tape Speed
    {513, "5-Head Monaural Tape Echo", kMarkDelayTime},                   // Tape Speed
    {523, "Tremolo Chorus", kMarkRate},                                   // Speed
    {532, "Simple Stereo Chorus 2", kMarkModulation | kMarkRate},         // Speed + Depth
    {611, "Reverb 1", kMarkDelayTime},                                    // Reverb Time: C2's name there
    {621, "Chorus + Delay + Reverb", kMarkSpace},                         // Chorus Level
    {631, "6-Tap Multi Tap Delay", kMarkDelayTime},                       // Tempo
    {633, "Tremolo Delay", kMarkDelayTime},                               // Tremolo Depth
    {711, "Rhythm Delay 1", kMarkDelayTime},                              // Tempo, as the four below
    {712, "Rhythm Delay 2", kMarkDelayTime},
    {713, "Rhythm Delay 3", kMarkDelayTime},
    {721, "Rhythm Delay 4", kMarkDelayTime},
    {732, "Rhythm Delay 5", kMarkDelayTime},
    {813, "Sound Effect 3", kMarkDelayTime},                              // Alters Sound
    {821, "Techno Sound", kMarkDelayTime},                                // Alters Sound
    {822, "Steel Drum", kMarkSpread},                                     // Stereo Effect
    {823, "Tape Echo w/Abnormal Head", kMarkDelayTime},                   // Tape Speed
    {832, "Doppler Effect", kMarkDelayTime},                              // Delay Time
};
static_assert(sizeof(kExpressionDefaults) / sizeof(kExpressionDefaults[0]) == 25, "the sheet's 25 patches with a controller");

/// What the 25 have from the start, by the original's number; none for any other patch.
constexpr const ExpressionDefault* ExpressionDefaultOf(int number) {
    for (const auto& entry : kExpressionDefaults) {
        if (entry.number == number) {
            return &entry;
        }
    }
    return nullptr;
}

// Plug-in labels are independent of the shared pedal's factory data. Resolve by stable
// patch number, not by the current display order. Only the public names are exported.
struct DisplayNames {
    const char* names[ud::kFactoryPatchCount] = {};
};
constexpr DisplayNames MakeDisplayNames() {
    constexpr ud::PatchName legacy[] = {
        {11, "Legacy Chorus 01"},
        {12, "Legacy Chorus 02"},
        {13, "Legacy Chorus 03"},
        {21, "Legacy Chorus 04"},
        {22, "Legacy Chorus 05"},
        {23, "Legacy Chorus 06"},
        {31, "Legacy Chorus 07"},
        {32, "Legacy Chorus 08"},
        {33, "Legacy Chorus 09"},
        {111, "Legacy Chorus 10"},
        {112, "Legacy Chorus 11"},
        {113, "Legacy Chorus 12"},
        {121, "Legacy Stereo Lead 01"},
        {122, "Legacy Stereo Lead 02"},
        {123, "Legacy Stereo Lead 03"},
        {131, "Legacy Stereo Lead 04"},
        {132, "Legacy Stereo Lead 05"},
        {133, "Legacy Stereo Lead 06"},
        {211, "Legacy Stereo Lead 07"},
        {212, "Legacy Stereo Lead 08"},
        {213, "Legacy Stereo Lead 09"},
        {221, "Legacy Swell 01"},
        {222, "Legacy Swell 02"},
        {223, "Legacy Mic Echo"},
        {231, "Legacy Vintage Echo 01"},
        {232, "Legacy Vintage Echo 02"},
        {233, "Legacy Vintage Echo 03"},
    };
    DisplayNames result;
    for (int i = 0; i < ud::kFactoryPatchCount; ++i) {
        const auto& source = ud::kFactoryPatchNames[i];
        result.names[i] = source.name;
        if (const ExpressionDefault* entry = ExpressionDefaultOf(source.number)) {
            result.names[i] = entry->patch;         // "(AC: ...)" is the Expression now
        }
        for (const auto& entry : legacy) {
            if (entry.number == source.number) {
                result.names[i] = entry.name;
                break;
            }
        }
    }
    return result;
}
constexpr auto kDisplayNames = MakeDisplayNames();
const char* NameOf(int place) { return kDisplayNames.names[ud::kPedalPatches.factory[place]]; }

/// A wide text into a field of the host's: both are UTF-16 on Windows.
template <typename Character>
void PutWide(Character* to, std::size_t room, const wchar_t* text) {
    std::size_t at = 0;
    for (; at + 1 < room && text[at] != 0; ++at) {
        to[at] = static_cast<Character>(text[at]);
    }
    to[at] = 0;
}

/// A control's position from the host's value: 0..1, and 0 for what is not a number.
float PositionOfNormalized(double normalized) {
    return normalized > 0.0 ? (normalized < 1.0 ? static_cast<float>(normalized) : 1.0f) : 0.0f;
}


// ---- a patch as the window shows and edits it ---------------------------------------------------------------------------
// The rows of the original's panel: what a band can be set to (the first sixteen) and what the whole patch can (the
// last three). What a value means is the firmware's (ud_types.h, ud_scales.h); here only how it is written, stepped
// and kept within its range - in the manner of the original's display of three figures ("23.6", "oFF", "L10", "rEu").

enum class Field : std::uint8_t {
    On, Input, Connect, Group, Sync, Wave, Phase,
    Time, LowCut, HighCut, Feedback, Tap, Speed, Depth, Pan, Level,
    EffectLevel, DirectLevel, DirectPan, PatchLevel,
};

constexpr bool OfPatch(Field field) { return field >= Field::EffectLevel; }

/// A choice rather than a number: a word, picked from a list.
constexpr bool IsChoice(Field field) { return field <= Field::Phase; }

/// What a band inside a group takes from its head (ud_types.h): time, filters, feedback, CONNECT, the input switch -
/// and GROUP itself, which is the head's to say.
constexpr bool OfHead(Field field) {
    return field == Field::Input || field == Field::Connect || field == Field::Group || field == Field::Time
        || field == Field::LowCut || field == Field::HighCut || field == Field::Feedback;
}

/// The band (0..7) whose value of `field` band `band` shows and edits: the head of its group for what the group shares.
int OwnerOf(const ud::Patch& patch, int band, Field field) { return OfHead(field) ? ud::GroupHead(patch, band) : band; }

int Whole(float value) { return static_cast<int>(value + (value < 0.0f ? -0.5f : 0.5f)); }
int Within(int value, int least, int most) { return value < least ? least : (value > most ? most : value); }
float WithinF(float value, float least, float most) { return value < least ? least : (value > most ? most : value); }

/// The longest DELAY TIME of the group that `head` heads, as the engine has it (ud_engine.h): 696 ms a band, less
/// what it keeps free at the end - 1430 ms for two bands, 5890 for eight.
float LongestTimeMs(const ud::Patch& patch, int head) {
    const int bands = ud::GroupEnd(patch, head) - head + 1;
    return static_cast<float>(bands) * ud::kSegmentMs - ud::kMarginMs;
}

/// The step of DELAY TIME the original's display has at `ms`: three figures - 0.01 ms under 10, 0.1 under 100,
/// 1 under 1000, 10 above ("143" is 1430 ms there).
float TimeStepAt(float ms) { return ms < 10.0f ? 0.01f : (ms < 100.0f ? 0.1f : (ms < 1000.0f ? 1.0f : 10.0f)); }
/// `ms` on that grid - as the float nearest to the decimal, the same float a factory patch writes as "38.1f": counted in
/// whole steps and divided in double, not multiplied by a float step that is not exactly 0.1.
float OnTimeGrid(float ms) {
    const double value = static_cast<double>(ms);
    if (value < 10.0) {
        return static_cast<float>(std::floor(value * 100.0 + 0.5) / 100.0);
    }
    if (value < 100.0) {
        return static_cast<float>(std::floor(value * 10.0 + 0.5) / 10.0);
    }
    if (value < 1000.0) {
        return static_cast<float>(std::floor(value + 0.5));
    }
    return static_cast<float>(std::floor(value / 10.0 + 0.5) * 10.0);
}

/// GROUP: bands `head`..`last` (0..7) become one group. A group that reached into them from before now ends where they
/// begin; the bands of one that reached beyond `last` stand alone. Only a head's numbers count for the engine
/// (ud::GroupEnd); every band's are written, so that each shows the group it is in.
void SetGroup(ud::Patch& patch, int head, int last) {
    int first_of[ud::kBands] = {}, last_of[ud::kBands] = {};
    for (int at = 0; at < ud::kBands;) {
        const int end = ud::GroupEnd(patch, at);
        for (int member = at; member <= end; ++member) {
            first_of[member] = at;
            last_of[member] = end;
        }
        at = end + 1;
    }
    last = Within(last, head, ud::kBands - 1);
    for (int band = 0; band < ud::kBands; ++band) {
        if (band >= head && band <= last) {
            first_of[band] = head;
            last_of[band] = last;
        } else if (band < head && last_of[band] >= head) {
            last_of[band] = head - 1;
        } else if (band > last && first_of[band] <= last) {
            first_of[band] = band;
            last_of[band] = band;
        }
    }
    for (int band = 0; band < ud::kBands; ++band) {
        patch.band[band].group_first = static_cast<std::uint8_t>(first_of[band] + 1);
        patch.band[band].group_last = static_cast<std::uint8_t>(last_of[band] + 1);
    }
}

/// A field's value as a number: a knob in its own units; a switch 1 or 0; CONNECT and SYNC the band's number (0: in,
/// off); WAVE 0..3; GROUP the number of the last band of the group (its own number: on its own).
float ValueOf(const ud::Patch& patch, int band, Field field) {
    switch (field) {
        case Field::EffectLevel: return patch.effect_level;
        case Field::DirectLevel: return patch.direct_level;
        case Field::DirectPan:   return patch.direct_pan;
        case Field::PatchLevel:  return patch.level_db;
        default:                 break;
    }
    const int owner = OwnerOf(patch, band, field);
    const ud::BandParams& params = patch.band[owner];
    switch (field) {
        case Field::On:       return params.on ? 1.0f : 0.0f;
        case Field::Input:    return params.input_on ? 1.0f : 0.0f;
        case Field::Connect:  return static_cast<float>(params.connect);
        case Field::Group:    return static_cast<float>(ud::GroupEnd(patch, owner) + 1);
        case Field::Sync:     return static_cast<float>(params.sync);
        case Field::Wave:     return static_cast<float>(params.wave);
        case Field::Phase:    return params.phase_reverse ? 1.0f : 0.0f;
        case Field::Time:     return params.time_ms;
        case Field::LowCut:   return params.low_cut;
        case Field::HighCut:  return params.high_cut;
        case Field::Feedback: return params.feedback;
        case Field::Tap:      return params.tap;
        case Field::Speed:    return params.speed;
        case Field::Depth:    return params.depth;
        case Field::Pan:      return params.pan;
        case Field::Level:    return params.level;
        default:              return 0.0f;
    }
}

/// Sets a field, kept within its range. A band inside a group sets what it shares in its head.
void SetValue(ud::Patch& patch, int band, Field field, float value) {
    if (!(value == value) || band < 0 || band >= ud::kBands) {   // not a number, or no band
        return;
    }
    switch (field) {
        case Field::EffectLevel: patch.effect_level = WithinF(value, 0.0f, 10.0f); return;
        case Field::DirectLevel: patch.direct_level = WithinF(value, 0.0f, 10.0f); return;
        case Field::DirectPan:   patch.direct_pan = WithinF(value, -10.0f, 10.0f); return;
        case Field::PatchLevel:  patch.level_db = ud::LevelInRange(value); return;
        default:                 break;
    }
    const int owner = OwnerOf(patch, band, field);
    ud::BandParams& params = patch.band[owner];
    switch (field) {
        case Field::On:       params.on = value >= 0.5f; break;
        case Field::Input:    params.input_on = value >= 0.5f; break;
        case Field::Connect:  params.connect = static_cast<std::uint8_t>(Within(Whole(value), 0, ud::kBands)); break;
        case Field::Group:    SetGroup(patch, owner, Within(Whole(value), owner + 1, ud::kBands) - 1); break;
        case Field::Sync: {
            const int to = Within(Whole(value), 0, ud::kBands);
            params.sync = static_cast<std::uint8_t>(to == band + 1 ? 0 : to);       // following itself is following none
            break;
        }
        case Field::Wave:     params.wave = static_cast<ud::Wave>(Within(Whole(value), 0, 3)); break;
        case Field::Phase:    params.phase_reverse = value >= 0.5f; break;
        case Field::Time:     params.time_ms = WithinF(value, ud::scale::kMinTimeMs, LongestTimeMs(patch, owner)); break;
        case Field::LowCut:   params.low_cut = value < 0.05f ? 0.0f : WithinF(value, 0.1f, 10.0f); break;
        case Field::HighCut:  params.high_cut = value < 0.05f ? 0.0f : WithinF(value, 0.1f, 10.0f); break;
        case Field::Feedback: params.feedback = WithinF(value, 0.0f, 10.0f); break;
        case Field::Tap:      params.tap = WithinF(value, 0.0f, 100.0f); break;
        case Field::Speed:    params.speed = WithinF(value, 0.0f, 10.0f); break;
        case Field::Depth:    params.depth = WithinF(value, 0.0f, 10.0f); break;
        case Field::Pan:      params.pan = WithinF(value, -10.0f, 10.0f); break;
        case Field::Level:    params.level = WithinF(value, 0.0f, 10.0f); break;
        default:              break;
    }
}

/// A knob's value moved by `steps` of its own grid, within its range: DELAY TIME by the display's three figures (up
/// to `longest`, the group's), TAP by the original's 256ths, PAN, the filters and the rest by tenths.
float Stepped(Field field, float value, int steps, float longest = 5890.0f) {
    switch (field) {
        case Field::Time: {
            float ms = OnTimeGrid(WithinF(value, ud::scale::kMinTimeMs, longest));
            const int count = steps < 0 ? -steps : steps;
            for (int n = 0; n < count; ++n) {
                ms = OnTimeGrid(steps > 0 ? ms + TimeStepAt(ms * 1.00001f) : ms - TimeStepAt(ms * 0.99999f));
            }
            return WithinF(ms, ud::scale::kMinTimeMs, longest);
        }
        case Field::Tap:
            return static_cast<float>(Within(Whole(value * 2.56f) + steps, 0, 256)) / 2.56f;
        case Field::Pan:
        case Field::DirectPan:
            return static_cast<float>(Within(Whole(value * 10.0f) + steps, -100, 100)) / 10.0f;
        case Field::PatchLevel:                     // the pedal's LEVEL: 0.5 dB a step, -20 .. +6 dB
            return ud::LevelInRange(value + static_cast<float>(steps) * ud::kLevelStepDb);
        default:
            return static_cast<float>(Within(Whole(value * 10.0f) + steps, 0, 100)) / 10.0f;
    }
}

/// The values a choice can take for this band, in the order of a list: switches on and off; CONNECT "in" and every band
/// outside its own group; GROUP from the band alone to all up to 8; SYNC none and every other band; the four waves.
int ChoicesOf(const ud::Patch& patch, int band, Field field, int* values) {
    int count = 0;
    const int head = ud::GroupHead(patch, band);
    switch (field) {
        case Field::On:
        case Field::Input:
            values[count++] = 1;
            values[count++] = 0;
            break;
        case Field::Phase:
            values[count++] = 0;
            values[count++] = 1;
            break;
        case Field::Connect:
            values[count++] = 0;
            for (int other = 0; other < ud::kBands; ++other) {
                if (ud::GroupHead(patch, other) != head) {
                    values[count++] = other + 1;
                }
            }
            break;
        case Field::Group:
            for (int last = head; last < ud::kBands; ++last) {
                values[count++] = last + 1;
            }
            break;
        case Field::Sync:
            values[count++] = 0;
            for (int other = 0; other < ud::kBands; ++other) {
                if (other != band) {
                    values[count++] = other + 1;
                }
            }
            break;
        case Field::Wave:
            for (int wave = 0; wave < 4; ++wave) {
                values[count++] = wave;
            }
            break;
        default:
            break;
    }
    return count;
}

/// GROUP as the display has it: "1-3" for bands 1 to 3, a dash for a band on its own (both 0..7).
void GroupText(int head, int last, wchar_t* text, int room) {
    if (last > head) {
        WideFormat(text, room, L"%d-%d", head + 1, last + 1);
    } else {
        WideFormat(text, room, L"\u2014");
    }
}

/// A value of a field as the window writes it - for GROUP give the head as `band`.
void ValueText(Field field, float value, wchar_t* text, int room, int band = 0) {
    const double shown = static_cast<double>(value);
    const bool hundredths = std::fabs(value * 10.f - Whole(value * 10.f)) > 0.0001f;
    switch (field) {
        case Field::On:
        case Field::Input:   WideFormat(text, room, L"%ls", value >= 0.5f ? L"on" : L"oFF"); return;
        case Field::Phase:   WideFormat(text, room, L"%ls", value >= 0.5f ? L"rEu" : L"nor"); return;
        case Field::Connect:
            if (Whole(value) <= 0) {
                WideFormat(text, room, L"in");
            } else {
                WideFormat(text, room, L"%d", Whole(value));
            }
            return;
        case Field::Sync:
            if (Whole(value) <= 0) {
                WideFormat(text, room, L"\u2014");
            } else {
                WideFormat(text, room, L"%d", Whole(value));
            }
            return;
        case Field::Group:   GroupText(band, Whole(value) - 1, text, room); return;
        case Field::Wave: {
            static const wchar_t* const kWaves[4] = {L"Sin", L"tri", L"S.UP", L"S.dn"};
            WideFormat(text, room, L"%ls", kWaves[Within(Whole(value), 0, 3)]);
            return;
        }
        case Field::Time:
            WideFormat(text, room, value < 10.0f ? L"%.2f" : (value < 100.0f ? L"%.1f" : L"%.0f"), shown);
            return;
        case Field::LowCut:
        case Field::HighCut:
            if (value <= 0.0f) {
                WideFormat(text, room, L"oFF");
            } else {
                WideFormat(text, room, L"%.1f", shown);
            }
            return;
        case Field::Tap:
            WideFormat(text, room, value >= 99.95f ? L"100" : (value < 10.0f ? L"%.2f" : L"%.1f"), shown);
            return;
        case Field::Pan:
        case Field::DirectPan:
            if (value > -0.05f && value < 0.05f) {
                WideFormat(text, room, L"C");
            } else if (value <= -9.95f || value >= 9.95f) {
                WideFormat(text, room, value < 0.0f ? L"L10" : L"r10");
            } else {
                WideFormat(text, room, value < 0.0f ? L"L%.1f" : L"r%.1f", value < 0.0f ? -shown : shown);
            }
            return;
        case Field::PatchLevel:
            WideFormat(text, room, value > -0.05f && value < 0.05f ? L"0.0" : L"%+.1f", value);
            return;
        default:
            WideFormat(text, room, hundredths ? L"%.2f" : L"%.1f", shown);
            return;
    }
}

/// What a band's cell of the grid shows: its own value, or its group's.
void CellText(const ud::Patch& patch, int band, Field field, wchar_t* text, int room) {
    ValueText(field, ValueOf(patch, band, field), text, room, OwnerOf(patch, band, field));
}

/// The rows' names, as on the panel; and short ones, for the host's list of parameters.
const wchar_t* NameOf(Field field) {
    static const wchar_t* const kNames[] = {
        L"ON", L"INPUT", L"CONNECT", L"GROUP", L"SYNC", L"WAVE", L"PHASE",
        L"TIME ms", L"LCF", L"HCF", L"FEEDBACK", L"TAP %", L"SPEED", L"DEPTH", L"PAN", L"LEVEL",
        L"EFFECT LEVEL", L"DIRECT LEVEL", L"DIRECT PAN", L"LEVEL",
    };
    return kNames[static_cast<int>(field)];
}

const wchar_t* ShortNameOf(Field field) {
    static const wchar_t* const kNames[] = {
        L"ON", L"IN", L"CON", L"GRP", L"SYNC", L"WAVE", L"PHS",
        L"TIME", L"LCF", L"HCF", L"FB", L"TAP", L"SPD", L"DPT", L"PAN", L"LVL",
        L"EF.L", L"di.L", L"di.P", L"P.LV",
    };
    return kNames[static_cast<int>(field)];
}

// ---- the host's controls: the original's assignable controllers ---------------------------------------------------------
// Eight parameters of the host, "Control 1" .. "Control 8", each of which can be given one parameter of the patch -
// ChowMatrix's "Assign" (gui/BottomBar/HostControlMenu), and the UD-Stomp's own eight controller settings
// (ud::ControlSetting, manual p. 24): a parameter, a band, and the values at the control's two ends. What a control
// does to its parameter is the firmware's MoveControl: DELAY TIME is scaled, 0..100 % of what is set, without changing
// it; every other parameter is set.

constexpr int kControls = 8;
constexpr Steinberg_Vst_ParamID kFirstControlParameter = 3;     // 3 .. 10

constexpr bool IsControlParameter(Steinberg_Vst_ParamID id) {
    return id >= kFirstControlParameter && id < kFirstControlParameter + kControls;
}
/// The twelfth parameter (0.3.1): Expression, a pedal on the macros marked EXP - at its middle the patch plays as it is
/// kept (kExpressionDefaults).
constexpr Steinberg_Vst_ParamID kExpressionParameter = kFirstControlParameter + kControls;     // 11
/// The thirteenth (0.7): Morph, from the sound captured as A (0) to the one captured as B (1). The audio thread blends.
constexpr Steinberg_Vst_ParamID kMorphParameter = kExpressionParameter + 1;                    // 12
constexpr int kParameterCount = 3 + kControls + 2;
/// MIDI in (0.8, Atavachron-MIDI-Input-Spec-RU.md): CC70 and CC71 choose a preset by their value n = round(127 v) - the
/// factory's n+1 and U(n+1); 90..127 nothing. Each is given to a parameter of its own by IMidiMapping: not automated and not
/// hidden (as JUCE's MIDI CC parameters, so that a host may set it), 127 steps, 1.0 - nothing - at first. The AU has none
/// of the MIDI parameters: it keeps to the first kParameterCount.
constexpr Steinberg_Vst_ParamID kFactoryByCcParameter = 14;
constexpr Steinberg_Vst_ParamID kUserByCcParameter = 15;
/// A program change (3.1, the author's decisions of 22.12.2026). VST3 hands it to an effect only as a parameter flagged
/// kIsProgramChange whose unit has a program list (IUnitInfo): "Program", 13 - not automated, 127 steps, the root unit's one
/// list MIDI's 128 programs: the factory's 90 in Yamaha's order, then 38 empty, for presets to come. Program p in bank 0 is
/// the factory's PlaceOfProgram(p), in bank 1 U(p+1), in any other bank nothing; 90..127 nothing in any bank; it chooses as
/// CC70 does. The bank is CC0's, a parameter of its own (16) as CC70's is; CC32 is taken (17) and heard by nothing - one bank
/// of each kind, as the pedal has it. Cubase 16 sends PC n as n/stepCount, CC0 before it (the reconnaissance of 22.12.2026).
/// Patch stays as it was: its lanes play as they did.
constexpr Steinberg_Vst_ParamID kProgramParameter = 13;
constexpr int kPrograms = 128;
constexpr Steinberg_Vst_ParamID kBankByCc0Parameter = 16;
constexpr Steinberg_Vst_ParamID kBankLowByCc32Parameter = 17;
constexpr int kHostParameterCount = kParameterCount + 5;
constexpr Steinberg_Vst_ParamID kNoParameter = 0xFFFFFFFFu;
constexpr Steinberg_Vst_ProgramListID kProgramList = 1;
constexpr bool IsPresetByCc(Steinberg_Vst_ParamID id) { return id == kFactoryByCcParameter || id == kUserByCcParameter; }
constexpr bool IsBankByCc(Steinberg_Vst_ParamID id) { return id == kBankByCc0Parameter || id == kBankLowByCc32Parameter; }
/// A value 0..1 of a MIDI parameter as its number: a CC's 0..127, a program's 0..89.
int CcOf(double normalized) { return static_cast<int>(std::lround((normalized < 0.0 ? 0.0 : (normalized > 1.0 ? 1.0 : normalized)) * 127.0)); }
int ProgramOf(double normalized) {
    return static_cast<int>(std::lround((normalized < 0.0 ? 0.0 : (normalized > 1.0 ? 1.0 : normalized)) * (kPrograms - 1)));
}
/// The place program `program` of bank `bank` chooses; -1: none (an empty program too).
int PlaceOfProgramChange(int bank, int program) {
    if (program < 0 || program >= kFactoryPlaces) {
        return -1;
    }
    if (bank == 0) {
        return ud::PlaceOfProgram(ud::kPedalPatches, program);
    }
    return bank == 1 ? kFactoryPlaces + program : -1;
}
/// The place a value of CC70's or CC71's parameter chooses; -1: none (90..127).
int PlaceOfPresetCc(Steinberg_Vst_ParamID id, double normalized) {
    const long n = std::lround((normalized < 0.0 ? 0.0 : (normalized > 1.0 ? 1.0 : normalized)) * 127.0);
    if (n < 0 || n >= kFactoryPlaces) {
        return -1;
    }
    return id == kUserByCcParameter ? kFactoryPlaces + static_cast<int>(n) : static_cast<int>(n);
}
/// The parameter a MIDI CC moves, on every channel of the MIDI input - a fixed table (the spec's 3; the author's decision of
/// 22.12.2026): CC11 and CC4 Expression, CC1 Morph, CC20-27 Control 1-8, CC70 and CC71 a preset, CC0 and CC32 the bank of a
/// program change (3.1). Nothing else: not 7 and 10 (a MIDI track's volume and pan, which would move LEVEL), 64, 120-127,
/// aftertouch, pitch bend.
Steinberg_Vst_ParamID ParameterOfCc(int cc) {
    if (cc == 11 || cc == 4) return kExpressionParameter;
    if (cc == 1) return kMorphParameter;
    if (cc >= 20 && cc < 20 + kControls) return kFirstControlParameter + static_cast<Steinberg_Vst_ParamID>(cc - 20);
    if (cc == 70) return kFactoryByCcParameter;
    if (cc == 71) return kUserByCcParameter;
    if (cc == 0) return kBankByCc0Parameter;
    if (cc == 32) return kBankLowByCc32Parameter;
    return kNoParameter;
}

ud::ControlTarget TargetOf(Field field) {
    switch (field) {
        case Field::Time:        return ud::ControlTarget::Time;
        case Field::LowCut:      return ud::ControlTarget::LowCut;
        case Field::HighCut:     return ud::ControlTarget::HighCut;
        case Field::Feedback:    return ud::ControlTarget::Feedback;
        case Field::Tap:         return ud::ControlTarget::Tap;
        case Field::Speed:       return ud::ControlTarget::Speed;
        case Field::Depth:       return ud::ControlTarget::Depth;
        case Field::Pan:         return ud::ControlTarget::Pan;
        case Field::Level:       return ud::ControlTarget::Level;
        case Field::EffectLevel: return ud::ControlTarget::EffectLevel;
        case Field::DirectLevel: return ud::ControlTarget::DirectLevel;
        case Field::DirectPan:   return ud::ControlTarget::DirectPan;
        default:                 return ud::ControlTarget::Off;
    }
}

Field FieldOf(ud::ControlTarget target) {
    switch (target) {
        case ud::ControlTarget::Time:        return Field::Time;
        case ud::ControlTarget::LowCut:      return Field::LowCut;
        case ud::ControlTarget::HighCut:     return Field::HighCut;
        case ud::ControlTarget::Feedback:    return Field::Feedback;
        case ud::ControlTarget::Tap:         return Field::Tap;
        case ud::ControlTarget::Speed:       return Field::Speed;
        case ud::ControlTarget::Depth:       return Field::Depth;
        case ud::ControlTarget::Pan:         return Field::Pan;
        case ud::ControlTarget::Level:       return Field::Level;
        case ud::ControlTarget::EffectLevel: return Field::EffectLevel;
        case ud::ControlTarget::DirectLevel: return Field::DirectLevel;
        case ud::ControlTarget::DirectPan:   return Field::DirectPan;
        default:                             return Field::On;
    }
}

// VST-only targets in the existing control record. Never pass these to the pedal.
constexpr unsigned kMacroBase = 32;
bool IsMacro(const ud::ControlSetting& map) {
    const unsigned id = static_cast<unsigned>(map.target);
    return id >= kMacroBase && id < kMacroBase + kControls;
}
bool KnownTarget(unsigned target, int i) {
    return target <= static_cast<unsigned>(ud::ControlTarget::DirectPan) || target == kMacroBase + i;
}
bool TailProgram(int place) {
    const int n = NumberOf(place);
    return n == 611 || n == 612 || n == 613 || n == 621 || n == 622;
}
// C2 uses the spare band field only on macro lanes. Ordinary mappings keep
// the actual band number. 1 = native, 2 = time, 3 = decay, 4 = rhythmic gate.
std::uint8_t SceneRole(int id) {
    if (!id) return 1;
    if (id == 3 || id == 6 || id == 11) return 3;
    return id == 2 || id == 7 ? 4 : 2;
}
const wchar_t* MacroName(int i, int place, int role = 1) {
    if (i == 1 && role != 1) return role == 4 ? L"Offbeats" : role == 3 ? L"Reverb Time" : L"Delay Time";
    const wchar_t* names[] = {L"Space", L"Delay Time", L"Modulation", L"Spread", L"Feedback", L"Brightness", L"Rate", L"Balance"};
    return i == 1 && TailProgram(place) ? L"Reverb Time" : names[i];
}

/// The whole range a control gets when it is assigned: what the parameter can be (DELAY TIME: 0..100 % of it).
void FullRange(Field field, float& minimum, float& maximum) {
    minimum = field == Field::Pan || field == Field::DirectPan ? -10.0f : 0.0f;
    maximum = field == Field::Time || field == Field::Tap ? 100.0f : 10.0f;
}

/// Where a control has to stand to give its parameter `value` (DELAY TIME: the percentage).
float PositionOf(const ud::ControlSetting& setting, float value) {
    const float span = setting.maximum - setting.minimum;
    return span == 0.0f ? 0.0f : WithinF((value - setting.minimum) / span, 0.0f, 1.0f);
}

/// A control, as the host writes it in its lists: "B3 FB 4.5", "B1 TIME 63%", "EF.L 8.5" - or, assigned to nothing, its
/// position: "63.0%".
void ControlText(const ud::ControlSetting& setting, double position, wchar_t* text, int room) {
    if (IsMacro(setting) || setting.target == ud::ControlTarget::Off) {
        WideFormat(text, room, L"%.1f%%", 100.0 * position);
        return;
    }
    const Field field = FieldOf(setting.target);
    const float value = ud::ControlValue(setting, static_cast<float>(position));
    wchar_t shown[24];
    if (field == Field::Time) {
        WideFormat(shown, 24, L"%.0f%%", static_cast<double>(value));
    } else {
        ValueText(field, value, shown, 24);
    }
    if (OfPatch(field)) {
        WideFormat(text, room, L"%ls %ls", ShortNameOf(field), shown);
    } else {
        WideFormat(text, room, L"B%d %ls %ls", static_cast<int>(setting.band), ShortNameOf(field), shown);
    }
}

// ---- patches compared, and kept ------------------------------------------------------------------------------------------

bool SameBand(const ud::BandParams& one, const ud::BandParams& other) {
    return one.on == other.on && one.input_on == other.input_on && one.connect == other.connect
        && one.phase_reverse == other.phase_reverse && one.group_first == other.group_first
        && one.group_last == other.group_last && one.sync == other.sync && one.wave == other.wave
        && one.time_ms == other.time_ms && one.low_cut == other.low_cut && one.high_cut == other.high_cut
        && one.feedback == other.feedback && one.tap == other.tap && one.speed == other.speed && one.depth == other.depth
        && one.pan == other.pan && one.level == other.level;
}

bool SamePatch(const ud::Patch& one, const ud::Patch& other) {
    for (int band = 0; band < ud::kBands; ++band) {
        if (!SameBand(one.band[band], other.band[band])) {
            return false;
        }
    }
    return one.effect_level == other.effect_level && one.direct_level == other.direct_level
        && one.direct_pan == other.direct_pan && one.dry_way == other.dry_way && one.level_db == other.level_db;
}

const ud::Patch& FactoryPatch(int place) { return ud::kPedalPatches.patch[place]; }

/// A patch from a project, as the pedal can play it: every value within its range, the groups as the engine reads
/// them. A file may be damaged, or written by a later version.
ud::Patch Sane(const ud::Patch& from) {
    ud::Patch patch = from;
    const auto number = [](float value, float least, float most, float otherwise) {
        return value == value ? WithinF(value, least, most) : otherwise;
    };
    for (int band = 0; band < ud::kBands; ++band) {
        ud::BandParams& params = patch.band[band];
        params.connect = static_cast<std::uint8_t>(Within(params.connect, 0, ud::kBands));
        params.sync = static_cast<std::uint8_t>(Within(params.sync, 0, ud::kBands));
        params.wave = static_cast<ud::Wave>(Within(static_cast<int>(params.wave), 0, 3));
        params.group_first = static_cast<std::uint8_t>(Within(params.group_first, 1, ud::kBands));
        params.group_last = static_cast<std::uint8_t>(Within(params.group_last, params.group_first, ud::kBands));
        params.time_ms = number(params.time_ms, ud::scale::kMinTimeMs, 6000.0f, 100.0f);
        params.low_cut = number(params.low_cut, 0.0f, 10.0f, 0.0f);
        params.high_cut = number(params.high_cut, 0.0f, 10.0f, 0.0f);
        params.feedback = number(params.feedback, 0.0f, 10.0f, 0.0f);
        params.tap = number(params.tap, 0.0f, 100.0f, 100.0f);
        params.speed = number(params.speed, 0.0f, 10.0f, 0.0f);
        params.depth = number(params.depth, 0.0f, 10.0f, 0.0f);
        params.pan = number(params.pan, -10.0f, 10.0f, 0.0f);
        params.level = number(params.level, 0.0f, 10.0f, 10.0f);
    }
    patch.effect_level = number(patch.effect_level, 0.0f, 10.0f, 10.0f);
    patch.direct_level = number(patch.direct_level, 0.0f, 10.0f, 10.0f);
    patch.direct_pan = number(patch.direct_pan, -10.0f, 10.0f, 0.0f);
    patch.dry_way = patch.dry_way == ud::DryWay::Analogue ? ud::DryWay::Analogue : ud::DryWay::Engine;
    patch.level_db = number(patch.level_db, ud::kLevelLowestDb, ud::kLevelHighestDb, 0.0f);
    for (int at = 0; at < ud::kBands;) {                 // every band shows the group the engine finds it in
        const int end = ud::GroupEnd(patch, at);
        SetGroup(patch, at, end);
        at = end + 1;
    }
    for (int band = 0; band < ud::kBands; ++band) {      // ... and no group is longer than its memory
        const int head = ud::GroupHead(patch, band);
        patch.band[head].time_ms = WithinF(patch.band[head].time_ms, ud::scale::kMinTimeMs, LongestTimeMs(patch, head));
    }
    return patch;
}


// ---- tempo ---------------------------------------------------------------------------------------------------------------
// Not the original's. A patch has a tempo of its own (or follows the host's, "Sync to host"), and each band's TIME, TAP
// and SPEED can be a note's length instead of a number - as the delays of an Axe-FX: TIME the delay, TAP where in the
// loop the band is heard, SPEED the length of one turn of its modulation. What a note comes to at a tempo is worked out
// where the patch is played (Resolve): the patch keeps its numbers, as the original's, and beside them which note each
// stands for (Tempo).

/// A note's length in whole notes, as Axe-FX lists them: straight, dotted and triplet from 1 to 1/64, then 2, 3, 4, 4/3,
/// 5/4 and the 64ths that are not already there.
struct NoteValue {
    const wchar_t* name;
    int numerator;
    int denominator;
};

constexpr NoteValue kNotes[] = {
    {L"1", 1, 1},
    {L"1 Dot", 3, 2},
    {L"1 Trip", 2, 3},
    {L"1/2", 1, 2},
    {L"1/2 Dot", 3, 4},
    {L"1/2 Trip", 1, 3},
    {L"1/4", 1, 4},
    {L"1/4 Dot", 3, 8},
    {L"1/4 Trip", 1, 6},
    {L"1/8", 1, 8},
    {L"1/8 Dot", 3, 16},
    {L"1/8 Trip", 1, 12},
    {L"1/16", 1, 16},
    {L"1/16 Dot", 3, 32},
    {L"1/16 Trip", 1, 24},
    {L"1/32", 1, 32},
    {L"1/32 Dot", 3, 64},
    {L"1/32 Trip", 1, 48},
    {L"1/64", 1, 64},
    {L"1/64 Dot", 3, 128},
    {L"1/64 Trip", 1, 96},
    {L"2", 2, 1},
    {L"3", 3, 1},
    {L"4", 4, 1},
    {L"4/3", 4, 3},
    {L"5/4", 5, 4},
    {L"5/64", 5, 64},
    {L"7/64", 7, 64},
    {L"9/64", 9, 64},
    {L"5/32", 5, 32},
    {L"11/64", 11, 64},
    {L"13/64", 13, 64},
    {L"7/32", 7, 32},
    {L"15/64", 15, 64},
    {L"17/64", 17, 64},
    {L"9/32", 9, 32},
    {L"19/64", 19, 64},
    {L"5/16", 5, 16},
    {L"21/64", 21, 64},
    {L"11/32", 11, 32},
    {L"23/64", 23, 64},
    {L"25/64", 25, 64},
    {L"13/32", 13, 32},
    {L"27/64", 27, 64},
    {L"7/16", 7, 16},
    {L"29/64", 29, 64},
    {L"15/32", 15, 32},
    {L"31/64", 31, 64},
    {L"33/64", 33, 64},
    {L"17/32", 17, 32},
    {L"35/64", 35, 64},
    {L"9/16", 9, 16},
    {L"37/64", 37, 64},
    {L"19/32", 19, 32},
    {L"39/64", 39, 64},
    {L"5/8", 5, 8},
    {L"41/64", 41, 64},
    {L"21/32", 21, 32},
    {L"43/64", 43, 64},
    {L"11/16", 11, 16},
    {L"45/64", 45, 64},
    {L"23/32", 23, 32},
    {L"47/64", 47, 64},
    {L"49/64", 49, 64},
    {L"25/32", 25, 32},
    {L"51/64", 51, 64},
    {L"13/16", 13, 16},
    {L"53/64", 53, 64},
    {L"27/32", 27, 32},
    {L"55/64", 55, 64},
    {L"7/8", 7, 8},
    {L"57/64", 57, 64},
    {L"29/32", 29, 32},
    {L"59/64", 59, 64},
    {L"15/16", 15, 16},
    {L"61/64", 61, 64},
    {L"31/32", 31, 32},
    {L"63/64", 63, 64},
};
constexpr int kNoteCount = static_cast<int>(sizeof(kNotes) / sizeof(kNotes[0]));      // 78; a note is 1 .. 78, 0: none
static_assert(kNoteCount == 78, "the list of Axe-FX");

constexpr float kTempoLeast = 30.0f, kTempoMost = 300.0f, kTempoAtFirst = 120.0f;

constexpr double NoteWholes(int note) {
    return note >= 1 && note <= kNoteCount ? static_cast<double>(kNotes[note - 1].numerator) / kNotes[note - 1].denominator : 0.0;
}

/// How long a note is at `bpm` quarter notes a minute.
constexpr double NoteMs(int note, double bpm) { return NoteWholes(note) * 4.0 * 60000.0 / (bpm > 1.0 ? bpm : 1.0); }

/// The notes from the shortest to the longest.
struct NoteOrder {
    int note[kNoteCount] = {};
    int rank[kNoteCount + 1] = {};
    constexpr NoteOrder() {
        for (int at = 0; at < kNoteCount; ++at) {
            note[at] = at + 1;
        }
        for (int at = 1; at < kNoteCount; ++at) {
            for (int back = at; back > 0 && NoteWholes(note[back]) < NoteWholes(note[back - 1]); --back) {
                const int kept = note[back];
                note[back] = note[back - 1];
                note[back - 1] = kept;
            }
        }
        for (int at = 0; at < kNoteCount; ++at) {
            rank[note[at]] = at;
        }
    }
};
constexpr NoteOrder kNoteOrder{};

/// The note `steps` longer (or shorter) than `note`, as far as the list goes.
constexpr int NoteStep(int note, int steps) {
    if (note < 1 || note > kNoteCount) {
        return note;
    }
    return kNoteOrder.note[Within(kNoteOrder.rank[note] + steps, 0, kNoteCount - 1)];
}

/// A patch's tempo and which of its bands' values are notes: TIME, TAP, SPEED - 0 where the value is a number.
struct Tempo {
    float bpm = kTempoAtFirst;
    std::uint8_t time[ud::kBands] = {};
    std::uint8_t tap[ud::kBands] = {};
    std::uint8_t speed[ud::kBands] = {};
};
constexpr int kTempoBytes = 4 + 3 * ud::kBands;

bool SameTempo(const Tempo& one, const Tempo& other) {
    return one.bpm == other.bpm && std::memcmp(one.time, other.time, sizeof(one.time)) == 0
        && std::memcmp(one.tap, other.tap, sizeof(one.tap)) == 0 && std::memcmp(one.speed, other.speed, sizeof(one.speed)) == 0;
}

/// Which note a band's field stands for; 0: none. Only TIME, TAP and SPEED can be notes.
int NoteOf(const Tempo& tempo, int band, Field field) {
    if (band < 0 || band >= ud::kBands) {
        return 0;
    }
    switch (field) {
        case Field::Time:  return tempo.time[band];
        case Field::Tap:   return tempo.tap[band];
        case Field::Speed: return tempo.speed[band];
        default:           return 0;
    }
}

constexpr bool CanBeNote(Field field) { return field == Field::Time || field == Field::Tap || field == Field::Speed; }

void SetNote(Tempo& tempo, int band, Field field, int note) {
    const std::uint8_t value = static_cast<std::uint8_t>(note >= 1 && note <= kNoteCount ? note : 0);
    if (field == Field::Time) {
        tempo.time[band] = value;
    } else if (field == Field::Tap) {
        tempo.tap[band] = value;
    } else if (field == Field::Speed) {
        tempo.speed[band] = value;
    }
}

Tempo SaneTempo(const Tempo& from) {
    Tempo tempo = from;
    tempo.bpm = tempo.bpm == tempo.bpm ? WithinF(tempo.bpm, kTempoLeast, kTempoMost) : kTempoAtFirst;
    for (int band = 0; band < ud::kBands; ++band) {
        tempo.time[band] = tempo.time[band] <= kNoteCount ? tempo.time[band] : 0;
        tempo.tap[band] = tempo.tap[band] <= kNoteCount ? tempo.tap[band] : 0;
        tempo.speed[band] = tempo.speed[band] <= kNoteCount ? tempo.speed[band] : 0;
    }
    return tempo;
}

/// The patch as it plays at `bpm`: a TIME that is a note is that note's length (within what the group's memory holds),
/// a TAP that is a note is where that note ends in the loop of its group's TIME (within 0 .. 100 %). SPEED is not here:
/// its pace goes to the engine by itself (RateOf), finer than the steps of SPEED.
ud::Patch Resolve(const ud::Patch& raw, const Tempo& tempo, double bpm, int place = -1);

/// The note of the list that lasts `numerator`/`denominator` of a whole note; 0: none.
constexpr int NoteOfFraction(int numerator, int denominator) {
    for (int note = 1; note <= kNoteCount; ++note) {
        if (kNotes[note - 1].numerator * denominator == numerator * kNotes[note - 1].denominator) return note;
    }
    return 0;
}

/// The tempo and notes a factory patch keeps (0.8, factory_tempo.h): the tempo its rhythmic patches were made at and
/// the notes of their loops; for the others 120 and no notes - their milliseconds as the pedal has them.
Tempo FactoryTempo(int place) {
    Tempo tempo;
    const factory_tempo::Record* record = IsUser(place) || place < 0 ? nullptr : factory_tempo::RecordOf(NumberOf(place));
    if (record == nullptr) {
        return tempo;
    }
    tempo.bpm = static_cast<float>(record->bpm);
    for (int at = 0; at < record->loops; ++at) {
        tempo.time[record->loop[at].band] = static_cast<std::uint8_t>(NoteOfFraction(record->loop[at].numerator, record->loop[at].denominator));
    }
    return tempo;
}

/// At the tempo a factory patch was made at, its loop plays its own milliseconds - to the bit, as before 0.8 - where
/// its note comes to them: in float the note can be off by its last digit (722, 633, 921). Only the factory's own
/// data, kept as the factory has it: a user's patches and edits play their notes as they always did.
bool FactoryLoopAsKept(int place, const ud::Patch& raw, const Tempo& tempo, double bpm, int band) {
    if (place < 0 || IsUser(place) || bpm != static_cast<double>(tempo.bpm) || tempo.time[band] == 0) {
        return false;
    }
    const float kept = FactoryPatch(place).band[band].time_ms;
    return raw.band[band].time_ms == kept && std::fabs(NoteMs(tempo.time[band], bpm) - kept) < 0.01 && SameTempo(tempo, FactoryTempo(place));
}

/// How many times the note of a loop is halved at `bpm` to fit the memory of its group: 0 when it fits as it is. A loop
/// on a note too long for the memory plays the note halved - and halved again, as often as it takes - so that the
/// pattern stays in time, its repeats twice as often, rather than being cut at the end of the memory (3.5, the author's
/// decision 5.4). Every note: the factory's, a user's, a project's (the author's decision 5.11 of 21.12.2026 - 0.6 and
/// 0.7 cut them; G08 hears them halved).
int HalvingsToFit(double ms, double longest) {
    int halvings = 0;
    while (ms > longest && halvings < 16) {
        ms *= 0.5;
        ++halvings;
    }
    return halvings;
}
int HalvingsOf(const ud::Patch& patch, const Tempo& tempo, double bpm, int band) {
    if (tempo.time[band] == 0 || ud::GroupHead(patch, band) != band) {
        return 0;
    }
    return HalvingsToFit(NoteMs(tempo.time[band], bpm), LongestTimeMs(patch, band));
}

/// How a note halved to fit is marked in the window (3.5): "½", "¼", then "1/8" ... - no sign of its own besides.
std::wstring HalvedMark(int halvings) {
    if (halvings <= 0) {
        return L"";
    }
    if (halvings <= 2) {
        return halvings == 1 ? L"\u00bd" : L"\u00bc";
    }
    wchar_t mark[16];
    WideFormat(mark, 16, L"1/%d", 1 << (halvings < 16 ? halvings : 16));
    return mark;
}
/// The tip over a note that does not fit at the tempo of now - in the notes' list and over TIME (3.5, G07).
constexpr const wchar_t* kHalvedTip = L"\u00bd - does not fit at this tempo: halved until it fits, still in time.";
constexpr const wchar_t* kHalvedTimeTip = L"\u00bd - does not fit at this tempo: halved until it fits, still in time. Double-click for notes.";

/// One note of the notes' list as the window writes it: its name and what it comes to at `bpm` - for TIME, a note too
/// long for the group's memory (`limit_ms`) halved as it plays, its name marked; for TAP, a note longer than the loop
/// grey, as before; SPEED in Hz.
struct NoteWords {
    wchar_t name[32] = {};
    wchar_t amount[32] = {};
    bool too_long = false;
    int halvings = 0;
};
NoteWords WordsOfNote(Field field, int note, double bpm, float limit_ms) {
    NoteWords words;
    double ms = NoteMs(note, bpm);
    if (field == Field::Time) {
        words.halvings = HalvingsToFit(ms, limit_ms);
        ms = words.halvings == 0 ? ms : std::ldexp(ms, -words.halvings);
    }
    if (words.halvings > 0) {
        WideFormat(words.name, 32, L"%ls  %ls", kNotes[note - 1].name, HalvedMark(words.halvings).c_str());
    } else {
        WideFormat(words.name, 32, L"%ls", kNotes[note - 1].name);
    }
    if (field == Field::Speed) {
        WideFormat(words.amount, 32, L"%.2f", 1000.0 / ms);
    } else {
        WideFormat(words.amount, 32, ms < 100.0 ? L"%.1f" : L"%.0f", ms);
        words.too_long = field == Field::Tap && ms > static_cast<double>(limit_ms) + 0.05;
    }
    return words;
}

ud::Patch Resolve(const ud::Patch& raw, const Tempo& tempo, double bpm, int place) {
    ud::Patch patch = raw;
    int halvings[ud::kBands] = {};
    for (int band = 0; band < ud::kBands; ++band) {
        if (tempo.time[band] != 0 && ud::GroupHead(patch, band) == band) {
            halvings[band] = HalvingsOf(raw, tempo, bpm, band);
            const double ms = halvings[band] == 0 ? NoteMs(tempo.time[band], bpm) : std::ldexp(NoteMs(tempo.time[band], bpm), -halvings[band]);
            patch.band[band].time_ms = FactoryLoopAsKept(place, raw, tempo, bpm, band)
                ? raw.band[band].time_ms
                : WithinF(static_cast<float>(ms), ud::scale::kMinTimeMs, LongestTimeMs(patch, band));
        }
    }
    for (int band = 0; band < ud::kBands; ++band) {
        if (tempo.tap[band] != 0) {
            const int head = ud::GroupHead(patch, band);
            const float loop = patch.band[head].time_ms;
            // A TAP on a note keeps its place in a loop halved to fit: it is halved with it.
            const double tap = halvings[head] == 0 ? NoteMs(tempo.tap[band], bpm) : std::ldexp(NoteMs(tempo.tap[band], bpm), -halvings[head]);
            patch.band[band].tap = loop > 0.0f ? WithinF(static_cast<float>(100.0 * tap / loop), 0.0f, 100.0f) : 100.0f;
        }
    }
    return patch;
}

/// The notes In time may choose (3.2): straight, dotted and triplet from 1 to 1/64, 2, 3 and 4 - the first 24 of the
/// list -, and the multiples of the grid's step up to a whole note. No other 64ths: those are set by hand.
bool MusicalNote(int note, double step_wholes) {
    if (note >= 1 && note <= 24) {
        return true;
    }
    const double wholes = NoteWholes(note);
    const double steps = wholes / step_wholes;
    return wholes <= 1.0 && std::fabs(steps - std::floor(steps + 0.5)) < 1e-9;
}

/// The musical note nearest `ms` at `bpm` - by their ratio - among those no longer than `longest`; 0: none.
int NearestMusicalNote(double ms, double bpm, double step_wholes, double longest) {
    int best = 0;
    double distance = 0.0;
    for (int note = 1; note <= kNoteCount; ++note) {
        const double length = NoteMs(note, bpm);
        if (!MusicalNote(note, step_wholes) || length > longest) {
            continue;
        }
        const double apart = std::fabs(std::log(length / ms));
        if (best == 0 || apart < distance - 1e-12) {
            best = note;
            distance = apart;
        }
    }
    return best;
}

/// The note of a 1/32: shorter loops are choruses, doublings and slaps, not rhythm (3.2).
constexpr int kThirtySecond = 16;
static_assert(kNotes[kThirtySecond - 1].numerator == 1 && kNotes[kThirtySecond - 1].denominator == 32, "1/32");

/// Whether any band of the group `head` heads sounds.
bool GroupSounds(const ud::Patch& patch, int head) {
    const int last = ud::GroupEnd(patch, head);
    for (int band = head; band <= last && band < ud::kBands; ++band) {
        if (patch.band[band].on) return true;
    }
    return false;
}

/// Delay Time on a loop that is a note moves it from note to note (the author's decision 24 of 23.12.2026): five equal parts
/// of the way - half as long, dotted of the half, as it is, dotted, twice as long. 1/4 goes 1/8, 1/8 dotted, 1/4, 1/4
/// dotted, 1/2: the loop and every TAP in it stay on notes. A loop in milliseconds goes smoothly, by up to twice.
constexpr double kDelaySteps[] = {0.5, 0.75, 1.0, 1.5, 2.0};
constexpr int kDelayStepAsKept = 2;
int DelayStepOf(float offset) { return Within(static_cast<int>(std::floor((static_cast<double>(offset) + 1.0) * 2.5)), 0, 4); }

/// The note of the list `wholes` whole notes long; 0: none.
int NoteOfWholes(double wholes) {
    for (int note = 1; note <= kNoteCount; ++note) {
        if (std::fabs(NoteWholes(note) - wholes) < 1e-4 * wholes) {
            return note;
        }
    }
    return 0;
}

/// The note a loop on `note`, halved `halvings` times to fit its memory (HalvingsOf), plays where Delay Time - the macro's,
/// Expression's, or both - has moved it from `kept_ms` to `heard_ms`; 0: a length the list has no note for. Not moved, it is
/// the note as it is set, halved or not.
int HeardNote(int note, int halvings, float kept_ms, float heard_ms) {
    if (note == 0 || kept_ms <= 0.0f || heard_ms == kept_ms) {
        return note;
    }
    const double ratio = static_cast<double>(heard_ms) / kept_ms;
    for (const double by_macro : kDelaySteps) {
        for (const double by_pedal : kDelaySteps) {
            if (std::fabs(ratio / (by_macro * by_pedal) - 1.0) < 1e-4) {
                return NoteOfWholes(std::ldexp(NoteWholes(note), -halvings) * by_macro * by_pedal);
            }
        }
    }
    return note;                                    // the window and what plays a moment apart
}

// Apply offsets once to an unmodified sound. Midpoint is an exact bypass. The effect
// follows the active voices, their group owners, note locks and the preset's tail.
// The macros' rules, for offsets `d`. `role`: what C2 does - 1 the patch's own, 2 time, 3 decay, 4 offbeats.
void ShapeWith(ud::Patch& patch, const Tempo& tempo, int place, const float* d, int role) {
    bool used[ud::kBands] = {};
    float longest = 0.02f;
    for (int i = 0; i < ud::kBands; ++i) {
        if (!patch.band[i].on) continue;
        const int h = ud::GroupHead(patch, i);
        used[h] = true;
        longest = std::fmax(longest, patch.band[h].time_ms);
    }
    const bool tail = role == 3 || (role == 1 && TailProgram(place));
    const bool timed = role != 4 && !tail && d[1] != 0.f;
    // Notes step together, so that loops keep their proportions: the longest step every one of them has the memory for.
    int step = timed ? DelayStepOf(d[1]) : kDelayStepAsKept;
    for (int i = 0; i < ud::kBands; ++i) {
        while (step > kDelayStepAsKept && used[i] && tempo.time[i] != 0
               && patch.band[i].time_ms * kDelaySteps[step] > LongestTimeMs(patch, i)) {
            --step;
        }
    }
    const auto ten = [](float x) { return WithinF(x, 0.f, 10.f); };
    for (int i = 0; i < ud::kBands; ++i) {
        auto& b = patch.band[i];
        if (used[i]) {
            const float late = b.time_ms / longest;
            if (timed && tempo.time[i] != 0) {
                b.time_ms = std::fmax(static_cast<float>(b.time_ms * kDelaySteps[step]), ud::scale::kMinTimeMs);
            } else if (timed) {
                b.time_ms = WithinF(b.time_ms * std::exp2(d[1]), ud::scale::kMinTimeMs, LongestTimeMs(patch, i));
            }
            // Reverb decay is weighted towards long loops, not a second delay multiplier.
            const float change = d[4] * 3.f + (tail ? d[1] * late * 4.f : 0.f);
            if (change) b.feedback = WithinF(b.feedback + change, 0.f, std::fmax(8.5f, b.feedback));
            if (d[5]) b.high_cut = ten(b.high_cut - 6.f * d[5]);
        }
        if (!b.on) continue;
        if (d[0]) b.level = ten(b.level * (1.f + 0.65f * d[0]));
        if (role == 4 && d[1]) b.level = ten(b.level + ((i & 1) ? 2.f : -2.f) * d[1]);
        if (d[2]) b.depth = ten(b.depth + 5.f * d[2]);
        if (d[3] || d[7]) {
            const float side = b.pan == 0.f ? ((i & 1) ? 1.f : -1.f) : (b.pan > 0.f ? 1.f : -1.f);
            const float pan = d[3] < 0 ? b.pan * (1.f + d[3]) : b.pan + (side * 10.f - b.pan) * d[3];
            b.pan = WithinF(pan + d[7] * 10.f, -10.f, 10.f);
        }
        if (d[6] && !tempo.speed[i] && !b.sync) b.speed = ten(b.speed + 3.f * d[6]);
    }
}

/// The macros the controls are mapped to, where they stand.
void ShapeVoices(ud::Patch& patch, const Tempo& tempo, int place, const ud::ControlSetting* maps, const float* positions) {
    float d[kControls] = {};
    bool changed = false;
    for (int i = 0; i < kControls; ++i) {
        if (IsMacro(maps[i])) d[i] = 2.f * positions[i] - 1.f;
        changed |= d[i] != 0;
    }
    if (!changed) return;
    ShapeWith(patch, tempo, place, d, IsMacro(maps[1]) ? maps[1].band : 1);
}

/// The marks EXP of a place as the window keeps them: the user's own (kMarksOwn and a bit for each macro), or 0 - then the
/// preset's from the start; a demo loaded there, whose sound is another, has none of those.
constexpr std::uint16_t kMarksOwn = 1u << kControls;
unsigned FirstMarks(int place, int scene) {
    const ExpressionDefault* entry = IsUser(place) || scene != 0 ? nullptr : ExpressionDefaultOf(NumberOf(place));
    return entry != nullptr ? entry->marks : 0u;
}
unsigned MarksOf(int place, int scene, std::uint16_t own) {
    return (own & kMarksOwn) != 0 ? own & (kMarksOwn - 1u) : FirstMarks(place, scene);
}

/// What Expression moves at a place: the macros marked EXP, all the way on every line.
struct ExpressionPlan {
    unsigned marks = 0;
    int role = 1;
    bool Moves(int macro) const { return (marks >> macro & 1u) != 0; }
};
ExpressionPlan PlanOf(int place, int scene, std::uint16_t own) {
    return {MarksOf(place, scene, own), scene != 0 ? SceneRole(scene) : 1};
}

/// Expression on top of whatever else has shaped the sound; at 0.5 nothing changes.
void ShapeExpression(ud::Patch& patch, const Tempo& tempo, int place, const ExpressionPlan& plan, float position) {
    const float e = 2.f * position - 1.f;
    if (plan.marks == 0 || e == 0.f) return;
    float d[kControls] = {};
    for (int i = 0; i < kControls; ++i) d[i] = plan.Moves(i) ? WithinF(e, -1.f, 1.f) : 0.f;
    ShapeWith(patch, tempo, place, d, plan.role);
}

/// What Expression does at a place, as the window and the host write it: "Delay Time", "Feedback + Rate", or nothing.
std::wstring ExpressionNameOf(const ExpressionPlan& plan, int place) {
    std::wstring name;
    for (int i = 0; i < kControls; ++i) {
        if (!plan.Moves(i)) continue;
        if (!name.empty()) name += L" + ";
        name += MacroName(i, place, plan.role);
    }
    return name;
}

/// The host's text of Expression: "Delay Time 63%", or "63%" where it moves nothing.
void ExpressionText(const ExpressionPlan& plan, int place, double position, wchar_t* text, std::size_t room) {
    const std::wstring name = ExpressionNameOf(plan, place);
    const int percent = static_cast<int>(std::floor(100.0 * position + 0.5));
    if (name.empty()) {
        WideFormat(text, room, L"%d%%", percent);
    } else {
        WideFormat(text, room, L"%ls %d%%", name.c_str(), percent);
    }
}

/// The pace of a band's modulation when its SPEED is a note: one turn a note, in Hz; 0 when it is not.
float RateOf(const Tempo& tempo, int band, double bpm) {
    return tempo.speed[band] != 0 ? static_cast<float>(1000.0 / NoteMs(tempo.speed[band], bpm)) : 0.0f;
}

bool AnyNote(const Tempo& tempo) {
    for (int band = 0; band < ud::kBands; ++band) {
        if (tempo.time[band] != 0 || tempo.tap[band] != 0 || tempo.speed[band] != 0) {
            return true;
        }
    }
    return false;
}

/// The number a text begins with: digits, with one point among them. False: none.
bool ReadNumber(const char* text, double& value, const char*& after) {
    double number = 0.0, scale = 1.0;
    int digits = 0;
    bool after_point = false;
    const char* at = text;
    for (; (*at >= '0' && *at <= '9') || (*at == '.' && !after_point); ++at) {
        if (*at == '.') {
            after_point = true;
            continue;
        }
        ++digits;
        if (after_point) {
            scale *= 0.1;
            number += (*at - '0') * scale;
        } else {
            number = number * 10.0 + (*at - '0');
        }
    }
    after = at;
    value = number;
    return digits > 0;
}

/// Where a control is to stand for a text: its last word as ControlText writes it ("4.5", "L2.5", "C", "oFF", "63%"),
/// for a control that is assigned a value of its parameter (DELAY TIME: the percentage); with "%" - and for a
/// control assigned to nothing - how far along it is. False: the text says none of that.
bool ControlPositionOfText(const ud::ControlSetting& setting, const Steinberg_Vst_TChar* text, float& position) {
    int end = 0;
    while (end < 128 && text[end] != 0) {
        ++end;
    }
    while (end > 0 && text[end - 1] == u' ') {
        --end;
    }
    int start = end;
    while (start > 0 && text[start - 1] != u' ') {
        --start;
    }
    if (start == end || end - start > 30) {
        return false;
    }
    char word[32] = {};
    for (int at = start; at < end; ++at) {
        word[at - start] = static_cast<char>(text[at] < 128 ? text[at] : '?');
    }
    const bool assigned = !IsMacro(setting) && setting.target != ud::ControlTarget::Off;
    const Field field = FieldOf(setting.target);
    const bool pan = assigned && (field == Field::Pan || field == Field::DirectPan);
    if (pan && (word[0] == 'C' || word[0] == 'c') && word[1] == '\0') {
        position = PositionOf(setting, 0.0f);
        return true;
    }
    if (assigned && (field == Field::LowCut || field == Field::HighCut) && (word[0] == 'o' || word[0] == 'O')
        && (word[1] == 'f' || word[1] == 'F') && (word[2] == 'f' || word[2] == 'F') && word[3] == '\0') {
        position = PositionOf(setting, 0.0f);
        return true;
    }
    double sign = 1.0;
    const char* number = word;
    if (pan && (word[0] == 'L' || word[0] == 'l')) {
        sign = -1.0;
        ++number;
    } else if (pan && (word[0] == 'r' || word[0] == 'R')) {
        ++number;
    } else if (word[0] == '-' || word[0] == '+') {
        sign = word[0] == '-' ? -1.0 : 1.0;
        ++number;
    }
    double value = 0.0;
    const char* after = nullptr;
    if (!ReadNumber(number, value, after) || (*after != '\0' && !(*after == '%' && after[1] == '\0'))) {
        return false;
    }
    value *= sign;
    if (!assigned || (*after == '%' && field != Field::Time)) {
        position = WithinF(static_cast<float>(value / 100.0), 0.0f, 1.0f);
    } else {
        position = PositionOf(setting, static_cast<float>(value));
    }
    return true;
}


// ---- what a project keeps ------------------------------------------------------------------------------------------------
// "UDMT", a version, then numbers of 32 bits, low byte first:
//     8  the patch, by its number as displayed (11 is 0.1.1) - the number and not the place: the list may grow
//    12  a number no longer used (0)
//    16  the bypass (1: on)
//    20  LEVEL in tenths of a decibel (-35 is -3.5 dB)
// and from version 4 (0.4.0, the window that edits) on:
//    24  how many controls follow (8), each: where it stands (a float, 0..1), its parameter (ud::ControlTarget), its
//        band (1..8), and the values at its two ends (floats) - 20 bytes
//        then the bytes of one edited patch (376 now), and how many follow: each the patch's number and the patch
//        itself (PutPatch) - only the patches the window has changed, and the user patch that is chosen (so that the
//        project sounds the same where the user's bank holds something else, or nothing)
// and from version 5 (0.5.0, the user's patches) on:
//        the bytes of one name (100 now), and how many follow: each a user patch's number (1001 is U1) and its name,
//        48 characters of UTF-16 - of the user patches among the edited ones
// and from version 6 (0.6.0, the tempo) on:
//        each edited patch's record goes on with its tempo (PutTempo, 28 bytes: 404 a record now); after the names, how
//        many bytes the plug-in's own settings take (4 now), and they: Sync to host (1: on).
// Version 1 - 0.1.0 - wrote the first sixteen bytes and had no bypass; version 2 - 0.2.0 - the first twenty; version 3
// - 0.3.0 - twenty-four. A later version may add to these bytes, not change them: a reader takes what it knows of a
// record and steps over the rest.

constexpr std::uint32_t kStateVersion = 6;
constexpr int kHeadBytes = 24;
constexpr int kSecondVersionBytes = 20;
constexpr int kFirstVersionBytes = 16;
constexpr int kControlBytes = 20;
constexpr int kBandBytes = 8 + 9 * 4;
constexpr int kPatchBytes = ud::kBands * kBandBytes + 5 * 4;       // 372
constexpr int kEditedBytes = 4 + kPatchBytes;                       // the number in front (versions 4, 5) ...
constexpr int kTempoEditedBytes = kEditedBytes + kTempoBytes;       // ... and the tempo behind (from version 6)
constexpr int kNameBytes = 4 + 2 * kNameRoom;                       // a name
constexpr int kSettingsBytes = 4;
// From 0.3.1 the settings may end in "EX01", where Expression stands (a float) and the macros the user has given it (a
// bit each) - only when it is off its middle or has macros: a project without it is byte for byte what 0.3.0 wrote, and
// 0.3.0 steps over the record as over any it does not know. Until 0.8 the marks were the instance's, one set for every
// preset without a recipe of its own; from 0.8 each preset has its own (decision 24): "EP01" before EX01, how many presets
// follow and for each its number and marks (bits 16 up) - only those whose marks the user has set. EX01 has the marks of
// the preset that plays, for 0.7 and before. A project of theirs - EX01's marks, no EP01 - has them on every preset but
// the 25 that have some from the start, and is written back byte for byte while nothing else is marked.
constexpr int kExpressionBytes = 12;
constexpr int kMarksHeadBytes = 8, kMarksEntryBytes = 4;

// The active sound stays in the normal edit buffer. Only the opposite side is parked.
// Mix overrides never mutate a bank slot. Global gain and bypass are not part of A/B.
struct SoundSlot {
    int place = -1;
    int scene = 0;
    ud::Patch patch = ud::BlankPatch();
    Tempo tempo;
    bool sync = false;
    float position[kControls] = {};
    ud::ControlSetting control[kControls] = {};
};
// Afterhours is an editor bank, not a new range of the automatable program
// parameter. A performance is a draft, just like editing an existing sound.
// Never renumber the scene IDs: sessions also retain the actual voices and pins.
struct Performance {
    const wchar_t* title;
    const wchar_t* family;
    const wchar_t* start;
    const wchar_t* finish;
    const wchar_t* cue;
    int bpm, duration;
    float wet, dry, trim;
};
constexpr Performance kShows[] = {
    {L"Glass Orchard", L"CHORUS", L"Silk", L"Orchestra", L"Let a bright add9 chord ring. Sweep to B for eight moving voices.", 96, 1, 7.6f, 9.6f, -2},
    {L"Neon Hocket", L"PULSE", L"Left hand", L"Right hand", L"Play muted eighths. The accents trade places over a dotted pulse.", 116, 1, 8.6f, 9.6f, -2},
    {L"Velvet Eclipse", L"SPACE", L"Room", L"Cathedral", L"Hold a high note. Let the room open behind it over eight seconds.", 80, 2, 7.5f, 9.4f, -2},
    {L"Paper Planets", L"ORBIT", L"Scatter", L"Gravity", L"Try a single harmonic. The golden-ratio echoes converge in the centre.", 104, 1, 8.4f, 9.6f, -2},
    {L"Borrowed Wings", L"LEAD", L"Close lead", L"Wide flight", L"Play a legato line. Use Space to bring the two answering voices forward.", 90, 1, 8.5f, 9.8f, -2},
    {L"Slow Bloom", L"SWELL", L"Fade in", L"Disappear", L"Strike a chord and mute it. No dry attack: the last taps carry the melody.", 72, 2, 9.5f, 0, -2},
    {L"Prism Steps", L"RHYTHM", L"Straight", L"Triplets", L"Leave gaps in the riff. Straight and triplet voices share the same grid.", 110, 1, 8.7f, 9.7f, -2},
    {L"Oxide Halo", L"TAPE", L"New reel", L"Worn reel", L"Play sparse blues bends. Sweep to B for softer highs and wandering pitch.", 85, 2, 8.2f, 9.8f, -2},
    {L"Rain on Mercury", L"CLUSTER", L"Raindrops", L"Downpour", L"Short, high stabs work best. Try Randomize with Time locked.", 122, 1, 8.0f, 9.6f, -2},
    {L"Parallax", L"STEREO", L"West", L"East", L"Play one muted note and listen on headphones. Sweep to reverse the arc.", 125, 1, 8.8f, 9.3f, -2},
    {L"Zero Gravity", L"SPACE", L"Ice", L"Vapour", L"Volume swells into four paired delay lines. Raise Brightness for more air.", 76, 2, 8.3f, 8.7f, -2},
    {L"Last Train Home", L"FINALE", L"Platform", L"Horizon", L"Play a two-note motif. Sweep to B and let the last chord dissolve.", 100, 2, 8.2f, 9.6f, -2}
};
constexpr int kShowCount = static_cast<int>(sizeof(kShows) / sizeof(kShows[0]));

// Numbers below are musical panel units. Keep times fixed between pins on
// rhythmic patches: exchange accent weights instead of bending held notes.
void ScoreScene(SoundSlot& sound, int id, bool wide) {
    const auto& score = kShows[id - 1];
    auto& p = sound.patch;
    p = ud::BlankPatch();
    p.effect_level = score.wet;
    p.direct_level = score.dry;
    p.level_db = score.trim;
    sound.scene = id;
    sound.tempo = Tempo{};
    sound.tempo.bpm = static_cast<float>(score.bpm);
    const auto pick = [wide](float a, float b) { return wide ? b : a; };
    for (int i = 0; i < 8; ++i) {
        auto& v = p.band[i];
        v.on = true;
        const int side = (i & 1) ? 1 : -1;
        const int pair = i / 2;
        const float t = i / 7.f;
        const auto note = [&](int index) {
            sound.tempo.time[i] = static_cast<std::uint8_t>(index);
            return static_cast<float>(NoteMs(index, score.bpm));
        };
        v.low_cut = 2.2f + .2f * pair;
        v.high_cut = 2.5f + 1.7f * t;
        v.pan = side * (9.8f - .65f * pair);
        v.speed = 1.9f + .34f * ((i * 5) % 8);
        v.depth = .8f;
        switch (id) {
            case 1: {
                constexpr float ms[] = {10.9f, 14.3f, 19.7f, 23.9f, 29.3f, 35.1f, 43.7f, 52.3f};
                v.time_ms = ms[i];
                v.level = pick(8.1f - 1.12f * pair, 7.2f - .21f * pair);
                v.depth = pick(3.1f, 4.6f) - .37f * pair;
                v.pan = side * pick(5.6f + pair, 10.f - .48f * pair);
                v.feedback = pick(.1f, 1.6f) + .2f * pair;
                v.high_cut = 1.3f + .5f * pair;
                break;
            }
            case 2: {
                constexpr int beats[] = {13, 10, 11, 7, 13, 10, 11, 7};
                constexpr float accent[] = {8.8f, 5.8f, 7.9f, 6.6f, 4.7f, 6.8f, 5.6f, 4.1f};
                v.time_ms = note(beats[i]);
                if (i >= 4) v.connect = static_cast<std::uint8_t>(1 + ((i + 1) % 4));
                v.pan = side * pick(-9.f, 9.f);
                v.level = accent[wide ? i ^ 1 : i];
                v.feedback = i < 4 ? pick(2.6f, 4.3f) : 1.3f;
                v.depth = 0;
                v.high_cut += i < 4 ? 0.f : 2.f;
                break;
            }
            case 3: {
                constexpr float ms[] = {37, 53, 83, 113, 157, 223, 347, 463};
                v.time_ms = ms[i];
                v.tap = 43.f + 3.f * i;
                v.connect = i < 2 ? 0 : static_cast<std::uint8_t>(i - 1);
                v.pan = side * pick(5.1f + pair, 9.8f);
                v.level = pick(7.9f - pair, 6.5f - .22f * pair);
                v.feedback = pick(2.2f + .3f * pair, 6.6f - .38f * pair);
                v.depth = pick(.6f, 1.8f) + .11f * pair;
                v.high_cut = pick(2.8f, 4.8f) + .25f * i;
                break;
            }
            case 4: {
                v.time_ms = 674.f * std::pow(.618034f, 7.f - i);
                v.pan = side * pick(10.f - .4f * i, 10.f - 1.36f * i);
                v.level = pick(7.5f - 1.1f * t, 5.5f + 2.5f * t);
                v.feedback = pick(2.3f, 5.1f) + .6f * t;
                v.depth = pick(.7f, 2.1f);
                break;
            }
            case 5: {
                constexpr float ms[] = {15, 24, 77, 111, 284, 397, 490, 622};
                v.time_ms = ms[i];
                v.pan = side * pick(3.f + .4f * pair, 9.8f - .7f * pair);
                v.level = i < 2 ? pick(7.3f, 6.5f) : i < 4 ? 5.4f : pick(6.2f, 8.1f) - .68f * (i - 4);
                v.feedback = i < 4 ? .3f : pick(2.8f, 5.4f);
                v.depth = i < 2 ? pick(2.8f, 4.3f) : 1.1f;
                v.high_cut = 1.6f + .67f * i;
                break;
            }
            case 6: {
                constexpr float ms[] = {61, 102, 161, 207, 273, 358, 441, 537};
                v.time_ms = ms[i];
                v.level = pick(3.5f + 5.3f * t, 6.7f - 3.8f * t);
                v.pan = side * (2.f + 7.9f * t);
                v.feedback = pick(2.8f, 6.8f);
                v.depth = pick(1.1f, 2.7f);
                v.high_cut = pick(5.4f - 3.f * t, 5.5f + t);
                break;
            }
            case 7: {
                constexpr int beats[] = {13, 10, 11, 7, 15, 12, 9, 7};
                v.time_ms = note(beats[i]);
                v.tap = i == 7 ? 83.33333f : 100.f;
                v.level = ((i >= 4) == wide ? 8.6f : 4.1f) - .62f * (i % 4);
                v.pan = side * (i < 4 ? 8.9f : -9.7f);
                v.depth = 0;
                v.feedback = i % 4 == 0 ? 1.3f : 3.6f;
                break;
            }
            case 8: {
                constexpr float ms[] = {69, 97, 148, 219, 308, 315, 474, 630};
                v.time_ms = ms[i];
                v.level = i == 4 || i == 5 ? 8.5f : 5.6f - .1f * i;
                v.feedback = i == 4 || i == 5 ? pick(4.4f, 6.6f) : 1.5f;
                v.pan = side * pick(5.5f, 9.9f);
                v.speed = i == 1 || i == 6 ? 6.f : 1.8f + .2f * i;
                v.depth = pick(.6f, 2.9f) * (v.speed > 5 ? .44f : 1.f);
                v.high_cut = pick(2.1f, 6.4f);
                v.low_cut = pick(2.f, 4.8f);
                break;
            }
            case 9: {
                constexpr float ms[] = {29, 41, 47, 66, 227, 237, 251, 281};
                constexpr float pans[] = {-9, 3, 9, -4, 10, -10, -5, 6};
                v.time_ms = ms[i];
                v.pan = pans[i];
                v.level = i < 4 ? pick(7.4f, 6.1f) : pick(5.f, 7.3f);
                v.feedback = pick(1.3f, 5.7f);
                v.depth = pick(.8f, 2.4f);
                v.wave = ud::Wave::Triangle;
                break;
            }
            case 10: {
                v.time_ms = (i + 1) * 75.f;
                v.pan = (20.f * t - 10.f) * pick(1, -1);
                v.level = 8.5f - 2.8f * t;
                v.feedback = 0;
                v.depth = 0;
                v.high_cut = 1.f + 4.f * t;
                break;
            }
            case 11: {
                constexpr float loops[] = {773, 941, 1171, 1373};
                v.group_first = static_cast<std::uint8_t>(2 * pair + 1);
                v.group_last = static_cast<std::uint8_t>(2 * pair + 2);
                v.time_ms = loops[pair];
                v.tap = (i & 1) ? 36.f + 16.f * pair : 5.8f + 2.4f * pair;
                v.pan = side * (pair % 2 ? -9.6f : 9.6f);
                v.level = pick(7.4f - .21f * pair, 6.7f - .24f * pair);
                v.feedback = pick(3.5f, 7.3f) - .25f * pair;
                v.high_cut = pick(1.7f, 5.5f);
                v.depth = pick(.6f, 2.8f);
                v.speed = 1.6f + .3f * i;
                break;
            }
            case 12: {
                constexpr float ms[] = {19, 31, 150, 300, 450, 600, 217, 367};
                constexpr float dry[] = {6.5f, 6.5f, 8.4f, 6.3f, 7.9f, 6.7f, 3.4f, 3.2f};
                constexpr float horizon[] = {5.7f, 5.8f, 6.4f, 6.7f, 6.8f, 6.5f, 6.3f, 6.1f};
                v.time_ms = i >= 2 && i < 6 ? note(i == 2 ? 13 : i == 3 ? 10 : i == 4 ? 11 : 7) : ms[i];
                v.connect = i < 6 ? 0 : static_cast<std::uint8_t>(i - 2);
                v.level = pick(dry[i], horizon[i]);
                v.feedback = i < 2 ? 0.f : pick(2.5f, i < 6 ? 5.6f : 6.3f);
                v.depth = i < 2 ? 3.9f : pick(.3f, 2.2f);
                v.high_cut = pick(2.7f, 4.7f);
                break;
            }
        }
    }
}

struct MixHold {
    enum : unsigned { Effect = 1, Direct = 2, Pan = 4, Level = 8, Bpm = 16, Sync = 32, Send = 64,
                      Pair = Effect | Direct, All = 127 };
    unsigned mask = 0;
    float effect = 0, direct = 0, pan = 0, level = 0, bpm = 120;
    bool sync = false;
    static unsigned Bit(Field field) {
        switch (field) {
            case Field::EffectLevel: return Effect;
            case Field::DirectLevel: return Direct;
            case Field::DirectPan: return Pan;
            case Field::PatchLevel: return Level;
            default: return 0;
        }
    }
    void Apply(ud::Patch& patch) const {
        if (mask & Effect) patch.effect_level = effect;
        if (mask & Direct) patch.direct_level = direct;
        if (mask & Send) patch.direct_level = 0;
        if (mask & Pan) patch.direct_pan = pan;
        if (mask & Level) patch.level_db = level;
    }
    bool Same(const MixHold& other) const {
        return mask == other.mask && effect == other.effect && direct == other.direct && pan == other.pan
            && level == other.level && bpm == other.bpm && sync == other.sync;
    }
};
// Morph lives in the project, not the factory/user bank. Two independent pins:
// writing the in-between sound does not move either endpoint or the Compare slot.
// A sweep's length (MorphMemory::duration): 0, 1, 2 - 0.5, 2 and 8 s; 3 to 6 - 1, 2, 4 and 8 bars (0.7) of the host's
// tempo, or the preset's without Host sync. MR01 keeps 0..2 (0.6 refuses more); bars are kept in MS01, and MR01 then
// holds the nearest in seconds - at 120 BPM.
constexpr unsigned kMorphDurations = 7;
constexpr unsigned kMorphFirstBars = 3;
constexpr unsigned MorphSecondsKept(unsigned duration) {
    constexpr unsigned kNearest[kMorphDurations] = {0, 1, 2, 1, 1, 2, 2};     // 1 bar 2 s, 2 bars 4 s, 4 bars 8 s, 8 bars 16 s
    return duration < kMorphDurations ? kNearest[duration] : 1;
}
constexpr int MorphBars(unsigned duration) { return duration >= kMorphFirstBars && duration < kMorphDurations ? 1 << (duration - kMorphFirstBars) : 0; }
// The tips of Morph's bar (UI-04): what it costs is the author's words (0.7); its menu says what moves it.
constexpr const wchar_t* kMorphBarTip = L"Drag to blend A and B: the host's Morph parameter, like its knob - no step of Undo. Right-click: what moves Morph.\n"
                                        L"While Morph moves, this instance uses about twice the CPU. Standing still, it costs nothing.";
constexpr const wchar_t* kMorphNoEndsTip = L"Capture a sound on each side first, or use both snapshots from Compare A/B. Right-click: what moves Morph.";
// While Expression moves it: what is not heard, and where to switch that.
constexpr const wchar_t* kMorphByExpressionNote = L"Expression moves Morph; the mod wheel and Morph's lane rest. Right-click: what moves Morph.";

struct MorphMemory {
    SoundSlot pin[2];
    float position = 0;
    unsigned switches = 1, duration = 1;
    bool Used() const { return pin[0].place >= 0 || pin[1].place >= 0 || switches != 1 || duration != 1; }
    bool Ready() const { return pin[0].place >= 0 && pin[1].place >= 0; }
};
struct CompareState {
    SoundSlot other;
    MixHold hold;
    bool side_b = false;
    MorphMemory morph;
    std::wstring other_name;                        // the other side's user patch's name when not the bank's (3.10): the window's
};
struct EditPoint {
    SoundSlot current;
    CompareState compare;
    int output = kLevelZeroStep;
    bool bypass = false;
    bool expression_morph = false;                  // Expression moves Morph (0.7)
    bool mod_wheel = true;                          // CC1 moves Morph (0.8, decision 23)
    float expression = 0.5f;                        // where Expression stood: for the switch's own step (EX-01)
    std::uint16_t marks = 0;                        // the marks EXP the user has set in the current preset (0.8, decision 24)
    std::wstring name;                              // the current user patch's name when not the bank's (3.10)
};
struct EditStep {
    bool background = false, navigation = false;
    bool pedal = false;                             // the step put Expression in its middle (Save as): Undo gives its place back
    EditPoint before, after;
    std::wstring title;
};
bool SameMapping(const ud::ControlSetting& a, const ud::ControlSetting& b) {
    return a.target == b.target && a.band == b.band && a.minimum == b.minimum && a.maximum == b.maximum;
}
bool SameSound(const SoundSlot& a, const SoundSlot& b) {
    if (a.scene != b.scene || a.place != b.place || a.sync != b.sync || !SamePatch(a.patch, b.patch) || !SameTempo(a.tempo, b.tempo)) return false;
    for (int i = 0; i < kControls; ++i) {
        if (a.position[i] != b.position[i] || !SameMapping(a.control[i], b.control[i])) return false;
    }
    return true;
}
bool SameMorph(const MorphMemory& a, const MorphMemory& b) {
    return a.position == b.position && a.switches == b.switches && a.duration == b.duration
        && SameSound(a.pin[0], b.pin[0]) && SameSound(a.pin[1], b.pin[1]);
}

/// The sound between a morph's two ends at `fraction` (0: A, 1: B): the patch, its tempo and the demo it belongs to.
/// What cannot be mixed - routing, groups, sync, waveforms, values that are notes - comes whole from one end, which
/// the switches choose (at the start, the middle or the end): never an invalid hybrid signal path. The same rule for
/// the window and the audio thread. The controls are not part of it (0.7): they keep their own host lanes.
struct MorphSound {
    ud::Patch patch = ud::BlankPatch();
    Tempo tempo;
    int scene = 0;
    int place = -1;                                 // the place of the end the notes come from
};
MorphSound BlendMorph(const MorphMemory& m, float fraction) {
    const float t = WithinF(fraction, 0.f, 1.f);
    const bool right = m.switches == 0 ? t > 0.f : m.switches == 1 ? t >= .5f : t >= 1.f;
    const auto& a = m.pin[0];
    const auto& b = m.pin[1];
    MorphSound out;
    out.patch = right ? b.patch : a.patch;
    out.tempo = right ? b.tempo : a.tempo;
    out.scene = right ? b.scene : a.scene;
    out.place = right ? b.place : a.place;
    if (t > 0.f && t < 1.f) {
        const auto mix = [t](float x, float y) { return x + (y - x) * t; };
        auto& patch = out.patch;
        patch.effect_level = mix(a.patch.effect_level, b.patch.effect_level);
        patch.direct_level = mix(a.patch.direct_level, b.patch.direct_level);
        patch.direct_pan = mix(a.patch.direct_pan, b.patch.direct_pan);
        patch.level_db = ud::LevelInRange(mix(a.patch.level_db, b.patch.level_db));
        out.tempo.bpm = mix(a.tempo.bpm, b.tempo.bpm);
        for (int i = 0; i < ud::kBands; ++i) {
            auto& band = patch.band[i];
            const auto& x = a.patch.band[i];
            const auto& y = b.patch.band[i];
            if (x.group_first == y.group_first && x.group_last == y.group_last) {
                if (!a.tempo.time[i] && !b.tempo.time[i]) {
                    // Equal relative movement per octave for very different delays.
                    band.time_ms = x.time_ms == y.time_ms ? x.time_ms : std::exp2(mix(std::log2(x.time_ms), std::log2(y.time_ms)));
                    if (ud::GroupHead(patch, i) == i) band.time_ms = WithinF(band.time_ms, ud::scale::kMinTimeMs, LongestTimeMs(patch, i));
                }
                band.low_cut = mix(x.low_cut, y.low_cut);
                band.high_cut = mix(x.high_cut, y.high_cut);
                band.feedback = mix(x.feedback, y.feedback);
            }
            if (!a.tempo.tap[i] && !b.tempo.tap[i]) band.tap = mix(x.tap, y.tap);
            if (x.sync == y.sync && !a.tempo.speed[i] && !b.tempo.speed[i]) band.speed = mix(x.speed, y.speed);
            band.depth = mix(x.depth, y.depth);
            band.pan = mix(x.pan, y.pan);
            band.level = mix(x.level, y.level);
        }
    }
    return out;
}
// Optional, tagged extension of v6's length-prefixed settings. Old readers skip it.
constexpr int kCompareBytes = 44 + kPatchBytes + kTempoBytes + kControls * kControlBytes;

/// What a project keeps of the plug-in.
struct Kept {
    CompareState compare;
    int scene = 0;
    int place = 0;
    bool bypassed = false;
    int level_step = kLevelZeroStep;
    float position[kControls] = {};
    ud::ControlSetting control[kControls] = {};
    std::vector<int> edited_places;                 // in the list's order ...
    std::vector<ud::Patch> edited_patches;          // ... and what each of them is now
    std::vector<Tempo> edited_tempos;               // ... and its tempo
    std::vector<int> named_places;                  // user patches among them ...
    std::vector<std::wstring> names;                // ... and their names
    bool sync = false;                              // Sync to host
    float expression = 0.5f;                        // where Expression stands (0.3.1) ...
    std::uint16_t expression_marks[kPlaces] = {};   // ... and the marks EXP the user has set, by preset (MarksOf)
    bool expression_morph = false;                  // 0.7: Expression moves Morph instead (bit 8 of EX01's macros)
};
constexpr unsigned kExpressionMorphBit = 1u << 8;   // 0.6 reads bits 0..7 only: Expression has its macros back there

/// 0.7's and before one set of marks for every preset but the 25: whether `marks` are such a set, and which.
bool OneSetOfMarks(const std::uint16_t* marks, unsigned& set) {
    set = 0;
    for (int place = 0; place < kPlaces; ++place) {
        if (IsUser(place) || ExpressionDefaultOf(NumberOf(place)) == nullptr) {
            set = marks[place];
            break;
        }
    }
    for (int place = 0; place < kPlaces; ++place) {
        const bool from_the_start = !IsUser(place) && ExpressionDefaultOf(NumberOf(place)) != nullptr;
        if (marks[place] != (from_the_start ? 0u : set)) {
            return false;
        }
    }
    set &= kMarksOwn - 1u;
    return true;
}

void PutNumber(unsigned char* to, std::uint32_t value) {
    for (int byte = 0; byte < 4; ++byte) {
        to[byte] = static_cast<unsigned char>(value >> (8 * byte));
    }
}

std::uint32_t TakeNumber(const unsigned char* from) {
    return from[0] | (from[1] << 8) | (from[2] << 16) | (static_cast<std::uint32_t>(from[3]) << 24);
}

void PutFloat(unsigned char* to, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    PutNumber(to, bits);
}

float TakeFloat(const unsigned char* from) {
    const std::uint32_t bits = TakeNumber(from);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

/// A patch as bytes: for each band its eight switches and choices, a byte each, and its nine knobs as floats; then
/// EFFECT LEVEL, DIRECT LEVEL, DIRECT PAN, the dry sound's way and LEVEL.
void PutPatch(unsigned char* to, const ud::Patch& patch) {
    for (int band = 0; band < ud::kBands; ++band) {
        const ud::BandParams& params = patch.band[band];
        unsigned char* at = to + band * kBandBytes;
        at[0] = params.on ? 1 : 0;
        at[1] = params.input_on ? 1 : 0;
        at[2] = params.connect;
        at[3] = params.phase_reverse ? 1 : 0;
        at[4] = params.group_first;
        at[5] = params.group_last;
        at[6] = params.sync;
        at[7] = static_cast<unsigned char>(params.wave);
        const float knobs[9] = {params.time_ms, params.low_cut, params.high_cut, params.feedback, params.tap,
                                params.speed, params.depth, params.pan, params.level};
        for (int knob = 0; knob < 9; ++knob) {
            PutFloat(at + 8 + 4 * knob, knobs[knob]);
        }
    }
    unsigned char* at = to + ud::kBands * kBandBytes;
    PutFloat(at, patch.effect_level);
    PutFloat(at + 4, patch.direct_level);
    PutFloat(at + 8, patch.direct_pan);
    PutNumber(at + 12, patch.dry_way == ud::DryWay::Analogue ? 0u : 1u);
    PutFloat(at + 16, patch.level_db);
}

ud::Patch TakePatch(const unsigned char* from, int place = -1) {
    ud::Patch patch = ud::BlankPatch();
    for (int band = 0; band < ud::kBands; ++band) {
        ud::BandParams& params = patch.band[band];
        const unsigned char* at = from + band * kBandBytes;
        params.on = at[0] != 0;
        params.input_on = at[1] != 0;
        params.connect = at[2];
        params.phase_reverse = at[3] != 0;
        params.group_first = at[4];
        params.group_last = at[5];
        params.sync = at[6];
        params.wave = static_cast<ud::Wave>(at[7] < 4 ? at[7] : 0);
        float* knobs[9] = {&params.time_ms, &params.low_cut, &params.high_cut, &params.feedback, &params.tap,
                           &params.speed, &params.depth, &params.pan, &params.level};
        for (int knob = 0; knob < 9; ++knob) {
            *knobs[knob] = TakeFloat(at + 8 + 4 * knob);
        }
    }
    const unsigned char* at = from + ud::kBands * kBandBytes;
    patch.effect_level = TakeFloat(at);
    patch.direct_level = TakeFloat(at + 4);
    patch.direct_pan = TakeFloat(at + 8);
    patch.dry_way = TakeNumber(at + 12) == 0 ? ud::DryWay::Analogue : ud::DryWay::Engine;
    patch.level_db = TakeFloat(at + 16);
    auto clean = Sane(patch);
    // Some factory readings (e.g. Reverb 1's 697 ms) round up at the delay limit.
    // Keep the identical factory reading on recall. The DSP still bounds its delay line.
    if (place >= 0 && place < kFactoryPlaces) {
        const auto& factory = FactoryPatch(place);
        for (int i = 0; i < ud::kBands; ++i) {
            const float nominal = factory.band[i].time_ms;
            if (patch.band[i].time_ms == nominal && nominal > clean.band[i].time_ms &&
                nominal - clean.band[i].time_ms <= 0.5f && ud::GroupHead(clean, i) == ud::GroupHead(factory, i) &&
                ud::GroupEnd(clean, i) == ud::GroupEnd(factory, i)) {
                clean.band[i].time_ms = nominal;
            }
        }
    }
    return clean;
}

/// A patch's tempo as bytes: the tempo (a float), then for each band its TIME's note, then the TAPs', the SPEEDs' - a
/// byte each, 0 where the value is a number.
void PutTempo(unsigned char* to, const Tempo& tempo) {
    PutFloat(to, tempo.bpm);
    for (int band = 0; band < ud::kBands; ++band) {
        to[4 + band] = tempo.time[band];
        to[4 + ud::kBands + band] = tempo.tap[band];
        to[4 + 2 * ud::kBands + band] = tempo.speed[band];
    }
}

Tempo TakeTempo(const unsigned char* from) {
    Tempo tempo;
    tempo.bpm = TakeFloat(from);
    for (int band = 0; band < ud::kBands; ++band) {
        tempo.time[band] = from[4 + band];
        tempo.tap[band] = from[4 + ud::kBands + band];
        tempo.speed[band] = from[4 + 2 * ud::kBands + band];
    }
    return SaneTempo(tempo);
}

void PutCompare(unsigned char* bytes, const CompareState& compare) {
    const auto& hold = compare.hold;
    const auto& other = compare.other;
    std::memcpy(bytes, "AB01", 4);
    PutNumber(bytes + 4, compare.side_b ? 1 : 0);
    PutNumber(bytes + 8, hold.mask);
    PutFloat(bytes + 12, hold.effect);
    PutFloat(bytes + 16, hold.direct);
    PutFloat(bytes + 20, hold.pan);
    PutFloat(bytes + 24, hold.level);
    PutFloat(bytes + 28, hold.bpm);
    PutNumber(bytes + 32, hold.sync ? 1 : 0);
    if (other.place < 0) return;
    PutNumber(bytes + 36, NumberOf(other.place));
    PutNumber(bytes + 40, other.sync ? 1 : 0);
    PutPatch(bytes + 44, other.patch);
    PutTempo(bytes + 44 + kPatchBytes, other.tempo);
    auto* at = bytes + 44 + kPatchBytes + kTempoBytes;
    for (int i = 0; i < kControls; ++i, at += kControlBytes) {
        const auto& mapping = other.control[i];
        PutFloat(at, other.position[i]);
        PutNumber(at + 4, static_cast<unsigned>(mapping.target));
        PutNumber(at + 8, mapping.band);
        PutFloat(at + 12, mapping.minimum);
        PutFloat(at + 16, mapping.maximum);
    }
}

bool TakeCompare(const unsigned char* bytes, CompareState& compare) {
    CompareState next;
    auto& hold = next.hold;
    auto& other = next.other;
    if (TakeNumber(bytes + 4) > 1 || TakeNumber(bytes + 8) > MixHold::All ||
        TakeNumber(bytes + 32) > 1 || TakeNumber(bytes + 40) > 1) return false;
    next.side_b = TakeNumber(bytes + 4) != 0;
    hold.mask = TakeNumber(bytes + 8);
    hold.effect = TakeFloat(bytes + 12);
    hold.direct = TakeFloat(bytes + 16);
    hold.pan = TakeFloat(bytes + 20);
    hold.level = TakeFloat(bytes + 24);
    hold.bpm = TakeFloat(bytes + 28);
    hold.sync = TakeNumber(bytes + 32) != 0;
    if (!(hold.effect >= 0 && hold.effect <= 10 && hold.direct >= 0 && hold.direct <= 10 &&
          hold.pan >= -10 && hold.pan <= 10 && hold.level >= ud::kLevelLowestDb && hold.level <= ud::kLevelHighestDb &&
          hold.bpm >= kTempoLeast && hold.bpm <= kTempoMost)) return false;
    const auto number = TakeNumber(bytes + 36);
    if (number) {
        other.place = PlaceOfNumber(static_cast<int>(number));
        if (other.place < 0) return false;
        other.sync = TakeNumber(bytes + 40) != 0;
        other.patch = TakePatch(bytes + 44, other.place);
        other.tempo = TakeTempo(bytes + 44 + kPatchBytes);
        const auto* at = bytes + 44 + kPatchBytes + kTempoBytes;
        for (int i = 0; i < kControls; ++i, at += kControlBytes) {
            auto& mapping = other.control[i];
            other.position[i] = TakeFloat(at);
            const auto target = TakeNumber(at + 4), band = TakeNumber(at + 8);
            if (!(other.position[i] >= 0 && other.position[i] <= 1) || !KnownTarget(target, i)
                || band < 1 || band > ud::kBands) return false;
            mapping.target = static_cast<ud::ControlTarget>(target);
            mapping.band = static_cast<std::uint8_t>(band);
            mapping.minimum = TakeFloat(at + 12);
            mapping.maximum = TakeFloat(at + 16);
            float least, most;
            FullRange(FieldOf(mapping.target), least, most);
            if (!(mapping.minimum >= least && mapping.minimum <= most && mapping.maximum >= least && mapping.maximum <= most)) return false;
        }
    } else if (next.side_b) {
        return false;
    }
    compare = next;
    return true;
}

// The first record is always AB01. Older v6 readers already skip unknown trailing bytes.
constexpr int kMorphBytes = 16 + 2 * kCompareBytes;
constexpr int kBarsBytes = 8;                       // MS01: the sweep's length when it is in bars (0.7)
static_assert(kSettingsBytes + kCompareBytes + kMorphBytes + 8 + kBarsBytes + kMarksHeadBytes + kPlaces * kMarksEntryBytes + 12 <= 4096,
              "settings bound");
void PutMorph(unsigned char* at, const MorphMemory& m) {
    std::memcpy(at, "MR01", 4);
    PutFloat(at + 4, m.position);
    PutNumber(at + 8, m.switches);
    PutNumber(at + 12, MorphSecondsKept(m.duration));
    for (int i = 0; i < 2; ++i) {
        CompareState temp;
        temp.other = m.pin[i];
        PutCompare(at + 16 + i * kCompareBytes, temp);
    }
}
bool TakeMorph(const unsigned char* at, MorphMemory& m) {
    m.position = TakeFloat(at + 4);
    m.switches = TakeNumber(at + 8);
    m.duration = TakeNumber(at + 12);
    if (!(m.position >= 0 && m.position <= 1) || m.switches > 2 || m.duration > 2) return false;
    for (int i = 0; i < 2; ++i) {
        const auto* record = at + 16 + i * kCompareBytes;
        CompareState temp;
        if (std::memcmp(record, "AB01", 4) || !TakeCompare(record, temp)) return false;
        m.pin[i] = temp.other;
    }
    return true;
}

bool WriteState(Steinberg_IBStream* stream, const Kept& kept) {
    const auto& m = kept.compare.morph;
    const bool bars = MorphBars(m.duration) > 0;     // MS01 follows SC01, which is then always there (0.6 reads it at its place)
    const bool scenes = kept.scene || kept.compare.other.scene || m.pin[0].scene || m.pin[1].scene || bars;
    const bool morph = m.Used() || scenes;
    const bool extended = morph || kept.compare.other.place >= 0 || kept.compare.hold.mask;
    unsigned old_marks = 0;                         // EX01's: what 0.7 and before know of the marks
    const bool one_set = OneSetOfMarks(kept.expression_marks, old_marks);
    int marked = 0;
    if (!one_set) {
        for (const std::uint16_t marks : kept.expression_marks) marked += marks != 0 ? 1 : 0;
        old_marks = MarksOf(kept.place, kept.scene, kept.expression_marks[kept.place]);
    }
    const bool expression = kept.expression != 0.5f || old_marks != 0 || marked > 0 || kept.expression_morph;
    const int marks_bytes = marked > 0 ? kMarksHeadBytes + marked * kMarksEntryBytes : 0;
    const int settings = kSettingsBytes + (extended ? kCompareBytes : 0) + (morph ? kMorphBytes : 0) + (scenes ? 8 : 0)
        + (bars ? kBarsBytes : 0) + marks_bytes + (expression ? kExpressionBytes : 0);
    const std::size_t edited = kept.edited_places.size(), named = kept.named_places.size();
    std::vector<unsigned char> bytes(kHeadBytes + 4 + kControls * kControlBytes + 8 + edited * kTempoEditedBytes + 8 + named * kNameBytes
                                         + 4 + settings, 0);
    std::memcpy(bytes.data(), "UDMT", 4);
    PutNumber(bytes.data() + 4, kStateVersion);
    PutNumber(bytes.data() + 8, static_cast<std::uint32_t>(NumberOf(kept.place)));
    PutNumber(bytes.data() + 12, 0u);
    PutNumber(bytes.data() + 16, kept.bypassed ? 1u : 0u);
    PutNumber(bytes.data() + 20, static_cast<std::uint32_t>(static_cast<std::int32_t>(DbOfLevelStep(kept.level_step) * 10.0f + (kept.level_step >= kLevelZeroStep ? 0.5f : -0.5f))));
    unsigned char* at = bytes.data() + kHeadBytes;
    PutNumber(at, kControls);
    at += 4;
    for (int control = 0; control < kControls; ++control, at += kControlBytes) {
        PutFloat(at, kept.position[control]);
        PutNumber(at + 4, static_cast<std::uint32_t>(kept.control[control].target));
        PutNumber(at + 8, kept.control[control].band);
        PutFloat(at + 12, kept.control[control].minimum);
        PutFloat(at + 16, kept.control[control].maximum);
    }
    PutNumber(at, kTempoEditedBytes);
    PutNumber(at + 4, static_cast<std::uint32_t>(edited));
    at += 8;
    for (std::size_t index = 0; index < edited; ++index, at += kTempoEditedBytes) {
        PutNumber(at, static_cast<std::uint32_t>(NumberOf(kept.edited_places[index])));
        PutPatch(at + 4, kept.edited_patches[index]);
        PutTempo(at + 4 + kPatchBytes, index < kept.edited_tempos.size() ? kept.edited_tempos[index] : Tempo{});
    }
    PutNumber(at, kNameBytes);
    PutNumber(at + 4, static_cast<std::uint32_t>(named));
    at += 8;
    for (std::size_t index = 0; index < named; ++index, at += kNameBytes) {
        PutNumber(at, static_cast<std::uint32_t>(NumberOf(kept.named_places[index])));
        const std::wstring& name = kept.names[index];
        for (int sign = 0; sign < kNameRoom - 1 && sign < static_cast<int>(name.size()); ++sign) {
            at[4 + 2 * sign] = static_cast<unsigned char>(name[sign] & 0xFF);
            at[5 + 2 * sign] = static_cast<unsigned char>((name[sign] >> 8) & 0xFF);
        }
    }
    PutNumber(at, settings);
    PutNumber(at + 4, kept.sync ? 1u : 0u);
    if (extended) PutCompare(at + 8, kept.compare);
    if (morph) PutMorph(at + 8 + kCompareBytes, kept.compare.morph);
    if (scenes) {
        auto* ids = at + 8 + kCompareBytes + kMorphBytes;
        std::memcpy(ids, "SC01", 4);
        ids[4] = static_cast<unsigned char>(kept.scene);
        ids[5] = static_cast<unsigned char>(kept.compare.other.scene);
        ids[6] = static_cast<unsigned char>(m.pin[0].scene);
        ids[7] = static_cast<unsigned char>(m.pin[1].scene);
    }
    if (bars) {
        auto* record = at + 8 + kCompareBytes + kMorphBytes + 8;
        std::memcpy(record, "MS01", 4);
        PutNumber(record + 4, m.duration);
    }
    if (marked > 0) {                               // right before EX01, which is then always there
        unsigned char* record = at + 4 + settings - kExpressionBytes - marks_bytes;
        std::memcpy(record, "EP01", 4);
        PutNumber(record + 4, static_cast<std::uint32_t>(marked));
        record += kMarksHeadBytes;
        for (int place = 0; place < kPlaces; ++place) {
            if (kept.expression_marks[place] == 0) continue;
            PutNumber(record, static_cast<std::uint32_t>(NumberOf(place)) | (kept.expression_marks[place] & (kMarksOwn - 1u)) << 16);
            record += kMarksEntryBytes;
        }
    }
    if (expression) {                               // always the last record of the settings
        unsigned char* record = at + 4 + settings - kExpressionBytes;
        std::memcpy(record, "EX01", 4);
        PutFloat(record + 4, kept.expression);
        PutNumber(record + 8, old_marks | (kept.expression_morph ? kExpressionMorphBit : 0u));
    }
    const Steinberg_int32 size = static_cast<Steinberg_int32>(bytes.size());
    Steinberg_int32 written = 0;
    return stream->lpVtbl->write(stream, bytes.data(), size, &written) == Steinberg_kResultOk && written == size;
}

/// Reads `count` bytes; false when the stream has fewer.
bool ReadBytes(Steinberg_IBStream* stream, unsigned char* to, int count) {
    Steinberg_int32 got = 0;
    return count == 0 || (stream->lpVtbl->read(stream, to, count, &got) == Steinberg_kResultOk && got == count);
}

/// What follows the first twenty-four bytes from version 4 on. False when it is cut short or makes no sense: then none
/// of it is taken.
bool ReadEdits(Steinberg_IBStream* stream, Kept& kept) {
    unsigned char number[8] = {};
    if (!ReadBytes(stream, number, 4)) {
        return false;
    }
    const std::uint32_t controls = TakeNumber(number);
    if (controls > 64) {
        return false;
    }
    Kept read = kept;
    for (std::uint32_t control = 0; control < controls; ++control) {
        unsigned char bytes[kControlBytes] = {};
        if (!ReadBytes(stream, bytes, kControlBytes)) {
            return false;
        }
        if (control >= static_cast<std::uint32_t>(kControls)) {
            continue;                               // a later version's: not known here
        }
        const float position = TakeFloat(bytes);
        const std::uint32_t target = TakeNumber(bytes + 4);
        read.position[control] = position == position ? WithinF(position, 0.0f, 1.0f) : 0.0f;
        ud::ControlSetting setting;
        setting.target = KnownTarget(target, control) ? static_cast<ud::ControlTarget>(target)
                                                                                                 : ud::ControlTarget::Off;
        setting.band = static_cast<std::uint8_t>(Within(static_cast<int>(TakeNumber(bytes + 8) & 0xFF), 1, ud::kBands));
        const float minimum = TakeFloat(bytes + 12), maximum = TakeFloat(bytes + 16);
        float least = 0.0f, most = 10.0f;
        FullRange(FieldOf(setting.target), least, most);
        setting.minimum = minimum == minimum ? WithinF(minimum, least, most) : least;
        setting.maximum = maximum == maximum ? WithinF(maximum, least, most) : most;
        read.control[control] = setting;
    }
    if (!ReadBytes(stream, number, 8)) {
        return false;
    }
    const std::uint32_t record = TakeNumber(number), count = TakeNumber(number + 4);
    if (record < static_cast<std::uint32_t>(kEditedBytes) || record > 65536 || count > static_cast<std::uint32_t>(kPlaces)) {
        return false;
    }
    std::vector<unsigned char> bytes(record);
    for (std::uint32_t index = 0; index < count; ++index) {
        if (!ReadBytes(stream, bytes.data(), static_cast<int>(record))) {
            return false;
        }
        const int place = PlaceOfNumber(static_cast<int>(TakeNumber(bytes.data())));
        if (place < 0) {
            continue;                               // a patch this list does not have
        }
        read.edited_places.push_back(place);
        read.edited_patches.push_back(TakePatch(bytes.data() + 4, place));
        read.edited_tempos.push_back(record >= static_cast<std::uint32_t>(kTempoEditedBytes) ? TakeTempo(bytes.data() + 4 + kPatchBytes) : Tempo{});
    }
    kept = read;
    return true;
}

/// A name of UTF-16 as bytes, low byte first, up to its zero.
std::wstring TakeName(const unsigned char* from, int room) {
    std::wstring name;
    for (int sign = 0; sign < room; ++sign) {
        const wchar_t letter = static_cast<wchar_t>(from[2 * sign] | (from[2 * sign + 1] << 8));
        if (letter == 0) {
            break;
        }
        name.push_back(letter < 32 ? L' ' : letter);
    }
    return name;
}

/// What follows the edited patches from version 5 on: the user patches' names. False when it is cut short or makes no
/// sense: then none of it is taken.
bool ReadNames(Steinberg_IBStream* stream, Kept& kept) {
    unsigned char number[8] = {};
    if (!ReadBytes(stream, number, 8)) {
        return false;
    }
    const std::uint32_t record = TakeNumber(number), count = TakeNumber(number + 4);
    if (record < 4 || record > 65536 || count > static_cast<std::uint32_t>(kPlaces)) {
        return false;
    }
    std::vector<unsigned char> bytes(record);
    Kept read = kept;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (!ReadBytes(stream, bytes.data(), static_cast<int>(record))) {
            return false;
        }
        const int place = PlaceOfNumber(static_cast<int>(TakeNumber(bytes.data())));
        if (place < 0 || !IsUser(place)) {
            continue;
        }
        const int room = static_cast<int>((record - 4) / 2) < kNameRoom - 1 ? static_cast<int>((record - 4) / 2) : kNameRoom - 1;
        read.named_places.push_back(place);
        read.names.push_back(TakeName(bytes.data() + 4, room));
    }
    kept = read;
    return true;
}

/// The marks EXP by preset (EP01, 0.8) from the settings `rest`: the record behind those this version writes before it.
/// False: none, `marks` untouched.
bool TakeMarks(const std::vector<unsigned char>& rest, std::uint16_t* marks) {
    const auto is = [&](std::size_t at, const char* name) { return rest.size() >= at + 4 && std::memcmp(rest.data() + at, name, 4) == 0; };
    std::size_t at = is(0, "AB01") ? kCompareBytes : 0;
    if (at != 0 && is(at, "MR01")) at += kMorphBytes;
    if (is(at, "SC01")) at += 8;
    if (is(at, "MS01")) at += kBarsBytes;
    if (!is(at, "EP01") || rest.size() < at + kMarksHeadBytes) {
        return false;
    }
    const std::uint32_t count = TakeNumber(rest.data() + at + 4);
    if (count > static_cast<std::uint32_t>(kPlaces) || rest.size() < at + kMarksHeadBytes + count * kMarksEntryBytes) {
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        const std::uint32_t entry = TakeNumber(rest.data() + at + kMarksHeadBytes + index * kMarksEntryBytes);
        const int place = PlaceOfNumber(static_cast<int>(entry & 0xFFFFu));
        if (place >= 0) marks[place] = static_cast<std::uint16_t>(kMarksOwn | (entry >> 16 & (kMarksOwn - 1u)));
    }
    return true;
}

/// False, and `kept` untouched, when the stream holds something else or a patch the list does not have. Of a version 4
/// state that is cut short after its first twenty-four bytes, those are taken.
bool ReadState(Steinberg_IBStream* stream, Kept& kept) {
    unsigned char bytes[kHeadBytes] = {};           // what an earlier version does not have stays 0: no bypass, 0 dB
    if (!ReadBytes(stream, bytes, kFirstVersionBytes)) {
        return false;
    }
    const std::uint32_t version = TakeNumber(bytes + 4);
    if (std::memcmp(bytes, "UDMT", 4) != 0 || version < 1) {
        return false;
    }
    if (version >= 2) {                             // the bypass follows, and from version 3 on LEVEL
        const int more = (version >= 3 ? kHeadBytes : kSecondVersionBytes) - kFirstVersionBytes;
        if (!ReadBytes(stream, bytes + kFirstVersionBytes, more)) {
            return false;
        }
    }
    const int found = PlaceOfNumber(static_cast<int>(TakeNumber(bytes + 8)));
    if (found < 0) {
        return false;
    }
    Kept read;
    read.place = found;
    read.bypassed = TakeNumber(bytes + 16) != 0;
    read.level_step = LevelStepOfDb(static_cast<double>(static_cast<std::int32_t>(TakeNumber(bytes + 20))) / 10.0);
    if (version >= 4 && ReadEdits(stream, read) && version >= 5 && ReadNames(stream, read) && version >= 6) {
        unsigned char settings[8] = {};
        if (ReadBytes(stream, settings, 4)) {
            const std::uint32_t length = TakeNumber(settings);
            if (length >= 4 && length <= 4096 && ReadBytes(stream, settings + 4, 4)) {
                read.sync = TakeNumber(settings + 4) == 1;
                std::vector<unsigned char> rest(length - 4);
                if (!ReadBytes(stream, rest.data(), static_cast<int>(rest.size()))) return false;
                if (rest.size() >= 4 && std::memcmp(rest.data(), "AB01", 4) == 0 &&
                    (rest.size() < kCompareBytes || !TakeCompare(rest.data(), read.compare))) return false;
                if (rest.size() >= kCompareBytes + 4 && std::memcmp(rest.data() + kCompareBytes, "MR01", 4) == 0 &&
                    (rest.size() < kCompareBytes + kMorphBytes || !TakeMorph(rest.data() + kCompareBytes, read.compare.morph))) return false;
                constexpr int offset = kCompareBytes + kMorphBytes;
                if (rest.size() >= offset + 4 && !std::memcmp(rest.data() + offset, "SC01", 4)) {
                    if (rest.size() < offset + 8) return false;
                    const auto* ids = rest.data() + offset + 4;
                    for (int i = 0; i < 4; ++i) if (ids[i] > kShowCount) return false;
                    read.scene = ids[0];
                    read.compare.other.scene = ids[1];
                    read.compare.morph.pin[0].scene = ids[2];
                    read.compare.morph.pin[1].scene = ids[3];
                    // 0.7: the sweep's length in bars. A length this version does not know keeps MR01's seconds.
                    if (rest.size() >= offset + 8 + kBarsBytes && !std::memcmp(rest.data() + offset + 8, "MS01", 4)) {
                        const std::uint32_t duration = TakeNumber(rest.data() + offset + 12);
                        if (MorphBars(duration) > 0) read.compare.morph.duration = duration;
                    }
                }
                // Expression (0.3.1): the last twelve bytes, when they are its record.
                if (rest.size() >= kExpressionBytes && !std::memcmp(rest.data() + rest.size() - kExpressionBytes, "EX01", 4)) {
                    const unsigned char* record = rest.data() + rest.size() - kExpressionBytes;
                    const float position = TakeFloat(record + 4);
                    read.expression = position >= 0.0f && position <= 1.0f ? position : 0.5f;
                    read.expression_morph = (TakeNumber(record + 8) & kExpressionMorphBit) != 0;
                    if (!TakeMarks(rest, read.expression_marks)) {
                        const unsigned marks = TakeNumber(record + 8) & (kMarksOwn - 1u);
                        for (int place = 0; place < kPlaces; ++place) {
                            const bool from_the_start = !IsUser(place) && ExpressionDefaultOf(NumberOf(place)) != nullptr;
                            read.expression_marks[place] = static_cast<std::uint16_t>(marks != 0 && !from_the_start ? kMarksOwn | marks : 0u);
                        }
                    }
                }
            }
        }
    }
    kept = read;
    return true;
}

// ---- the user's patches ----------------------------------------------------------------------------------------------------
// One file for every project and every copy of the plug-in: %APPDATA%\Arcane Harmonics\Atavachron\user.bank (for the checks,
// the file the environment variable MULTITAP_USER_BANK names). "UDUB", a version (2), how many slots follow (90) and the
// bytes of one (500 now), numbers of 32 bits low byte first; then each slot: whether it holds a patch (1), its name -
// 48 characters of UTF-16 -, the patch (PutPatch) and - from version 2 on - its tempo (PutTempo). Written whole into a file beside it and put in its place, so that
// a plug-in that reads it meanwhile finds the old one or the new one, never half of each. A reader takes what it
// knows of a slot and steps over the rest, as with a project.

constexpr int kSlotFirstBytes = 4 + 2 * kNameRoom + kPatchBytes;     // version 1 (0.5.0)
constexpr int kSlotBytes = kSlotFirstBytes + kTempoBytes;            // version 2 (0.6.0): the tempo behind

struct UserSlot {
    bool used = false;
    std::wstring name;
    ud::Patch patch = ud::BlankPatch();
    Tempo tempo;
};

struct UserBank {
    UserSlot slot[kUserPlaces];
};

/// Every folder on the way to a file, from the top: folders are made one level at a time.
void MakeFoldersFor(const std::wstring& file) {
    for (std::size_t at = file.find_first_of(L"\\/", os::kFirstFolder); at != std::wstring::npos; at = file.find_first_of(L"\\/", at + 1)) {
        os::MakeFolder(file.substr(0, at));
    }
}

// Publish both legacy files together. Creating the final folder early would mark a failed
// import as complete. A pre-existing destination is never re-imported, even if empty.
bool ImportLegacyBank(const std::wstring& before, const std::wstring& folder) {
    if (os::Exists(folder)) return true;
    std::vector<unsigned char> bank, stars;
    const auto primary = os::ReadWhole(before, bank, 1u << 24);
    const auto favorites = os::ReadWhole(before + L".favorites", stars, 1u << 24);
    if (primary == os::Read::Failed || favorites == os::Read::Failed) return false;
    if (primary == os::Read::Missing && favorites == os::Read::Missing) return true;

    MakeFoldersFor(folder);  // parent only
#if defined(_WIN32)
    const auto staged = os::StageName(folder, GetCurrentProcessId());
#else
    const auto staged = os::StageName(folder, static_cast<unsigned long>(getpid()));
#endif
    if (!os::NewDirectory(staged)) return os::Exists(folder);
    const auto target = staged + os::kSeparator + L"user.bank";
    const auto copy = [](const std::wstring& path, const std::vector<unsigned char>& bytes) {
        os::Replacement file;
        return file.Begin(path, true) && file.Commit(bytes.data(), bytes.size());
    };
    bool ok = true;
#ifdef ATAVACHRON_BANK_CHECK
    ok = !os::bank_check::Fault(os::bank_check::Stage::LegacyBank);
#endif
    if (ok && primary == os::Read::Ok) ok = copy(target, bank);
#ifdef ATAVACHRON_BANK_CHECK
    if (ok) ok = !os::bank_check::Fault(os::bank_check::Stage::LegacyFavorites);
#endif
    if (ok && favorites == os::Read::Ok) ok = copy(target + L".favorites", stars);
    if (ok && os::PublishDirectory(staged, folder)) return true;
    os::RemoveFile(target);
    os::RemoveFile(target + L".favorites");
    os::RemoveEmptyDirectory(staged);
    return os::Exists(folder);  // another instance may have published its copy first
}

/// The bank lives under the maker's name, in %APPDATA%\Arcane Harmonics\Atavachron (on Linux in ~/.config). The pedal's
/// editor kept it in %APPDATA%\MultiTap Delay: the first time a plug-in finds no folder of the new name but a bank or
/// favourites there, it copies them over - once, and leaves them where they were.
std::wstring BankPath() {
    const std::wstring named = os::Environment(L"MULTITAP_USER_BANK");
    if (!named.empty()) {
        return named;
    }
    const std::wstring config = os::ConfigFolder();
    if (config.empty()) {
        return L"";
    }
    const std::wstring s(1, os::kSeparator);
    const std::wstring folder = config + s + L"Arcane Harmonics" + s + L"Atavachron";
    const std::wstring bank = folder + s + L"user.bank";
    const std::wstring before = config + s + L"MultiTap Delay" + s + L"user.bank";
    // Do not let this instance create an empty library after a failed import.
    return ImportLegacyBank(before, folder) ? bank : std::wstring{};
}

/// When the file was written last; zero when there is none.
std::uint64_t BankStamp(const std::wstring& path) { return os::Stamp(path); }

enum class BankResult { Ok, Missing, Unreadable, Unsupported, Busy, Conflict, BackupFailed, WriteFailed };

// Accept only the two known, complete layouts for writing. Never drop trailing bytes or unknown fields.
BankResult ReadBank(const std::wstring& path, UserBank& bank, std::vector<unsigned char>& bytes) {
    if (path.empty()) return BankResult::Unreadable;
#ifdef ATAVACHRON_BANK_CHECK
    if (os::bank_check::Fault(os::bank_check::Stage::Read)) return BankResult::Unreadable;
#endif
    const auto read = os::ReadWhole(path, bytes, 1u << 24);
    if (read == os::Read::Missing) return BankResult::Missing;
    if (read != os::Read::Ok) return BankResult::Unreadable;
    if (bytes.size() < 16 || std::memcmp(bytes.data(), "UDUB", 4) != 0) return BankResult::Unsupported;
    const auto version = TakeNumber(bytes.data() + 4);
    const auto count = TakeNumber(bytes.data() + 8);
    const auto record = TakeNumber(bytes.data() + 12);
    if ((version != 1 && version != 2) || count != kUserPlaces
            || record != static_cast<unsigned>(version == 1 ? kSlotFirstBytes : kSlotBytes)
            || bytes.size() != 16 + static_cast<std::size_t>(count) * record) return BankResult::Unsupported;
    UserBank taken;
    for (unsigned index = 0; index < count; ++index) {
        const auto* at = bytes.data() + 16 + index * record;
        const auto used = TakeNumber(at);
        if (used > 1) return BankResult::Unsupported;
        auto& slot = taken.slot[index];
        slot.used = used == 1;
        slot.name = TakeName(at + 4, kNameRoom - 1);
        slot.patch = slot.used ? TakePatch(at + 4 + 2 * kNameRoom) : ud::BlankPatch();
        slot.tempo = slot.used && version == 2 ? TakeTempo(at + kSlotFirstBytes) : Tempo{};
    }
    bank = std::move(taken);
    return BankResult::Ok;
}

bool SameSlot(const UserSlot& a, const UserSlot& b) {
    return a.used == b.used && a.name == b.name && SamePatch(a.patch, b.patch) && SameTempo(a.tempo, b.tempo);
}

void PutSlot(unsigned char* at, const UserSlot& slot) {
    std::memset(at, 0, kSlotBytes);
    PutNumber(at, slot.used ? 1u : 0u);
    for (int i = 0; i < kNameRoom - 1 && i < static_cast<int>(slot.name.size()); ++i) {
        at[4 + 2 * i] = static_cast<unsigned char>(slot.name[i] & 0xFF);
        at[5 + 2 * i] = static_cast<unsigned char>((slot.name[i] >> 8) & 0xFF);
    }
    PutPatch(at + 4 + 2 * kNameRoom, slot.used ? slot.patch : ud::BlankPatch());
    PutTempo(at + kSlotFirstBytes, slot.used ? slot.tempo : Tempo{});
}

enum class BankAction { Save, Rename, Empty };

// This runs on the editing thread. No host callbacks occur while the file lock is held.
BankResult ChangeBank(const std::wstring& path, bool& known, int index, const UserSlot& expected,
                      BankAction action, const UserSlot& request, UserBank& bank, std::uint64_t& stamp) {
    if (path.empty() || index < 0 || index >= kUserPlaces) return BankResult::WriteFailed;
    MakeFoldersFor(path);
    os::BankLock lock;
    switch (lock.Try(path)) {
        case os::LockResult::Busy: return BankResult::Busy;
        case os::LockResult::Failed: return BankResult::WriteFailed;
        case os::LockResult::Acquired: break;
    }
    std::vector<unsigned char> original;
    const auto status = ReadBank(path, bank, original);
    const auto backup = path + L".bak";
    if (status == BankResult::Missing) {
        std::vector<unsigned char> recovery;
        if (known || os::ReadWhole(backup, recovery, 1u << 24) != os::Read::Missing) return BankResult::Missing;
    } else {
        known = true;
        if (status != BankResult::Ok) return status;
    }
    auto& slot = bank.slot[index];
    if (!SameSlot(slot, expected) || (action != BankAction::Save && !slot.used)) return BankResult::Conflict;

    std::vector<unsigned char> bytes(16 + static_cast<std::size_t>(kUserPlaces) * kSlotBytes, 0);
    if (status == BankResult::Ok && TakeNumber(original.data() + 4) == 2) {
        bytes = original;
    } else {
        std::memcpy(bytes.data(), "UDUB", 4);
        PutNumber(bytes.data() + 4, 2);
        PutNumber(bytes.data() + 8, kUserPlaces);
        PutNumber(bytes.data() + 12, kSlotBytes);
        for (int i = 0; i < kUserPlaces; ++i) {
            auto* record = bytes.data() + 16 + static_cast<std::size_t>(i) * kSlotBytes;
            PutSlot(record, bank.slot[i]);
            if (status == BankResult::Ok) {
                std::memcpy(record, original.data() + 16 + static_cast<std::size_t>(i) * kSlotFirstBytes, kSlotFirstBytes);
            }
        }
    }
    auto* record = bytes.data() + 16 + static_cast<std::size_t>(index) * kSlotBytes;
    if (action == BankAction::Rename) {
        slot.name = request.name;
        unsigned char slot_bytes[kSlotBytes];
        PutSlot(slot_bytes, slot);
        std::memcpy(record + 4, slot_bytes + 4, 2 * kNameRoom);
    } else {
        slot = action == BankAction::Save ? request : UserSlot{};
        PutSlot(record, slot);
        // What is read back is kept in memory too: a factory patch may have the groups of its silent bands written another way
        // than a reader gives them (732) - this window's next change of the slot would take itself for another's (BK-01).
        if (slot.used) slot.patch = TakePatch(record + 4 + 2 * kNameRoom);
    }
    if (status == BankResult::Ok) {
#ifdef ATAVACHRON_BANK_CHECK
        if (os::bank_check::Fault(os::bank_check::Stage::Backup)) return BankResult::BackupFailed;
#endif
        os::Replacement reserve;
        if (!reserve.Begin(backup, true) || !reserve.Commit(original.data(), original.size())) return BankResult::BackupFailed;
    }
    os::Replacement write;
    if (!write.Begin(path, true) || !write.Commit(bytes.data(), bytes.size(), true)) return BankResult::WriteFailed;
#ifdef ATAVACHRON_BANK_CHECK
    os::bank_check::Fault(os::bank_check::Stage::Committed);
#endif
    known = true;
    stamp = BankStamp(path);
    return BankResult::Ok;
}

/// A name as typed: spaces at its ends gone, at most kNameRoom - 1 characters.
std::wstring TidyName(const std::wstring& typed) {
    std::size_t first = 0, last = typed.size();
    while (first < last && typed[first] == L' ') {
        ++first;
    }
    while (last > first && typed[last - 1] == L' ') {
        --last;
    }
    std::wstring name = typed.substr(first, last - first);
    if (name.size() > static_cast<std::size_t>(kNameRoom - 1)) {
        name.resize(kNameRoom - 1);
    }
    return name;
}

// ---- the pedal's state, for the window ---------------------------------------------------------------------------------

/// What the window shows of the pedal. Packed into one number, so that the audio thread hands it over whole and
/// without waiting.
struct Shown {
    int place = 0;
    bool effect_on = true;
    bool tap_mode = false;
    bool digital_dry = false;         ///< the dry sound goes through the engine now
    bool dry_killed = false;          ///< the Kill Dry relay is in
    int band = 0;
    ud::LoopState loop = ud::LoopState::Off;
};

constexpr std::uint32_t Pack(const Shown& shown) {
    return static_cast<std::uint32_t>(shown.place & 0xFF)
        | (shown.effect_on ? 1u << 8 : 0u) | (shown.tap_mode ? 1u << 9 : 0u) | (shown.digital_dry ? 1u << 10 : 0u)
        | (shown.dry_killed ? 1u << 12 : 0u)
        | (static_cast<std::uint32_t>(shown.band & 7) << 13) | (static_cast<std::uint32_t>(shown.loop) << 16);
}

constexpr Shown Unpack(std::uint32_t packed) {
    Shown shown;
    shown.place = static_cast<int>(packed & 0xFF);
    shown.effect_on = (packed & (1u << 8)) != 0;
    shown.tap_mode = (packed & (1u << 9)) != 0;
    shown.digital_dry = (packed & (1u << 10)) != 0;
    shown.dry_killed = (packed & (1u << 12)) != 0;
    shown.band = static_cast<int>((packed >> 13) & 7);
    shown.loop = static_cast<ud::LoopState>((packed >> 16) & 7);
    return shown;
}

/// A patch as the pedal will show it before it has played a block of it: the effect on, or off when bypassed.
Shown ShownBeforePlaying(int place, const ud::Patch& patch, bool bypassed) {
    Shown shown;
    shown.place = place;
    shown.effect_on = !bypassed;
    // As BasicPedal::ApplyEffect decides it in the Live mode: the dry sound in the engine - also with the effect off,
    // at full level -, but for a patch without one (DIRECT LEVEL 0) while the effect is on.
    shown.digital_dry = bypassed || patch.direct_level > 0.0f;
    shown.dry_killed = true;
    return shown;
}

// ---- an object with several interfaces -------------------------------------------------------------------------------------

/// One interface of an object, as the host holds it: a pointer to this. The table of functions has to come first -
/// the host calls through it; `self` leads a function back to the object it belongs to.
struct Face {
    const void* table = nullptr;
    void* self = nullptr;
};

template <typename Object>
Object& Of(void* face) {
    return *static_cast<Object*>(static_cast<Face*>(face)->self);
}

// ---- the window and the audio thread: what they hand each other ------------------------------------------------------------

/// A lock the audio thread only ever TRIES - it never waits; what it could not hand over or take then waits for its next
/// block. The user-interface thread waits for it by giving its time away: the audio thread holds it for microseconds.
class Latch {
  public:
    bool Try() { return !held_.exchange(true, std::memory_order_acquire); }
    void Take() {
        while (!Try()) {
            os::GiveTime();
        }
    }
    void Give() { held_.store(false, std::memory_order_release); }

  private:
    std::atomic<bool> held_{false};
};

// A single block-end snapshot for Vintage, handed over together with the patch. No VST state.
struct PedalTiming {
    float turns[ud::kBands] = {};
    double song_beat = 0;
    bool rolling = false;
    unsigned serial = 0;
};

/// What the window and the audio thread hand each other, under the Latch.
struct Mailbox {
    MixHold hold;
    PedalTiming timing;
    // From the window: the patches it has changed (a bit for each place), the controls' parameters, and that a project
    // has been loaded (its patch is then chosen again, even if it is the one that plays).
    ud::Patch bank[kPlaces];
    Tempo tempo[kPlaces];
    std::uint64_t changed[(kPlaces + 63) / 64] = {};
    ud::ControlSetting control[kControls];
    bool controls_changed = false;
    bool reload = false;
    std::uint8_t scene[kPlaces] = {};               // the demo loaded at each place, 0: none (Expression's marks)
    std::uint16_t expression_marks[kPlaces] = {};   // the marks EXP the user has set at each place (MarksOf)
    bool expression_morph = false;                  // ... or Expression moves Morph (0.7)
    // Morph (0.7): both ends and where the window put it, counted when they change; and the places the user edited
    // (not only a mirror of where Morph stands): an edit ends Morph's hold on the sound.
    MorphMemory morph;
    std::uint32_t morph_serial = 0;
    std::uint64_t user_edited[(kPlaces + 63) / 64] = {};
    std::uint32_t edits = 0;                        // counts what the window has handed over
    // From the audio thread: what the pedal is asked to play now - the patch of its place with what the controls do to
    // it, and DELAY TIME's scale band by band.
    int playing_place = -1;
    ud::Patch playing = ud::BlankPatch();
    float time_scale[ud::kBands] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::uint32_t edits_taken = 0;                  // of the window's changes, up to which it has taken
    // Morph in the processor (0.7), for the window to follow - also when the host tells only the processor: whether its
    // blend holds the sound, where Morph is wanted, and the window's changes it had taken when Morph last moved on its
    // grid or its lane last brought points.
    bool morph_engaged = false;
    std::uint32_t morph_event_edits = 0;
    float morph_target = 0.0f;
};

/// What the window shows of the patch: the one at its place, as the pedal plays it.
struct Seen {
    PedalTiming timing;                             // never triggers a whole-window repaint
    int place = -1;
    ud::Patch patch = ud::BlankPatch();
    Tempo tempo;                                    // which values are notes, and the patch's own tempo ...
    float bpm = kTempoAtFirst;                      // ... and the tempo they are worked out at now, as TEMPO shows it
    std::uint8_t heard_note[ud::kBands] = {};       // ... the note each loop on a note plays: Delay Time steps it (HeardNote)
    bool host_tempo = false;                        // ... the host's
    float time_scale[ud::kBands] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    bool edited = false;
    bool playing = false;                           // what the pedal plays, controls and all - not only what is set
};

// ---- the plug-in ------------------------------------------------------------------------------------------------------------

// Stereo sample peaks, in signal order: input L/R, output L/R. No VST parameter or saved state.
// The audio thread publishes just the maxima. All timing, conversion to dB and drawing are on the UI thread.
class SignalMeters {
  public:
    static constexpr float floor_db = -60.0f;
    struct Lane {
        float bar = floor_db;
        float peak = floor_db;
        std::uint64_t release_at = 0;
        std::uint64_t overload_until = 0;
        bool overload = false;
    };
    struct Block {
        float peak[4] = {};

        void Observe(int offset, const float* left, const float* right, std::size_t count) {
            for (std::size_t i = 0; i < count; ++i) {
                const float l = std::fabs(left[i]), r = std::fabs(right[i]);
                if (l > peak[offset]) {
                    peak[offset] = l;
                }
                if (r > peak[offset + 1]) {
                    peak[offset + 1] = r;
                }
            }
        }
    };

    bool Enabled() const { return enabled_.load(std::memory_order_relaxed); }
    void Publish(const Block& block) {
        // Exactly one producer. The only concurrent write is exchange(0) by the UI. If a larger
        // pending sample won this comparison it was either kept or already collected by that UI tick.
        for (int i = 0; i < 4; ++i) {
            const float next = block.peak[i];
            if (next > pending_[i].load(std::memory_order_relaxed)) {
                pending_[i].store(next, std::memory_order_relaxed);
            }
        }
    }

    // All functions below are UI-only. Multiple editor windows share the same envelope, not competing reads.
    void Attach() {
        if (++readers_ == 1) {
            for (int i = 0; i < 4; ++i) {
                pending_[i].store(0, std::memory_order_relaxed);
                lanes_[i] = Lane{};
            }
            last_tick_ = NowMs();
            enabled_.store(true, std::memory_order_relaxed);
        }
    }
    void Detach() {
        if (--readers_ == 0) {
            enabled_.store(false, std::memory_order_relaxed);
        }
    }
    const Lane& operator[](int i) const { return lanes_[i]; }
    unsigned Update() {
        const std::uint64_t now = NowMs();
        const float fall = 0.026f * static_cast<float>(now - last_tick_); // 26 dB per second
        bool changed = false;
        for (int i = 0; i < 4; ++i) {
            auto& lane = lanes_[i];
            const Lane before = lane;
            const float input = pending_[i].exchange(0, std::memory_order_relaxed);
            const float db = input > 0.001f ? std::fmin(99.0f, 20.0f * std::log10(input)) : floor_db;
            lane.bar = std::fmax(db, lane.bar - fall);
            if (now > lane.release_at) {
                const std::uint64_t start = lane.release_at > last_tick_ ? lane.release_at : last_tick_;
                lane.peak = std::fmax(floor_db, lane.peak - 0.026f * static_cast<float>(now - start));
            }
            if (db >= lane.peak && db > floor_db) {
                lane.peak = db;
                lane.release_at = now + 1000;
            }
            if (input >= 1.0f) {
                lane.overload_until = now + 1600;
            }
            lane.overload = now < lane.overload_until;
            changed = changed || lane.bar != before.bar || lane.peak != before.peak || lane.overload != before.overload;
        }
        last_tick_ = now;
        if (changed) {
            ++revision_;
        }
        return revision_;
    }

  private:
    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<bool>::is_always_lock_free,
                  "meter publication must not block audio");
    std::atomic<bool> enabled_{false};
    std::atomic<float> pending_[4] = {{0.0f}, {0.0f}, {0.0f}, {0.0f}};
    Lane lanes_[4];
    int readers_ = 0;
    unsigned revision_ = 0;
    std::uint64_t last_tick_ = 0;
};

// A temporary audition of tap outputs, independent of the patch, host parameters and delay memory.
// UI communicates only a bitmask. The audio thread alone owns the 5 ms output crossfade.
class TapMonitor {
  public:
    void Reset() { *this = TapMonitor{}; }
    bool Target(unsigned mask, int rate) {
        if (mask != mask_) {
            mask_ = mask;
            remaining_ = rate >= 200 ? rate / 200 : 1;
            for (int i = 0; i <= ud::kBands; ++i) {
                const float to = TargetGain(i);
                step_[i] = (to - gain_[i]) / static_cast<float>(remaining_);
            }
        }
        return mask_ != 0 || remaining_ != 0;
    }
    void Advance() {
        if (remaining_ > 0) {
            --remaining_;
            for (int i = 0; i <= ud::kBands; ++i) {
                gain_[i] = remaining_ ? gain_[i] + step_[i] : TargetGain(i);
            }
        }
    }
    void ObserveLine(int, float) const {}           // no telemetry in the Solo-only path
    float Tap(int band) const { return gain_[band]; }
    float Direct() const { return gain_[ud::kBands]; }

  private:
    float TargetGain(int i) const {
        return !mask_ || (i < ud::kBands && (mask_ & (1u << i))) ? 1.0f : 0.0f;
    }
    unsigned mask_ = 0;
    int remaining_ = 0;
    float gain_[ud::kBands + 1] = {1,1,1,1,1,1,1,1,1};
    float step_[ud::kBands + 1] = {};
};

// Peak of the incoming signal for each delay group. A probe lives on the audio stack for
// one host block. Solo still affects only the final mix, not what travels through CONNECT.
struct FlowProbe {
    TapMonitor& monitor;
    float peak[ud::kBands] = {};
    void Advance() { monitor.Advance(); }
    float Direct() const { return monitor.Direct(); }
    float Tap(int index) const { return monitor.Tap(index); }
    void ObserveLine(int head, float input) {
        const float magnitude = std::fabs(input);
        if (magnitude > peak[head]) {
            peak[head] = magnitude;
        }
    }
};

class FlowMeter {
  public:
    // Audio side: no allocation, timer calls, retries or per-sample atomics.
    bool Active() const { return active_.load(std::memory_order_relaxed); }
    void Publish(const FlowProbe& block) {
        for (int i = 0; i < ud::kBands; ++i) {
            const float value = block.peak[i];
            if (value > 0.001f && value > pending_[i].load(std::memory_order_relaxed)) {
                pending_[i].store(value, std::memory_order_relaxed);
            }
        }
    }

    // UI side: only Modern subscribes. A second editor can see the same event.
    struct Sample {
        unsigned serial = 0;
        float strength = 0;
    };
    void Attach() { ++readers_; Refresh(); }
    void Detach() { --readers_; Refresh(); }
    bool Enabled() const { return enabled_; }
    void Set(bool enabled) {
        enabled_ = enabled;
        Refresh();
    }
    void Update() {
        for (int i = 0; i < ud::kBands; ++i) {
            const float peak = pending_[i].exchange(0, std::memory_order_relaxed);
            if (peak > 0.001f) {
                ++samples_[i].serial;
                samples_[i].strength = WithinF(1.0f + std::log10(peak) / 3.0f, 0.0f, 1.0f);
            }
        }
    }
    const Sample& operator[](int i) const { return samples_[i]; }

  private:
    void Refresh() {
        const bool wanted = enabled_ && readers_ > 0;
        if (wanted != Active()) {
            for (auto& pending : pending_) {
                pending.store(0, std::memory_order_relaxed);
            }
            active_.store(wanted, std::memory_order_relaxed);
        }
    }
    std::atomic<bool> active_{false};
    std::atomic<float> pending_[ud::kBands] = {};
    Sample samples_[ud::kBands];
    int readers_ = 0;
    bool enabled_ = true;
};

// Layout preference belongs to the editor, never to a patch or the processor's state.
enum class UiMode : unsigned { Compact = 0, Wide = 1, Matrix = 2, Modern = 3, Vintage = 4 };

// Both values belong to the view controller, not the DSP/patch or the host's automation list.
enum class MotionSetting { Speed, Brightness };
struct MotionSettings {
    int speed = 100;
    int brightness = 100;
    static constexpr int Minimum(MotionSetting which) { return which == MotionSetting::Speed ? 25 : 10; }
    static constexpr int maximum = 200;
    static bool Valid(MotionSetting which, unsigned value) {
        return value >= static_cast<unsigned>(Minimum(which)) && value <= maximum;
    }
    int Value(MotionSetting which) const { return which == MotionSetting::Speed ? speed : brightness; }
};

class Plugin {
  public:
    Plugin();
    ~Plugin();

    std::uint32_t Keep() { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
    std::uint32_t Drop() {
        const std::uint32_t left = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (left == 0) {
            delete this;
        }
        return left;
    }

    // ---- for the window (the user-interface thread) -----------------------------------------------------------------------
    int shown_place() const { return shown_place_.load(std::memory_order_relaxed); }
    /// A preset the processor chose by MIDI (CC70, CC71) reaches the controller and the window, once for each choice - also
    /// where the host does not pass on to the controller the Patch it was told with the block.
    void FollowMidiPlace() {
        const unsigned serial = midi_serial_.load(std::memory_order_acquire);
        if (serial == midi_serial_seen_) {
            return;
        }
        midi_serial_seen_ = serial;
        const int place = midi_place_.load(std::memory_order_relaxed);
        if (place != shown_place()) {
            ClearSolo();
            shown_place_.store(place, std::memory_order_relaxed);
        }
    }
    bool shown_bypass() const { return shown_bypass_.load(std::memory_order_relaxed); }
    int shown_level() const { return shown_level_.load(std::memory_order_relaxed); }
    float shown_position(int control) const { return shown_position_[control].load(std::memory_order_relaxed); }
    std::uint32_t pedal_state() const { return pedal_state_.load(std::memory_order_relaxed); }
    unsigned solo() const { return solo_mask_.load(std::memory_order_relaxed); }
    void ClearSolo() { solo_mask_.store(0, std::memory_order_relaxed); }
    void SoloInWindow(int band, bool additive) {
        if (band < 0 || band >= ud::kBands || shown_bypass() || !patch_view(shown_place()).band[band].on) {
            return;
        }
        const unsigned bit = 1u << band;
        const unsigned before = solo();
        const unsigned next = additive ? (before ^ bit) : (before == bit ? 0u : bit);
        solo_mask_.store(next, std::memory_order_relaxed);
    }
    void EditorOpened() { ++editors_; }
    void EditorClosed() {
        if (--editors_ == 0) {
            ClearSolo();
        }
    }
    SignalMeters& meters() { return meters_; }
    FlowMeter& flow() { return flow_; }
    void WatchTiming(bool start) {
        if (start) {
            clock_readers_.fetch_add(1, std::memory_order_relaxed);
        } else {
            clock_readers_.fetch_sub(1, std::memory_order_relaxed);
        }
    }
    const MotionSettings& motion() const { return motion_; }
    void SetMotion(MotionSetting which, int value) {
        int& current = which == MotionSetting::Speed ? motion_.speed : motion_.brightness;
        const int next = Within(value, MotionSettings::Minimum(which), MotionSettings::maximum);
        if (current != next) {
            current = next;
            Dirty();
        }
    }
    void ToggleFlow() {
        flow_.Set(!flow_.Enabled());
        Dirty();
    }
    std::uint32_t blocks_played() const { return blocks_played_.load(std::memory_order_relaxed); }
    int sample_rate() const { return sample_rate_.load(std::memory_order_relaxed); }
    bool edited(int place) const { return edited_[place] || (place == shown_place() && OffsetActive()); }
    /// The patch at a place as the window has it now.
    const ud::Patch& patch_view(int place) const { return bank_view_[place]; }

    /// The patch at a place as it is kept: the factory's; for a user patch what the user's bank holds - nothing
    /// sounds from an empty slot but the input.
    ud::Patch Stored(int place) const {
        if (!IsUser(place)) {
            return FactoryPatch(place);
        }
        const UserSlot& slot = user_.slot[UserIndex(place)];
        return slot.used ? slot.patch : ud::BlankPatch();
    }
    /// The tempo a place keeps: a factory patch the tempo it was made at and the notes of its loops (0.8; 120 and no
    /// notes where it has none), a user patch what the bank holds.
    Tempo StoredTempo(int place) const {
        if (!IsUser(place)) {
            return FactoryTempo(place);
        }
        const UserSlot& slot = user_.slot[UserIndex(place)];
        return slot.used ? slot.tempo : Tempo{};
    }
    const Tempo& tempo_view(int place) const { return tempo_view_[place]; }
    bool sync_host() const { return sync_host_.load(std::memory_order_relaxed); }
    /// The host's tempo as the audio thread saw it last; 0: the host gives none (or no sound has run).
    float host_bpm() const { return host_bpm_.load(std::memory_order_relaxed); }
    /// Quarter notes in a bar, for Morph's sweeps in bars: the host's time signature with Host sync and a host that
    /// gives one, else 4/4.
    float bar_quarters() const {
        const float host = host_bar_quarters_.load(std::memory_order_relaxed);
        return sync_host() && host_bpm() > 0.0f && host > 0.0f ? host : 4.0f;
    }
    /// The tempo a place's notes are worked out at, as TEMPO shows it: the host's, when synced and it gives one, else the
    /// patch's own (or Mix Lock's). Nothing else moves it - no pedal (the author's decision 24).
    float ShownBpm(int place) const {
        const float host = host_bpm();
        if (sync_host() && host > 0.0f) {
            return host;
        }
        return (Locks() & MixHold::Bpm) ? compare_.hold.bpm : tempo_view_[place].bpm;
    }

    /// A band's TIME, TAP or SPEED becomes a note - or a number again (`note` 0). TIME and TAP keep, as numbers, what the
    /// note comes to now: a note let go of leaves the value where it was.
    void NoteInWindow(int band, Field field, int note) {
        ParameterStep(band, field);
        const int place = shown_place();
        const int owner = OwnerOf(bank_view_[place], band, field);
        if (!CanBeNote(field) || owner < 0 || owner >= ud::kBands) {
            return;
        }
        Tempo& tempo = tempo_view_[place];
        const double bpm = ShownBpm(place);
        const ud::Patch before = Resolve(bank_view_[place], tempo, bpm, place);
        SetNote(tempo, owner, field, note);
        const ud::Patch after = Resolve(bank_view_[place], tempo, bpm, place);
        ud::Patch& patch = bank_view_[place];
        if (field == Field::Time) {
            patch.band[owner].time_ms = (note != 0 ? after : before).band[owner].time_ms;
        } else if (field == Field::Tap) {
            patch.band[owner].tap = (note != 0 ? after : before).band[owner].tap;
        }
        for (int other = 0; other < ud::kBands; ++other) {        // the TAPs that are notes follow a TIME that moved
            if (tempo.tap[other] != 0) {
                patch.band[other].tap = after.band[other].tap;
            }
        }
        Post(place, false);
    }

    /// A parameter of the shown patch back to the kept patch's - the factory's, or the bank's (the right button's "The
    /// factory's value", 3.9): its value and, for TIME, TAP and SPEED, its note too - or a number again where it kept
    /// none. One step of Undo.
    void StoredInWindow(int band, Field field) {
        const int place = shown_place();
        const float value = ValueOf(Stored(place), band, field);
        const int owner = OwnerOf(bank_view_[place], band, field);
        if (!CanBeNote(field) || owner < 0 || owner >= ud::kBands) {
            EditInWindow(band, field, value, true, true);
            return;
        }
        const int kept_note = NoteOf(StoredTempo(place), owner, field);
        if (kept_note == 0 && NoteOf(tempo_view_[place], owner, field) != 0) {
            NoteInWindow(band, field, 0);
        }
        EditInWindow(band, field, value, true, true);
        if (kept_note != 0) {
            NoteInWindow(band, field, kept_note);
        }
    }

    /// The patch's own tempo, moved in the window.
    void TempoInWindow(float bpm) {
        const int place = shown_place();
        BeginStep(L"Tempo");
        if (Locks() & MixHold::Bpm) {
            compare_.hold.bpm = WithinF(bpm, kTempoLeast, kTempoMost);
            Post(-1, false);
            return;
        }
        tempo_view_[place].bpm = WithinF(bpm, kTempoLeast, kTempoMost);
        Post(place, false);
    }

    /// Sync to host, switched in the window: the plug-in's, not a patch's. Switched on here - only here, never by the
    /// host, a project or a preset loaded (3.4) - the shown patch's loops in milliseconds go onto notes in the same step
    /// of Undo (In time): a user's patch, or a factory patch with notes of its own; the factory's others (Allan
    /// Holdsworth's, the choruses ...) stay as they are.
    void SyncInWindow(bool on) {
        BeginStep(L"Host sync");
        if (Locks() & MixHold::Sync) compare_.hold.sync = on;
        else sync_base_ = on;
        RefreshSync();
        const int place = shown_place();
        if (on && (IsUser(place) || AnyNote(FactoryTempo(place)))) {
            ud::Patch patch = bank_view_[place];
            Tempo tempo = tempo_view_[place];
            TimeChange change;
            InTime(place, patch, tempo, change);
            if (!SamePatch(patch, bank_view_[place]) || !SameTempo(tempo, tempo_view_[place])) {
                bank_view_[place] = patch;
                tempo_view_[place] = tempo;
                Post(place, false);
            }
        }
        Dirty();
    }

    /// What In time and Snap to grid did, for the window to say: the loops and TAPs that moved, and the largest move in
    /// milliseconds at the patch's tempo.
    struct TimeChange {
        int lines = 0;
        float largest_ms = 0.0f;
        const wchar_t* refused = nullptr;           // Snap to grid cannot: why - nothing has changed
        bool changed = false;                       // the patch or its tempo has: one step of Undo

        /// What the window says of it over the graph (3.8, G12): `action` its name, `now` what the loops or TAPs are on
        /// when nothing moved but they were set anew.
        std::wstring Words(const wchar_t* action, const wchar_t* now) const {
            if (refused != nullptr) {
                return refused;
            }
            wchar_t line[160];
            if (!changed) {
                WideFormat(line, 160, L"%ls: nothing to change.", action);
            } else if (lines == 0) {
                WideFormat(line, 160, L"%ls: %ls now, nothing moved.", action, now);
            } else if (largest_ms < 0.05f) {
                WideFormat(line, 160, L"%ls: %d line%ls moved by less than 0.1 ms.", action, lines, lines == 1 ? L"" : L"s");
            } else {
                WideFormat(line, 160, lines == 1 ? L"%ls: %d line%ls moved by %.1f ms." : L"%ls: %d line%ls moved by up to %.1f ms.",
                           action, lines, lines == 1 ? L"" : L"s", static_cast<double>(largest_ms));
            }
            return line;
        }
    };

    /// The step of Snap to grid (3.3): 1/4, 1/8, 1/16, 1/32 or 1/64 of a whole note, straight or triplet - a setting of
    /// the plug-in's, not of a patch; 1/16 at first. The project keeps it with the window's view (R-24).
    void GridInWindow(int denominator, bool triplet) {
        const int was = grid_denominator_;
        const bool was_triplet = grid_triplet_;
        grid_denominator_ = KnownGrid(denominator) ? denominator : 16;
        grid_triplet_ = triplet;
        if (grid_denominator_ != was || grid_triplet_ != was_triplet) Dirty();    // kept in the project (R-24)
    }
    static bool KnownGrid(std::uint32_t denominator) {
        return denominator == 4 || denominator == 8 || denominator == 16 || denominator == 32 || denominator == 64;
    }
    int grid_denominator() const { return grid_denominator_; }
    bool grid_triplet() const { return grid_triplet_; }
    double GridWholes() const { return (grid_triplet_ ? 2.0 / 3.0 : 1.0) / grid_denominator_; }

    /// In time on a patch (3.2): its loops that are numbers - the TIME of the head of each sounding group - become the
    /// nearest musical notes at the patch's own tempo (not the host's: its milliseconds were made for it); loops
    /// shorter than 1/32 stay, and so do loops on notes already. A factory patch with notes of its own (3.1) gets
    /// those back for its loops whose milliseconds are the factory's - and, kept with no notes at all (as 0.6 and 0.7
    /// keep an edit of it) and no loop of the user's own, the tempo it was made at too: at that tempo it sounds as it
    /// did. A loop the user has set to milliseconds of his own is as any: its nearest note, his tempo kept (R-22). The
    /// TAPs keep their percentages; those on notes follow their loop.
    void InTime(int place, ud::Patch& patch, Tempo& tempo, TimeChange& change) const {
        const ud::Patch before = Resolve(patch, tempo, tempo.bpm, place);
        const Tempo factory = FactoryTempo(place);
        if (AnyNote(factory)) {
            const bool numbers_only = !AnyNote(tempo);
            bool own_loop = false;
            for (int band = 0; band < ud::kBands; ++band) {
                if (factory.time[band] != 0 && tempo.time[band] == 0 && ud::GroupHead(patch, band) == band) {
                    if (patch.band[band].time_ms == FactoryPatch(place).band[band].time_ms) {
                        tempo.time[band] = factory.time[band];
                    } else {
                        own_loop = true;
                    }
                }
            }
            if (numbers_only && !own_loop) {
                tempo.bpm = factory.bpm;
            }
        }
        const double bpm = tempo.bpm;
        bool chosen[ud::kBands] = {};
        for (int band = 0; band < ud::kBands; ++band) {
            if (ud::GroupHead(patch, band) != band || tempo.time[band] != 0 || !GroupSounds(patch, band)) {
                continue;
            }
            const double ms = patch.band[band].time_ms;
            if (ms < NoteMs(kThirtySecond, bpm)) {
                continue;                           // a chorus, a doubling, a slap
            }
            tempo.time[band] = static_cast<std::uint8_t>(NearestMusicalNote(ms, bpm, GridWholes(), LongestTimeMs(patch, band)));
            chosen[band] = tempo.time[band] != 0;
        }
        const ud::Patch after = Resolve(patch, tempo, bpm, place);
        for (int band = 0; band < ud::kBands; ++band) {
            if (tempo.time[band] != 0 && ud::GroupHead(patch, band) == band) {
                if (chosen[band]) {
                    patch.band[band].time_ms = after.band[band].time_ms;  // the note chosen, its value kept as a number too
                }                                                         // (the factory's notes keep the factory's numbers)
                const float moved = std::fabs(after.band[band].time_ms - before.band[band].time_ms);
                if (moved > 0.0005f) {
                    ++change.lines;
                    change.largest_ms = moved > change.largest_ms ? moved : change.largest_ms;
                }
            }
            if (tempo.tap[band] != 0) {
                patch.band[band].tap = after.band[band].tap;
            }
        }
    }

    /// In time in the window: one step of Undo. Nothing to do: no step.
    TimeChange InTimeInWindow() {
        const int place = shown_place();
        ud::Patch patch = bank_view_[place];
        Tempo tempo = tempo_view_[place];
        TimeChange change;
        InTime(place, patch, tempo, change);
        if (SamePatch(patch, bank_view_[place]) && SameTempo(tempo, tempo_view_[place])) {
            return change;
        }
        BeginStep(L"In time");
        bank_view_[place] = patch;
        tempo_view_[place] = tempo;
        Post(place, false);
        change.changed = true;
        return change;
    }

    /// Snap to grid (3.3): each TAP of a sounding group becomes the nearest k/n of its loop, n the grid's steps in the
    /// loop's note - as a percentage, so that it keeps to the loop at any tempo; TAPs at 0 and 100 % stay. Loops not on
    /// notes yet go onto them first (In time), in the same step. A loop that is no whole number of steps (a dotted
    /// quarter on a grid of 1/16 triplets): nothing changes, and the change says why.
    TimeChange SnapInWindow() {
        const int place = shown_place();
        ud::Patch patch = bank_view_[place];
        Tempo tempo = tempo_view_[place];
        TimeChange change;
        InTime(place, patch, tempo, change);
        const double bpm = tempo.bpm;
        const ud::Patch now = Resolve(patch, tempo, bpm, place);
        const double step = GridWholes();
        const auto steps_of = [&](int head) { return NoteWholes(tempo.time[head]) / step; };
        const auto snapped_group = [&](int head) {
            return ud::GroupHead(patch, head) == head && tempo.time[head] != 0 && GroupSounds(patch, head);
        };
        for (int head = 0; head < ud::kBands; ++head) {
            if (snapped_group(head) && std::fabs(steps_of(head) - std::floor(steps_of(head) + 0.5)) > 1e-9) {
                TimeChange refused;
                refused.refused = L"A loop is no whole number of grid steps: choose another grid.";
                return refused;
            }
        }
        for (int head = 0; head < ud::kBands; ++head) {
            if (!snapped_group(head)) {
                continue;
            }
            const double n = std::floor(steps_of(head) + 0.5);
            const float loop = now.band[head].time_ms;
            for (int band = head; band <= ud::GroupEnd(patch, head) && band < ud::kBands; ++band) {
                const float tap = now.band[band].tap;
                if (!patch.band[band].on || tap <= 0.0f || tap >= 100.0f) {
                    continue;
                }
                // The nearest k/n, k >= 1: an echo is not the direct sound - a TAP nearer than the first step takes it (R-23).
                const double k = std::max(1.0, std::floor(static_cast<double>(tap) / 100.0 * n + 0.5));
                const float snapped = static_cast<float>(100.0 * k / n);
                if (snapped != tap) {
                    const float moved = std::fabs(snapped - tap) * loop / 100.0f;
                    ++change.lines;
                    change.largest_ms = moved > change.largest_ms ? moved : change.largest_ms;
                }
                patch.band[band].tap = snapped;
                tempo.tap[band] = 0;
            }
        }
        if (SamePatch(patch, bank_view_[place]) && SameTempo(tempo, tempo_view_[place])) {
            return change;
        }
        BeginStep(L"Snap to grid");
        bank_view_[place] = patch;
        tempo_view_[place] = tempo;
        Post(place, false);
        change.changed = true;
        return change;
    }

    /// The user's bank holds a patch at this place.
    bool user_used(int place) const { return IsUser(place) && user_.slot[UserIndex(place)].used; }
    /// A user patch's name as the window has it: the one a project brought with its version of the patch, while that
    /// version is the window's and differs from the bank's in its patch or tempo (3.10, LM-02; SettleName lets it go
    /// when it does not - R-19) - else the bank's; for an empty slot the project's, if any.
    std::wstring UserName(int place) const {
        const int index = UserIndex(place);
        return !kept_name_[index].empty() || !user_.slot[index].used ? kept_name_[index] : user_.slot[index].name;
    }
    /// The name the window has for a user patch when it is not the bank's - empty: the bank's, also when the two read the
    /// same (a step of Undo then brings back the bank's name of its time, not an old one).
    std::wstring NameDraft(int place) const {
        if (!IsUser(place)) return std::wstring();
        const int index = UserIndex(place);
        return user_.slot[index].used && kept_name_[index] == user_.slot[index].name ? std::wstring() : kept_name_[index];
    }
    /// The window's patch at `place` is not what is kept: its patch or its tempo. A name alone is no edit (R-19).
    bool Differs(int place) const {
        return !SamePatch(bank_view_[place], Stored(place)) || !SameTempo(tempo_view_[place], StoredTempo(place));
    }
    /// A user patch the window has as the bank has it is the bank's - its name too: a project's name goes (R-19), and
    /// an edit later on shows the bank's name.
    void SettleName(int place) {
        if (IsUser(place) && user_used(place) && !Differs(place)) kept_name_[UserIndex(place)].clear();
    }
    /// The patch's name alone. An empty user slot has none.
    std::wstring Name(int place) const {
        if (IsUser(place)) {
            return UserName(place);
        }
        wchar_t wide[128];
        PutText(wide, NameOf(place));
        return wide;
    }
    /// "1 Legacy Chorus 01", "U3 My Chorus", "U4 (empty)": the patch counted in the list, and its name.
    /// (The original's number, 011 for the first, is what a project keeps; the window and the host show this one.)
    std::wstring Label(int place) const {
        wchar_t count[16];
        CountOf(place, count, 16);
        const std::wstring name = Name(place);
        return std::wstring(count) + L" " + (name.empty() ? std::wstring(L"(empty)") : name);
    }

    /// Another plug-in - or this one in another project - may have written the user's bank: when its file is newer
    /// than what was read, it is read again. A user patch the window has not changed follows it; one it has changed
    /// keeps its changes, its star now saying how it stands against the new one. True: the bank was read again.
    bool RefreshBank(bool force = false) {
        const auto stamp = BankStamp(bank_path_);
        if (!force && stamp == bank_stamp_) return false;
        UserBank read;
        std::vector<unsigned char> bytes;
        const auto result = ReadBank(bank_path_, read, bytes);
        if (result == BankResult::Missing) return false;
        bank_known_ = true;
        if (result != BankResult::Ok) return false;
        bank_stamp_ = stamp;
        TakeBank(read);
        return true;
    }

    const UserSlot& SavedSlot(int place) const { return user_.slot[UserIndex(place)]; }
    const UserSlot& SaveBase(int place) const {
        const auto& draft = draft_base_[UserIndex(place)];
        return draft ? *draft : SavedSlot(place);
    }
    BankResult bank_result() const { return bank_result_; }

    // Capture the original as it is heard, with what the macros and Expression do to it, before the picker can refresh
    // the source from disk. The destination gets its own concurrency check at selection.
    UserSlot CaptureForSave(int from) const {
        UserSlot captured{true, DraftName(from), bank_view_[from], tempo_view_[from]};
        if (from == shown_place()) {
            const double bpm = ShownBpm(from);
            const ud::Patch raw = captured.patch;
            const ud::Patch kept = Resolve(raw, captured.tempo, bpm, from);
            const Tempo notes = captured.tempo;
            captured.patch = kept;
            ShapeAsHeard(captured.patch, notes, from);
            for (int head = 0; head < ud::kBands; ++head) {
                if (ud::GroupHead(raw, head) != head) {
                    continue;
                }
                const float heard_ms = captured.patch.band[head].time_ms;
                const bool moved = heard_ms != kept.band[head].time_ms;
                // A loop on a note that nothing has moved keeps its note, and its milliseconds of when that was set; one that
                // Delay Time has moved (0.8) goes onto the note it plays, or to milliseconds where the list has none.
                if (notes.time[head] != 0 && !moved) {
                    captured.patch.band[head].time_ms = raw.band[head].time_ms;
                } else if (notes.time[head] != 0) {
                    const int note = HeardNote(notes.time[head], HalvingsOf(raw, notes, bpm, head), kept.band[head].time_ms, heard_ms);
                    const bool plays_it = note != 0 && std::fabs(NoteMs(note, bpm) - heard_ms) < 0.01 && NoteMs(note, bpm) <= LongestTimeMs(raw, head);
                    captured.tempo.time[head] = static_cast<std::uint8_t>(plays_it ? note : 0);
                }
                // The TAPs on notes likewise: in a loop that has moved they are where they sound, in per cent of it.
                for (int member = head; member <= ud::GroupEnd(raw, head); ++member) {
                    if (notes.tap[member] != 0 && moved) {
                        captured.tempo.tap[member] = 0;
                    } else if (notes.tap[member] != 0) {
                        captured.patch.band[member].tap = raw.band[member].tap;
                    }
                }
            }
        }
        return captured;
    }

    bool SaveInWindow(int from, int to, const std::wstring& name, const UserSlot* seen = nullptr,
                      const UserSlot* captured = nullptr) {
        if (!IsUser(to) || to >= kPlaces || from < 0 || from >= kPlaces) return false;
        UserSlot request = captured ? *captured : CaptureForSave(from);
        request.name = TidyName(name);
        UserBank bank;
        bank_result_ = ChangeBank(bank_path_, bank_known_, UserIndex(to), seen ? *seen : SaveBase(to),
                                  BankAction::Save, request, bank, bank_stamp_);
        if (bank_result_ != BankResult::Ok) return false;
        if (from == shown_place()) {                // their doing is in the patch now: not a second time
            SetupMacros(false);
            CentreExpression();
        }
        const unsigned marks = MarksOf(from, scene_[from], expression_marks_[from]);
        LeaveShow(from);
        SetMarks(to, marks);                        // the preset's pedal goes with it - in this project: the bank keeps none
        bank_view_[to] = bank.slot[UserIndex(to)].patch;
        tempo_view_[to] = request.tempo;
        kept_name_[UserIndex(to)].clear();          // the bank holds its name now
        Post(to, false);
        TakeBank(bank);
        draft_base_[UserIndex(to)].reset();
        if (from != to) {
            bank_view_[from] = Stored(from);
            tempo_view_[from] = StoredTempo(from);
            if (IsUser(from) && user_used(from)) kept_name_[UserIndex(from)].clear();
            Post(from, false);
        }
        return true;
    }

    bool RenameInWindow(int place, const std::wstring& name, const UserSlot* seen = nullptr) {
        if (!IsUser(place) || place >= kPlaces) return false;
        UserBank bank;
        UserSlot request;
        request.name = TidyName(name);
        const UserSlot& expected = seen ? *seen : SavedSlot(place);
        bank_result_ = ChangeBank(bank_path_, bank_known_, UserIndex(place), expected,
                                  BankAction::Rename, request, bank, bank_stamp_);
        if (bank_result_ != BankResult::Ok) return false;
        // A rename performed by this editor does not invalidate its own draft. Never
        // rebase a stale draft on somebody else's newer sound or name.
        auto& base = draft_base_[UserIndex(place)];
        if (base && SameSlot(*base, expected)) base->name = request.name;
        TakeBank(bank);
        kept_name_[UserIndex(place)].clear();       // the patch shown has the new name (3.10)
        edited_[place] = Differs(place);
        if (!edited_[place]) base.reset();
        else Dirty();                               // the project keeps this version, now under the new name (R-20)
        TitlesChanged();
        return true;
    }

    bool ClearInWindow(int place, const UserSlot* seen = nullptr) {
        if (!IsUser(place) || place >= kPlaces) return false;
        UserBank bank;
        bank_result_ = ChangeBank(bank_path_, bank_known_, UserIndex(place), seen ? *seen : SavedSlot(place),
                                  BankAction::Empty, UserSlot{}, bank, bank_stamp_);
        if (bank_result_ != BankResult::Ok) return false;
        LeaveShow(place);
        expression_marks_[place] = 0;
        kept_name_[UserIndex(place)].clear();
        TakeBank(bank);
        bank_view_[place] = Stored(place);
        tempo_view_[place] = StoredTempo(place);
        Post(place, false);
        return true;
    }
    const ud::ControlSetting& assignment(int control) const { return assignment_[control]; }
    const std::wstring& bank_path() const { return bank_path_; }
    /// The window's zoom, kept for the project in the controller's state.
    UiMode mode() const { return mode_; }
    UiMode previous_mode() const { return previous_mode_; }
    void RememberView(UiMode current, UiMode previous) {
        mode_ = current;
        previous_mode_ = previous;
    }
    /// Modern's palette: 0 mint, 1 Dusk's sunset, 2 Atavachron (the album's slate, silver and red). The View menu lists
    /// all three and marks the one in use.
    static constexpr unsigned kThemes = 3;
    unsigned theme() const { return theme_; }
    bool dusk() const { return theme_ == 1; }
    void SetTheme(unsigned theme) {
        if (theme < kThemes && theme != theme_) {
            theme_ = theme;
            Dirty();
        }
    }
    bool tooltips() const { return tooltips_; }
    void ToggleTooltips() {
        tooltips_ = !tooltips_;
        Dirty();
    }
    float view_zoom(UiMode mode) const { return view_zoom_[static_cast<unsigned>(mode)]; }
    void set_view_zoom(UiMode mode, float zoom) { view_zoom_[static_cast<unsigned>(mode)] = ZoomWithin(zoom); }
    /// The strip under the window (0.8, UI-03 and UI-04), open in every layout alike: 0 closed, 1..6 its tab - Macros,
    /// Patterns, Randomize, Morph, Demos, Routing. The project keeps it with the view.
    static constexpr int kStripTabs = 6;
    int strip_tab() const { return strip_tab_; }
    void set_strip_tab(int tab) { strip_tab_ = tab; }

    // Only an explicit load from the editor reads the saved sound. A/B and history install
    // snapshots instead, and automation of the host's Patch parameter is not a browser click.
    void LoadPresetInWindow(int place) {
        const int from = shown_place();
        if (place == from && !edited_[place] && !OffsetActive()) return;
        BeginStep(place == from ? L"Reload preset" : L"Select preset");
        step_.navigation = true;
        SetupMacros(false);
        LeaveShow(from);
        if (from != place) LeaveShow(place);
        const bool reset = ResetDraft(place);
        if (reset) Post(place, false, false);
        if (from != place) {
            SwitchProgram(place);
        } else if (reset) {
            Dirty(); // same parameter value, different sound
        }
    }

    // No bank writes. Keep a project-only user patch when its bank slot no longer exists:
    // it is the only copy and there is no stored preset to reload in that slot.
    bool ResetDraft(int place) {
        if (!edited_[place]) return false;
        if (IsUser(place) && !user_used(place) && !kept_name_[UserIndex(place)].empty()) return false;
        LeaveShow(place);
        bank_view_[place] = Stored(place);
        tempo_view_[place] = StoredTempo(place);
        if (IsUser(place)) kept_name_[UserIndex(place)].clear();
        return true;
    }

    // The outgoing sound has already been captured in history or parked on the other
    // A/B side. Do not leave its unsaved edits in the inactive slot or in a new project.
    void SwitchProgram(int place) {
        const int from = shown_place();
        ClearSolo();
        shown_place_.store(place, std::memory_order_relaxed);
        if (handler_ == nullptr || replaying_) wanted_place_.store(place, std::memory_order_relaxed);
        if (handler_ != nullptr) TellHost(kPatchParameter, NormalizedOf(place));
        if (ResetDraft(from)) Post(from, false, false);
    }

    // The pedal footswitch uses the very same bypass parameter and gesture as the host.
    void BypassInWindow(bool bypass) {
        BeginStep(L"Bypass");
        if (bypass) {
            ClearSolo();
        }
        shown_bypass_.store(bypass, std::memory_order_relaxed);
        if (handler_ == nullptr) {
            wanted_bypass_.store(bypass, std::memory_order_relaxed);
        } else {
            TellHost(kBypassParameter, bypass ? 1.0 : 0.0);
        }
    }

    /// LEVEL moved in the window - one gesture of the mouse from `begin` to `end`, with as many steps between as it
    /// takes; the host is told of each, inside one beginEdit and endEdit.
    void LevelInWindow(int step, bool begin, bool end) {
        BeginStep(L"Output");
        shown_level_.store(step, std::memory_order_relaxed);
        if (handler_ == nullptr) {
            wanted_level_.store(step, std::memory_order_relaxed);
            return;
        }
        Gesture(kLevelParameter, NormalizedOfLevelStep(step), begin, end);
    }

    /// A control moved in the window - its bar, or a value it is assigned to: as LEVEL's bar, one gesture.
    void ControlInWindow(int control, float position, bool begin, bool end) {
        BeginStep(L"Move control");
        shown_position_[control].store(position, std::memory_order_relaxed);
        if (handler_ == nullptr) {
            wanted_position_[control].store(position, std::memory_order_relaxed);
            return;
        }
        Gesture(kFirstControlParameter + static_cast<Steinberg_Vst_ParamID>(control), position, begin, end);
    }

    float shown_expression() const { return shown_expression_.load(std::memory_order_relaxed); }
    /// What Expression moves at a place - the macros marked EXP -, and its name there ("Delay Time"; empty: nothing).
    ExpressionPlan expression_plan(int place) const { return PlanOf(place, scene_[place], expression_marks_[place]); }
    std::wstring ExpressionName(int place) const { return ExpressionNameOf(expression_plan(place), place); }
    /// Expression -> Morph (0.7), as the window has it: the switch, and whether it moves Morph now (both ends).
    bool expression_morph() const { return expression_morph_; }
    bool ExpressionMorphShown() const { return expression_morph_ && compare_.morph.Ready(); }
    /// The switch: a step of Undo, the project changed. It does not move Morph (EX-01, the author's report of 23.12.2026):
    /// switched on with both ends, Expression goes to where Morph stands; switched off, to its middle, where it shapes nothing -
    /// Morph stays in both. The pedal, or its lane, takes over from there. The sound may change (R-31, taken so by the author on
    /// 23.12.2026): what Expression did by its marks goes when it is switched on.
    void ToggleExpressionMorph() {
        BeginStep(L"Expression to Morph");
        const bool led = ExpressionMorphShown();
        expression_morph_ = !expression_morph_;
        HandMorphOver(led, 0.5f, [this] { Post(-1, false); });
        ParamValuesChanged();                       // the texts of Expression and Morph say who moves Morph
    }
    /// Who moves Morph has changed (`led`: Expression did until now): Expression is put where Morph does not jump - on Morph's
    /// place when it moves Morph from now on, on `resting` when it no longer does. `post` hands the switch to the audio
    /// thread. The processor has the switch and the value that goes with it before any block can play one with the other's
    /// meaning: the value first when the switch goes off (while it is on, only a point of a lane moves Morph), last when it
    /// goes on. The host hears the value after both, as one gesture.
    template <typename Posting>
    void HandMorphOver(bool led, float resting, Posting post) {
        const bool leads = ExpressionMorphShown();
        const float to = leads ? morph_position() : resting;
        if (leads != led) morph_led_anew_ = true;   // the window leads until the processor has heard a lane (SyncAppliedMorph)
        if (led && !leads) wanted_expression_.store(to, std::memory_order_relaxed);
        post();
        if (leads && !led) wanted_expression_.store(to, std::memory_order_relaxed);
        if (leads == led || shown_expression() == to) return;
        shown_expression_.store(to, std::memory_order_relaxed);
        if (handler_ != nullptr) Gesture(kExpressionParameter, to, true, true);
    }
    /// The mod wheel, CC1, moves Morph (0.8, the author's decision 23) - or is let go of it: a setting of this instance, on at
    /// first; the project keeps it with the window's view, no preset, bank or side of Compare has it.
    bool mod_wheel() const { return mod_wheel_.load(std::memory_order_relaxed); }
    /// The item of the menu on Morph's bar: a step of Undo, the project changed, the host to read the CCs' table anew.
    void ToggleModWheel() {
        BeginStep(L"Mod wheel to Morph");
        SetModWheel(!mod_wheel());
        Dirty();
    }
    /// Expression moved in the window: one gesture of the host's parameter. Not a step of Undo - a pedal, not an edit.
    void ExpressionInWindow(float position, bool begin, bool end) {
        shown_expression_.store(position, std::memory_order_relaxed);
        if (ExpressionMorphShown()) MirrorMorph(position, false);
        if (handler_ == nullptr) {
            wanted_expression_.store(position, std::memory_order_relaxed);
            return;
        }
        Gesture(kExpressionParameter, position, begin, end);
    }
    /// Whether Expression shapes the shown preset now: it has marks, stands off its middle and does not move Morph.
    bool ExpressionShapes() const { return !ExpressionMorphShown() && shown_expression() != 0.5f && expression_plan(shown_place()).marks != 0; }
    /// Expression put in its middle once what it did is in the patch (Save as), as the macros are (SetupMacros): one gesture the
    /// host hears, and part of the step - Undo gives it its place back. A pedal, or its lane, goes on from there: moved again,
    /// it moves the sound that was kept.
    void CentreExpression() {
        if (!ExpressionShapes()) return;
        BeginStep(L"Center Expression");
        step_.pedal = true;
        PutExpression(0.5f);
    }
    /// The processor has the value before the host gives it back: nothing sounds with the new patch and the old value.
    void PutExpression(float position) {
        wanted_expression_.store(position, std::memory_order_relaxed);
        ExpressionInWindow(position, true, true);
    }
    /// The mark EXP of a macro in the shown preset, set or taken back - in every preset alike (decision 24): a step of Undo,
    /// kept with the project.
    void ToggleExpressionMark(int macro) {
        if (macro < 0 || macro >= kControls) {
            return;
        }
        BeginStep(L"EXP mark");
        const int place = shown_place();
        SetMarks(place, expression_plan(place).marks ^ 1u << macro);
        PostControls();
    }
    /// The marks of a place, as the preset's from the start where they are the same.
    void SetMarks(int place, unsigned marks) {
        expression_marks_[place] = static_cast<std::uint16_t>(marks == FirstMarks(place, scene_[place]) ? 0u : kMarksOwn | marks);
    }

    // Eight independent paths from IN: no chain of feedback loops. The rhythms
    // use real note records so a subsequent host tempo change still follows.
    void BuildPattern(ud::Patch& patch, Tempo& tempo, int kind, int size, int width, float bpm) const {
        const float span = size == 0 ? 160.f : size == 1 ? 360.f : 660.f;
        const float spread = 2.5f * (width + 2);
        constexpr int rhythm[][8] = {
            {21,19,20,16,17,13,14,10}, {19,16,15,13,12,14,10,11}, {16,15,13,12,14,10,11,7}
        };
        for (int i = 0; i < ud::kBands; ++i) {
            auto& b = patch.band[i];
            b.on = b.input_on = true;
            b.connect = ud::kConnectIn;
            b.group_first = b.group_last = static_cast<std::uint8_t>(i + 1);
            b.tap = 100.f;
            tempo.tap[i] = tempo.time[i] = 0;
            const float t = i / 7.f, side = i & 1 ? 1.f : -1.f;
            float time = span * (i + 1) / 8.f;
            b.pan = side * spread;
            if (kind == 1 || kind == 5) {
                b.pan = spread * (2.f * t - 1.f) * (kind == 5 ? -1.f : 1.f);
            } else if (kind == 2) {
                int note = rhythm[size][i];
                // Shrink the entire grid by octaves if the longest note won't fit.
                int shift = 0;
                while (shift < 6 && NoteMs(rhythm[size][7] + shift, bpm) > LongestTimeMs(patch, i)) shift += 3;
                const double duration = NoteWholes(note) / (1 << (shift / 3));
                note = 0;
                for (int n = 1; n <= kNoteCount; ++n) {
                    if (std::fabs(NoteWholes(n) - duration) < 0.000001) note = n;
                }
                tempo.time[i] = static_cast<std::uint8_t>(note);
                time = static_cast<float>(duration * 240000.0 / bpm);
                b.pan *= 0.5f + 0.5f * t;
            } else if (kind == 3) {
                time = span * std::pow(0.618033989f, static_cast<float>(7 - i));
                b.pan = spread * (2.f * std::fmod(0.618033989f * (i + 1), 1.f) - 1.f);
            } else if (kind == 4) {
                time = span * (.60f + .12f * t);
                b.pan = side * spread * (1.f - 0.55f * t);
            }
            b.time_ms = WithinF(time, ud::scale::kMinTimeMs, LongestTimeMs(patch, i));
            b.level = (kind == 4 ? 4.5f : 7.f) * (1.f - t * .6f);
            b.feedback = WithinF(b.feedback, 0.f, 4.f);
        }
    }
    void WriteDesign(const ud::Patch& patch, const Tempo& tempo, const wchar_t* title) {
        const int p = shown_place();
        BeginStep(title);
        bank_view_[p] = patch;
        tempo_view_[p] = tempo;
        Post(p, false);
    }

    // UI-only recipe. Never randomize on state load or in the audio callback.
    unsigned locks[9] = {};
    int intensity = 1;
    std::uint32_t noise = static_cast<std::uint32_t>(NowMs()) | 1u;
    static Field VariationField(int row) {
        constexpr Field fields[] = {Field::Time, Field::Tap, Field::Level, Field::Pan, Field::Feedback,
                                    Field::LowCut, Field::HighCut, Field::Speed, Field::Depth};
        return fields[row];
    }
    bool Protected(int row, int i) const {
        const int p = shown_place();
        const auto& patch = bank_view_[p];
        const Field field = VariationField(row);
        const int owner = OwnerOf(patch, i, field);
        const auto& tempo = tempo_view_[p];
        if (NoteOf(tempo, owner, field) || ControlOf(patch, owner, field) >= 0) return true;
        if (field == Field::Speed && patch.band[i].sync) return true;
        if (field == Field::Time) {
            for (int j = owner; j <= ud::GroupEnd(patch, owner); ++j) {
                if (tempo.tap[j]) return true;
            }
        }
        for (int j = 0; j < 8; ++j) {
            if (patch.band[j].on && OwnerOf(patch, j, field) == owner) return false;
        }
        return true;
    }
    unsigned Linked(int row, int i) const {
        const auto& patch = bank_view_[shown_place()];
        const Field field = VariationField(row);
        const int owner = OwnerOf(patch, i, field);
        unsigned bits = 0;
        for (int j = 0; j < 8; ++j) {
            if (OwnerOf(patch, j, field) == owner) bits |= 1u << j;
        }
        return bits;
    }
    void Randomize() {
        const int p = shown_place();
        ud::Patch patch = bank_view_[p];
        const float amount = intensity == 0 ? 0.13f : intensity == 1 ? 0.38f : 0.82f;
        const auto draw = [&]() {
            noise ^= noise << 13;
            noise ^= noise >> 17;
            noise ^= noise << 5;
            return static_cast<float>(noise >> 8) / 8388608.f - 1.f;
        };
        for (int row = 0; row < 9; ++row) {
            const auto field = VariationField(row);
            for (int i = 0; i < 8; ++i) {
                if (i != OwnerOf(patch, i, field) || (locks[row] & Linked(row, i)) || Protected(row, i)) continue;
                const float d = .5f * amount * (draw() + draw());
                float v = ValueOf(patch, i, field);
                switch (field) {
                    case Field::Time: v = OnTimeGrid(v * std::exp2(d * .7f)); break;
                    case Field::Tap: v += 24.f * d; break;
                    case Field::Level: v *= std::exp2(d * .5f); break;
                    case Field::Pan: v += 8.f * d; break;
                    case Field::Feedback:
                        if (v >= 8.f) continue;
                        v = WithinF(v + 2.8f * d, 0.f, 8.f);
                        break;
                    case Field::LowCut: case Field::HighCut: v += 3.2f * d; break;
                    case Field::Speed: v += 2.5f * d; break;
                    case Field::Depth: v += 3.f * d; break;
                    default: continue;
                }
                SetValue(patch, i, field, field == Field::Time ? v : Whole(v * 100.f) * .01f);
            }
        }
        if (!SamePatch(patch, bank_view_[p])) WriteDesign(patch, tempo_view_[p], L"Smart randomize");
    }

    bool OffsetActive() const {
        for (int i = 0; i < kControls; ++i) {
            if (IsMacro(assignment_[i]) && shown_position(i) != 0.5f) return true;
        }
        return false;
    }
    void PreviewMacros(ud::Patch& patch, const Tempo& tempo, int place) const {
        float positions[kControls];
        for (int i = 0; i < kControls; ++i) positions[i] = shown_position(i);
        ShapeVoices(patch, tempo, place, assignment_, positions);
    }
    /// What is heard of the shown preset, its notes worked out (Resolve): the macros' doing, then Expression's - unless that
    /// moves Morph. One rule for what the window shows, what Save as keeps and, in ReloadPlaying, what plays (R-30).
    void ShapeAsHeard(ud::Patch& patch, const Tempo& tempo, int place) const {
        PreviewMacros(patch, tempo, place);
        if (!ExpressionMorphShown()) {
            ShapeExpression(patch, tempo, place, expression_plan(place), shown_expression());
        }
    }
    // Mapping never takes a host lane away from a manual assignment. Centering is
    // one undoable action. Keep host IDs even when the preset changes the recipe.
    void SetupMacros(bool map, int only = -1) {
        bool added = false;
        for (int i = 0; i < kControls; ++i) {
            if (only >= 0 && only != i) continue;
            auto& lane = assignment_[i];
            if (map ? lane.target != ud::ControlTarget::Off : !IsMacro(lane) || shown_position(i) == 0.5f) continue;
            BeginStep(map ? L"Map macros" : L"Center macros");
            if (map) {
                lane = ud::ControlSetting{};
                lane.source = ud::ControlSource::AssignableControl;
                lane.target = static_cast<ud::ControlTarget>(kMacroBase + i);
                lane.band = i == 1 ? SceneRole(Scene(shown_place())) : 1;
                added = true;
            }
            wanted_position_[i].store(0.5f, std::memory_order_relaxed);
            ControlInWindow(i, 0.5f, true, true);
        }
        if (added) {
            PostControls();
            TitlesChanged();
        }
    }

    /// What the window is to show of the place it shows: the patch as the pedal plays it - with what the controls do to
    /// it - once the audio thread has taken everything the window has changed; until then (and while no sound runs)
    /// the window's own. True: that is not what `seen` held.
    bool Look(Seen& seen) {
        Seen now;
        now.place = shown_place();
        now.edited = edited_[now.place];
        now.tempo = tempo_view_[now.place];
        if (Locks() & MixHold::Bpm) now.tempo.bpm = compare_.hold.bpm;
        now.bpm = ShownBpm(now.place);
        now.host_tempo = sync_host() && host_bpm() > 0.0f;
        latch_.Take();
        now.timing = mail_.timing;
        now.playing = mail_.playing_place == now.place && mail_.edits_taken == edits_;
        now.patch = now.playing ? mail_.playing : Resolve(bank_view_[now.place], now.tempo, now.bpm, now.place);
        for (int band = 0; band < ud::kBands; ++band) {
            now.time_scale[band] = now.playing ? mail_.time_scale[band] : 1.0f;
        }
        latch_.Give();
        compare_.hold.Apply(now.patch);
        if (!now.playing) {
            ShapeAsHeard(now.patch, now.tempo, now.place);
        }
        if (AnyNote(now.tempo)) {
            const ud::Patch kept = Resolve(bank_view_[now.place], now.tempo, now.bpm, now.place);
            for (int band = 0; band < ud::kBands; ++band) {
                now.heard_note[band] = static_cast<std::uint8_t>(HeardNote(now.tempo.time[band], HalvingsOf(bank_view_[now.place], now.tempo, now.bpm, band),
                                                                           kept.band[band].time_ms, now.patch.band[band].time_ms));
            }
        }
        now.edited |= OffsetActive();
        bool same = now.place == seen.place && now.edited == seen.edited && now.playing == seen.playing && SamePatch(now.patch, seen.patch)
            && SameTempo(now.tempo, seen.tempo) && now.bpm == seen.bpm && now.host_tempo == seen.host_tempo;
        for (int band = 0; band < ud::kBands; ++band) {
            same = same && now.time_scale[band] == seen.time_scale[band] && now.heard_note[band] == seen.heard_note[band];
        }
        seen = now;
        return !same;
    }

    /// The control (0..7) that has `field` of `band` - or of the band that band takes it from -, or -1.
    int ControlOf(const ud::Patch& patch, int band, Field field) const {
        const ud::ControlTarget target = TargetOf(field);
        if (target == ud::ControlTarget::Off) {
            return -1;
        }
        const int owner = OfPatch(field) ? 0 : OwnerOf(patch, band, field);
        for (int control = 0; control < kControls; ++control) {
            if (assignment_[control].target == target && (OfPatch(field) || assignment_[control].band == owner + 1)) {
                return control;
            }
        }
        return -1;
    }

    /// A value moved in the window, of the place it shows. One a control is assigned to moves the control - DELAY TIME
    /// excepted, which a control only scales -, and the host writes it down as automation; anything else is the
    /// patch's own: the place's patch changes, and the pedal hears of it. `begin` and `end`: the mouse's gesture.
    void EditInWindow(int band, Field field, float value, bool begin, bool end) {
        if (field == Field::DirectLevel && (Locks() & MixHold::Send)) return;
        ParameterStep(band, field);
        if (Locks() & MixHold::Bit(field)) {
            auto& h = compare_.hold;
            if (field == Field::EffectLevel) h.effect = WithinF(value, 0, 10);
            if (field == Field::DirectLevel) h.direct = WithinF(value, 0, 10);
            if (field == Field::DirectPan) h.pan = WithinF(value, -10, 10);
            if (field == Field::PatchLevel) h.level = ud::LevelInRange(value);
            Post(-1, false);
            return;
        }
        const int place = shown_place();
        const int control = ControlOf(bank_view_[place], band, field);
        if (control >= 0 && field != Field::Time) {
            ControlInWindow(control, PositionOf(assignment_[control], value), begin, end);
            return;
        }
        SetValue(bank_view_[place], band, field, value);
        Post(place, false);
    }

    /// The place's patch as it is kept again: the factory's, or the user's bank's.
    void RevertInWindow(int place) {
        BeginStep(L"Revert preset", place);
        bank_view_[place] = Stored(place);
        tempo_view_[place] = StoredTempo(place);
        if (IsUser(place) && user_used(place)) kept_name_[UserIndex(place)].clear();     // the bank's name too (3.10)
        if (!IsUser(place)) expression_marks_[place] = 0;                                // the factory's EXP too
        if (place == shown_place()) SetupMacros(false);
        LeaveShow(place);
        Post(place, false);
    }

    /// Control `control` takes over `field` of `band` (ChowMatrix's "Assign"), over the parameter's whole range, and
    /// stands where the parameter stands now (`seen`: as the window shows it), so that nothing jumps. A parameter has
    /// one control: one that had it lets go, and what this control had keeps the value it has.
    void AssignInWindow(int control, int band, Field field, const Seen& seen) {
        BeginStep(L"Assign control");
        const ud::ControlTarget target = TargetOf(field);
        if (target == ud::ControlTarget::Off || control < 0 || control >= kControls) {
            return;
        }
        const int owner = OfPatch(field) ? 0 : OwnerOf(seen.patch, band, field);
        for (int other = 0; other < kControls; ++other) {
            const ud::ControlSetting& had = assignment_[other];
            if (other == control || (had.target == target && (OfPatch(field) || had.band == owner + 1))) {
                LetGo(other, seen);
            }
        }
        ud::ControlSetting setting;
        setting.source = ud::ControlSource::AssignableControl;
        setting.target = target;
        setting.band = static_cast<std::uint8_t>(owner + 1);
        FullRange(field, setting.minimum, setting.maximum);
        assignment_[control] = setting;
        const float now = field == Field::Time ? 100.0f * seen.time_scale[owner] : ValueOf(seen.patch, owner, field);
        const float position = PositionOf(setting, now);
        // The processor hears of the position before it hears of the new parameter: then nothing jumps, whatever the
        // host does with the gesture.
        wanted_position_[control].store(position, std::memory_order_relaxed);
        ControlInWindow(control, position, true, true);
        PostControls();
        TitlesChanged();
    }

    /// The control lets go of its parameter, which keeps the value the control gave it - DELAY TIME excepted: that
    /// is back to what is set.
    void ReleaseInWindow(int control, const Seen& seen) {
        BeginStep(L"Release control");
        LetGo(control, seen);
        PostControls();
        TitlesChanged();
    }

    /// The values at a control's two ends.
    void RangeInWindow(int control, float minimum, float maximum) {
        BeginStep(L"Control range");
        assignment_[control].minimum = minimum;
        assignment_[control].maximum = maximum;
        PostControls();
    }

    int Scene(int p) const { return scene_[p]; }
    std::wstring DraftName(int p) const {
        return Scene(p) ? std::wstring(kShows[Scene(p) - 1].title) : Name(p);
    }
    void DraftNumber(int p, wchar_t* text, int room) const {
        if (Scene(p)) WideFormat(text, room, L"D%02d", Scene(p));
        else CountOf(p, text, room);
    }
    // The project stores both composed ends. Assigned host controllers and the
    // Compare partner are the player's, not part of the bank. Respect Mix Lock.
    void LoadShow(int id) {
        if (id < 1 || id > kShowCount) return;
        BeginStep(kShows[id - 1].title);
        const auto before = CapturePoint();
        auto next = before;
        auto& pair = next.compare.morph;
        pair = MorphMemory{};
        pair.duration = kShows[id - 1].duration;
        for (int end = 0; end < 2; ++end) {
            auto& pin = pair.pin[end];
            pin = before.current;
            ScoreScene(pin, id, end == 1);
            for (int i = 0; i < kControls; ++i) {
                auto& map = pin.control[i];
                if (!IsMacro(map) && map.target != ud::ControlTarget::Off) continue;
                map = ud::ControlSetting{};
                map.source = ud::ControlSource::AssignableControl;
                map.target = static_cast<ud::ControlTarget>(kMacroBase + i);
                map.band = i == 1 ? SceneRole(id) : 1;
                pin.position[i] = .5f;
            }
        }
        next.current = pair.pin[0];
        ClearSolo();
        RestorePoint(next, before);
        if (ExpressionMorphShown()) {               // Expression moves it: where the pedal stands
            morph_jump_ = true;
            MirrorMorph(shown_expression(), false);
            morph_jump_ = false;                    // posted - or Morph stood there already, and RestorePoint told it
        }
    }
    void LeaveShow(int p) {
        if (!scene_[p]) return;
        scene_[p] = 0;
        if (p == shown_place() && IsMacro(assignment_[1]) && assignment_[1].band != 1) {
            assignment_[1].band = 1;
            PostControls();
            TitlesChanged();
        }
    }

    bool SideB() const { return compare_.side_b; }
    bool HaveOther() const { return compare_.other.place >= 0; }
    const MorphMemory& Morph() const { return compare_.morph; }
    void PinMorph(int action) {
        if (action == 2 && !HaveOther()) return;
        BeginStep(action < 2 ? L"Capture endpoint" : action == 2 ? L"Pin A/B" : L"Morph settings");
        auto& m = compare_.morph;
        if (action < 2) {
            m.pin[action] = CaptureSound(shown_place());
            m.position = static_cast<float>(action);
        } else if (action == 2) {
            const int side = SideB() ? 1 : 0;
            m.pin[side] = CaptureSound(shown_place());
            m.pin[1 - side] = compare_.other;
            m.position = static_cast<float>(side);
        } else if (action == 3) m = MorphMemory{};
        else if (action < 7) m.switches = action - 4;
        else if (action < 10) m.duration = action - 7;
        else if (action >= 14 && action < 18) m.duration = kMorphFirstBars + (action - 14);
        morph_jump_ = morph_jump_ || action <= 3;   // Morph is put at an end: the processor goes there too
        if (action <= 2 && ExpressionMorphShown()) {
            MirrorMorph(shown_expression(), false); // ... unless Expression moves it: then where the pedal stands
        }
        Post(-1, false);                            // the audio thread's ends follow; the host reads Morph anew
    }
    /// Morph moved - by the window's bar, a sweep or the host's lane: the window's draft of the preset it shows follows
    /// the blend (BlendMorph), so that it shows and saves what is heard. The audio thread blends on its own, on its grid
    /// (Play); this only mirrors it. `dirty`: a gesture of the user's; automation that plays is no edit.
    void MirrorMorph(float fraction, bool dirty) {
        auto& m = compare_.morph;
        const float t = WithinF(fraction, 0.f, 1.f);
        if (!m.Ready()) {
            m.position = t;
            return;
        }
        if (t == m.position && SameMorphShown(t)) return;
        m.position = t;
        const int place = shown_place();
        const MorphSound sound = BlendMorph(m, t);
        scene_[place] = sound.scene;
        bank_view_[place] = sound.patch;
        tempo_view_[place] = sound.tempo;
        Post(place, false, dirty, true);
    }
    /// The draft already is the blend at `t`.
    bool SameMorphShown(float t) const {
        const MorphSound sound = BlendMorph(compare_.morph, t);
        return SamePatch(bank_view_[shown_place()], sound.patch) && SameTempo(tempo_view_[shown_place()], sound.tempo);
    }
    /// Morph moved in the window: one gesture of the host's parameter, the project changed - and no step of Undo, as a
    /// knob in the host (the author's decision of 21.12.2026, variant 3: Undo never moves Morph). Without a host to hear
    /// it, the audio thread is told directly.
    void MorphInWindow(float fraction, bool begin, bool end) {
        if (!Morph().Ready() || ExpressionMorphShown()) return;     // Expression moves it: one source, no conflict
        const float t = WithinF(fraction, 0.f, 1.f);
        MirrorMorph(t, true);
        if (handler_ == nullptr) {
            wanted_morph_.store(t, std::memory_order_relaxed);
            return;
        }
        Gesture(kMorphParameter, t, begin || !told_open_[0], end);  // never a value outside a begun gesture
    }
    /// The window's gesture of Morph ends: its last value and the end of the gesture - always, also when the ends went
    /// away meanwhile or Expression took Morph over: no gesture is left open. `with_value` false: the gesture was cut
    /// short (a project recalled, an edit, another preset): only its end - what is there now is not the sweep's.
    void EndMorphInWindow(bool with_value = true) {
        if (!told_open_[0] || handler_ == nullptr) {
            return;                                 // nothing begun
        }
        if (with_value && Morph().Ready() && !ExpressionMorphShown()) {
            MorphInWindow(morph_position(), false, true);
            return;
        }
        handler_->lpVtbl->endEdit(handler_, kMorphParameter);
        told_open_[0] = false;
    }
    float morph_position() const { return compare_.morph.position; }
    /// Where the processor's Morph has gone: the window's draft follows it, as automation that plays (no step of Undo,
    /// the project not marked changed) - also when the host tells only the processor, so that what is saved is what
    /// plays. One rule (the spec, section 9, "who leads Morph's position"): the window follows while the processor's
    /// blend holds the sound, the processor plays the preset the window shows, and Morph last moved there - or its lane
    /// last spoke - after the processor had taken the window's last change that put Morph somewhere or let go of its
    /// blend (morph_lead_edits_). So an edit by hand stays until Morph moves again, a command or a gesture of the
    /// window's is not undone by an older value of the processor's, and nothing else the window hands over stops it.
    /// Never while the window's own gesture is open. No look of the window's timer and no save is counted.
    void SyncAppliedMorph() {
        latch_.Take();
        const bool engaged = mail_.morph_engaged;
        const int playing = mail_.playing_place;
        const std::uint32_t heard_after = mail_.morph_event_edits;
        const float target = mail_.morph_target;
        latch_.Give();
        if (told_open_[expression_morph_ ? 1 : 0] || !engaged || playing != shown_place() || !compare_.morph.Ready()) return;
        if (static_cast<std::int32_t>(heard_after - morph_lead_edits_) < 0) return;
        MirrorMorph(target, false);
    }

    unsigned Locks() const { return compare_.hold.mask; }
    unsigned EditRevision() const { return history_revision_; }
    bool CanUndo() const { return cursor_ > 0; }
    bool CanRedo() const { return cursor_ < history_.size(); }
    int HistoryCount(bool redo) const { return static_cast<int>(redo ? history_.size() - cursor_ : cursor_); }
    const wchar_t* HistoryTitle(bool redo, int offset) const {
        return history_[redo ? cursor_ + offset : cursor_ - 1 - offset].title.c_str();
    }
    const wchar_t* StepTitle(bool redo) const {
        if (redo ? !CanRedo() : !CanUndo()) return redo ? L"Nothing to redo." : L"Nothing to undo.";
        return history_[redo ? cursor_ : cursor_ - 1].title.c_str();
    }
    void RefreshSync() {
        const auto& hold = compare_.hold;
        sync_host_.store((hold.mask & MixHold::Sync) ? hold.sync : sync_base_, std::memory_order_relaxed);
    }
    SoundSlot CaptureSound(int place) const {
        SoundSlot sound;
        sound.place = place;
        sound.scene = scene_[place];
        sound.patch = bank_view_[place];
        sound.tempo = tempo_view_[place];
        sound.sync = sync_base_;
        for (int i = 0; i < kControls; ++i) {
            sound.position[i] = shown_position(i);
            sound.control[i] = assignment_[i];
        }
        return sound;
    }
    EditPoint CapturePoint() const {
        return {CaptureSound(shown_place()), compare_, shown_level(), shown_bypass(), expression_morph_, mod_wheel(), shown_expression(),
                expression_marks_[shown_place()], NameDraft(shown_place())};
    }
    // History lives on the UI thread only. Start at the first actual write, not the mouse down:
    // selecting a tap, moving over the editor and incoming DAW automation are not edits.
    void BeginStep(const wchar_t* title, int place = -1) {
        if (pending_ || replaying_) return;
        step_ = EditStep{};
        step_.before = CapturePoint();
        if (place >= 0 && place != shown_place()) {
            step_.before.current = CaptureSound(place);
            step_.before.name = NameDraft(place);
            step_.before.marks = expression_marks_[place];
            step_.background = true;
        }
        step_.title = title;
        pending_ = true;
    }
    void EndStep() {
        if (!pending_) return;
        pending_ = false;
        auto& a = step_.before;
        auto& b = step_.after;
        b = CapturePoint();
        if (step_.background) {
            b.current = CaptureSound(a.current.place);
            b.name = NameDraft(a.current.place);
            b.marks = expression_marks_[a.current.place];
        }
        // A host program change in the middle of a drag is not an editor preset selection.
        if (a.current.place != b.current.place && !step_.navigation) return;
        if (!step_.pedal && a.output == b.output && a.bypass == b.bypass && a.expression_morph == b.expression_morph && a.mod_wheel == b.mod_wheel
            && a.marks == b.marks
            && a.compare.side_b == b.compare.side_b
            && a.compare.hold.Same(b.compare.hold) && SameSound(a.compare.other, b.compare.other)
            && SameMorph(a.compare.morph, b.compare.morph)
            && SameSound(a.current, b.current)) return;
        history_.resize(cursor_);
        if (history_.size() == 100) history_.erase(history_.begin());
        history_.push_back(step_);
        cursor_ = history_.size();
        ++history_revision_;
    }
    void ClearHistory() {
        history_.clear();
        pending_ = false;
        cursor_ = 0;
        ++history_revision_;
    }
    // Install one resolved editor transaction. Leave gain, bypass and automation lanes out of
    // unrelated edits, even if the host moved them between an edit and its undo.
    // `history`: Undo or Redo. They never move Morph (the author's decision of 21.12.2026, variant 3): with automation
    // the lane leads Morph, and a position put back would not be what plays the next time. A step's content comes back -
    // an edit of the sound, Morph's ends and switches, the sweep's length, Mix Lock -, and what plays then is, with both
    // ends, where Morph is not where the restored draft was (it moved since the step, or the step itself put it
    // somewhere; or a draft it blended) or the step changed the ends or the switches: the blend of the ends now at the
    // place Morph is now - the draft follows it, as the processor does, and the host hears nothing of Morph; else the
    // step's draft. Commands (a demo, A/B) put Morph where they say.
    void RestorePoint(const EditPoint& to, const EditPoint& from, bool background = false, bool history = false) {
        replaying_ = true;
        const auto& target = to.current;
        const auto& prior = from.current;
        const bool program = target.place != prior.place;
        const bool comparing = to.compare.side_b != from.compare.side_b;
        const bool switched = to.expression_morph != from.expression_morph, led = ExpressionMorphShown();
        const auto& stepped_to = to.compare.morph;
        const auto& stepped_from = from.compare.morph;
        const bool ends_stepped = stepped_to.switches != stepped_from.switches || !SameSound(stepped_to.pin[0], stepped_from.pin[0])
            || !SameSound(stepped_to.pin[1], stepped_from.pin[1]);
        const float morph_kept = compare_.morph.position;
        const bool here = history && !program && !comparing && !background;
        // Morph is not where the restored draft was: it moved since the step, or the step itself put it somewhere
        // (Expression -> Morph switched on) - or the draft was blended meanwhile.
        const bool moved = here && (morph_kept != stepped_from.position || morph_kept != stepped_to.position
                                    || !SamePatch(bank_view_[prior.place], prior.patch)
                                    || !SameTempo(tempo_view_[prior.place], prior.tempo));
        compare_ = to.compare;
        if (history || (!ends_stepped && stepped_to.position == stepped_from.position)) compare_.morph.position = morph_kept;
        const bool blend = here && compare_.morph.Ready() && (moved || ends_stepped);
        const MorphSound blended = blend ? BlendMorph(compare_.morph, morph_kept) : MorphSound{};
        const ud::Patch& patch = blend ? blended.patch : target.patch;
        const Tempo& tempo = blend ? blended.tempo : target.tempo;
        const bool write_patch = program || comparing || !SamePatch(patch, history ? bank_view_[target.place] : prior.patch)
            || !SameTempo(tempo, history ? tempo_view_[target.place] : prior.tempo);
        scene_[target.place] = blend ? blended.scene : target.scene;
        if (write_patch) {
            bank_view_[target.place] = patch;
            tempo_view_[target.place] = tempo;
        }
        // A user patch's name comes back with its patch: a project's, or the bank's (3.10).
        const bool write_name = IsUser(target.place) && kept_name_[UserIndex(target.place)] != to.name;
        if (write_name) kept_name_[UserIndex(target.place)] = to.name;
        morph_jump_ = morph_jump_ || (!history && compare_.morph.position != morph_kept);   // a command's place: to the processor
        expression_morph_ = to.expression_morph;
        if (!program && to.marks != from.marks) expression_marks_[target.place] = to.marks;
        // Only by its own step - a project's view may have changed it since - and the host told only of a change.
        if (to.mod_wheel != from.mod_wheel && to.mod_wheel != mod_wheel()) SetModWheel(to.mod_wheel);
        if (target.sync != prior.sync || comparing) sync_base_ = target.sync;
        RefreshSync();
        bool titles = false;
        for (int i = 0; i < kControls; ++i) {
            const bool mapping = !SameMapping(target.control[i], prior.control[i]);
            if (mapping || comparing) assignment_[i] = target.control[i];
            titles = titles || mapping;
            if ((mapping || comparing || target.position[i] != prior.position[i]) && target.position[i] != shown_position(i)) {
                wanted_position_[i].store(target.position[i], std::memory_order_relaxed);
                ControlInWindow(i, target.position[i], true, true);
            }
        }
        if (to.output != from.output) {
            wanted_level_.store(to.output, std::memory_order_relaxed);
            LevelInWindow(to.output, true, true);
        }
        if (to.bypass != from.bypass) {
            wanted_bypass_.store(to.bypass, std::memory_order_relaxed);
            BypassInWindow(to.bypass);
        }
        // Publish the snapshot before notifying the host of a program change, never a fresh load. Undo or Redo of the switch
        // Expression -> Morph hands Morph over as the switch does: no jump, and Undo of it gives the pedal its place back.
        const auto publish = [&] { Post(write_patch || write_name ? target.place : -1, titles || comparing, false, blend, !history); };
        if (switched) HandMorphOver(led, to.expression, publish);
        else publish();
        if (!background && write_patch && target.place != shown_place()) SwitchProgram(target.place);
        Dirty();
        if (titles || write_name) TitlesChanged();
        replaying_ = false;
    }
    bool Traverse(bool redo) {
        if (replaying_ || pending_ || (redo ? !CanRedo() : !CanUndo())) return false;
        SyncAppliedMorph();                         // first where the processor's Morph is: what plays now
        const auto& step = history_[redo ? cursor_++ : --cursor_];
        if (step.pedal && !ExpressionMorphShown()) PutExpression(redo ? 0.5f : step.before.expression);
        RestorePoint(redo ? step.after : step.before, redo ? step.before : step.after, step.background, true);
        ++history_revision_;
        return true;
    }
    void SelectSide(bool b) {
        if (b == SideB()) return;
        BeginStep(b ? L"Compare B" : L"Compare A");
        step_.navigation = true;
        const auto from = CapturePoint();
        auto to = from;
        if (HaveOther()) {
            to.current = compare_.other;
            to.name = compare_.other_name;
        }
        to.compare.other = from.current;
        to.compare.other_name = from.name;
        to.compare.side_b = b;
        RestorePoint(to, from);
    }
    void CopySide() {
        BeginStep(SideB() ? L"Copy B to A" : L"Copy A to B");
        compare_.other = CaptureSound(shown_place());
        compare_.other_name = NameDraft(shown_place());
        Dirty();
    }
    void SwapSides() {
        if (!HaveOther()) return;
        // Swap names, not what the listener hears. The lit button follows the sound.
        BeginStep(L"Swap A and B");
        compare_.side_b = !SideB();
        Dirty();
    }
    void SetLocks(unsigned next, const Seen& seen) {
        auto& h = compare_.hold;
        if (next == h.mask || next > MixHold::All) return;
        BeginStep(L"Mix Lock");
        const unsigned added = next & ~h.mask;
        if (added & MixHold::Effect) h.effect = seen.patch.effect_level;
        if (added & MixHold::Direct) h.direct = (h.mask & MixHold::Send) ? bank_view_[shown_place()].direct_level : seen.patch.direct_level;
        if (added & MixHold::Pan) h.pan = seen.patch.direct_pan;
        if (added & MixHold::Level) h.level = seen.patch.level_db;
        if (added & MixHold::Bpm) h.bpm = seen.tempo.bpm;
        if (added & MixHold::Sync) h.sync = sync_host();
        h.mask = next;
        if (!next) h = MixHold{};
        RefreshSync();
        Post(-1, false);
    }
    void ParameterStep(int band, Field field) {
        if (pending_ || replaying_) return;
        wchar_t name[64];
        if (OfPatch(field)) {
            WideFormat(name, 64, L"Edit %ls", ShortNameOf(field));
        } else {
            WideFormat(name, 64, L"Tap %d  /  %ls", band + 1, ShortNameOf(field));
        }
        BeginStep(name);
    }

    // ---- every interface: FUnknown ---------------------------------------------------------------------------------------
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        Plugin& plugin = Of<Plugin>(face);
        if (object == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        Face* found = nullptr;
        if (SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IPluginBase_iid) || SameId(iid, Steinberg_Vst_IComponent_iid)) {
            found = &plugin.component_;
        } else if (SameId(iid, Steinberg_Vst_IAudioProcessor_iid)) {
            found = &plugin.processor_;
        } else if (SameId(iid, Steinberg_Vst_IEditController_iid)) {
            found = &plugin.controller_;
        } else if (SameId(iid, Steinberg_Vst_IProcessContextRequirements_iid)) {
            found = &plugin.requirements_;
        } else if (SameId(iid, Steinberg_Vst_IMidiMapping_iid)) {
            found = &plugin.midi_mapping_;
        } else if (SameId(iid, Steinberg_Vst_IUnitInfo_iid)) {
            found = &plugin.unit_info_;
        }
        *object = found;
        if (found == nullptr) {
            return Steinberg_kNoInterface;
        }
        plugin.Keep();
        return Steinberg_kResultOk;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE AddRef(void* face) { return Of<Plugin>(face).Keep(); }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Release(void* face) { return Of<Plugin>(face).Drop(); }

    // ---- IPluginBase: component and controller are one object, a host may come by either door -----------------------
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Initialize(void* face, Steinberg_FUnknown* context) {
        Plugin& plugin = Of<Plugin>(face);
        if (plugin.initialized_) {
            return Steinberg_kResultFalse;          // the second door: nothing more to do, as the SDK's own classes say
        }
        plugin.initialized_ = true;
        plugin.context_ = context;
        if (context != nullptr) {
            context->lpVtbl->addRef(context);
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Terminate(void* face) {
        Plugin& plugin = Of<Plugin>(face);
        plugin.initialized_ = false;
        plugin.LetGoOfHost();
        return Steinberg_kResultOk;
    }

    // ---- IComponent -----------------------------------------------------------------------------------------------------------
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetControllerClassId(void*, Steinberg_TUID) {
        return Steinberg_kNotImplemented;           // there is no second class: ask this object for IEditController
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetIoMode(void*, Steinberg_Vst_IoMode) { return Steinberg_kNotImplemented; }
    /// Stereo in and out; and (0.8) MIDI in, 16 channels - its CCs come as the parameters IMidiMapping names, its events
    /// are not read.
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE GetBusCount(void*, Steinberg_Vst_MediaType type, Steinberg_Vst_BusDirection direction) {
        if (type == Steinberg_Vst_MediaTypes_kEvent) {
            return direction == Steinberg_Vst_BusDirections_kInput ? 1 : 0;
        }
        return type == Steinberg_Vst_MediaTypes_kAudio ? 1 : 0;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetBusInfo(void*, Steinberg_Vst_MediaType type, Steinberg_Vst_BusDirection direction,
                                                             Steinberg_int32 index, Steinberg_Vst_BusInfo* bus) {
        if (type == Steinberg_Vst_MediaTypes_kEvent && direction == Steinberg_Vst_BusDirections_kInput && index == 0 && bus != nullptr) {
            bus->mediaType = Steinberg_Vst_MediaTypes_kEvent;
            bus->direction = direction;
            bus->channelCount = 16;
            PutText(bus->name, "MIDI In");
            bus->busType = Steinberg_Vst_BusTypes_kMain;
            bus->flags = Steinberg_Vst_BusInfo_BusFlags_kDefaultActive;
            return Steinberg_kResultOk;
        }
        if (type != Steinberg_Vst_MediaTypes_kAudio || index != 0 || bus == nullptr
            || (direction != Steinberg_Vst_BusDirections_kInput && direction != Steinberg_Vst_BusDirections_kOutput)) {
            return Steinberg_kInvalidArgument;
        }
        bus->mediaType = Steinberg_Vst_MediaTypes_kAudio;
        bus->direction = direction;
        bus->channelCount = 2;
        PutText(bus->name, direction == Steinberg_Vst_BusDirections_kInput ? "Stereo In" : "Stereo Out");
        bus->busType = Steinberg_Vst_BusTypes_kMain;
        bus->flags = Steinberg_Vst_BusInfo_BusFlags_kDefaultActive;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetRoutingInfo(void*, Steinberg_Vst_RoutingInfo*, Steinberg_Vst_RoutingInfo*) {
        return Steinberg_kNotImplemented;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE ActivateBus(void*, Steinberg_Vst_MediaType type, Steinberg_Vst_BusDirection direction,
                                                              Steinberg_int32 index, Steinberg_TBool) {
        // A bus switched off simply comes without channels: process() plays silence in, or nowhere. MIDI in on or off:
        // the host sends its CCs or not.
        const bool audio = type == Steinberg_Vst_MediaTypes_kAudio && index == 0;
        const bool midi = type == Steinberg_Vst_MediaTypes_kEvent && direction == Steinberg_Vst_BusDirections_kInput && index == 0;
        return audio || midi ? Steinberg_kResultOk : Steinberg_kInvalidArgument;
    }
    /// Active: the pedal's power comes on, at the sample rate setupProcessing() gave, with the patch that is wanted - as
    /// the window has edited it - and its effect off when the host's bypass is on. What the controls do is asked for
    /// at once and given a quarter of a second to settle, in silence. Memory is taken here, not in process(); the audio
    /// thread stands still meanwhile.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetActive(void* face, Steinberg_TBool state) {
        Plugin& plugin = Of<Plugin>(face);
        if (!state) {
            return Steinberg_kResultOk;
        }
        plugin.TakeMail();
        const int place = plugin.wanted_place_.load(std::memory_order_relaxed);
        const bool bypassed = plugin.wanted_bypass_.load(std::memory_order_relaxed);
        plugin.ResolvePlace(place);
        try {
            plugin.pedal_.PowerUp(static_cast<float>(plugin.sample_rate()), place, PluginBoard(), !bypassed, plugin.bank_, kPlaces);
        } catch (...) {
            return Steinberg_kOutOfMemory;
        }
        plugin.tap_monitor_.Reset();
        plugin.asked_place_ = place;
        plugin.asking_ = false;
        plugin.reload_ = false;
        plugin.asked_bypass_ = bypassed;
        plugin.asking_effect_ = false;
        for (float& rate : plugin.sent_rate_) {
            rate = 0.0f;                            // the engine starts every modulation at its SPEED's pace
        }
        plugin.phase_due_ = plugin.rolling_;
        for (int control = 0; control < kControls; ++control) {
            plugin.position_[control] = plugin.wanted_position_[control].load(std::memory_order_relaxed);
        }
        plugin.expression_ = plugin.wanted_expression_.load(std::memory_order_relaxed);
        plugin.morph_engaged_ = false;                  // Morph holds nothing until it moves
        plugin.morph_now_ = (plugin.ExpressionMorphNow() ? plugin.wanted_expression_ : plugin.wanted_morph_).load(std::memory_order_relaxed);
        plugin.morph_last_value_ = plugin.morph_now_;
        plugin.morph_has_last_ = false;
        plugin.morph_on_song_ = false;
        plugin.morph_clock_ = 0;
        plugin.staged_first_ = 0;
        plugin.staged_count_ = 0;
        plugin.unbuilt_ = false;
        plugin.LoadPlaying(place);
        if (plugin.SendChanges()) {
            try {
                plugin.pedal_.Rest(0.25f);
            } catch (...) {
                return Steinberg_kOutOfMemory;
            }
        }
        plugin.level_now_ = plugin.LevelTarget();       // the level starts where it is to be: no glide at the start
        plugin.level_step_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.005 * static_cast<double>(plugin.sample_rate()))));
        plugin.Publish();
        plugin.ShowPlaying();
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetState(void* face, Steinberg_IBStream* state) {
        Plugin& plugin = Of<Plugin>(face);
        Kept kept;
        if (state == nullptr || !ReadState(state, kept)) {
            return Steinberg_kResultFalse;
        }
        plugin.wanted_place_.store(kept.place, std::memory_order_relaxed);
        plugin.wanted_bypass_.store(kept.bypassed, std::memory_order_relaxed);
        plugin.wanted_level_.store(kept.level_step, std::memory_order_relaxed);
        for (int control = 0; control < kControls; ++control) {
            plugin.wanted_position_[control].store(kept.position[control], std::memory_order_relaxed);
        }
        plugin.wanted_expression_.store(kept.expression, std::memory_order_relaxed);
        plugin.wanted_morph_.store(kept.compare.morph.position, std::memory_order_relaxed);
        plugin.TakeKept(kept);
        plugin.PostAll();
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetState(void* face, Steinberg_IBStream* state) {
        Plugin& plugin = Of<Plugin>(face);
        if (state == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        plugin.SyncAppliedMorph();                  // what is saved is what plays, also when the host told only the processor
        Kept kept;
        kept.place = plugin.wanted_place_.load(std::memory_order_relaxed);
        kept.scene = plugin.scene_[kept.place];
        kept.bypassed = plugin.wanted_bypass_.load(std::memory_order_relaxed);
        kept.level_step = plugin.wanted_level_.load(std::memory_order_relaxed);
        for (int control = 0; control < kControls; ++control) {
            kept.position[control] = plugin.wanted_position_[control].load(std::memory_order_relaxed);
            kept.control[control] = plugin.assignment_[control];
        }
        for (int place = 0; place < kPlaces; ++place) {
            if (plugin.edited_[place] || (IsUser(place) && place == kept.place)) {
                kept.edited_places.push_back(place);
                kept.edited_patches.push_back(plugin.bank_view_[place]);
                kept.edited_tempos.push_back(plugin.tempo_view_[place]);
                if (IsUser(place)) {
                    kept.named_places.push_back(place);
                    kept.names.push_back(plugin.UserName(place));
                }
            }
        }
        kept.sync = plugin.sync_base_;
        kept.compare = plugin.compare_;
        kept.expression = plugin.wanted_expression_.load(std::memory_order_relaxed);
        std::memcpy(kept.expression_marks, plugin.expression_marks_, sizeof(kept.expression_marks));
        kept.expression_morph = plugin.expression_morph_;
        return WriteState(state, kept) ? Steinberg_kResultOk : Steinberg_kResultFalse;
    }

    // ---- IAudioProcessor ------------------------------------------------------------------------------------------------------
    /// Stereo in, stereo out and nothing else: the pedal has two jacks each way.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetBusArrangements(void*, Steinberg_Vst_SpeakerArrangement* inputs, Steinberg_int32 input_count,
                                                                     Steinberg_Vst_SpeakerArrangement* outputs, Steinberg_int32 output_count) {
        const bool stereo = input_count == 1 && output_count == 1 && inputs != nullptr && outputs != nullptr
            && inputs[0] == Steinberg_Vst_SpeakerArr_kStereo && outputs[0] == Steinberg_Vst_SpeakerArr_kStereo;
        return stereo ? Steinberg_kResultTrue : Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetBusArrangement(void*, Steinberg_Vst_BusDirection, Steinberg_int32 index,
                                                                    Steinberg_Vst_SpeakerArrangement* arrangement) {
        if (index != 0 || arrangement == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        *arrangement = Steinberg_Vst_SpeakerArr_kStereo;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE CanProcessSampleSize(void*, Steinberg_int32 size) {
        return size == Steinberg_Vst_SymbolicSampleSizes_kSample32 ? Steinberg_kResultTrue : Steinberg_kResultFalse;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE GetLatencySamples(void*) { return 0; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetupProcessing(void* face, Steinberg_Vst_ProcessSetup* setup) {
        Plugin& plugin = Of<Plugin>(face);
        if (setup == nullptr || setup->symbolicSampleSize != Steinberg_Vst_SymbolicSampleSizes_kSample32 || !(setup->sampleRate >= 1000.0)) {
            return Steinberg_kResultFalse;
        }
        plugin.sample_rate_.store(static_cast<int>(setup->sampleRate + 0.5), std::memory_order_relaxed);
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetProcessing(void*, Steinberg_TBool) { return Steinberg_kResultOk; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Process(void* face, Steinberg_Vst_ProcessData* data) {
        return Of<Plugin>(face).Play(data);
    }
    /// Without end: a delay with FEEDBACK at 10 rings for ever, and the modulation runs whether sound comes in or not.
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE GetTailSamples(void*) { return Steinberg_Vst_kInfiniteTail; }

    // ---- IProcessContextRequirements: the host's tempo, its transport and where in the song it is (the notes) ---------------
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE GetProcessContextRequirements(void*) {
        return Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTempo | Steinberg_Vst_IProcessContextRequirements_Flags_kNeedProjectTimeMusic
            | Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTransportState
            | Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTimeSignature;   // Morph's sweeps in bars (0.7)
    }

    // ---- IEditController ----------------------------------------------------------------------------------------------------------
    /// The host shows the controller what it has just given the component. They are one here, and setState() has done
    /// all of it already; a host may rely on this call alone to set what the controller shows, so that is set again.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetComponentState(void* face, Steinberg_IBStream* state) {
        Plugin& plugin = Of<Plugin>(face);
        Kept kept;
        if (state == nullptr || !ReadState(state, kept)) {
            return Steinberg_kResultFalse;
        }
        plugin.TakeKept(kept);
        return Steinberg_kResultOk;
    }
    // UDMV v9 appends the Modern Dusk preference to v8 (Vintage zoom).
    // A legacy project reopens in its original mint palette; new instances start in Dusk.
    // Read and validate all layout indices before using them in the independent per-view zoom array.
    // 0.8: after v9's bytes, records known by their names, in any order - "GS01" (R-24), Snap to grid's step, its denominator
    // and 1 for triplets, written only when the step is not 1/16 straight; "MW01" (the author's decision 23), the number 0,
    // written only when the mod wheel is let go of Morph; "SP01" (UI-03) and the strip's tab, written only while the strip is
    // open under the window: 1 Macros, 2..6 Patterns, Randomize, Morph, Demos and Routing (UI-04); another number leaves it
    // closed. A view as 0.7 keeps it is byte for byte the same, and a reader that
    // does not know the records (0.6, 0.7) never reads that far. Without them, or with a value not known: 1/16, and the wheel
    // moves Morph. The host is told of the wheel when it changes, and always when a project has it off.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetControllerState(void* face, Steinberg_IBStream* state) {
        unsigned char bytes[60] = {};
        if (!state || !ReadBytes(state, bytes, 12) || std::memcmp(bytes, "UDMV", 4) != 0) {
            return Steinberg_kResultFalse;
        }
        const auto version = TakeNumber(bytes + 4);
        const unsigned last_layout = version >= 8 ? 4u : version >= 5 ? 3u : 2u;
        if (!version || (version >= 2 && (!ReadBytes(state, bytes + 12, 8) || TakeNumber(bytes + 12) > 1))
            || (version >= 3 && (!ReadBytes(state, bytes + 20, 4) || TakeNumber(bytes + 20) > 1))
            || (version >= 4 && (!ReadBytes(state, bytes + 24, 12) || TakeNumber(bytes + 24) > last_layout
                || TakeNumber(bytes + 28) > last_layout || TakeNumber(bytes + 24) == TakeNumber(bytes + 28)))
            || (version >= 5 && !ReadBytes(state, bytes + 36, 4))
            || (version >= 6 && (!ReadBytes(state, bytes + 40, 4) || TakeNumber(bytes + 40) > 1))
            || (version >= 7 && (!ReadBytes(state, bytes + 44, 8)
                || !MotionSettings::Valid(MotionSetting::Speed, TakeNumber(bytes + 44))
                || !MotionSettings::Valid(MotionSetting::Brightness, TakeNumber(bytes + 48))))
            || (version >= 8 && !ReadBytes(state, bytes + 52, 4))
            || (version >= 9 && (!ReadBytes(state, bytes + 56, 4) || TakeNumber(bytes + 56) > 2))) {
            return Steinberg_kResultFalse;
        }
        const UiMode mode = version >= 4 ? static_cast<UiMode>(TakeNumber(bytes + 24))
                                        : TakeNumber(bytes + 12) ? UiMode::Wide : UiMode::Compact;
        const UiMode previous = version >= 4 ? static_cast<UiMode>(TakeNumber(bytes + 28))
                                            : mode == UiMode::Compact ? UiMode::Wide : UiMode::Compact;
        Plugin& plugin = Of<Plugin>(face);
        plugin.theme_ = version >= 9 ? TakeNumber(bytes + 56) : 0u;     // 2, Atavachron, from 0.4.0 (0.3 refuses it)
        plugin.tooltips_ = version < 3 || TakeNumber(bytes + 20) != 0;
        plugin.flow_.Set(version < 6 || TakeNumber(bytes + 40) != 0);
        plugin.motion_ = version >= 7 ? MotionSettings{static_cast<int>(TakeNumber(bytes + 44)), static_cast<int>(TakeNumber(bytes + 48))}
                                      : MotionSettings{};
        plugin.set_view_zoom(UiMode::Compact, TakeFloat(bytes + 8));
        plugin.set_view_zoom(UiMode::Wide, version >= 2 ? TakeFloat(bytes + 16) : 1.0f);
        plugin.set_view_zoom(UiMode::Matrix, version >= 4 ? TakeFloat(bytes + 32) : 1.0f);
        plugin.set_view_zoom(UiMode::Modern, version >= 5 ? TakeFloat(bytes + 36) : 1.0f);
        plugin.set_view_zoom(UiMode::Vintage, version >= 8 ? TakeFloat(bytes + 52) : 1.0f);
        plugin.RememberView(mode, previous);
        int denominator = 16;
        bool triplet = false, wheel = true;
        int strip = 0;
        unsigned char record[kGridBytes] = {};
        while (version >= 9 && ReadBytes(state, record, 4)) {
            if (std::memcmp(record, "GS01", 4) == 0 && ReadBytes(state, record + 4, kGridBytes - 4)) {
                if (KnownGrid(TakeNumber(record + 4)) && TakeNumber(record + 8) <= 1) {
                    denominator = static_cast<int>(TakeNumber(record + 4));
                    triplet = TakeNumber(record + 8) == 1;
                }
            } else if (std::memcmp(record, "MW01", 4) == 0 && ReadBytes(state, record + 4, kWheelBytes - 4)) {
                wheel = TakeNumber(record + 4) != 0;
            } else if (std::memcmp(record, "SP01", 4) == 0 && ReadBytes(state, record + 4, kStripBytes - 4)) {
                const std::uint32_t tab = TakeNumber(record + 4);
                strip = tab <= static_cast<std::uint32_t>(kStripTabs) ? static_cast<int>(tab) : 0;
            } else {
                break;                              // not a record of this version: nothing after it is known either
            }
        }
        plugin.grid_denominator_ = denominator;
        plugin.grid_triplet_ = triplet;
        plugin.set_strip_tab(strip);
        if (wheel != plugin.mod_wheel() || !wheel) plugin.SetModWheel(wheel);
        return Steinberg_kResultOk;
    }
    static constexpr int kGridBytes = 12, kWheelBytes = 8, kStripBytes = 8;
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetControllerState(void* face, Steinberg_IBStream* state) {
        if (!state) {
            return Steinberg_kInvalidArgument;
        }
        const Plugin& plugin = Of<Plugin>(face);
        unsigned char bytes[60] = {'U', 'D', 'M', 'V'};
        PutNumber(bytes + 4, 9);
        PutFloat(bytes + 8, plugin.view_zoom(UiMode::Compact));
        PutNumber(bytes + 12, plugin.mode() == UiMode::Compact ? 0 : 1);
        PutFloat(bytes + 16, plugin.view_zoom(UiMode::Wide));
        PutNumber(bytes + 20, plugin.tooltips() ? 1 : 0);
        PutNumber(bytes + 24, static_cast<unsigned>(plugin.mode()));
        PutNumber(bytes + 28, static_cast<unsigned>(plugin.previous_mode()));
        PutFloat(bytes + 32, plugin.view_zoom(UiMode::Matrix));
        PutFloat(bytes + 36, plugin.view_zoom(UiMode::Modern));
        PutNumber(bytes + 40, plugin.flow_.Enabled() ? 1 : 0);
        PutNumber(bytes + 44, plugin.motion_.speed);
        PutNumber(bytes + 48, plugin.motion_.brightness);
        PutFloat(bytes + 52, plugin.view_zoom(UiMode::Vintage));
        PutNumber(bytes + 56, plugin.theme());
        Steinberg_int32 written = 0;
        if (state->lpVtbl->write(state, bytes, sizeof(bytes), &written) != Steinberg_kResultOk || written != sizeof(bytes)) {
            return Steinberg_kResultFalse;
        }
        // The step at first and the wheel on Morph: nothing more, as 0.7 writes it.
        if (plugin.grid_denominator_ != 16 || plugin.grid_triplet_) {
            unsigned char grid[kGridBytes] = {'G', 'S', '0', '1'};
            PutNumber(grid + 4, static_cast<std::uint32_t>(plugin.grid_denominator_));
            PutNumber(grid + 8, plugin.grid_triplet_ ? 1u : 0u);
            if (state->lpVtbl->write(state, grid, kGridBytes, &written) != Steinberg_kResultOk || written != kGridBytes) {
                return Steinberg_kResultFalse;
            }
        }
        if (!plugin.mod_wheel()) {
            unsigned char wheel[kWheelBytes] = {'M', 'W', '0', '1'};    // ... and the number 0
            if (state->lpVtbl->write(state, wheel, kWheelBytes, &written) != Steinberg_kResultOk || written != kWheelBytes) {
                return Steinberg_kResultFalse;
            }
        }
        if (plugin.strip_tab() != 0) {
            unsigned char strip[kStripBytes] = {'S', 'P', '0', '1'};
            PutNumber(strip + 4, static_cast<std::uint32_t>(plugin.strip_tab()));
            if (state->lpVtbl->write(state, strip, kStripBytes, &written) != Steinberg_kResultOk || written != kStripBytes) {
                return Steinberg_kResultFalse;
            }
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE GetParameterCount(void*) { return kHostParameterCount; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetParameterInfo(void* face, Steinberg_int32 index, Steinberg_Vst_ParameterInfo* info) {
        if (index < 0 || index >= kHostParameterCount || info == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        std::memset(info, 0, sizeof(*info));
        info->unitId = Steinberg_Vst_kRootUnitId;
        info->defaultNormalizedValue = 0.0;
        PutText(info->units, "");
        if (index == 0) {
            info->id = kPatchParameter;
            PutText(info->title, "Patch");
            PutText(info->shortTitle, "Patch");
            info->stepCount = kPlaces - 1;
            info->flags = Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate | Steinberg_Vst_ParameterInfo_ParameterFlags_kIsList;
        } else if (index == 1) {
            // The host's bypass: one of its kind, a switch - and nothing else may be said of it but that it can be
            // automated (the SDK's validator insists).
            info->id = kBypassParameter;
            PutText(info->title, "Bypass");
            PutText(info->shortTitle, "Bypass");
            info->stepCount = 1;
            info->flags = Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate | Steinberg_Vst_ParameterInfo_ParameterFlags_kIsBypass;
        } else if (index == 2) {
            // LEVEL: decibels in steps of 0.5, 0 dB where a new plug-in starts.
            info->id = kLevelParameter;
            PutText(info->title, "Level");
            PutText(info->shortTitle, "Level");
            PutText(info->units, "dB");
            info->stepCount = kLevelSteps - 1;
            info->defaultNormalizedValue = NormalizedOfLevelStep(kLevelZeroStep);
            info->flags = Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate;
        } else if (index >= kParameterCount + 2) {
            // A program change and its bank (0.8, 3.1): Program a program change, not automated, in the root unit - whose
            // program list is MIDI's 128, the factory's 90 first; CC0's and CC32's as CC70's, 0 at first.
            const int which = index - kParameterCount - 2;
            info->id = which == 0 ? kProgramParameter : (which == 1 ? kBankByCc0Parameter : kBankLowByCc32Parameter);
            PutText(info->title, which == 0 ? "Program" : (which == 1 ? "Bank by CC0" : "Bank LSB by CC32"));
            PutText(info->shortTitle, which == 0 ? "Program" : (which == 1 ? "CC0" : "CC32"));
            info->stepCount = which == 0 ? kPrograms - 1 : 127;
            info->defaultNormalizedValue = 0.0;
            info->flags = which == 0 ? Steinberg_Vst_ParameterInfo_ParameterFlags_kIsProgramChange : 0;
        } else if (index >= kParameterCount) {
            // CC70's and CC71's (0.8): a preset by its number, for a MIDI controller - not to be automated.
            const bool user = index == kParameterCount + 1;
            info->id = user ? kUserByCcParameter : kFactoryByCcParameter;
            PutText(info->title, user ? "User preset by CC71" : "Factory preset by CC70");
            PutText(info->shortTitle, user ? "CC71" : "CC70");
            info->stepCount = 127;
            info->defaultNormalizedValue = 1.0;
            info->flags = 0;
        } else if (index == kParameterCount - 1) {
            // Morph (0.7): from A to B, 0..1 without steps. Each end is a sound the user captured (or a demo's).
            info->id = kMorphParameter;
            PutText(info->title, "Morph");
            PutText(info->shortTitle, "Morph");
            PutText(info->units, "%");
            info->stepCount = 0;
            info->defaultNormalizedValue = 0.0;
            info->flags = Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate;
        } else if (index == kParameterCount - 2) {
            // Expression: a pedal, 0..1 without steps, the patch as it is kept at its middle. What it moves follows the
            // patch, so its text says that, not its title (which a host keeps).
            info->id = kExpressionParameter;
            PutText(info->title, "Expression");
            PutText(info->shortTitle, "Expr");
            PutText(info->units, "%");
            info->stepCount = 0;
            info->defaultNormalizedValue = 0.5;
            info->flags = Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate;
        } else {
            // A control: no steps, 0..1. Its title names what it is assigned to (the host is told when that changes).
            const int control = index - 3;
            const Plugin& plugin = Of<Plugin>(face);
            info->id = kFirstControlParameter + static_cast<Steinberg_Vst_ParamID>(control);
            wchar_t title[128];
            const ud::ControlSetting& setting = plugin.assignment_[control];
            if (setting.target == ud::ControlTarget::Off) {
                WideFormat(title, 128, L"Control %d", control + 1);
            } else if (IsMacro(setting)) {
                WideFormat(title, 128, L"Control %d: %ls", control + 1, MacroName(control, plugin.shown_place(), setting.band));
            } else if (OfPatch(FieldOf(setting.target))) {
                WideFormat(title, 128, L"Control %d: %ls", control + 1, NameOf(FieldOf(setting.target)));
            } else {
                WideFormat(title, 128, L"Control %d: B%d %ls", control + 1, static_cast<int>(setting.band), NameOf(FieldOf(setting.target)));
            }
            PutWide(info->title, 128, title);
            wchar_t short_title[16];
            WideFormat(short_title, 16, L"Ctl %d", control + 1);
            PutWide(info->shortTitle, 128, short_title);
            info->stepCount = 0;
            info->flags = Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate;
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetParamStringByValue(void* face, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue normalized,
                                                                        Steinberg_Vst_TChar* text) {
        const bool control = IsControlParameter(id);
        if ((id == kProgramParameter || IsBankByCc(id)) && text != nullptr) {
            // A program: its name in the program list. A bank: its number.
            if (id == kProgramParameter) {
                PutWide(text, 128, Of<Plugin>(face).ProgramName(ProgramOf(normalized)).c_str());
            } else {
                char number[8];
                std::snprintf(number, sizeof(number), "%d", CcOf(normalized));
                PutText(text, 128, number);
            }
            return Steinberg_kResultOk;
        }
        if ((id != kPatchParameter && id != kBypassParameter && id != kLevelParameter && !control && id != kExpressionParameter
             && id != kMorphParameter && !IsPresetByCc(id)) || text == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        if (IsPresetByCc(id)) {                     // the preset the value chooses, as Patch names it; None
            const int place = PlaceOfPresetCc(id, normalized);
            if (place < 0) {
                PutText(text, 128, "None");
            } else {
                PutWide(text, 128, Of<Plugin>(face).Label(place).c_str());
            }
            return Steinberg_kResultOk;
        }
        if (id == kMorphParameter) {                // "A", "37%", "B"; "—" while it has no two ends
            const float t = PositionOfNormalized(normalized);
            wchar_t wide[16];
            if (!Of<Plugin>(face).Morph().Ready()) WideFormat(wide, 16, L"\u2014");
            else if (Of<Plugin>(face).ExpressionMorphShown()) WideFormat(wide, 16, L"by Expression");
            else if (t <= 0.0f) WideFormat(wide, 16, L"A");
            else if (t >= 1.0f) WideFormat(wide, 16, L"B");
            else WideFormat(wide, 16, L"%d%%", Within(Whole(100.0f * t), 1, 99));
            PutWide(text, 128, wide);
            return Steinberg_kResultOk;
        }
        if (id == kExpressionParameter) {
            const Plugin& plugin = Of<Plugin>(face);
            wchar_t wide[96];
            if (plugin.ExpressionMorphShown()) {
                WideFormat(wide, 96, L"Morph %d%%", static_cast<int>(std::floor(100.0 * PositionOfNormalized(normalized) + 0.5)));
                PutWide(text, 128, wide);
                return Steinberg_kResultOk;
            }
            ExpressionText(plugin.expression_plan(plugin.shown_place()), plugin.shown_place(), PositionOfNormalized(normalized), wide, 96);
            PutWide(text, 128, wide);
            return Steinberg_kResultOk;
        }
        if (control) {
            wchar_t wide[64];
            const double position = normalized > 0.0 ? (normalized < 1.0 ? normalized : 1.0) : 0.0;
            ControlText(Of<Plugin>(face).assignment_[id - kFirstControlParameter], position, wide, 64);
            PutWide(text, 128, wide);
            return Steinberg_kResultOk;
        }
        if (id == kBypassParameter) {
            PutText(text, 128, BypassOf(normalized) ? "On" : "Off");
            return Steinberg_kResultOk;
        }
        if (id == kLevelParameter) {
            char level[24];
            LevelText(LevelStepOf(normalized), level, sizeof(level));
            PutText(text, 128, level);
            return Steinberg_kResultOk;
        }
        PutWide(text, 128, Of<Plugin>(face).Label(PlaceOf(normalized)).c_str());
        return Steinberg_kResultOk;
    }
    /// The patch: "45", "U12", or a whole label as GetParamStringByValue gives it - what counts is the number in front;
    /// the original's number is read too ("533", "011", "011d" - a name of 0.2.0's). The bypass: "On" or "Off". LEVEL: "-3.5", "-3.5 dB", "+2 dB" ... A control:
    /// its text as GetParamStringByValue writes it, or a number alone - a value of what it is assigned to, or with "%"
    /// (and for a control assigned to nothing) where it stands.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetParamValueByString(void* face, Steinberg_Vst_ParamID id, Steinberg_Vst_TChar* text,
                                                                        Steinberg_Vst_ParamValue* normalized) {
        const bool control = IsControlParameter(id);
        if (id == kProgramParameter && text != nullptr && normalized != nullptr) {
            // An empty program by its number in the list - "91 (empty)" or "91" ... "128"; any other text a preset read as
            // Patch reads it: if it is the factory's, the program that chooses it in bank 0.
            int at = 0;
            while (text[at] == u' ') {
                ++at;
            }
            int number = 0, digits = 0;
            for (; text[at] >= u'0' && text[at] <= u'9' && digits < 4; ++at, ++digits) {
                number = number * 10 + static_cast<int>(text[at] - u'0');
            }
            while (text[at] == u' ') {
                ++at;
            }
            const char16_t empty[] = u"(empty)";
            bool says_empty = true;
            for (int sign = 0; sign < 7 && says_empty; ++sign) {
                says_empty = text[at + sign] == empty[sign];
            }
            if (says_empty) {
                at += 7;
                while (text[at] == u' ') {
                    ++at;
                }
            }
            if (digits > 0 && number > kFactoryPlaces && number <= kPrograms && text[at] == 0) {
                *normalized = static_cast<double>(number - 1) / (kPrograms - 1);
                return Steinberg_kResultOk;
            }
            Steinberg_Vst_ParamValue patch = 0.0;
            if (GetParamValueByString(face, kPatchParameter, text, &patch) != Steinberg_kResultOk) {
                return Steinberg_kResultFalse;
            }
            for (int program = 0; program < kFactoryPlaces; ++program) {
                if (PlaceOfProgramChange(0, program) == PlaceOf(patch)) {
                    *normalized = static_cast<double>(program) / (kPrograms - 1);
                    return Steinberg_kResultOk;
                }
            }
            return Steinberg_kResultFalse;
        }
        if (IsBankByCc(id) && text != nullptr && normalized != nullptr) {
            // A bank: a number 0..127.
            int at = 0;
            while (text[at] == u' ') {
                ++at;
            }
            int number = 0, digits = 0;
            for (; text[at] >= u'0' && text[at] <= u'9' && digits < 4; ++at, ++digits) {
                number = number * 10 + static_cast<int>(text[at] - u'0');
            }
            while (text[at] == u' ') {
                ++at;
            }
            if (digits == 0 || text[at] != 0 || number > 127) {
                return Steinberg_kResultFalse;
            }
            *normalized = number / 127.0;
            return Steinberg_kResultOk;
        }
        if ((id != kPatchParameter && id != kBypassParameter && id != kLevelParameter && !control && id != kExpressionParameter
             && id != kMorphParameter && !IsPresetByCc(id)) || text == nullptr || normalized == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        if (IsPresetByCc(id)) {                     // "None"; otherwise a preset read as Patch reads it, if it is of this kind
            int at = 0;
            while (text[at] == u' ') {
                ++at;
            }
            const char16_t none[] = u"none";
            bool is_none = true;
            for (int sign = 0; sign < 4; ++sign) {
                const char16_t letter = text[at + sign] >= u'A' && text[at + sign] <= u'Z' ? static_cast<char16_t>(text[at + sign] + 32) : text[at + sign];
                is_none = is_none && letter == none[sign];
            }
            if (is_none) {
                *normalized = 1.0;
                return Steinberg_kResultOk;
            }
            Steinberg_Vst_ParamValue patch = 0.0;
            if (GetParamValueByString(face, kPatchParameter, text, &patch) != Steinberg_kResultOk) {
                return Steinberg_kResultFalse;
            }
            const int place = PlaceOf(patch);
            const bool user = place >= kFactoryPlaces;
            if (user != (id == kUserByCcParameter)) {
                return Steinberg_kResultFalse;
            }
            *normalized = static_cast<double>(user ? place - kFactoryPlaces : place) / 127.0;
            return Steinberg_kResultOk;
        }
        if (id == kMorphParameter) {                // "A" and "B" too; any other text as Expression's: a percentage
            int at = 0;
            while (text[at] == u' ') {
                ++at;
            }
            if ((text[at] == u'A' || text[at] == u'a' || text[at] == u'B' || text[at] == u'b') && (text[at + 1] == 0 || text[at + 1] == u' ')) {
                *normalized = text[at] == u'A' || text[at] == u'a' ? 0.0 : 1.0;
                return Steinberg_kResultOk;
            }
        }
        if (id == kExpressionParameter || id == kMorphParameter) {
            // "63", "63%", "Tape Speed 63%": the first number, a percentage of the pedal's travel.
            int at = 0;
            while (text[at] != 0 && !(text[at] >= u'0' && text[at] <= u'9') && text[at] != u'.') {
                ++at;
            }
            double number = 0.0, scale = 1.0;
            int digits = 0;
            bool point = false;
            for (; (text[at] >= u'0' && text[at] <= u'9') || (text[at] == u'.' && !point); ++at) {
                if (text[at] == u'.') {
                    point = true;
                    continue;
                }
                ++digits;
                if (point) {
                    scale *= 0.1;
                    number += (text[at] - u'0') * scale;
                } else {
                    number = number * 10.0 + (text[at] - u'0');
                }
            }
            if (digits == 0 || number > 100.0) {
                return Steinberg_kResultFalse;
            }
            *normalized = number / 100.0;
            return Steinberg_kResultOk;
        }
        if (control) {
            float position = 0.0f;
            if (!ControlPositionOfText(Of<Plugin>(face).assignment_[id - kFirstControlParameter], text, position)) {
                return Steinberg_kResultFalse;
            }
            *normalized = position;
            return Steinberg_kResultOk;
        }
        if (id == kBypassParameter) {
            bool bypassed = false;
            if (!BypassOfText(text, bypassed)) {
                return Steinberg_kResultFalse;
            }
            *normalized = bypassed ? 1.0 : 0.0;
            return Steinberg_kResultOk;
        }
        if (id == kLevelParameter) {
            int step = 0;
            if (!LevelStepOfText(text, step)) {
                return Steinberg_kResultFalse;
            }
            *normalized = NormalizedOfLevelStep(step);
            return Steinberg_kResultOk;
        }
        int at = 0;
        while (text[at] == u' ') {
            ++at;
        }
        const bool user = text[at] == u'U' || text[at] == u'u';
        if (user) {
            ++at;
        }
        int number = 0, digits = 0;
        for (; text[at] >= u'0' && text[at] <= u'9' && digits < 4; ++at, ++digits) {
            number = number * 10 + (text[at] - u'0');
        }
        // 1..90: the patch counted in the list, as the window shows it; with a leading zero or three figures, the
        // original's number (011, 533 - and "011d", a name of 0.2.0's).
        // U1 .. U90: the user's patches.
        const bool original = !user && (digits >= 3 || (digits > 0 && text[at - digits] == u'0'));
        int place = -1;
        if (digits > 0 && user) {
            place = number >= 1 && number <= kUserPlaces ? kFactoryPlaces + number - 1 : -1;
        } else if (digits > 0) {
            place = original ? ud::PedalPlace(ud::kPedalPatches, number) : (number >= 1 && number <= kFactoryPlaces ? number - 1 : -1);
        }
        if (place < 0) {
            return Steinberg_kResultFalse;
        }
        *normalized = NormalizedOf(place);
        return Steinberg_kResultOk;
    }
    static Steinberg_Vst_ParamValue SMTG_STDMETHODCALLTYPE NormalizedParamToPlain(void*, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue normalized) {
        if (id == kBypassParameter) {
            return BypassOf(normalized) ? 1.0 : 0.0;
        }
        if (id == kLevelParameter) {
            return static_cast<double>(DbOfLevelStep(LevelStepOf(normalized)));
        }
        if (IsPresetByCc(id) || IsBankByCc(id)) {
            return static_cast<double>(CcOf(normalized));
        }
        if (id == kProgramParameter) {
            return static_cast<double>(ProgramOf(normalized));
        }
        return id == kPatchParameter ? static_cast<double>(PlaceOf(normalized)) : normalized;
    }
    static Steinberg_Vst_ParamValue SMTG_STDMETHODCALLTYPE PlainParamToNormalized(void*, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue plain) {
        if (id == kBypassParameter) {
            return plain >= 0.5 ? 1.0 : 0.0;
        }
        if (id == kLevelParameter) {
            return NormalizedOfLevelStep(LevelStepOfDb(plain));
        }
        if (IsPresetByCc(id) || IsBankByCc(id)) {
            return (plain < 0.0 ? 0.0 : (plain > 127.0 ? 127.0 : plain)) / 127.0;
        }
        if (id == kProgramParameter) {
            return (plain < 0.0 ? 0.0 : (plain > kPrograms - 1 ? kPrograms - 1 : plain)) / (kPrograms - 1);
        }
        if (id != kPatchParameter) {
            return plain;
        }
        const double place = plain < 0.0 ? 0.0 : (plain > kPlaces - 1 ? kPlaces - 1 : plain);
        return place / static_cast<double>(kPlaces - 1);
    }
    static Steinberg_Vst_ParamValue SMTG_STDMETHODCALLTYPE GetParamNormalized(void* face, Steinberg_Vst_ParamID id) {
        const Plugin& plugin = Of<Plugin>(face);
        if (IsPresetByCc(id)) {
            return plugin.by_cc_shown_[id == kUserByCcParameter ? 1 : 0].load(std::memory_order_relaxed);
        }
        if (id == kProgramParameter || IsBankByCc(id)) {
            return plugin.program_shown_[id == kProgramParameter ? 0 : (id == kBankByCc0Parameter ? 1 : 2)].load(std::memory_order_relaxed);
        }
        if (IsControlParameter(id)) {
            return plugin.shown_position(static_cast<int>(id - kFirstControlParameter));
        }
        if (id == kExpressionParameter) {
            return plugin.shown_expression();
        }
        if (id == kMorphParameter) {
            return plugin.morph_position();
        }
        if (id == kBypassParameter) {
            return plugin.shown_bypass() ? 1.0 : 0.0;
        }
        if (id == kLevelParameter) {
            return NormalizedOfLevelStep(plugin.shown_level());
        }
        return id == kPatchParameter ? NormalizedOf(plugin.shown_place()) : 0.0;
    }
    /// The host tells the controller where a parameter stands (automation that plays, a value typed in, its bypass
    /// button). The processor hears of the same through process(): this one only moves what the window shows.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetParamNormalized(void* face, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue normalized) {
        Plugin& plugin = Of<Plugin>(face);
        if (IsPresetByCc(id)) {                     // where the host's CC stands: the processor chooses the preset
            plugin.by_cc_shown_[id == kUserByCcParameter ? 1 : 0].store(normalized, std::memory_order_relaxed);
        } else if (id == kProgramParameter || IsBankByCc(id)) {     // the same with a program change and its bank
            plugin.program_shown_[id == kProgramParameter ? 0 : (id == kBankByCc0Parameter ? 1 : 2)].store(normalized, std::memory_order_relaxed);
        } else if (id == kPatchParameter) {
            if (PlaceOf(normalized) != plugin.shown_place()) {
                plugin.ClearSolo();
            }
            plugin.shown_place_.store(PlaceOf(normalized), std::memory_order_relaxed);
        } else if (id == kBypassParameter) {
            if (BypassOf(normalized)) {
                plugin.ClearSolo();
            }
            plugin.shown_bypass_.store(BypassOf(normalized), std::memory_order_relaxed);
        } else if (id == kLevelParameter) {
            plugin.shown_level_.store(LevelStepOf(normalized), std::memory_order_relaxed);
        } else if (IsControlParameter(id)) {
            plugin.shown_position_[id - kFirstControlParameter].store(PositionOfNormalized(normalized), std::memory_order_relaxed);
        } else if (id == kExpressionParameter) {
            plugin.shown_expression_.store(PositionOfNormalized(normalized), std::memory_order_relaxed);
            if (plugin.ExpressionMorphShown() && PositionOfNormalized(normalized) != plugin.morph_position()) {
                plugin.MirrorMorph(PositionOfNormalized(normalized), false);   // where Morph stands: nothing moves, an edit stays
            }
        } else if (id == kMorphParameter) {
            // Automation that plays: shown, not an edit. A value where Morph stands moves nothing: an edit by hand stays.
            if (!plugin.ExpressionMorphShown() && PositionOfNormalized(normalized) != plugin.morph_position()) {
                plugin.MirrorMorph(PositionOfNormalized(normalized), false);
            }
        } else {
            return Steinberg_kInvalidArgument;
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetComponentHandler(void* face, Steinberg_Vst_IComponentHandler* handler) {
        Plugin& plugin = Of<Plugin>(face);
        if (handler != nullptr) {
            handler->lpVtbl->addRef(handler);
        }
        if (plugin.handler_ != nullptr) {
            plugin.handler_->lpVtbl->release(plugin.handler_);
        }
        plugin.handler_ = handler;
        for (int lane = 0; lane < 2; ++lane) {      // what was told the old host is nothing to the new one
            plugin.told_open_[lane] = false;
        }
        if (!plugin.mod_wheel()) plugin.MidiMappingChanged();   // a project's view came before the handler
        return Steinberg_kResultOk;
    }
    static Steinberg_IPlugView* SMTG_STDMETHODCALLTYPE CreateView(void* face, Steinberg_FIDString name);

    // ---- IUnitInfo (0.8, 3.1): one unit, the root, whose program list is MIDI's 128 - for Program, a program change -------
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE GetUnitCount(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetUnitInfo(void*, Steinberg_int32 index, Steinberg_Vst_UnitInfo* info) {
        if (index != 0 || info == nullptr) {
            return Steinberg_kResultFalse;
        }
        std::memset(info, 0, sizeof(*info));
        info->id = Steinberg_Vst_kRootUnitId;
        info->parentUnitId = Steinberg_Vst_kNoParentUnitId;
        PutText(info->name, "Root");
        info->programListId = kProgramList;
        return Steinberg_kResultOk;
    }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE GetProgramListCount(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetProgramListInfo(void*, Steinberg_int32 index, Steinberg_Vst_ProgramListInfo* info) {
        if (index != 0 || info == nullptr) {
            return Steinberg_kResultFalse;
        }
        std::memset(info, 0, sizeof(*info));
        info->id = kProgramList;
        PutText(info->name, "Presets");
        info->programCount = kPrograms;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetProgramName(void* face, Steinberg_Vst_ProgramListID list, Steinberg_int32 index,
                                                                 Steinberg_Vst_String128 name) {
        if (list != kProgramList || index < 0 || index >= kPrograms || name == nullptr) {
            return Steinberg_kResultFalse;
        }
        PutWide(name, 128, Of<Plugin>(face).ProgramName(index).c_str());
        return Steinberg_kResultOk;
    }
    /// Program p's name: the factory's preset it chooses in bank 0, as Patch names it; "91 (empty)" ... "128 (empty)" after.
    std::wstring ProgramName(int program) const {
        if (program < kFactoryPlaces) {
            return Label(PlaceOfProgramChange(0, program));
        }
        wchar_t name[32];
        WideFormat(name, 32, L"%d (empty)", program + 1);
        return name;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetProgramInfo(void*, Steinberg_Vst_ProgramListID, Steinberg_int32, Steinberg_Vst_CString,
                                                                 Steinberg_Vst_String128) {
        return Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE HasProgramPitchNames(void*, Steinberg_Vst_ProgramListID, Steinberg_int32) {
        return Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetProgramPitchName(void*, Steinberg_Vst_ProgramListID, Steinberg_int32, Steinberg_int16,
                                                                      Steinberg_Vst_String128) {
        return Steinberg_kResultFalse;
    }
    static Steinberg_Vst_UnitID SMTG_STDMETHODCALLTYPE GetSelectedUnit(void*) { return Steinberg_Vst_kRootUnitId; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SelectUnit(void*, Steinberg_Vst_UnitID unit) {
        return unit == Steinberg_Vst_kRootUnitId ? Steinberg_kResultOk : Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetUnitByBus(void*, Steinberg_Vst_MediaType, Steinberg_Vst_BusDirection, Steinberg_int32,
                                                               Steinberg_int32, Steinberg_Vst_UnitID* unit) {
        if (unit == nullptr) {
            return Steinberg_kResultFalse;
        }
        *unit = Steinberg_Vst_kRootUnitId;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetUnitProgramData(void*, Steinberg_int32, Steinberg_int32, Steinberg_IBStream*) {
        return Steinberg_kResultFalse;
    }

    // ---- IMidiMapping (0.8): the host turns a MIDI CC on the MIDI input into a parameter's change ---------------------------
    // CC1 moves Morph only while the mod wheel is on it (the author's decision 23).
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetMidiControllerAssignment(void* face, Steinberg_int32 bus, Steinberg_int16 channel,
                                                                              Steinberg_Vst_CtrlNumber cc, Steinberg_Vst_ParamID* id) {
        if (id == nullptr || bus != 0 || channel < 0 || channel >= 16) {
            return Steinberg_kResultFalse;
        }
        const Steinberg_Vst_ParamID mapped = ParameterOfCc(cc);
        if (mapped == kNoParameter || (mapped == kMorphParameter && !Of<Plugin>(face).mod_wheel())) {
            return Steinberg_kResultFalse;
        }
        *id = mapped;
        return Steinberg_kResultOk;
    }

  private:
    /// A parameter moved in the window: begin, perform, end - one gesture.
    void TellHost(Steinberg_Vst_ParamID id, double value) { Gesture(id, value, true, true); }

    void Gesture(Steinberg_Vst_ParamID id, double value, bool begin, bool end) {
        if (id == kMorphParameter || id == kExpressionParameter) {
            // The window leads the lanes that move Morph while its gesture is open (SyncAppliedMorph); after it, until
            // the processor has heard the host since the gesture's last value (morph_lead_edits_).
            const int lane = id == kMorphParameter ? 0 : 1;
            told_open_[lane] = (told_open_[lane] || begin) && !end;
        }
        if (begin) {
            handler_->lpVtbl->beginEdit(handler_, id);
        }
        handler_->lpVtbl->performEdit(handler_, id, value);
        if (end) {
            handler_->lpVtbl->endEdit(handler_, id);
        }
    }

    /// The host is told that the project has changed where no parameter shows it - a patch edited, a control assigned
    /// or let go of (IComponentHandler2::setDirty) -, so that it asks to save it before it closes.
    void Dirty() {
        if (handler_ == nullptr) {
            return;
        }
        void* object = nullptr;
        if (handler_->lpVtbl->queryInterface(handler_, Steinberg_Vst_IComponentHandler2_iid, &object) == Steinberg_kResultOk && object != nullptr) {
            Steinberg_Vst_IComponentHandler2* handler = static_cast<Steinberg_Vst_IComponentHandler2*>(object);
            handler->lpVtbl->setDirty(handler, 1);
            handler->lpVtbl->release(handler);
        }
    }

    /// The host is to read the controls' titles again: what they are assigned to has changed.
    void TitlesChanged() {
        if (handler_ != nullptr) {
            handler_->lpVtbl->restartComponent(handler_, Steinberg_Vst_RestartFlags_kParamTitlesChanged);
        }
    }

    /// The host is to ask again what each CC moves (IMidiMapping): the mod wheel put on Morph or let go of it.
    void MidiMappingChanged() {
        if (handler_ != nullptr) {
            handler_->lpVtbl->restartComponent(handler_, Steinberg_Vst_RestartFlags_kMidiCCAssignmentChanged);
        }
    }
    void SetModWheel(bool on) {
        mod_wheel_.store(on, std::memory_order_relaxed);
        MidiMappingChanged();
    }

    void LetGoOfHost() {
        if (handler_ != nullptr) {
            handler_->lpVtbl->release(handler_);
            handler_ = nullptr;
        }
        if (context_ != nullptr) {
            context_->lpVtbl->release(context_);
            context_ = nullptr;
        }
    }

    // ---- the window's patches (the user-interface thread) ------------------------------------------------------------------

    /// The window's patch at `place` has changed - or with `controls` its controls - and goes to the audio thread.
    /// `dirty`: the host hears that the project has changed (not when only the user's bank has, by another plug-in).
    /// `mirror`: the patch only follows where Morph stands - no edit by hand. `tell`: new ends of Morph are told the host
    /// (not by Undo or Redo: they never move Morph).
    void Post(int place, bool controls, bool dirty = true, bool mirror = false, bool tell = true) {
        // If the last soloed tap is switched off, return to the mix instead of going silent.
        if (place == shown_place() && solo()) {
            unsigned enabled = 0;
            for (int band = 0; band < ud::kBands; ++band) {
                if (bank_view_[place].band[band].on) {
                    enabled |= 1u << band;
                }
            }
            solo_mask_.fetch_and(enabled, std::memory_order_relaxed);
        }
        if (place >= 0) {
            edited_[place] = Differs(place);
            SettleName(place);
            if (IsUser(place)) {
                auto& base = draft_base_[UserIndex(place)];
                if (!edited_[place]) base.reset();
                else if (!base) base = SavedSlot(place);
            }
        }
        latch_.Take();
        mail_.hold = compare_.hold;
        if (place >= 0) {
            mail_.bank[place] = bank_view_[place];
            mail_.tempo[place] = tempo_view_[place];
            mail_.changed[place / 64] |= std::uint64_t{1} << (place % 64);
            if (!mirror) {                          // a user's edit: it ends Morph's hold on the sound
                mail_.user_edited[place / 64] |= std::uint64_t{1} << (place % 64);
            }
        }
        const bool morph_changed = PutMorphMail();
        if (controls) {
            for (int control = 0; control < kControls; ++control) {
                mail_.control[control] = assignment_[control];
            }
            mail_.controls_changed = true;
        }
        PostExpressionPlan();
        mail_.edits = ++edits_;
        if ((place >= 0 && place == shown_place()) || morph_changed || morph_led_anew_) {
            morph_lead_edits_ = edits_;             // Morph put somewhere, its blend let go, or another lane moves it: the window leads
            morph_led_anew_ = false;
        }
        latch_.Give();
        if (morph_changed && tell) ParamValuesChanged();
        if (dirty) {
            Dirty();
        }
    }

    /// Both ends of Morph into the mail (under the latch), counted when they or the switches change: the audio thread
    /// then starts from where the window has Morph. So too when the window has put Morph somewhere else by a command -
    /// Capture, Use A/B, a demo (morph_jump_): the processor goes there, the host is told (Post). Undo and Redo put it
    /// nowhere: ends they bring back start where Morph is, and the host is not told. Not when Morph only follows a lane or
    /// the window's bar: those reach the processor as the host's points. True: changed.
    bool PutMorphMail() {
        const auto& m = compare_.morph;
        const auto& sent = mail_.morph;
        if (!morph_jump_ && SameSound(m.pin[0], sent.pin[0]) && SameSound(m.pin[1], sent.pin[1]) && m.switches == sent.switches) return false;
        morph_jump_ = false;
        mail_.morph = m;
        ++mail_.morph_serial;
        return true;
    }
    /// The host reads the parameters' values anew (Morph after its ends changed): not an edit, nothing to record.
    void ParamValuesChanged() {
        if (handler_ != nullptr) {
            handler_->lpVtbl->restartComponent(handler_, Steinberg_Vst_RestartFlags_kParamValuesChanged);
        }
    }

    void PostControls() { Post(-1, true); }

    /// A project's patches, controls and their positions, as the window has them (the audio thread: PostAll).
    void TakeKept(const Kept& kept) {
        ClearSolo();
        shown_place_.store(kept.place, std::memory_order_relaxed);
        shown_bypass_.store(kept.bypassed, std::memory_order_relaxed);
        shown_level_.store(kept.level_step, std::memory_order_relaxed);
        for (int control = 0; control < kControls; ++control) {
            shown_position_[control].store(kept.position[control], std::memory_order_relaxed);
            assignment_[control] = kept.control[control];
        }
        for (int place = 0; place < kPlaces; ++place) {
            bank_view_[place] = Stored(place);
            tempo_view_[place] = StoredTempo(place);
        }
        for (std::size_t index = 0; index < kept.edited_places.size(); ++index) {
            bank_view_[kept.edited_places[index]] = kept.edited_patches[index];
            tempo_view_[kept.edited_places[index]] = index < kept.edited_tempos.size() ? kept.edited_tempos[index] : Tempo{};
        }
        compare_ = kept.compare;
        for (int& id : scene_) id = 0;
        scene_[kept.place] = kept.scene;
        sync_base_ = kept.sync;
        shown_expression_.store(kept.expression, std::memory_order_relaxed);
        std::memcpy(expression_marks_, kept.expression_marks, sizeof(expression_marks_));
        expression_morph_ = kept.expression_morph;
        RefreshSync();
        ClearHistory();
        for (int index = 0; index < kUserPlaces; ++index) {
            kept_name_[index].clear();
            draft_base_[index].reset();
        }
        // The user patches the project brought keep their names - the project's -, also where this computer's bank holds
        // something else in their slots (3.10, LM-02).
        for (std::size_t index = 0; index < kept.named_places.size(); ++index) {
            kept_name_[UserIndex(kept.named_places[index])] = kept.names[index];
        }
        for (int place = 0; place < kPlaces; ++place) {
            edited_[place] = Differs(place);
            SettleName(place);
        }
        TitlesChanged();
    }

    /// Everything to the audio thread: every patch, the controls, and the patch to be chosen again.
    void PostAll() {
        latch_.Take();
        mail_.hold = compare_.hold;
        for (int place = 0; place < kPlaces; ++place) {
            mail_.bank[place] = bank_view_[place];
            mail_.tempo[place] = tempo_view_[place];
        }
        for (std::uint64_t& word : mail_.changed) {
            word = ~std::uint64_t{0};
        }
        for (int control = 0; control < kControls; ++control) {
            mail_.control[control] = assignment_[control];
        }
        mail_.controls_changed = true;
        mail_.reload = true;
        for (std::uint64_t& word : mail_.user_edited) {
            word = ~std::uint64_t{0};
        }
        mail_.morph = compare_.morph;
        ++mail_.morph_serial;
        PostExpressionPlan();
        mail_.edits = ++edits_;
        morph_lead_edits_ = edits_;                 // a project: the window leads until Morph moves in the processor
        latch_.Give();
    }

    /// What decides Expression's doing, into the mail (under the latch): the demos loaded and the marks EXP.
    void PostExpressionPlan() {
        for (int place = 0; place < kPlaces; ++place) {
            mail_.scene[place] = static_cast<std::uint8_t>(scene_[place]);
            mail_.expression_marks[place] = expression_marks_[place];
        }
        mail_.expression_morph = expression_morph_;
    }

    /// A user's bank, read or written: the user patches the window had not changed follow it; the others keep their
    /// changes. The host is told that the patches' names may have changed.
    void TakeBank(const UserBank& bank) {
        bool was_kept[kUserPlaces];
        for (int index = 0; index < kUserPlaces; ++index) {
            was_kept[index] = !edited_[kFactoryPlaces + index];
            if (!was_kept[index] && !draft_base_[index]) draft_base_[index] = user_.slot[index];
        }
        user_ = bank;
        for (int index = 0; index < kUserPlaces; ++index) {
            const int place = kFactoryPlaces + index;
            if (was_kept[index] && (!SamePatch(bank_view_[place], Stored(place)) || !SameTempo(tempo_view_[place], StoredTempo(place)))) {
                bank_view_[place] = Stored(place);
                tempo_view_[place] = StoredTempo(place);
                Post(place, false, false);
            } else {
                edited_[place] = Differs(place);
            }
            SettleName(place);                      // as the bank has it: it follows the bank, its name too
            if (!edited_[place]) draft_base_[index].reset();
        }
        if (handler_ != nullptr) {
            handler_->lpVtbl->restartComponent(handler_, Steinberg_Vst_RestartFlags_kParamValuesChanged);
        }
    }

    /// A control lets go of its parameter. What it gave a parameter stays, written into the patch the window shows -
    /// all but DELAY TIME's scale.
    void LetGo(int control, const Seen& seen) {
        const ud::ControlSetting setting = assignment_[control];
        assignment_[control] = ud::ControlSetting{};
        if (IsMacro(setting) || setting.target == ud::ControlTarget::Off || setting.target == ud::ControlTarget::Time || seen.place < 0) {
            return;
        }
        const Field field = FieldOf(setting.target);
        if ((Locks() & MixHold::Bit(field)) || (field == Field::DirectLevel && (Locks() & MixHold::Send))) return;
        const int band = OfPatch(field) ? 0 : static_cast<int>(setting.band) - 1;
        const float now = ValueOf(seen.patch, band, field);
        if (now != ValueOf(bank_view_[seen.place], band, field)) {
            SetValue(bank_view_[seen.place], band, field, now);
            Post(seen.place, false);
        }
    }

    // ---- the audio thread ---------------------------------------------------------------------------------------------------

    /// The patch, the bypass, LEVEL and the controls that automation, the window or the host's button ask for in this
    /// block. Only the last value of each counts: a change of patch takes the pedal some 30 ms, it is not a thing to do
    /// twice in one block - and the block is short enough for a bypass to come at its start (VST3 allows that, "audio
    /// block based").
    /// Morph's and Expression's queues are kept as they are (they live until process() returns): which of them moves
    /// Morph is known only once the window's mail is in (KeepMorphLane).
    void TakeChanges(Steinberg_Vst_IParameterChanges* changes) {
        morph_queue_ = nullptr;
        expression_queue_ = nullptr;
        if (changes == nullptr) {
            return;
        }
        Steinberg_Vst_IParamValueQueue* program = nullptr;
        Steinberg_Vst_IParamValueQueue* bank = nullptr;
        const Steinberg_int32 count = changes->lpVtbl->getParameterCount(changes);
        for (Steinberg_int32 index = 0; index < count; ++index) {
            Steinberg_Vst_IParamValueQueue* queue = changes->lpVtbl->getParameterData(changes, index);
            if (queue == nullptr) {
                continue;
            }
            const Steinberg_Vst_ParamID id = queue->lpVtbl->getParameterId(queue);
            if (id == kMorphParameter) {
                morph_queue_ = queue;
                continue;
            }
            if (id == kProgramParameter || id == kBankByCc0Parameter) {   // a program change and its bank: both at the end
                (id == kProgramParameter ? program : bank) = queue;
                continue;
            }
            if (id == kExpressionParameter) {
                expression_queue_ = queue;          // and its last value, as ever
            }
            if (id != kPatchParameter && id != kBypassParameter && id != kLevelParameter && !IsControlParameter(id) && id != kExpressionParameter
                && !IsPresetByCc(id)) {
                continue;
            }
            const Steinberg_int32 points = queue->lpVtbl->getPointCount(queue);
            Steinberg_int32 offset = 0;
            Steinberg_Vst_ParamValue value = 0.0;
            if (points > 0 && queue->lpVtbl->getPoint(queue, points - 1, &offset, &value) == Steinberg_kResultOk) {
                if (id == kPatchParameter) {
                    if (PlaceOf(value) != wanted_place_.load(std::memory_order_relaxed)) {
                        ClearSolo();
                    }
                    wanted_place_.store(PlaceOf(value), std::memory_order_relaxed);
                } else if (IsPresetByCc(id)) {
                    ChooseByMidi(PlaceOfPresetCc(id, value));     // CC70, CC71 (0.8)
                } else if (id == kBypassParameter) {
                    if (BypassOf(value)) {
                        ClearSolo();
                    }
                    wanted_bypass_.store(BypassOf(value), std::memory_order_relaxed);
                } else if (id == kLevelParameter) {
                    wanted_level_.store(LevelStepOf(value), std::memory_order_relaxed);
                } else if (id == kExpressionParameter) {
                    wanted_expression_.store(PositionOfNormalized(value), std::memory_order_relaxed);
                } else {
                    wanted_position_[id - kFirstControlParameter].store(PositionOfNormalized(value), std::memory_order_relaxed);
                }
            }
        }
        TakeProgram(program, bank);
    }

    /// A preset chosen by MIDI - CC70, CC71, a program change - is chosen as Patch's automation chooses it: the one playing
    /// again reloads nothing. The host is told Patch's new value with the block (ReportPatch); the window follows
    /// (FollowMidiPlace). -1: nothing.
    void ChooseByMidi(int place) {
        if (place < 0 || place == wanted_place_.load(std::memory_order_relaxed)) {
            return;
        }
        ClearSolo();
        wanted_place_.store(place, std::memory_order_relaxed);
        report_patch_ = place;
        midi_place_.store(place, std::memory_order_relaxed);
        midi_serial_.fetch_add(1, std::memory_order_release);
    }

    /// A program change (3.1): the block's last program, in the bank CC0 named last at its sample or before it; a CC0 later
    /// in the block names the bank of the next program. The bank holds until the next CC0, as MIDI has it.
    void TakeProgram(Steinberg_Vst_IParamValueQueue* program, Steinberg_Vst_IParamValueQueue* bank) {
        Steinberg_int32 program_at = -1;
        Steinberg_Vst_ParamValue program_value = 0.0;
        if (program != nullptr) {
            const Steinberg_int32 points = program->lpVtbl->getPointCount(program);
            if (points <= 0 || program->lpVtbl->getPoint(program, points - 1, &program_at, &program_value) != Steinberg_kResultOk) {
                program_at = -1;
            }
        }
        int bank_of_program = midi_bank_;
        if (bank != nullptr) {
            const Steinberg_int32 points = bank->lpVtbl->getPointCount(bank);
            for (Steinberg_int32 point = 0; point < points; ++point) {
                Steinberg_int32 offset = 0;
                Steinberg_Vst_ParamValue value = 0.0;
                if (bank->lpVtbl->getPoint(bank, point, &offset, &value) != Steinberg_kResultOk) {
                    continue;
                }
                midi_bank_ = CcOf(value);
                if (program_at >= 0 && offset <= program_at) {
                    bank_of_program = midi_bank_;
                }
            }
        }
        if (program_at >= 0) {
            ChooseByMidi(PlaceOfProgramChange(bank_of_program, ProgramOf(program_value)));
        }
    }

    /// A preset chosen by MIDI is told to the host as Patch's value, at the block's start (outputParameterChanges): its lane
    /// and the controller follow, as they do a preset chosen in the window.
    void ReportPatch(Steinberg_Vst_IParameterChanges* reported) {
        if (report_patch_ < 0) {
            return;
        }
        if (reported != nullptr) {
            const Steinberg_Vst_ParamID patch = kPatchParameter;
            Steinberg_int32 index = 0;
            Steinberg_Vst_IParamValueQueue* queue = reported->lpVtbl->addParameterData(reported, &patch, &index);
            if (queue != nullptr) {
                Steinberg_int32 point = 0;
                queue->lpVtbl->addPoint(queue, 0, NormalizedOf(report_patch_), &point);
            }
        }
        report_patch_ = -1;
    }

    /// The lane that moves Morph in this block: Morph's own - or, while Expression moves Morph (0.7), Expression's;
    /// Morph's own lane is not heard meanwhile. Chosen after the window's mail is taken, since a project recalled may
    /// switch it. Where the lane's last point leaves Morph is what the processor wants of it now.
    void KeepMorphLane() {
        const bool by_expression = ExpressionMorphNow();
        morph_lane_ = by_expression ? expression_queue_ : morph_queue_;
        morph_lane_points_ = morph_lane_ != nullptr ? morph_lane_->lpVtbl->getPointCount(morph_lane_) : 0;
        if (morph_lane_points_ < 0) {
            morph_lane_points_ = 0;
        }
        morph_window_point_ = false;
        Steinberg_int32 offset = 0;
        double value = 0.0;
        if (morph_lane_points_ > 0 && MorphPoint(morph_lane_points_ - 1, offset, value)) {
            if (!by_expression) {                   // Expression's own value was kept with the other parameters
                wanted_morph_.store(static_cast<float>(value), std::memory_order_relaxed);
            }
            morph_event_edits_ = edits_taken_;      // the lane spoke: for the window (SyncAppliedMorph)
        }
    }
    /// A call with no sound to play (a flush of parameters): the window's mail first, then Morph's lane - a point the
    /// host gives right after a project was recalled belongs to that project's Morph, not to the one before.
    void TakeWithoutSound() {
        if (pedal_.powered()) {
            const float_mode::Scope flushed(true);
            TakeMail();
        }
        KeepMorphLane();
    }
    /// Point `index` of Morph's lane in this block - or the window's value at its start, when no host moves Morph: its
    /// offset in the block and its value, within 0..1. False: there is no such point.
    bool MorphPoint(Steinberg_int32 index, Steinberg_int32& offset, double& value) const {
        if (morph_window_point_) {
            offset = 0;
            value = morph_window_value_;
            return index == 0;
        }
        Steinberg_Vst_ParamValue host = 0.0;
        if (morph_lane_ == nullptr || index < 0 || index >= morph_lane_points_
            || morph_lane_->lpVtbl->getPoint(morph_lane_, index, &offset, &host) != Steinberg_kResultOk) {
            return false;
        }
        value = host > 0.0 ? (host < 1.0 ? host : 1.0) : 0.0;
        return true;
    }
    Steinberg_int32 MorphPointCount() const { return morph_window_point_ ? 1 : morph_lane_points_; }
    /// What the processor wants of Morph now, by whichever lane moves it: for the window (SyncAppliedMorph).
    float MorphTarget() const {
        return (ExpressionMorphNow() ? wanted_expression_ : wanted_morph_).load(std::memory_order_relaxed);
    }
    /// Expression moves Morph (0.7): the switch is on and Morph has both ends - else Expression does what it always did.
    bool ExpressionMorphNow() const { return expression_morph_now_ && morph_audio_.Ready(); }
    /// What Expression shapes in what plays: nothing while it moves Morph; while Morph's blend holds the sound, the
    /// marks as the demo the blend belongs to has them, on Morph's grid (not the window's).
    ExpressionPlan PlayingPlan() const {
        if (ExpressionMorphNow()) {
            return ExpressionPlan{};
        }
        return PlanOf(asked_place_, morph_engaged_ ? morph_scene_ : scene_now_[asked_place_], marks_now_[asked_place_]);
    }

    // ---- Morph on the audio thread (0.7) ----------------------------------------------------------------------------
    // The blend is worked out on a grid of its own, about 5 ms, counted from the song's start while the transport rolls
    // (else from activation): the same sound whatever the host's block, offline or not. Between the host's points the
    // value goes in a straight line. While Morph stands still - no ends, or no value that differs - nothing of this
    // runs: what plays and what it costs are 0.6.1's.

    /// A request for the pedal: straight into its queue - or, while Morph holds the sound or something still waits,
    /// behind what waits (staged_). False: no room, ask again with the next block.
    bool AskPedal(const ud::Request& request) {
        if (!morph_engaged_ && staged_count_ == 0) {
            return pedal_.Ask(request);
        }
        if (staged_count_ == kStaged) {
            return false;
        }
        staged_[(staged_first_ + staged_count_) % kStaged] = request;
        ++staged_count_;
        return true;
    }
    /// The next request that waits, to the pedal - which takes it with the block that starts now. Not while it is
    /// changing patches: it takes nothing then.
    void HandStaged() {
        if (staged_count_ == 0 || pedal_.status().changing_patch) {
            return;
        }
        if (pedal_.Ask(staged_[staged_first_])) {
            staged_first_ = (staged_first_ + 1) % kStaged;
            --staged_count_;
        }
    }

    /// Samples between the grid's points: 256 at 44.1 and 48 kHz, twice that at 88.2 and 96, four times at 176.4 and 192.
    int MorphGrid() const {
        const int rate = sample_rate();
        return rate <= 50000 ? 256 : rate <= 100000 ? 512 : 1024;
    }
    /// True: Morph may move in this block - it has both ends and some value it is to take differs from where it stands.
    /// Values are compared as Morph keeps them, in float: a lane that stands still on 0.3 does not move it. Then the
    /// way through the block's points starts (MorphValueAt), on the grid's clock at the block's start (morph_way_clock_).
    bool MorphLive() {
        if (!morph_audio_.Ready()) {
            return false;
        }
        if (morph_lane_points_ == 0) {              // the window, with no host to hear it: a value from the block's start
            const float wanted = MorphTarget();
            if (wanted != static_cast<float>(morph_last_value_)) {
                morph_window_point_ = true;
                morph_window_value_ = wanted;
            }
        }
        bool moves = static_cast<float>(morph_last_value_) != morph_now_;
        const Steinberg_int32 count = MorphPointCount();
        for (Steinberg_int32 index = 0; index < count && !moves; ++index) {
            Steinberg_int32 offset = 0;
            double value = 0.0;
            moves = MorphPoint(index, offset, value) && static_cast<float>(value) != morph_now_;
        }
        if (moves) {
            morph_cursor_ = 0;
            morph_from_known_ = morph_has_last_;
            morph_from_at_ = morph_last_at_;
            morph_from_value_ = morph_last_value_;
            NextMorphPoint();
        }
        return moves;
    }
    /// The next point of the lane not reached yet, from the cursor on (a point the host cannot give is passed over).
    void NextMorphPoint() {
        const Steinberg_int32 count = MorphPointCount();
        morph_next_ = false;
        for (; morph_cursor_ < count; ++morph_cursor_) {
            Steinberg_int32 offset = 0;
            double value = 0.0;
            if (MorphPoint(morph_cursor_, offset, value)) {
                morph_next_ = true;
                morph_next_at_ = morph_way_clock_ + offset;
                morph_next_value_ = value;
                return;
            }
        }
    }
    /// Morph's value at sample `at` of the grid's clock: a straight line from the last point reached to the next - the
    /// first of the block from the last of the blocks before, when there is one. `at` only grows within a block: the
    /// cursor goes through the host's points once, as many as there are.
    double MorphValueAt(std::int64_t at) {
        while (morph_next_ && at >= morph_next_at_) {
            morph_from_known_ = true;
            morph_from_at_ = morph_next_at_;
            morph_from_value_ = morph_next_value_;
            ++morph_cursor_;
            NextMorphPoint();
        }
        if (!morph_next_ || !morph_from_known_ || morph_from_at_ >= morph_next_at_ || at <= morph_from_at_) {
            return morph_from_value_;
        }
        return morph_from_value_ + (morph_next_value_ - morph_from_value_) * static_cast<double>(at - morph_from_at_)
            / static_cast<double>(morph_next_at_ - morph_from_at_);
    }
    /// The last point of the block's lane is where the next block's way starts from.
    void KeepLastMorphPoint() {
        Steinberg_int32 offset = 0;
        double value = 0.0;
        const Steinberg_int32 count = MorphPointCount();
        if (count > 0 && MorphPoint(count - 1, offset, value)) {
            morph_has_last_ = true;
            morph_last_at_ = morph_way_clock_ + offset;
            morph_last_value_ = value;
        }
    }
    /// A point of the grid: the blend at Morph's value there, to the engine - when that value is new.
    void MorphAt(std::int64_t at) {
        const double value = MorphValueAt(at);
        const float t = static_cast<float>(value > 0.0 ? (value < 1.0 ? value : 1.0) : 0.0);
        if (t == morph_now_) {
            return;
        }
        morph_now_ = t;
        morph_event_edits_ = edits_taken_;          // Morph moved: for the window (SyncAppliedMorph)
        const MorphSound sound = BlendMorph(morph_audio_, t);
        morph_raw_ = sound.patch;
        morph_tempo_ = sound.tempo;
        morph_scene_ = sound.scene;
        morph_place_ = sound.place;
        morph_engaged_ = true;
        ResolveMorph();
        ReloadPlaying();
        SendChanges();
        SendTempo();
    }

    /// What the window has handed over: the patches it changed, the controls' parameters, a project loaded. Taken at
    /// the start of a block - unless the window is handing something over just then: then with the next.
    void TakeMail() {
        if (!latch_.Try()) {
            return;
        }
        const bool mix_changed = !mail_.hold.Same(mix_audio_);
        mix_audio_ = mail_.hold;
        if (mix_changed) {
            ResolvePlace(asked_place_);
            if (morph_engaged_) ResolveMorph();
        }
        bool reload_playing = mix_changed;
        for (int word = 0; word < (kPlaces + 63) / 64; ++word) {
            for (int bit = 0; bit < 64; ++bit) {
                const int place = word * 64 + bit;
                if ((mail_.changed[word] >> bit & 1u) != 0 && place < kPlaces) {
                    raw_[place] = mail_.bank[place];
                    tempo_[place] = mail_.tempo[place];
                    ResolvePlace(place);
                    reload_playing = reload_playing || place == asked_place_;
                    if (place == asked_place_ && (mail_.user_edited[word] >> bit & 1u) != 0) {
                        morph_engaged_ = false;     // edited by hand: the draft plays, until Morph moves again
                    }
                }
            }
            mail_.changed[word] = 0;
            mail_.user_edited[word] = 0;
        }
        if (mail_.morph_serial != morph_serial_now_) {
            morph_audio_ = mail_.morph;
            morph_serial_now_ = mail_.morph_serial;
            // New ends, or the window put Morph somewhere (Capture, Use A/B, a demo, Undo): Morph starts there, holds
            // nothing, and is wanted there - until the host's lane says otherwise.
            morph_now_ = morph_audio_.position;
            wanted_morph_.store(morph_now_, std::memory_order_relaxed);
            morph_last_value_ = morph_now_;
            morph_has_last_ = false;
            morph_engaged_ = false;
            reload_playing = true;
        }
        const bool controls_changed = mail_.controls_changed;
        if (controls_changed) {
            for (int control = 0; control < kControls; ++control) {
                control_[control] = mail_.control[control];
            }
            mail_.controls_changed = false;
        }
        reload_ = reload_ || mail_.reload;
        mail_.reload = false;
        if (mail_.expression_marks[asked_place_] != marks_now_[asked_place_] || mail_.scene[asked_place_] != scene_now_[asked_place_]) {
            reload_playing = true;
        }
        if (mail_.expression_morph != expression_morph_now_) {
            // Morph's source changes, Morph stays where it is: what moves it next goes on from there.
            expression_morph_now_ = mail_.expression_morph;
            wanted_morph_.store(morph_now_, std::memory_order_relaxed);
            morph_last_value_ = morph_now_;
            morph_has_last_ = false;
            reload_playing = true;
        }
        std::memcpy(marks_now_, mail_.expression_marks, sizeof(marks_now_));
        std::memcpy(scene_now_, mail_.scene, sizeof(scene_now_));
        edits_taken_ = mail_.edits;
        latch_.Give();
        if (controls_changed) {
            UntimeBands();
        }
        if (reload_playing || controls_changed) {
            ReloadPlaying();
        }
    }

    /// The wanted patch reaches the pedal: one request at a time. Asked for faster than the pedal changes, it
    /// would line them up and play each for a moment; this way it goes straight to the one wanted last. A project that
    /// was loaded has its patch chosen again even when it is the one that plays: what is in it may be another.
    void FollowWanted() {
        const ud::Status status = pedal_.status();
        if (asking_ && status.patch == asked_place_ && !status.changing_patch) {
            asking_ = false;
        }
        const int wanted = wanted_place_.load(std::memory_order_relaxed);
        if (!asking_ && staged_count_ == 0 && (wanted != asked_place_ || reload_)) {
            ResolvePlace(wanted);                   // refresh locks before the pedal sees this slot
            if (pedal_.Select(wanted)) {
                asked_place_ = wanted;
                asking_ = true;
                reload_ = false;
                phase_due_ = rolling_;
                morph_engaged_ = false;             // another preset, or the project's: its draft plays
                LoadPlaying(wanted);
            }
        }
        // The bypass the same way: the pedal's effect off, as footswitch 1 switches it.
        if (asking_effect_ && status.effect_on != asked_bypass_) {
            asking_effect_ = false;
        }
        const bool bypassed = wanted_bypass_.load(std::memory_order_relaxed);
        if (!asking_effect_ && bypassed != asked_bypass_ && pedal_.SetEffect(!bypassed)) {
            asked_bypass_ = bypassed;
            asking_effect_ = true;
        }
    }

    /// The host's tempo and where its transport stands, from the block's context - if it gives them.
    void ReadTransport(const Steinberg_Vst_ProcessContext* context, Steinberg_int32 frames) {
        float host = 0.0f;
        float bar_quarters = 0.0f;                  // quarter notes in the host's bar; 0: it gives no time signature
        bool rolling = false;
        double beat = 0.0;
        if (context != nullptr) {
            const Steinberg_uint32 state = context->state;
            if ((state & Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid) != 0 && context->tempo >= 1.0 && context->tempo <= 1000.0) {
                host = static_cast<float>(context->tempo);
            }
            if ((state & Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid) != 0) {
                beat = context->projectTimeMusic;
                rolling = (state & Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying) != 0;
            }
            if ((state & Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid) != 0 && context->timeSigNumerator > 0
                && context->timeSigNumerator <= 64 && context->timeSigDenominator > 0 && context->timeSigDenominator <= 64) {
                bar_quarters = 4.0f * static_cast<float>(context->timeSigNumerator) / static_cast<float>(context->timeSigDenominator);
            }
        }
        host_bar_quarters_.store(bar_quarters, std::memory_order_relaxed);   // a signature no longer given is forgotten
        host_bpm_now_ = host;
        host_bpm_.store(host, std::memory_order_relaxed);
        // Started, or put somewhere else in the song: SPEEDs that are notes start their turns where the song says.
        if (rolling && (!rolling_ || std::fabs(beat - next_beat_) > 0.02)) {
            phase_due_ = true;
        }
        rolling_ = rolling;
        beat_ = beat;
        const double rate = static_cast<double>(sample_rate_.load(std::memory_order_relaxed));
        next_beat_ = beat + static_cast<double>(frames) * (host > 0.0f ? host : kTempoAtFirst) / 60.0 / (rate > 0.0 ? rate : 48000.0);
    }

    /// The tempo the notes of a place play at: the host's when synced and it gives one, else the patch's own (or Mix
    /// Lock's).
    float PlayBpm(int place) const {
        return sync_host_.load(std::memory_order_relaxed) && host_bpm_now_ > 0.0f
                   ? host_bpm_now_
                   : (mix_audio_.mask & MixHold::Bpm) ? mix_audio_.bpm : tempo_[place].bpm;
    }

    /// The tempo and notes of what plays: Morph's blend while it holds the sound, else the preset's.
    const Tempo& PlayingTempo() const { return morph_engaged_ ? morph_tempo_ : tempo_[asked_place_]; }
    /// The tempo Morph's blend plays its notes at: the host's when synced, else the blend's own (or Mix Lock's).
    float MorphBpm() const {
        if (sync_host_.load(std::memory_order_relaxed) && host_bpm_now_ > 0.0f) return host_bpm_now_;
        return (mix_audio_.mask & MixHold::Bpm) ? mix_audio_.bpm : morph_tempo_.bpm;
    }
    /// morph_bank_ from the blend, as ResolvePlace does for a place.
    void ResolveMorph() {
        const float bpm = MorphBpm();
        morph_bank_ = AnyNote(morph_tempo_) ? Resolve(morph_raw_, morph_tempo_, bpm, morph_place_) : morph_raw_;
        mix_audio_.Apply(morph_bank_);
        morph_resolved_bpm_ = bpm;
    }

    /// bank_[place] from the patch as kept, its notes worked out at the tempo of now.
    void ResolvePlace(int place) {
        const float bpm = PlayBpm(place);
        bank_[place] = AnyNote(tempo_[place]) ? Resolve(raw_[place], tempo_[place], bpm, place) : raw_[place];
        mix_audio_.Apply(bank_[place]);
        resolved_bpm_[place] = bpm;
    }

    /// The same when the tempo has changed since. True: it had.
    bool Retempo(int place) {
        if (PlayBpm(place) == resolved_bpm_[place]) {
            return false;
        }
        ResolvePlace(place);
        return AnyNote(tempo_[place]);
    }

    /// The paces of the SPEEDs that are notes to the engine, and - when due - their places in the turn, in step with the
    /// song: a turn that is a quarter note long begins on every beat, one of a bar on every bar (counted from the
    /// song's start). Only with Sync to host and a host that gives its tempo - a patch's own tempo has no song to keep
    /// step with. A request the pedal has no room for waits for the next block.
    void SendTempo() {
        const Tempo& tempo = PlayingTempo();
        const float bpm = morph_engaged_ ? MorphBpm() : PlayBpm(asked_place_);
        ud::Request request;
        for (int band = 0; band < ud::kBands; ++band) {
            const float rate = RateOf(tempo, band, bpm);
            if (rate == sent_rate_[band]) {
                continue;
            }
            request.kind = ud::Request::Kind::SetRate;
            request.number = band;
            request.value = rate;
            if (!AskPedal(request)) {
                return;
            }
            sent_rate_[band] = rate;
        }
        if (!phase_due_) {
            return;
        }
        if (!sync_host_.load(std::memory_order_relaxed) || host_bpm_now_ <= 0.0f || !rolling_) {
            phase_due_ = false;
            return;
        }
        for (int band = 0; band < ud::kBands; ++band) {
            if (tempo.speed[band] == 0) {
                continue;
            }
            const double quarters = NoteWholes(tempo.speed[band]) * 4.0;
            const double turns = beat_ / quarters;
            request.kind = ud::Request::Kind::SetPhase;
            request.number = band;
            request.value = static_cast<float>(turns - std::floor(turns));
            if (!AskPedal(request)) {
                return;
            }
        }
        phase_due_ = false;
    }

    /// The pedal has been asked for the patch at `place`: it will play bank_[place] as it is, and what the controls
    /// do to it is to follow (SendChanges).
    void LoadPlaying(int place) {
        sent_ = bank_[place];
        unbuilt_ = false;                           // the pedal works the whole patch out when it loads it
        for (int band = 0; band < ud::kBands; ++band) {
            sent_scale_[band] = 1.0f;
        }
        ReloadPlaying();
    }

    /// What the pedal is to play: the patch of its place, and every control's doing on top.
    void ReloadPlaying() {
        playing_ = morph_engaged_ ? morph_bank_ : bank_[asked_place_];
        const Tempo& tempo = PlayingTempo();
        ShapeVoices(playing_, tempo, asked_place_, control_, position_);
        ShapeExpression(playing_, tempo, asked_place_, PlayingPlan(), expression_);
        for (int band = 0; band < ud::kBands; ++band) {
            scale_[band] = 1.0f;
        }
        for (int control = 0; control < kControls; ++control) {
            ApplyControl(control);
        }
        ++playing_changes_;
    }

    /// A control's doing, by the firmware's own rule (ud::MoveControl): DELAY TIME scaled, anything else set.
    void ApplyControl(int control) {
        const ud::ControlSetting& setting = control_[control];
        if (IsMacro(setting) || setting.target == ud::ControlTarget::Off) {
            return;
        }
        const unsigned bit = MixHold::Bit(FieldOf(setting.target));
        if ((mix_audio_.mask & bit) || (bit == MixHold::Direct && (mix_audio_.mask & MixHold::Send))) return;
        const ud::ControlResult result = ud::MoveControl(setting, position_[control], playing_);
        if (result.command.kind == ud::Command::Kind::SetTimeScale && result.command.band < ud::kBands) {
            scale_[result.command.band] = result.command.value;
        }
        ++playing_changes_;
    }

    /// The controls the host has moved.
    void FollowControls() {
        bool reshape = false;
        for (int control = 0; control < kControls; ++control) {
            const float wanted = wanted_position_[control].load(std::memory_order_relaxed);
            if (wanted != position_[control]) {
                position_[control] = wanted;
                reshape |= IsMacro(control_[control]);
                ApplyControl(control);
            }
        }
        const float expression = wanted_expression_.load(std::memory_order_relaxed);
        if (expression != expression_) {
            expression_ = expression;
            reshape |= PlayingPlan().marks != 0;
        }
        if (reshape) ReloadPlaying();
    }

    /// A band whose DELAY TIME no control scales any more has the whole of it again.
    void UntimeBands() {
        for (int band = 0; band < ud::kBands; ++band) {
            bool scaled = false;
            for (int control = 0; control < kControls; ++control) {
                scaled = scaled || (control_[control].target == ud::ControlTarget::Time && control_[control].band == band + 1);
            }
            if (!scaled && scale_[band] != 1.0f) {
                scale_[band] = 1.0f;
                ++playing_changes_;
            }
        }
    }

    /// The pedal catches up with playing_: a band at a time, as the firmware's main loop asks for an edited band
    /// (Request::Kind::Change), then the levels of the patch and DELAY TIME's scale. The pedal takes a request a
    /// block (two samples); what its queue has no room for is asked with the next block. True: something was asked.
    bool SendChanges() {
        bool asked = false;
        ud::Request request;
        request.kind = ud::Request::Kind::Change;
        // While Morph holds the sound it changes every band at once: the engine works its lines out once, with the
        // last band asked (Command::flag on the others). Should that last one not get through, the next call ends
        // with a band that is worked out - if need be, one that has not changed.
        const bool together = morph_engaged_ || unbuilt_;
        int last_band = -1;
        if (together) {
            for (int band = 0; band < ud::kBands; ++band) {
                if (!SameBand(playing_.band[band], sent_.band[band])) {
                    last_band = band;
                }
            }
            if (last_band < 0 && unbuilt_) {
                request.command.kind = ud::Command::Kind::SetBand;
                request.command.band = 0;
                request.command.params = sent_.band[0];
                request.command.flag = false;
                if (!AskPedal(request)) {
                    return asked;
                }
                unbuilt_ = false;
                asked = true;
            }
        }
        for (int band = 0; band < ud::kBands; ++band) {
            if (SameBand(playing_.band[band], sent_.band[band])) {
                continue;
            }
            request.command.kind = ud::Command::Kind::SetBand;
            request.command.band = static_cast<std::uint8_t>(band);
            request.command.params = playing_.band[band];
            request.command.flag = together && band != last_band;
            if (!AskPedal(request)) {
                return asked;
            }
            unbuilt_ = request.command.flag;
            const bool regrouped = playing_.band[band].group_first != sent_.band[band].group_first
                || playing_.band[band].group_last != sent_.band[band].group_last;
            sent_.band[band] = playing_.band[band];
            asked = true;
            if (regrouped) {                         // a group that is new starts with the whole of its time (Rebuild)
                for (int other = 0; other < ud::kBands; ++other) {
                    sent_scale_[other] = 1.0f;
                }
            }
        }
        request.command.flag = false;
        if (playing_.effect_level != sent_.effect_level) {
            request.command.kind = ud::Command::Kind::SetEffectLevel;
            request.command.value = playing_.effect_level;
            if (!AskPedal(request)) {
                return asked;
            }
            sent_.effect_level = playing_.effect_level;
            asked = true;
        }
        ud::Request direct;
        if (playing_.direct_level != sent_.direct_level) {
            direct.kind = ud::Request::Kind::SetDirectLevel;
            direct.value = playing_.direct_level;
            if (!AskPedal(direct)) {
                return asked;
            }
            sent_.direct_level = playing_.direct_level;
            asked = true;
        }
        if (playing_.direct_pan != sent_.direct_pan) {
            direct.kind = ud::Request::Kind::SetDirectPan;
            direct.value = playing_.direct_pan;
            if (!AskPedal(direct)) {
                return asked;
            }
            sent_.direct_pan = playing_.direct_pan;
            asked = true;
        }
        if (playing_.level_db != sent_.level_db) {     // the patch's LEVEL: the pedal glides to it
            direct.kind = ud::Request::Kind::SetLevel;
            direct.value = playing_.level_db;
            if (!AskPedal(direct)) {
                return asked;
            }
            sent_.level_db = playing_.level_db;
            asked = true;
        }
        for (int band = 0; band < ud::kBands; ++band) {
            if (scale_[band] == sent_scale_[band]) {
                continue;
            }
            request.command.kind = ud::Command::Kind::SetTimeScale;
            request.command.band = static_cast<std::uint8_t>(band);
            request.command.value = scale_[band];
            if (!AskPedal(request)) {
                return asked;
            }
            sent_scale_[band] = scale_[band];
            asked = true;
        }
        return asked;
    }

    /// What the pedal is asked to play, for the window - when it has changed, and the window is not handing anything
    /// over just then.
    void ShowPlaying(bool realtime_block = false) {
        const bool timing = realtime_block && clock_readers_.load(std::memory_order_relaxed) != 0;
        const float morph_target = MorphTarget();
        const bool changed = playing_changes_ != shown_changes_ || edits_taken_ != shown_edits_ || asked_place_ != shown_playing_place_
            || morph_event_edits_ != shown_morph_event_edits_ || morph_engaged_ != shown_morph_engaged_ || morph_target != shown_morph_target_;
        if ((!changed && !timing) || !latch_.Try()) {
            return;                                 // never delay audio for the editor
        }
        if (timing) {
            for (int i = 0; i < ud::kBands; ++i) {
                mail_.timing.turns[i] = pedal_.modulation_phase(i);
            }
            mail_.timing.song_beat = next_beat_;
            mail_.timing.rolling = rolling_ && host_bpm_now_ > 0 && std::isfinite(next_beat_);
            ++mail_.timing.serial;
        }
        if (changed) {
            mail_.playing_place = asked_place_;
            mail_.playing = playing_;
            for (int band = 0; band < ud::kBands; ++band) {
                mail_.time_scale[band] = scale_[band];
            }
            mail_.edits_taken = edits_taken_;
            mail_.morph_engaged = morph_engaged_;
            mail_.morph_event_edits = morph_event_edits_;
            mail_.morph_target = morph_target;
            shown_changes_ = playing_changes_;
            shown_edits_ = edits_taken_;
            shown_morph_event_edits_ = morph_event_edits_;
            shown_morph_engaged_ = morph_engaged_;
            shown_morph_target_ = morph_target;
            shown_playing_place_ = asked_place_;
        }
        latch_.Give();
    }

    /// The gain the level glides to: LEVEL while the effect is on; with the host's bypass none - the input is to pass
    /// as it came.
    float LevelTarget() const {
        return wanted_bypass_.load(std::memory_order_relaxed) ? 1.0f : ud::LevelGain(DbOfLevelStep(wanted_level_.load(std::memory_order_relaxed)));
    }

    /// The level, gliding as the firmware's own values glide (ud_engine.h, Smooth): each sample the share of the way
    /// left that makes a time constant of 5 ms - but never less than kLevelLeast. A float that only steps a share of a
    /// shrinking distance stops short of its target for good, a few millionths away (its last steps are smaller than
    /// it can resolve); with the floor it ARRIVES, exactly, within some 50 ms. At 0 dB the bits pass untouched.
    void ApplyLevel(float* left, float* right, std::size_t count) {
        const float target = LevelTarget();
        float now = level_now_;
        for (std::size_t n = 0; n < count; ++n) {
            const float to_go = target - now;
            if (to_go != 0.0f) {
                const float move = level_step_ * to_go;
                if (move >= kLevelLeast || move <= -kLevelLeast) {
                    now += move;
                } else if (to_go > kLevelLeast) {
                    now += kLevelLeast;
                } else if (to_go < -kLevelLeast) {
                    now -= kLevelLeast;
                } else {
                    now = target;
                }
            }
            left[n] *= now;
            right[n] *= now;
        }
        level_now_ = now;
    }

    /// The pedal's state, for the window.
    void Publish() {
        const ud::Status status = pedal_.status();
        Shown shown;
        shown.place = status.patch;
        shown.effect_on = status.effect_on;
        shown.tap_mode = status.tap_mode;
        shown.digital_dry = status.digital_dry;
        shown.dry_killed = pedal_.levels().dry_kill;
        shown.band = status.band;
        shown.loop = status.loop;
        pedal_state_.store(Pack(shown), std::memory_order_relaxed);
    }

    Steinberg_tresult Play(Steinberg_Vst_ProcessData* data) {
        if (data == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        TakeChanges(data->inputParameterChanges);   // also when the host only passes values on and no sound
        ReportPatch(data->outputParameterChanges);
        const Steinberg_int32 frames = data->numSamples;
        ReadTransport(data->processContext, frames > 0 ? frames : 0);
        if (frames <= 0 || data->symbolicSampleSize != Steinberg_Vst_SymbolicSampleSizes_kSample32) {
            TakeWithoutSound();
            return Steinberg_kResultOk;
        }
        const float* in[2] = {nullptr, nullptr};
        float* out[2] = {nullptr, nullptr};
        if (data->numInputs > 0 && data->inputs != nullptr && data->inputs[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32 != nullptr) {
            for (int channel = 0; channel < 2 && channel < data->inputs[0].numChannels; ++channel) {
                in[channel] = data->inputs[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32[channel];
            }
        }
        if (data->numOutputs > 0 && data->outputs != nullptr && data->outputs[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32 != nullptr) {
            for (int channel = 0; channel < 2 && channel < data->outputs[0].numChannels; ++channel) {
                out[channel] = data->outputs[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32[channel];
            }
        }
        if (out[0] == nullptr && out[1] == nullptr) {
            TakeWithoutSound();
            return Steinberg_kResultOk;
        }

        // Numbers too small for a float's normal form - the last of a sound dying away in a delay - cost some
        // processors a hundred times the time of others. They are taken for zero while the pedal plays: more
        // than 750 dB below full scale, where the firmware's arithmetic and this one then differ.
        const float_mode::Scope flushed(true);      // "flush to zero" and "denormals are zero", till the block is played

        if (pedal_.powered()) {
            TakeMail();
            KeepMorphLane();                        // the lane that moves Morph: chosen with the mail in
            FollowWanted();
            if (Retempo(asked_place_)) {            // the tempo moved: TIMEs and TAPs that are notes glide after it
                ReloadPlaying();
            }
            if (morph_engaged_ && MorphBpm() != morph_resolved_bpm_) {
                ResolveMorph();
                ReloadPlaying();
            }
            FollowControls();
            SendChanges();
            SendTempo();
        } else {
            KeepMorphLane();
        }
        // In pieces, so that a channel the host did not bring can be stood in for from the stack. A piece is a
        // whole number of the pedal's blocks: cutting the host's block up changes nothing.
        constexpr int kPiece = 256;
        const float silence[kPiece] = {};
        float spare_left[kPiece], spare_right[kPiece];
        // Audition is for monitoring only. Never print a solo (or its release ramp) into an offline bounce.
        const bool offline = data->processMode == Steinberg_Vst_ProcessModes_kOffline;
        if (offline) {
            tap_monitor_.Reset();
        }
        const bool bypass = wanted_bypass_.load(std::memory_order_relaxed);
        const bool trace = !offline && !bypass && flow_.Active();
        FlowProbe probe{tap_monitor_};
        const unsigned mask = bypass ? 0u : solo();
        const bool monitor = !offline && tap_monitor_.Target(mask, sample_rate());
        const bool metering = meters_.Enabled();
        SignalMeters::Block peaks;
        bool silent_left = true, silent_right = true;
        // Morph's grid: the song's samples while the transport rolls, else the plug-in's own count.
        const bool on_song = rolling_ && data->processContext != nullptr;
        const std::int64_t clock = on_song ? data->processContext->projectTimeSamples : morph_clock_;
        if (on_song != morph_on_song_) {            // the other clock: the last point's time means nothing on it
            morph_on_song_ = on_song;
            morph_has_last_ = false;
        }
        morph_way_clock_ = clock;
        const bool morph_live = pedal_.powered() && MorphLive();
        const std::int64_t grid = MorphGrid();
        for (Steinberg_int32 start = 0; start < frames;) {
            std::size_t count = static_cast<std::size_t>(frames - start < kPiece ? frames - start : kPiece);
            if (morph_live) {                       // a piece ends where the grid has a point; there Morph moves on
                const std::int64_t at = clock + start;
                const std::int64_t into = ((at % grid) + grid) % grid;
                if (into == 0) {
                    MorphAt(at);
                }
                if (static_cast<std::int64_t>(count) > grid - into) {
                    count = static_cast<std::size_t>(grid - into);
                }
            }
            if (staged_count_ > 0 && pedal_.powered()) {
                // A request a pedal block, each on an even sample of the clock: a piece of one block from there,
                // or of the one sample that leads to it.
                const std::int64_t at = clock + start;
                const std::int64_t whole = hw::kBlockSize;
                const std::int64_t off = ((at % whole) + whole) % whole;
                if (off == 0) {
                    HandStaged();
                }
                const std::size_t piece = static_cast<std::size_t>(whole - off);
                if (count > piece) {
                    count = piece;
                }
            }
            // One cable in: the jacks put the same signal on both inputs.
            const float* in_left = in[0] != nullptr ? in[0] + start : (in[1] != nullptr ? in[1] + start : silence);
            const float* in_right = in[1] != nullptr ? in[1] + start : in_left;
            float* out_left = out[0] != nullptr ? out[0] + start : spare_left;
            float* out_right = out[1] != nullptr ? out[1] + start : spare_right;
            if (metering) {
                // Hosts may use the same buffers for input and output; sample before writing either channel.
                peaks.Observe(0, in_left, in_right, count);
            }
            if (pedal_.powered()) {
                if (trace) {
                    pedal_.Play(in_left, in_right, out_left, out_right, count, &probe);
                } else if (monitor) {
                    pedal_.Play(in_left, in_right, out_left, out_right, count, &tap_monitor_);
                } else {
                    pedal_.Play(in_left, in_right, out_left, out_right, count);
                }
                ApplyLevel(out_left, out_right, count);
            } else {
                for (std::size_t n = 0; n < count; ++n) {       // never switched on: jack to jack, as without power
                    const float left = in_left[n], right = in_right[n];
                    out_left[n] = left;
                    out_right[n] = right;
                }
            }
            if (metering) {
                peaks.Observe(2, out[0] ? out_left : silence, out[1] ? out_right : silence, count);
            }
            for (std::size_t n = 0; n < count; ++n) {
                silent_left = silent_left && out_left[n] == 0.0f;
                silent_right = silent_right && out_right[n] == 0.0f;
            }
            start += static_cast<Steinberg_int32>(count);
        }
        KeepLastMorphPoint();
        morph_clock_ += frames;
        // The host is told which channels are nothing but zeros: it may then spare itself work behind the plug-in.
        data->outputs[0].silenceFlags = (out[0] != nullptr && silent_left ? 1u : 0u) | (out[1] != nullptr && silent_right ? 2u : 0u);
        if (pedal_.powered()) {
            Publish();
            ShowPlaying(!offline);
        }
        if (trace) {
            flow_.Publish(probe);
        }
        if (metering) {
            meters_.Publish(peaks);
        }
        blocks_played_.fetch_add(1, std::memory_order_relaxed);
        return Steinberg_kResultOk;
    }

    Face component_, processor_, controller_, requirements_, midi_mapping_, unit_info_;
    std::atomic<std::uint32_t> references_{1};

    // The user-interface thread's.
    bool initialized_ = false;
    CompareState compare_;
    bool sync_base_ = false;                        // Host sync, the project's own: off in a new instance (decision 24)
    std::vector<EditStep> history_;
    std::size_t cursor_ = 0;
    unsigned history_revision_ = 0;
    EditStep step_;
    bool pending_ = false, replaying_ = false;
    Steinberg_FUnknown* context_ = nullptr;
    Steinberg_Vst_IComponentHandler* handler_ = nullptr;
    ud::Patch bank_view_[kPlaces];                  // every place's patch as the window has edited it ...
    bool edited_[kPlaces] = {};                     // ... and whether it is the factory's no longer
    int grid_denominator_ = 16;                     // Snap to grid's step: 1/16 ...
    bool grid_triplet_ = false;                     // ... straight
    int scene_[kPlaces] = {};
    ud::ControlSetting assignment_[kControls];      // what the controls are assigned to
    std::uint16_t expression_marks_[kPlaces] = {};  // the marks EXP the user has set in each preset (MarksOf)
    bool expression_morph_ = false;                 // ... or Expression moves Morph (0.7)
    std::atomic<bool> mod_wheel_{true};             // CC1 moves Morph (0.8): the window's, a host may ask from elsewhere
    std::uint32_t edits_ = 0;                       // counts what the window has handed the audio thread
    bool morph_jump_ = false;                       // the window put Morph somewhere by a command: to the processor
    bool morph_led_anew_ = false;                   // the switch Expression -> Morph, not posted yet (HandMorphOver)
    // The lanes that move Morph (0: Morph's, 1: Expression's): a gesture of the window's open for the host ...
    bool told_open_[2] = {};
    // ... and the last of the window's changes that put Morph somewhere or let go of its blend: a gesture's value, a
    // command, Undo, an edit by hand, a project, the window following. The window follows the processor only where the
    // processor has heard of Morph since it took that (SyncAppliedMorph).
    std::uint32_t morph_lead_edits_ = 0;
    std::wstring bank_path_;                        // the user's bank: its file ...
    std::uint64_t bank_stamp_ = 0;                  // ... when it was written, as last read ...
    UserBank user_;                                 // ... and what it held then
    bool bank_known_ = false;
    BankResult bank_result_ = BankResult::Ok;
    std::optional<UserSlot> draft_base_[kUserPlaces];
    std::wstring kept_name_[kUserPlaces];           // a user patch's name when not the bank's: a project's (3.10); empty: the bank's
    Tempo tempo_view_[kPlaces];                     // every place's tempo and notes, as the window has them

    // What the threads tell each other.
    std::atomic<int> shown_place_{0};               // the parameters as the controller has them: what the window shows
    std::atomic<bool> shown_bypass_{false};
    // A new instance - no view state from the host - opens in Modern; a project's saved view always wins (0.6.1).
    UiMode mode_ = UiMode::Modern;
    UiMode previous_mode_ = UiMode::Compact;
    unsigned theme_ = 1;                           // Modern only (0 mint, 1 sunset, 2 Atavachron); no audio or preset state
    bool tooltips_ = true;                         // editor preference, not an audio parameter
    float view_zoom_[5] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f};     // indexed by UiMode, UI thread only
    int strip_tab_ = 0;                             // the strip under the window: closed, or its tab; UI thread only
    std::atomic<int> shown_level_{kLevelZeroStep};
    std::atomic<float> shown_position_[kControls];
    std::atomic<double> by_cc_shown_[2] = {{1.0}, {1.0}};  // where the host's CC70 and CC71 stand, as told the controller
    std::atomic<double> program_shown_[3] = {{0.0}, {0.0}, {0.0}};    // ... and Program, CC0 and CC32
    int midi_bank_ = 0;                             // the audio thread's: the bank CC0 named last (3.1), 0 the factory's
    int report_patch_ = -1;                         // the audio thread's: a preset MIDI chose, for the host this block
    std::atomic<int> midi_place_{0};                // ... and for the window: the place, and a count of the choices
    std::atomic<unsigned> midi_serial_{0};
    unsigned midi_serial_seen_ = 0;                 // the window's: the last choice it has followed
    std::atomic<int> wanted_place_{0};              // ... and as the processor has them: what the pedal is to do
    std::atomic<bool> wanted_bypass_{false};
    std::atomic<int> wanted_level_{kLevelZeroStep};
    std::atomic<float> wanted_position_[kControls];
    std::atomic<float> shown_expression_{0.5f};     // Expression: as the controller has it ...
    std::atomic<float> wanted_expression_{0.5f};    // ... and as the processor has it
    std::atomic<float> wanted_morph_{0.0f};         // Morph: the last value the host (or the window) gave the processor
    std::atomic<std::uint32_t> pedal_state_{Pack(ShownBeforePlaying(0, FactoryPatch(0), false))};
    SignalMeters meters_;
    FlowMeter flow_;
    std::atomic<unsigned> clock_readers_{0};
    MotionSettings motion_;                          // UI only, in percent of the original animation
    static_assert(std::atomic<unsigned>::is_always_lock_free, "solo mask must be real-time safe");
    std::atomic<unsigned> solo_mask_{0};
    int editors_ = 0;                              // UI thread
    TapMonitor tap_monitor_;                        // audio thread
    std::atomic<std::uint32_t> blocks_played_{0};   // counts process(): the window sees by it that sound runs
    std::atomic<int> sample_rate_{48000};
    std::atomic<bool> sync_host_{false};            // Sync to host: the window's switch, the audio thread's to follow
    std::atomic<float> host_bpm_{0.0f};             // the host's tempo as the audio thread saw it last; 0: none
    std::atomic<float> host_bar_quarters_{0.0f};    // ... and the quarter notes of its bar; 0: no time signature
    Latch latch_;
    Mailbox mail_;

    // The audio thread's (and setActive's, while that one stands still).
    host::PedalOnBoard<> pedal_;
    ud::Patch bank_[kPlaces];                       // the pedal's list, as the window has edited it - notes worked out ...
    ud::Patch raw_[kPlaces];                        // ... from these, the patches as they are kept ...
    Tempo tempo_[kPlaces];                          // ... with their notes ...
    float resolved_bpm_[kPlaces] = {};              // ... at this tempo
    MixHold mix_audio_;
    float host_bpm_now_ = 0.0f;                     // the host's tempo in this block; 0: none
    bool rolling_ = false;                          // the host's transport runs ...
    double beat_ = 0.0, next_beat_ = 0.0;           // ... at this quarter note of the song, and the next block at this one
    bool phase_due_ = false;                        // SPEEDs that are notes are to be put in step with the song
    float sent_rate_[ud::kBands] = {};              // the paces the engine has been given for SPEEDs that are notes
    ud::Patch playing_ = ud::BlankPatch();          // what the pedal is to play: its place's patch and the controls' doing
    ud::Patch sent_ = ud::BlankPatch();             // ... and what it has been asked for so far
    float scale_[ud::kBands] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};   // DELAY TIME's scale, by a control ...
    float sent_scale_[ud::kBands] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    ud::ControlSetting control_[kControls];         // the controls, as the window has assigned them ...
    float position_[kControls] = {};                // ... and where they stand
    float expression_ = 0.5f;                       // where Expression stands ...
    std::uint16_t marks_now_[kPlaces] = {};         // ... the marks EXP the user has set in each preset ...
    bool expression_morph_now_ = false;             // ... or Morph, which it then moves (0.7) ...
    std::uint8_t scene_now_[kPlaces] = {};          // ... and the demos loaded, which have none from the start
    MorphMemory morph_audio_;                       // Morph's ends as the audio thread has them ...
    std::uint32_t morph_serial_now_ = 0;
    bool morph_engaged_ = false;                    // ... whether its blend holds the sound (it moved; no edit since) ...
    float morph_now_ = 0.0f;                        // ... at which point of the way ...
    int morph_place_ = -1;                          // ... the place its notes come from ...
    ud::Patch morph_raw_ = ud::BlankPatch();        // ... the blend, as kept ...
    ud::Patch morph_bank_ = ud::BlankPatch();       // ... and with its notes worked out
    Tempo morph_tempo_;
    int morph_scene_ = 0;                           // ... and the demo it belongs to (Expression's marks)
    float morph_resolved_bpm_ = 0.0f;
    // The host's queues of Morph and of Expression in this block (process() keeps them alive till it returns) ...
    Steinberg_Vst_IParamValueQueue* morph_queue_ = nullptr;
    Steinberg_Vst_IParamValueQueue* expression_queue_ = nullptr;
    Steinberg_Vst_IParamValueQueue* morph_lane_ = nullptr;     // ... the one that moves Morph, and its points ...
    Steinberg_int32 morph_lane_points_ = 0;
    bool morph_window_point_ = false;               // ... or none, and the window's value at the block's start
    double morph_window_value_ = 0.0;
    std::uint32_t morph_event_edits_ = 0;           // the window's changes taken when Morph last moved or its lane spoke
    // The way through the block's points, grid point by grid point: the next point not reached yet (the cursor's) ...
    std::int64_t morph_way_clock_ = 0;              // the grid's clock at the block's start
    Steinberg_int32 morph_cursor_ = 0;
    bool morph_next_ = false;
    std::int64_t morph_next_at_ = 0;
    double morph_next_value_ = 0.0;
    bool morph_from_known_ = false;                 // ... and the last one reached, if any
    std::int64_t morph_from_at_ = 0;
    double morph_from_value_ = 0.0;
    // The last point of the blocks before: whether there is one (a time may be below zero: a song's pre-roll), when on
    // the grid's clock and its value - and which clock that was, the song's or the plug-in's own.
    bool morph_has_last_ = false;
    std::int64_t morph_last_at_ = 0;
    double morph_last_value_ = 0.0;
    bool morph_on_song_ = false;
    std::int64_t morph_clock_ = 0;                  // samples played since activation: the grid's clock while stopped
    // While Morph holds the sound, what the pedal is asked waits here and is handed on one request at a time, at the
    // start of a pedal block on an even sample of the grid's clock - where it would be taken with blocks of any even
    // size. So a host block of odd length (a pedal block of one sample at its end) does not move it.
    static constexpr int kStaged = 64;
    ud::Request staged_[kStaged] = {};
    int staged_first_ = 0, staged_count_ = 0;
    bool unbuilt_ = false;                          // a band was asked without its lines worked out (SendChanges)
    bool reload_ = false;                           // a project was loaded: its patch is to be chosen again
    std::uint32_t edits_taken_ = 0;
    std::uint32_t playing_changes_ = 0, shown_changes_ = 0xFFFFFFFFu, shown_edits_ = 0xFFFFFFFFu;
    std::uint32_t shown_morph_event_edits_ = 0;     // ... and what the window was last shown of Morph
    bool shown_morph_engaged_ = false;
    float shown_morph_target_ = 0.0f;
    int shown_playing_place_ = -1;
    int asked_place_ = 0;                           // the patch the pedal was asked for last ...
    bool asking_ = false;                           // ... and it has not arrived there yet
    bool asked_bypass_ = false;                     // the same for its effect: off asked for last ...
    bool asking_effect_ = false;                    // ... and not yet done
    float level_now_ = 1.0f;                        // the level's gain where it has glided to
    float level_step_ = 1.0f;                       // the share of the way still to go a sample moves it
    static constexpr float kLevelLeast = 1.0e-6f;   // ... and the least it moves: -120 dB a sample, as the engine's values
};

const Steinberg_Vst_IComponentVtbl kComponentTable = {
    &Plugin::Query, &Plugin::AddRef, &Plugin::Release,
    &Plugin::Initialize, &Plugin::Terminate,
    &Plugin::GetControllerClassId, &Plugin::SetIoMode, &Plugin::GetBusCount, &Plugin::GetBusInfo, &Plugin::GetRoutingInfo,
    &Plugin::ActivateBus, &Plugin::SetActive, &Plugin::SetState, &Plugin::GetState,
};

const Steinberg_Vst_IAudioProcessorVtbl kProcessorTable = {
    &Plugin::Query, &Plugin::AddRef, &Plugin::Release,
    &Plugin::SetBusArrangements, &Plugin::GetBusArrangement, &Plugin::CanProcessSampleSize, &Plugin::GetLatencySamples,
    &Plugin::SetupProcessing, &Plugin::SetProcessing, &Plugin::Process, &Plugin::GetTailSamples,
};

const Steinberg_Vst_IEditControllerVtbl kControllerTable = {
    &Plugin::Query, &Plugin::AddRef, &Plugin::Release,
    &Plugin::Initialize, &Plugin::Terminate,
    &Plugin::SetComponentState, &Plugin::SetControllerState, &Plugin::GetControllerState,
    &Plugin::GetParameterCount, &Plugin::GetParameterInfo, &Plugin::GetParamStringByValue, &Plugin::GetParamValueByString,
    &Plugin::NormalizedParamToPlain, &Plugin::PlainParamToNormalized, &Plugin::GetParamNormalized, &Plugin::SetParamNormalized,
    &Plugin::SetComponentHandler, &Plugin::CreateView,
};

const Steinberg_Vst_IProcessContextRequirementsVtbl kRequirementsTable = {
    &Plugin::Query, &Plugin::AddRef, &Plugin::Release,
    &Plugin::GetProcessContextRequirements,
};

const Steinberg_Vst_IMidiMappingVtbl kMidiMappingTable = {
    &Plugin::Query, &Plugin::AddRef, &Plugin::Release,
    &Plugin::GetMidiControllerAssignment,
};

const Steinberg_Vst_IUnitInfoVtbl kUnitInfoTable = {
    &Plugin::Query, &Plugin::AddRef, &Plugin::Release,
    &Plugin::GetUnitCount, &Plugin::GetUnitInfo, &Plugin::GetProgramListCount, &Plugin::GetProgramListInfo, &Plugin::GetProgramName,
    &Plugin::GetProgramInfo, &Plugin::HasProgramPitchNames, &Plugin::GetProgramPitchName, &Plugin::GetSelectedUnit, &Plugin::SelectUnit,
    &Plugin::GetUnitByBus, &Plugin::SetUnitProgramData,
};

Plugin::Plugin() {
    component_ = Face{&kComponentTable, this};
    processor_ = Face{&kProcessorTable, this};
    controller_ = Face{&kControllerTable, this};
    requirements_ = Face{&kRequirementsTable, this};
    midi_mapping_ = Face{&kMidiMappingTable, this};
    unit_info_ = Face{&kUnitInfoTable, this};
    bank_path_ = BankPath();
    bank_stamp_ = BankStamp(bank_path_);
    std::vector<unsigned char> bank_bytes;
    bank_known_ = ReadBank(bank_path_, user_, bank_bytes) != BankResult::Missing;
    for (int place = 0; place < kPlaces; ++place) {
        bank_view_[place] = Stored(place);
        tempo_view_[place] = StoredTempo(place);
        raw_[place] = Stored(place);
        tempo_[place] = StoredTempo(place);
        mail_.bank[place] = Stored(place);
        mail_.tempo[place] = StoredTempo(place);
        ResolvePlace(place);
    }
    for (int control = 0; control < kControls; ++control) {
        shown_position_[control].store(0.0f, std::memory_order_relaxed);
        wanted_position_[control].store(0.0f, std::memory_order_relaxed);
    }
    objects_alive.fetch_add(1, std::memory_order_relaxed);
}

Plugin::~Plugin() {
    LetGoOfHost();
    objects_alive.fetch_sub(1, std::memory_order_relaxed);
}

// The keys a host hands over, as VST3 numbers them (pluginterfaces/base/keycodes.h; not in the C header).
constexpr int kKeyReturn = 4, kKeyEscape = 6, kKeyEnd = 9, kKeyHome = 10, kKeyLeft = 11, kKeyUp = 12, kKeyRight = 13, kKeyDown = 14, kKeyPageUp = 15, kKeyPageDown = 16;
constexpr int kKeyBack = 1, kKeyTab = 2, kKeySpace = 7, kKeyEnter = 19, kKeyDelete = 22;

/// The caret of a one-line text field and the other end of its selection, both counted in characters. The preset
/// name, the browser's search and a typed value all edit through EditText, as a standard edit box does.
struct TextCaret {
    std::size_t caret = 0, anchor = 0;
    std::size_t First() const { return std::min(caret, anchor); }
    std::size_t Last() const { return std::max(caret, anchor); }
    bool Selected() const { return caret != anchor; }
    void SelectAll(const std::wstring& text) {
        anchor = 0;
        caret = text.size();
    }
    void Place(std::size_t at, bool extend) {
        caret = at;
        if (!extend) anchor = at;
    }
};

enum class TextEdit { Ignored, Moved, Changed };

/// One key in a text field: a character typed at the caret (replacing the selection), Backspace and Delete at the
/// caret or on the selection, Left/Right/Home/End moving the caret and, with Shift, the selection. Without Shift,
/// Left and Right first collapse a selection to its start or end. At most `limit` characters are kept.
TextEdit EditText(std::wstring& text, TextCaret& at, std::size_t limit, int code, wchar_t letter, bool shift) {
    at.caret = std::min(at.caret, text.size());
    at.anchor = std::min(at.anchor, text.size());
    const auto replace = [&](const std::wstring& with) {
        const std::size_t first = at.First();
        text.erase(first, at.Last() - first);
        const std::size_t room = text.size() < limit ? limit - text.size() : 0;
        const std::size_t taken = std::min(with.size(), room);
        text.insert(first, with, 0, taken);
        at.Place(first + taken, false);
        return TextEdit::Changed;
    };
    const auto move = [&](std::size_t to) {
        at.Place(std::min(to, text.size()), shift);
        return TextEdit::Moved;
    };
    switch (code) {
        case kKeyBack:
        case kKeyDelete:
            if (!at.Selected()) {
                if (code == kKeyDelete && at.caret < text.size()) {
                    ++at.caret;
                } else if (code == kKeyBack && at.caret > 0) {
                    --at.caret;
                } else {
                    return TextEdit::Moved;         // nothing to erase: the key is still the field's
                }
            }
            return replace(L"");
        case kKeyLeft:
            return move(at.Selected() && !shift ? at.First() : (at.caret > 0 ? at.caret - 1 : 0));
        case kKeyRight:
            return move(at.Selected() && !shift ? at.Last() : at.caret + 1);
        case kKeyHome:
            return move(0);
        case kKeyEnd:
            return move(text.size());
        case kKeySpace:
            return replace(L" ");
        default:
            return letter >= 32 ? replace(std::wstring(1, letter)) : TextEdit::Ignored;
    }
}

constexpr UINT kTimerMs = 40;
constexpr int kQuietTicks = 8;                      // so many ticks without a block played: no sound runs

#if defined(_WIN32)
constexpr UINT_PTR kTimerId = 1;
int windows_open = 0;                               // the user-interface thread's: the window class lives while > 0

void ClassName(wchar_t* to) {
    // Its own name for every copy of the plug-in file a process may load.
    wsprintfW(to, L"MultiTapDelayView_%p", static_cast<void*>(module_handle));
}

/// How much larger than at 96 dots an inch things are to be drawn in this window (or, without one, on the screen).
float ScaleOf(HWND window) {
    using DpiOfWindow = UINT(WINAPI*)(HWND);
    static const DpiOfWindow dpi_of_window = reinterpret_cast<DpiOfWindow>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));    // Windows 10 on
    if (window != nullptr && dpi_of_window != nullptr) {
        const UINT dpi = dpi_of_window(window);
        if (dpi >= 48) {
            return static_cast<float>(dpi) / 96.0f;
        }
    }
    HDC screen = GetDC(nullptr);
    const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    return dpi >= 48 ? static_cast<float>(dpi) / 96.0f : 1.0f;
}

void Fill(HDC canvas, const RECT& box, COLORREF colour) {
    HBRUSH brush = CreateSolidBrush(colour);
    FillRect(canvas, &box, brush);
    DeleteObject(brush);
}
#endif

bool Inside(const RECT& box, int x, int y) { return x >= box.left && x < box.right && y >= box.top && y < box.bottom; }


/// Text in a box, in a colour: `how` is DrawText's.

constexpr UINT kCentred = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
constexpr UINT kLeft = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;

// ---- the graph of CONNECT ------------------------------------------------------------------------------------------------
// ChowMatrix's way of showing its delays (gui/MatrixView): the input at the bottom, every delay a circle joined to what
// it listens to, dragged to change its time and its pan. ChowMatrix puts a delay as far from its parent as its time and
// at the angle of its pan; the UD-Stomp's patches pan their taps hard left and right, and on such angles taps of
// similar times would lie on top of each other. Here the same picture stands upright: across is PAN (L10 at the left,
// r10 at the right), up is WHEN the band is heard after the input - its own time (TIME, scaled by a control, times
// its TAP) added to that of what it listens to, so that a band in a row is as high as its echo comes late. The scale
// of time opens up the short ones (a flanger's milliseconds) and keeps the longest in sight. The bands of a group
// listen where their head does.

constexpr double kRiseTau = 10.0;                   // ms: where the scale of time turns from straight to logarithmic

/// How far up the graph a band heard `ms` after the input is, 0..1 of its height, when the top stands for `longest`.
double Rise(double ms, double longest) {
    return std::log(1.0 + (ms > 0.0 ? ms : 0.0) / kRiseTau) / std::log(1.0 + longest / kRiseTau);
}

double MsOfRise(double rise, double longest) {
    return kRiseTau * (std::exp((rise > 0.0 ? rise : 0.0) * std::log(1.0 + longest / kRiseTau)) - 1.0);
}

/// The graph's scale: the box the bands are placed in - PAN across it, time up it - and what its top stands for.
struct GraphFrame {
    double longest_ms = 700.0;
    double left = 0.0, right = 1.0, top = 0.0, bottom = 1.0;
    double in_x() const { return (left + right) / 2.0; }
    double in_y() const { return bottom; }
};

/// Where the bands are, and what each listens to.
struct GraphNodes {
    double x[ud::kBands] = {}, y[ud::kBands] = {};
    int parent[ud::kBands] = {};                    // the band it listens to, or -1: IN
    bool opened[ud::kBands] = {};                   // ... where the engine opens a ring of CONNECTs, IN in its place
    double heard_ms[ud::kBands] = {};               // how long after what it listens to the band is heard
    double group_ms[ud::kBands] = {};               // the time of its group, scaled
    double arrival_ms[ud::kBands] = {};             // how long after the input
    bool tray[ud::kBands] = {};                     // off, and nothing in the graph hangs on it: kept aside, in a row
    // Taps on one point (graph::Spread): the lowest tap of the stack a tap is in, or -1; for that lowest tap the
    // number of taps in the stack.
    int stack[ud::kBands] = {-1, -1, -1, -1, -1, -1, -1, -1};
    int stack_size[ud::kBands] = {1, 1, 1, 1, 1, 1, 1, 1};
    // The true points, before graph::Spread moved anything; and, while a hovered group opens (graph::Bloom), the
    // stack each tap is in when closed and how far open it is (0..1).
    double tx[ud::kBands] = {}, ty[ud::kBands] = {};
    int home[ud::kBands] = {-1, -1, -1, -1, -1, -1, -1, -1};
    double bloom[ud::kBands] = {};
};
static_assert(ud::kBands == 8, "GraphNodes' stack initialisers");

/// What each band listens to, as the engine routes it (ud_engine.h, Rebuild and SortGroups): a group's head names
/// it; a band inside the group itself is IN; a ring of groups listening to each other is opened at its lowest group.
void Routing(const ud::Patch& patch, GraphNodes& nodes) {
    int head_of[ud::kBands] = {}, end_of[ud::kBands] = {};
    int heads[ud::kBands] = {}, count = 0;
    for (int at = 0; at < ud::kBands;) {
        const int end = ud::GroupEnd(patch, at);
        for (int member = at; member <= end; ++member) {
            head_of[member] = at;
            end_of[member] = end;
        }
        heads[count++] = at;
        at = end + 1;
    }
    int source[ud::kBands] = {};
    bool opened[ud::kBands] = {};
    for (int group = 0; group < count; ++group) {
        const int head = heads[group];
        const int wanted = static_cast<int>(patch.band[head].connect) - 1;
        source[group] = (wanted < 0 || wanted >= ud::kBands || (wanted >= head && wanted <= end_of[head])) ? -1 : wanted;
    }
    bool placed[ud::kBands] = {};
    int done = 0;
    while (done < count) {
        bool progress = false;
        for (int group = 0; group < count; ++group) {
            if (placed[group]) {
                continue;
            }
            int source_group = -1;
            for (int other = 0; other < count && source[group] >= 0; ++other) {
                source_group = heads[other] == head_of[source[group]] ? other : source_group;
            }
            if (source[group] < 0 || placed[source_group]) {
                placed[group] = true;
                ++done;
                progress = true;
            }
        }
        if (!progress) {                            // a ring: opened at its lowest group
            for (int group = 0; group < count; ++group) {
                if (!placed[group]) {
                    source[group] = -1;
                    opened[group] = true;
                    break;
                }
            }
        }
    }
    for (int band = 0; band < ud::kBands; ++band) {
        for (int group = 0; group < count; ++group) {
            if (heads[group] == head_of[band]) {
                nodes.parent[band] = source[group];
                nodes.opened[band] = opened[group];
            }
        }
    }
}

/// The time a band's group runs at: what is set, within the group's memory, scaled by a control.
double GroupMs(const Seen& seen, int band) {
    const int head = ud::GroupHead(seen.patch, band);
    const int end = ud::GroupEnd(seen.patch, head);
    double scale = 1.0;
    for (int member = head; member <= end; ++member) {
        scale = seen.time_scale[member] != 1.0f ? seen.time_scale[member] : scale;
    }
    const double set = WithinF(seen.patch.band[head].time_ms, 0.0f, LongestTimeMs(seen.patch, head));
    return set * scale;
}

/// The bands in a frame. A band that is off and that nothing in the graph listens to is marked for the tray: placed
/// as it would be, but not drawn there.
GraphNodes Place(const Seen& seen, const GraphFrame& frame) {
    GraphNodes nodes;
    Routing(seen.patch, nodes);
    bool shown[ud::kBands] = {};
    for (int band = 0; band < ud::kBands; ++band) {
        shown[band] = seen.patch.band[band].on;
    }
    for (int round = 0; round < ud::kBands; ++round) {   // what a band in the graph listens to, and its group's head
        for (int band = 0; band < ud::kBands; ++band) {
            if (shown[band] && nodes.parent[band] >= 0) {
                shown[nodes.parent[band]] = true;
            }
            if (shown[band]) {
                shown[ud::GroupHead(seen.patch, band)] = true;
            }
        }
    }
    bool done[ud::kBands] = {};
    for (int round = 0; round < ud::kBands; ++round) {
        for (int band = 0; band < ud::kBands; ++band) {
            const int parent = nodes.parent[band];
            if (done[band] || (parent >= 0 && !done[parent])) {
                continue;
            }
            nodes.tray[band] = !shown[band];
            nodes.group_ms[band] = GroupMs(seen, band);
            nodes.heard_ms[band] = nodes.group_ms[band] * seen.patch.band[band].tap / 100.0;
            nodes.arrival_ms[band] = (parent >= 0 ? nodes.arrival_ms[parent] : 0.0) + nodes.heard_ms[band];
            nodes.x[band] = frame.in_x() + seen.patch.band[band].pan / 10.0 * (frame.right - frame.left) / 2.0;
            nodes.y[band] = frame.bottom - Rise(nodes.arrival_ms[band], frame.longest_ms) * (frame.bottom - frame.top);
            done[band] = true;
        }
    }
    return nodes;
}

// ---- one VST3 window, interchangeable editor surfaces --------------------------------------------------------------------
// View owns the HWND and all VST3 faces. Only the UI thread touches these objects. A surface borrows the
// window and the editor state; it neither owns a second Plugin nor serialises a second copy of the patch.

struct EditorLayout {
    int width;
    int content_height;
    int bottom_margin;                              // Expert rounds the bottom margin separately at fractional DPI

    Steinberg_ViewRect SizeAt(float scale) const {
        const auto at = [scale](int n) { return static_cast<int>(static_cast<float>(n) * scale + 0.5f); };
        return Steinberg_ViewRect{0, 0, at(width), at(content_height) + at(bottom_margin)};
    }

    float ZoomFor(int w, int h, float base_scale, float from) const {
        const float by_width = static_cast<float>(w) / (static_cast<float>(width) * base_scale);
        const float by_height = static_cast<float>(h) / (static_cast<float>(content_height + bottom_margin) * base_scale);
        // Use the side the user moved further, even when the frame moves only horizontally or vertically.
        return ZoomWithin(std::fabs(by_width - from) >= std::fabs(by_height - from) ? by_width : by_height);
    }
};

/// The surface may request a resize. Only View can negotiate it with the host or change the HWND.
/// The shape of the mouse pointer a surface asks for; Default leaves it to the platform.
enum class Cursor : std::uint8_t { Default, Arrow, Hand, Text, Forbidden, Move, ResizeDiagonal };
/// Modifier keys held at this moment.
struct HeldKeys {
    bool shift = false, control = false, alt = false;
};

/// What a surface may ask of the platform that shows it: the window's services, in the window's device pixels.
/// The Win32 View implements it; nothing of Win32 reaches a surface through it.
class EditorHost {
  public:
    float Scale() const { return scale_; }
    float Zoom() const { return zoom_; }
    bool StripOpen() const { return strip_; }        // the strip of pages is open (0.8, UI-03) ...
    bool StripRoom() const { return strip_ && strip_room_; }     // ... under the layout, the window that much taller - or over it
    virtual void AskZoom(float wanted) = 0;
    virtual bool AskStrip(bool open) = 0;            // the strip opened or closed: false where it stays as it is
    virtual bool SwitchView(UiMode mode) = 0;
    virtual Steinberg_ViewRect SizeAt(float zoom) const = 0;
    virtual float ZoomFor(int width, int height, float from) const = 0;
    virtual bool Shown() const = 0;                 // a window exists to draw in and take input
    virtual void Invalidate(const RECT* area) = 0;   // draw this part again soon (nullptr: all)
    virtual void CapturePointer() = 0;              // keep the pointer's events while a button is held
    virtual void ReleasePointer() = 0;
    virtual bool WatchPointerLeaving() = 0;         // PointerLeft() follows when it leaves the window
    virtual POINT PointerAt() const = 0;
    virtual HeldKeys Held() const = 0;
    virtual void TakeFocus() = 0;                   // the keyboard to this window (a name or value typed)
    virtual void ReturnFocus() = 0;                 // back to where it was, if this window still has it
    virtual void SetTitle(const wchar_t* title) = 0;
    virtual RECT Client() const = 0;
    virtual void OpenLink(const wchar_t* url) = 0;  // a web page in the user's browser

  protected:
    ~EditorHost() = default;
    float scale_ = 1.0f;                            // device scale times the user's zoom
    float zoom_ = 1.0f;
    bool strip_ = false, strip_room_ = false;
};

// Preset browsing is private to the editor. Results hold actual bank places, never host
// parameter indices derived from a filtered row. Only stars are shared between sessions.
struct PresetLibrary {
    enum Bank { All, Factory, Legacy, User };
    enum Family { Any, Delay, Chorus, Reverb, Mod, Rhythm, Other, FamilyCount };
    static constexpr const wchar_t* banks[] = {L"All", L"Factory", L"Legacy", L"User"};
    static constexpr const wchar_t* types[] = {L"All types", L"Delay", L"Chorus", L"Reverb", L"Mod", L"Rhythm", L"Other"};
    Bank bank = All;
    Family family = Any;
    bool only_stars = false;
    std::wstring query;
    bool star[kPlaces] = {};
    int places[kPlaces] = {};
    unsigned tags[kPlaces] = {};
    int count = 0;

    static constexpr unsigned Mask(int type) { return 1u << type; }
    static unsigned Types(int place, const std::wstring& title) {
        const auto has = [&](const wchar_t* word) { return title.find(word) != std::wstring::npos; };
        unsigned result = 0;
        if (has(L"delay") || has(L"echo") || has(L"slapback") || has(L"doubling") || has(L"ping pong")) result |= Mask(Delay);
        if (has(L"chorus")) result |= Mask(Chorus);
        if (has(L"reverb") || has(L"verb")) result |= Mask(Reverb);
        if (has(L"flang") || has(L"tremolo") || has(L"rotary") || has(L"modulation") || has(L"phaser")) result |= Mask(Mod);
        if (has(L"rhythm") || has(L"beat") || has(L"dotted") || has(L"accelerando") || has(L"ritardando")) result |= Mask(Rhythm);
        if (!IsUser(place) && NumberOf(place) == 832) result |= Mask(Mod); // Doppler
        return result ? result : Mask(Other);
    }
    static std::wstring Lower(std::wstring text) { return os::Lower(std::move(text)); }
    bool Filtered() const { return only_stars || !query.empty() || bank != All || family != Any; }
    void Reset() {
        bank = All;
        family = Any;
        only_stars = false;
        query.clear();
    }
    int Index(int place) const {
        for (int i = 0; i < count; ++i) {
            if (places[i] == place) return i;
        }
        return -1;
    }
    void Build(const Plugin& plugin, bool saving) {
        count = 0;
        const auto filter = Lower(query);
        const bool slot_query = !filter.empty() && filter.find_first_not_of(L"0123456789") == std::wstring::npos;
        const bool user_query = filter.size() > 1 && filter[0] == L'u' && filter.find_first_not_of(L"0123456789", 1) == std::wstring::npos;
        for (int p = 0; p < kPlaces; ++p) {
            if (saving) {
                if (IsUser(p)) places[count++] = p;
                continue;
            }
            const bool user = IsUser(p), legacy = !user && NumberOf(p) <= 233;
            if ((only_stars && !star[p]) || (bank == User && !user) || (bank == Factory && user) || (bank == Legacy && !legacy)) continue;
            auto name = Lower(plugin.Name(p));
            if (name.empty() && Filtered()) continue;
            tags[p] = Types(p, name);
            if (family != Any && !(tags[p] & Mask(family))) continue;
            if (slot_query || user_query) {
                // The displayed index wins over an incidental number in a name. Three digits recall original IDs.
                wchar_t slot[16];
                CountOf(p, slot, 16);
                if (slot_query && filter.size() == 3 && !user) WideFormat(slot, 16, L"%03d", NumberOf(p));
                if (Lower(slot) != filter) continue;
            } else if (!filter.empty()) {
                wchar_t number[40];
                if (user) WideFormat(number, 40, L" u%d user", UserIndex(p) + 1);
                else WideFormat(number, 40, L" %d %03d factory", p + 1, NumberOf(p));
                name += number;
                bool match = true;
                for (auto at = filter.find_first_not_of(L' '); at != std::wstring::npos;) {
                    const auto next = filter.find(L' ', at);
                    if (name.find(filter.substr(at, next - at)) == std::wstring::npos) {
                        match = false;
                        break;
                    }
                    at = next == std::wstring::npos ? next : filter.find_first_not_of(L' ', next);
                }
                if (!match) continue;
            }
            places[count++] = p;
        }
    }

    // Stable factory IDs and U-slot IDs in a sidecar. Never change the shared bank or
    // the processor chunk. Re-read before each mutation to merge other instances' edits.
    bool Load(const std::wstring& path) {
        std::vector<unsigned char> data;
        const os::Read read = os::ReadWhole(path, data, 5 + kPlaces * 4);
        if (read == os::Read::Missing) {
            for (bool& flag : star) flag = false;
            return true;
        }
        const std::size_t length = data.size();
        if (read != os::Read::Ok || length < 4 || length % 4 || std::memcmp(data.data(), "AHF1", 4) != 0) return false;
        for (bool& flag : star) flag = false;
        for (std::size_t i = 4; i < length; i += 4) {
            const int p = PlaceOfNumber(static_cast<int>(TakeNumber(data.data() + i)));
            if (p >= 0) star[p] = true;
        }
        return true;
    }
    static std::wstring PathFor(const Plugin& plugin) {
        return plugin.bank_path().empty() ? std::wstring{} : plugin.bank_path() + L".favorites";
    }
    bool SetStar(const Plugin& plugin, int place, bool wanted) {
        const auto path = PathFor(plugin);
        if (path.empty() || place < 0 || place >= kPlaces) return false;
        MakeFoldersFor(path);
        os::Replacement out;                        // held alone: another copy of the plug-in starring meanwhile fails
        if (!out.Begin(path) || !Load(path)) return false;
        unsigned char data[4 + kPlaces * 4] = {'A','H','F','1'};
        std::size_t size = 4;
        for (int i = 0; i < kPlaces; ++i) {
            if (i == place ? wanted : star[i]) {
                PutNumber(data + size, NumberOf(i));
                size += 4;
            }
        }
        if (!out.Commit(data, size)) return false;
        star[place] = wanted;
        return true;
    }
};

/// Per editor, not per patch. Switching surfaces must preserve the selected tap, never focus, hover or drag.
struct EditorState {
    PresetLibrary library;
    Seen seen;
    unsigned last_solo = 0;
    int selected_band = 0;
    int strip_page = 0;                             // the strip's page, StripTab: shown, or shown last in this window

    void Attached() { place_seen_ = -1; }          // always publish the title to a newly created HWND

    std::uint32_t pedal_state = 0;
    bool running = false;
    int rate = 0;

    struct Changes {
        bool place;
        bool repaint;
    };

    /// Detect changes from automation, audio, edits in the window and other instances' user-bank writes.
    Changes Poll(Plugin& plugin) {
        if (++bank_ticks_ >= 25) {
            bank_ticks_ = 0;
            if (plugin.RefreshBank()) {
                place_seen_ = -1;                   // the slot may now have a different name
            }
        }
        const int place = plugin.shown_place();
        const bool changed_place = place != place_seen_;
        place_seen_ = place;
        const int level = plugin.shown_level();
        const unsigned mask = plugin.solo();
        bool repaint = changed_place || level != level_seen_ || mask != last_solo;
        last_solo = mask;
        level_seen_ = level;
        for (int i = 0; i < kControls; ++i) {
            const float position = plugin.shown_position(i);
            repaint = repaint || position != positions_seen_[i];
            positions_seen_[i] = position;
        }
        const float expression = plugin.shown_expression();
        repaint = repaint || expression != expression_seen_;
        expression_seen_ = expression;
        // Refresh even during continuous automation, before the next paint.
        repaint = plugin.Look(seen) || repaint;
        const std::uint32_t blocks = plugin.blocks_played();
        if (blocks != blocks_seen_) {
            blocks_seen_ = blocks;
            quiet_ticks_ = 0;
        } else if (quiet_ticks_ < kQuietTicks) {
            ++quiet_ticks_;
        }
        const bool playing = quiet_ticks_ < kQuietTicks;
        const std::uint32_t state = playing ? plugin.pedal_state()
                                            : Pack(ShownBeforePlaying(place, plugin.patch_view(place), plugin.shown_bypass()));
        const int sample_rate = plugin.sample_rate();
        repaint = repaint || state != pedal_state || playing != running || rate != sample_rate;
        pedal_state = state;
        running = playing;
        rate = sample_rate;
        return {changed_place, repaint};
    }

  private:
    int place_seen_ = -1;
    int level_seen_ = -1;
    float positions_seen_[kControls] = {};
    float expression_seen_ = 0.5f;
    int bank_ticks_ = 0;
    std::uint32_t blocks_seen_ = 0;
    int quiet_ticks_ = kQuietTicks;
};

/// One active surface per View. Per-surface resources are ready before the first paint and released on detach.
// Render to the same offscreen DC for WM_PAINT and WM_PRINTCLIENT. All coordinates are physical pixels;
// the view converts its logical units exactly once, including when the DAW supplies fractional scaling.
/// The drawing every surface does, whatever draws it on the screen: the primitives each platform's canvas gives
/// (Direct2D on Windows), and what is made of them here - shadows, the signal on a route, routes and links - so that
/// a new platform has only the primitives to write. Coordinates are the window's device pixels; radii, weights and
/// sizes given in design units are multiplied by Scale().
class VectorCanvas {
  public:
    virtual ~VectorCanvas() = default;

    enum Face { Caption, Regular, Strong, Header, Brand, Large, Title, Value, Logo, Lcd, Digits, Maker,
                // The text of the shared popups (menus, tips, typed values, About) in every layout - the sizes of
                // the layout's own rows, so that Compact keeps its smaller type.
                UiRow, UiName, UiCell, UiSmall, UiNode, UiValue, UiWordmark, FaceCount };
    enum Align { Left, Centre, Right };
    enum LineStyle { Solid, Dashed, Dotted };
    static constexpr unsigned kNoFill = 0xffffffffu;

    // ---- the primitives a platform's canvas draws ---------------------------------------------------------------
    virtual void Compact(bool compact) = 0;         // Compact's smaller UI type; the other layouts use the Wide sizes
    virtual void Origin(int x, int y) = 0;          // what follows is moved by (x, y)
    virtual void PushClip(const RECT& box) = 0;
    virtual void PopClip() = 0;
    virtual void Block(const RECT& r, unsigned rgb, float radius = 0) = 0;
    virtual void Frame(const RECT& r, unsigned rgb, float weight = 1, float radius = 0) = 0;
    virtual void Stroke(double x, double y, double x1, double y1, unsigned rgb, float weight = 1) = 0;
    virtual void Disc(double x, double y, float radius, unsigned rgb, float thickness = 0) = 0;
    virtual void Label(const RECT& box, const wchar_t* text, Face face, unsigned rgb, Align align = Centre, bool ellipsis = true) = 0;
    virtual void Bloom(float x, float y, float rx, float ry, unsigned colour, float opacity) = 0;
    virtual void Shade(const RECT& r, unsigned top, unsigned bottom, float radius) = 0;
    virtual void Polygon(const POINT* points, int count, unsigned rgb) = 0;
    virtual void Line(double x, double y, double x1, double y1, unsigned rgb, float width = 1, LineStyle style = Solid) = 0;
    virtual void Circle(double x, double y, float radius, unsigned fill, unsigned outline, float width = 1) = 0;
    /// A cubic Bezier from (x, y) to (x3, y3); false when it cannot be drawn (a straight line is used instead).
    virtual bool Curve(double x, double y, double x1, double y1, double x2, double y2, double x3, double y3, unsigned rgb, float weight,
                       LineStyle style = Solid) = 0;
    virtual int Measure(const wchar_t* text, Face face) = 0;

    float Scale() const { return scale_; }
    /// What follows is drawn at this opacity until it is set back to 1.
    void Opacity(float alpha) { opacity_ = alpha; }

    // ---- made of the primitives ------------------------------------------------------------------------------------

    /// The cubic Bezier a line follows: a route's (control points at 34 % and 66 % across, at the ends' heights) or a
    /// straight link's, both moved sideways so that the middle of the line lies `bend` pixels off the straight way
    /// (lines into one stack fan out this way).
    struct Bent {
        double x0, y0, x1, y1, x2, y2, x3, y3;
        void At(double t, double& x, double& y) const {
            const double mt = 1 - t;
            x = mt * mt * mt * x0 + 3 * mt * mt * t * x1 + 3 * mt * t * t * x2 + t * t * t * x3;
            y = mt * mt * mt * y0 + 3 * mt * mt * t * y1 + 3 * mt * t * t * y2 + t * t * t * y3;
        }
        void Tangent(double t, double& ux, double& uy) const {
            const double mt = 1 - t;
            ux = 3 * mt * mt * (x1 - x0) + 6 * mt * t * (x2 - x1) + 3 * t * t * (x3 - x2);
            uy = 3 * mt * mt * (y1 - y0) + 6 * mt * t * (y2 - y1) + 3 * t * t * (y3 - y2);
            const double length = std::hypot(ux, uy);
            if (length > 1e-9) {
                ux /= length;
                uy /= length;
            }
        }
    };
    static Bent BentPath(double x, double y, double tx, double ty, bool curved, double bend) {
        const double dx = tx - x, dy = ty - y, length = std::hypot(dx, dy);
        const double nx = length > 1e-9 ? -dy / length : 0.0, ny = length > 1e-9 ? dx / length : 0.0;
        const double push = bend / 0.75;            // a cubic's middle moves 3/4 of its control points' shift
        Bent b{x, y, 0, 0, 0, 0, tx, ty};
        if (curved) {
            b.x1 = x + dx * 0.34;
            b.y1 = y;
            b.x2 = tx - dx * 0.34;
            b.y2 = ty;
        } else {
            b.x1 = x + dx / 3;
            b.y1 = y + dy / 3;
            b.x2 = x + dx * 2 / 3;
            b.y2 = y + dy * 2 / 3;
        }
        b.x1 += nx * push;
        b.y1 += ny * push;
        b.x2 += nx * push;
        b.y2 += ny * push;
        return b;
    }
    /// A loop between circles that touch (graph::LoopPath), as a path to draw along.
    static Bent LoopOf(const graph::Cubic& c) { return Bent{c.x0, c.y0, c.x1, c.y1, c.x2, c.y2, c.x3, c.y3}; }
    /// An arrow at `t` along a bent path, pointing along it.
    void BentArrow(const Bent& b, double t, unsigned rgb, double back, double wing, double ahead, float weight) {
        double ax = 0, ay = 0, ux = 0, uy = 0;
        b.At(t, ax, ay);
        b.Tangent(t, ux, uy);
        ax += ux * ahead * scale_;
        ay += uy * ahead * scale_;
        for (int side : {-1, 1}) {
            Stroke(ax, ay, ax - (back * ux + side * wing * uy) * scale_, ay - (back * uy - side * wing * ux) * scale_, rgb, weight);
        }
    }
    /// A soft shadow under a popup: a few widening, fading rounded blocks offset downwards.
    void Shadow(const RECT& r, float radius, float strength = 1) {
        for (int i = 3; i >= 1; --i) {
            const int grow = static_cast<int>(i * 2 * scale_ + 0.5f), drop = static_cast<int>((1 + i) * scale_ + 0.5f);
            opacity_ = 0.10f * strength;
            Block(RECT{r.left - grow, r.top - grow + drop, r.right + grow, r.bottom + grow + drop}, 0x000000, radius + i * 2);
        }
        opacity_ = 1;
    }
    // Place both the core and its short, fading tail on the actual route. The symmetric cubic has
    // x control points at 34% and 66%, and y control points at the endpoint heights (see Route).
    // A loop between touching circles (`along`) carries its pulse along the loop instead.
    void Signal(double x, double y, double tx, double ty, float phase, float strength, float brightness, bool selected, bool straight, bool dusk,
                double bend = 0, const Bent* along = nullptr) {
        const double dx = tx - x, dy = ty - y;
        double length = std::hypot(dx, dy);
        if (along) {
            length = 0;
            double px = along->x0, py = along->y0;
            for (int k = 1; k <= 16; ++k) {
                double qx = 0, qy = 0;
                along->At(k / 16.0, qx, qy);
                length += std::hypot(qx - px, qy - py);
                px = qx;
                py = qy;
            }
        }
        if (length < 38 * scale_ || strength <= 0) {
            return;
        }
        const bool curve = !along && !straight && length >= 56 * scale_;
        const Bent path = along ? *along : BentPath(x, y, tx, ty, curve, bend);
        const double tail = std::fmin(0.18, 33.0 * scale_ / length);
        const float opacity = (0.38f + 0.62f * strength) * (selected ? 1.0f : 0.72f);
        const unsigned glow = dusk ? (selected ? 0xff8052 : 0xbcb9ff) : (selected ? 0x55ffda : 0x82ceff);
        const auto spot = [&](double a, double b, float r, unsigned colour, float alpha) {
            Opacity(std::fmin(1.0f, alpha * opacity * brightness));
            Disc(a, b, r, colour);
        };
        const double centre = 0.055 + 0.94 * phase;
        for (int i = 12; i >= 0; --i) {
            const double t = centre - tail * i / 12;
            if (t < 0) {
                continue;
            }
            double a = x + dx * (curve ? t * (1.02 + t * (-0.06 + 0.04 * t)) : t);
            double b = y + dy * (curve ? t * t * (3 - 2 * t) : t);
            if (along || bend != 0) {
                path.At(t, a, b);
            }
            const float weight = 1.0f - i / 13.0f;
            if (i) {
                spot(a, b, (selected ? 3.5f : 2.6f) * weight + 0.8f, glow, 0.42f * weight);
            } else {
                const float r = (selected ? 3.8f : 2.9f) * (0.75f + 0.4f * strength);
                spot(a, b, r * 2.75f, glow, 0.10f);
                spot(a, b, r * 1.85f, glow, 0.23f);
                spot(a, b, r * 1.23f, glow, 0.95f);
                spot(a, b, r * 0.83f, selected ? (dusk ? 0xfff6d8 : 0xffffff) : (dusk ? 0xf2efff : 0xd9f6ff), 1.0f);
            }
        }
        Opacity(1.0f);
    }

    // Symmetric Bezier: its midpoint and tangent give the arrow a stable position and direction.
    void Route(double x, double y, double tx, double ty, unsigned rgb, float weight, double bend = 0) {
        const double dx = tx - x, dy = ty - y;
        if (bend != 0) {
            const Bent path = BentPath(x, y, tx, ty, std::hypot(dx, dy) >= 56 * scale_, bend);
            if (Curve(path.x0, path.y0, path.x1, path.y1, path.x2, path.y2, path.x3, path.y3, rgb, weight)) {
                BentArrow(path, 0.5, rgb, 8, 4, 4, 2);
                return;
            }
        }
        if (std::hypot(dx, dy) < 56 * scale_) {
            Link(x, y, tx, ty, rgb, weight, false, true);
            return;
        }
        if (!Curve(x, y, x + dx * 0.34, y, tx - dx * 0.34, ty, tx, ty, rgb, weight)) {
            Link(x, y, tx, ty, rgb, weight, false, true);
            return;
        }
        const double length = std::hypot(dx * 0.66, dy);
        const double ux = dx * 0.66 / length, uy = dy / length;
        const double ax = x + dx / 2 + ux * 4 * scale_, ay = y + dy / 2 + uy * 4 * scale_;
        for (int side : {-1, 1}) {
            Stroke(ax, ay, ax - (8 * ux + side * 4 * uy) * scale_, ay - (8 * uy - side * 4 * ux) * scale_, rgb, 2);
        }
    }
    void Link(double x, double y, double tx, double ty, unsigned rgb, float weight, bool dotted, bool directed, double bend = 0) {
        const double dx = tx - x, dy = ty - y, length = std::hypot(dx, dy);
        if (length < 0.5) {
            return;
        }
        if (bend != 0) {
            const Bent path = BentPath(x, y, tx, ty, false, bend);
            if (Curve(path.x0, path.y0, path.x1, path.y1, path.x2, path.y2, path.x3, path.y3, rgb, weight, dotted ? Dashed : Solid)) {
                if (directed && length > 40 * scale_) {
                    BentArrow(path, 0.55, rgb, 7, 4, 0, 1.8f);
                }
                return;
            }
        }
        const double ux = dx / length, uy = dy / length;
        if (dotted) {
            for (double along = 0; along < length; along += 7 * scale_) {
                const double end = std::fmin(along + 3 * scale_, length);
                Stroke(x + along * ux, y + along * uy, x + end * ux, y + end * uy, rgb, weight);
            }
        } else {
            Stroke(x, y, tx, ty, rgb, weight);
        }
        if (directed && length > 40 * scale_) {
            const double ax = x + dx * 0.55, ay = y + dy * 0.55;
            for (int side : {-1, 1}) {
                Stroke(ax, ay, ax - (7 * ux + side * 4 * uy) * scale_, ay - (7 * uy - side * 4 * ux) * scale_, rgb, 1.8f);
            }
        }
    }
    /// A link along a loop between touching circles (LoopOf); its arrow at the loop's middle, where it runs across.
    void LoopLink(const Bent& path, unsigned rgb, float weight, bool dotted, bool directed) {
        if (!Curve(path.x0, path.y0, path.x1, path.y1, path.x2, path.y2, path.x3, path.y3, rgb, weight, dotted ? Dashed : Solid)) {
            double px = path.x0, py = path.y0;
            for (int k = 1; k <= 24; ++k) {
                double qx = 0, qy = 0;
                path.At(k / 24.0, qx, qy);
                Stroke(px, py, qx, qy, rgb, weight);
                px = qx;
                py = qy;
            }
        }
        if (directed) {
            BentArrow(path, 0.5, rgb, 7, 4, 3, 1.8f);
        }
    }

  protected:
    float scale_ = 0;
    float opacity_ = 1;
    bool compact_ = false;
};

#if defined(_WIN32)
/// The canvas on Windows: Direct2D and DirectWrite, drawing into a GDI device context (a buffer the View shows).
class Direct2DCanvas final : public VectorCanvas {
  public:
    Direct2DCanvas() = default;
    Direct2DCanvas(const Direct2DCanvas&) = delete;
    Direct2DCanvas& operator=(const Direct2DCanvas&) = delete;
    ~Direct2DCanvas() override { Release(); }


    void Release() {
        Drop(dash_);
        Drop(dot_);
        Drop(brush_);
        Drop(target_);
        for (auto& font : fonts_) {
            Drop(font);
        }
        Drop(write_);
        Drop(factory_);
    }

    /// Compact's smaller UI type; the other layouts use the Wide sizes.
    void Compact(bool compact) override {
        if (compact != compact_) {
            Release();
            compact_ = compact;
        }
    }
    /// `clear`: a frame of its own; without it the pass draws over what the DC already holds (the popups' pass).
    bool Begin(HDC dc, const RECT& client, float scale, bool dusk = false, bool clear = true) {
        if (client.right <= 0 || client.bottom <= 0) {
            return false;
        }
        if (scale != scale_) {
            Release();
            scale_ = scale;
        }
        if ((!target_ && !Create()) || FAILED(target_->BindDC(dc, &client))) {
            Release();
            return false;
        }
        target_->BeginDraw();
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        if (clear) {
            target_->Clear(Colour(dusk ? 0x100f1a : 0x0f1319));
        }
        return true;
    }
    void Origin(int x, int y) override {
        target_->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(x), static_cast<float>(y)));
    }
    void PushClip(const RECT& box) override { target_->PushAxisAlignedClip(Rect(box), D2D1_ANTIALIAS_MODE_ALIASED); }
    void PopClip() override { target_->PopAxisAlignedClip(); }
    bool End() {
        if (FAILED(target_->EndDraw())) {
            Release();                              // e.g. D2DERR_RECREATE_TARGET: use GDI this frame
            return false;
        }
        return true;
    }

    void Block(const RECT& r, unsigned rgb, float radius) override {
        const float corner = radius * scale_;
        if (corner > 0) {
            target_->FillRoundedRectangle(D2D1::RoundedRect(Rect(r), corner, corner), Ink(rgb));
        } else {
            target_->FillRectangle(Rect(r), Ink(rgb));
        }
    }
    /// An outline inside `r`, on whole device pixels however thin.
    void Frame(const RECT& r, unsigned rgb, float weight, float radius) override {
        const float w = weight * scale_ >= 1 ? weight * scale_ : 1, inset = w / 2;
        const D2D1_RECT_F box = D2D1::RectF(r.left + inset, r.top + inset, r.right - inset, r.bottom - inset);
        const float corner = radius * scale_;
        if (corner > 0) {
            target_->DrawRoundedRectangle(D2D1::RoundedRect(box, corner, corner), Ink(rgb), w);
        } else {
            target_->DrawRectangle(box, Ink(rgb), w);
        }
    }
    /// A filled polygon through device-pixel points (the small arrows of steps and drop-downs).
    void Polygon(const POINT* points, int count, unsigned rgb) override {
        ID2D1PathGeometry* path = nullptr;
        ID2D1GeometrySink* sink = nullptr;
        if (count >= 3 && SUCCEEDED(factory_->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(points[0].x + 0.5f, points[0].y + 0.5f), D2D1_FIGURE_BEGIN_FILLED);
            for (int i = 1; i < count; ++i) {
                sink->AddLine(D2D1::Point2F(points[i].x + 0.5f, points[i].y + 0.5f));
            }
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (SUCCEEDED(sink->Close())) {
                target_->FillGeometry(path, Ink(rgb));
            }
        }
        Drop(sink);
        Drop(path);
    }
    /// A line `width` device pixels wide (as a GDI pen), solid, dashed or dotted; on pixel centres when thin.
    void Line(double x, double y, double x1, double y1, unsigned rgb, float width, LineStyle style) override {
        const float w = width >= 1 ? width : 1, offset = static_cast<int>(w + 0.5f) % 2 ? 0.5f : 0.0f;
        target_->DrawLine(D2D1::Point2F(x + offset, y + offset), D2D1::Point2F(x1 + offset, y1 + offset), Ink(rgb), w,
                          style == Dashed ? dash_ : style == Dotted ? dot_ : nullptr);
    }
    /// A circle of `radius` device pixels: filled with `fill` unless it is kNoFill, outlined `width` pixels wide.
    void Circle(double x, double y, float radius, unsigned fill, unsigned outline, float width) override {
        const auto shape = D2D1::Ellipse(D2D1::Point2F(x + 0.5f, y + 0.5f), radius, radius);
        if (fill != kNoFill) {
            target_->FillEllipse(shape, Ink(fill));
        }
        target_->DrawEllipse(shape, Ink(outline), width >= 1 ? width : 1);
    }
    /// The width of `text` set in `face`, in device pixels.
    int Measure(const wchar_t* text, Face face) override {
        IDWriteTextLayout* layout = nullptr;
        DWRITE_TEXT_METRICS metrics{};
        int width = 0;
        const UINT32 length = static_cast<UINT32>(std::wcslen(text));
        const bool made = write_ && fonts_[face] && (Classic(face)
            ? SUCCEEDED(write_->CreateGdiCompatibleTextLayout(text, length, fonts_[face], 100000, 1000, 1.0f, nullptr, FALSE, &layout))
            : SUCCEEDED(write_->CreateTextLayout(text, length, fonts_[face], 100000, 1000, &layout)));
        if (made && SUCCEEDED(layout->GetMetrics(&metrics))) {
            width = static_cast<int>(std::ceil(metrics.widthIncludingTrailingWhitespace));
        }
        Drop(layout);
        return width;
    }
    void Stroke(double x, double y, double x1, double y1, unsigned rgb, float weight) override {
        target_->DrawLine(D2D1::Point2F(x, y), D2D1::Point2F(x1, y1), Ink(rgb), weight * scale_);
    }
    void Disc(double x, double y, float radius, unsigned rgb, float thickness) override {
        const float r = radius * scale_;
        const auto shape = D2D1::Ellipse(D2D1::Point2F(x, y), r, r);
        if (thickness > 0) {
            target_->DrawEllipse(shape, Ink(rgb), thickness * scale_);
        } else {
            target_->FillEllipse(shape, Ink(rgb));
        }
    }
    /// `ellipsis`: a UI face's text too long for the box ends in ... (GDI's DT_END_ELLIPSIS); without it the text
    /// is set whole, as GDI set a label that only just fits.
    void Label(const RECT& box, const wchar_t* text, Face face, unsigned rgb, Align align, bool ellipsis) override {
        IDWriteTextFormat* format = fonts_[face];
        format->SetTextAlignment(align == Centre ? DWRITE_TEXT_ALIGNMENT_CENTER : align == Left
                                 ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_TRAILING);
        const bool whole = face >= UiRow && !ellipsis;
        if (whole) {
            const DWRITE_TRIMMING none = {DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
            format->SetTrimming(&none, nullptr);
        }
        target_->DrawText(text, static_cast<UINT32>(std::wcslen(text)), format, Rect(box), Ink(rgb),
                          whole ? D2D1_DRAW_TEXT_OPTIONS_NONE : D2D1_DRAW_TEXT_OPTIONS_CLIP,
                          Classic(face) ? DWRITE_MEASURING_MODE_GDI_CLASSIC : DWRITE_MEASURING_MODE_NATURAL);
        if (whole) {
            Trim(format);
        }
    }
    // Soft elliptical light on the map. The colour and opacity fade out before the
    // bounds so that a neighbouring panel never picks up a square edge.
    void Bloom(float x, float y, float rx, float ry, unsigned colour, float opacity) override {
        D2D1_COLOR_F centre = Colour(colour), edge = centre;
        centre.a = opacity;
        edge.a = 0;
        const D2D1_GRADIENT_STOP stops[] = {{0, centre}, {1, edge}};
        ID2D1GradientStopCollection* palette = nullptr;
        ID2D1RadialGradientBrush* glow = nullptr;
        const auto point = D2D1::Point2F(x, y);
        const auto shape = D2D1::RadialGradientBrushProperties(point, D2D1::Point2F(0, 0), rx, ry);
        if (SUCCEEDED(target_->CreateGradientStopCollection(stops, 2, &palette)) &&
            SUCCEEDED(target_->CreateRadialGradientBrush(shape, palette, &glow))) {
            target_->FillEllipse(D2D1::Ellipse(point, rx, ry), glow);
        }
        Drop(glow);
        Drop(palette);
    }
    // Metal and bakelite highlights, in device pixels like the rest of this canvas.
    void Shade(const RECT& r, unsigned top, unsigned bottom, float radius) override {
        const D2D1_GRADIENT_STOP stops[] = {{0, Colour(top)}, {1, Colour(bottom)}};
        ID2D1GradientStopCollection* palette = nullptr;
        ID2D1LinearGradientBrush* gradient = nullptr;
        const auto axis = D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, r.top), D2D1::Point2F(0, r.bottom));
        if (SUCCEEDED(target_->CreateGradientStopCollection(stops, 2, &palette)) &&
            SUCCEEDED(target_->CreateLinearGradientBrush(axis, palette, &gradient))) {
            const float corner = radius * scale_;
            target_->FillRoundedRectangle(D2D1::RoundedRect(Rect(r), corner, corner), gradient);
        } else {
            Block(r, top, radius);
        }
        Drop(gradient);
        Drop(palette);
    }


    bool Curve(double x, double y, double x1, double y1, double x2, double y2, double x3, double y3, unsigned rgb, float weight,
               LineStyle style) override {
        ID2D1PathGeometry* path = nullptr;
        ID2D1GeometrySink* sink = nullptr;
        bool drawn = false;
        if (SUCCEEDED(factory_->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x3, y3)));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            if (SUCCEEDED(sink->Close())) {
                target_->DrawGeometry(path, Ink(rgb), weight * scale_, style == Dashed ? dash_ : style == Dotted ? dot_ : nullptr);
                drawn = true;
            }
        }
        Drop(sink);
        Drop(path);
        return drawn;
    }

  private:
    /// Compact's dense grid was laid out with GDI's text widths: its UI faces keep them.
    bool Classic(Face face) const { return compact_ && face >= UiRow; }
    void Trim(IDWriteTextFormat* format) {
        IDWriteInlineObject* dots = nullptr;
        const DWRITE_TRIMMING trimming = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (SUCCEEDED(write_->CreateEllipsisTrimmingSign(format, &dots))) {
            format->SetTrimming(&trimming, dots);
        }
        Drop(dots);
    }
    template<class T> static void Drop(T*& object) {
        if (object) {
            object->Release();
            object = nullptr;
        }
    }
    static D2D1_RECT_F Rect(const RECT& r) { return D2D1::RectF(r.left, r.top, r.right, r.bottom); }
    static D2D1_COLOR_F Colour(unsigned rgb) { return D2D1::ColorF(rgb, 1.0f); }
    ID2D1Brush* Ink(unsigned rgb) {
        D2D1_COLOR_F colour = Colour(rgb);
        colour.a = opacity_;
        brush_->SetColor(colour);
        return brush_;
    }
    bool Create() {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory_)) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&write_)))) {
            return false;
        }
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(factory_->CreateDCRenderTarget(&props, &target_)) ||
            FAILED(target_->CreateSolidColorBrush(Colour(0xffffff), &brush_))) {
            return false;
        }
        const auto pen = [&](D2D1_DASH_STYLE dashes, ID2D1StrokeStyle** style) {
            return SUCCEEDED(factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10.0f, dashes, 0.0f), nullptr, 0, style));
        };
        if (!pen(D2D1_DASH_STYLE_DASH, &dash_) || !pen(D2D1_DASH_STYLE_DOT, &dot_)) {
            return false;
        }
        // The Ui faces match the GDI fonts they replace: Segoe UI at the layout's row sizes.
        const float sizes[FaceCount] = {12, 14, 14, 16, 20, 26, 20, 34, 26, 22, 43, 10,
                                        compact_ ? 13.0f : 15.0f, compact_ ? 13.0f : 16.0f, compact_ ? 12.0f : 14.0f,
                                        compact_ ? 11.0f : 13.0f, compact_ ? 11.0f : 14.0f, 22, 40};
        for (int i = 0; i < FaceCount; ++i) {
            auto& format = fonts_[i];
            const bool wordmark = i == Brand || i == Logo || i == UiWordmark;
            const bool plain = i == UiRow || i == UiCell || i == UiSmall;
            const auto weight = i == UiNode ? DWRITE_FONT_WEIGHT_BOLD
                : i == Regular || plain || (wordmark && i != UiWordmark) ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_SEMI_BOLD;
            const auto family = wordmark ? L"Constantia" : i == Lcd || i == Digits ? L"Consolas" : L"Segoe UI";
            if (FAILED(write_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                sizes[i] * scale_, L"en-us", &format))) {
                return false;
            }
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            if (i >= UiRow) {                       // as GDI's DT_END_ELLIPSIS: a long menu item ends in ...
                Trim(format);
            }
        }
        return true;
    }
    ID2D1Factory* factory_ = nullptr;
    IDWriteFactory* write_ = nullptr;
    ID2D1DCRenderTarget* target_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    ID2D1StrokeStyle* dash_ = nullptr;
    ID2D1StrokeStyle* dot_ = nullptr;
    IDWriteTextFormat* fonts_[FaceCount] = {};
};
#elif defined(__APPLE__)
/// The canvas on macOS: CoreGraphics, drawing into a bitmap in memory that the View puts on its NSView - the same
/// primitives, sizes and rules as Direct2D's on Windows. Coordinates are points, as the host's sizes on macOS are; the
/// bitmap has the screen's pixels (two to a point on a Retina screen), so everything is drawn sharp. The type is the
/// system's (San Francisco for Segoe UI), Georgia for the wordmark, Menlo for the displays, each set as much smaller as
/// makes a line of it as long as in Windows' font; CoreText takes characters a font lacks from another by itself.
class CoreGraphicsCanvas final : public VectorCanvas {
  public:
    CoreGraphicsCanvas() = default;
    CoreGraphicsCanvas(const CoreGraphicsCanvas&) = delete;
    CoreGraphicsCanvas& operator=(const CoreGraphicsCanvas&) = delete;
    ~CoreGraphicsCanvas() override { Release(); }

    void Release() {
        mac::Api& m = mac::Api::Get();
        if (frame_ != nullptr) {
            m.CGContextRelease(frame_);
            frame_ = nullptr;
        }
        if (space_ != nullptr) {
            m.CGColorSpaceRelease(space_);
            space_ = nullptr;
        }
        for (Font& font : fonts_) {
            if (font.font != nullptr) {
                m.CFRelease(font.font);
            }
        }
        fonts_.clear();
        width_ = height_ = 0;
        density_ = 0;
    }

    void Compact(bool compact) override { compact_ = compact; }
    /// The frame, `width` by `height` points at `density` pixels a point, to draw in. `clear`: a frame of its own, on
    /// the paper; without it what the frame holds stays, and only the parts drawn change (the tiles).
    bool Begin(int width, int height, float density, float scale, bool clear = true) {
        mac::Api& m = mac::Api::Get();
        if (!m.loaded || width <= 0 || height <= 0 || !(density > 0)) {
            return false;
        }
        scale_ = scale;
        if (frame_ == nullptr || width != width_ || height != height_ || density != density_) {
            if (frame_ != nullptr) {
                m.CGContextRelease(frame_);
                frame_ = nullptr;
            }
            if (space_ == nullptr) {
                space_ = m.CGColorSpaceCreateWithName(*m.kCGColorSpaceSRGB);
            }
            const std::size_t pixels_wide = static_cast<std::size_t>(std::lround(width * density));
            const std::size_t pixels_high = static_cast<std::size_t>(std::lround(height * density));
            frame_ = m.CGBitmapContextCreate(nullptr, pixels_wide, pixels_high, 8, 0, space_,
                                             mac::kCGImageAlphaPremultipliedFirst | mac::kCGBitmapByteOrder32Little);
            if (frame_ == nullptr) {
                return false;
            }
            // Points, the top left at (0, 0) and y down, as on the other systems.
            m.CGContextTranslateCTM(frame_, 0, static_cast<double>(pixels_high));
            m.CGContextScaleCTM(frame_, density, -density);
            m.CGContextSetTextMatrix(frame_, mac::CGAffineTransform{1, 0, 0, -1, 0, 0});    // the type upright again
            width_ = width;
            height_ = height;
            density_ = density;
            clear = true;
        }
        m.CGContextSaveGState(frame_);
        origin_x_ = origin_y_ = 0;
        if (clear) {
            m.CGContextSetRGBFillColor(frame_, 0x0f / 255.0, 0x13 / 255.0, 0x19 / 255.0, 1.0);
            m.CGContextFillRect(frame_, mac::CGRect{{0, 0}, {static_cast<double>(width), static_cast<double>(height)}});
        }
        drawing_ = true;
        return true;
    }
    bool End() {
        if (!drawing_) {
            return false;
        }
        mac::Api::Get().CGContextRestoreGState(frame_);
        drawing_ = false;
        clips_.clear();
        return true;
    }
    /// The frame as an image (copied only when the frame is drawn in again), for the view to put on the screen.
    mac::CGImageRef Image() const { return frame_ != nullptr ? mac::Api::Get().CGBitmapContextCreateImage(frame_) : nullptr; }
    int Width() const { return width_; }
    int Height() const { return height_; }
    float Density() const { return density_; }

    void Origin(int x, int y) override {
        mac::Api::Get().CGContextTranslateCTM(frame_, x - origin_x_, y - origin_y_);
        origin_x_ = x;
        origin_y_ = y;
    }
    void PushClip(const RECT& box) override {
        mac::Api& m = mac::Api::Get();
        m.CGContextSaveGState(frame_);
        clips_.push_back({origin_x_, origin_y_});
        m.CGContextClipToRect(frame_, Rect(box.left, box.top, box.right, box.bottom));
    }
    void PopClip() override {
        mac::Api::Get().CGContextRestoreGState(frame_);
        if (!clips_.empty()) {
            origin_x_ = clips_.back().first;
            origin_y_ = clips_.back().second;
            clips_.pop_back();
        }
    }

    void Block(const RECT& r, unsigned rgb, float radius) override {
        Rounded(r.left, r.top, r.right, r.bottom, radius * scale_);
        Fill(rgb);
        mac::Api::Get().CGContextFillPath(frame_);
    }
    /// An outline inside `r`, on whole pixels however thin.
    void Frame(const RECT& r, unsigned rgb, float weight, float radius) override {
        mac::Api& m = mac::Api::Get();
        const double w = weight * scale_ >= 1 ? weight * scale_ : 1, inset = w / 2;
        Rounded(r.left + inset, r.top + inset, r.right - inset, r.bottom - inset, radius * scale_);
        Pen(w, Solid);
        Ink(rgb);
        m.CGContextStrokePath(frame_);
    }
    /// A filled polygon through points (the small arrows of steps and drop-downs).
    void Polygon(const POINT* points, int count, unsigned rgb) override {
        mac::Api& m = mac::Api::Get();
        if (count < 3) {
            return;
        }
        m.CGContextBeginPath(frame_);
        m.CGContextMoveToPoint(frame_, points[0].x + 0.5, points[0].y + 0.5);
        for (int i = 1; i < count; ++i) {
            m.CGContextAddLineToPoint(frame_, points[i].x + 0.5, points[i].y + 0.5);
        }
        m.CGContextClosePath(frame_);
        Fill(rgb);
        m.CGContextFillPath(frame_);
    }
    /// A line `width` points wide (as a GDI pen), solid, dashed or dotted; on pixel centres when thin.
    void Line(double x, double y, double x1, double y1, unsigned rgb, float width, LineStyle style) override {
        mac::Api& m = mac::Api::Get();
        const double w = width >= 1 ? width : 1, offset = static_cast<int>(w + 0.5) % 2 ? 0.5 : 0.0;
        m.CGContextBeginPath(frame_);
        m.CGContextMoveToPoint(frame_, x + offset, y + offset);
        m.CGContextAddLineToPoint(frame_, x1 + offset, y1 + offset);
        Pen(w, style);
        Ink(rgb);
        m.CGContextStrokePath(frame_);
        Pen(1, Solid);
    }
    /// A circle of `radius` points: filled with `fill` unless it is kNoFill, outlined `width` points wide.
    void Circle(double x, double y, float radius, unsigned fill, unsigned outline, float width) override {
        mac::Api& m = mac::Api::Get();
        if (fill != kNoFill) {
            m.CGContextBeginPath(frame_);
            m.CGContextAddArc(frame_, x + 0.5, y + 0.5, radius, 0, 2 * kPi, 0);
            Fill(fill);
            m.CGContextFillPath(frame_);
        }
        m.CGContextBeginPath(frame_);
        m.CGContextAddArc(frame_, x + 0.5, y + 0.5, radius, 0, 2 * kPi, 0);
        Pen(width >= 1 ? width : 1, Solid);
        Ink(outline);
        m.CGContextStrokePath(frame_);
    }
    /// The width of `text` set in `face`, in points.
    int Measure(const wchar_t* text, Face face) override {
        if (!mac::Api::Get().loaded) {
            return 0;
        }
        const Typeset line = Set(text, std::wcslen(text), face);
        return static_cast<int>(std::ceil(line.width));
    }
    void Stroke(double x, double y, double x1, double y1, unsigned rgb, float weight) override {
        mac::Api& m = mac::Api::Get();
        m.CGContextBeginPath(frame_);
        m.CGContextMoveToPoint(frame_, x, y);
        m.CGContextAddLineToPoint(frame_, x1, y1);
        Pen(weight * scale_, Solid);
        Ink(rgb);
        m.CGContextStrokePath(frame_);
    }
    void Disc(double x, double y, float radius, unsigned rgb, float thickness) override {
        mac::Api& m = mac::Api::Get();
        m.CGContextBeginPath(frame_);
        m.CGContextAddArc(frame_, x, y, radius * scale_, 0, 2 * kPi, 0);
        if (thickness > 0) {
            Pen(thickness * scale_, Solid);
            Ink(rgb);
            m.CGContextStrokePath(frame_);
        } else {
            Fill(rgb);
            m.CGContextFillPath(frame_);
        }
    }
    /// As Direct2D's: centred up and down; a UI face's text too long for the box ends in ... unless `ellipsis` is
    /// false - then it is set whole; the other faces are cut at the box. The wordmark is set smaller instead.
    void Label(const RECT& box, const wchar_t* text, Face face, unsigned rgb, Align align, bool ellipsis) override {
        mac::Api& m = mac::Api::Get();
        std::wstring line(text);
        const double room = box.right - box.left;
        Typeset set = Set(line.c_str(), line.size(), face);
        const bool interface_face = face >= UiRow, wordmark = face == Brand || face == Logo || face == UiWordmark;
        const bool whole = interface_face && !ellipsis;
        if (wordmark && set.width > room && room > 0) {
            fit_ = room / set.width;
            Drop(set);
            set = Set(line.c_str(), line.size(), face);
        } else if (interface_face && ellipsis && set.width > room) {
            std::wstring shorter(text);
            Drop(set);
            for (;;) {
                const std::wstring tried = shorter + L"\u2026";
                set = Set(tried.c_str(), tried.size(), face);
                if (shorter.empty() || set.width <= room) {
                    break;
                }
                Drop(set);
                shorter.pop_back();
            }
        }
        const double x = align == Left ? box.left : align == Right ? box.right - set.width : box.left + (room - set.width) / 2;
        const double y = box.top + (box.bottom - box.top - (set.ascent + set.descent)) / 2 + set.ascent;
        if (!whole) {
            PushClip(box);
        }
        Fill(rgb);                                  // the type takes the context's fill colour
        m.CGContextSetTextPosition(frame_, x, y);
        if (set.line != nullptr) {
            m.CTLineDraw(set.line, frame_);
        }
        if (!whole) {
            PopClip();
        }
        Drop(set);
        fit_ = 1.0;
    }
    // Soft elliptical light on the map, fading out before its edge.
    void Bloom(float x, float y, float rx, float ry, unsigned colour, float opacity) override {
        mac::Api& m = mac::Api::Get();
        if (rx < 0.5f || ry < 0.5f) {
            return;
        }
        const double components[8] = {Red(colour), Green(colour), Blue(colour), opacity, Red(colour), Green(colour), Blue(colour), 0};
        const double stops[2] = {0, 1};
        mac::CGGradientRef glow = m.CGGradientCreateWithColorComponents(space_, components, stops, 2);
        m.CGContextSaveGState(frame_);
        m.CGContextTranslateCTM(frame_, x, y);
        m.CGContextScaleCTM(frame_, rx, ry);
        m.CGContextDrawRadialGradient(frame_, glow, mac::CGPoint{0, 0}, 0, mac::CGPoint{0, 0}, 1, 0);
        m.CGContextRestoreGState(frame_);
        m.CGGradientRelease(glow);
    }
    // Metal and bakelite highlights.
    void Shade(const RECT& r, unsigned top, unsigned bottom, float radius) override {
        mac::Api& m = mac::Api::Get();
        const double components[8] = {Red(top), Green(top), Blue(top), 1, Red(bottom), Green(bottom), Blue(bottom), 1};
        const double stops[2] = {0, 1};
        mac::CGGradientRef gradient = m.CGGradientCreateWithColorComponents(space_, components, stops, 2);
        m.CGContextSaveGState(frame_);
        Rounded(r.left, r.top, r.right, r.bottom, radius * scale_);
        m.CGContextClip(frame_);
        m.CGContextDrawLinearGradient(frame_, gradient, mac::CGPoint{0, static_cast<double>(r.top)},
                                      mac::CGPoint{0, static_cast<double>(r.bottom)}, 0);
        m.CGContextRestoreGState(frame_);
        m.CGGradientRelease(gradient);
    }
    bool Curve(double x, double y, double x1, double y1, double x2, double y2, double x3, double y3, unsigned rgb, float weight,
               LineStyle style) override {
        mac::Api& m = mac::Api::Get();
        m.CGContextBeginPath(frame_);
        m.CGContextMoveToPoint(frame_, x, y);
        m.CGContextAddCurveToPoint(frame_, x1, y1, x2, y2, x3, y3);
        Pen(weight * scale_, style);
        Ink(rgb);
        m.CGContextStrokePath(frame_);
        Pen(1, Solid);
        return true;
    }

  private:
    static constexpr double kPi = 3.14159265358979323846;
    static double Red(unsigned rgb) { return ((rgb >> 16) & 0xff) / 255.0; }
    static double Green(unsigned rgb) { return ((rgb >> 8) & 0xff) / 255.0; }
    static double Blue(unsigned rgb) { return (rgb & 0xff) / 255.0; }
    static mac::CGRect Rect(double left, double top, double right, double bottom) { return {{left, top}, {right - left, bottom - top}}; }
    void Ink(unsigned rgb) { mac::Api::Get().CGContextSetRGBStrokeColor(frame_, Red(rgb), Green(rgb), Blue(rgb), opacity_); }
    void Fill(unsigned rgb) { mac::Api::Get().CGContextSetRGBFillColor(frame_, Red(rgb), Green(rgb), Blue(rgb), opacity_); }
    /// The line's width and its dashes: Direct2D's dash of 2 and gap of 2, its dot of 1 and gap of 2, in widths.
    void Pen(double width, LineStyle style) {
        mac::Api& m = mac::Api::Get();
        m.CGContextSetLineWidth(frame_, width);
        m.CGContextSetLineCap(frame_, mac::kCGLineCapButt);
        m.CGContextSetLineJoin(frame_, mac::kCGLineJoinMiter);
        const double dash[2] = {2 * width, 2 * width}, dot[2] = {width, 2 * width};
        m.CGContextSetLineDash(frame_, 0, style == Dashed ? dash : style == Dotted ? dot : nullptr, style == Solid ? 0 : 2);
    }
    /// A rectangle with corners of `radius` as the path (no corners at 0).
    void Rounded(double left, double top, double right, double bottom, double radius) {
        mac::Api& m = mac::Api::Get();
        m.CGContextBeginPath(frame_);
        const double most = std::fmin(right - left, bottom - top) / 2;
        const double r = radius < most ? radius : most;
        if (r <= 0) {
            m.CGContextAddRect(frame_, Rect(left, top, right, bottom));
            return;
        }
        m.CGContextMoveToPoint(frame_, right - r, top);
        m.CGContextAddArc(frame_, right - r, top + r, r, -kPi / 2, 0, 0);
        m.CGContextAddArc(frame_, right - r, bottom - r, r, 0, kPi / 2, 0);
        m.CGContextAddArc(frame_, left + r, bottom - r, r, kPi / 2, kPi, 0);
        m.CGContextAddArc(frame_, left + r, top + r, r, kPi, 3 * kPi / 2, 0);
        m.CGContextClosePath(frame_);
    }

    // ---- type ---------------------------------------------------------------------------------------------------
    enum Kind { SansKind, SemiBoldKind, BoldKind, MonoKind, SerifKind, SerifStrongKind, KindCount };
    // Two lines - small letters and capitals, capitals only (the labels) - and their lengths in ems in Segoe UI, its
    // Semibold and Bold, Consolas Bold, Constantia and its Bold: the smaller of the two scales keeps both within them.
    static constexpr const char* kMatchLines[2] = {"Feedback EFFECT LEVEL 0123456789 Reverb", "EFFECT LEVEL DIRECT PAN TEMPO FEEDBACK"};
    static constexpr double kWindowsEms[2][KindCount] = {{19.4293, 19.8253, 20.6334, 21.4500, 19.4671, 20.4001},
                                                         {20.1016, 20.6837, 21.3869, 20.9000, 21.7901, 22.5661}};
    struct Font {
        int kind;
        double size;
        mac::CTFontRef font;
    };
    struct Typeset {
        mac::CTLineRef line = nullptr;
        double width = 0, ascent = 0, descent = 0;
    };
    static Kind KindOf(Face face) {
        const bool wordmark = face == Brand || face == Logo || face == UiWordmark;
        const bool plain = face == UiRow || face == UiCell || face == UiSmall;
        const bool normal = face == Regular || plain || (wordmark && face != UiWordmark);
        return wordmark ? (normal ? SerifKind : SerifStrongKind) : face == Lcd || face == Digits ? MonoKind
               : face == UiNode ? BoldKind : normal ? SansKind : SemiBoldKind;
    }
    /// The font of a kind at a size, made once.
    mac::CTFontRef FontOf(int kind, double size) {
        mac::Api& m = mac::Api::Get();
        for (const Font& known : fonts_) {
            if (known.kind == kind && known.size == size) {
                return known.font;
            }
        }
        mac::CTFontRef font = nullptr;
        switch (kind) {
            case SansKind: font = m.CTFontCreateUIFontForLanguage(mac::kCTFontUIFontSystem, size, nullptr); break;
            case BoldKind: font = m.CTFontCreateUIFontForLanguage(mac::kCTFontUIFontEmphasizedSystem, size, nullptr); break;
            case SemiBoldKind: {
                // the system's type at semibold weight (0.3, as NSFontWeightSemibold)
                mac::CTFontRef plain = m.CTFontCreateUIFontForLanguage(mac::kCTFontUIFontSystem, size, nullptr);
                if (plain != nullptr) {
                    const double weight = 0.3;
                    mac::CFNumberRef number = m.CFNumberCreate(nullptr, mac::kCFNumberDoubleType, &weight);
                    const void* trait_keys[1] = {*m.kCTFontWeightTrait};
                    const void* trait_values[1] = {number};
                    mac::CFDictionaryRef traits = m.CFDictionaryCreate(nullptr, trait_keys, trait_values, 1, m.kCFTypeDictionaryKeyCallBacks,
                                                                       m.kCFTypeDictionaryValueCallBacks);
                    const void* keys[1] = {*m.kCTFontTraitsAttribute};
                    const void* values[1] = {traits};
                    mac::CFDictionaryRef attributes = m.CFDictionaryCreate(nullptr, keys, values, 1, m.kCFTypeDictionaryKeyCallBacks,
                                                                           m.kCFTypeDictionaryValueCallBacks);
                    mac::CTFontDescriptorRef from = m.CTFontCopyFontDescriptor(plain);
                    mac::CTFontDescriptorRef heavier = from != nullptr ? m.CTFontDescriptorCreateCopyWithAttributes(from, attributes) : nullptr;
                    font = heavier != nullptr ? m.CTFontCreateWithFontDescriptor(heavier, size, nullptr) : nullptr;
                    for (mac::CFTypeRef made : {static_cast<mac::CFTypeRef>(number), static_cast<mac::CFTypeRef>(traits),
                                                static_cast<mac::CFTypeRef>(attributes), static_cast<mac::CFTypeRef>(from),
                                                static_cast<mac::CFTypeRef>(heavier)}) {
                        if (made != nullptr) {
                            m.CFRelease(made);
                        }
                    }
                    if (font == nullptr) {
                        font = plain;
                    } else {
                        m.CFRelease(plain);
                    }
                }
                break;
            }
            default: {
                const mac::String name(kind == MonoKind ? "Menlo-Bold" : kind == SerifKind ? "Georgia" : "Georgia-Bold");
                font = m.CTFontCreateWithName(name.get(), size, nullptr);
                break;
            }
        }
        fonts_.push_back({kind, size, font});
        return font;
    }
    /// How much smaller than its size a kind is set, so that its lines are as long as in Windows' font - measured at the
    /// size it is set in, once: San Francisco has an optical size of its own for small type, wider than for large.
    double Matched(int kind, double size) {
        for (const MatchedSize& known : matched_) {
            if (known.kind == kind && known.size == size) {
                return known.ratio;
            }
        }
        mac::Api& m = mac::Api::Get();
        double ratio = 1.0;
        for (int which = 0; which < 2; ++which) {
            const std::string ascii = kMatchLines[which];
            const std::wstring line(ascii.begin(), ascii.end());
            const Typeset set = Line(line.c_str(), line.size(), FontOf(kind, size));
            if (set.width > 0) {
                ratio = std::fmin(ratio, kWindowsEms[which][kind] * size / set.width);
            }
            if (set.line != nullptr) {
                m.CFRelease(set.line);
            }
        }
        ratio = ratio < 0.8 ? 0.8 : ratio;
        matched_.push_back({kind, size, ratio});
        return ratio;
    }
    Typeset Line(const wchar_t* text, std::size_t length, mac::CTFontRef font) {
        mac::Api& m = mac::Api::Get();
        Typeset set;
        if (font == nullptr) {
            return set;
        }
        const mac::String string(text, length);
        const void* keys[2] = {*m.kCTFontAttributeName, *m.kCTForegroundColorFromContextAttributeName};
        const void* values[2] = {font, *m.kCFBooleanTrue};
        mac::CFDictionaryRef attributes = m.CFDictionaryCreate(nullptr, keys, values, 2, m.kCFTypeDictionaryKeyCallBacks,
                                                               m.kCFTypeDictionaryValueCallBacks);
        mac::CFAttributedStringRef attributed = m.CFAttributedStringCreate(nullptr, string.get(), attributes);
        set.line = attributed != nullptr ? m.CTLineCreateWithAttributedString(attributed) : nullptr;
        if (set.line != nullptr) {
            double leading = 0;
            set.width = m.CTLineGetTypographicBounds(set.line, &set.ascent, &set.descent, &leading);
            set.ascent = m.CTFontGetAscent(font);           // the font's, not the line's: the same for every text
            set.descent = m.CTFontGetDescent(font);
        }
        if (attributed != nullptr) {
            m.CFRelease(attributed);
        }
        if (attributes != nullptr) {
            m.CFRelease(attributes);
        }
        return set;
    }
    /// `text` set in the face's font at Direct2D's size for it.
    Typeset Set(const wchar_t* text, std::size_t length, Face face) {
        const float sizes[FaceCount] = {12, 14, 14, 16, 20, 26, 20, 34, 26, 22, 43, 10,
                                        compact_ ? 13.0f : 15.0f, compact_ ? 13.0f : 16.0f, compact_ ? 12.0f : 14.0f,
                                        compact_ ? 11.0f : 13.0f, compact_ ? 11.0f : 14.0f, 22, 40};
        const int kind = KindOf(face);
        const double nominal = std::round(sizes[face] * scale_ * fit_ * 4) / 4;          // quarter points: few fonts made
        const double size = std::round(nominal * Matched(kind, nominal) * 4) / 4;
        return Line(text, length, FontOf(kind, size));
    }
    static void Drop(Typeset& set) {
        if (set.line != nullptr) {
            mac::Api::Get().CFRelease(set.line);
            set.line = nullptr;
        }
    }

    mac::CGContextRef frame_ = nullptr;
    mac::CGColorSpaceRef space_ = nullptr;
    int width_ = 0, height_ = 0;                    // points
    float density_ = 0;                             // pixels a point
    bool drawing_ = false;
    int origin_x_ = 0, origin_y_ = 0;
    std::vector<std::pair<int, int>> clips_;        // the origin at each PushClip, as the state it saves
    std::vector<Font> fonts_;
    double fit_ = 1.0;                              // the wordmark set smaller to fit its box
    struct MatchedSize {
        int kind;
        double size, ratio;
    };
    std::vector<MatchedSize> matched_;              // each kind's scale against Windows' font, at each size it is set in
};
#else
/// The canvas on Linux: Cairo, drawing into an image in memory that the View puts on its X window - the same
/// primitives, sizes and rules as Direct2D's on Windows. The type is Noto's: Sans for Segoe UI, Serif for Constantia
/// (the wordmark), Sans Mono for Consolas (the displays); where Noto is not there, fontconfig puts the system's in.
class CairoCanvas final : public VectorCanvas {
  public:
    CairoCanvas() = default;
    CairoCanvas(const CairoCanvas&) = delete;
    CairoCanvas& operator=(const CairoCanvas&) = delete;
    ~CairoCanvas() override { Release(); }

    void Release() {
        cairo::Api& c = cairo::Api::Get();
        if (context_ != nullptr) {
            c.destroy(context_);
            context_ = nullptr;
        }
        if (frame_ != nullptr) {
            c.surface_destroy(frame_);
            frame_ = nullptr;
        }
        if (measure_ != nullptr) {
            c.destroy(measure_);
            measure_ = nullptr;
        }
        if (measure_frame_ != nullptr) {
            c.surface_destroy(measure_frame_);
            measure_frame_ = nullptr;
        }
        width_ = height_ = 0;
    }

    void Compact(bool compact) override { compact_ = compact; }
    /// The frame, `width` by `height` device pixels, to draw in. `clear`: a frame of its own, on the paper; without it
    /// what the frame holds stays, and only the parts drawn change (the tiles).
    bool Begin(int width, int height, float scale, bool clear = true) {
        cairo::Api& c = cairo::Api::Get();
        if (!c.loaded || width <= 0 || height <= 0) {
            return false;
        }
        scale_ = scale;
        if (frame_ == nullptr || width != width_ || height != height_) {
            if (frame_ != nullptr) {
                c.surface_destroy(frame_);
            }
            frame_ = c.image_surface_create(cairo::FormatRgb24, width, height);
            if (c.surface_status(frame_) != cairo::StatusSuccess) {
                c.surface_destroy(frame_);
                frame_ = nullptr;
                return false;
            }
            width_ = width;
            height_ = height;
            clear = true;
        }
        context_ = c.create(frame_);
        if (c.status(context_) != cairo::StatusSuccess) {
            c.destroy(context_);
            context_ = nullptr;
            return false;
        }
        if (clear) {
            c.set_source_rgba(context_, 0x0f / 255.0, 0x13 / 255.0, 0x19 / 255.0, 1.0);
            c.paint(context_);
        }
        return true;
    }
    bool End() {
        cairo::Api& c = cairo::Api::Get();
        if (context_ == nullptr) {
            return false;
        }
        const bool fine = c.status(context_) == cairo::StatusSuccess;
        c.destroy(context_);
        context_ = nullptr;
        c.surface_flush(frame_);
        return fine;
    }
    /// The frame's pixels: 32 bits each, blue in the lowest byte - what an X server's 24-bit visual takes.
    const unsigned char* Pixels() const { return frame_ != nullptr ? cairo::Api::Get().image_surface_get_data(frame_) : nullptr; }
    int Stride() const { return frame_ != nullptr ? cairo::Api::Get().image_surface_get_stride(frame_) : 0; }
    int Width() const { return width_; }
    int Height() const { return height_; }

    void Origin(int x, int y) override {
        cairo::Api& c = cairo::Api::Get();
        c.identity_matrix(context_);
        c.translate(context_, x, y);
    }
    void PushClip(const RECT& box) override {
        cairo::Api& c = cairo::Api::Get();
        c.save(context_);
        c.new_path(context_);
        c.rectangle(context_, box.left, box.top, box.right - box.left, box.bottom - box.top);
        c.clip(context_);
    }
    void PopClip() override { cairo::Api::Get().restore(context_); }

    void Block(const RECT& r, unsigned rgb, float radius) override {
        cairo::Api& c = cairo::Api::Get();
        Rounded(r.left, r.top, r.right, r.bottom, radius * scale_);
        Ink(rgb);
        c.fill(context_);
    }
    /// An outline inside `r`, on whole device pixels however thin.
    void Frame(const RECT& r, unsigned rgb, float weight, float radius) override {
        cairo::Api& c = cairo::Api::Get();
        const double w = weight * scale_ >= 1 ? weight * scale_ : 1, inset = w / 2;
        Rounded(r.left + inset, r.top + inset, r.right - inset, r.bottom - inset, radius * scale_);
        Ink(rgb);
        c.set_line_width(context_, w);
        c.stroke(context_);
    }
    /// A filled polygon through device-pixel points (the small arrows of steps and drop-downs).
    void Polygon(const POINT* points, int count, unsigned rgb) override {
        cairo::Api& c = cairo::Api::Get();
        if (count < 3) {
            return;
        }
        c.new_path(context_);
        c.move_to(context_, points[0].x + 0.5, points[0].y + 0.5);
        for (int i = 1; i < count; ++i) {
            c.line_to(context_, points[i].x + 0.5, points[i].y + 0.5);
        }
        c.close_path(context_);
        Ink(rgb);
        c.fill(context_);
    }
    /// A line `width` device pixels wide (as a GDI pen), solid, dashed or dotted; on pixel centres when thin.
    void Line(double x, double y, double x1, double y1, unsigned rgb, float width, LineStyle style) override {
        cairo::Api& c = cairo::Api::Get();
        const double w = width >= 1 ? width : 1, offset = static_cast<int>(w + 0.5) % 2 ? 0.5 : 0.0;
        c.new_path(context_);
        c.move_to(context_, x + offset, y + offset);
        c.line_to(context_, x1 + offset, y1 + offset);
        Pen(w, style);
        Ink(rgb);
        c.stroke(context_);
        Pen(1, Solid);
    }
    /// A circle of `radius` device pixels: filled with `fill` unless it is kNoFill, outlined `width` pixels wide.
    void Circle(double x, double y, float radius, unsigned fill, unsigned outline, float width) override {
        cairo::Api& c = cairo::Api::Get();
        if (fill != kNoFill) {
            c.new_path(context_);
            c.arc(context_, x + 0.5, y + 0.5, radius, 0, 2 * kPi);
            Ink(fill);
            c.fill(context_);
        }
        c.new_path(context_);
        c.arc(context_, x + 0.5, y + 0.5, radius, 0, 2 * kPi);
        c.set_line_width(context_, width >= 1 ? width : 1);
        Ink(outline);
        c.stroke(context_);
    }
    /// The width of `text` set in `face`, in device pixels.
    int Measure(const wchar_t* text, Face face) override {
        cairo::Api& c = cairo::Api::Get();
        if (!c.loaded) {
            return 0;
        }
        return static_cast<int>(std::ceil(Advance(Measurer(), text, face)));
    }
    void Stroke(double x, double y, double x1, double y1, unsigned rgb, float weight) override {
        cairo::Api& c = cairo::Api::Get();
        c.new_path(context_);
        c.move_to(context_, x, y);
        c.line_to(context_, x1, y1);
        c.set_line_width(context_, weight * scale_);
        Ink(rgb);
        c.stroke(context_);
    }
    void Disc(double x, double y, float radius, unsigned rgb, float thickness) override {
        cairo::Api& c = cairo::Api::Get();
        c.new_path(context_);
        c.arc(context_, x, y, radius * scale_, 0, 2 * kPi);
        Ink(rgb);
        if (thickness > 0) {
            c.set_line_width(context_, thickness * scale_);
            c.stroke(context_);
        } else {
            c.fill(context_);
        }
    }
    /// As Direct2D's: centred up and down; a UI face's text too long for the box ends in ... unless `ellipsis` is
    /// false - then it is set whole; the other faces are cut at the box. The wordmark is set smaller instead: Noto
    /// Serif is wider than Constantia, and the name is not to lose its last letter.
    void Label(const RECT& box, const wchar_t* text, Face face, unsigned rgb, Align align, bool ellipsis) override {
        cairo::Api& c = cairo::Api::Get();
        std::wstring line(text);
        const double room = box.right - box.left;
        double width = Advance(context_, line, face);
        const bool interface_face = face >= UiRow, wordmark = face == Brand || face == Logo || face == UiWordmark;
        const bool whole = interface_face && !ellipsis;
        if (wordmark && width > room && room > 0) {
            fit_ = room / width;
            width = Advance(context_, line, face);
        } else if (interface_face && ellipsis && width > room) {
            std::wstring shorter(text);
            while (!shorter.empty() && Advance(context_, shorter + L"\u2026", face) > room) {
                shorter.pop_back();
            }
            line = shorter + L"\u2026";
            width = Advance(context_, line, face);
        }
        Type(context_, face);
        cairo::FontExtents font{};
        c.font_extents(context_, &font);
        const double x = align == Left ? box.left : align == Right ? box.right - width : box.left + (room - width) / 2;
        const double y = box.top + (box.bottom - box.top - (font.ascent + font.descent)) / 2 + font.ascent;
        if (!whole) {
            PushClip(box);
        }
        c.new_path(context_);
        c.move_to(context_, x, y);
        Ink(rgb);
        for (const Run& run : Runs(line, face)) {
            Type(context_, face, run.font);
            c.show_text(context_, run.text.c_str());      // and the point moves on to where the next run begins
        }
        if (!whole) {
            PopClip();
        }
        fit_ = 1.0;
    }
    // Soft elliptical light on the map, fading out before its edge.
    void Bloom(float x, float y, float rx, float ry, unsigned colour, float opacity) override {
        cairo::Api& c = cairo::Api::Get();
        if (rx < 0.5f || ry < 0.5f) {
            return;
        }
        cairo::Pattern* glow = c.pattern_create_radial(0, 0, 0, 0, 0, 1);
        c.pattern_add_color_stop_rgba(glow, 0, Red(colour), Green(colour), Blue(colour), opacity);
        c.pattern_add_color_stop_rgba(glow, 1, Red(colour), Green(colour), Blue(colour), 0);
        c.save(context_);
        c.translate(context_, x, y);
        c.scale(context_, rx, ry);
        c.new_path(context_);
        c.arc(context_, 0, 0, 1, 0, 2 * kPi);
        c.set_source(context_, glow);
        c.fill(context_);
        c.restore(context_);
        c.pattern_destroy(glow);
    }
    // Metal and bakelite highlights.
    void Shade(const RECT& r, unsigned top, unsigned bottom, float radius) override {
        cairo::Api& c = cairo::Api::Get();
        cairo::Pattern* gradient = c.pattern_create_linear(0, r.top, 0, r.bottom);
        c.pattern_add_color_stop_rgba(gradient, 0, Red(top), Green(top), Blue(top), 1);
        c.pattern_add_color_stop_rgba(gradient, 1, Red(bottom), Green(bottom), Blue(bottom), 1);
        Rounded(r.left, r.top, r.right, r.bottom, radius * scale_);
        c.set_source(context_, gradient);
        c.fill(context_);
        c.pattern_destroy(gradient);
    }
    bool Curve(double x, double y, double x1, double y1, double x2, double y2, double x3, double y3, unsigned rgb, float weight,
               LineStyle style) override {
        cairo::Api& c = cairo::Api::Get();
        c.new_path(context_);
        c.move_to(context_, x, y);
        c.curve_to(context_, x1, y1, x2, y2, x3, y3);
        Pen(weight * scale_, style);
        Ink(rgb);
        c.stroke(context_);
        Pen(1, Solid);
        return true;
    }

  private:
    static constexpr double kPi = 3.14159265358979323846;
    static double Red(unsigned rgb) { return ((rgb >> 16) & 0xff) / 255.0; }
    static double Green(unsigned rgb) { return ((rgb >> 8) & 0xff) / 255.0; }
    static double Blue(unsigned rgb) { return (rgb & 0xff) / 255.0; }
    void Ink(unsigned rgb) { cairo::Api::Get().set_source_rgba(context_, Red(rgb), Green(rgb), Blue(rgb), opacity_); }
    /// The line's width and its dashes: Direct2D's dash of 2 and gap of 2, its dot of 1 and gap of 2, in widths.
    void Pen(double width, LineStyle style) {
        cairo::Api& c = cairo::Api::Get();
        c.set_line_width(context_, width);
        c.set_line_cap(context_, cairo::LineCapButt);
        c.set_line_join(context_, cairo::LineJoinMiter);
        const double dash[2] = {2 * width, 2 * width}, dot[2] = {width, 2 * width};
        c.set_dash(context_, style == Dashed ? dash : style == Dotted ? dot : nullptr, style == Solid ? 0 : 2, 0);
    }
    /// A rectangle with corners of `radius` as the path (no corners at 0).
    void Rounded(double left, double top, double right, double bottom, double radius) {
        cairo::Api& c = cairo::Api::Get();
        c.new_path(context_);
        const double most = std::fmin(right - left, bottom - top) / 2;
        const double r = radius < most ? radius : most;
        if (r <= 0) {
            c.rectangle(context_, left, top, right - left, bottom - top);
            return;
        }
        c.new_sub_path(context_);
        c.arc(context_, right - r, top + r, r, -kPi / 2, 0);
        c.arc(context_, right - r, bottom - r, r, 0, kPi / 2);
        c.arc(context_, left + r, bottom - r, r, kPi / 2, kPi);
        c.arc(context_, left + r, top + r, r, kPi, 3 * kPi / 2);
        c.close_path(context_);
    }
    /// The face's type: Direct2D's sizes and weights, Noto's families - or, for `font` above 0, the fallback of that
    /// number, for the characters the face's own font does not have.
    void Type(cairo::Context* context, Face face, int font = 0) {
        cairo::Api& c = cairo::Api::Get();
        const float sizes[FaceCount] = {12, 14, 14, 16, 20, 26, 20, 34, 26, 22, 43, 10,
                                        compact_ ? 13.0f : 15.0f, compact_ ? 13.0f : 16.0f, compact_ ? 12.0f : 14.0f,
                                        compact_ ? 11.0f : 13.0f, compact_ ? 11.0f : 14.0f, 22, 40};
        const bool wordmark = face == Brand || face == Logo || face == UiWordmark;
        const bool plain = face == UiRow || face == UiCell || face == UiSmall;
        const bool bold = face == UiNode;
        const bool normal = face == Regular || plain || (wordmark && face != UiWordmark);
        const int kind = wordmark ? (normal ? SerifKind : SerifStrongKind) : face == Lcd || face == Digits ? MonoKind
                         : bold ? BoldKind : normal ? SansKind : SemiBoldKind;
        const char* family = font > 0 ? kFallbacks[font - 1] : kFamilies[kind];
        const double size = sizes[face] * scale_ * fit_ * Matched(kind);     // first: it measures with the measuring context
        c.select_font_face(context, family, cairo::SlantNormal, bold ? cairo::WeightBold : cairo::WeightNormal);
        c.set_font_size(context, size);
    }

    // Noto is wider than Segoe UI, Consolas and Constantia (Sans by 6 %, Mono by 9 %), and Windows' sizes are what the
    // layouts were drawn for: each kind of type is set as much smaller as makes a line of it as long as in Windows' font
    // - measured once on the font fontconfig gives, Noto or another; never larger than the size asked for.
    enum Kind { SansKind, SemiBoldKind, BoldKind, MonoKind, SerifKind, SerifStrongKind, KindCount };
    static constexpr const char* kFamilies[KindCount] = {"Noto Sans", "Noto Sans SemiBold", "Noto Sans", "Noto Sans Mono SemiBold",
                                                         "Noto Serif", "Noto Serif SemiBold"};
    // Two lines: one of small letters and capitals, one of capitals only (the labels) - a font may be wider in one than
    // in the other, and the smaller of the two scales keeps both within the room Windows' font has.
    static constexpr const char* kMatchLines[2] = {"Feedback EFFECT LEVEL 0123456789 Reverb", "EFFECT LEVEL DIRECT PAN TEMPO FEEDBACK"};
    // their lengths in ems in Segoe UI, its Semibold and Bold, Consolas Bold, Constantia and its Bold
    static constexpr double kWindowsEms[2][KindCount] = {{19.4293, 19.8253, 20.6334, 21.4500, 19.4671, 20.4001},
                                                         {20.1016, 20.6837, 21.3869, 20.9000, 21.7901, 22.5661}};
    double Matched(int kind) {
        cairo::Api& c = cairo::Api::Get();
        if (matched_[kind] > 0) {
            return matched_[kind];
        }
        cairo::Context* context = Measurer();
        c.select_font_face(context, kFamilies[kind], cairo::SlantNormal, kind == BoldKind ? cairo::WeightBold : cairo::WeightNormal);
        c.set_font_size(context, 100);
        double ratio = 1.0;
        for (int line = 0; line < 2; ++line) {
            cairo::TextExtents extents{};
            c.text_extents(context, kMatchLines[line], &extents);
            if (extents.x_advance > 0) {
                ratio = std::fmin(ratio, kWindowsEms[line][kind] * 100 / extents.x_advance);
            }
        }
        matched_[kind] = ratio < 0.8 ? 0.8 : ratio;
        return matched_[kind];
    }

    // Noto Sans has no arrows, stars, check marks or the drop-downs' triangles, and Cairo's simple text takes every
    // character from one font: the text is set in runs, each in the first font that has its characters.
    static constexpr const char* kFallbacks[] = {"DejaVu Sans", "Noto Sans Symbols2", "Noto Sans Symbols", "Noto Sans Math",
                                                 "FreeSerif", "Symbola"};
    static constexpr int kFallbackCount = static_cast<int>(sizeof(kFallbacks) / sizeof(kFallbacks[0]));
    struct Run {
        std::string text;      // UTF-8
        int font;              // 0: the face's own, n: kFallbacks[n - 1]
    };
    cairo::Context* Measurer() {
        cairo::Api& c = cairo::Api::Get();
        if (measure_ == nullptr) {
            measure_frame_ = c.image_surface_create(cairo::FormatRgb24, 1, 1);
            measure_ = c.create(measure_frame_);
        }
        return measure_;
    }
    /// Whether `font` (0 the face's own) has a glyph for `character`.
    bool Has(Face face, int font, wchar_t character) {
        cairo::Api& c = cairo::Api::Get();
        cairo::Context* context = Measurer();
        const float fit = fit_;
        fit_ = 1.0;
        Type(context, face, font);
        fit_ = fit;
        const std::string one = os::Utf8(std::wstring(1, character));
        cairo::Glyph* glyphs = nullptr;
        int count = 0;
        const int status = c.scaled_font_text_to_glyphs(c.get_scaled_font(context), 0, 0, one.c_str(), static_cast<int>(one.size()), &glyphs,
                                                        &count, nullptr, nullptr, nullptr);
        const bool has = status == cairo::StatusSuccess && count == 1 && glyphs != nullptr && glyphs[0].index != 0;
        if (glyphs != nullptr) {
            c.glyph_free(glyphs);
        }
        return has;
    }
    /// The font a character is set in: the face's own if it has it, else the first fallback that does (remembered).
    int FontFor(Face face, wchar_t character) {
        if (character < 0x80 || !cairo::Api::Get().glyphs) {
            return 0;
        }
        const std::uint64_t key = static_cast<std::uint64_t>(face) << 32 | static_cast<std::uint32_t>(character);
        for (const auto& known : fonts_for_) {
            if (known.first == key) {
                return known.second;
            }
        }
        int chosen = 0;
        for (int font = 0; font <= kFallbackCount; ++font) {
            if (Has(face, font, character)) {
                chosen = font;
                break;
            }
        }
        fonts_for_.push_back({key, chosen});
        return chosen;
    }
    std::vector<Run> Runs(const std::wstring& text, Face face) {
        std::vector<Run> runs;
        std::wstring part;
        int font = -1;
        for (const wchar_t character : text) {
            const int its = FontFor(face, character);
            if (its != font && !part.empty()) {
                runs.push_back({os::Utf8(part), font});
                part.clear();
            }
            font = its;
            part += character;
        }
        if (!part.empty()) {
            runs.push_back({os::Utf8(part), font});
        }
        return runs;
    }
    /// The width of `text` in `face`, run by run.
    double Advance(cairo::Context* context, const std::wstring& text, Face face) {
        cairo::Api& c = cairo::Api::Get();
        double width = 0;
        for (const Run& run : Runs(text, face)) {
            Type(context, face, run.font);
            cairo::TextExtents extents{};
            c.text_extents(context, run.text.c_str(), &extents);
            width += extents.x_advance;
        }
        return width;
    }

    cairo::Surface* frame_ = nullptr;
    cairo::Context* context_ = nullptr;
    cairo::Surface* measure_frame_ = nullptr;      // a pixel to measure text with between frames
    cairo::Context* measure_ = nullptr;
    std::vector<std::pair<std::uint64_t, int>> fonts_for_;   // face and character: the font found to have it
    double fit_ = 1.0;                              // the wordmark set smaller to fit its box
    double matched_[KindCount] = {};                // each kind's size against Windows' font, once measured
    int width_ = 0, height_ = 0;
};
#endif

class EditorSurface {
  public:
    virtual UiMode Mode() const = 0;
    virtual EditorLayout Layout() const = 0;
    virtual void Prepare() = 0;
    virtual void Finish() = 0;
    virtual void ScaleChanged() = 0;
    virtual RECT MeterBounds() const = 0;
    // Drawing: the platform begins its canvas over its buffer, the surface draws in it, the platform shows it.
    virtual void Render(const RECT& client) = 0;     // the whole frame
    virtual int Tiles(RECT* tiles, int room) = 0;     // parts that may be drawn alone now (meters, scope, lamp)
    virtual void RenderTile(const RECT& tile) = 0;   // one of them, the canvas moved to its corner
    virtual unsigned PaperRgb() const = 0;           // what a frame that could not be drawn shows
    void LostFrame() { lost_frame_ = true; }        // draw the whole frame again at the next tick
    // Input, in the window's device pixels.
    virtual void PointerDown(int x, int y, bool twice, bool shift, bool control) = 0;
    virtual void PointerMoved(int x, int y, bool shift) = 0;
    virtual void PointerUp(int x, int y) = 0;
    virtual void PointerRight(int x, int y) = 0;
    virtual void PointerLost() = 0;                  // the platform took the pointer away mid-drag
    virtual void PointerLeft() = 0;
    virtual Cursor CursorAt(int x, int y) = 0;
    virtual bool WantsTyping() const = 0;           // a value is typed: tab, characters and arrows are ours
    virtual void FocusLost() = 0;
    virtual bool WindowKey(int code, wchar_t letter, HeldKeys held) = 0;   // a key the window itself received
    virtual bool WindowChar(wchar_t letter) = 0;
    virtual bool Wheel(int x, int y, int amount, bool shift) = 0;
    virtual bool KeyDown(wchar_t key, int code, int modifiers) = 0;
    virtual bool KeyUp(int code, int modifiers) const = 0;

    void Tick() {
        plugin_.FollowMidiPlace();                  // a preset MIDI chose (0.8)
        plugin_.SyncAppliedMorph();                 // Morph where the host's lane has taken the processor
        const EditorState::Changes changes = state_.Poll(plugin_);
        if (changes.place) {
            Title(state_.seen.place);
        }
        OnTick(changes.place);
        const unsigned revision = plugin_.meters().Update();
        if (changes.repaint || lost_frame_) {
            lost_frame_ = false;
            Redraw();
        } else if (revision != meter_revision_ && host_.Shown()) {
            const RECT area = MeterBounds();
            host_.Invalidate(&area);
        }
        meter_revision_ = revision;
    }

  protected:
    EditorSurface(EditorHost& host, Plugin& plugin, EditorState& state) : host_(host), plugin_(plugin), state_(state) {}
    ~EditorSurface() = default;                     // the concrete surface is owned by value, not by a base pointer
    virtual void OnTick(bool place_changed) = 0;

    EditorHost& host_;
    Plugin& plugin_;
    EditorState& state_;
    unsigned meter_revision_ = 0;
    bool lost_frame_ = false;                       // the last frame could not be drawn: draw it again

    void Redraw() {
        host_.Invalidate(nullptr);
    }

    void Look() {
        plugin_.Look(state_.seen);
        Redraw();
    }

    // Keep the native title available to screen readers and hosts even when the surface draws its own name.
    void Title(int place) {
        host_.SetTitle(plugin_.Label(place).c_str());
    }
};

namespace expert {

// ---- Expert mode ------------------------------------------------------------------------------------------------------------
//
//   [<][>] [ 1* Legacy Chorus 01                   v] [   Level  0.0 dB   ] [Controls v]
//   +---------------------------------------------------------------------------------+
//   |  CONNECT: the bands as ChowMatrix draws its delays - IN at the bottom, each band  |
//   |  as far up as it is heard late after the input, to the left or right as panned    |
//   +---------------------------------------------------------------------------------+
//   | BAND     1     2     3     4     5     6     7     8   (the bands' buttons: on)   |
//   | TIME     23.6  30.0  ...                                                          |
//   | ...      the parameters of the eight bands, as on the original's panel            |
//   | INPUT    on    on    ...                                                          |
//   +---------------------------------------------------------------------------------+
//   EFFECT LEVEL [8.5] DIRECT LEVEL [5.0] DIRECT PAN [C] LEVEL [0.0] TEMPO [120.0] [Sync to host]
//
// The patch (the parameter "Patch"): its number - 1 .. 90 the factory's, U1 .. U90 the user's -, a star after it when
// the window has changed it, and its name. A click drops its list down; there a click chooses, and the wheel, the bar
// and the keys move it; the right button on a row takes that patch back to how it is kept (the factory's, the saved).
// A click beside the list, Escape or Return closes it. Along the list's top: Save (a user patch into its slot; any
// other asks where), Save as (the list waits for a user slot to be clicked, then the name), Rename, Revert and Empty
// (a user slot). The name is typed in the patch's box - the window takes the keyboard meanwhile -, Return keeps it,
// Escape leaves everything as it was. The right button on the patch's box gives the same in a menu. The small arrows
// step to the patch before and after - not round: none before the first, none after the last -, as do the host's
// arrow, page, Home and End keys, the list open or not.
// LEVEL's bar: dragged, it moves in steps of 0.5 dB; the wheel a step a notch; a double click puts it back to 0 dB.
// Grey while the effect is bypassed, LEVEL then having nothing to do.
// The grid: a value is dragged up and down (with Shift finely), turned with the wheel, put back to the factory's with a
// double click; a choice is clicked for its list; the band's number switches it on and off (in Modern and
// Vintage, whose tap keys select on a single click, a double click on the key does). The right button on a
// value assigns it to one of the host's controls - ChowMatrix's "Assign" -, or lets it go, or puts back the factory's
// (the saved) value. TIME, TAP and SPEED can be notes: a double click on them opens the notes' list over the graph
// ("time ms" - a number - first, then the 78 notes, each with what it comes to at the tempo of now; longer than the
// band can be, grey); a click chooses, Escape or a click beside closes it. A note dragged (10 pixels a note) or turned
// with the wheel steps to the next longer or shorter one; a number moves as before.
// The row under the grid: EFFECT LEVEL, DIRECT LEVEL, DIRECT PAN and the patch's LEVEL (dB, -20 .. +6 in steps of
// 0.5 - the pedal's own LEVEL, kept with the patch, to even out the patches' loudness; the bar at the top is the
// project's, over all patches) as the grid's values; TEMPO - the patch's own, the
// notes go by it - dragged (0.5 a pixel, with Shift 0.1), the wheel 1 a notch (with Shift 0.1), a double click the
// tempo the preset keeps (0.8: the factory's or the bank's; 120 before);
// Sync to host: the notes go by the host's tempo instead (TEMPO grey, not to be moved), and the LFOs keep to the
// host's song position while its transport runs.
// The graph: a band dragged moves its time (its TAP, inside a group) and its pan; dragged with Shift onto another
// band or IN it takes its input from there (CONNECT); a double click switches it on and off; the right button lists
// where it can listen.
// The controls: their button opens their panel under it and closes it, as do its cross and Escape. The panel stays
// open while the grid and the graph are worked - what is given to a control is seen there at once. Each control's
// bar is the host's parameter "Control n", to be dragged; its two ends can be dragged too.
//
// The window's size: its frame in the host, the grip in its lower right corner (a double click: 100 %) and the grip's
// menu (the right button) make all of it larger or smaller at once, 75 .. 200 %; the project keeps it.
//
// One window, a child of the one the host gives, drawn here from first to last - no controls of Windows' own, so
// that it never takes the keyboard from the host: the keys it wants come by IPlugView::onKeyDown, and what it does
// not want (the space bar that starts the host's transport) stays the host's. Its list and its menus are its own as
// well. All sizes are for a screen of 96 dots an inch and are multiplied by the scale the host names
// (IPlugViewContentScaleSupport) - or, when it names none, by that of its window.

constexpr int kWholeFieldCount = 4;
constexpr Field kWholeFields[kWholeFieldCount] = {Field::EffectLevel, Field::DirectLevel, Field::DirectPan, Field::PatchLevel};

// The row under the grid: EFFECT LEVEL, DIRECT LEVEL, DIRECT PAN, the patch's LEVEL (dB) ...
constexpr int kWholeLabelLefts[kWholeFieldCount] = {8, 128, 244, 348};
constexpr int kWholeCellLefts[kWholeFieldCount] = {86, 206, 316, 390};
constexpr int kWholeCellRights[kWholeFieldCount] = {124, 242, 344, 432};
constexpr int kTempoLeft = 436, kTempoCellLeft = 480, kTempoCellRight = 526, kSyncLeft = 532;   // ... TEMPO, Sync to host
constexpr int kNoteColumns = 6, kNoteRows = 14, kNoteWidth = 99, kNoteHeight = 14, kNotesHead = 24;    // the notes' list
static_assert(kNoteColumns * kNoteRows >= kNoteCount + 1, "the notes and the numeric entry fit");
/// A colour for each band in the graph, and for each control.
constexpr unsigned kHues[8] = {
    Rgb(255, 170, 0), Rgb(0, 200, 120), Rgb(60, 150, 255), Rgb(235, 90, 90),
    Rgb(200, 120, 255), Rgb(240, 220, 80), Rgb(80, 220, 220), Rgb(255, 130, 190),
};

/// The colour `share` of the way from one to another.
unsigned Between(unsigned from, unsigned to, double share) {
    const auto part = [&](int shift) {
        const int a = static_cast<int>(from >> shift & 0xff), b = static_cast<int>(to >> shift & 0xff);
        return static_cast<int>(a + (b - a) * share + 0.5);
    };
    return Rgb(part(16), part(8), part(0));
}

/// `colour` as much of the way from the list's paper as `share` says.
unsigned Mix(unsigned colour, double share) {
    const auto part = [share](int from, int to) { return static_cast<int>(from + (to - from) * share + 0.5); };
    return Rgb(part(28, static_cast<int>(colour >> 16 & 0xff)), part(28, static_cast<int>(colour >> 8 & 0xff)),
               part(34, static_cast<int>(colour & 0xff)));
}


// All layouts use the same hit testing, drag/gesture logic, note picker, macros and automation.
template <UiMode Kind>
class TapView final : public EditorSurface {
    static constexpr bool Matrix = Kind == UiMode::Matrix;
    static constexpr bool Modern = Kind == UiMode::Modern;
    static constexpr bool Vintage = Kind == UiMode::Vintage;
    static constexpr bool SingleTap = Modern || Vintage;
    static constexpr bool Wide = Kind != UiMode::Compact;  // all 1120-wide surfaces share the toolbar and menus
    static constexpr bool FullFooter = Modern || Matrix;
    // Shared popups and GDI fallback follow the active surface. Tips stay dark for contrast.
    // ---- the palette: one per look, every role of every layout ------------------------------------------------------
    // classic: Wide and Modern's mint; compact: Expert Compact; ivory: Matrix; sunset: Modern's Dusk; pedal: Vintage's
    // popups, lists and meters (its surface draws in its own finish). 0xRRGGBB throughout. A role a look never draws
    // keeps the classic value.
    struct Palette {
        // the 1120-wide surfaces
        unsigned accent, bright, muted, quiet, panel, hover, rule, surface;
        // popups, lists, panels, Compact
        unsigned paper, list_paper, under_mouse_paper, chosen_paper, edge, bar_ink, bar_held_ink, ink, faint_ink, dim_ink;
        unsigned blue_ink, level_ink, bypassed_ink, amber_ink, menu_paper, tempo_ink, tempo_paper;
        // the top row of the 1120-wide layouts: the edited star, View, A/B/Copy/Undo/Redo/Mix Lock text
        unsigned edited_star, view_hover, view_text, tool_text_off, tool_text_active;
        // the meters
        unsigned meter_paper, meter_track, meter_notch, meter_normal, meter_warn, meter_clip, meter_ink, meter_faint;
        // tips, Solo, chips, the name being typed, errors, the About card's scrim
        unsigned tip_paper, tip_edge, tip_text, tip_key_paper, solo, chip_text, selection_paper, selection_text, strong_text;
        unsigned error_ink, scrim;
        // the menus of Wide and Modern (Edit, Lock, History; View with Speed and Brightness)
        unsigned wide_menu_paper, wide_menu_edge, wide_menu_hover, wide_menu_marked, wide_menu_mark, wide_menu_text;
        unsigned wide_menu_rule, wide_menu_motion_hover, wide_menu_track, wide_menu_fill, wide_menu_fill_off, wide_menu_centre;
        unsigned wide_menu_mark_off, wide_menu_text_off;
        // Compact's grid, graph and notes list
        unsigned column_paper, column_edge, solo_clear_paper, solo_hover, solo_idle, solo_text, band_off, in_paper;
        unsigned notes_paper;
    };
    static constexpr Palette classic = {
        0x6af1cf, 0xf0f5fa, 0xaab8c6, 0x8293a4, 0x1a222c, 0x2a3c48, 0x303d49, 0x151c24,
        0x16161a, 0x1c1c22, 0x26262e, 0x3a2e16, 0x34343c, 0x4e4e5a, 0x787886, 0xd8d8d8, 0x8c8c96, 0x60606a, 0x3c96ff, 0x3c96ff, 0x545460, 0xffaa00, 0x282830, 0x6ee6c8, 0x244a46,
        0xffc178, 0x334449, 0xffffff, 0x566677, 0x112824,
        0x1a222c, 0x344451, 0x1b2c35, 0x6af1cf, 0xffbf65, 0xff6763, 0xe3ecf4, 0x99adbf,
        0x19212a, 0x62707e, 0xf0f5fa, 0x413525, 0xffc463, 0x141414, 0x264f78, 0xffffff, 0xffffff, 0xff7a70, 0x000000,
        0x1a222c, 0x445969, 0x2a3c48, 0x20403e, 0x6af1cf, 0xe4edf5, 0x3a4c59, 0x253440, 0x3d5060, 0x4cc2a9, 0x506374, 0x89a2b2, 0x677b8b, 0x8496a4,
        0x322b1f, 0x70521e, 0x493824, 0x57472e, 0x2e343e, 0x16161a, 0x2c2c34, 0x34343c, 0x24242c
    };
    static constexpr Palette compact = {
        0x6af1cf, 0xf0f5fa, 0xaab8c6, 0x8293a4, 0x1a222c, 0x2a3c48, 0x303d49, 0x151c24,
        0x16161a, 0x1c1c22, 0x26262e, 0x3a2e16, 0x34343c, 0x4e4e5a, 0x787886, 0xd8d8d8, 0x8c8c96, 0x60606a, 0x3c96ff, 0x3c96ff, 0x545460, 0xffaa00, 0x282830, 0x6ee6c8, 0x244a46,
        0xffc178, 0x334449, 0xffffff, 0x566677, 0x112824,
        0x1c1c22, 0x344451, 0x1b2c35, 0x6af1cf, 0xffbf65, 0xff6763, 0xe3ecf4, 0x99adbf,
        0x19212a, 0x62707e, 0xf0f5fa, 0x413525, 0xffc463, 0x141414, 0x264f78, 0xffffff, 0xffffff, 0xff7a70, 0x000000,
        0x1a222c, 0x445969, 0x2a3c48, 0x20403e, 0x6af1cf, 0xe4edf5, 0x3a4c59, 0x253440, 0x3d5060, 0x4cc2a9, 0x506374, 0x89a2b2, 0x677b8b, 0x8496a4,
        0x322b1f, 0x70521e, 0x493824, 0x57472e, 0x2e343e, 0x16161a, 0x2c2c34, 0x34343c, 0x24242c
    };
    static constexpr Palette ivory = {
        0xc6451a, 0x19252b, 0x53616c, 0x73808a, 0xfafaf7, 0xdbece6, 0xc9d0ce, 0xf8f9f5,
        0xe6e7e3, 0xfafaf7, 0xd9ece6, 0xffe7da, 0xc9d0ce, 0x7f9296, 0x677b80, 0x19252b, 0x4e5f67, 0x838d91, 0x176e5e, 0xffd3bc, 0xcdd3d3, 0xb43910, 0xf0f2ee, 0x166658, 0xc9e9df,
        0xc6451a, 0x334449, 0xffffff, 0xa3aaa9, 0xffffff,
        0xfafaf7, 0xd4dcd8, 0xeff2ed, 0x1f8272, 0xc76508, 0xd12c20, 0x1c272d, 0x5a6a70,
        0x19212a, 0x62707e, 0xf0f5fa, 0x413525, 0xffc463, 0x141414, 0x264f78, 0xffffff, 0x19252b, 0xad2311, 0x000000,
        0x1a222c, 0x445969, 0x2a3c48, 0x20403e, 0x6af1cf, 0xe4edf5, 0x3a4c59, 0x253440, 0x3d5060, 0x4cc2a9, 0x506374, 0x89a2b2, 0x677b8b, 0x8496a4,
        0x322b1f, 0x70521e, 0x493824, 0x57472e, 0x2e343e, 0x16161a, 0x2c2c34, 0x34343c, 0xf0f2ee
    };
    static constexpr Palette sunset = {
        0xff936b, 0xfff3e4, 0xc5bcd1, 0x9b92ad, 0x252235, 0x443447, 0x454058, 0x1c1a2b,
        0x100f1a, 0x1c1a2b, 0x443447, 0x63313b, 0x454058, 0x71637d, 0x9185a6, 0xfff3e4, 0xc5bcd1, 0x90859f, 0xff936b, 0x98402e, 0x454058, 0xffc463, 0x252235, 0xff936b, 0x572e38,
        0xffc178, 0x334449, 0xffffff, 0x566677, 0x211327,
        0x252235, 0x454058, 0x252235, 0xff936b, 0xffd366, 0xff4466, 0xfff3e4, 0xc5bcd1,
        0x252235, 0x62707e, 0xf0f5fa, 0x413525, 0xffc463, 0x141414, 0x264f78, 0xffffff, 0xffffff, 0xff7a70, 0x000000,
        0x252235, 0x71637d, 0x443447, 0x63313b, 0xff936b, 0xfff3e4, 0x454058, 0x443447, 0x454058, 0xe1704e, 0x59506b, 0xc5bcd1, 0x90859f, 0x90859f,
        0x322b1f, 0x70521e, 0x493824, 0x57472e, 0x2e343e, 0x16161a, 0x2c2c34, 0x34343c, 0x252235
    };
    // Atavachron: the album's slate and silver planes with its one red - Modern's third palette. Popups, menus, tips and
    // meters take it as they take sunset; roles Modern never draws keep sunset's values.
    static constexpr Palette atavachron = {
        0xe24a3b, 0xeeecf4, 0xa9a4ba, 0x7f7a95, 0x2a2840, 0x3d3a5c, 0x46425e, 0x1c1a2c,
        0x110f1d, 0x1c1a2c, 0x3d3a5c, 0x5e2731, 0x46425e, 0x726c8c, 0x9890b0, 0xeeecf4, 0xa9a4ba, 0x8a84a0, 0xe24a3b, 0x8c2a2a, 0x46425e, 0xffc463, 0x2a2840, 0xe24a3b, 0x5e2731,
        0xffc178, 0x334449, 0xffffff, 0x5e5878, 0xffffff,
        0x2a2840, 0x46425e, 0x2a2840, 0xcbc6e0, 0xffd366, 0xff3b3b, 0xeeecf4, 0xa9a4ba,
        0x2a2840, 0x6a6488, 0xf0f2fa, 0x413525, 0xffc463, 0x141414, 0x3a3f78, 0xffffff, 0xffffff, 0xff7a70, 0x000000,
        0x2a2840, 0x726c8c, 0x3d3a5c, 0x5e2731, 0xe24a3b, 0xeeecf4, 0x46425e, 0x3d3a5c, 0x46425e, 0xc23c32, 0x5e5878, 0xa9a4ba, 0x8a84a0, 0x8a84a0,
        0x322b1f, 0x70521e, 0x493824, 0x57472e, 0x2e343e, 0x16161a, 0x2c2c34, 0x34343c, 0x2a2840
    };
    static constexpr Palette pedal = {
        0x6af1cf, 0xf0f5fa, 0xaab8c6, 0x8293a4, 0x1a222c, 0x2a3c48, 0x303d49, 0x151c24,
        0x16161a, 0x0d201f, 0x1f403a, 0x5c341e, 0x2f4e48, 0x43675b, 0x7b9f91, 0xeaf4e6, 0x95c3ad, 0x698b7d, 0xa0f8d8, 0x3c96ff, 0x545460, 0xffa75d, 0x122725, 0x6ee6c8, 0x244a46,
        0xffc178, 0x334449, 0xffffff, 0x566677, 0x112824,
        0x0d201f, 0x23423d, 0x1b2c35, 0x6af1cf, 0xffbf65, 0xff6763, 0xa5fbdb, 0x88bea7,
        0x0d201f, 0x7b9f91, 0xf0f5fa, 0x413525, 0xffc463, 0x141414, 0x264f78, 0xffffff, 0xffffff, 0xff7a70, 0x000000,
        0x1a222c, 0x445969, 0x2a3c48, 0x20403e, 0x6af1cf, 0xe4edf5, 0x3a4c59, 0x253440, 0x3d5060, 0x4cc2a9, 0x506374, 0x89a2b2, 0x677b8b, 0x8496a4,
        0x322b1f, 0x70521e, 0x493824, 0x57472e, 0x2e343e, 0x16161a, 0x2c2c34, 0x34343c, 0x122725
    };
    const Palette& Colours() const { return Matrix ? ivory : Dusk() ? sunset : Cover() ? atavachron : Vintage ? pedal : Wide ? classic : compact; }
    unsigned PaperColour() const { return Colours().paper; }
    unsigned ListPaperColour() const { return Colours().list_paper; }
    unsigned UnderMousePaperColour() const { return Colours().under_mouse_paper; }
    unsigned ChosenPaperColour() const { return Colours().chosen_paper; }
    unsigned EdgeColour() const { return Colours().edge; }
    unsigned BarInkColour() const { return Colours().bar_ink; }
    unsigned BarHeldInkColour() const { return Colours().bar_held_ink; }
    unsigned InkColour() const { return Colours().ink; }
    unsigned FaintInkColour() const { return Colours().faint_ink; }
    unsigned DimInkColour() const { return Colours().dim_ink; }
    unsigned BlueInkColour() const { return Colours().blue_ink; }
    unsigned LevelInkColour() const { return Colours().level_ink; }
    unsigned BypassedInkColour() const { return Colours().bypassed_ink; }
    unsigned AmberInkColour() const { return Colours().amber_ink; }
    unsigned MenuPaperColour() const { return Colours().menu_paper; }
    unsigned TempoInkColour() const { return Colours().tempo_ink; }
    unsigned TempoPaperColour() const { return Colours().tempo_paper; }

    static constexpr int kMargin = Wide ? 16 : 12;
    static constexpr int kTopTop = Wide ? 12 : kMargin;
    static constexpr int kTopHeight = Wide ? 38 : 26;
    static constexpr int kStepWidth = Wide ? 28 : 20;
    static constexpr int kPreviousLeft = Wide ? 151 : kMargin;
    static constexpr int kNextLeft = kPreviousLeft + kStepWidth + 2;
    static constexpr int kNameLeft = Vintage ? 40 : kNextLeft + kStepWidth + 6;    // the patch, the button of its list
    static constexpr int kNameRight = Wide ? 478 : 225;
    // Compact's top row after the Edit button: Level, Macros, then View at the right edge, as in every layout (0.4.3).
    static constexpr int kLevelLeft = Wide ? 794 : 298;
    static constexpr int kLevelRight = Wide ? 892 : 466;
    static constexpr int kControlsLeft = Wide ? 900 : kLevelRight + 8;
    static constexpr int kCompactControlsRight = kControlsLeft + 88;
    static constexpr int kListTop = Vintage ? 208 : kTopTop + kTopHeight + 2;  // the list, dropped down under the name ...
    static constexpr int kListWidth = Wide ? 610 : 476;
    static constexpr int kActionsHeight = Wide ? 30 : 26;
    static constexpr int kActionCount = 5;
    static constexpr int kFilterTop = kListTop + kActionsHeight;
    static constexpr int kRowsTop = kFilterTop + (Wide ? 80 : 65);
    static constexpr int kRowHeight = Wide ? 27 : 19;
    static constexpr int kRowsShown = Vintage ? 13 : Wide ? 18 : 21;
    static constexpr int kBarWidth = 9;                        // the scroll bar, inside the list at its right edge
    static constexpr int kRightLeft = kMargin;                 // the graph, the grid and the patch's own three values
    static constexpr int kGraphTop = Wide ? 62 : kTopTop + kTopHeight + 8;
    static constexpr int kGraphHeight = Wide ? 216 : 220;
    static constexpr int kGridTop = Matrix ? 66 : Wide ? 286 : kGraphTop + kGraphHeight + 8;
    static constexpr int kGridLabelWidth = Matrix ? 176 : Wide ? 128 : 76;
    static constexpr int kCellWidth = Matrix ? 114 : Wide ? 120 : 66;
    static constexpr int kRightWidth = kGridLabelWidth + ud::kBands * kCellWidth;
    static constexpr int kHeaderHeight = Matrix ? 44 : Wide ? 30 : 22;
    static constexpr int kCellHeight = Matrix ? 30 : Wide ? 21 : 18;
    static constexpr int kGridRows = 15;
    static constexpr int kWholeTop = FullFooter ? 596 : Wide ? 640 : kGridTop + kHeaderHeight + kGridRows * kCellHeight + 6;
    static constexpr int kWholeHeight = FullFooter ? 88 : Wide ? 44 : 24;
    static constexpr int kContentBottom = kWholeTop + kWholeHeight;
    static constexpr int kViewWidth = kRightLeft + kRightWidth + kMargin;
    static constexpr int kControlsRight = kRightLeft + kRightWidth;
    static constexpr int kPanelTop = Vintage ? 72 : kTopTop + kTopHeight + 4;
    // The strip under the layout (0.8, UI-03 and UI-04, the author's decisions of 23.12.2026): Expression, the tabs of the six
    // pages, and under them the page - as high on every tab, in every layout. The window grows by it and nothing of the layout
    // is covered; where the host gives no room it lies over the layout's lower part. Compact, half as wide, has the tabs in a
    // row of their own.
    enum StripTab : int { MacrosTab, PatternsTab, RandomizeTab, MorphTab, DemosTab, RoutingTab, StripTabs };
    static_assert(StripTabs == Plugin::kStripTabs, "a tab, a number of SP01");
    static constexpr int kStripTop = kContentBottom + kMargin;     // the layout's height
    static constexpr int kStripPage = Wide ? 41 : 69;          // from the strip's top to its page
    static constexpr int kStripCardHeight = 88;
    static constexpr int kStripHeight = kStripPage + kStripCardHeight + (Wide ? 9 : 6);
    static constexpr int kStripGap = Wide ? 8 : 4;
    static constexpr int kStripPitch = (kViewWidth - 2 * kMargin + kStripGap) / kControls;
    bool Strip() const { return host_.StripOpen(); }
    int Page() const { return state_.strip_page; }
    int Bottom() const { return kStripTop + (host_.StripRoom() ? kStripHeight : 0); }     // of the window, at 100 %
    RECT InStrip(int x, int y, int w, int h) const {
        const int top = Bottom() - kStripHeight + y;
        return Box(x, top, x + w, top + h);
    }
    RECT StripBox() const { return InStrip(0, 0, kViewWidth, kStripHeight); }
    RECT StripPage(int i) const { return Wide ? InStrip(428 + 82 * i, 8, 79, 25) : InStrip(kMargin + 101 * i, 38, 98, 24); }
    RECT StripClose() const { return InStrip(kViewWidth - kMargin - 26, 8, 26, 25); }
    /// The arrow that opens it, in the layout's lower margin: left of the grip, and in Vintage of the screw.
    RECT StripArrow() const {
        const int left = kViewWidth - (Wide ? 60 : 50);
        return Box(left, kStripTop - (Wide ? 15 : 11), left + 30, kStripTop - (Wide ? 2 : 1));
    }
    int TopLimit() const { return Within(state_.library.count - kRowsShown, 0, kPlaces); }
    static constexpr int kWheelRows = 3;                       // rows one notch of the wheel moves the list
    static constexpr int kMenuItemHeight = Wide ? 24 : 20;
    static_assert(kNameLeft + kListWidth <= kViewWidth && kRowsTop + kRowsShown * kRowHeight <= kContentBottom, "the list fits in the window");
    static_assert(!Wide || (kViewWidth == 1120 && kContentBottom + kMargin == 700), "Expert Wide design units");
    static constexpr int RowTop(int row) {
        // Keep a small separator between categories, including in hit testing and tooltips.
        const int gaps = Matrix ? (row >= 5) + (row >= 7) + (row >= 12) : 0;
        return kGridTop + kHeaderHeight + row * kCellHeight + gaps * 6;
    }
    static_assert(Modern || RowTop(kGridRows) <= kWholeTop, "no hidden grid rows");
    static constexpr Field kExpertOrder[kGridRows] = {
        Field::Time, Field::LowCut, Field::HighCut, Field::Feedback, Field::Tap, Field::Speed, Field::Depth, Field::Pan,
        Field::Level, Field::Connect, Field::Group, Field::Sync, Field::Wave, Field::Phase, Field::Input,
    };
    static constexpr Field kMatrixOrder[kGridRows] = {
        Field::Time, Field::Tap, Field::Level, Field::Pan, Field::Feedback, Field::LowCut, Field::HighCut,
        Field::Speed, Field::Depth, Field::Wave, Field::Sync, Field::Phase, Field::Connect, Field::Group, Field::Input,
    };
    static constexpr const Field* kRows = Matrix ? kMatrixOrder : kExpertOrder;

  public:
    TapView(EditorHost& host, VectorCanvas& canvas, Plugin& plugin, EditorState& state)
        : EditorSurface(host, plugin, state), graphics_(canvas) {}

    UiMode Mode() const override { return Kind; }
    EditorLayout Layout() const override { return {kViewWidth, kContentBottom + (host_.StripRoom() ? kStripHeight : 0), kMargin}; }

    void Prepare() override {
        MakeFonts();
        if constexpr (Modern) {
            plugin_.flow().Attach();
            ResetFlow();
        }
        if constexpr (Vintage) {
            plugin_.WatchTiming(true);
            timing_serial_ = state_.seen.timing.serial;
            beat_fraction_ = 0;
            tempo_light_ = 255;
            clock_time_ = EditorSeconds();
            last_beat_ = 0;
        }
        wiring_ = false;
        list_open_ = false;
        panel_open_ = false;
        notes_open_ = false;
        picking_ = false;
        naming_ = false;
        watching_mouse_ = false;
        under_mouse_ = under_node_ = -1;
        hover_ = Hit{};
        tip_at_ = 0;
        tip_visible_ = false;
        drag_ = Drag::None;
        menu_.open = false;
    }

    void Finish() override {
        StopSweep();
        plugin_.EndStep();
        if (Typing()) {
            number_ = NumberEntry{};
            searching_ = naming_ = false;
            GiveKeyboard();
        }
        if constexpr (Modern) {
            plugin_.flow().Detach();
        } else if constexpr (Vintage) {
            plugin_.WatchTiming(false);
        }
        DropFonts();
    }

    void ScaleChanged() override {
        HideTip();
        CloseMenu();
        DropFonts();
        MakeFonts();
    }

    void OnTick(bool place_changed) override {
        SweepTick();
        if constexpr (!Matrix && !Vintage) {
            if (place_changed) {
                CloseBloom();
            }
            StepBloom();
        }
        if (edit_revision_ != plugin_.EditRevision()) {
            edit_revision_ = plugin_.EditRevision();
            Redraw();
        }
        if constexpr (Modern) {
            AdvanceFlow(place_changed);
        } else if constexpr (Vintage) {
            AdvancePedal(place_changed);
        }
        const bool show = tip_at_ && NowMs() >= tip_at_ && HoverTip().text;
        if (show != tip_visible_) {
            tip_visible_ = show;
            Redraw();
        }
        if (place_changed) {
            wiring_ = false;
            if (Numeric() && plugin_.shown_place() != number_.place) CancelNumber();
            if (list_open_ && !picking_) Results(false);
            Reveal(state_.seen.place);
        }
        if (notice_ticks_ > 0 && --notice_ticks_ == 0) {
            Redraw();
        }
    }

    // Only consume keys the editor really uses; the transport keys stay with the DAW.
    bool KeyDown(wchar_t key, int code, int modifiers) override {
        if (running_ && (code == kKeyEscape || modifiers != 0)) StopSweep();
        if (modifiers == 4 && TextShortcut(key)) return true;
        if (Typing()) {
            if (modifiers & 6) return true;
            if (!keys_by_window_) {
                keys_by_host_ = true;
                EditKey(code, key, (modifiers & 1) != 0);
            }
            return true;
        }
        // VST3 KeyModifier: on Windows kCommandKey denotes Ctrl, Shift is bit 0.
        if ((modifiers == 4 || modifiers == 5) && (key == L'z' || key == L'Z' || key == 26)) {
            return HistoryKey((modifiers & 1) != 0);
        }
        if ((code == kKeyEscape && Dismiss()) || (code == kKeyReturn && modifiers == 0 && CloseList())) {
            return true;
        }
        return modifiers == 0 && Key(code);
    }

    bool KeyUp(int code, int modifiers) const override {
        return Typing() || (modifiers == 0 && StepOfKey(code) != 0);
    }

  private:
    /// What is under a point of the window.
    enum class Spot : std::uint8_t {
        None, Previous, Next, Name, Level, ControlsButton, ViewButton, List, ListBar, ListAction, Browser, Star, Panel, PanelClose, MapMacro, Pattern, Variation, Value, Morph, Demo, CenterMacro, Graph, Node, In, Header, Solo, ClearSolo, Cell,
        Whole, ControlName, ControlLeast, ControlMost, ControlBar, Menu, Grip, Tempo, Sync, Notes, Note, Pick, Page, Wire, Fit, TapTempo, Active, Toolbar, About,
        Expression, ExpressionTag,
        PanelHead, Strip, StripPage, StripClose, StripArrow,
    };
    /// The buttons along the list's top, left to right.
    enum class ListDo : std::uint8_t { Save, SaveAs, Rename, Revert, Clear };
    /// Where a small triangle points: the arrows to the patch before and after, the list's and the panel's buttons.
    enum class Way : std::uint8_t { Left, Right, Down, Up };
    struct Hit {
        Spot spot = Spot::None;
        int band = 0;                               // Header, Cell, Node
        Field field = Field::On;                    // Cell, Whole
        int control = -1;                           // Control...
        int place = -1;                             // List
        int action = -1;                            // ListAction: ListDo
        int note = -1;                              // Note: 0 a number, 1 .. 78 a note
        bool routed = false;                        // Control...: a card of Routing, not a macro's
    };
    /// What the mouse is doing while its button is down.
    enum class Drag : std::uint8_t { None, Level, ListBar, Value, Choice, Node, Connect, ControlBar, Range, Grip, Note, Tempo, Motion, Morph, Expression, Panel };
    /// What an item of a menu does.
    enum class Action : std::uint8_t { None, Choose, Assign, Release, Factory, Revert, SwitchOn, Listen, WholeRange, Zoom, SwitchView, ToggleTooltips, ToggleFlow, Palette, Save, SaveAs, Rename, Clear, Tools, Lock, History, Number, About,
                                       InTime, Snap, Grid, Triplet, Notes, NoNote, ModWheel, ExpressionMorph };
    struct Item {
        wchar_t text[64] = {};
        Action action = Action::None;
        int value = 0;
        bool enabled = true;
        bool checked = false;
        bool rule = false;                          // a thin line above the item opens a new group
        bool caption = false;                       // a group's title: drawn small and dim, never chosen
    };
    struct Menu {
        bool open = false;
        RECT box = {};
        int count = 0;
        Item items[24];
        int under = -1;
        int motion_start = -1, drag_row = -1, thumb_x = 0;
        int wheel_row = -1, wheel_delta = 0;
        int band = 0;
        Field field = Field::On;
        int control = -1;
        int place = -1;
        bool rule_next = false;
        std::optional<UserSlot> slot_at_open;
    };

    // ---- where everything is --------------------------------------------------------------------------------------------
    int Px(int at_96_dpi) const { return static_cast<int>(static_cast<float>(at_96_dpi) * host_.Scale() + 0.5f); }
    RECT Box(int left, int top, int right, int bottom) const { return RECT{Px(left), Px(top), Px(right), Px(bottom)}; }
    /// The boxes of the row along the top.
    RECT TopBox(int left, int right) const { return Box(left, kTopTop, right, kTopTop + kTopHeight); }
    enum Tool { SideA, SideB, Copy, Undo, Redo, LockMenu, Tools, Swap };
    RECT ToolBox(int tool) const {
        if (!Wide) return TopBox(229, 294);
        const int left[] = {0, 36, 72, 134, 170, 212};
        const int width[] = {34, 34, 54, 34, 34, 88};
        const int x = (Vintage ? 351 : 486) + left[tool];
        return Vintage ? Box(x, 24, x + width[tool], 66) : TopBox(x, x + width[tool]);
    }
    const wchar_t* ToolName(int tool) const {
        switch (tool) {
            case SideA: return L"A";
            case SideB: return L"B";
            case Copy: return plugin_.SideB() ? L"B\u2192A" : L"A\u2192B";
            case Undo: return L"\u21b6";
            case Redo: return L"\u21b7";
            case LockMenu: return plugin_.Locks() & MixHold::Send ? L"Send  \u25be" : L"Mix Lock \u25be";
            default: return plugin_.SideB() ? L"B   Edit \u25be" : L"A   Edit \u25be";
        }
    }
    bool ToolEnabled(int tool) const {
        return tool == Undo ? plugin_.CanUndo() : tool == Redo ? plugin_.CanRedo() : true;
    }
    bool ToolActive(int tool) const {
        return tool == SideA ? !plugin_.SideB() : tool == SideB ? plugin_.SideB() : tool == LockMenu && plugin_.Locks();
    }
    void CompareMenu(int tool) {
        menu_ = Menu{};
        const RECT box = ToolBox(tool);
        if (tool == Undo || tool == Redo) {
            const bool redo = tool == Redo;
            const int count = plugin_.HistoryCount(redo);
            for (int i = 0; i < count && i < 15; ++i) {
                wchar_t line[64];
                WideFormat(line, 64, L"%d   %ls", i + 1, plugin_.HistoryTitle(redo, i));
                Add(line, Action::History, (redo ? 1 : -1) * (i + 1));
            }
            if (!count) Add(redo ? L"Nothing to redo" : L"Nothing to undo", Action::None, 0, false);
        } else if (tool != LockMenu) {
            Add(L"Compare A", Action::Tools, SideA, true, !plugin_.SideB());
            Add(L"Compare B", Action::Tools, SideB, true, plugin_.SideB());
            Add(plugin_.SideB() ? L"Copy B to A" : L"Copy A to B", Action::Tools, Copy);
            Add(L"Swap A and B", Action::Tools, Swap, plugin_.HaveOther());
            if (!Wide) {
                Add(L"Undo     Ctrl+Z", Action::Tools, Undo, plugin_.CanUndo());
                Add(L"Redo     Ctrl+Shift+Z", Action::Tools, Redo, plugin_.CanRedo());
            }
        }
        if (tool == LockMenu || tool == Tools) {
            const unsigned mask = plugin_.Locks();
            Add(L"Off  /  follow preset", Action::Lock, 0, true, !mask);
            Add(L"Mix Lock  /  Effect + Direct", Action::Lock, MixHold::Pair, true, mask == MixHold::Pair);
            Add(L"Send mode  /  Direct = 0", Action::Lock, MixHold::Send, true, mask & MixHold::Send);
            const wchar_t* fields[] = {L"Effect", L"Direct", L"Direct Pan", L"Patch Level", L"Tempo", L"Host Sync"};
            for (int i = 0; i < 6; ++i) {
                wchar_t line[64];
                WideFormat(line, 64, L"Hold %ls", fields[i]);
                Add(line, Action::Lock, 1 << i, !(i == 1 && (mask & MixHold::Send)), mask & (1u << i));
            }
        }
        ShowMenu(box.left, box.bottom + Px(4));
    }
    void EditCommand(int tool) {
        switch (tool) {
            case SideA: case SideB: plugin_.SelectSide(tool == SideB); break;
            case Copy: plugin_.CopySide(); break;
            case Swap: plugin_.SwapSides(); break;
            case Undo: case Redo: plugin_.Traverse(tool == Redo); break;
            default: CompareMenu(tool); return;
        }
        Tick();
        Redraw();
    }
    bool HistoryKey(bool redo) {
        StopSweep();
        if (Typing() || drag_ != Drag::None || menu_.open || notes_open_ || list_open_) return false;
        if (!plugin_.Traverse(redo)) return false;
        HideTip();
        Tick();
        Redraw();
        return true;
    }
    // The physical pedal and the pointer use the same layout in design units.
    static constexpr Field kPlayFields[6] = {
        Field::Time, Field::Feedback, Field::Speed, Field::Depth, Field::Pan, Field::Level
    };
    static constexpr Field kEditFields[9] = {
        Field::Tap, Field::LowCut, Field::HighCut, Field::Wave, Field::Sync, Field::Phase,
        Field::Connect, Field::Group, Field::Input
    };
    RECT PedalField(Field field) const {
        for (int i = 0; i < (page_ ? 9 : 6); ++i) {
            if ((page_ ? kEditFields[i] : kPlayFields[i]) != field) {
                continue;
            }
            if (!page_ || i < 3) {
                const int x = 115 + i * 178;
                return Box(x - 82, 313, x + 82, 497);
            }
            const int x = 573 + ((i - 3) % 3) * 174, y = i < 6 ? 323 : 409;
            return Box(x, y, x + 162, y + 79);
        }
        return {};
    }
    RECT FootBox(bool active) const {
        const int x = active ? 1020 : 880;
        return Box(x - 62, 519, x + 62, 673);
    }
    RECT PreviousBox() const { return Vintage ? Box(364, 125, 400, 173) : TopBox(kPreviousLeft, kPreviousLeft + kStepWidth); }
    RECT NextBox() const { return Vintage ? Box(401, 125, 437, 173) : TopBox(kNextLeft, kNextLeft + kStepWidth); }
    RECT NameBox() const { return Vintage ? Box(47, 97, 363, 198) : TopBox(kNameLeft, kNameRight); }
    RECT ViewButton() const {
        return Vintage ? Box(956, 24, 1082, 66) : TopBox(Wide ? 988 : kCompactControlsRight + 8, kControlsRight);
    }
    RECT LevelBox() const { return Vintage ? Box(640, 516, 784, 678) : TopBox(kLevelLeft, kLevelRight); }
    RECT ControlsButton() const { return Vintage ? Box(840, 24, 946, 66) : TopBox(kControlsLeft, Wide ? 976 : kCompactControlsRight); }
    /// The list, dropped down under the name: whole rows at every scale, so its height is theirs.
    RECT ListBox() const {
        const int top = Px(kRowsTop);
        return RECT{Px(kNameLeft), top, Px(kNameLeft + kListWidth), top + Within(state_.library.count, 4, kRowsShown) * Px(kRowHeight)};
    }
    /// The buttons along its top.
    RECT ActionsBox() const { return RECT{Px(kNameLeft), Px(kListTop), Px(kNameLeft + kListWidth), Px(kFilterTop)}; }
    RECT ActionBox(int action) const {
        const RECT bar = ActionsBox();
        const int width = (static_cast<int>(bar.right - bar.left) - Px(4)) / kActionCount;
        const int left = static_cast<int>(bar.left) + Px(2) + action * width;
        return RECT{left + Px(1), bar.top + Px(3), left + width - Px(1), bar.bottom - Px(3)};
    }
    enum BrowserButton { Search, Favorites, Source, Reset = Source + 4, Type, EndFilters = Type + PresetLibrary::FamilyCount };
    RECT FilterStrip() const { return Box(kNameLeft, kFilterTop, kNameLeft + kListWidth, kRowsTop); }
    RECT ShowShortcut() const {
        const auto star = FilterBox(Favorites);
        return {star.left - Px(Wide ? 88 : 64), star.top, star.left - Px(5), star.bottom};
    }
    RECT FilterBox(int button) const {
        const int l = kNameLeft, r = l + kListWidth, top = kFilterTop + (Wide ? 6 : 4);
        const int split = kFilterTop + (Wide ? 39 : 33), bottom = kRowsTop - (Wide ? 7 : 5);
        const int sources = r - (Wide ? 310 : 249), first = sources - (Wide ? 45 : 35);
        if (button == Search) return Box(l + 7, top, first - (Wide ? 93 : 68), split);
        if (button == Favorites) return Box(first, top, sources - 6, split);
        if (button == Reset) return Box(r - (Wide ? 62 : 51), top, r - 7, split);
        if (button >= Type) {
            const int pitch = (kListWidth - (Wide ? 79 : 62)) / PresetLibrary::FamilyCount;
            const int x = l + 7 + (button - Type) * pitch;
            return Box(x, split + 5, x + pitch - 2, bottom);
        }
        const int pitch = Wide ? 61 : 49;
        const int x = sources + (button - Source) * pitch;
        return Box(x, top, x + pitch - 2, split);
    }
    RECT StarBox(const RECT& row) const {
        return {row.right - Px(Wide ? 34 : 26), row.top, row.right, row.bottom};
    }
    bool CanStar(int p) const {
        return p >= 0 && !picking_ && (!IsUser(p) || plugin_.user_used(p) || !plugin_.UserName(p).empty());
    }
    void TakeKeyboard() {
        keys_by_host_ = keys_by_window_ = false;
        host_.TakeFocus();
    }
    void GiveKeyboard() {
        host_.ReturnFocus();
    }
    void SearchFocus(bool on) {
        if (searching_ == on) return;
        searching_ = on;
        if (on) {
            TakeKeyboard();
            query_at_.SelectAll(state_.library.query);
        } else {
            GiveKeyboard();
        }
        Redraw();
    }
    void Results(bool first) {
        auto& lib = state_.library;
        lib.Build(plugin_, picking_);
        top_row_ = Within(first ? 0 : top_row_, 0, TopLimit());
        wheel_kept_ = 0;
        under_mouse_ = -1;
        hover_ = Hit{};
        HideTip();
        Redraw();
    }
    void BrowserClick(const Hit& hit) {
        if (picking_) return;
        auto& lib = state_.library;
        if (hit.spot == Spot::Star) {
            if (CanStar(hit.place)) browser_error_ = !lib.SetStar(plugin_, hit.place, !lib.star[hit.place]);
            Results(false);
            return;
        }
        const int button = hit.action;
        if (hit.action == EndFilters) {
            OpenList(false);
            ShowPage(DemosTab);
            OpenStrip(true);
            return;
        }
        if (button == Search) {
            browser_error_ = false;
            SearchFocus(true);
            return;
        }
        if (button < 0) return;
        SearchFocus(false);
        browser_error_ = false;
        if (button == Favorites) lib.only_stars = !lib.only_stars;
        else if (button == Reset) lib.Reset();
        else if (button >= Type) lib.family = static_cast<PresetLibrary::Family>(button - Type);
        else lib.bank = static_cast<PresetLibrary::Bank>(button - Source);
        Results(true);
        if (button == Reset) Reveal(plugin_.shown_place());
    }
    void QueryKey(int code, wchar_t letter, bool shift) {
        auto& lib = state_.library;
        if (code == kKeyEscape) {
            OpenList(false);
            return;
        }
        if (code == kKeyReturn || code == kKeyEnter) {
            if (!lib.count) return;
            const int row = lib.Index(plugin_.shown_place());
            if (row < top_row_ || row >= top_row_ + kRowsShown) {
                Choose(lib.places[top_row_], true);
            } else if (!lib.query.empty()) {
                Choose(lib.places[row], true);
            }
            OpenList(false);
            CommitAction();
            return;
        }
        // Up, Down and the page keys walk the results; Left, Right, Home and End belong to the text.
        if (code == kKeyUp || code == kKeyDown || code == kKeyPageUp || code == kKeyPageDown) {
            Key(code);
            return;
        }
        const TextEdit edit = EditText(lib.query, query_at_, 64, code, letter, shift);
        if (edit == TextEdit::Changed) {
            Results(true);
        } else if (edit == TextEdit::Moved) {
            Redraw();
        }
    }
    void PaintFilters() {
        const RECT bar = FilterStrip();
        VFill(bar, MenuPaperColour());
        const auto& lib = state_.library;
        face_ = V::UiCell;
        if (picking_) {
            VWrite(L"USER BANK    /    Select a destination. Filters are paused.", bar, FaintInkColour(), kCentred);
            return;
        }
        for (int i = 0; i < EndFilters; ++i) {
            RECT box = FilterBox(i);
            const bool hot = hover_.spot == Spot::Browser && hover_.action == i;
            if (i == Search) {
                VFill(box, ListPaperColour());
                VFrame(box, searching_ ? TempoInkColour() : hot ? BarHeldInkColour() : EdgeColour());
                box.left += Px(9);
                box.right -= Px(7);
                const bool empty = lib.query.empty();
                if (browser_error_) {
                    VWrite(L"Cannot save favorites", box, AmberInkColour(), kLeft);
                } else if (empty && !searching_) {
                    VWrite(Wide ? L"Search...   Ctrl+F" : L"Search...", box, FaintInkColour(), kLeft);
                } else {
                    // Not focused: the text alone, its end in view, as before.
                    TextCaret at = query_at_;
                    if (!searching_) at.Place(lib.query.size(), false);
                    query_layout_ = PaintTyped(lib.query, at, face_, box, box.left,
                                               RECT{box.left, box.top + Px(3), box.right, box.bottom - Px(3)}, InkColour(), InkColour(),
                                               ChosenPaperColour(), InkColour(), Px(1), searching_);
                }
                continue;
            }
            const bool active = i == Favorites ? lib.only_stars : i >= Type ? i - Type == lib.family : i - Source == lib.bank;
            const wchar_t* text = i == Favorites ? (lib.only_stars ? L"\u2605" : L"\u2606") : i == Reset ? L"Reset"
                               : i >= Type ? PresetLibrary::types[i - Type] : PresetLibrary::banks[i - Source];
            if (active || hot || i == Favorites) VFill(box, active ? ChosenPaperColour() : hot ? UnderMousePaperColour() : ListPaperColour());
            if (active) VFill({box.left, box.bottom - Px(2), box.right, box.bottom}, i == Favorites ? AmberInkColour() : BlueInkColour());
            face_ = i == Favorites ? V::UiName : V::UiSmall;
            VWrite(text, box, i == Favorites ? AmberInkColour() : active ? InkColour() : FaintInkColour(), kCentred);
            face_ = V::UiCell;
        }
        face_ = V::UiSmall;
        DeckKey(ShowShortcut(), L"Demos", true, false);
        wchar_t count[20];
        WideFormat(count, 20, L"%d", lib.count);
        RECT amount = FilterBox(EndFilters - 1);
        amount.left = amount.right + Px(4);
        amount.right = bar.right - Px(5);
        VWrite(count, amount, TempoInkColour(), kCentred);
        VFill({bar.left, bar.bottom - 1, bar.right, bar.bottom}, EdgeColour());
    }

    RECT BarTrack() const {
        RECT track = ListBox();
        track.left = track.right - Px(kBarWidth);
        return track;
    }
    /// The bar's handle: as long against the track as the rows shown are against all rows.
    RECT BarHandle() const {
        const RECT track = BarTrack();
        const int length = track.bottom - track.top;
        if (TopLimit() == 0) return track;
        const int handle = Within(length * kRowsShown / state_.library.count, Px(16), length);
        const int top = track.top + (length - handle) * top_row_ / TopLimit();
        return RECT{track.left, top, track.right, top + handle};
    }
    /// The grip in the window's lower right corner, in the margin.
    RECT GripBox() const { return Box(kViewWidth - kMargin, Bottom() - kMargin, kViewWidth, Bottom()); }
    /// The step of LEVEL at a point of its bar: the bar is cut into kLevelSteps equal parts.
    int LevelStepAt(int x) const {
        const RECT box = LevelBox();
        const int width = static_cast<int>(box.right - box.left);
        const int step = width > 0 ? (x - static_cast<int>(box.left)) * kLevelSteps / width : 0;
        return Within(step, 0, kLevelSteps - 1);
    }
    /// The place in the list under a point of the window; -1: none, also on the scroll bar.
    int PlaceAt(int x, int y) const {
        const RECT list = ListBox();
        if (!Inside(list, x, y) || Inside(BarTrack(), x, y)) {
            return -1;
        }
        const int row = top_row_ + (y - static_cast<int>(list.top)) / Px(kRowHeight);
        return row < state_.library.count ? state_.library.places[row] : -1;
    }
    // Node picking, Solo and parameter edits are separate actions. The same rectangles drive both renderers and input.
    RECT PickBox(int band) const {
        if (Vintage) {
            const int x = 112 + band * 96;
            return Box(x, 232, x + 87, 284);
        }
        const int x = 754 + band * 42;
        return Box(x, 115, x + 39, 151);
    }
    RECT PageBox(int index) const {
        if (Vintage) {
            const int x = 668 + 86 * index;
            return Box(x, 24, x + 76, 66);
        }
        const int x = 754 + index * 112;
        return Box(x, 417, x + 110, 451);
    }
    RECT ConnectBox() const { return Box(524, 76, 624, 109); }
    RECT FitBox() const { return Box(632, 76, 707, 109); }
    static constexpr Field kFaders[] = {Field::Feedback, Field::Level, Field::Pan};
    static constexpr bool Fader(Field field) {
        return field == Field::Feedback || field == Field::Level || field == Field::Pan;
    }
    static constexpr bool Slider(Field field) {
        return Fader(field) || field == Field::LowCut || field == Field::HighCut;
    }
    static constexpr Field kDetails[3][4] = {
        {Field::LowCut, Field::HighCut, Field::On, Field::On},
        {Field::Speed, Field::Depth, Field::Wave, Field::Sync},
        {Field::Connect, Field::Group, Field::Input, Field::Phase}
    };
    RECT InspectorBox(Field field) const {
        if (field == Field::Time || field == Field::Tap) {
            const int x = field == Field::Time ? 754 : 924;
            return Box(x, 164, x + 164, 234);
        }
        for (int i = 0; i < 3; ++i) {
            if (field == kFaders[i]) {
                const int y = 240 + i * 56;
                return Box(754, y, 1088, y + 53);
            }
        }
        for (int i = 0; i < (page_ == 0 ? 2 : 4); ++i) {
            if (field == kDetails[page_][i]) {
                const int x = 754 + 170 * (i % 2), y = 459 + 54 * (i / 2);
                return Box(x, y, x + 164, page_ ? y + 51 : 565);
            }
        }
        return {};  // not on this page
    }
    RECT GraphBox() const {
        return Modern ? Box(16, 62, 726, 498) : Box(kRightLeft, kGraphTop, kRightLeft + kRightWidth, kGraphTop + kGraphHeight);
    }
    RECT SoloCell(int band) const {
        if (Vintage) {
            return Box(992, 232, 1082, 284);
        }
        if (Modern) {
            return Box(934, 76, 1000, 107);
        }
        RECT button = HeaderCell(band);
        button.left = button.right - Px(Wide ? 31 : 21);
        return button;
    }
    RECT SoloClearBox() const {
        if (Vintage) {
            return Box(21, 232, 104, 284);
        }
        if (Modern) {
            return Box(394, 76, 513, 109);
        }
        return Box(kRightLeft + 4, kGridTop + 2, kRightLeft + kGridLabelWidth - 4, kGridTop + kHeaderHeight - 2);
    }
    bool SoloAvailable(int band) const {
        return state_.seen.patch.band[band].on && !plugin_.shown_bypass();
    }
    RECT HeaderCell(int band) const {
        if (Vintage) {
            return Box(892, 232, 983, 284);
        }
        if (Modern) {
            return Box(1009, 76, 1088, 107);
        }
        const int left = kRightLeft + kGridLabelWidth + band * kCellWidth;
        return Box(left, kGridTop, left + kCellWidth, kGridTop + kHeaderHeight);
    }
    RECT RowBox(int row) const {
        const int top = RowTop(row);
        return Box(kRightLeft, top, kRightLeft + kRightWidth, top + kCellHeight);
    }
    RECT CellBox(int row, int band) const {
        if (Vintage) {
            return band == state_.selected_band ? PedalField(kRows[row]) : RECT{};
        }
        if (Modern) {
            return band == state_.selected_band ? InspectorBox(kRows[row]) : RECT{};
        }
        const int left = kRightLeft + kGridLabelWidth + band * kCellWidth, top = RowTop(row);
        return Box(left, top, left + kCellWidth, top + kCellHeight);
    }
    RECT WholeLabel(int index) const { return Box(kWholeLabelLefts[index], kWholeTop, kWholeCellLefts[index], kWholeTop + kWholeHeight); }
    RECT WholeCell(int index) const {
        if (Vintage) {
            const int x = 104 + 152 * index;
            return Box(x - 72, 516, x + 72, 678);
        }
        if (FullFooter) {
            const int x = 16 + index * 142;
            return Box(x, kWholeTop, x + 136, kContentBottom);
        }
        const int x = 16 + index * 184;
        return Wide ? Box(x, kWholeTop, x + 176, kContentBottom)
                    : Box(kWholeCellLefts[index], kWholeTop, kWholeCellRights[index], kContentBottom);
    }
    // Matrix and Modern draw the four mix controls as tracks, not dials. Keep their
    // geometry and units in one place for painting, click-to-set and relative dragging.
    static constexpr bool FooterFader(Field field) { return FullFooter && OfPatch(field); }
    struct MixTrack {
        int left, right, line;
        float low, high;
        float Fraction(float v) const { return WithinF((v - low) / (high - low), 0.0f, 1.0f); }
        int Thumb(float v) const { return left + Whole(Fraction(v) * (right - left)); }
        float At(float position, Field field) const {
            const float value = low + WithinF(position, 0.0f, 1.0f) * (high - low);
            return Stepped(field, value, 0);
        }
    };
    static constexpr bool Mini(Field f) {
        return Kind == UiMode::Wide ? f == Field::Time || Fader(f) : Matrix && Fader(f);
    }
    static constexpr bool TapTrack(Field f) { return Mini(f) || (Modern && Slider(f)); }
    RECT FieldRect(int band, Field f) const {
        for (int row = 0; row < kGridRows; ++row) {
            if (kRows[row] == f) return CellBox(row, band);
        }
        return {};
    }
    MixTrack TapBar(const RECT& cell, Field f, int band) const {
        const bool small = Mini(f);
        const int left = cell.left + Px(small ? (Matrix ? 15 : 13) : 12);
        const int right = small ? left + Px(34) : cell.right - Px(12);
        const int y = small ? (cell.top + cell.bottom) / 2 : Fader(f) ? cell.top + Px(39) : cell.bottom - Px(21);
        return {left, right, y, f == Field::Pan ? -10.f : 0.f, f == Field::Time ? Longest(band) : 10.f};
    }
    void SeekTap() {
        const auto track = TapBar(FieldRect(drag_band_, drag_field_), drag_field_, drag_band_);
        if (drag_x_ < track.left || drag_x_ > track.right || std::abs(drag_y_ - track.line) > Px(9)) return;
        const bool time = drag_field_ == Field::Time;
        const float fraction = time ? std::log1p(drag_start_value_) / std::log1p(track.high) : track.Fraction(drag_start_value_);
        const int width = track.right - track.left;
        if (std::abs(drag_x_ - track.left - Whole(fraction * width)) <= Px(Mini(drag_field_) ? 1 : 7)) return;
        const float pos = static_cast<float>(drag_x_ - track.left) / width;
        const float value = time ? WithinF(OnTimeGrid(std::expm1(pos * std::log1p(track.high))), ud::scale::kMinTimeMs, track.high)
                                 : track.At(pos, drag_field_);
        plugin_.EditInWindow(drag_band_, drag_field_, value, true, true);
    }
    MixTrack FooterTrack(Field field) const {
        const RECT cell = WholeCell(static_cast<int>(field) - static_cast<int>(Field::EffectLevel));
        const bool db = field == Field::PatchLevel;
        const float low = db ? ud::kLevelLowestDb : field == Field::DirectPan ? -10.0f : 0.0f;
        const float high = db ? ud::kLevelHighestDb : 10.0f;
        return {static_cast<int>(cell.left) + Px(9), static_cast<int>(cell.right) - Px(9), Px(674), low, high};
    }
    // Relative gestures add ticks to the exact entered value, not to a rounded display value.
    // Absolute seeks and the pedal's time, tap and dB grids retain their own quantisation.
    static float RelativeStep(Field field, float start, int ticks, float longest = 5890.f) {
        if (!ticks) return start;
        if (field == Field::Time || field == Field::Tap || field == Field::PatchLevel) {
            return Stepped(field, start, ticks, longest);
        }
        const bool pan = field == Field::Pan || field == Field::DirectPan;
        const float scaled = start * 10.f;
        if (std::fabs(scaled - Whole(scaled)) < 0.00001f) return Stepped(field, start, ticks);
        const float next = WithinF(start + ticks / 10.f, pan ? -10.f : 0.f, 10.f);
        if ((field == Field::LowCut || field == Field::HighCut) && next < 0.1f) return 0.f;
        return next;
    }
    float DraggedMix(float movement) const {
        const auto track = FooterTrack(drag_field_);
        const float travel = static_cast<float>(track.right - track.left);
        const float units = drag_field_ == Field::PatchLevel ? ud::kLevelStepDb : 0.1f;
        const float steps = (track.high - track.low) / units;
        const int ticks = Whole(movement * steps / travel);
        return RelativeStep(drag_field_, drag_start_value_, ticks);
    }
    RECT TempoLabel() const { return Box(kTempoLeft, kWholeTop, kTempoCellLeft, kWholeTop + kWholeHeight); }
    RECT TempoCell() const { return Vintage ? Box(626, 98, 783, 159) : FullFooter ? Box(584, 596, 706, 684) : Wide ? Box(752,640,936,684) : Box(kTempoCellLeft, kWholeTop, kTempoCellRight, kWholeTop + kWholeHeight); }
    RECT SyncButton() const { return Vintage ? Box(639, 162, 771, 193) : FullFooter ? Box(712, 596, 816, 684) : Wide ? Box(944,640,1104,684) : Box(kSyncLeft, kWholeTop, kRightLeft + kRightWidth, kWholeTop + kWholeHeight); }
    /// The notes' list, over the graph; entry 0 is "a number", 1 .. 78 the notes, a column after another.
    RECT NotesBox() const { return Box(kRightLeft, kGraphTop, kRightLeft + kRightWidth, kGraphTop + kGraphHeight); }
    RECT NoteEntry(int index) const {
        constexpr int rows = Wide ? 10 : kNoteRows;
        constexpr int pitch = Wide ? 135 : kNoteWidth;
        constexpr int height = Wide ? 18 : kNoteHeight;
        static_assert(!Wide || (kNoteCount / rows + 1) * pitch + 4 <= kRightWidth, "all note columns fit");
        static_assert(kNotesHead + rows * height <= kGraphHeight, "last note row fits");
        const int left = kRightLeft + 4 + (index / rows) * pitch;
        const int top = kGraphTop + kNotesHead + (index % rows) * height;
        return Box(left, top, left + pitch - 4, top + height);
    }
    /// The panel, under the Macros button at the right: the table of all values behind Randomize's Values... (UI-04); its
    /// head, and the cross in it that closes it.
    static constexpr int kDeckWidth = Wide ? 652 : 588, kDeckHeight = 300;
    static constexpr int kDeckLeft = kControlsRight - kDeckWidth;
    /// A part of the panel, where the panel has been dragged to by its head (UI-03).
    RECT Deck(int x, int y, int w, int h) const {
        const int left = kDeckLeft + panel_x_ + x, top = kPanelTop + panel_y_ + y;
        return Box(left, top, left + w, top + h);
    }
    RECT PanelBox() const { return Deck(0, 0, kDeckWidth, kDeckHeight); }
    /// The panel's head, by which it is dragged: what of it the cross has not.
    RECT PanelHead() const { return Deck(0, 0, kDeckWidth, 37); }
    RECT PanelClose() const { return Deck(kDeckWidth - 24, 4, 20, 20); }
    /// The panel put `x`, `y` from its place under the Macros button - as far as the window goes.
    void PlacePanel(int x, int y) {
        panel_x_ = Within(x, -kDeckLeft, kViewWidth - kControlsRight);
        panel_y_ = Within(y, -kPanelTop, Bottom() - kPanelTop - kDeckHeight);
    }
    /// Patterns: 0..5 the shapes, 6..8 short, mid, long, 9..11 the width, 12 Apply.
    static constexpr int kPatternKeys = 13;
    RECT PatternKey(int i) const {
        if (Wide) {
            if (i < 6) return InStrip(16 + 122 * (i % 3), 42 + 30 * (i / 3), 119, 27);
            if (i < 12) return InStrip(396 + 60 * (i % 3), i < 9 ? 42 : 72, 57, 27);
            return InStrip(1006, 42, 98, 87);
        }
        if (i < 6) return InStrip(12 + 101 * i, 69, 98, 23);
        if (i < 9) return InStrip(12 + 67 * (i - 6), 95, 64, 23);
        if (i < 12) return InStrip(226 + 67 * (i - 9), 95, 64, 23);
        return InStrip(440, 95, 176, 23);
    }
    void PatternPreview(ud::Patch& patch, Tempo& tempo) const {
        const int place = plugin_.shown_place();
        patch = plugin_.patch_view(place);
        tempo = plugin_.tempo_view(place);
        plugin_.BuildPattern(patch, tempo, pattern_, size_, width_, plugin_.ShownBpm(place));
    }
    // Expression, in the strip's head on every page: EXPRESSION, what it moves, its bar, its value.
    RECT ExpressionStrip() const { return Wide ? InStrip(16, 8, 404, 25) : InStrip(12, 8, 356, 25); }
    RECT ExpressionBar() const { return Wide ? InStrip(208, 8, 164, 25) : InStrip(200, 8, 126, 25); }
    RECT ExpressionValue() const { return Wide ? InStrip(374, 8, 42, 25) : InStrip(328, 8, 38, 25); }
    // Macros: Auto map and Center beside the tabs, the eight cards in a row - as Routing's.
    RECT MacroAction(int index) const { return Wide ? InStrip(926 + 76 * index, 8, 72, 25) : InStrip(376 + 84 * index, 8, 78, 25); }
    RECT MacroCard(int i) const { return InStrip(kMargin + kStripPitch * i, kStripPage, kStripPitch - kStripGap, kStripCardHeight); }
    static constexpr int kCardPad = Wide ? 13 : 6;
    /// The EXP mark at a macro card's top right: Expression moves that macro.
    RECT ExpressionTag(int i) const {
        const RECT card = MacroCard(i);
        const int right = card.right - Px(Wide ? 11 : 4);
        return RECT{right - Px(Wide ? 36 : 32), card.top + Px(5), right, card.top + Px(21)};
    }
    RECT MacroNumber(int i) const {
        RECT box = MacroCard(i);
        box.top = box.bottom - Px(28);
        box.bottom -= Px(4);
        box.left += Px(kCardPad + 1);
        box.right -= Px(kCardPad + 1);
        return box;
    }
    /// The parts of a control's card in Routing: its number, what it is assigned to, its two ends, its bar.
    RECT ControlPart(int control, int part) const {
        struct Part {
            int x, y, w, h;
        };
        static constexpr Part full[5] = {{4, 4, 25, 18}, {2, 25, 125, 18}, {6, 43, 50, 17}, {72, 43, 50, 17}, {6, 64, 117, 19}};
        static constexpr Part compact[5] = {{4, 4, 24, 17}, {0, 23, 72, 18}, {2, 42, 29, 16}, {41, 42, 29, 16}, {4, 63, 64, 19}};
        const Part& at = Wide ? full[part] : compact[part];
        return InStrip(kMargin + kStripPitch * control + at.x, kStripPage + at.y, at.w, at.h);
    }

    /// The graph's frame for what it shows: its top stands for the latest band in the graph, 700 ms at the least; held
    /// while a band is dragged, so that nothing moves under the mouse but the band.
    GraphFrame FitGraph() const {
        if (drag_ == Drag::Node) {
            return held_frame_;
        }
        const RECT box = GraphBox();
        GraphFrame frame;
        frame.left = box.left + Px(Modern ? 82 : Wide ? 72 : 52);
        frame.right = box.right - Px(Modern ? 38 : Wide ? 318 : 52);
        frame.top = box.top + Px(Modern ? 92 : 34);
        frame.bottom = box.bottom - Px(Modern ? 60 : Wide ? 36 : 32);
        const GraphNodes nodes = Place(state_.seen, frame);
        double latest = 0.0;
        for (int band = 0; band < ud::kBands; ++band) {
            latest = !nodes.tray[band] && nodes.arrival_ms[band] > latest ? nodes.arrival_ms[band] : latest;
        }
        frame.longest_ms = std::fmax(Modern && fit_short_ ? 1.0 : 700.0, latest * (Modern ? 1.4 : 1.15));
        return frame;
    }

    /// The radius circles keep apart by: the circle, and in Compact the ring of the picked tap around it (its circles are
    /// small - without the ring it would cover the neighbour's number).
    double NodeRadius() const { return Modern ? 15.0 * host_.Scale() : Wide ? 12.0 * host_.Scale() : static_cast<double>(Px(9) + Px(2)); }
    /// The bands where they are drawn: where Place puts them, on their true pan and time. Two that would cover each
    /// other move apart along the way they really differ until they share only a small sector; taps on one point
    /// form a stack (graph::Spread). Those of the tray wait in a row at the bottom left.
    GraphNodes Nodes(const GraphFrame& frame) const {
        GraphNodes nodes = Place(state_.seen, frame);
        const RECT box = GraphBox();
        bool use[ud::kBands] = {};
        for (int band = 0; band < ud::kBands; ++band) {
            use[band] = !nodes.tray[band];
            nodes.tx[band] = nodes.x[band];
            nodes.ty[band] = nodes.y[band];
        }
        graph::Spread(ud::kBands, nodes.x, nodes.y, use, drag_ == Drag::Node ? drag_band_ : -1, NodeRadius(),
                      1.5 * host_.Scale(), nodes.stack, nodes.stack_size);
        for (int band = 0; band < ud::kBands; ++band) {
            nodes.home[band] = nodes.stack[band];
        }
        int count = 0;
        for (int band = 0; band < ud::kBands; ++band) {
            if (nodes.tray[band]) {
                nodes.x[band] = box.left + Px(Modern ? 60 : 46) + count * Px(Modern ? 38 : Wide ? 32 : 24);
                nodes.y[band] = box.bottom - Px(Modern ? 23 : Wide ? 17 : 13);
                ++count;
            }
        }
        return nodes;
    }

    // ---- a hovered group opens ----------------------------------------------------------------------------------------
    // Circles that touch (a stack, or taps a small sector apart) are hard to pick one by one. The mouse resting on such a
    // group for kBloomWaitMs opens it (graph::Bloom): each tap a circle of its own, a dotted line back to its true point.
    // It stays open while the mouse is over the plate it is drawn on, and closes when the mouse leaves; a click picks, a
    // double click switches on and off, a drag moves the tap's true point (the group closes for it).
    static constexpr std::uint64_t kBloomWaitMs = 150;
    static constexpr double kBloomMs = 160.0;

    /// How far a circle reaches (device pixels): a tap, or a stack's larger circle.
    double ReachOf(const GraphNodes& nodes, int band) const { return NodeRadius() * graph::StackRadius(1.0, StackCount(nodes, band)); }
    /// The taps whose circles touch the one of `band`, directly or through others, a bit each - itself included.
    unsigned GroupOf(const GraphNodes& nodes, int band) const {
        if (band < 0 || nodes.tray[band]) {
            return 0;
        }
        unsigned group = 1u << band;
        for (bool grew = true; grew;) {
            grew = false;
            for (int i = 0; i < ud::kBands; ++i) {
                if (nodes.tray[i] || (group >> i & 1u) == 0) {
                    continue;
                }
                for (int j = 0; j < ud::kBands; ++j) {
                    if (nodes.tray[j] || (group >> j & 1u) != 0) {
                        continue;
                    }
                    if (std::hypot(nodes.x[j] - nodes.x[i], nodes.y[j] - nodes.y[i]) < ReachOf(nodes, i) + ReachOf(nodes, j) - 0.5) {
                        group |= 1u << j;
                        grew = true;
                    }
                }
            }
        }
        return group;
    }
    /// The group of touching circles under (x, y) - none for a circle alone.
    unsigned GroupAt(const GraphNodes& nodes, int x, int y) const {
        for (int band = 0; band < ud::kBands; ++band) {
            if (nodes.tray[band]) {
                continue;
            }
            const double reach = ReachOf(nodes, band) + 2.0 * host_.Scale();
            if (std::hypot(x - nodes.x[band], y - nodes.y[band]) <= reach) {
                const unsigned group = GroupOf(nodes, band);
                return (group & (group - 1)) != 0 ? group : 0;
            }
        }
        return 0;
    }
    /// The group `members` wholly open (graph::Bloom) from where Nodes puts it; false when they are not that group now.
    bool OpenLayout(const GraphFrame& frame, const GraphNodes& nodes, unsigned members, double* ox, double* oy) const {
        int first = -1;
        bool member[ud::kBands] = {};
        for (int band = 0; band < ud::kBands; ++band) {
            member[band] = (members >> band & 1u) != 0;
            first = first < 0 && member[band] ? band : first;
            ox[band] = nodes.x[band];
            oy[band] = nodes.y[band];
        }
        if (first < 0 || GroupOf(nodes, first) != members) {
            return false;
        }
        graph::Bloom(ud::kBands, ox, oy, nodes.tx, nodes.ty, member, NodeRadius(), 8.0 * host_.Scale(), 1.5 * host_.Scale(), frame.top);
        return true;
    }
    /// Where the bands are drawn: Nodes, with the hovered group as far open as it is.
    GraphNodes DrawnNodes(const GraphFrame& frame) const {
        GraphNodes nodes = Nodes(frame);
        double ox[ud::kBands] = {}, oy[ud::kBands] = {};
        if (bloom_open_ <= 0.0 || bloom_group_ == 0 || !OpenLayout(frame, nodes, bloom_group_, ox, oy)) {
            return nodes;
        }
        const double t = 1.0 - (1.0 - bloom_open_) * (1.0 - bloom_open_) * (1.0 - bloom_open_);     // eased out
        for (int band = 0; band < ud::kBands; ++band) {
            if ((bloom_group_ >> band & 1u) == 0) {
                continue;
            }
            nodes.x[band] += (ox[band] - nodes.x[band]) * t;
            nodes.y[band] += (oy[band] - nodes.y[band]) * t;
            nodes.stack[band] = -1;
            nodes.stack_size[band] = 1;
            nodes.bloom[band] = t;
        }
        return nodes;
    }
    /// The plate an open group lies on: its circles closed and open, and a margin. The mouse over it keeps it open.
    RECT BloomZone(const GraphFrame& frame) const {
        const GraphNodes nodes = Nodes(frame);
        double ox[ud::kBands] = {}, oy[ud::kBands] = {};
        if (bloom_group_ == 0 || !OpenLayout(frame, nodes, bloom_group_, ox, oy)) {
            return RECT{0, 0, 0, 0};
        }
        double left = 1e9, top = 1e9, right = -1e9, bottom = -1e9;
        for (int band = 0; band < ud::kBands; ++band) {
            if ((bloom_group_ >> band & 1u) == 0) {
                continue;
            }
            const double xs[2] = {ox[band], nodes.x[band]}, ys[2] = {oy[band], nodes.y[band]};
            for (int k = 0; k < 2; ++k) {
                left = std::fmin(left, xs[k]);
                right = std::fmax(right, xs[k]);
                top = std::fmin(top, ys[k]);
                bottom = std::fmax(bottom, ys[k]);
            }
        }
        const double margin = NodeRadius() + 10.0 * host_.Scale();
        return RECT{static_cast<LONG>(left - margin), static_cast<LONG>(top - margin), static_cast<LONG>(right + margin), static_cast<LONG>(bottom + margin)};
    }
    /// The mouse moved over the map with nothing held: an open group stays open over its plate; a group under the
    /// mouse becomes the one to open once it has rested there (StepBloom).
    void TrackBloom(int x, int y) {
        const GraphFrame frame = FitGraph();
        if (bloom_group_ != 0 && (bloom_want_ || bloom_open_ > 0.0)) {
            if (Inside(BloomZone(frame), x, y)) {
                bloom_want_ = true;
                bloom_candidate_ = 0;
                return;
            }
            bloom_want_ = false;
        }
        const unsigned group = Inside(GraphBox(), x, y) ? GroupAt(Nodes(frame), x, y) : 0u;
        if (group != bloom_candidate_) {
            bloom_candidate_ = group;
            bloom_candidate_since_ = NowMs();
        }
    }
    /// Closed at once: a drag begins, the mouse has left the window, another patch shows.
    void CloseBloom() {
        if (bloom_open_ > 0.0) {
            Redraw();
        }
        bloom_group_ = 0;
        bloom_candidate_ = 0;
        bloom_want_ = false;
        bloom_open_ = 0.0;
    }
    /// The timer's step: a group rested on long enough opens; an open one follows the mouse in or out.
    void StepBloom() {
        const std::uint64_t now = NowMs();
        const double elapsed = bloom_stepped_at_ ? static_cast<double>(now - bloom_stepped_at_) : 0.0;
        bloom_stepped_at_ = now;
        if (drag_ != Drag::None || list_open_ || menu_.open || notes_open_ || Numeric()) {
            bloom_want_ = false;
            bloom_candidate_ = 0;
        }
        if (bloom_candidate_ != 0 && !bloom_want_ && now - bloom_candidate_since_ >= kBloomWaitMs) {
            if (bloom_group_ != bloom_candidate_ && bloom_open_ <= 0.0) {
                bloom_group_ = bloom_candidate_;
            }
            if (bloom_group_ == bloom_candidate_) {
                bloom_want_ = true;
                bloom_candidate_ = 0;
            }
        }
        const double target = bloom_want_ ? 1.0 : 0.0;
        if (bloom_open_ != target) {
            const double step = std::fmin(elapsed > 0.0 ? elapsed : kTimerMs, 2.0 * kTimerMs) / kBloomMs;
            bloom_open_ = target > bloom_open_ ? std::fmin(target, bloom_open_ + step) : std::fmax(target, bloom_open_ - step);
            RefreshHover();                         // the circles moved under a mouse that stood still
            Redraw();
        }
        if (bloom_open_ <= 0.0 && !bloom_want_) {
            bloom_group_ = 0;
        }
    }
    /// What is under the mouse, again, when what is drawn moved under it: a tip that belonged to the closed stack goes.
    void RefreshHover() {
        Hit hit = HitAt(mouse_x_, mouse_y_);
        if (list_open_ && !OfList(hit.spot)) {
            hit = Hit{};
        }
        const int node = hit.spot == Spot::Node ? hit.band : -1;
        if (node != under_node_ || hit.spot != hover_.spot || hit.band != hover_.band) {
            under_node_ = node;
            hover_ = hit;
            HideTip();
            ArmTip();
        }
    }
    /// An open group's plate - under the lines - and its marks: from each tap's true point, a small ring, a dotted line
    /// to its circle - over the lines, under the circles.
    void PaintBloomPlate(const GraphFrame& frame) {
        if (bloom_open_ <= 0.0 || bloom_group_ == 0) {
            return;
        }
        auto& g = graphics_;
        const RECT zone = BloomZone(frame);
        const float shown = static_cast<float>(bloom_open_);
        g.Opacity(0.05f * shown);
        g.Block(zone, Colours().bright, 18);
        g.Opacity(0.18f * shown);
        g.Frame(zone, Colours().bright, 1, 18);
        g.Opacity(1.0f);
    }
    void PaintBloomMarks(const GraphNodes& nodes) {
        auto& g = graphics_;
        for (int band = 0; band < ud::kBands; ++band) {
            if (nodes.bloom[band] <= 0.0) {
                continue;
            }
            g.Opacity(static_cast<float>(0.8 * nodes.bloom[band]));
            // Dots of their own, every 4 pixels: Direct2D's dotted lines have flat ends and show nothing.
            const double dx = nodes.x[band] - nodes.tx[band], dy = nodes.y[band] - nodes.ty[band];
            const double length = std::hypot(dx, dy), step = 4.0 * host_.Scale();
            for (double along = 7.0 * host_.Scale(); along < length; along += step) {
                g.Disc(nodes.tx[band] + dx * along / length, nodes.ty[band] + dy * along / length, 0.85f, Colours().bright);
            }
            g.Disc(nodes.tx[band], nodes.ty[band], 4.5f, Colours().bright, 1.4f);
            g.Disc(nodes.tx[band], nodes.ty[band], 1.6f, Colours().bright);
        }
        g.Opacity(1.0f);
    }

    /// The box of IN in the graph.
    RECT InBox(const GraphFrame& frame) const {
        const int x = static_cast<int>(frame.in_x() + 0.5), y = static_cast<int>(frame.in_y() + 0.5);
        if (Modern) {
            return RECT{x - Px(23), y + Px(22), x + Px(23), y + Px(49)};
        }
        if (Wide) {
            return RECT{x - Px(22), y + Px(7), x + Px(22), y + Px(30)};
        }
        return RECT{x - Px(20), y + Px(4), x + Px(20), y + Px(22)};
    }

    /// The band whose circle is at a point of the graph, or -1 - the last drawn on top first.
    /// The tap a stack shows on top: the selected tap if it is in the stack, else the stack's lowest tap.
    int StackTop(const GraphNodes& nodes, int band) const {
        const int root = nodes.stack[band];
        if (root < 0) {
            return band;
        }
        return nodes.stack[state_.selected_band] == root ? state_.selected_band : root;
    }
    /// Drawn as itself: a tap alone, or the top of its stack.
    bool DrawnAlone(const GraphNodes& nodes, int band) const { return StackTop(nodes, band) == band; }
    /// How many taps share the point of `band`.
    int StackCount(const GraphNodes& nodes, int band) const { return nodes.stack[band] < 0 ? 1 : nodes.stack_size[nodes.stack[band]]; }
    /// The numbers of the taps on the point of `band`: "5", or "5·6".
    void StackLabel(const GraphNodes& nodes, int band, wchar_t* text, int room) const {
        int at = 0;
        for (int i = 0; i < ud::kBands && at + 3 < room; ++i) {
            if (i == band || (nodes.stack[band] >= 0 && nodes.stack[i] == nodes.stack[band])) {
                if (at) {
                    text[at++] = L'\u00b7';
                }
                text[at++] = static_cast<wchar_t>(L'1' + i);
            }
        }
        text[at] = 0;
    }
    /// The bend of the line into `band`: lines from one source into one stack would lie on each other, so each bows a
    /// little to its own side - a fan of arcs symmetric about the straight way. 0 for every other line.
    double LinkBend(const GraphNodes& nodes, int band) const {
        const int root = nodes.home[band];
        if (root < 0) {
            return 0.0;
        }
        int count = 0, rank = 0;
        for (int i = 0; i < ud::kBands; ++i) {
            if (nodes.home[i] == root && nodes.parent[i] == nodes.parent[band]) {
                rank += i < band ? 1 : 0;
                ++count;
            }
        }
        const double spacing = (Modern ? 10.0 : Wide ? 8.0 : 6.0) * host_.Scale();
        return count < 2 ? 0.0 : (rank - (count - 1) / 2.0) * spacing * (1.0 - nodes.bloom[band]);
    }
    /// The link into `band` when the circles at its ends touch - a tap fed by another of its own stack (no line at all),
    /// or by a neighbour a small sector away, or open beside it under the mouse: a straight line would lie under them, so
    /// it loops out through free space and back (graph::LoopPath) - inside the frame, clear of the names of pan and time
    /// and of the other lines at its ends. Loops out of one source part in a fan. False for every other link: it goes
    /// straight or bows (LinkBend).
    bool LinkLoop(const GraphFrame& frame, const GraphNodes& nodes, int band, VectorCanvas::Bent& path) const {
        const int parent = nodes.parent[band];
        if (parent < 0 || nodes.tray[parent] || nodes.tray[band]) {
            return false;
        }
        const double least = 0.8 * NodeRadius();
        const auto looped = [&](int from, int i) {
            return from >= 0 && !nodes.tray[from] && !nodes.tray[i]
                && graph::HiddenLink(nodes.x[from], nodes.y[from], ReachOf(nodes, from), nodes.x[i], nodes.y[i], ReachOf(nodes, i), least);
        };
        if (!looped(parent, band)) {
            return false;
        }
        int count = 0, rank = 0;
        for (int i = 0; i < ud::kBands; ++i) {
            if (nodes.parent[i] == parent && looped(parent, i)) {
                rank += i < band ? 1 : 0;
                ++count;
            }
        }
        // The names of pan over the frame end 19 above it in Modern, 10 in Wide, on its top line in Compact; those of
        // time end 23, 18 and 14 left of it; on the right the box ends 38 beyond it in Modern, 52 in Compact. Below the
        // frame: IN and the tray.
        graph::LoopRoom room;
        room.left = frame.left - Px(Modern ? 18 : Wide ? 14 : 13);
        room.right = frame.right + Px(Modern ? 30 : Wide ? 20 : 30);
        room.top = frame.top - (Modern ? Px(17) : Wide ? Px(8) : 0);
        room.bottom = frame.bottom - Px(2);
        // The other lines at the loop's ends, each the way it leaves there: a route in Modern leaves level; a circle open
        // under the mouse has a dotted line back to its true point.
        const double sx = nodes.x[parent], sy = nodes.y[parent], tx = nodes.x[band], ty = nodes.y[band];
        const double close_by = 1.5 * host_.Scale();
        const auto here = [&](double x, double y) { return std::hypot(x - sx, y - sy) <= close_by || std::hypot(x - tx, y - ty) <= close_by; };
        const auto line = [&](double x0, double y0, double x1, double y1, bool curved, double bend) {
            const bool from_here = here(x0, y0), to_here = here(x1, y1);
            if (from_here == to_here) {
                return;
            }
            const VectorCanvas::Bent b = VectorCanvas::BentPath(x0, y0, x1, y1, curved, bend);
            double ux = from_here ? b.x1 - b.x0 : b.x2 - b.x3, uy = from_here ? b.y1 - b.y0 : b.y2 - b.y3;
            if (std::hypot(ux, uy) < 1e-6) {
                ux = from_here ? x1 - x0 : x0 - x1;
                uy = from_here ? y1 - y0 : y0 - y1;
            }
            room.Busy(ux, uy);
        };
        const auto& patch = state_.seen.patch;
        for (int i = 0; i < ud::kBands; ++i) {
            if (nodes.tray[i]) {
                continue;
            }
            const int from = nodes.parent[i];
            if (!looped(from, i)) {
                const double fx = from < 0 ? frame.in_x() : nodes.x[from], fy = from < 0 ? frame.in_y() : nodes.y[from];
                const bool curved = Modern && patch.band[i].on && !nodes.opened[i] && std::hypot(nodes.x[i] - fx, nodes.y[i] - fy) >= 56 * host_.Scale();
                line(fx, fy, nodes.x[i], nodes.y[i], curved, LinkBend(nodes, i));
            }
            const int head = ud::GroupHead(patch, i);
            if (head != i && !nodes.tray[head]) {
                line(nodes.x[head], nodes.y[head], nodes.x[i], nodes.y[i], false, 0.0);
            }
            if (nodes.bloom[i] > 0.0) {
                line(nodes.x[i], nodes.y[i], nodes.tx[i], nodes.ty[i], false, 0.0);
            }
        }
        path = VectorCanvas::LoopOf(graph::LoopPath(sx, sy, ReachOf(nodes, parent), tx, ty, ReachOf(nodes, band), 1.2 * NodeRadius(),
                                                    (rank - (count - 1) / 2.0) * 0.7, room));
        return true;
    }

    /// The tap whose circle is at (x, y). Circles may overlap by a small sector: the selected tap, drawn on top,
    /// takes a click wherever it shows; elsewhere the nearest circle. A stack answers with the tap on its top.
    int NodeAt(int x, int y) const {
        const GraphNodes nodes = DrawnNodes(FitGraph());
        const double reach = Px(Modern ? 19 : Wide ? 15 : 12);
        const auto distance2 = [&](int band) {
            const double dx = x - nodes.x[band], dy = y - nodes.y[band];
            return dx * dx + dy * dy;
        };
        const int selected = state_.selected_band;
        const double drawn = NodeRadius() * graph::StackRadius(1.0, StackCount(nodes, selected));
        if (!nodes.tray[selected] && distance2(selected) <= drawn * drawn) {
            return selected;
        }
        int best = -1;
        double best_d2 = 0.0;
        for (int band = 0; band < ud::kBands; ++band) {
            const double limit = reach * graph::StackRadius(1.0, StackCount(nodes, band));
            const double d2 = distance2(band);
            if (d2 <= limit * limit && (best < 0 || d2 < best_d2)) {
                best = band;
                best_d2 = d2;
            }
        }
        return best < 0 ? -1 : StackTop(nodes, best);
    }

    static bool OfList(Spot spot) { return spot == Spot::List || spot == Spot::ListBar || spot == Spot::ListAction || spot == Spot::Browser || spot == Spot::Star; }

    /// The wordmark in the top left corner: the logo's bars, ARCANE HARMONICS and Atavachron (Vintage: and DELAY).
    RECT LogoBox() const { return Vintage ? Box(34, 8, 336, 68) : Box(14, 6, 149, 54); }

    /// What of the strip is under a point: its head - the arrow, the tabs, Expression -, or a part of the page shown.
    void OnStrip(Hit& hit, int x, int y) const {
        hit.spot = Spot::Strip;
        if (Inside(StripClose(), x, y)) {
            hit.spot = Spot::StripClose;
            return;
        }
        if (Inside(ExpressionStrip(), x, y)) {
            hit.spot = Spot::Expression;
            return;
        }
        for (int i = 0; i < StripTabs; ++i) {
            if (Inside(StripPage(i), x, y)) {
                hit.spot = Spot::StripPage;
                hit.action = i;
                return;
            }
        }
        const auto among = [&](Spot spot, int count, const auto& box) {
            for (int i = 0; i < count; ++i) {
                if (!Inside(box(i), x, y)) continue;
                hit.spot = spot;
                hit.action = i;
                return;
            }
        };
        switch (Page()) {
            case PatternsTab:
                among(Spot::Pattern, kPatternKeys, [&](int i) { return PatternKey(i); });
                return;
            case RandomizeTab:
                among(Spot::Variation, kVariationKeys, [&](int i) { return VariationKey(i); });
                return;
            case MorphTab:
                among(Spot::Morph, kMorphKeys, [&](int i) { return MorphKey(i); });
                return;
            case DemosTab:
                among(Spot::Demo, kShowCount, [&](int i) { return ShowKey(i); });
                return;
            case RoutingTab:
                for (int i = 0; i < kControls; ++i) {
                    if (!Inside(MacroCard(i), x, y)) continue;
                    hit.routed = true;
                    hit.control = i;
                    hit.spot = Inside(ControlPart(i, 4), x, y) ? Spot::ControlBar : Inside(ControlPart(i, 2), x, y) ? Spot::ControlLeast
                             : Inside(ControlPart(i, 3), x, y) ? Spot::ControlMost : Spot::ControlName;
                }
                return;
            default:
                break;
        }
        if (Inside(MacroAction(0), x, y)) hit.spot = Spot::MapMacro;
        if (Inside(MacroAction(1), x, y)) hit.spot = Spot::CenterMacro;
        for (int i = 0; i < kControls; ++i) {
            if (!Inside(MacroCard(i), x, y)) continue;
            hit.control = i;
            hit.spot = plugin_.assignment(i).target == ud::ControlTarget::Off ? Spot::MapMacro : Spot::ControlBar;
            if (Inside(ExpressionTag(i), x, y)) hit.spot = Spot::ExpressionTag;
        }
    }

    Hit HitAt(int x, int y) const {
        Hit hit;
        if (about_open_) {                          // the About card covers the whole window until it closes
            return hit;
        }
        if (menu_.open && Inside(menu_.box, x, y)) {
            hit.spot = Spot::Menu;
            return hit;
        }
        if (notes_open_ && Inside(NotesBox(), x, y)) {
            hit.spot = Spot::Notes;
            for (int index = 0; index <= kNoteCount; ++index) {
                if (Inside(NoteEntry(index), x, y)) {
                    hit.spot = Spot::Note;
                    hit.note = index;
                }
            }
            return hit;
        }
        if (list_open_ && Inside(ActionsBox(), x, y)) {
            hit.spot = Spot::ListAction;
            for (int action = 0; action < kActionCount; ++action) {
                hit.action = Inside(ActionBox(action), x, y) ? action : hit.action;
            }
            return hit;
        }
        if (list_open_ && Inside(FilterStrip(), x, y)) {
            hit.spot = Spot::Browser;
            for (int i = 0; i < EndFilters; ++i) {
                if (Inside(FilterBox(i), x, y)) hit.action = i;
            }
            if (!picking_ && Inside(ShowShortcut(), x, y)) hit.action = EndFilters;
            return hit;
        }
        if (list_open_ && Inside(ListBox(), x, y)) {
            hit.spot = TopLimit() && Inside(BarTrack(), x, y) ? Spot::ListBar : Spot::List;
            hit.place = PlaceAt(x, y);
            if (CanStar(hit.place) && x >= BarTrack().left - Px(Wide ? 34 : 26)) hit.spot = Spot::Star;
            return hit;
        }
        if (panel_open_ && Inside(PanelBox(), x, y)) {      // all of the panel is the panel's: nothing under it is reached
            hit.spot = Inside(PanelClose(), x, y) ? Spot::PanelClose : Inside(PanelHead(), x, y) ? Spot::PanelHead : Spot::Panel;
            for (int key = 0; key < kValueCells && hit.spot == Spot::Panel; ++key) {
                if (!Inside(ValueKey(key), x, y)) continue;
                hit.spot = Spot::Value;
                hit.action = key;
            }
            return hit;
        }
        if (Inside(GripBox(), x, y)) {
            hit.spot = Spot::Grip;
            return hit;
        }
        if (!Strip() && Inside(StripArrow(), x, y)) {
            hit.spot = Spot::StripArrow;
            return hit;
        }
        if (Strip() && Inside(StripBox(), x, y)) {
            OnStrip(hit, x, y);
            return hit;
        }
        if (Wide && Inside(LogoBox(), x, y)) {
            hit.spot = Spot::About;
            return hit;
        }
        for (int i = Wide ? SideA : Tools; i <= (Wide ? LockMenu : Tools); ++i) {
            if (Inside(ToolBox(i), x, y)) {
                hit.spot = Spot::Toolbar;
                hit.action = i;
                return hit;
            }
        }
        const struct {
            RECT box;
            Spot spot;
        } top[6] = {{PreviousBox(), Spot::Previous}, {NextBox(), Spot::Next}, {NameBox(), Spot::Name}, {LevelBox(), Spot::Level},
                    {ControlsButton(), Spot::ControlsButton}, {ViewButton(), Spot::ViewButton}};
        for (const auto& part : top) {
            if (Inside(part.box, x, y)) {
                hit.spot = part.spot;
                return hit;
            }
        }
        if constexpr (Vintage) {
            if (Inside(FootBox(false), x, y) || Inside(FootBox(true), x, y)) {
                hit.spot = Inside(FootBox(true), x, y) ? Spot::Active : Spot::TapTempo;
                return hit;
            }
        }
        if constexpr (SingleTap) {
            if (Modern && Inside(ConnectBox(), x, y)) {
                hit.spot = Spot::Wire;
                return hit;
            }
            if (Modern && Inside(FitBox(), x, y)) {
                hit.spot = Spot::Fit;
                return hit;
            }
            for (int i = 0; i < (Vintage ? 2 : 3); ++i) {
                if (Inside(PageBox(i), x, y)) {
                    hit.spot = Spot::Page;
                    hit.action = i;
                    return hit;
                }
            }
            for (int i = 0; i < ud::kBands; ++i) {
                if (Inside(PickBox(i), x, y)) {
                    hit.spot = Spot::Pick;
                    hit.band = i;
                    return hit;
                }
            }
        }
        if (plugin_.solo() && Inside(SoloClearBox(), x, y)) {
            hit.spot = Spot::ClearSolo;
            return hit;
        }
        if (!Matrix && !Vintage && Inside(GraphBox(), x, y)) {
            hit.band = NodeAt(x, y);
            hit.spot = hit.band >= 0 ? Spot::Node : (Inside(InBox(FitGraph()), x, y) ? Spot::In : Spot::Graph);
            hit.band = hit.band >= 0 ? hit.band : 0;
            return hit;
        }
        const int first = SingleTap ? state_.selected_band : 0;
        const int stop = SingleTap ? first + 1 : ud::kBands;
        for (int band = first; band < stop; ++band) {
            if (Inside(HeaderCell(band), x, y) || (SingleTap && Inside(SoloCell(band), x, y))) {
                hit.spot = Inside(SoloCell(band), x, y) ? Spot::Solo : Spot::Header;
                hit.band = band;
                return hit;
            }
            for (int row = 0; row < kGridRows; ++row) {
                if (Inside(CellBox(row, band), x, y)) {
                    hit.spot = Spot::Cell;
                    hit.band = band;
                    hit.field = kRows[row];
                    return hit;
                }
            }
        }
        for (int index = 0; index < kWholeFieldCount; ++index) {
            if (Inside(WholeCell(index), x, y)) {
                hit.spot = Spot::Whole;
                hit.field = kWholeFields[index];
                return hit;
            }
        }
        if (Inside(TempoCell(), x, y)) {
            hit.spot = Spot::Tempo;
        } else if (Inside(SyncButton(), x, y)) {
            hit.spot = Spot::Sync;
        }
        return hit;
    }

    void MakeFonts() {
        graphics_.Compact(!Wide);                   // Compact's smaller UI type; all text is set by the canvas
    }

    void DropFonts() {}

    // ---- the list ---------------------------------------------------------------------------------------------------------
    void ScrollTo(int top_row) {
        const int row = Within(top_row, 0, TopLimit());
        if (row != top_row_) {
            top_row_ = row;
            Redraw();
        }
    }

    /// The list moves just far enough for a place to be seen.
    void Reveal(int place) {
        if (!list_open_) return;
        place = state_.library.Index(place);
        if (place < 0) return;
        if (place < top_row_) {
            ScrollTo(place);
        } else if (place >= top_row_ + kRowsShown) {
            ScrollTo(place - kRowsShown + 1);
        }
    }

    // A deliberate row selection can reload the current patch. Arrow keys clamped at
    // the first/last row must never discard a draft merely because they cannot move.
    void Choose(int place, bool explicit_pick = false) {
        const int chosen = Within(place, 0, kPlaces - 1);
        if (explicit_pick || chosen != plugin_.shown_place()) {
            plugin_.LoadPresetInWindow(chosen);
        }
        Reveal(chosen);
        Tick();
    }

    /// The list dropped down under the name - the patch chosen in its middle, as far as the list's ends allow -, or
    /// closed again.
    void OpenList(bool open) {
        HideTip();
        picking_ = false;
        if (open == list_open_) {
            return;
        }
        if (!open) SearchFocus(false);
        list_open_ = open;
        if (open) {
            if (plugin_.RefreshBank(true)) {
                Look();
            }
            browser_error_ = !state_.library.Load(PresetLibrary::PathFor(plugin_));
            Results(true);
            top_row_ = Within(state_.library.Index(plugin_.shown_place()) - kRowsShown / 2 + 1, 0, TopLimit());
            wheel_kept_ = 0;
        }
        under_mouse_ = -1;
        hover_ = Hit{};
        Redraw();
    }

    /// Return: the list closes, if it is open and no menu is over it - what it marks is chosen already.
    bool CloseList() {
        if (!list_open_ || menu_.open) {
            return false;
        }
        OpenList(false);
        return true;
    }

    /// The table of all values, in the panel: opened, or closed.
    void ShowPanel(bool open) {
        HideTip();
        if (open != panel_open_) {
            panel_open_ = open;
            hover_ = Hit{};
            Redraw();
        }
        if (open) PlacePanel(panel_x_, panel_y_);   // a window that is lower now: within it
    }

    /// The strip of pages opened under the layout, on the page it shows - or closed, and with it what belongs to a page.
    bool OpenStrip(bool open) {
        HideTip();
        hover_ = Hit{};
        if (!open) {
            StopSweep();
            ShowPanel(false);
        }
        const bool done = host_.AskStrip(open);
        Redraw();
        return done;
    }
    /// A tab of the strip: its page in the same place, the window as it is. The project keeps the tab while the strip is open.
    void ShowPage(int page) {
        HideTip();
        if (page == Page()) return;
        ShowPanel(false);                           // Values... is Randomize's
        state_.strip_page = page;
        if (Strip()) plugin_.set_strip_tab(page + 1);
        hover_ = Hit{};
        Redraw();
    }
    /// The Macros button (UI-04): Macros, wherever the strip stands - and closed from there.
    void MacrosButton() {
        if (Strip() && Page() == MacrosTab) {
            OpenStrip(false);
            return;
        }
        ShowPage(MacrosTab);
        if (!Strip()) OpenStrip(true);
    }

    /// Escape: a name being typed is left as it was; else the first that is open of a menu, the list and the table of all
    /// values is closed - not the strip. False: none was open.
    bool Dismiss() {
        HideTip();
        if (about_open_) {
            about_open_ = false;
            Redraw();
        } else if (naming_) {
            EndNaming(false);
        } else if (menu_.open) {
            CloseMenu();
        } else if (notes_open_) {
            CloseNotes();
        } else if (list_open_) {
            OpenList(false);
        } else if (panel_open_) {
            ShowPanel(false);
        } else if (Modern && wiring_) {
            wiring_ = false;
            Redraw();
        } else if (plugin_.solo()) {
            plugin_.ClearSolo();
            Redraw();
        } else {
            return false;
        }
        return true;
    }

    // ---- the user's patches: saved, named, emptied ------------------------------------------------------------------------

    /// Which of the list's buttons can be pressed for the patch shown.
    bool ActionEnabled(int action) const {
        const int place = plugin_.shown_place();
        switch (static_cast<ListDo>(action)) {
            case ListDo::Save:
            case ListDo::SaveAs: return true;
            case ListDo::Rename:
            case ListDo::Clear:  return plugin_.user_used(place);
            case ListDo::Revert: return plugin_.edited(place);
        }
        return false;
    }

    /// Save: a user patch into its own slot. A factory patch or an empty slot has none: then Save as.
    void SaveShown() {
        const int place = plugin_.shown_place();
        if (plugin_.Scene(place) || !plugin_.user_used(place)) {
            BeginSaveAs();
            return;
        }
        if (!plugin_.SaveInWindow(place, place, plugin_.UserName(place))) {
            CannotWrite(place);
        } else {
            BankWritten();
        }
        OpenList(false);
        Look();
    }

    /// Save as: the list shows the user's slots, from a little above the first empty one; the slot clicked is named next.
    void BeginSaveAs() {
        const int from = plugin_.shown_place();
        pick_sound_ = plugin_.CaptureForSave(from);
        if (IsUser(from)) pick_source_base_ = plugin_.SaveBase(from);
        OpenList(true);
        SearchFocus(false);
        picking_ = true;
        Results(true);
        pick_from_ = from;
        int first_empty = kPlaces - 1;
        for (int place = kPlaces - 1; place >= kFactoryPlaces; --place) {
            first_empty = plugin_.user_used(place) ? first_empty : place;
        }
        ScrollTo(UserIndex(first_empty) - 2);
        Redraw();
    }

    /// The name is typed in the patch's box: what `from` is called to begin with, all of it marked - a key replaces it.
    /// The window takes the keyboard meanwhile and gives it back after.
    void BeginNaming(int to, int from, bool rename) {
        OpenList(false);
        CloseMenu();
        naming_ = true;
        naming_to_ = to;
        naming_from_ = from;
        naming_rename_ = rename;
        naming_base_ = rename || from != to ? plugin_.SavedSlot(to) : pick_source_base_;
        name_text_ = rename ? plugin_.Name(from) : pick_sound_.name;
        if (name_text_.empty()) {
            name_text_ = DefaultName(to);
        }
        name_at_.SelectAll(name_text_);
        TakeKeyboard();
        Redraw();
    }

    static std::wstring DefaultName(int place) {
        wchar_t name[32];
        WideFormat(name, 32, L"User %d", UserIndex(place) + 1);
        return name;
    }

    /// Return keeps the name - the patch is saved, or renamed -, Escape leaves everything as it was.
    void EndNaming(bool keep) {
        if (!naming_) {
            return;
        }
        naming_ = false;
        if (keep) {
            std::wstring name = TidyName(name_text_);
            if (name.empty()) {
                name = DefaultName(naming_to_);
            }
            const bool written = naming_rename_ ? plugin_.RenameInWindow(naming_to_, name, &naming_base_)
                : plugin_.SaveInWindow(naming_from_, naming_to_, name, &naming_base_, &pick_sound_);
            if (!written) {
                CannotWrite(naming_to_);
            } else {
                BankWritten();
                if (!naming_rename_) {
                    Choose(naming_to_);
                    CommitAction();
                }
            }
        }
        GiveKeyboard();
        Title(plugin_.shown_place());
        Look();
        Redraw();
    }

    /// A key while a name is typed, as VST3 numbers it, or a letter. Everything is the name's meanwhile.
    void NamingKey(int code, wchar_t letter, bool shift) {
        if (code == kKeyReturn || code == kKeyEnter) {
            EndNaming(true);
        } else if (code == kKeyEscape) {
            EndNaming(false);
        } else if (EditText(name_text_, name_at_, kNameRoom - 1, code, letter, shift) != TextEdit::Ignored) {
            Redraw();
        }
    }

    void CannotWrite(int place) {
        const auto result = plugin_.bank_result();
        if (plugin_.bank_path().empty()) {
            notice_ = L"Bank unavailable. Check access and reopen.";
        } else switch (result) {
            case BankResult::Busy: notice_ = L"Bank busy. Retry the save."; break;
            case BankResult::Conflict: {
                wchar_t slot[16];
                CountOf(place, slot, 16);
                notice_ = std::wstring(slot) + L" changed. Use Save As for a copy.";
                break;
            }
            case BankResult::Missing: notice_ = L"Bank missing. Check the .bak copy."; break;
            case BankResult::Unreadable: notice_ = L"Cannot read bank. Check access."; break;
            case BankResult::Unsupported: notice_ = L"Bank damaged or unsupported. Check .bak."; break;
            case BankResult::BackupFailed: notice_ = L"Not saved: cannot create bank backup."; break;
            default: notice_ = L"Bank not saved. Check access and retry."; break;
        }
        notice_ticks_ = 125;
        notice_from_bank_ = true;
        Redraw();
    }

    /// The bank written: a notice that it could not be is stale now and goes (LM-01) - another kind stays its time.
    void BankWritten() {
        if (notice_from_bank_ && notice_ticks_ > 0) {
            notice_ticks_ = 0;
            Redraw();
        }
        notice_from_bank_ = false;
    }

    /// How far a key moves the mark: rows, or 0 for a key the list does not use.
    static int StepOfKey(int code) {
        switch (code) {
            case kKeyUp:       return -1;
            case kKeyDown:     return 1;
            case kKeyPageUp:   return -kRowsShown;
            case kKeyPageDown: return kRowsShown;
            case kKeyHome:     return -kPlaces;
            case kKeyEnd:      return kPlaces;
            default:           return 0;
        }
    }

    bool Key(int code) {
        const int step = StepOfKey(code);
        if (step == 0 || !host_.Shown() || naming_) {
            return false;
        }
        if (list_open_) {
            const auto& lib = state_.library;
            if (picking_ || !lib.count) return true;
            int row = lib.Index(plugin_.shown_place());
            if (row < 0) row = step > 0 ? -1 : lib.count;
            Choose(lib.places[Within(row + step, 0, lib.count - 1)]);
        } else {
            Choose(plugin_.shown_place() + step);
        }
        CommitAction();
        return true;
    }

    /// LEVEL a number of steps up (or down) from where it is, as one gesture: the wheel over the bar.
    void LevelBy(int steps) {
        const int step = Within(plugin_.shown_level() + steps, 0, kLevelSteps - 1);
        if (step != plugin_.shown_level()) {
            plugin_.LevelInWindow(step, true, true);
        }
        Tick();
        Redraw();
    }

    /// The wheel, in the units Windows counts it in - 120 a notch, finer for some mice and pads - at a point of the
    /// window. True: it was used there.
    void CommitAction() {
        if (drag_ == Drag::None && !running_) {
            plugin_.EndStep();
            if (edit_revision_ != plugin_.EditRevision()) {
                edit_revision_ = plugin_.EditRevision();
                Redraw();
            }
        }
    }
    bool Wheel(int x, int y, int amount, bool shift) override {
        StopSweep();
        const bool used = Turn(x, y, amount, shift);
        CommitAction();
        return used;
    }
    bool Turn(int x, int y, int amount, bool shift) {
        HideTip();
        if (Numeric()) return true;
        if (menu_.open) {
            const int index = Inside(menu_.box, x, y) ? MenuItemAt(y) : -1;
            if (!MotionRow(index)) {
                return false;
            }
            if (!plugin_.flow().Enabled() || drag_ == Drag::Motion) {
                return true;
            }
            if (menu_.wheel_row != index) {
                menu_.wheel_row = index;
                menu_.wheel_delta = 0;
            }
            menu_.wheel_delta += amount;
            const int ticks = menu_.wheel_delta / WHEEL_DELTA;
            menu_.wheel_delta -= ticks * WHEEL_DELTA;
            SetMotionValue(index, plugin_.motion().Value(SettingAt(index)) + ticks * (shift ? 1 : 5));
            return true;
        }
        const Hit hit = HitAt(x, y);
        if (OfList(hit.spot)) {
            wheel_kept_ += amount * kWheelRows;
            const int rows = wheel_kept_ / WHEEL_DELTA;
            wheel_kept_ -= rows * WHEEL_DELTA;
            ScrollTo(top_row_ - rows);
            return true;
        }
        if (list_open_) {                           // the list open: nothing beside it turns
            return false;
        }
        if (notes_open_) {                          // the notes' list open: nothing turns
            return false;
        }
        const bool turnable = hit.spot == Spot::Level || hit.spot == Spot::Cell || hit.spot == Spot::Whole || hit.spot == Spot::ControlBar
            || hit.spot == Spot::ControlLeast || hit.spot == Spot::ControlMost || hit.spot == Spot::Tempo || hit.spot == Spot::Expression;
        if (!turnable) {
            return false;
        }
        value_wheel_kept_ += amount;
        const int notches = value_wheel_kept_ / WHEEL_DELTA;
        value_wheel_kept_ -= notches * WHEEL_DELTA;
        if (notches == 0) {
            return true;
        }
        const int note = hit.spot == Spot::Cell ? NoteAt(hit.band, hit.field) : 0;
        if (hit.spot == Spot::Level) {
            LevelBy(notches);
        } else if (hit.spot == Spot::Tempo) {
            if (!plugin_.sync_host()) {
                plugin_.TempoInWindow(state_.seen.tempo.bpm + static_cast<float>(notches) * (shift ? 0.1f : 1.0f));
                Look();
            }
        } else if (note != 0) {                     // a note: the next longer or shorter
            const int moved = NoteStep(note, notches);
            if (moved != note) {
                plugin_.NoteInWindow(hit.band, hit.field, moved);
                Look();
            }
        } else if (hit.spot == Spot::Cell || hit.spot == Spot::Whole) {
            const float now = ValueOf(state_.seen.patch, hit.band, hit.field);
            float value = now;
            if (IsChoice(hit.field)) {
                value = ChoiceFrom(hit.band, hit.field, now, notches);
            } else {
                const int coarse = hit.field == Field::Time ? 10 : (hit.field == Field::Tap ? 4 : (hit.field == Field::PatchLevel ? 1 : 5));
                value = RelativeStep(hit.field, now, notches * (shift ? 1 : coarse), Longest(hit.band));
            }
            if (value != now) {
                plugin_.EditInWindow(hit.band, hit.field, value, true, true);
                Look();
            }
        } else if (hit.spot == Spot::ControlBar) {
            const float position = WithinF(plugin_.shown_position(hit.control) + notches * (shift ? 0.001f : 0.01f), 0.0f, 1.0f);
            plugin_.ControlInWindow(hit.control, position, true, true);
            Redraw();
        } else if (hit.spot == Spot::Expression) {
            const float position = WithinF(plugin_.shown_expression() + notches * (shift ? 0.001f : 0.01f), 0.0f, 1.0f);
            plugin_.ExpressionInWindow(position, true, true);
            Look();
            Redraw();
        } else {
            MoveEnd(hit.control, hit.spot == Spot::ControlLeast, notches);
        }
        return true;
    }

    // Keyboard edits stay local until Enter, Tab or an explicit click elsewhere.
    struct NumberEntry {
        Hit hit;
        int place = -1;
        bool side_b = false, dirty = false;
        TextCaret at;
        float low = 0, high = 10;
        bool db = false, pan = false, filter = false, notes = false;
        std::wstring unit, text, hint, error;
    } number_;
    bool Numeric() const { return number_.place >= 0; }
    static bool HasNumber(const Hit& h) {
        return ((h.spot == Spot::Cell || h.spot == Spot::Whole) && !IsChoice(h.field)) || h.spot == Spot::Level ||
               h.spot == Spot::Tempo || h.spot == Spot::ControlBar || h.spot == Spot::ControlLeast || h.spot == Spot::ControlMost;
    }
    static std::wstring Decimal(float value) {
        wchar_t text[48];
        WideFormat(text, 48, L"%.4f", static_cast<double>(value));
        std::wstring result = text;
        while (!result.empty() && result.back() == L'0') result.pop_back();
        if (!result.empty() && (result.back() == L'.' || result.back() == L',')) result.pop_back();
        return result;
    }
    bool Blocked(const Hit& h) const {
        return (h.spot == Spot::Tempo && plugin_.sync_host()) ||
               (h.spot == Spot::Whole && h.field == Field::DirectLevel && (plugin_.Locks() & MixHold::Send)) ||
               ((h.spot == Spot::ControlLeast || h.spot == Spot::ControlMost) &&
                (IsMacro(plugin_.assignment(h.control)) || plugin_.assignment(h.control).target == ud::ControlTarget::Off));
    }
    void BeginNumber(Hit h) {
        if (!HasNumber(h) || drag_ != Drag::None || Numeric()) return;
        HideTip();
        if (Blocked(h)) {
            notice_ = h.spot == Spot::Tempo ? L"Turn off Host sync to edit BPM." : h.spot == Spot::Whole ?
                L"Send mode keeps Direct at zero." : L"Assign a control before editing its limits.";
            notice_ticks_ = 60;
            notice_from_bank_ = false;
            Redraw();
            return;
        }
        Look();
        auto& n = number_;
        n = NumberEntry{};
        n.hit = h;
        input_box_ = ValueBox(h);
        n.place = plugin_.shown_place();
        n.side_b = plugin_.SideB();
        float current = 0;
        if (h.spot == Spot::Level) {
            n.db = true;
            current = DbOfLevelStep(plugin_.shown_level());
        } else if (h.spot == Spot::Tempo) {
            n.unit = L"BPM";
            n.low = kTempoLeast;
            n.high = kTempoMost;
            current = state_.seen.tempo.bpm;
        } else if (h.control >= 0) {
            const auto& map = plugin_.assignment(h.control);
            const auto target = FieldOf(map.target);
            const bool assigned = !IsMacro(map) && map.target != ud::ControlTarget::Off;
            if (assigned) {
                n.pan = target == Field::Pan || target == Field::DirectPan;
                if (target == Field::Time || target == Field::Tap) n.unit = L"%";
                if (h.spot == Spot::ControlBar) {
                    n.low = std::fmin(map.minimum, map.maximum);
                    n.high = std::fmax(map.minimum, map.maximum);
                    current = ud::ControlValue(map, plugin_.shown_position(h.control));
                } else {
                    FullRange(target, n.low, n.high);
                    current = h.spot == Spot::ControlLeast ? map.minimum : map.maximum;
                }
            } else {
                current = 100 * plugin_.shown_position(h.control);
                n.high = 100;
                n.unit = L"%";
            }
        } else {
            const Field f = h.field;
            if (h.spot == Spot::Cell) {
                state_.selected_band = h.band;
            }
            current = ValueOf(state_.seen.patch, h.band, f);
            n.pan = f == Field::Pan || f == Field::DirectPan;
            n.filter = f == Field::LowCut || f == Field::HighCut;
            n.db = f == Field::PatchLevel;
            n.notes = CanBeNote(f);
            if (n.pan) n.low = -10;
            if (f == Field::Time) {
                n.low = ud::scale::kMinTimeMs;
                n.high = Longest(h.band);
                n.unit = L"ms";
            } else if (f == Field::Tap) {
                n.high = 100;
                n.unit = L"%";
            }
            const int control = plugin_.ControlOf(state_.seen.patch, h.band, f);
            if (control >= 0 && f != Field::Time && !(plugin_.Locks() & MixHold::Bit(f))) {
                const auto& map = plugin_.assignment(control);
                n.low = std::fmin(map.minimum, map.maximum);
                n.high = std::fmax(map.minimum, map.maximum);
                current = ud::ControlValue(map, plugin_.shown_position(control));
            }
            if (n.notes && NoteAt(h.band, f)) n.text = kNotes[NoteAt(h.band, f) - 1].name;
        }
        if (n.db) {
            n.unit = L"dB";
            n.low = ud::kLevelLowestDb;
            n.high = ud::kLevelHighestDb;
        }
        if (n.text.empty()) n.text = Decimal(current);
        n.at.SelectAll(n.text);
        n.hint = Decimal(n.low) + L"  to  " + Decimal(n.high) + L" " + n.unit;
        if (n.db) n.hint += L"    /    0.5 dB steps";
        if (n.pan) n.hint += L"    /    L3.5, C, R3.5";
        if (n.filter) n.hint += L"    /    0 = Off";
        if (n.notes) n.hint += L"    /    1/8, 1/8T, 1/8D";
        TakeKeyboard();
        Redraw();
    }
    void CancelNumber() {
        if (!Numeric()) return;
        number_ = NumberEntry{};
        GiveKeyboard();
        Redraw();
    }
    // Locale-independent decimal syntax. Consume the complete string, never a numeric prefix.
    static bool ParseNumber(const NumberEntry& n, float& value, int& note) {
        auto s = PresetLibrary::Lower(TidyName(n.text));
        if (s.empty()) return false;
        if (n.pan && s == L"c") { value = 0; return true; }
        if (n.filter && s == L"off") { value = 0; return true; }
        if (n.notes && (s.find(L'/') != std::wstring::npos || s == L"1 trip" || s == L"1 dot" || s == L"1t" || s == L"1d")) {
            if (s.back() == L'd') s.replace(s.size() - 1, 1, L" dot");
            else if (s.back() == L't' && s.find(L"dot") == std::wstring::npos) s.replace(s.size() - 1, 1, L" trip");
            else if (s.back() == L'.') s.replace(s.size() - 1, 1, L" dot");
            for (int i = 0; i < kNoteCount; ++i) {
                if (s == PresetLibrary::Lower(kNotes[i].name)) {
                    note = i + 1;
                    return true;
                }
            }
            return false;
        }
        const auto unit = PresetLibrary::Lower(n.unit);
        if (!unit.empty() && s.size() >= unit.size() && s.compare(s.size() - unit.size(), unit.size(), unit) == 0) {
            s = TidyName(s.substr(0, s.size() - unit.size()));
        }
        if (s.empty()) return false;
        const bool left = n.pan && s[0] == L'l', right = n.pan && s[0] == L'r';
        const bool negative = left || s[0] == L'-';
        const std::size_t start = negative || right || s[0] == L'+' ? 1 : 0;
        int digits = 0;
        bool dot = false;
        double num = 0, divisor = 1;
        for (std::size_t i = start; i < s.size(); ++i) {
            if ((s[i] == L'.' || s[i] == L',') && !dot) {
                dot = true;
                continue;
            }
            if (s[i] < L'0' || s[i] > L'9') return false;
            ++digits;
            num = num * 10 + (s[i] - L'0');
            if (dot) divisor *= 10;
        }
        value = static_cast<float>((negative ? -num : num) / divisor);
        return digits > 0 && std::isfinite(value);
    }
    void AcceptNumber() {
        auto& n = number_;
        const auto h = n.hit;
        if (!n.error.empty()) return;  // rejected and not edited since: nothing new to accept
        if (plugin_.shown_place() != n.place || plugin_.SideB() != n.side_b || Blocked(h) || !n.dirty) {
            CancelNumber();
            return;
        }
        float v = 0;
        int note = 0;
        if (!ParseNumber(n, v, note)) n.error = L"Invalid entry. Use a decimal point or comma.";
        else if (note) {
            const double duration = NoteMs(note, state_.seen.bpm);
            const float limit = h.field == Field::Time ? Longest(h.band) : state_.seen.patch.band[ud::GroupHead(state_.seen.patch, h.band)].time_ms;
            if (h.field != Field::Speed && duration > limit + 0.05) n.error = L"Note exceeds the available delay time.";
        } else if (v < n.low || v > n.high) n.error = L"Range: " + n.hint;
        else if (n.db && std::fabs(ud::LevelInRange(v) - v) > 0.00001f) n.error = L"Use 0.5 dB steps, e.g. -3.5 dB.";
        else if (n.filter && v > 0 && v < 0.1f) n.error = L"Use 0 for Off, or a value from 0.1 to 10.";
        if (!n.error.empty()) {
            n.at.SelectAll(n.text);
            Redraw();
            return;
        }
        if (h.spot == Spot::Level) plugin_.LevelInWindow(LevelStepOfDb(v), true, true);
        else if (h.spot == Spot::Tempo) plugin_.TempoInWindow(v);
        else if (h.control >= 0) {
            const auto& map = plugin_.assignment(h.control);
            if (h.spot == Spot::ControlBar) {
                const float position = IsMacro(map) || map.target == ud::ControlTarget::Off ? v / 100 : PositionOf(map, v);
                plugin_.ControlInWindow(h.control, position, true, true);
            } else plugin_.RangeInWindow(h.control, h.spot == Spot::ControlLeast ? v : map.minimum,
                                          h.spot == Spot::ControlMost ? v : map.maximum);
        } else {
            if (n.notes && (note || NoteAt(h.band, h.field))) plugin_.NoteInWindow(h.band, h.field, note);
            if (!note) plugin_.EditInWindow(h.band, h.field, v, true, true);
        }
        CancelNumber();
        CommitAction();
        Tick();
    }
    void NumberKey(int code, wchar_t letter, bool shift) {
        if (code == kKeyReturn || code == kKeyEnter) { AcceptNumber(); return; }
        if (code == kKeyEscape) { CancelNumber(); return; }
        auto& n = number_;
        const TextEdit edit = EditText(n.text, n.at, 20, code, letter, shift);
        if (edit == TextEdit::Ignored) return;
        if (edit == TextEdit::Changed) {
            n.dirty = true;
            n.error.clear();
        }
        Redraw();
    }
    // The same value rectangle is used for hit testing, hover and the editor.
    // Keep it separate from the track: the latter is a direct, absolute seek.
    RECT ValueBox(const Hit& hit) const {
        const auto centred = [this](RECT cell, int width) {
            if (cell.right - cell.left > Px(width)) {
                cell.left = (cell.left + cell.right - Px(width)) / 2;
                cell.right = cell.left + Px(width);
            }
            return cell;
        };
        const Field f = hit.field;
        if (hit.spot == Spot::Cell) {
            const auto r = FieldRect(hit.band, f);
            if (r.right <= r.left) return {};
            if (Vintage) return centred({r.left, Px(460), r.right, Px(493)}, 112);
            if (Modern) {
                if (Fader(f)) return {r.right - Px(72), r.top + Px(2), r.right - Px(6), r.top + Px(28)};
                const int top = f == Field::Speed || f == Field::Depth ? 21 : 25;
                return {r.left + Px(6), r.top + Px(top), r.right - Px(6), r.bottom - Px(Slider(f) ? 32 : 3)};
            }
            if (Mini(f)) return {r.left + Px(51), r.top + 1, r.right - Px(Matrix ? 10 : 8), r.bottom - 1};
            return centred({r.left + 1, r.top + 1, r.right - 1, r.bottom - 1}, 74);
        }
        if (hit.spot == Spot::Level) {
            if (Vintage) return Box(662, 648, 762, 677);
            return Wide ? Box(800, 26, 886, 46) : Box(405, 14, 468, 36);
        }
        if (hit.spot == Spot::Tempo || hit.spot == Spot::Whole) {
            const bool tempo = hit.spot == Spot::Tempo;
            const RECT r = tempo ? TempoCell() : WholeCell(static_cast<int>(f) - static_cast<int>(Field::EffectLevel));
            if (Vintage) return tempo ? Box(644, 123, 766, 159) : centred({r.left, Px(648), r.right, Px(677)}, 100);
            if (FullFooter) return {r.left + Px(4), Px(628), r.right - Px(6), Px(664)};
            if (Wide) return {r.right - Px(tempo ? 102 : 78), r.top + Px(5), r.right - Px(5), r.bottom - Px(5)};
            return r;
        }
        if (hit.spot == Spot::ControlBar) return !hit.routed ? MacroNumber(hit.control) : centred(ControlPart(hit.control, 4), Wide ? 47 : 34);
        if (hit.spot == Spot::ControlLeast || hit.spot == Spot::ControlMost) {
            return ControlPart(hit.control, hit.spot == Spot::ControlLeast ? 2 : 3);
        }
        return {};
    }
    bool OnNumber(const Hit& h, int x, int y) const {
        return HasNumber(h) && !Blocked(h) && Inside(ValueBox(h), x, y);
    }
    void AdvanceNumber(bool reverse) {
        const Hit from = number_.hit;
        AcceptNumber();
        if (Numeric()) return; // The current value is invalid; retain focus and selection.
        Hit order[kGridRows * ud::kBands + kWholeFieldCount + 2 + kControls * 3]{};
        int count = 0, current = -1;
        const auto add = [&](Hit h) {
            if (!HasNumber(h) || Blocked(h)) return;
            const RECT box = ValueBox(h);
            if (box.left >= box.right || box.top >= box.bottom) return;
            if (h.spot == from.spot && h.band == from.band && h.control == from.control && h.field == from.field) current = count;
            order[count++] = h;
        };
        if (from.control >= 0) {
            for (int i = 0; i < kControls; ++i) {
                if (!from.routed) {
                    if (plugin_.assignment(i).target != ud::ControlTarget::Off) add({Spot::ControlBar, 0, Field::On, i});
                    continue;
                }
                for (Spot s : {Spot::ControlLeast, Spot::ControlMost, Spot::ControlBar}) {
                    Hit row{s, 0, Field::On, i};
                    row.routed = true;
                    add(row);
                }
            }
        } else {
            if (Modern) {
                for (Field f : {Field::Time, Field::Tap, Field::Feedback, Field::Level, Field::Pan,
                                Field::LowCut, Field::HighCut, Field::Speed, Field::Depth}) {
                    add({Spot::Cell, state_.selected_band, f});
                }
            } else if (Vintage) {
                for (int i = 0; i < (page_ ? 3 : 6); ++i) add({Spot::Cell, state_.selected_band, page_ ? kEditFields[i] : kPlayFields[i]});
            } else {
                for (int row = 0; row < kGridRows; ++row) {
                    for (int band = 0; band < ud::kBands; ++band) add({Spot::Cell, band, kRows[row]});
                }
            }
            for (Field f : kWholeFields) add({Spot::Whole, 0, f});
            add({Spot::Tempo});
            add({Spot::Level});
        }
        if (current >= 0) BeginNumber(order[(current + (reverse ? count - 1 : 1)) % count]);
    }
    void PaintNumber() {
        if (!Numeric()) {
            if (drag_ == Drag::None && !menu_.open && !list_open_ && !notes_open_ && !naming_ &&
                OnNumber(hover_, mouse_x_, mouse_y_)) VFrame(ValueBox(hover_), BarInkColour(), Wide ? 3.0f : 0.0f);
            return;
        }
        const auto& n = number_;
        RECT input = ValueBox(n.hit);
        const int cx = (input.left + input.right) / 2;
        const int height = input.bottom - input.top;
        const auto ink = n.error.empty() ? TempoInkColour() : Colours().error_ink;
        const V::Face face = height >= Px(32) ? V::UiValue : height >= Px(23) ? V::UiName : V::UiCell;
        const int text_width = graphics_.Measure(n.text.c_str(), face);
        if (text_width + Px(14) > input.right - input.left) {
            const int width = text_width + Px(14);
            input.left = Within(cx - width / 2, Px(2), Px(kViewWidth - 2) - width);
            input.right = input.left + width;
        }
        input_box_ = input;
        const float radius = Wide ? 4.0f : 0.0f;
        VFill(input, ListPaperColour(), radius);
        VFrame(input, ink, radius);
        const int x = (input.left + input.right - text_width) / 2;
        number_layout_ = PaintTyped(n.text, n.at, face, input, x, RECT{input.left, input.top + Px(4), input.right, input.bottom - Px(4)},
                                    InkColour(), InkColour(), ChosenPaperColour(), ink, Px(2), true);
        if (!n.error.empty()) {
            const int w = graphics_.Measure(n.error.c_str(), V::UiSmall) + Px(20), h = Px(Wide ? 28 : 24);
            const int left = Within(cx - w / 2, Px(4), Px(kViewWidth - 4) - w);
            const int top = input.top > h + Px(6) ? input.top - h - Px(3) : input.bottom + Px(3);
            const RECT message{left, top, left + w, top + h};
            graphics_.Shadow(message, kPopupRadius, 0.8f);
            VFill(message, MenuPaperColour(), kPopupRadius);
            VFrame(message, ink, kPopupRadius);
            VText(n.error.c_str(), message, ink, V::UiSmall, V::Centre);
        }
    }

    bool Typing() const { return Numeric() || searching_ || naming_; }
    void EditKey(int code, wchar_t letter, bool reverse = false) {
        if (Numeric() && (code == kKeyTab || letter == L'\t')) AdvanceNumber(reverse);
        else if (Numeric()) NumberKey(code, letter, reverse);
        else if (searching_) QueryKey(code, letter, reverse);
        else if (naming_) NamingKey(code, letter, reverse);
    }
    bool Find() {
        if (picking_ || naming_ || Numeric() || drag_ != Drag::None || menu_.open || notes_open_) return false;
        if (panel_open_) ShowPanel(false);
        if (!list_open_) OpenList(true);
        SearchFocus(true);
        query_at_.SelectAll(state_.library.query);
        Redraw();
        return true;
    }
    bool TextShortcut(wchar_t key) {
        if ((key == L'f' || key == L'F' || key == 6) && Find()) return true;
        if ((key == L'a' || key == L'A' || key == 1) && Typing()) {
            if (Numeric()) number_.at.SelectAll(number_.text);
            if (searching_) query_at_.SelectAll(state_.library.query);
            if (naming_) name_at_.SelectAll(name_text_);
            Redraw();
            return true;
        }
        return false;
    }

    // ---- editing --------------------------------------------------------------------------------------------------------

    /// The longest DELAY TIME of the group a band is in.
    float Longest(int band) const { return LongestTimeMs(state_.seen.patch, ud::GroupHead(state_.seen.patch, band)); }
    /// How many times the note of a band's TIME - its group's head's - is halved to fit at the tempo of now (3.5); 0 where
    /// Delay Time has moved it: the note shown is then the one that plays, whole.
    int TimeHalvings(int band) const {
        return NoteShownAt(band, Field::Time) != NoteAt(band, Field::Time) ? 0
            : HalvingsOf(state_.seen.patch, state_.seen.tempo, state_.seen.bpm, ud::GroupHead(state_.seen.patch, band));
    }

    /// The note a value of the grid is - of the band that owns it (TIME: its group's head) -, 0: a number.
    int NoteAt(int band, Field field) const {
        return CanBeNote(field) ? NoteOf(state_.seen.tempo, OwnerOf(state_.seen.patch, band, field), field) : 0;
    }

    /// The note a value of the grid shows: NoteAt - for TIME the one the loop plays, where Delay Time has stepped it (0: a
    /// length no note of the list has: shown in milliseconds).
    int NoteShownAt(int band, Field field) const {
        return field == Field::Time && NoteAt(band, field) != 0 ? state_.seen.heard_note[ud::GroupHead(state_.seen.patch, band)] : NoteAt(band, field);
    }

    /// The notes' list for a value, over the graph.
    void OpenNotes(int band, Field field) {
        notes_open_ = true;
        notes_band_ = OwnerOf(state_.seen.patch, band, field);
        notes_field_ = field;
        hover_ = Hit{};
        CloseMenu();
        Redraw();
    }

    void CloseNotes() {
        HideTip();
        if (notes_open_) {
            notes_open_ = false;
            Redraw();
        }
    }

    /// A choice `steps` along its list from `from`.
    float ChoiceFrom(int band, Field field, float from, int steps) const {
        int values[ud::kBands + 2] = {};
        const int count = ChoicesOf(state_.seen.patch, band, field, values);
        int at = 0;
        for (int index = 0; index < count; ++index) {
            at = values[index] == Whole(from) ? index : at;
        }
        return count > 0 ? static_cast<float>(values[Within(at + steps, 0, count - 1)]) : from;
    }

    /// One end of a control moved by notches of its parameter's grid.
    void MoveEnd(int control, bool least, int notches) {
        const ud::ControlSetting& setting = plugin_.assignment(control);
        if (IsMacro(setting) || setting.target == ud::ControlTarget::Off) {
            return;
        }
        const Field field = FieldOf(setting.target);
        const float now = least ? setting.minimum : setting.maximum;
        const float moved = field == Field::Time ? WithinF(static_cast<float>(Whole(now) + notches), 0.0f, 100.0f)
                                                 : Stepped(field, now, notches);
        plugin_.RangeInWindow(control, least ? moved : setting.minimum, least ? setting.maximum : moved);
        Redraw();
    }

    /// A value of the grid where a drag has taken it: the signed travel along the gesture.
    float DraggedValue(int movement, bool fineTime) const {
        if (IsChoice(drag_field_)) {
            return ChoiceFrom(drag_band_, drag_field_, drag_start_value_, movement / Px(12));
        }
        if (drag_field_ == Field::Time && !fineTime) {
            // An octave for 80 pixels, on the display's grid.
            const double ms = drag_start_value_ * std::pow(2.0, movement / static_cast<double>(Px(80)));
            return WithinF(OnTimeGrid(static_cast<float>(ms)), ud::scale::kMinTimeMs, Longest(drag_band_));
        }
        const int normal = drag_field_ == Field::Tap ? 1 : drag_field_ == Field::PatchLevel ? 5 : 2;
        const int per_step = Px(fineTime ? 8 : normal);
        return RelativeStep(drag_field_, drag_start_value_, movement / (per_step > 0 ? per_step : 1), Longest(drag_band_));
    }

    void ChangeView(UiMode mode) {
        CloseMenu();
        if (!host_.SwitchView(mode)) {
            notice_ = L"The host did not accept this window size.";
            notice_ticks_ = 75;
            notice_from_bank_ = false;
            Redraw();
        }
    }

    static double EditorSeconds() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    static double Fraction(double turns) { return turns - std::floor(turns); }

    // The engine drives the trace. When a DAW sleeps the audio graph, continue previewing the
    // same rates in wall time, including note divisions, sync leaders and their phase offsets.
    void AdvancePedal(bool place_changed) {
        const double now = EditorSeconds();
        const double elapsed = now - clock_time_;
        clock_time_ = now;
        const auto& seen = state_.seen;
        const auto& snapshot = seen.timing;
        const bool fresh = timing_serial_ != snapshot.serial;
        timing_serial_ = snapshot.serial;
        const int focus = state_.selected_band;
        const double old_phase = turns_[focus];
        if (fresh && seen.playing) {
            for (int i = 0; i < ud::kBands; ++i) {
                turns_[i] = snapshot.turns[i];
            }
        } else {
            for (int i = 0; i < ud::kBands; ++i) {
                const float note = RateOf(seen.tempo, i, seen.bpm);
                const double hz = note > 0 ? note : ud::scale::SpeedToHz(seen.patch.band[i].speed);
                turns_[i] = Fraction(turns_[i] + hz * elapsed);
            }
            for (int i = 0; i < ud::kBands; ++i) {
                const int root = ud::Engine::SyncRoot(seen.patch, i);
                if (root >= 0) {
                    turns_[i] = Fraction(turns_[root] + ud::scale::SpeedToTurns(seen.patch.band[i].speed));
                }
            }
        }
        if (place_changed || plugin_.sync_host()) {
            last_beat_ = 0;
        }
        // PPQ is in quarter notes. Taking its fractional part on every new block also handles
        // negative preroll, seeks and loop wraps. With no position, integrate BPM without quantising.
        const double period = 60.0 / seen.bpm;
        if (fresh && seen.host_tempo && snapshot.rolling) {
            beat_fraction_ = Fraction(snapshot.song_beat);
        } else {
            beat_fraction_ = Fraction(beat_fraction_ + elapsed / period);
        }
        const double width = std::fmin(0.180, period * 0.46);
        const double fade = std::fmax(0.0, 1.0 - beat_fraction_ * period / width);
        const int light = Whole(255 * std::fmin(1.0, 1.35 * fade * fade));
        const bool led_changed = light != tempo_light_;
        tempo_light_ = light;
        if (host_.Shown()) {
            if (old_phase != turns_[focus] && seen.patch.band[focus].depth > 0) {
                const RECT area = ScopeBox();
                host_.Invalidate(&area);
            }
            if (led_changed) {
                const RECT area = LampBox();
                host_.Invalidate(&area);
            }
        }
    }

    // Both single clicks and WM_LBUTTONDBLCLK count as beats. No audio-thread clock or timers.
    void TapBeat() {
        if (plugin_.sync_host()) {
            return;
        }
        const double seconds = EditorSeconds();
        const double elapsed = seconds - last_beat_;
        if (last_beat_ > 0.0 && elapsed >= 60.0 / kTempoMost && elapsed <= 60.0 / kTempoLeast) {
            plugin_.TempoInWindow(static_cast<float>(std::round(600.0 / elapsed) / 10.0));
        }
        last_beat_ = seconds;
        clock_time_ = seconds;
        beat_fraction_ = 0;
        tempo_light_ = 255;
        Look();
    }

    void MouseDown(int x, int y, bool twice, bool shift, bool control) {
        StopSweep();
        HideTip();
        if (Numeric()) {
            if (Inside(input_box_, x, y)) {
                if (!twice) {
                    PlaceTypedCaret(number_.text, number_.at, number_layout_, x, shift);
                    return;
                }
                CancelNumber(); // Let the original double-click reset or open the note chooser.
            } else {
                AcceptNumber();
                if (Numeric()) return;
            }
        }
        if (about_open_ && OverSupport(x, y)) {
            host_.OpenLink(kSupportLink);
            return;
        }
        if (about_open_ || (twice && about_closed_click_)) {
            about_closed_click_ = about_open_;
            about_open_ = false;
            Redraw();
            return;
        }
        about_closed_click_ = false;
        // WM_LBUTTONDBLCLK follows the first down which has already opened the menu.
        if (twice && Inside(ViewButton(), x, y) && !naming_ && drag_ == Drag::None) {
            ChangeView(plugin_.previous_mode());
            return;
        }
        if (naming_) {                              // a click beside the name keeps it, as Return does
            if (!Inside(NameBox(), x, y)) {
                EndNaming(true);
            } else if (twice) {
                name_at_.SelectAll(name_text_);
                Redraw();
            } else {
                PlaceTypedCaret(name_text_, name_at_, name_layout_, x, shift);
            }
            return;
        }
        if (menu_.open) {
            const Hit hit = HitAt(x, y);
            if (hit.spot == Spot::Menu) {
                const int item = MenuItemAt(y);
                if (MotionRow(item)) {
                    StartMotion(item, x, y, twice, shift);
                    return;
                }
                if (item >= 0 && menu_.items[item].enabled) {
                    const Item chosen = menu_.items[item];
                    CloseMenu();
                    Act(chosen);
                    return;
                }
                return;
            }
            CloseMenu();
            return;
        }
        if (searching_ && list_open_ && !picking_ && Inside(FilterBox(Search), x, y)) {
            if (twice) {
                query_at_.SelectAll(state_.library.query);
                Redraw();
            } else {
                PlaceTypedCaret(state_.library.query, query_at_, query_layout_, x, shift);
            }
            return;
        }
        const Hit hit = HitAt(x, y);
        if (list_open_ && !OfList(hit.spot)) {
            if (!(twice && hit.spot == Spot::Name)) {     // the second click of a double click on the name: it stays open
                OpenList(false);                    // beside the open list: it closes, and nothing else
            }
            return;
        }
        if (notes_open_) {                          // a note chosen, or a click beside the list: it closes
            if (hit.spot == Spot::Note) {
                plugin_.NoteInWindow(notes_band_, notes_field_, hit.note);
                CloseNotes();
                Look();
            } else if (hit.spot != Spot::Notes) {
                CloseNotes();
            }
            return;
        }
        if (control && HasNumber(hit)) {
            BeginNumber(hit);
            return;
        }
        if (searching_ && hit.spot != Spot::Browser && hit.spot != Spot::Star) SearchFocus(false);
        StartTravel(x, y);
        fine_time_ = shift;
        pressed_number_ = !twice && OnNumber(hit, x, y) ? hit : Hit{};
        // The second click of a double click whose first click chose a Connect source
        // must not also switch that source tap off.
        const bool after_wiring = twice && wired_click_;
        wired_click_ = false;
        if (Modern && wiring_ && hit.spot != Spot::Wire) {
            wiring_ = false;
            wired_click_ = true;
            Redraw();
            if (hit.spot == Spot::Node || hit.spot == Spot::Pick || hit.spot == Spot::In) {
                const int destination = state_.selected_band;
                const int source = hit.spot == Spot::In ? -1 : hit.band;
                const auto& patch = state_.seen.patch;
                if (source < 0 || ud::GroupHead(patch, source) != ud::GroupHead(patch, destination)) {
                    plugin_.EditInWindow(destination, Field::Connect, static_cast<float>(source + 1), true, true);
                    Look();
                }
                return;
            }
        }
        if (after_wiring) {
            return;
        }
        switch (hit.spot) {
            case Spot::Active:
                if (!twice) {
                    plugin_.BypassInWindow(!plugin_.shown_bypass());
                    Look();
                }
                return;
            case Spot::TapTempo:
                TapBeat();
                return;
            case Spot::Wire:
                if (!twice) {
                    wiring_ = !wiring_;
                    Redraw();
                }
                return;
            case Spot::Fit:
                if (!twice) {
                    fit_short_ = !fit_short_;
                    Redraw();
                }
                return;
            case Spot::Pick:
                // Modern and Vintage tap keys: a click selects, a double click switches the tap
                // on or off, like the numbered headers of Matrix and both Experts.
                state_.selected_band = hit.band;
                if (twice) {
                    plugin_.EditInWindow(hit.band, Field::On, state_.seen.patch.band[hit.band].on ? 0.0f : 1.0f, true, true);
                }
                Look();
                return;
            case Spot::Page:
                page_ = hit.action;
                Redraw();
                return;
            case Spot::Previous:
            case Spot::Next: {                      // the patch before or after - none before the first, none after the last
                const int place = plugin_.shown_place() + (hit.spot == Spot::Next ? 1 : -1);
                if (place >= 0 && place < kPlaces) {
                    Choose(place);
                }
                return;
            }
            case Spot::Name:
                OpenList(true);
                return;
            case Spot::Toolbar:
                if (!twice || hit.action == Undo || hit.action == Redo) EditCommand(hit.action);
                return;
            case Spot::ViewButton:
                if (drag_ == Drag::None) {
                    menu_ = Menu{};
                    Add(L"Expert Wide", Action::SwitchView, 1, true, Kind == UiMode::Wide);
                    Add(L"Expert Compact", Action::SwitchView, 0, true, Kind == UiMode::Compact);
                    Add(L"Matrix", Action::SwitchView, 2, true, Matrix);
                    Add(L"Modern", Action::SwitchView, 3, true, Modern);
                    Add(L"Vintage", Action::SwitchView, 4, true, Vintage);
                    Rule();
                    Add(L"Show tooltips", Action::ToggleTooltips, 0, true, plugin_.tooltips());
                    if constexpr (Modern) {
                        // Every palette in sight, the one in use marked like the layout.
                        Rule();
                        Caption(L"PALETTE");
                        const wchar_t* const palettes[Plugin::kThemes] = {L"Mint", L"Sunset", L"Atavachron"};
                        for (unsigned theme = 0; theme < Plugin::kThemes; ++theme) {
                            Add(palettes[theme], Action::Palette, static_cast<int>(theme), true, plugin_.theme() == theme);
                        }
                        Rule();
                        Add(L"Animate signal flow", Action::ToggleFlow, 0, true, plugin_.flow().Enabled());
                        menu_.motion_start = menu_.count;
                        Add(L"Speed", Action::None, 0);
                        Add(L"Brightness", Action::None, 0);
                    }
                    Rule();
                    Add(L"About Atavachron...", Action::About, 0);     // always the last item
                    ShowMenu(ViewButton().left, ViewButton().bottom + Px(4));
                }
                return;
            case Spot::ControlsButton:
                MacrosButton();
                return;
            case Spot::StripArrow:
            case Spot::StripClose:
                OpenStrip(hit.spot == Spot::StripArrow);
                return;
            case Spot::StripPage:
                ShowPage(hit.action);
                return;
            case Spot::PanelHead:
                if (twice) {                        // back under the Macros button
                    PlacePanel(0, 0);
                    Redraw();
                } else {
                    drag_ = Drag::Panel;
                    panel_from_x_ = panel_x_;
                    panel_from_y_ = panel_y_;
                    host_.CapturePointer();
                }
                return;
            case Spot::About:
                if (!twice) {
                    OpenAbout();
                }
                return;
            case Spot::Demo:
                plugin_.LoadShow(hit.action + 1);
                Look();
                return;
            case Spot::Morph:
                MorphAction(hit.action, x);
                return;
            case Spot::Variation:
                VariationClick(hit.action);
                return;
            case Spot::Value:
                ToggleLock(hit.action / 9 - 1, hit.action % 9 - 1);
                return;
            case Spot::Pattern:
                if (hit.action < 6) pattern_ = hit.action;
                else if (hit.action < 9) size_ = hit.action - 6;
                else if (hit.action < 12) width_ = hit.action - 9;
                else {
                    ud::Patch patch;
                    Tempo tempo;
                    PatternPreview(patch, tempo);
                    plugin_.WriteDesign(patch, tempo, L"Apply pattern");
                    Look();
                }
                Redraw();
                return;
            case Spot::MapMacro:
            case Spot::CenterMacro:
                plugin_.SetupMacros(hit.spot == Spot::MapMacro, hit.control);
                Look();
                Redraw();
                return;
            case Spot::Expression:
                if (twice) {
                    plugin_.ExpressionInWindow(0.5f, true, true);
                } else {
                    drag_ = Drag::Expression;
                    drag_start_value_ = plugin_.shown_expression();
                    gesture_open_ = false;
                    host_.CapturePointer();
                }
                Look();
                Redraw();
                return;
            case Spot::ExpressionTag:
                plugin_.ToggleExpressionMark(hit.control);
                Look();
                Redraw();
                return;
            case Spot::PanelClose:
                ShowPanel(false);
                return;
            case Spot::Grip:
                if (twice) {                        // a double click: 100 %
                    host_.AskZoom(1.0f);
                } else {
                    drag_ = Drag::Grip;
                    drag_start_value_ = host_.Zoom();
                    host_.CapturePointer();
                }
                return;
            case Spot::Level:
                if (twice) {                        // a double click: 0 dB, one gesture of its own
                    plugin_.LevelInWindow(kLevelZeroStep, true, true);
                } else {                            // pressed: the gesture begins; it ends when the button comes up
                    drag_ = Drag::Level;
                    drag_start_value_ = static_cast<float>(plugin_.shown_level());
                    gesture_open_ = !Vintage && pressed_number_.spot == Spot::None;
                    if (gesture_open_) {
                        drag_start_value_ = static_cast<float>(LevelStepAt(x));
                        plugin_.LevelInWindow(static_cast<int>(drag_start_value_), true, false);
                    }
                    host_.CapturePointer();
                }
                Tick();
                Redraw();
                return;
            case Spot::Star:
            case Spot::Browser:
                BrowserClick(hit);
                return;
            case Spot::ListBar: {
                const RECT handle = BarHandle();
                if (Inside(handle, x, y)) {
                    drag_ = Drag::ListBar;
                    held_at_ = y - static_cast<int>(handle.top);
                    host_.CapturePointer();
                    Redraw();
                } else {
                    ScrollTo(top_row_ + (y < handle.top ? -kRowsShown : kRowsShown));     // beside the handle: a page
                }
                return;
            }
            case Spot::List:
                if (hit.place >= 0 && picking_) {   // Save as: a user slot is clicked - the name comes next
                    if (IsUser(hit.place)) {
                        BeginNaming(hit.place, pick_from_, false);
                    }
                } else if (hit.place >= 0) {
                    Choose(hit.place, true);
                    OpenList(false);
                }
                return;
            case Spot::ListAction:
                ListAction(hit.action, x, y);
                return;
            case Spot::ClearSolo:
                plugin_.ClearSolo();
                Redraw();
                return;
            case Spot::Solo:
                if (!twice && SoloAvailable(hit.band)) {
                    state_.selected_band = hit.band;
                    plugin_.SoloInWindow(hit.band, shift);
                    Redraw();
                }
                return;
            case Spot::Header: {
                state_.selected_band = hit.band;
                // Matrix and both Experts use the number for selection. Modern and
                // Vintage have separate power switches; their tap keys toggle on a double click.
                const bool toggle = SingleTap ? !twice : twice;
                if (toggle) {
                    plugin_.EditInWindow(hit.band, Field::On, state_.seen.patch.band[hit.band].on ? 0.0f : 1.0f, true, true);
                }
                Look();
                return;
            }
            case Spot::Node: {
                const GraphNodes stacked = DrawnNodes(FitGraph());
                const int root = stacked.stack[hit.band];
                int band = hit.band;
                if (twice && root >= 0 && stack_cycled_from_ >= 0 && stacked.stack[stack_cycled_from_] == root) {
                    band = stack_cycled_from_;        // the first click of this double click went on to the next tap
                }
                stack_cycle_ = !twice && !shift && root >= 0 && stacked.stack[state_.selected_band] == root;
                stack_cycled_from_ = -1;
                state_.selected_band = band;
                if (twice) {
                    plugin_.EditInWindow(band, Field::On, state_.seen.patch.band[band].on ? 0.0f : 1.0f, true, true);
                } else if (shift || !stacked.tray[band]) {
                    held_frame_ = FitGraph();      // first: once a band is held, FitGraph gives the frame held
                    const GraphNodes placed = Place(state_.seen, held_frame_);
                    drag_offset_x_ = placed.x[band] - x;
                    drag_offset_y_ = placed.y[band] - y;
                    drag_moved_across_ = false;
                    drag_moved_up_ = false;
                    time_gesture_open_ = false;
                    pan_gesture_open_ = false;
                    drag_ = shift ? Drag::Connect : Drag::Node;
                    drag_band_ = band;
                    host_.CapturePointer();
                }
                Look();
                return;
            }
            case Spot::Cell:
            case Spot::Whole: {
                if (hit.spot == Spot::Cell) {
                    state_.selected_band = hit.band;
                }
                const float now = ValueOf(state_.seen.patch, hit.band, hit.field);
                if (twice && hit.spot == Spot::Cell && CanBeNote(hit.field)) {     // TIME, TAP, SPEED: the notes' list
                    drag_ = Drag::None;
                    OpenNotes(hit.band, hit.field);
                    return;
                }
                if (!twice && hit.spot == Spot::Cell && NoteAt(hit.band, hit.field) != 0) {   // a note: dragged a note at a time
                    drag_ = Drag::Note;
                    drag_band_ = hit.band;
                    drag_field_ = hit.field;
                    drag_start_note_ = NoteAt(hit.band, hit.field);
                    host_.CapturePointer();
                    Look();
                    return;
                }
                if (twice) {                        // the factory's value, one gesture of its own
                    drag_ = Drag::None;
                    plugin_.EditInWindow(hit.band, hit.field, ValueOf(plugin_.Stored(state_.seen.place), hit.band, hit.field), true, true);
                } else if (hit.field == Field::Input || hit.field == Field::Phase) {
                    plugin_.EditInWindow(hit.band, hit.field, now >= 0.5f ? 0.0f : 1.0f, true, true);
                } else {
                    drag_ = IsChoice(hit.field) ? Drag::Choice : Drag::Value;
                    drag_band_ = hit.band;
                    drag_field_ = hit.field;
                    drag_start_value_ = now;
                    drag_last_value_ = now;
                    host_.CapturePointer();
                }
                Look();
                return;
            }
            case Spot::Tempo:
                if (plugin_.sync_host()) {          // the host's tempo: not the window's to move
                    return;
                }
                if (twice) {                        // the tempo the preset keeps: the factory's, the bank's (3.9)
                    plugin_.TempoInWindow(plugin_.StoredTempo(state_.seen.place).bpm);
                } else {
                    drag_ = Drag::Tempo;
                    drag_start_value_ = state_.seen.tempo.bpm;
                    host_.CapturePointer();
                }
                Look();
                return;
            case Spot::Sync:
                last_beat_ = 0.0;
                plugin_.SyncInWindow(!plugin_.sync_host());
                Look();
                return;
            case Spot::ControlBar:
                drag_ = Drag::ControlBar;
                drag_control_ = hit.control;
                drag_start_value_ = plugin_.shown_position(hit.control);
                drag_routed_ = hit.routed;
                gesture_open_ = hit.routed && pressed_number_.spot == Spot::None;
                if (gesture_open_) {
                    drag_start_value_ = BarPosition(hit.control, x);
                    plugin_.ControlInWindow(hit.control, drag_start_value_, true, false);
                }
                host_.CapturePointer();
                Redraw();
                return;
            case Spot::ControlLeast:
            case Spot::ControlMost: {
                const ud::ControlSetting& setting = plugin_.assignment(hit.control);
                if (IsMacro(setting) || setting.target == ud::ControlTarget::Off) {
                    return;
                }
                if (twice) {
                    float least = 0.0f, most = 10.0f;
                    FullRange(FieldOf(setting.target), least, most);
                    plugin_.RangeInWindow(hit.control, least, most);
                } else {
                    drag_ = Drag::Range;
                    drag_control_ = hit.control;
                    drag_least_ = hit.spot == Spot::ControlLeast;
                    drag_start_value_ = drag_least_ ? setting.minimum : setting.maximum;
                    host_.CapturePointer();
                }
                Redraw();
                return;
            }
            case Spot::ControlName: {
                const ud::ControlSetting& setting = plugin_.assignment(hit.control);
                if (!IsMacro(setting) && setting.target != ud::ControlTarget::Off && !OfPatch(FieldOf(setting.target))) {
                    state_.selected_band = setting.band - 1;
                    Redraw();
                }
                return;
            }
            default:
                return;
        }
    }

    /// Where a control's bar puts the control for a point of it.
    float BarPosition(int control, int x) const {
        const RECT bar = ControlPart(control, 4);
        const int width = static_cast<int>(bar.right - bar.left);
        return width > 0 ? WithinF(static_cast<float>(x - bar.left) / static_cast<float>(width), 0.0f, 1.0f) : 0.0f;
    }

    void StartTravel(int x, int y) {
        drag_x_ = last_drag_x_ = x;
        drag_y_ = last_drag_y_ = y;
        drag_moved_ = false;
        travel_fifths_ = 0;
    }

    // Use the direction of this segment, not the vector from the initial click.
    // The dominant component sets the speed limit. Where the axes disagree,
    // taper to zero around the down-right / up-left diagonal instead of flipping sign.
    static int DirectedPixels(int across, int up) {
        const int limit = std::abs(across) > std::abs(up) ? std::abs(across) : std::abs(up);
        return Within(2 * (across + up), -limit, limit);
    }
    float Travel(int x, int y, bool fine) {
        const int delta = DirectedPixels(x - last_drag_x_, last_drag_y_ - y);
        last_drag_x_ = x;
        last_drag_y_ = y;
        // Scale only new movement when Shift changes. Keep subpixel remainders.
        travel_fifths_ = Within(travel_fifths_ + delta * (fine ? 1 : 5), -500000, 500000);
        return travel_fifths_ / 5.f;
    }

    void MouseMoved(int x, int y, bool shift) {
        const bool was_over_support = about_open_ && OverSupport(mouse_x_, mouse_y_);
        mouse_x_ = x;
        mouse_y_ = y;
        if (about_open_) {
            if (OverSupport(x, y) != was_over_support) {
                Redraw();
            }
            return;
        }
        if (Numeric()) return;
        if (!watching_mouse_) {                     // to hear when it leaves the window
            watching_mouse_ = host_.WatchPointerLeaving();
        }
        if (drag_ == Drag::Morph) {
            SetMorphX(x);
            return;
        }
        if (drag_ == Drag::Motion) {
            DragMotion(Whole(Travel(x, y, shift)));
            return;
        }
        if (menu_.open) {
            const int item = Inside(menu_.box, x, y) ? MenuItemAt(y) : -1;
            if (item != menu_.under) {
                menu_.under = item;
                ArmTip();
                Redraw();
            }
            return;
        }
        if (drag_ != Drag::None && !drag_moved_ &&
            (std::abs(x - drag_x_) > Px(3) || std::abs(y - drag_y_) > Px(3))) {
            drag_moved_ = true;
        }
        // Time has a separate fine grid instead of a slower logarithmic sweep.
        const bool time = drag_ == Drag::Value && drag_field_ == Field::Time;
        if (time && shift != fine_time_) {
            fine_time_ = shift;
            drag_start_value_ = drag_last_value_;
            travel_fifths_ = 0;
        }
        const float distance = drag_ == Drag::None ? 0.f : Travel(x, y, shift && !time);
        const int movement = static_cast<int>(distance);
        switch (drag_) {
            case Drag::Level: {
                const bool relative = Vintage || pressed_number_.spot == Spot::Level;
                if (relative && !drag_moved_) return;
                const int step = relative ? Within(static_cast<int>(drag_start_value_) + movement / Px(3), 0, kLevelSteps - 1)
                                          : LevelStepAt(drag_x_ + movement);
                if (step != plugin_.shown_level()) {
                    plugin_.LevelInWindow(step, !gesture_open_, false);
                    gesture_open_ = true;
                    Redraw();
                }
                return;
            }
            case Drag::ListBar: {
                const RECT track = BarTrack(), handle = BarHandle();
                const int travel = (track.bottom - track.top) - (handle.bottom - handle.top);
                const int moved = y - held_at_ - static_cast<int>(track.top);
                ScrollTo(travel > 0 ? (moved * TopLimit() + travel / 2) / travel : 0);
                return;
            }
            case Drag::Note: {                      // ten pixels a note, up longer
                if (!drag_moved_) {
                    return;
                }
                const int note = NoteStep(drag_start_note_, movement / Px(10));
                if (note != NoteAt(drag_band_, drag_field_)) {
                    plugin_.NoteInWindow(drag_band_, drag_field_, note);
                    Look();
                }
                return;
            }
            case Drag::Tempo: {                     // half a beat a minute a pixel; with Shift a tenth
                if (!drag_moved_) {
                    return;
                }
                const float bpm = std::round((drag_start_value_ + distance * 0.5f / host_.Scale()) * 10.0f) / 10.0f;
                if (bpm != state_.seen.tempo.bpm) {
                    plugin_.TempoInWindow(bpm);
                    Look();
                }
                return;
            }
            case Drag::Value:
            case Drag::Choice: {
                if (!drag_moved_) {
                    return;
                }
                float value = drag_start_value_;
                if (drag_ == Drag::Choice) {
                    value = DraggedValue(movement, false);
                } else if (FooterFader(drag_field_)) {
                    value = DraggedMix(distance);
                } else if (TapTrack(drag_field_) && drag_field_ != Field::Time) {
                    // A miniature track is for seeking. A relative drag needs more travel for precision.
                    const auto bar = TapBar(FieldRect(drag_band_, drag_field_), drag_field_, drag_band_);
                    const float travel = static_cast<float>(Mini(drag_field_) ? Px(200) : bar.right - bar.left);
                    const int steps = drag_field_ == Field::Pan ? 200 : 100;
                    const int ticks = Whole(distance * steps / travel);
                    value = RelativeStep(drag_field_, drag_start_value_, ticks);
                } else if (movement) {
                    value = DraggedValue(movement, time && shift);
                }
                if (value != drag_last_value_) {
                    plugin_.EditInWindow(drag_band_, drag_field_, value, !gesture_open_, false);
                    gesture_open_ = true;
                    drag_last_value_ = value;
                    Look();
                }
                return;
            }
            case Drag::Node:
                if (drag_moved_) {
                    DragNode(x, y);
                }
                return;
            case Drag::Connect:
                Redraw();
                return;
            case Drag::Grip: {
                // The window grows to the right and down from a corner that stays put: the mouse's place in it says
                // how far it has gone since it took the grip.
                const Steinberg_ViewRect from = host_.SizeAt(drag_start_value_);
                host_.AskZoom(host_.ZoomFor(from.right + x - drag_x_, from.bottom + y - drag_y_, drag_start_value_));
                return;
            }
            case Drag::ControlBar: {
                const bool relative = !drag_routed_ || pressed_number_.spot == Spot::ControlBar;
                if (relative && !drag_moved_) return;
                const float position = relative ? WithinF(drag_start_value_ + distance / Px(200), 0.f, 1.f)
                                                : BarPosition(drag_control_, drag_x_ + movement);
                if (position != plugin_.shown_position(drag_control_)) {
                    plugin_.ControlInWindow(drag_control_, position, !gesture_open_, false);
                    gesture_open_ = true;
                    Redraw();
                }
                return;
            }
            case Drag::Panel: {
                const float scale = host_.Scale();
                const int from_x = panel_x_, from_y = panel_y_;
                PlacePanel(panel_from_x_ + Whole(static_cast<float>(x - drag_x_) / scale), panel_from_y_ + Whole(static_cast<float>(y - drag_y_) / scale));
                if (panel_x_ != from_x || panel_y_ != from_y) Redraw();
                return;
            }
            case Drag::Expression: {
                if (!drag_moved_) return;
                const float position = WithinF(drag_start_value_ + distance / Px(200), 0.f, 1.f);
                if (position != plugin_.shown_expression()) {
                    plugin_.ExpressionInWindow(position, !gesture_open_, false);
                    gesture_open_ = true;
                    Look();
                    Redraw();
                }
                return;
            }
            case Drag::Range: {
                if (!drag_moved_) return;
                const ud::ControlSetting& setting = plugin_.assignment(drag_control_);
                const Field field = FieldOf(setting.target);
                const int steps = movement / Px(2);
                const float moved = field == Field::Time ? WithinF(static_cast<float>(Whole(drag_start_value_) + steps), 0.0f, 100.0f)
                                                         : Stepped(field, drag_start_value_, steps);
                plugin_.RangeInWindow(drag_control_, drag_least_ ? moved : setting.minimum, drag_least_ ? setting.maximum : moved);
                Redraw();
                return;
            }
            default:
                break;
        }
        // Nothing held: what is under the mouse is marked - while the list is open, only in the list.
        if constexpr (!Matrix && !Vintage) {
            if (!list_open_) {
                const bool under_panel = (panel_open_ && Inside(PanelBox(), x, y)) || (Strip() && Inside(StripBox(), x, y));
                TrackBloom(under_panel ? -1 : x, under_panel ? -1 : y);
            }
        }
        Hit hit = HitAt(x, y);
        if (list_open_ && !OfList(hit.spot)) {
            hit = Hit{};
        }
        const int place = hit.spot == Spot::List || hit.spot == Spot::Star ? hit.place : -1;
        const int node = hit.spot == Spot::Node ? hit.band : -1;
        const bool cell_changed = hit.spot != hover_.spot || hit.band != hover_.band || hit.field != hover_.field || hit.control != hover_.control
                                  || hit.action != hover_.action || hit.note != hover_.note || hit.routed != hover_.routed;
        const bool over_number = OnNumber(hit, x, y);
        if (place != under_mouse_ || node != under_node_ || cell_changed || over_number != over_number_) {
            over_number_ = over_number;
            under_mouse_ = place;
            under_node_ = node;
            hover_ = hit;
            ArmTip();
            value_wheel_kept_ = 0;
            Redraw();
        }
    }

    /// A band dragged in the graph: across, its PAN; up, when it is heard - its DELAY TIME so that it comes that long
    /// after what it listens to; inside a group, where the head has the time, its TAP. The band goes as far as the mouse
    /// has gone since it took it - not to the mouse itself, which may have taken it off its middle -, and an axis the
    /// mouse has not moved along keeps its value: dragged across, a band keeps its time to the bit.
    void DragNode(int x, int y) {
        if (bloom_group_ != 0) {
            CloseBloom();                           // the tap's true point moves now; its circle comes back to it
        }
        const int band = drag_band_;
        const GraphFrame& frame = held_frame_;
        const GraphNodes nodes = Place(state_.seen, frame);
        const int parent = nodes.parent[band];
        const double width = (frame.right - frame.left) / 2.0, height = frame.bottom - frame.top;
        const double at_x = x + drag_offset_x_, at_y = y + drag_offset_y_;
        const int head = ud::GroupHead(state_.seen.patch, band);
        const bool member = band != head;
        const Field field = member ? Field::Tap : Field::Time;
        drag_moved_across_ = drag_moved_across_ || x != drag_x_;
        drag_moved_up_ = drag_moved_up_ || y != drag_y_;
        if (drag_moved_up_) {
            const double arrival = MsOfRise((frame.bottom - at_y) / (height > 0.0 ? height : 1.0), frame.longest_ms);
            const double heard = arrival - (parent >= 0 ? nodes.arrival_ms[parent] : 0.0);
            float value = 0.0f;
            if (member) {
                const double group = nodes.group_ms[band] > 0.0 ? nodes.group_ms[band] : 1.0;
                value = Stepped(Field::Tap, WithinF(static_cast<float>(heard / group * 100.0), 0.0f, 100.0f), 0);
            } else {
                const double share = state_.seen.patch.band[band].tap / 100.0;
                const double set = WithinF(state_.seen.patch.band[head].time_ms, ud::scale::kMinTimeMs, Longest(band));
                const double scale = nodes.group_ms[band] / set;
                const double ms = heard / (share > 0.01 ? share : 1.0) / (scale > 0.001 ? scale : 1.0);
                value = WithinF(OnTimeGrid(static_cast<float>(ms)), ud::scale::kMinTimeMs, Longest(band));
            }
            if (value != drag_last_value_ || !time_gesture_open_) {
                plugin_.EditInWindow(band, field, value, !time_gesture_open_, false);
                time_gesture_open_ = true;
                drag_last_value_ = value;
            }
        }
        if (drag_moved_across_) {
            const float pan = static_cast<float>(Whole(WithinF(static_cast<float>((at_x - frame.in_x()) / width * 10.0), -10.0f, 10.0f) * 10.0f)) / 10.0f;
            if (pan != drag_last_pan_ || !pan_gesture_open_) {
                plugin_.EditInWindow(band, Field::Pan, pan, !pan_gesture_open_, false);
                pan_gesture_open_ = true;
                drag_last_pan_ = pan;
            }
        }
        gesture_open_ = time_gesture_open_ || pan_gesture_open_;
        Look();
    }

    void MouseUp(int x, int y) {
        if (drag_ == Drag::Motion) {
            EndMotion();
            return;
        }
        const Drag was = drag_;
        drag_ = Drag::None;
        if (was != Drag::None) {
            host_.ReleasePointer();
            const Hit edit = pressed_number_;
            pressed_number_ = Hit{};
            if (!gesture_open_ && !drag_moved_ && edit.spot != Spot::None &&
                std::abs(x - drag_x_) <= Px(3) && std::abs(y - drag_y_) <= Px(3)) {
                BeginNumber(edit);
                return;
            }
        }
        switch (was) {
            case Drag::Level:
                if (gesture_open_) plugin_.LevelInWindow(plugin_.shown_level(), false, true);
                break;
            case Drag::Value:
            case Drag::Choice:
                if (gesture_open_) {
                    plugin_.EditInWindow(drag_band_, drag_field_, drag_last_value_, false, true);
                } else if (!drag_moved_ && FooterFader(drag_field_)) {
                    const auto track = FooterTrack(drag_field_);
                    if (std::abs(drag_y_ - track.line) <= Px(9) && drag_x_ >= track.left && drag_x_ <= track.right
                        && std::abs(drag_x_ - track.Thumb(drag_start_value_)) > Px(4)) {
                        const float pos = static_cast<float>(drag_x_ - track.left) / (track.right - track.left);
                        plugin_.EditInWindow(0, drag_field_, track.At(pos, drag_field_), true, true);
                    }
                } else if (!drag_moved_ && TapTrack(drag_field_)) {
                    SeekTap();
                } else if (was == Drag::Choice) {
                    OpenChoices(drag_band_, drag_field_, x, y);
                }
                break;
            case Drag::Node: {
                const int head = ud::GroupHead(state_.seen.patch, drag_band_);
                if (time_gesture_open_) {
                    plugin_.EditInWindow(drag_band_, drag_band_ != head ? Field::Tap : Field::Time, drag_last_value_, false, true);
                }
                if (pan_gesture_open_) {
                    plugin_.EditInWindow(drag_band_, Field::Pan, drag_last_pan_, false, true);
                }
                time_gesture_open_ = false;
                pan_gesture_open_ = false;
                if (stack_cycle_ && !drag_moved_across_ && !drag_moved_up_) {
                    // A click on a stack whose top is the selected tap: the next tap of the stack comes on top.
                    const GraphNodes stacked = DrawnNodes(FitGraph());
                    const int root = stacked.stack[drag_band_];
                    for (int step = 1; root >= 0 && step < ud::kBands; ++step) {
                        const int next = (drag_band_ + step) % ud::kBands;
                        if (stacked.stack[next] == root) {
                            stack_cycled_from_ = drag_band_;
                            state_.selected_band = next;
                            Look();
                            break;
                        }
                    }
                }
                stack_cycle_ = false;
                break;
            }
            case Drag::Connect: {
                const Hit hit = HitAt(x, y);
                if (hit.spot == Spot::Node && hit.band != drag_band_) {
                    plugin_.EditInWindow(drag_band_, Field::Connect, static_cast<float>(hit.band + 1), true, true);
                } else if (hit.spot == Spot::In) {
                    plugin_.EditInWindow(drag_band_, Field::Connect, 0.0f, true, true);
                }
                break;
            }
            case Drag::ControlBar:
                if (gesture_open_) plugin_.ControlInWindow(drag_control_, plugin_.shown_position(drag_control_), false, true);
                break;
            case Drag::Expression:
                if (gesture_open_) plugin_.ExpressionInWindow(plugin_.shown_expression(), false, true);
                break;
            case Drag::Morph:
                EndMorphGesture();
                break;
            default:
                break;
        }
        gesture_open_ = false;
        Look();
    }

    /// The mouse was taken away in the middle of a gesture: it ends there.
    void DragLost() {
        if (drag_ == Drag::None) {
            return;
        }
        const int x = mouse_x_, y = mouse_y_;
        pressed_number_ = Hit{};
        if (drag_ == Drag::Connect || (drag_ == Drag::Choice && !gesture_open_) || (drag_ == Drag::Value && !gesture_open_)) {
            drag_ = Drag::None;                     // no drop, no list
            gesture_open_ = false;
            Redraw();
            return;
        }
        MouseUp(x, y);
    }

    // ---- menus ----------------------------------------------------------------------------------------------------------

    void Add(const wchar_t* text, Action action, int value, bool enabled = true, bool checked = false) {
        if (menu_.count >= 24) {
            return;
        }
        Item& item = menu_.items[menu_.count++];
        WideFormat(item.text, 64, L"%ls", text);
        item.action = action;
        item.value = value;
        item.enabled = enabled;
        item.checked = checked;
        item.rule = menu_.rule_next;
        menu_.rule_next = false;
    }
    /// The next item starts a new group, under a thin line.
    void Rule() { menu_.rule_next = menu_.count > 0; }
    /// A group's title.
    void Caption(const wchar_t* text) {
        Add(text, Action::None, 0, false);
        menu_.items[menu_.count - 1].caption = true;
    }

    // Modern's View menu ends in two full-height sliders. Use one set of physical rectangles for
    // hit testing, drawing and dragging, including at fractional zoom and host display scales.
    static constexpr int kMotionHeight = 54;
    static constexpr int kMenuCaptionHeight = Wide ? 20 : 17;
    static constexpr int kMenuRuleGap = 6;      // the space a rule takes between two groups
    bool EditMenu() const {
        if (!Wide || Matrix || Vintage || !menu_.count) return false;
        const auto action = menu_.items[0].action;
        return action == Action::Tools || action == Action::Lock || action == Action::History;
    }
    bool MotionMenu() const { return Modern && menu_.motion_start >= 0; }
    bool MotionRow(int index) const {
        return MotionMenu() && index >= menu_.motion_start && index < menu_.motion_start + 2 && index < menu_.count;
    }
    MotionSetting SettingAt(int index) const {
        return index == menu_.motion_start ? MotionSetting::Speed : MotionSetting::Brightness;
    }
    int MenuRowHeight(int index) const {
        if (MotionRow(index)) return Px(kMotionHeight);
        return Px(menu_.items[index].caption ? kMenuCaptionHeight : kMenuItemHeight);
    }
    int MenuRuleGap(int index) const { return menu_.items[index].rule ? Px(kMenuRuleGap) : 0; }
    /// From the top of the menu to the top of an item's row: every row and rule above it.
    int MenuRowOffset(int index) const {
        int y = Px(3);
        for (int above = 0; above < index; ++above) {
            y += MenuRuleGap(above) + MenuRowHeight(above);
        }
        return y + MenuRuleGap(index);
    }
    RECT MenuRow(int index) const {
        const int y = menu_.box.top + MenuRowOffset(index);
        return {menu_.box.left + 1, y, menu_.box.right - 1, y + MenuRowHeight(index)};
    }
    RECT MotionTrack(int index) const {
        const int y = MenuRow(index).top + Px(37);
        return {menu_.box.left + Px(18), y - Px(11), menu_.box.right - Px(18), y + Px(11)};
    }
    // Both sliders put the original value in the middle even though their minima differ.
    int MotionX(int index, int value) const {
        const RECT r = MotionTrack(index);
        const int mid = (r.left + r.right) / 2;
        const int minimum = MotionSettings::Minimum(SettingAt(index));
        return value < 100 ? mid - Whole((mid - r.left) * (100.0f - value) / (100 - minimum))
                           : mid + Whole((r.right - mid) * (value - 100.0f) / (MotionSettings::maximum - 100));
    }
    void SetMotionValue(int index, int value) {
        const auto which = SettingAt(index);
        const int previous = plugin_.motion().Value(which);
        plugin_.SetMotion(which, value);
        if (previous != plugin_.motion().Value(which)) {
            Redraw();
        }
    }
    void DragMotion(int movement) {
        const int index = menu_.drag_row;
        if (!MotionRow(index) || !plugin_.flow().Enabled()) {
            return;
        }
        const RECT r = MotionTrack(index);
        const int mid = (r.left + r.right) / 2;
        const int low = MotionSettings::Minimum(SettingAt(index));
        const int pos = Within(menu_.thumb_x + movement, r.left, r.right);
        const float delta = pos < mid ? (pos - mid) * static_cast<float>(100 - low) / (mid - r.left)
                                      : (pos - mid) * static_cast<float>(MotionSettings::maximum - 100) / (r.right - mid);
        SetMotionValue(index, 100 + Whole(delta));
    }
    void StartMotion(int index, int x, int y, bool twice, bool fine) {
        if (!plugin_.flow().Enabled()) {
            return;
        }
        menu_.under = index;
        if (twice) {
            SetMotionValue(index, 100);
            return;
        }
        const int thumb = MotionX(index, plugin_.motion().Value(SettingAt(index)));
        const RECT track = MotionTrack(index);
        const bool seek = !fine && y >= track.top && y < track.bottom && std::abs(x - thumb) > Px(6);
        drag_ = Drag::Motion;
        StartTravel(x, y);
        menu_.drag_row = index;
        menu_.thumb_x = seek ? x : thumb;
        host_.CapturePointer();
        if (seek) {
            DragMotion(0);
        }
        Redraw();
    }
    void EndMotion() {
        drag_ = Drag::None;
        menu_.drag_row = -1;
        host_.ReleasePointer();
        Redraw();
    }

    /// The menu made so far, opened at a point - inside the window.
    void ShowMenu(int x, int y) {
        if (menu_.count == 0 || !host_.Shown()) {
            return;
        }
        int widest = Px(120);
        for (int index = 0; index < menu_.count; ++index) {
            const wchar_t* item = menu_.items[index].text;
            const int measured = graphics_.Measure(item, V::UiCell);     // 0 before the first frame made the fonts
            const int width = measured > 0 ? measured : static_cast<int>(std::wcslen(item)) * Px(Wide ? 8 : 7);
            widest = width > widest ? width : widest;
        }
        RECT client;
        client = host_.Client();
        const int width = MotionMenu() ? Px(236) : widest + Px(EditMenu() ? 44 : 30);
        const int last = menu_.count - 1;
        const int height = MenuRowOffset(last) + MenuRowHeight(last) + Px(3);
        // The View menu hangs from its button's right edge in every layout; the others open where they were asked.
        const bool view_menu = menu_.items[0].action == Action::SwitchView;
        const int anchor = view_menu ? ViewButton().right - width : x;
        const int left = Within(anchor, 0, client.right > width ? client.right - width : 0);
        const int top = y + height > client.bottom ? (client.bottom - height > 0 ? client.bottom - height : 0) : y;
        menu_.box = RECT{left, top, left + width, top + height};
        menu_.under = -1;
        menu_.open = true;
        Redraw();
    }

    void CloseMenu() {
        HideTip();
        if (drag_ == Drag::Motion) {
            EndMotion();
        }
        if (menu_.open) {
            menu_.open = false;
            Redraw();
        }
    }

    int MenuItemAt(int y) const {
        for (int index = 0; index < menu_.count; ++index) {
            const RECT r = MenuRow(index);
            if (y >= r.top && y < r.bottom) {
                return index;
            }
        }
        return -1;
    }

    /// A choice's list, under the cell that was clicked.
    void OpenChoices(int band, Field field, int x, int y) {
        menu_ = Menu{};
        menu_.band = band;
        menu_.field = field;
        int values[ud::kBands + 2] = {};
        const int count = ChoicesOf(state_.seen.patch, band, field, values);
        const int now = Whole(ValueOf(state_.seen.patch, band, field));
        const int owner = OwnerOf(state_.seen.patch, band, field);
        for (int index = 0; index < count; ++index) {
            wchar_t text[32];
            ValueText(field, static_cast<float>(values[index]), text, 32, owner);
            wchar_t line[64];
            if (field == Field::Connect && values[index] > 0) {
                WideFormat(line, 64, L"from band %ls", text);
            } else if (field == Field::Connect) {
                WideFormat(line, 64, L"in - the pedal's input");
            } else if (field == Field::Sync && values[index] > 0) {
                WideFormat(line, 64, L"with band %ls", text);
            } else if (field == Field::Sync) {
                WideFormat(line, 64, L"off - its own");
            } else if (field == Field::Group && values[index] == owner + 1) {
                WideFormat(line, 64, L"alone");
            } else {
                WideFormat(line, 64, L"%ls", text);
            }
            Add(line, Action::Choose, values[index], true, values[index] == now);
        }
        ShowMenu(x, y);
    }

    /// The right button on a value: the host's controls to assign it to, and the factory's value.
    void OpenValueMenu(int band, Field field, int x, int y) {
        menu_ = Menu{};
        menu_.band = band;
        menu_.field = field;
        menu_.place = state_.seen.place;
        if (TargetOf(field) != ud::ControlTarget::Off) {
            const int has = plugin_.ControlOf(state_.seen.patch, band, field);
            for (int control = 0; control < kControls; ++control) {
                wchar_t line[64], what[40];
                ControlSummary(control, what, 40);
                WideFormat(line, 64, L"Control %d  %ls", control + 1, what);
                Add(line, Action::Assign, control, true, control == has);
            }
            if (has >= 0) {
                wchar_t line[64];
                WideFormat(line, 64, L"Let go of Control %d", has + 1);
                Add(line, Action::Release, has);
            }
        }
        wchar_t text[32], line[64];
        const ud::Patch kept = plugin_.Stored(state_.seen.place);
        const int kept_note = CanBeNote(field) ? NoteOf(plugin_.StoredTempo(state_.seen.place), OwnerOf(kept, band, field), field) : 0;
        if (kept_note != 0) {                       // a note the preset keeps: its name (3.9)
            WideFormat(text, 32, L"%ls", kNotes[kept_note - 1].name);
        } else {
            ValueText(field, ValueOf(kept, band, field), text, 32, OwnerOf(kept, band, field));
        }
        WideFormat(line, 64, IsUser(state_.seen.place) ? L"The saved value: %ls" : L"The factory's value: %ls", text);
        Add(line, Action::Factory, 0);
        if (!IsChoice(field)) {
            numeric_menu_ = HitAt(x, y);
            Add(L"Enter value...   Ctrl+click", Action::Number, 0, !Blocked(numeric_menu_));
        }
        // TIME, TAP and SPEED: a note or a number, from here in every layout (UI-02, the author's decision 22.12.2026) -
        // the notes' list, and the number the note comes to now, which lets go of the note.
        if (CanBeNote(field)) {
            Add(L"Notes...", Action::Notes, 0);
            Add(field == Field::Time ? L"Milliseconds" : field == Field::Tap ? L"Percent" : L"Free speed", Action::NoNote, 0,
                NoteAt(band, field) != 0);
        }
        ShowMenu(x, y);
    }

    /// Host sync's own menu, by a right click in every layout (3.8; the author's decision 17, UI-01): In time and Snap
    /// to grid for the shown preset, and the grid's step - a setting of the plug-in's, kept with the view.
    void OpenSyncMenu(int x, int y) {
        menu_ = Menu{};
        Add(L"In time", Action::InTime, 0);
        wchar_t snap[64];
        WideFormat(snap, 64, L"Snap to grid (1/%d%ls)", plugin_.grid_denominator(), plugin_.grid_triplet() ? L" triplet" : L"");
        Add(snap, Action::Snap, 0);
        Rule();
        Caption(L"Grid");
        for (const int denominator : {4, 8, 16, 32, 64}) {
            wchar_t step[16];
            WideFormat(step, 16, L"1/%d", denominator);
            Add(step, Action::Grid, denominator, true, plugin_.grid_denominator() == denominator);
        }
        Add(L"Triplet", Action::Triplet, 0, true, plugin_.grid_triplet());
        ShowMenu(x, y);
    }
    /// The menu on Morph's bar (0.8, the author's decisions 23 and 26): what moves Morph. While Expression does, the wheel
    /// rests: its item keeps its tick and cannot be chosen.
    void OpenMorphMenu(int x, int y) {
        menu_ = Menu{};
        Add(L"Expression moves Morph", Action::ExpressionMorph, 0, true, plugin_.expression_morph());
        Add(L"MIDI mod wheel (CC1) moves Morph", Action::ModWheel, 0, !plugin_.ExpressionMorphShown(), plugin_.mod_wheel());
        ShowMenu(x, y);
    }
    /// A word for the user over the graph, for a few seconds.
    void Say(const std::wstring& words) {
        notice_ = words;
        notice_ticks_ = 100;
        notice_from_bank_ = false;
        Redraw();
    }

    /// The right button on a band: on or off, and where it listens.
    void OpenBandMenu(int band, int x, int y) {
        menu_ = Menu{};
        menu_.band = band;
        wchar_t line[64];
        WideFormat(line, 64, L"Band %d %ls", band + 1, state_.seen.patch.band[band].on ? L"off" : L"on");
        Add(line, Action::SwitchOn, state_.seen.patch.band[band].on ? 0 : 1);
        int values[ud::kBands + 2] = {};
        const int count = ChoicesOf(state_.seen.patch, band, Field::Connect, values);
        const int now = Whole(ValueOf(state_.seen.patch, band, Field::Connect));
        for (int index = 0; index < count; ++index) {
            if (values[index] == 0) {
                WideFormat(line, 64, L"Listens to IN");
            } else {
                WideFormat(line, 64, L"Listens to band %d", values[index]);
            }
            Add(line, Action::Listen, values[index], true, values[index] == now);
        }
        ShowMenu(x, y);
    }

    /// What a control is assigned to, in a few words.
    void ControlSummary(int control, wchar_t* text, int room) const {
        const ud::ControlSetting& setting = plugin_.assignment(control);
        if (setting.target == ud::ControlTarget::Off) {
            WideFormat(text, room, L"(free)");
        } else if (IsMacro(setting)) {
            WideFormat(text, room, L"%ls", MacroName(control, plugin_.shown_place(), setting.band));
        } else if (OfPatch(FieldOf(setting.target))) {
            WideFormat(text, room, L"%ls", NameOf(FieldOf(setting.target)));
        } else {
            WideFormat(text, room, L"B%d %ls", static_cast<int>(setting.band), NameOf(FieldOf(setting.target)));
        }
    }

    /// A button along the list's top. While Save as waits for a slot the last one says Cancel.
    void ListAction(int action, int x, int y) {
        if (action < 0) {
            return;
        }
        if (picking_) {
            if (action == kActionCount - 1) {
                OpenList(false);
            }
            return;
        }
        if (!ActionEnabled(action)) {
            return;
        }
        const int place = plugin_.shown_place();
        switch (static_cast<ListDo>(action)) {
            case ListDo::Save:
                SaveShown();
                return;
            case ListDo::SaveAs:
                BeginSaveAs();
                return;
            case ListDo::Rename:
                BeginNaming(place, place, true);
                return;
            case ListDo::Revert:
                plugin_.RevertInWindow(place);
                Look();
                Redraw();
                return;
            case ListDo::Clear:
                OpenPatchMenu(x, y, true);
                return;
        }
    }

    /// The patch's own menu: Save, Save as, Rename, back to how it is kept, and the slot emptied - or, `only_clear`,
    /// the last alone, to be sure of it.
    void OpenPatchMenu(int x, int y, bool only_clear) {
        menu_ = Menu{};
        const int place = plugin_.shown_place();
        menu_.place = place;
        if (IsUser(place)) menu_.slot_at_open = plugin_.SavedSlot(place);
        wchar_t count[16], line[64];
        CountOf(place, count, 16);
        if (!only_clear) {
            Add(plugin_.user_used(place) ? L"Save" : L"Save (as a user patch)", plugin_.user_used(place) ? Action::Save : Action::SaveAs, place);
            Add(L"Save as ...", Action::SaveAs, place);
            Add(L"Rename ...", Action::Rename, place, plugin_.user_used(place));
            Add(RevertWords(place, false).c_str(), Action::Revert, place, plugin_.edited(place));
        }
        WideFormat(line, 64, L"Empty %ls - its patch is gone", count);
        Add(line, Action::Clear, place, plugin_.user_used(place));
        ShowMenu(x, y);
    }

    void RightButton(int x, int y) {
        StopSweep();
        HideTip();
        if (Numeric()) {
            CancelNumber();
            return;
        }
        SearchFocus(false);
        if (naming_) {
            return;
        }
        if (notes_open_) {
            CloseNotes();
            return;
        }
        if (menu_.open) {
            CloseMenu();
            return;
        }
        if (Modern && wiring_) {
            wiring_ = false;
            Redraw();
        }
        if (drag_ != Drag::None) {
            return;
        }
        const Hit hit = HitAt(x, y);
        if (list_open_ && !OfList(hit.spot)) {
            OpenList(false);                        // beside the open list: it closes, and nothing else
            return;
        }
        switch (hit.spot) {
            case Spot::Level:
            case Spot::Tempo:
                BeginNumber(hit);
                return;
            case Spot::Cell:
                state_.selected_band = hit.band;
                OpenValueMenu(hit.band, hit.field, x, y);
                return;
            case Spot::Whole:
                OpenValueMenu(0, hit.field, x, y);
                return;
            case Spot::Pick:
            case Spot::Node:
            case Spot::Header:
                state_.selected_band = hit.band;
                OpenBandMenu(hit.band, x, y);
                return;
            case Spot::Sync:
                OpenSyncMenu(x, y);
                return;
            case Spot::Morph:
                if (hit.action == 10) OpenMorphMenu(x, y);      // the bar; the page's keys have no menu
                return;
            case Spot::Grip: {                      // the window's sizes
                menu_ = Menu{};
                for (const int percent : {75, 100, 125, 150, 175, 200}) {
                    wchar_t line[64];
                    WideFormat(line, 64, L"Size %d %%", percent);
                    Add(line, Action::Zoom, percent, true, Whole(host_.Zoom() * 100.0f) == percent);
                }
                ShowMenu(x, y);
                return;
            }
            case Spot::Toolbar:
                CompareMenu(hit.action);
                return;
            case Spot::Name:
                OpenPatchMenu(x, y, false);
                return;
            case Spot::List: {
                if (hit.place < 0 || picking_) {
                    return;
                }
                menu_ = Menu{};
                menu_.place = hit.place;
                if (IsUser(hit.place)) menu_.slot_at_open = plugin_.SavedSlot(hit.place);
                wchar_t count[16], line[64];
                CountOf(hit.place, count, 16);
                Add(RevertWords(hit.place, true).c_str(), Action::Revert, hit.place, plugin_.edited(hit.place));
                if (IsUser(hit.place)) {
                    WideFormat(line, 64, L"Empty %ls - its patch is gone", count);
                    Add(line, Action::Clear, hit.place, plugin_.user_used(hit.place));
                }
                ShowMenu(x, y);
                return;
            }
            case Spot::ControlName:
            case Spot::ControlLeast:
            case Spot::ControlMost:
            case Spot::ControlBar: {
                menu_ = Menu{};
                menu_.control = hit.control;
                const bool assigned = plugin_.assignment(hit.control).target != ud::ControlTarget::Off;
                wchar_t line[64];
                WideFormat(line, 64, L"Let go of Control %d", hit.control + 1);
                Add(line, Action::Release, hit.control, assigned);
                Add(L"Its whole range", Action::WholeRange, hit.control, assigned && !IsMacro(plugin_.assignment(hit.control)));
                if (HasNumber(hit)) {
                    numeric_menu_ = hit;
                    Add(L"Enter value...   Ctrl+click", Action::Number, 0, !Blocked(hit));
                }
                ShowMenu(x, y);
                return;
            }
            default:
                return;
        }
    }

    /// What a menu's item does.
    void Act(const Item& item) {
        switch (item.action) {
            case Action::Number:
                BeginNumber(numeric_menu_);
                return;
            case Action::Tools:
                EditCommand(item.value);
                return;
            case Action::History:
                for (int i = 0; i < std::abs(item.value); ++i) plugin_.Traverse(item.value > 0);
                Tick();
                Redraw();
                return;
            case Action::Lock: {
                const unsigned option = static_cast<unsigned>(item.value);
                const unsigned next = !option || option == MixHold::Pair ? option : plugin_.Locks() ^ option;
                plugin_.SetLocks(next, state_.seen);
                Look();
                return;
            }
            case Action::Choose:
                plugin_.EditInWindow(menu_.band, menu_.field, static_cast<float>(item.value), true, true);
                break;
            case Action::Assign:
                plugin_.AssignInWindow(item.value, menu_.band, menu_.field, state_.seen);
                break;
            case Action::Release:
                plugin_.ReleaseInWindow(item.value, state_.seen);
                break;
            case Action::Factory:
                plugin_.StoredInWindow(menu_.band, menu_.field);
                break;
            case Action::Notes:
                OpenNotes(menu_.band, menu_.field);
                return;
            case Action::NoNote:
                plugin_.NoteInWindow(menu_.band, menu_.field, 0);
                break;
            case Action::Revert:
                plugin_.RevertInWindow(item.value);
                break;
            case Action::Save:
                SaveShown();
                return;
            case Action::SaveAs:
                BeginSaveAs();
                return;
            case Action::Rename:
                BeginNaming(item.value, item.value, true);
                return;
            case Action::Clear:
                if (!plugin_.ClearInWindow(item.value, menu_.slot_at_open ? &*menu_.slot_at_open : nullptr)) {
                    CannotWrite(item.value);
                } else {
                    BankWritten();
                    if (list_open_) Results(false);
                }
                break;
            case Action::SwitchOn:
                plugin_.EditInWindow(menu_.band, Field::On, static_cast<float>(item.value), true, true);
                break;
            case Action::Listen:
                plugin_.EditInWindow(menu_.band, Field::Connect, static_cast<float>(item.value), true, true);
                break;
            case Action::Palette:
                plugin_.SetTheme(static_cast<unsigned>(item.value));
                Redraw();
                return;
            case Action::ToggleFlow:
                plugin_.ToggleFlow();
                ResetFlow();
                Redraw();
                return;
            case Action::About:
                OpenAbout();
                return;
            case Action::InTime:
                Say(plugin_.InTimeInWindow().Words(L"In time", L"on notes"));
                break;
            case Action::Snap:
                Say(plugin_.SnapInWindow().Words(L"Snap to grid", L"on the grid"));
                break;
            case Action::Grid:
                plugin_.GridInWindow(item.value, plugin_.grid_triplet());
                return;
            case Action::Triplet:
                plugin_.GridInWindow(plugin_.grid_denominator(), !plugin_.grid_triplet());
                return;
            case Action::ExpressionMorph:
                plugin_.ToggleExpressionMorph();
                Redraw();
                break;
            case Action::ModWheel:
                plugin_.ToggleModWheel();
                break;
            case Action::ToggleTooltips:
                plugin_.ToggleTooltips();
                tip_at_ = 0;
                tip_visible_ = false;
                Redraw();
                return;
            case Action::SwitchView:
                ChangeView(static_cast<UiMode>(item.value));
                return;
            case Action::Zoom:
                host_.AskZoom(static_cast<float>(item.value) / 100.0f);
                return;                             // nothing of the patch has changed
            case Action::WholeRange: {
                float least = 0.0f, most = 10.0f;
                FullRange(FieldOf(plugin_.assignment(item.value).target), least, most);
                plugin_.RangeInWindow(item.value, least, most);
                break;
            }
            default:
                break;
        }
        Look();
    }

    // ---- what is shown ------------------------------------------------------------------------------------------------------

    /// Everything, onto a picture in memory first: nothing flickers. What opens over the rest comes last: the
    /// controls' panel, the list, a menu.
    using V = VectorCanvas;
    bool Dusk() const { return Modern && plugin_.theme() == 1; }
    bool Cover() const { return Modern && plugin_.theme() == 2; }
    /// Expert Wide's finish: its arrival map, tap matrix and footer (one look). The top row and the shared parts
    /// use the palette.
    struct WideFinish {
        // the arrival map
        static constexpr unsigned grid = 0x26333e;              // pan lines
        static constexpr unsigned grid_centre = 0x34444f;       // C
        static constexpr unsigned grid_line = 0x2c3843;         // time lines
        static constexpr unsigned grid_zero = 0x465560;         // 0 ms
        static constexpr unsigned link = 0x617d95;              // what a tap listens to
        static constexpr unsigned link_opened = 0xf28882;       // a ring the engine opens
        static constexpr unsigned group_link = 0xb49e76;        // head to its group's taps
        static constexpr unsigned node = 0x253745;              // a tap that is on
        static constexpr unsigned node_route = 0x20453f;        // on the selected tap's route
        static constexpr unsigned node_outline = 0x9eb7cc;
        static constexpr unsigned node_outline_off = 0x566878;
        static constexpr unsigned feedback_ring = 0x607a8d;     // as thick as FEEDBACK
        static constexpr unsigned in_box = 0x30404f;
        static constexpr unsigned in_connecting = 0x246151;     // IN as a Connect target
        static constexpr unsigned opened_text = 0xff9987;       // the inspector's line for an opened ring
        // the tap matrix
        static constexpr unsigned clear_solo = 0x493824;
        static constexpr unsigned clear_solo_hot = 0x69502e;
        static constexpr unsigned column = 0x1e3539;            // the selected tap's column
        static constexpr unsigned cap = 0x202b36;               // a tap's number
        static constexpr unsigned cap_selected = 0x28554f;
        static constexpr unsigned cap_hot = 0x3d6666;
        static constexpr unsigned solo_off = 0x1a222c;          // S when Solo cannot be used
        static constexpr unsigned solo_ready = 0x2b3845;
        static constexpr unsigned solo_hot = 0x57472e;
        static constexpr unsigned solo_text_on = 0x221c14;
        static constexpr unsigned solo_text = 0xc1cfdb;
        static constexpr unsigned solo_text_off = 0x586878;
        static constexpr unsigned cell_held = 0x28605c;         // a value being dragged
        static constexpr unsigned value = 0xc4d0db;             // a value outside the core rows
        static constexpr unsigned value_edited = 0xffc581;
        static constexpr unsigned bar = 0x76a8b2;               // a value's bar
        static constexpr unsigned bar_dim = 0x536273;
        static constexpr unsigned bar_track = 0x364653;
        // the footer
        static constexpr unsigned sync_on = 0x26514b;           // Host sync on
    };
    /// Matrix's finish: its tap matrix and footer (one look, ivory). The top row and the shared parts use the palette.
    struct MatrixFinish {
        // accents
        static constexpr unsigned teal = 0x197967;              // a tap that is on, notes, bars; the footer's mark
        static constexpr unsigned orange = 0xcd4319;            // the selected tap's number
        static constexpr unsigned orange_hot = 0xb43413;        // the selected tap's number under the mouse
        static constexpr unsigned wash = 0xffe7da;              // the selected tap's column
        // the tap matrix
        static constexpr unsigned clear_solo = 0xffe6bb;
        static constexpr unsigned clear_solo_hot = 0xfbd49c;
        static constexpr unsigned clear_solo_text = 0x79440b;
        static constexpr unsigned column_rule = 0xe0e4e0;       // between the columns
        static constexpr unsigned cap_off = 0xf4f5f2;           // a tap's number, off: an outline on the paper ...
        static constexpr unsigned cap_off_edge = 0xc3cbc8;
        static constexpr unsigned cap_on = 0xd2eae2;            // ... on: filled, the teal of a lit LED
        static constexpr unsigned off_column = 0xeef0ed;        // the column of a tap that is off ...
        static constexpr unsigned off_hatch = 0xdde2df;         // ... hatched
        static constexpr unsigned filter_off = 0xe6e9e7;        // LOW CUT / HIGH CUT off: a chip of its own
        static constexpr unsigned filter_off_picked = 0xf6d9c9;
        static constexpr unsigned cap_hot = 0xcce4de;
        static constexpr unsigned cap_text_picked = 0xffffff;   // and its LED
        static constexpr unsigned solo_off = 0xedeeeb;          // S when Solo cannot be used
        static constexpr unsigned solo_ready = 0xe4e5df;
        static constexpr unsigned solo_hot = 0xffdf9d;
        static constexpr unsigned solo_on = 0xf6b746;
        static constexpr unsigned solo_text_on = 0x362004;
        static constexpr unsigned solo_text_off = 0x9da7a6;
        static constexpr unsigned cell_held = 0xf8bb95;         // a value being dragged
        static constexpr unsigned value = 0x35474e;             // a value outside the first row
        static constexpr unsigned bar_dim = 0x9caaa7;
        static constexpr unsigned bar_track = 0xd7dedb;
        static constexpr unsigned bar_track_picked = 0xe5c7b7;
        static constexpr unsigned choice_off = 0xe3e6e4;        // Wave, Sync, Phase, Connect, Group, Input
        static constexpr unsigned choice_on = 0xd9ede5;
        static constexpr unsigned choice_picked = 0xfcd2bd;
        static constexpr unsigned choice_text_on = 0x165e51;
        // the footer (its Modern counterpart is in ModernFinish)
        static constexpr unsigned footer_held = 0xffe3d3;       // a value being dragged
        static constexpr unsigned sync_idle = 0xe7eae7;         // Host sync off
        static constexpr unsigned sync_hot = 0xcde6df;
        static constexpr unsigned sync_on = 0x1a7063;           // Host sync on
        static constexpr unsigned sync_label = 0xffffff;        // Host sync on: its label
        static constexpr unsigned sync_state = 0xc7f4e3;        // Host sync on: ON
    };
    /// Modern's finish: the arrival map and the tap panel, each role in mint, in Dusk and in Atavachron side by side.
    /// The shared parts (menus, lists, meters, tips) use the palette.
    struct Tone {
        unsigned mint, dusk, cover;                 // cover: Atavachron's palette
    };
    struct ModernFinish {
        // the arrival map
        static constexpr Tone map_glow{0xdb513c, 0xdb513c, 0x4f62b8};             // the warm light under the map
        static constexpr Tone grid{0x26333e, 0x2f2c41, 0x2c2a44};                 // pan lines
        static constexpr Tone grid_centre{0x364652, 0x433f59, 0x48446a};          // C
        static constexpr Tone grid_dot{0x33424d, 0x3f384e, 0x3a3756};             // dots along the pan lines
        static constexpr Tone grid_line{0x2c3944, 0x383146, 0x33304d};            // time lines
        static constexpr Tone grid_zero{0x465560, 0x51485e, 0x5b5679};            // 0 ms
        static constexpr Tone in_stem{0x517565, 0x955b58, 0xb04a40};              // from IN up to the map
        static constexpr Tone in_box{0x30404f, 0x473f57, 0x3d3a5c};
        static constexpr Tone in_connecting{0x245c51, 0x632f39, 0x6b2a31};        // IN as a Connect target
        static constexpr Tone link{0x6585a0, 0x8987b2, 0x8d94c8};                 // what a tap listens to
        static constexpr Tone link_hot{0x9fbdde, 0xe4dcff, 0xe8e6ff};             // from the tap under the mouse
        static constexpr Tone link_opened{0xff9389, 0xff5777, 0xff5a5a};          // a ring the engine opens
        static constexpr Tone group_link{0xbaab81, 0xbaab81, 0x8fb5a2};           // head to its group's taps
        static constexpr Tone node{0x233544, 0x373149, 0x302d4a};                 // a tap that is on
        static constexpr Tone node_route{0x1e453f, 0x63313b, 0x5e2731};           // on the selected tap's route; its time tag
        static constexpr Tone node_outline{0x98b6cf, 0xc8c4eb, 0xcbc6e0};
        static constexpr Tone node_outline_off{0x637685, 0x837a92, 0x7d7893};
        static constexpr Tone node_glow{0xff744a, 0xff744a, 0xe24a3b};            // the selected tap
        static constexpr Tone button{0x24323e, 0x332f47, 0x302d4a};               // Connect, Fit, Host sync
        static constexpr Tone fit_on{0x235149, 0x63333b, 0x5e2731};               // Fit while short delays are fitted
        static constexpr Tone clear_solo{0x453625, 0x453625, 0x453625};
        static constexpr Tone clear_solo_hot{0x674e2c, 0x674e2c, 0x674e2c};
        // the tap panel
        static constexpr Tone solo_idle{0x293643, 0x353047, 0x302d4a};
        static constexpr Tone solo_hot{0x594629, 0x594629, 0x594629};
        static constexpr Tone switch_off{0x485a68, 0x524960, 0x575272};           // On/Off
        static constexpr Tone pick{0x10171f, 0x141320, 0x14121e};                 // tap keys 1-8
        static constexpr Tone page{0x111921, 0x181623, 0x1a1828};                 // Filters, Modulation, Routing
        static constexpr Tone page_on{0x284944, 0x572e38, 0x5e2731};
        static constexpr Tone card{0x141d26, 0x1c1a2b, 0x1f1d31};                 // value cards
        static constexpr Tone card_held{0x24534f, 0x60323d, 0x66282f};            // a card being dragged
        static constexpr Tone slider_track{0x40515f, 0x5a526b, 0x57527c};
        // the footer (Matrix's counterpart is in MatrixFinish)
        static constexpr Tone footer_held{0x23514c, 0x583143, 0x5e2733};          // a value being dragged
        static constexpr Tone sync_on{0x1a7063, 0x98402e, 0xae342d};              // Host sync on
        static constexpr Tone sync_label{0xffffff, 0xffffff, 0xffffff};               // Host sync on: its label
        static constexpr Tone sync_on_text{0xc7f4e3, 0xffe4cc, 0xffe1dc};
    };
    using Mod = ModernFinish;
    /// A Modern tone in the look shown: Atavachron, Dusk or mint.
    unsigned Toned(Tone tone) const { return Cover() ? tone.cover : Dusk() ? tone.dusk : tone.mint; }

    void CompareButtons() {
        auto& g = graphics_;
        for (int tool = SideA; tool <= LockMenu; ++tool) {
            const RECT r = ToolBox(tool);
            const bool hot = hover_.spot == Spot::Toolbar && hover_.action == tool;
            const bool active = ToolActive(tool), enabled = ToolEnabled(tool);
            const bool arrow = tool == Undo || tool == Redo;
            if constexpr (Vintage) {
                PedalKey(r, ToolName(tool), hot && enabled, active ? Pedal::key_selected : 0, enabled);
            } else {
                const unsigned fill = active ? Colours().accent : hot && enabled ? Colours().hover : Colours().panel;
                g.Block(r, fill, 6);
                const unsigned ink = !enabled ? Colours().tool_text_off : active ? Colours().tool_text_active
                                   : hot ? Colours().accent : Colours().bright;
                g.Label(r, ToolName(tool), arrow ? V::Title : V::Strong, ink);
            }
        }
    }
    void PaintTools() {
        face_ = V::UiCell;
        for (int tool = Wide ? SideA : Tools; tool <= (Wide ? LockMenu : Tools); ++tool) {
            const RECT box = ToolBox(tool);
            const bool hot = hover_.spot == Spot::Toolbar && hover_.action == tool;
            const bool lit = Wide ? ToolActive(tool) : plugin_.Locks() != 0;
            VFill(box, hot ? UnderMousePaperColour() : lit ? ChosenPaperColour() : ListPaperColour());
            VFrame(box, lit ? AmberInkColour() : EdgeColour());
            VWrite(ToolName(tool), box, !ToolEnabled(tool) ? DimInkColour() : lit ? AmberInkColour() : TempoInkColour(), kCentred);
        }
    }

    void WideTop() {
        auto& g = graphics_;
        const int heights[] = {16, 30, 22, 12};
        for (int i = 0; i < 4; ++i) {
            const int x = 19 + 7 * i, h = heights[i] / 2;
            g.Block(Box(x, 31 - h, x + 4, 31 + h), Colours().accent, 2);
        }
        g.Label(Box(46, 9, 148, 22), L"ARCANE HARMONICS", V::Maker, Colours().muted);
        g.Label(Box(46, 21, 148, 51), L"Atavachron", V::Brand, Colours().bright);
        CompareButtons();
        const int place = plugin_.shown_place();
        const auto key = [&](RECT r, Spot spot, const wchar_t* label, unsigned ink) {
            g.Block(r, hover_.spot == spot ? Colours().hover : Colours().panel, 6);
            g.Label(r, label, V::Strong, ink);
        };
        key(PreviousBox(), Spot::Previous, L"\u276e", place ? Colours().bright : Colours().quiet);
        key(NextBox(), Spot::Next, L"\u276f", place < kPlaces - 1 ? Colours().bright : Colours().quiet);
        g.Block(NameBox(), hover_.spot == Spot::Name || list_open_ ? Colours().hover : Colours().panel, 6);
        wchar_t text[64];
        plugin_.DraftNumber(place, text, 64);
        g.Label(Box(217, 12, 255, 50), text, V::Strong, Colours().accent);
        if (plugin_.edited(place)) {
            g.Label(Box(251, 12, 263, 50), L"*", V::Header, Colours().edited_star);
        }
        const std::wstring name = plugin_.DraftName(place);
        const auto split = name.find(L" - ");
        const auto display = split == std::wstring::npos ? name : name.substr(0, split);
        g.Label(Box(266, 12, 456, 50), display.empty() ? L"(empty)" : display.c_str(), V::Strong, Colours().bright, V::Left);
        g.Label(Box(455, 12, 476, 50), list_open_ ? L"\u25b4" : L"\u25be", V::Strong, Colours().muted);
        const bool bypass = !Unpack(state_.pedal_state).effect_on;
        const int step = plugin_.shown_level();
        char db[32];
        LevelText(step, db, sizeof(db));
        PutText(text, db);
        g.Block(LevelBox(), hover_.spot == Spot::Level || drag_ == Drag::Level ? Colours().hover : Colours().panel, 6);
        g.Label(Box(797, 12, 889, 27), bypass ? L"BYPASSED" : L"OUTPUT", V::Caption, Colours().muted);
        g.Label(Box(797, 26, 889, 46), text, V::Strong, bypass ? Colours().quiet : Colours().bright);
        g.Block(Box(798, 46, 888, 49), Colours().rule, 1);
        g.Block(Box(798, 46, 798 + (step + 1) * 90 / kLevelSteps, 49), bypass ? Colours().quiet : Colours().accent, 1);
        int count = 0;
        for (int control = 0; control < kControls; ++control) {
            if (plugin_.assignment(control).target != ud::ControlTarget::Off) {
                ++count;
            }
        }
        WideFormat(text, 64, count ? L"Macros %d" : L"Macros", count);
        key(ControlsButton(), Spot::ControlsButton, text, Strip() || count ? Colours().accent : Colours().bright);
        if (Matrix) {
            g.Block(ViewButton(), hover_.spot == Spot::ViewButton ? Colours().view_hover : Colours().bright, 6);
            g.Label(ViewButton(), L"View   Matrix  \u25be", V::Strong, Colours().view_text);
        } else {
            key(ViewButton(), Spot::ViewButton, Modern ? L"View  Modern  \u25be" : L"View   Wide  \u25be", Colours().accent);
        }
    }

    void WideMap() {
        auto& g = graphics_;
        const GraphFrame frame = FitGraph();
        const GraphNodes nodes = DrawnNodes(frame);
        const int focus = TalkedAbout();
        const int left = static_cast<int>(frame.left), right = static_cast<int>(frame.right);
        const int top = static_cast<int>(frame.top), bottom = static_cast<int>(frame.bottom);
        g.Block(GraphBox(), Colours().surface, 9);
        const wchar_t* const pan[] = {L"L10", L"L5", L"C", L"R5", L"R10"};
        for (int i = 0; i < 5; ++i) {
            const int x = left + (right - left) * i / 4;
            g.Stroke(x, top, x, bottom, i == 2 ? WideFinish::grid_centre : WideFinish::grid);
            g.Label({x - Px(24), Px(64), x + Px(24), Px(86)}, pan[i], V::Caption, Colours().quiet);
        }
        double last = bottom + Px(24);
        for (int ms : {0, 10, 30, 100, 300, 1000, 3000, 10000}) {
            const int y = static_cast<int>(bottom - Rise(ms, frame.longest_ms) * (bottom - top));
            if (y < top || last - y < Px(18)) {
                continue;
            }
            wchar_t caption[24];
            WideFormat(caption, 24, ms < 1000 ? L"%d ms" : L"%d s", ms < 1000 ? ms : ms / 1000);
            g.Label({Px(18), y - Px(10), left - Px(18), y + Px(10)}, caption, V::Caption, Colours().quiet, V::Right);
            g.Stroke(left, y, right, y, ms == 0 ? WideFinish::grid_zero : WideFinish::grid_line);
            last = y;
        }
        PaintBloomPlate(frame);
        bool route[ud::kBands] = {};
        int chain[ud::kBands] = {}, n = 0;
        for (int i = focus; i >= 0 && !route[i] && n < ud::kBands; i = nodes.parent[i]) {
            route[i] = true;
            chain[n++] = i;
        }
        // Non-selected paths first. A real break in a CONNECT ring always wins over the highlight.
        bool tray = false;
        for (int priority : {0, 1}) {
            for (int i = 0; i < ud::kBands; ++i) {
                tray = tray || nodes.tray[i];
                if (nodes.tray[i] || route[i] != (priority == 1)) {
                    continue;
                }
                const int p = nodes.parent[i];
                const int head = ud::GroupHead(state_.seen.patch, i);
                const auto& band = state_.seen.patch.band[i];
                const unsigned ink = nodes.opened[i] ? WideFinish::link_opened : route[i] ? Colours().accent : band.on ? WideFinish::link : Colours().quiet;
                VectorCanvas::Bent loop{};
                if (LinkLoop(frame, nodes, i, loop)) {
                    g.LoopLink(loop, ink, route[i] ? 2.2f : 1.35f, nodes.opened[i] || !band.on, true);
                } else {
                    g.Link(p < 0 ? frame.in_x() : nodes.x[p], p < 0 ? frame.in_y() : nodes.y[p], nodes.x[i], nodes.y[i],
                           ink, route[i] ? 2.2f : 1.35f, nodes.opened[i] || !band.on, true, LinkBend(nodes, i));
                }
                if (i != head && !nodes.tray[head]) {
                    g.Link(nodes.x[head], nodes.y[head], nodes.x[i], nodes.y[i], WideFinish::group_link, 1.3f, true, false);
                }
            }
        }
        if (tray) {
            g.Label(Box(20, 247, 46, 275), L"Off", V::Caption, Colours().quiet);
        }
        PaintBloomMarks(nodes);
        const unsigned mask = plugin_.solo();
        for (int pass : {0, 1}) {                   // the selected tap last: it lies on top where circles touch
            for (int i = 0; i < ud::kBands; ++i) {
                if ((focus == i) != (pass == 1) || !DrawnAlone(nodes, i)) {
                    continue;
                }
                const auto& band = state_.seen.patch.band[i];
                const int x = static_cast<int>(nodes.x[i] + 0.5), y = static_cast<int>(nodes.y[i] + 0.5);
                const int count = StackCount(nodes, i);
                const float k = static_cast<float>(graph::StackRadius(1.0, count));
                const bool picked = focus == i;
                const unsigned outline = picked || route[i] ? Colours().accent : band.on ? WideFinish::node_outline : WideFinish::node_outline_off;
                if (count > 1) {                    // a stack: the edge of a second circle behind
                    const int edge = static_cast<int>(4 * host_.Scale() + 0.5);
                    g.Disc(x + edge, y - edge, 11.6f * k, WideFinish::node);
                    g.Disc(x + edge, y - edge, 11.6f * k, WideFinish::node_outline, 1.35f);
                }
                g.Disc(x, y, 11.6f * k, picked && band.on ? Colours().accent : route[i] && band.on ? WideFinish::node_route : band.on ? WideFinish::node : Colours().surface);
                g.Disc(x, y, 11.6f * k, outline, 1.35f);
                if (picked || (band.on && band.feedback > 0 && ud::GroupHead(state_.seen.patch, i) == i)) {
                    g.Disc(x, y, 14.4f * k, picked ? Colours().accent : WideFinish::feedback_ring, 0.85f + 0.15f * band.feedback);
                }
                if (mask & (1u << i)) {
                    g.Disc(x, y, 14.5f * k, Colours().solo, 2.3f);
                }
                wchar_t number[24];
                StackLabel(nodes, i, number, 24);
                const int half = static_cast<int>(Px(12) * k);
                g.Label({x - half, y - half, x + half, y + half}, number, count > 1 ? V::Caption : V::Strong,
                        picked && band.on ? Colours().surface : band.on ? Colours().bright : outline);
            }
        }
        const bool connect = drag_ == Drag::Connect;
        g.Block(InBox(frame), connect && Inside(InBox(frame), mouse_x_, mouse_y_) ? WideFinish::in_connecting : WideFinish::in_box, 5);
        g.Label(InBox(frame), L"IN", V::Caption, Colours().bright);
        if (connect) {
            g.Link(nodes.x[drag_band_], nodes.y[drag_band_], mouse_x_, mouse_y_, Colours().bright, 1.75f, true, true);
        }
        if (plugin_.tooltips() && hover_.spot == Spot::Solo) {
            const wchar_t* help = !SoloAvailable(hover_.band) ? L"Enable the tap and effect to audition"
                : L"Solo: click     Add / remove: Shift + click     Clear: Esc";
            g.Label(Box(466, 247, 802, 275), help, V::Caption, Colours().solo, V::Right);
        } else if (plugin_.tooltips()) {
            g.Label(Box(477, 247, 802, 275), L"Drag: time / pan     Shift: connect     Double-click: on / off", V::Caption, Colours().muted, V::Right);
        }
        g.Block(Box(818, 62, 1104, 278), Colours().panel, 9);
        const auto& band = state_.seen.patch.band[focus];
        const int head = ud::GroupHead(state_.seen.patch, focus);
        const int end = ud::GroupEnd(state_.seen.patch, head);
        wchar_t text[96], time[32], arrival[32];
        WideFormat(text, 96, L"TAP  0%d%ls", focus + 1, band.on ? L"" : L"   /   OFF");
        g.Label(Box(838, 65, 962, 91), text, V::Strong, Colours().accent, V::Left);
        if (end > head) {
            WideFormat(text, 96, L"GROUP  %d-%d", head + 1, end + 1);
        } else if (!state_.running) {
            WideFormat(text, 96, L"NO AUDIO");
        } else {
            WideFormat(text, 96, L"%.1f kHz", state_.rate / 1000.0);
        }
        g.Label(Box(955, 65, 1084, 91), text, V::Caption, Colours().quiet, V::Right);
        std::wstring route_name = L"IN";
        for (int i = n - 1; i >= 0; --i) {
            route_name += L" \u2192 ";
            route_name += static_cast<wchar_t>(L'1' + chain[i]);
        }
        g.Label(Box(838, 90, 1094, 112), route_name.c_str(), n > 6 ? V::Caption : V::Strong, Colours().bright, V::Left);
        ValueText(Field::Time, static_cast<float>(nodes.arrival_ms[focus]), arrival, 32);
        ValueText(Field::Time, static_cast<float>(nodes.heard_ms[focus]), time, 32);
        WideFormat(text, 96, L"%ls ms", arrival);
        g.Label(Box(837, 111, 988, 146), text, V::Large, Colours().accent, V::Left);
        WideFormat(text, 96, L"+%ls ms", time);
        g.Label(Box(975, 109, 1085, 129), text, V::Caption, Colours().bright, V::Right);
        WideFormat(text, 96, L"Tap %.1f%%", static_cast<double>(band.tap));
        g.Label(Box(975, 127, 1085, 146), text, V::Caption, Colours().muted, V::Right);
        wchar_t balance[16];
        ValueText(Field::Pan, band.pan, balance, 16);
        WideFormat(text, 96, L"Pan %ls     FB %.1f     Level %.1f", balance,
                      static_cast<double>(state_.seen.patch.band[head].feedback), static_cast<double>(band.level));
        g.Label(Box(838, 147, 1094, 172), nodes.opened[focus] ? L"CONNECT ring opened at IN" : text,
                V::Strong, nodes.opened[focus] ? WideFinish::opened_text : Colours().muted, V::Left);
        g.Block(Box(837, 177, 1084, 178), Colours().rule);
    }

    // Both tables use the same units, grouped values and musical note names.
    void TapText(int i, Field field, float v, int note, wchar_t (&text)[32]) const {
        const auto& patch = state_.seen.patch;
        CellText(patch, i, field, text, 32);
        if (note) {
            WideFormat(text, 32, L"%ls", kNotes[note - 1].name);
        } else if (field == Field::Pan && text[0] == L'r') {
            text[0] = L'R';
        } else if (field == Field::Phase) {
            WideFormat(text, 32, L"%ls", v >= 0.5f ? L"Reverse" : L"Normal");
        } else if (field == Field::Input) {
            WideFormat(text, 32, L"%ls", v >= 0.5f ? L"On" : L"Off");
        } else if (field == Field::Wave) {
            const wchar_t* wave[] = {L"Sine", L"Triangle", L"Saw up", L"Saw down"};
            WideFormat(text, 32, L"%ls", wave[Within(Whole(v), 0, 3)]);
        } else if (field == Field::Connect && Whole(v) == 0) {
            WideFormat(text, 32, L"IN");
        } else if (field == Field::LowCut || field == Field::HighCut) {
            if (v == 0) {
                WideFormat(text, 32, L"Off");
            }
        }
    }

    void WideGrid() {
        auto& g = graphics_;
        g.Block(Box(16, kGridTop, 1104, 631), Colours().surface, 7);
        const wchar_t* const labels[kGridRows] = {
            L"Time   ms", L"Low cut", L"High cut", L"Feedback", L"Tap   %", L"Speed", L"Depth", L"Pan",
            L"Level", L"Connect", L"Group", L"Sync", L"Wave", L"Phase", L"Input"
        };
        const int selected = state_.selected_band;
        const auto& patch = state_.seen.patch;
        const auto stored = plugin_.Stored(state_.seen.place);
        const unsigned mask = plugin_.solo();
        if (mask) {
            g.Block(SoloClearBox(), hover_.spot == Spot::ClearSolo ? WideFinish::clear_solo_hot : WideFinish::clear_solo, 5);
            g.Label(SoloClearBox(), L"CLEAR SOLO", V::Caption, Colours().solo);
        } else {
            g.Label(Box(32, 286, 144, 316), L"TAP MATRIX", V::Caption, Colours().muted, V::Left);
        }
        for (int i = 0; i < ud::kBands; ++i) {
            const RECT column = HeaderCell(i);
            if (selected == i) {
                g.Block({column.left, column.top, column.right, Px(631)}, WideFinish::column, 5);
            }
            // Only the numbered button stops at Solo; the selection spans the entire tap.
            RECT cap = column;
            RECT solo = SoloCell(i);
            cap.right = solo.left;
            const int x = (cap.left + cap.right) / 2;
            const bool audition = (mask & (1u << i)) != 0;
            const bool on = patch.band[i].on;
            g.Block({cap.left, cap.top + Px(4), cap.left + 1, Px(631)}, Colours().rule);
            InflateRect(&cap, -Px(4), -Px(3));
            const bool hot = hover_.spot == Spot::Header && hover_.band == i;
            g.Block(cap, hot ? WideFinish::cap_hot : selected == i ? WideFinish::cap_selected : WideFinish::cap, 4);
            g.Disc(x - Px(17), (cap.top + cap.bottom) / 2, 3.1f, on ? Colours().accent : Colours().quiet, on ? 0 : 1);
            wchar_t text[8];
            WideFormat(text, 8, L"0%d", i + 1);
            cap.left += Px(11);
            g.Label(cap, text, V::Strong, audition ? Colours().solo : on ? Colours().bright : Colours().muted);
            const bool ready = SoloAvailable(i);
            const bool hot_solo = ready && hover_.spot == Spot::Solo && hover_.band == i;
            solo.top += Px(3);
            solo.bottom -= Px(3);
            solo.right -= Px(4);
            g.Block(solo, audition ? Colours().solo : hot_solo ? WideFinish::solo_hot : ready ? WideFinish::solo_ready : WideFinish::solo_off, 4);
            g.Label(solo, L"S", V::Strong, audition ? WideFinish::solo_text_on : hot_solo ? Colours().solo : ready ? WideFinish::solo_text : WideFinish::solo_text_off);
        }
        for (int row = 0; row < kGridRows; ++row) {
            const Field field = kRows[row];
            const bool core = field == Field::Time || field == Field::Feedback || field == Field::Pan || field == Field::Level;
            RECT label = RowBox(row);
            if (row == 5 || row == 9) {
                g.Block({label.left, label.top, label.right, label.top + 1}, Colours().rule);
            }
            if (core) {
                g.Block({Px(18), label.top + Px(4), Px(21), label.bottom - Px(4)}, Colours().accent, 1);
            }
            label.left = Px(32);
            label.right = Px(143);
            g.Label(label, labels[row], core ? V::Strong : V::Regular, core ? Colours().bright : Colours().muted, V::Left);
            for (int i = 0; i < ud::kBands; ++i) {
                const auto cell = CellBox(row, i);
                const bool over = hover_.spot == Spot::Cell && hover_.band == i && hover_.field == field;
                const bool held = (drag_ == Drag::Value || drag_ == Drag::Choice || drag_ == Drag::Note)
                                  && drag_band_ == i && drag_field_ == field;
                if (held || over) {
                    g.Block(cell, held ? WideFinish::cell_held : Colours().hover, 3);
                }
                const int owner = OwnerOf(patch, i, field);
                const int note = NoteShownAt(i, field);
                const bool on = patch.band[i].on;
                const int control = plugin_.ControlOf(patch, i, field);
                const float v = ValueOf(patch, i, field);
                const bool edited = ValueOf(stored, i, field) != v;
                wchar_t text[32];
                TapText(i, field, v, note, text);
                const bool dim = owner != i || !on;
                const unsigned ink = over || held ? Colours().bright : dim ? Colours().quiet : note ? Colours().accent : edited ? WideFinish::value_edited
                                     : i == selected && core ? Colours().accent : core ? Colours().bright : WideFinish::value;
                RECT value = cell;
                const int cy = (cell.top + cell.bottom) / 2;
                if (control >= 0) {
                    g.Block({cell.left + Px(3), cell.top + Px(4), cell.left + Px(6), cell.bottom - Px(4)}, Colours().accent, 1);
                }
                if (core) {
                    const auto bar = TapBar(cell, field, i);
                    const int x = bar.left, length = bar.right - bar.left;
                    const float amount = field == Field::Time ? std::log1p(v) / std::log1p(Longest(i))
                                        : field == Field::Pan ? (v + 10.0f) / 20.0f : v / 10.0f;
                    const int at = x + static_cast<int>(length * WithinF(amount, 0.0f, 1.0f) + 0.5f);
                    const unsigned tint = dim ? WideFinish::bar_dim : i == selected || over ? Colours().accent : WideFinish::bar;
                    g.Stroke(x, cy, x + length, cy, WideFinish::bar_track, 2.5f);
                    if (field == Field::Pan) {
                        g.Stroke(x + length / 2, cy - Px(4), x + length / 2, cy + Px(4), Colours().quiet);
                        g.Disc(at, cy, 3.1f, tint);
                    } else {
                        g.Stroke(x, cy, at, cy, tint, 2.5f);
                    }
                    value.left = cell.left + Px(48);
                    value.right -= Px(10);
                }
                g.Label(value, text, core ? V::Strong : V::Regular, ink);
                if (field == Field::Time && owner == i) {
                    const int timed = TimeControlOf(i);
                    if (timed >= 0) {
                        const float proportion = state_.seen.time_scale[plugin_.assignment(timed).band - 1];
                        g.Stroke(cell.left + Px(5), cell.bottom - Px(1), cell.left + Px(5) + Px(110) * proportion,
                                 cell.bottom - Px(1), Colours().accent, 1.5f);
                    }
                }
            }
        }
    }

    // Matrix: larger cells, no graph. Header and cell rectangles also define the clickable targets.
    void MatrixGrid() {
        auto& g = graphics_;
        const auto& patch = state_.seen.patch;
        const auto stored = plugin_.Stored(state_.seen.place);
        const int selected = state_.selected_band;
        const unsigned mask = plugin_.solo();
        constexpr unsigned teal = MatrixFinish::teal, orange = MatrixFinish::orange, wash = MatrixFinish::wash;
        const wchar_t* const labels[kGridRows] = {
            L"Time", L"Tap", L"Level", L"Pan", L"Feedback", L"Low cut", L"High cut",
            L"Speed", L"Depth", L"Wave", L"Sync", L"Phase", L"Connect", L"Group", L"Input"
        };
        g.Block(Box(15, 65, 1105, 584), Colours().rule, 10);
        g.Block(Box(16, 66, 1104, 583), Colours().surface, 9);
        if (mask) {
            RECT clear = SoloClearBox();
            InflateRect(&clear, -Px(6), -Px(3));
            g.Block(clear, hover_.spot == Spot::ClearSolo ? MatrixFinish::clear_solo_hot : MatrixFinish::clear_solo, 5);
            g.Label(clear, L"CLEAR SOLO", V::Strong, MatrixFinish::clear_solo_text);
        } else {
            g.Label(Box(35, 66, 188, 110), L"Tap matrix", V::Header, Colours().bright, V::Left);
        }
        for (int i = 0; i < ud::kBands; ++i) {
            RECT cap = HeaderCell(i);
            RECT solo = SoloCell(i);
            const bool picked = selected == i;
            const bool playing = (mask & (1u << i)) != 0;
            const bool on = patch.band[i].on;
            const bool hot = hover_.spot == Spot::Header && hover_.band == i;
            const bool hot_solo = hover_.spot == Spot::Solo && hover_.band == i;
            const bool ready = SoloAvailable(i);
            const RECT column = {cap.left + Px(2), cap.top + Px(5), cap.right - Px(2), Px(578)};
            if (picked) {
                g.Block(column, wash, 6);
            }
            if (!on) {                              // off: the whole column greys and is hatched, under its values
                if (!picked) {
                    g.Block(RECT{column.left, cap.bottom, column.right, column.bottom}, MatrixFinish::off_column, 6);
                }
                g.PushClip(RECT{column.left, cap.bottom, column.right, column.bottom});
                const int height = static_cast<int>(column.bottom - cap.bottom);
                for (int x = static_cast<int>(column.left) - height; x < column.right; x += Px(9)) {
                    g.Stroke(x, column.bottom, x + height, cap.bottom, picked ? MatrixFinish::bar_track_picked : MatrixFinish::off_hatch, 1.0f);
                }
                g.PopClip();
            }
            if (i != 0) {
                g.Block({cap.left, cap.bottom, cap.left + 1, Px(572)}, MatrixFinish::column_rule);
            }
            cap.right = solo.left;
            InflateRect(&cap, -Px(4), -Px(5));
            const unsigned background = picked ? (hot ? MatrixFinish::orange_hot : orange) : hot ? MatrixFinish::cap_hot : on ? MatrixFinish::cap_on : MatrixFinish::cap_off;
            g.Block(cap, background, 5);
            if (!on && !picked) {
                g.Frame(cap, MatrixFinish::cap_off_edge, 1, 5);
            }
            const int x = (cap.left + cap.right) / 2;
            g.Disc(x - Px(16), (cap.top + cap.bottom) / 2, 3.7f, picked ? MatrixFinish::cap_text_picked : on ? teal : Colours().quiet, on ? 0 : 1.2f);
            wchar_t count[8];
            WideFormat(count, 8, L"0%d", i + 1);
            cap.left += Px(13);
            g.Label(cap, count, V::Header, picked ? MatrixFinish::cap_text_picked : on ? Colours().bright : Colours().muted);
            solo.top += Px(5);
            solo.bottom -= Px(5);
            solo.right -= Px(4);
            g.Block(solo, playing ? MatrixFinish::solo_on : hot_solo && ready ? MatrixFinish::solo_hot : ready ? MatrixFinish::solo_ready : MatrixFinish::solo_off, 5);
            g.Label(solo, L"S", V::Strong, playing ? MatrixFinish::solo_text_on : ready ? Colours().muted : MatrixFinish::solo_text_off);
        }
        for (int row = 0; row < kGridRows; ++row) {
            const Field field = kRows[row];
            const RECT area = RowBox(row);
            const wchar_t* category = row == 0 ? L"TAPS" : row == 5 ? L"TONE" : row == 7 ? L"MOD" : row == 12 ? L"LINK" : nullptr;
            if (category) {
                if (row) {
                    g.Block({Px(32), area.top - Px(3), Px(1088), area.top - Px(3) + 1}, Colours().rule);
                }
                g.Label({Px(35), area.top, Px(87), area.bottom}, category, V::Caption, Colours().accent, V::Left);
            }
            g.Label({Px(93), area.top, Px(180), area.bottom}, labels[row], V::Strong, Colours().bright, V::Left);
            if (row < 2) {
                g.Label({Px(151), area.top, Px(178), area.bottom}, row ? L"%" : L"ms", V::Caption, Colours().muted, V::Right);
            }
            for (int i = 0; i < ud::kBands; ++i) {
                RECT cell = CellBox(row, i);
                const bool over = hover_.spot == Spot::Cell && hover_.band == i && hover_.field == field;
                const bool held = (drag_ == Drag::Value || drag_ == Drag::Choice || drag_ == Drag::Note)
                                  && drag_band_ == i && drag_field_ == field;
                const bool picked = i == selected;
                const bool dim = !patch.band[i].on || OwnerOf(patch, i, field) != i;
                const float value = ValueOf(patch, i, field);
                const int note = NoteShownAt(i, field);
                const int control = plugin_.ControlOf(patch, i, field);
                const bool edited = value != ValueOf(stored, i, field);
                const int cy = (cell.top + cell.bottom) / 2;
                const int cx = (cell.left + cell.right) / 2;
                if (over || held) {
                    g.Block(cell, held ? MatrixFinish::cell_held : Colours().hover, 4);
                    if (held) {
                        g.Block({cell.left, cell.bottom - Px(2), cell.right, cell.bottom}, orange);
                    }
                }
                if (control >= 0) {
                    g.Block({cell.left + Px(4), cell.top + Px(6), cell.left + Px(7), cell.bottom - Px(6)}, teal, 1);
                }
                if (edited && !note && control < 0) {
                    g.Disc(cell.right - Px(8), cy, 2, orange);
                }
                wchar_t text[32];
                TapText(i, field, value, note, text);
                if (field == Field::Connect && Whole(value) > 0) {
                    WideFormat(text, 32, L"Tap %d", Whole(value));
                }
                const unsigned ink = dim ? Colours().quiet : note ? teal : picked ? Colours().accent : row == 0 ? Colours().bright : MatrixFinish::value;
                const bool slider = Fader(field);
                if (slider) {
                    const auto bar = TapBar(cell, field, i);
                    const int x = bar.left, length = bar.right - bar.left;
                    const bool pan = field == Field::Pan;
                    const float ratio = pan ? (value + 10.0f) / 20.0f : value / 10.0f;
                    const int end = x + static_cast<int>(length * WithinF(ratio, 0.0f, 1.0f) + 0.5f);
                    const unsigned tint = dim ? MatrixFinish::bar_dim : picked ? orange : teal;
                    g.Block({x, cy - Px(2), x + length, cy + Px(2)}, picked ? MatrixFinish::bar_track_picked : MatrixFinish::bar_track, 2);
                    if (pan) {
                        g.Stroke(x + length / 2, cy - Px(5), x + length / 2, cy + Px(5), Colours().muted);
                        g.Disc(end, cy, 3.6f, tint);
                    } else if (end > x) {
                        g.Block({x, cy - Px(2), end, cy + Px(2)}, tint, 2);
                    }
                    g.Label({cell.left + Px(50), cell.top, cell.right - Px(17), cell.bottom}, text, V::Strong, ink, V::Right);
                } else if (field == Field::Input) {
                    const bool on = value >= 0.5f;
                    g.Block({cx - Px(24), cy - Px(10), cx + Px(24), cy + Px(10)},
                            picked ? MatrixFinish::choice_picked : on ? MatrixFinish::choice_on : MatrixFinish::choice_off, 5);
                    g.Label(cell, text, V::Strong, dim ? Colours().muted : picked ? Colours().accent : on ? MatrixFinish::choice_text_on : Colours().muted);
                } else if ((field == Field::LowCut || field == Field::HighCut) && std::wcscmp(text, L"Off") == 0) {
                    // a filter off: a chip, so that it reads as a state and not as a value
                    g.Block({cx - Px(22), cy - Px(9), cx + Px(22), cy + Px(9)}, picked ? MatrixFinish::filter_off_picked : MatrixFinish::filter_off, 5);
                    g.Label(cell, text, V::Strong, picked ? Colours().accent : Colours().muted);
                } else {
                    g.Label(cell, text, row == 0 ? V::Header : picked ? V::Strong : V::Regular, ink);
                }
                if (field == Field::Time && OwnerOf(patch, i, field) == i) {
                    const int scaled = TimeControlOf(i);
                    if (scaled >= 0) {
                        const float scale = state_.seen.time_scale[plugin_.assignment(scaled).band - 1];
                        const int x = cell.left + Px(8);
                        g.Stroke(x, cell.bottom - Px(2), x + Px(kCellWidth - 16) * scale, cell.bottom - Px(2), teal, 2);
                    }
                }
            }
        }
    }

    // Per-window visual pulses. Peak detection follows the actual delay-line input, but motion is
    // deliberately slower than a short delay. Keep the pulse speed fixed through a live Time edit.
    struct Flight {
        unsigned serial = 0;
        int head = -1, source = -2;
        std::uint64_t updated = 0, last_signal = 0;
        float duration = 0, strength = 0, phase = 0;
    };
    Flight flight_[ud::kBands] = {};
    bool moving_ = false;

    void ResetFlow() {
        for (int i = 0; i < ud::kBands; ++i) {
            flight_[i] = Flight{};
            flight_[i].serial = plugin_.flow()[ud::GroupHead(state_.seen.patch, i)].serial;
        }
        moving_ = false;
    }

    void AdvanceFlow(bool place_changed) {
        auto& meter = plugin_.flow();
        const bool was_moving = moving_;
        const bool enabled = meter.Enabled() && !plugin_.shown_bypass();
        if (!enabled || place_changed) {
            if (was_moving || place_changed) {
                ResetFlow();
            }
            if (meter.Enabled()) {
                meter.Update();                         // discard peaks belonging to the previous patch
                ResetFlow();
            }
        } else {
            meter.Update();
            const auto& patch = state_.seen.patch;
            const std::uint64_t now = NowMs();
            moving_ = false;
            for (int i = 0; i < ud::kBands; ++i) {
                auto& f = flight_[i];
                const int head = ud::GroupHead(patch, i);
                const int source = patch.band[head].connect;
                const auto& sample = meter[head];
                if (!patch.band[i].on || !patch.band[head].input_on ||
                    (f.head >= 0 && (f.head != head || f.source != source))) {
                    f = Flight{};
                    f.serial = sample.serial;
                    continue;
                }
                f.head = head;
                f.source = source;
                const bool heard = sample.serial != f.serial;
                f.serial = sample.serial;
                if (heard) {
                    f.last_signal = now;
                }
                // Integrate only the elapsed interval. A live speed edit never moves an existing pulse backwards.
                if (f.duration > 0) {
                    f.phase += static_cast<float>(now - f.updated) * (plugin_.motion().speed * 0.01f) / f.duration;
                }
                f.updated = now;
                if (heard && (!f.duration || f.phase >= 1.0f)) {
                    const double ms = GroupMs(state_.seen, i) * patch.band[i].tap / 100.0;
                    f.duration = WithinF(450.0f + 32.0f * static_cast<float>(std::sqrt(ms)), 460.0f, 1560.0f);
                    f.phase = 0;
                    f.strength = sample.strength;
                } else if (heard) {
                    f.strength += 0.35f * (sample.strength - f.strength);
                } else if (f.phase >= 1.0f || now - f.last_signal > 1080) {
                    f.duration = 0;
                }
                if (f.duration > 0) {
                    moving_ = true;
                }
            }
        }
        if ((moving_ || was_moving) && host_.Shown()) {
            const RECT plot = Box(72, 132, 713, 459);
            host_.Invalidate(&plot);
        }
    }

    /// Atavachron's map: the album's angular planes and its time disc, faint, under the grid - its colours, not its
    /// picture.
    void CoverFacets() {
        auto& g = graphics_;
        const auto shape = [&](std::initializer_list<POINT> design, unsigned colour, float opacity) {
            POINT points[8] = {};
            int count = 0;
            for (const POINT& p : design) {
                if (count < 8) {
                    points[count++] = POINT{Px(p.x), Px(p.y)};
                }
            }
            g.Opacity(opacity);
            g.Polygon(points, count, colour);
        };
        shape({{420, 62}, {700, 62}, {726, 88}, {726, 330}}, 0xc9c4cf, 0.045f);             // a plane falling from the top right
        shape({{18, 400}, {300, 578}, {30, 578}, {18, 566}}, 0xc9c4cf, 0.035f);             // and one rising at the bottom left
        shape({{530, 62}, {566, 62}, {290, 578}, {254, 578}}, 0x4f62b8, 0.05f);             // a blue shard across
        g.Opacity(0.07f);
        g.Disc(Px(548), Px(300), 168.0f, 0xc9c4cf, 1.2f);                                   // the time disc
        g.Opacity(0.035f);
        g.Disc(Px(548), Px(300), 166.0f, 0x4f62b8);
        g.Opacity(1.0f);
    }

    // Selection stays pinned while the mouse travels to the inspector; hover only previews a node.
    void ModernMap() {
        auto& g = graphics_;
        const auto& patch = state_.seen.patch;
        const int focus = state_.selected_band;
        const GraphFrame frame = FitGraph();
        const GraphNodes nodes = DrawnNodes(frame);
        const int left = static_cast<int>(frame.left), right = static_cast<int>(frame.right);
        const int top = static_cast<int>(frame.top), bottom = static_cast<int>(frame.bottom);
        const unsigned mask = plugin_.solo();
        int count = 0;
        bool tray = false;
        for (int i = 0; i < ud::kBands; ++i) {
            count += patch.band[i].on ? 1 : 0;
            tray = tray || nodes.tray[i];
        }
        g.Block(Box(16, 62, 726, 580), Colours().surface, 11);
        if (Dusk()) {
            g.Bloom(Px(358), Px(401), Px(337), Px(139), Toned(Mod::map_glow), 0.12f);
        }
        if (Cover()) {
            CoverFacets();
        }
        wchar_t text[96];
        g.Label(Box(36, 73, 195, 109), L"Arrival map", V::Title, Colours().bright, V::Left);
        WideFormat(text, 96, L"%d / 8 active", count);
        g.Label(Box(172, 76, 390, 109), wiring_ ? L"Pick a source or IN" : text, V::Strong, wiring_ ? Colours().accent : Colours().muted, V::Left);
        if (mask) {
            g.Block(SoloClearBox(), hover_.spot == Spot::ClearSolo ? Toned(Mod::clear_solo_hot) : Toned(Mod::clear_solo), 6);
            g.Label(SoloClearBox(), L"Clear Solo", V::Strong, Colours().solo);
        }
        g.Block(ConnectBox(), wiring_ ? Colours().accent : hover_.spot == Spot::Wire ? Colours().hover : Toned(Mod::button), 6);
        g.Label(ConnectBox(), wiring_ ? L"Cancel" : L"Connect", V::Strong, wiring_ ? Colours().surface : Colours().bright);
        g.Block(FitBox(), fit_short_ ? Toned(Mod::fit_on) : hover_.spot == Spot::Fit ? Colours().hover : Toned(Mod::button), 6);
        g.Label(FitBox(), fit_short_ ? L"Fit  \u2713" : L"Fit", V::Strong, fit_short_ ? Colours().accent : Colours().bright);
        const wchar_t* const pan[] = {L"L10", L"L5", L"C", L"R5", L"R10"};
        for (int i = 0; i <= 20; ++i) {
            const int x = left + (right - left) * i / 20;
            if (i % 5 == 0) {
                g.Stroke(x, top, x, bottom, i == 10 ? Toned(Mod::grid_centre) : Toned(Mod::grid));
                g.Label({x - Px(22), Px(115), x + Px(22), Px(138)}, pan[i/5], V::Caption, Colours().muted);
            } else {
                for (int j = 0; j < 16; ++j) {
                    g.Disc(x, top + j * (bottom - top) / 16, 0.8f, Toned(Mod::grid_dot));
                }
            }
        }
        int last = bottom + Px(28);
        for (int ms : {0, 1, 3, 10, 30, 100, 300, 700, 1000, 3000, 6000, 10000}) {
            const int y = static_cast<int>(bottom - Rise(ms, frame.longest_ms) * (bottom - top));
            if (y < top || last - y < Px(27)) {
                continue;
            }
            WideFormat(text, 96, ms < 1000 ? L"%d ms" : L"%d s", ms < 1000 ? ms : ms / 1000);
            g.Label({Px(19), y - Px(11), left - Px(23), y + Px(11)}, text, V::Caption, Colours().muted, V::Right);
            g.Stroke(left, y, right, y, ms == 0 ? Toned(Mod::grid_zero) : Toned(Mod::grid_line));
            last = y;
        }
        const int input = static_cast<int>(frame.in_x());
        g.Stroke(input, bottom, input, InBox(frame).top, Toned(Mod::in_stem), 2);
        PaintBloomPlate(frame);
        bool route[ud::kBands] = {};
        int chain[ud::kBands] = {}, n = 0;
        for (int i = focus; i >= 0 && !route[i] && n < ud::kBands; i = nodes.parent[i]) {
            route[i] = true;
            chain[n++] = i;
        }
        for (int priority : {0, 1}) {
            for (int i = 0; i < ud::kBands; ++i) {
                if (nodes.tray[i] || route[i] != (priority == 1)) {
                    continue;
                }
                const int parent = nodes.parent[i], head = ud::GroupHead(patch, i);
                const double x = parent < 0 ? frame.in_x() : nodes.x[parent];
                const double y = parent < 0 ? frame.in_y() : nodes.y[parent];
                const unsigned ink = nodes.opened[i] ? Toned(Mod::link_opened) : route[i] ? Colours().accent : i == under_node_ ? Toned(Mod::link_hot) : Toned(Mod::link);
                const double bend = LinkBend(nodes, i);
                VectorCanvas::Bent loop{};
                const bool looped = LinkLoop(frame, nodes, i, loop);
                if (looped) {
                    const bool dotted = !patch.band[i].on || nodes.opened[i];
                    g.LoopLink(loop, ink, dotted ? 1.6f : route[i] ? 2.55f : 1.45f, dotted, true);
                } else if (!patch.band[i].on || nodes.opened[i]) {
                    g.Link(x, y, nodes.x[i], nodes.y[i], ink, 1.6f, true, true, bend);
                } else {
                    g.Route(x, y, nodes.x[i], nodes.y[i], ink, route[i] ? 2.55f : 1.45f, bend);
                }
                const auto& pulse = flight_[i];
                if (moving_ && pulse.duration && patch.band[i].on && patch.band[head].input_on && pulse.head == head
                    && pulse.source == patch.band[head].connect && !wiring_ && drag_ != Drag::Connect) {
                    g.Signal(x, y, nodes.x[i], nodes.y[i], pulse.phase, pulse.strength,
                             plugin_.motion().brightness * 0.01f, route[i], nodes.opened[i], Dusk() || Cover(), bend, looped ? &loop : nullptr);
                }
                if (head != i && !nodes.tray[head]) {
                    g.Link(nodes.x[head], nodes.y[head], nodes.x[i], nodes.y[i], Toned(Mod::group_link), 1.4f, true, false);
                }
            }
        }
        if (tray) {
            g.Label(Box(30, 457, 56, 492), L"Off", V::Caption, Colours().quiet);
        }
        const bool connecting = wiring_ || drag_ == Drag::Connect;
        g.Block(InBox(frame), connecting ? Toned(Mod::in_connecting) : Toned(Mod::in_box), 6);
        g.Label(InBox(frame), L"IN", V::Strong, connecting ? Colours().accent : Colours().bright);
        if (drag_ == Drag::Connect) {
            g.Link(mouse_x_, mouse_y_, nodes.x[drag_band_], nodes.y[drag_band_], Colours().bright, 1.8f, true, true);
        }
        PaintBloomMarks(nodes);
        for (int pass : {0, 1}) {
            for (int i = 0; i < ud::kBands; ++i) {
                const bool picked = focus == i;
                if (picked != (pass == 1) || !DrawnAlone(nodes, i)) {
                    continue;
                }
                const bool active = patch.band[i].on, solo = (mask & (1u << i)) != 0;
                const bool hot = i == under_node_ || (hover_.spot == Spot::Pick && hover_.band == i);
                const int x = static_cast<int>(nodes.x[i] + 0.5), y = static_cast<int>(nodes.y[i] + 0.5);
                const int count = StackCount(nodes, i);
                const float k = static_cast<float>(graph::StackRadius(1.0, count));
                const unsigned outline = hot ? Colours().bright : route[i] ? Colours().accent : active ? Toned(Mod::node_outline) : Toned(Mod::node_outline_off);
                if ((Dusk() || Cover()) && picked && active) {
                    g.Bloom(x, y, Px(43), Px(43), Toned(Mod::node_glow), Cover() ? 0.26f : 0.21f);
                }
                if (picked || solo) {
                    g.Disc(x, y, 19 * k, solo ? Colours().solo : outline, 1.8f);
                }
                if (count > 1) {                    // a stack: the edge of a second circle behind
                    const int edge = static_cast<int>(5 * host_.Scale() + 0.5);
                    g.Disc(x + edge, y - edge, 15 * k, Toned(Mod::node));
                    g.Disc(x + edge, y - edge, 15 * k, Toned(Mod::node_outline), 1.7f);
                }
                g.Disc(x, y, 15 * k, picked && active ? Colours().accent : route[i] ? Toned(Mod::node_route) : hot ? Colours().hover : active ? Toned(Mod::node) : Colours().surface);
                g.Disc(x, y, 15 * k, outline, 1.7f);
                wchar_t digit[24];
                StackLabel(nodes, i, digit, 24);
                const int half = static_cast<int>(Px(15) * k);
                g.Label({x - half, y - half, x + half, y + half}, digit, count > 1 ? V::Strong : V::Header,
                        picked && active ? Colours().surface : active ? Colours().bright : Colours().muted);
            }
        }
        wchar_t arrival[32], delta[32], balance[32];
        ValueText(Field::Time, static_cast<float>(nodes.arrival_ms[focus]), arrival, 32);
        ValueText(Field::Time, static_cast<float>(nodes.heard_ms[focus]), delta, 32);
        TapText(focus, Field::Pan, patch.band[focus].pan, 0, balance);
        WideFormat(text, 96, L"%ls ms", arrival);
        // Try all four corners of the node. Never hide another tap to show the readout.
        if (!nodes.tray[focus] && !connecting) {
            const int x = static_cast<int>(nodes.x[focus]), y = static_cast<int>(nodes.y[focus]);
            for (int corner : {0, 1, 2, 3}) {
                const int a = x + ((corner & 1) ? -Px(130) : Px(20));
                const int b = y + ((corner & 2) ? Px(12) : -Px(43));
                RECT tag = {a, b, a + Px(110), b + Px(31)};
                if (a < left - Px(5) || tag.right > Px(715) || b < top - Px(12) || tag.bottom > bottom + Px(10)) {
                    continue;
                }
                RECT avoid = tag;
                InflateRect(&avoid, Px(21), Px(21));
                bool blocked = false;
                for (int i = 0; i < ud::kBands; ++i) {
                    blocked = blocked || (i != focus && Inside(avoid, static_cast<int>(nodes.x[i]), static_cast<int>(nodes.y[i])));
                }
                if (!blocked) {
                    g.Block(tag, Toned(Mod::node_route), 6);
                    g.Label(tag, text, V::Header, Colours().accent);
                    break;
                }
            }
        }
        g.Block(Box(35, 498, 707, 499), Colours().rule);
        std::wstring name = L"IN";
        for (int i = n - 1; i >= 0; --i) {
            name += L" \u2192 ";
            name += static_cast<wchar_t>(L'1' + chain[i]);
        }
        const auto readout = [&](int x, int end, const wchar_t* title, const wchar_t* value, unsigned ink, bool small = false) {
            if (x > 36) {
                g.Block(Box(x - 18, 517, x - 17, 565), Colours().rule);
            }
            g.Label(Box(x, 508, end, 532), title, V::Caption, Colours().muted, V::Left);
            g.Label(Box(x, 531, end, 568), value, small ? V::Caption : V::Title, ink, V::Left);
        };
        readout(36, 277, nodes.opened[focus] ? L"SOURCE  /  RING OPENED" : L"SOURCE", name.c_str(), Colours().accent, n > 5);
        readout(457, 583, L"ARRIVAL", patch.band[focus].on ? text : L"Off", Colours().bright);
        readout(616, 712, L"PAN", balance, Colours().bright);
        wchar_t source[24];
        WideFormat(source, 24, nodes.parent[focus] < 0 ? L"FROM INPUT" : L"FROM TAP %d", nodes.parent[focus] + 1);
        WideFormat(text, 96, L"+%ls ms", delta);
        readout(301, 436, source, text, Colours().bright);
    }

    static constexpr const wchar_t* kPages[] = {L"Filters", L"Modulation", L"Routing"};
    static const wchar_t* InspectorName(Field field) {
        switch (field) {
            case Field::Time: return L"TIME";
            case Field::Tap: return L"TAP";
            case Field::Pan: return L"Pan";
            case Field::Feedback: return L"Feedback";
            case Field::Level: return L"Level";
            case Field::LowCut: return L"Low cut";
            case Field::HighCut: return L"High cut";
            case Field::Speed: return L"Speed";
            case Field::Depth: return L"Depth";
            case Field::Wave: return L"Wave";
            case Field::Sync: return L"Sync";
            case Field::Connect: return L"Source";
            case Field::Group: return L"Group";
            case Field::Input: return L"Input";
            case Field::Phase: return L"Phase";
            default: return L"";
        }
    }
    void ModernPanel() {
        auto& g = graphics_;
        const auto& patch = state_.seen.patch;
        const int focus = state_.selected_band;
        const bool enabled = patch.band[focus].on;
        const int head = ud::GroupHead(patch, focus), last = ud::GroupEnd(patch, head);
        const unsigned mask = plugin_.solo();
        const bool solo = (mask & (1u << focus)) != 0;
        wchar_t title[32];
        WideFormat(title, 32, L"Tap 0%d", focus + 1);
        g.Block(Box(738, 62, 1104, 580), Colours().panel, 11);
        g.Label(Box(756, 70, 846, 110), title, V::Title, Colours().bright, V::Left);
        if (last > head) {
            WideFormat(title, 32, L"Group %d-%d", head + 1, last + 1);
            g.Label(Box(835, 72, 928, 109), title, V::Caption, Colours().muted, V::Left);
        }
        g.Block(SoloCell(focus), solo ? Colours().solo : hover_.spot == Spot::Solo && SoloAvailable(focus) ? Toned(Mod::solo_hot) : Toned(Mod::solo_idle), 6);
        g.Label(SoloCell(focus), L"Solo", V::Strong, solo ? Colours().surface : SoloAvailable(focus) ? Colours().bright : Colours().quiet);
        if (hover_.spot == Spot::Header) {
            g.Block(HeaderCell(focus), Colours().hover, 6);
        }
        g.Label(Box(1010, 76, 1041, 107), enabled ? L"On" : L"Off", V::Strong, enabled ? Colours().accent : Colours().muted);
        g.Block(Box(1045, 80, 1087, 103), enabled ? Colours().accent : Toned(Mod::switch_off), 12);
        g.Disc(Px(enabled ? 1075 : 1057), Px(91) + 0.5f, 8, Colours().surface);
        for (int i = 0; i < ud::kBands; ++i) {
            const RECT box = PickBox(i);
            const bool active = patch.band[i].on;
            const bool hot = hover_.spot == Spot::Pick && hover_.band == i;
            g.Block(box, i == focus ? Colours().accent : hot ? Colours().hover : Toned(Mod::pick), 6);
            const wchar_t number[] = {static_cast<wchar_t>(L'1' + i), 0};
            g.Label(box, number, V::Header, i == focus ? Colours().surface : active ? Colours().bright : Colours().quiet);
            if (mask & (1u << i)) {
                g.Block({box.left + Px(6), box.bottom - Px(5), box.right - Px(6), box.bottom - Px(2)}, Colours().solo, 1.5f);
            } else if (!active) {
                g.Stroke(box.left + Px(9), box.bottom - Px(8), box.right - Px(9), box.top + Px(8), i == focus ? Colours().surface : Colours().quiet, 1.3f);
            }
        }
        for (int i = 0; i < 3; ++i) {
            const bool hot = hover_.spot == Spot::Page && hover_.action == i;
            g.Block(PageBox(i), page_ == i ? Toned(Mod::page_on) : hot ? Colours().hover : Toned(Mod::page), 6);
            g.Label(PageBox(i), kPages[i], V::Strong, page_ == i ? Colours().accent : Colours().muted);
        }
        for (Field field : kExpertOrder) {
            const RECT r = InspectorBox(field);
            if (IsRectEmpty(&r)) {
                continue;
            }
            const bool over = hover_.spot == Spot::Cell && hover_.field == field;
            const bool held = (drag_ == Drag::Value || drag_ == Drag::Choice || drag_ == Drag::Note) && drag_field_ == field;
            const bool primary = field == Field::Time || field == Field::Tap;
            const float value = ValueOf(patch, focus, field);
            const int note = NoteShownAt(focus, field);
            const int control = plugin_.ControlOf(patch, focus, field);
            const int x = r.left + Px(12), end = r.right - Px(12), y = r.top;
            const wchar_t* label = InspectorName(field);
            wchar_t text[32];
            TapText(focus, field, value, note, text);
            if (!Fader(field) || over || held) {
                g.Block(r, held ? Toned(Mod::card_held) : over ? Colours().hover : Toned(Mod::card), 7);
            }
            if (control >= 0) {
                g.Block({r.left + Px(2), y + Px(7), r.left + Px(5), r.bottom - Px(7)}, Colours().accent, 1);
            }
            if (primary) {
                g.Label({x, y + Px(2), end, y + Px(26)}, label, V::Caption, Colours().muted, V::Left);
                g.Label({x, y + Px(19), end, r.bottom - Px(2)}, text, note ? V::Title : V::Value, note ? Colours().accent : Colours().bright, V::Left);
                if (!note) {
                    g.Label({x, y + Px(24), end, r.bottom - Px(2)}, field == Field::Time ? L"ms" : L"%", V::Header, Colours().muted, V::Right);
                }
            } else if (Fader(field)) {
                const bool pan = field == Field::Pan;
                const float t = pan ? (value + 10.0f) / 20.0f : value / 10.0f;
                const int at = x + Whole((end - x) * WithinF(t, 0.0f, 1.0f)), mid = (x + end) / 2;
                const int line = y + Px(39);
                const RECT caption = {x, y + Px(1), end, y + Px(27)};
                g.Label(caption, label, V::Header, Colours().bright, V::Left);
                g.Label(caption, text, V::Header, Colours().accent, V::Right);
                g.Stroke(x, line, end, line, Toned(Mod::slider_track), 4);
                g.Stroke(pan ? mid : x, line, at, line, Colours().accent, 4);
                if (pan) {
                    g.Stroke(mid, line - Px(5), mid, line + Px(5), Colours().muted, 1.4f);
                }
                g.Disc(at, line, over || held ? 8 : 6.4f, Colours().accent);
            } else {
                g.Label({x, y + Px(1), end, y + Px(23)}, label, V::Caption, Colours().muted, V::Left);
                if (field == Field::Connect && value > 0) {
                    WideFormat(text, 32, L"Tap %d", Whole(value));
                }
                g.Label({x, y + Px(19), end, r.bottom - Px(page_ ? 0 : 24)}, text, page_ ? V::Header : V::Large,
                        note || (field == Field::Input && value > 0) ? Colours().accent : Colours().bright, V::Left);
                if (!page_) {
                    const int line = r.bottom - Px(21);
                    const int at = x + Whole((end - x) * WithinF(value * 0.1f, 0.0f, 1.0f));
                    g.Stroke(x, line, end, line, Colours().rule, 3);
                    g.Stroke(x, line, at, line, Colours().accent, 3);
                    g.Disc(at, line, 4.7f, value > 0 ? Colours().accent : Colours().muted);
                } else if (IsChoice(field)) {
                    const wchar_t* icon = field == Field::Input || field == Field::Phase ? L"\u21c4" : L"\u25be";
                    g.Label({end - Px(18), y, end, r.bottom}, icon, V::Strong, Colours().muted, V::Right);
                }
            }
        }
    }

    void FullWidthFooter() {
        auto& g = graphics_;
        g.Block(Box(0, 592, kViewWidth, 700), Colours().panel);
        g.Block(Box(0, 592, kViewWidth, 593), Colours().rule);
        const wchar_t* const titles[] = {L"EFFECT", L"DIRECT", L"DIRECT PAN", L"PATCH LEVEL", L"TEMPO"};
        for (int index = 0; index < 5; ++index) {
            const bool tempo = index == 4;
            const Field field = tempo ? Field::Time : kWholeFields[index];
            const RECT cell = tempo ? TempoCell() : WholeCell(index);
            const bool over = tempo ? hover_.spot == Spot::Tempo : hover_.spot == Spot::Whole && hover_.field == field;
            const bool held = tempo ? drag_ == Drag::Tempo : drag_ == Drag::Value && drag_field_ == field;
            const bool assigned = !tempo && plugin_.ControlOf(state_.seen.patch, 0, field) >= 0;
            if (held || over) {
                g.Block(cell, held ? (Modern ? Toned(Mod::footer_held) : MatrixFinish::footer_held) : Colours().hover, 6);
            }
            const int x = cell.left + Px(9), end = cell.right - Px(9);
            g.Label({x, Px(603), end, Px(625)}, titles[index], V::Caption, Colours().muted, V::Left);
            if (assigned) {
                g.Disc(end - Px(4), Px(614), 3.1f, Modern ? Colours().accent : MatrixFinish::teal);
            }
            wchar_t text[32];
            if (tempo) {
                WideFormat(text, 32, L"%.1f", static_cast<double>(state_.seen.bpm));
                g.Label({x, Px(627), end, Px(662)}, text, V::Large, Colours().bright, V::Left);
                g.Label({x, Px(662), end, Px(683)}, L"BPM", V::Caption, Colours().muted, V::Left);
                continue;
            }
            const float v = ValueOf(state_.seen.patch, 0, field);
            const bool pan = field == Field::DirectPan;
            const bool level = field == Field::PatchLevel;
            if (level) {
                WideFormat(text, 32, L"%.1f dB", static_cast<double>(v));
            } else {
                CellText(state_.seen.patch, 0, field, text, 32);
                if (pan && text[0] == L'r') {
                    text[0] = L'R';
                }
            }
            g.Label({x, Px(627), end, Px(663)}, text, level ? V::Header : V::Large, Colours().bright, V::Left);
            const auto track = FooterTrack(field);
            const int at = track.Thumb(v);
            g.Stroke(track.left, track.line, track.right, track.line, Colours().rule, 3.5f);
            g.Stroke(pan ? track.Thumb(0) : track.left, track.line, at, track.line, index == 0 ? Colours().accent : Colours().muted, 3.5f);
            g.Block({at - Px(2), track.line - Px(6), at + Px(2), track.line + Px(6)}, Colours().bright, 1);
        }
        const bool sync = plugin_.sync_host();
        const bool hot = hover_.spot == Spot::Sync;
        const unsigned sync_fill = Modern ? (sync ? Toned(Mod::sync_on) : hot ? Colours().hover : Toned(Mod::button))
                                          : (sync ? MatrixFinish::sync_on : hot ? MatrixFinish::sync_hot : MatrixFinish::sync_idle);
        g.Block(Box(713, 615, 810, 668), sync_fill, 7);
        g.Label(Box(713, 616, 810, 642), L"Host sync", V::Strong, sync ? (Modern ? Toned(Mod::sync_label) : MatrixFinish::sync_label) : Colours().bright);
        g.Label(Box(713, 641, 810, 663), sync ? L"ON" : L"OFF", V::Caption,
                sync ? (Modern ? Toned(Mod::sync_on_text) : MatrixFinish::sync_state) : Colours().muted);
        g.Block(Box(818, 607, 819, 681), Colours().rule);
    }

    void WideFooter() {
        auto& g = graphics_;
        const wchar_t* const names[] = {L"EFFECT", L"DIRECT", L"DIRECT PAN", L"PATCH LEVEL", L"BPM"};
        for (int i = 0; i < 5; ++i) {
            const bool tempo = i == 4;
            const RECT cell = tempo ? TempoCell() : WholeCell(i);
            const Field field = tempo ? Field::Time : kWholeFields[i];
            const bool hot = tempo ? hover_.spot == Spot::Tempo : hover_.spot == Spot::Whole && hover_.field == field;
            const bool held = tempo ? drag_ == Drag::Tempo : drag_ == Drag::Value && drag_field_ == field;
            const int control = tempo ? -1 : plugin_.ControlOf(state_.seen.patch, 0, field);
            g.Block(cell, held || hot ? Colours().hover : Colours().panel, 6);
            if (control >= 0) {
                g.Block({cell.left + Px(4), cell.top + Px(6), cell.left + Px(7), cell.bottom - Px(6)}, Colours().accent);
            }
            RECT content = cell;
            InflateRect(&content, -Px(12), 0);
            g.Label(content, names[i], V::Caption, Colours().muted, V::Left);
            wchar_t text[40];
            if (tempo) {
                WideFormat(text, 40, L"%.1f", static_cast<double>(state_.seen.bpm));
            } else if (field == Field::PatchLevel) {
                WideFormat(text, 40, L"%.1f dB", static_cast<double>(state_.seen.patch.level_db));
            } else {
                CellText(state_.seen.patch, 0, field, text, 40);
            }
            g.Label(content, text, tempo ? V::Large : V::Header, tempo && !plugin_.sync_host() ? Colours().accent : Colours().bright, V::Right);
        }
        const bool sync = plugin_.sync_host();
        g.Block(SyncButton(), sync ? WideFinish::sync_on : hover_.spot == Spot::Sync ? Colours().hover : Colours().panel, 6);
        g.Label(SyncButton(), sync ? L"Host sync   ON" : L"Host sync   OFF", V::Strong, sync ? Colours().accent : Colours().muted);
    }

    // Vintage: a two-bank pedal. Parameter ownership, automation and editing stay shared with Expert.
    /// Vintage's finish: the pedal's materials, by part. Its popups, lists and meters use the pedal palette.
    struct PedalFinish {
        // enclosure
        static constexpr unsigned body = 0x202425;              // the window behind everything; the lower panel's dark end
        static constexpr unsigned cream_light = 0xf3f0e6;       // the upper panel, top
        static constexpr unsigned cream_shade = 0xd4d2c6;       // the upper panel, bottom
        static constexpr unsigned deck_light = 0x353a3b;        // the lower panel, top
        static constexpr unsigned logo_bars = 0xf85b1d;
        static constexpr unsigned maker = 0x69452f;             // ARCANE HARMONICS
        static constexpr unsigned bakelite = 0x1b2222;          // the wordmark, DELAY, printed captions
        static constexpr unsigned stripe_red = 0xf35a1e;        // the DELAY badge
        static constexpr unsigned stripe_orange = 0xff8531;
        static constexpr unsigned stripe_gold = 0xf0ac48;
        static constexpr unsigned groove_shadow = 0xaaaead;     // the line under the keys
        static constexpr unsigned groove_light = 0xf6f2e8;
        static constexpr unsigned divider = 0xa6aaa4;           // between the upper panel's sections
        static constexpr unsigned deck_divider = 0x585d5c;      // between the knobs and the switches
        static constexpr unsigned screw_rim = 0x181a19;
        static constexpr unsigned screw_head = 0x73736c;
        static constexpr unsigned screw_slot = 0x222421;
        // keys
        static constexpr unsigned key_well = 0x101314;          // the shadow a key sits in
        static constexpr unsigned key_top = 0x484c4c;           // an unlit key
        static constexpr unsigned key_bottom = 0x242829;
        static constexpr unsigned key_rim = 0x777a75;
        static constexpr unsigned key_hot_top = 0x60696a;       // an unlit key under the mouse
        static constexpr unsigned key_rim_hot = 0xfff4c7;
        static constexpr unsigned key_lit = 0xff702a;           // a lit page key, Macros
        static constexpr unsigned key_selected = 0xff752b;      // the selected tap, A/B lit
        static constexpr unsigned key_lit_top = 0xff924f;       // a lit orange key
        static constexpr unsigned key_lit_bottom = 0xf55e23;
        static constexpr unsigned key_rim_lit = 0xffb780;
        static constexpr unsigned key_lit_hot_top = 0xffcf81;   // a lit key under the mouse
        static constexpr unsigned solo_amber = 0xffbc49;        // Clear Solo, SOLO lit
        static constexpr unsigned solo_top = 0xffd67d;
        static constexpr unsigned solo_bottom = 0xf9a62c;
        static constexpr unsigned solo_bar = 0xffcb50;          // a soloed tap's bar
        static constexpr unsigned ivory = 0xf4f0e2;             // text on a dark key or cap
        static constexpr unsigned key_text_lit = 0x191814;      // text on a lit key
        static constexpr unsigned key_text_off = 0xa4a5a0;      // a key that cannot be pressed
        static constexpr unsigned led_socket = 0x101515;
        static constexpr unsigned led_on = 0x8ae3c3;            // a tap that is on
        static constexpr unsigned led_selected = 0xffefbb;      // the selected tap, on
        static constexpr unsigned power_on = 0x96efc7;          // the ON key's LED
        static constexpr unsigned power_off = 0x131718;
        // foot switches
        static constexpr unsigned foot_active = 0xff8741;       // ACTIVE's light
        static constexpr unsigned foot_text_off = 0x9ba29e;
        static constexpr unsigned lamp_bezel = 0x493831;
        static constexpr unsigned lamp_lens = 0x864828;
        static constexpr unsigned lamp_hole = 0x111414;
        static constexpr unsigned lamp_glint = 0xffecd0;
        static constexpr unsigned foot_shadow = 0x171819;
        static constexpr unsigned foot_well = 0x101111;
        static constexpr unsigned chrome_light = 0xfffdf1;
        static constexpr unsigned chrome_dark = 0x686962;
        static constexpr unsigned foot_ring = 0x242725;
        static constexpr unsigned cap_light = 0xfffdf0;
        static constexpr unsigned cap_dark = 0xa5a79f;
        static constexpr unsigned cap_off_light = 0xb0b3ac;     // TAP TEMPO while the host keeps the tempo
        static constexpr unsigned cap_off_dark = 0x767b78;
        static constexpr unsigned cap_edge_off = 0x939993;
        // the display
        static constexpr unsigned bezel_light = 0xfffcf3;
        static constexpr unsigned bezel = 0x141718;
        static constexpr unsigned bezel_inner = 0x080e0f;
        static constexpr unsigned glass = 0x0d201f;
        static constexpr unsigned glass_grid = 0x112725;
        static constexpr unsigned glass_divider = 0x31504b;
        static constexpr unsigned glass_field = 0x183a34;       // name and tempo
        static constexpr unsigned etch = 0x89bfaa;              // printed on the glass
        static constexpr unsigned phosphor = 0xa2f9db;          // lit segments
        static constexpr unsigned edited = 0xffb662;            // an edited preset's line
        static constexpr unsigned glass_key = 0x245349;         // the arrows; HOST SYNC under the mouse
        static constexpr unsigned glass_key_off = 0x43695f;
        static constexpr unsigned sync_hot = 0xf1fff6;          // HOST SYNC's frame under the mouse
        static constexpr unsigned sync_off = 0x52746a;
        // the scope
        static constexpr unsigned scope_grid = 0x25433e;
        static constexpr unsigned scope_centre = 0x416558;
        static constexpr unsigned scope_axis = 0x32544e;
        static constexpr unsigned scope_axis_lit = 0x75dabc;
        static constexpr unsigned trace_glow = 0x265b50;
        static constexpr unsigned trace_still = 0x345e52;       // the wave while nothing moves it
        static constexpr unsigned dot_halo = 0x377b68;
        static constexpr unsigned dot = 0x9affd6;
        static constexpr unsigned dot_core = 0xe9fff7;
        // the tempo lamp (off, on: the beat fades between them)
        static constexpr unsigned beat_ring_off = 0x303536;
        static constexpr unsigned beat_ring_on = 0x30574d;
        static constexpr unsigned beat_body_on = 0x40816f;
        static constexpr unsigned beat_body_off = 0x303536;
        static constexpr unsigned beat_hole = 0x0c1615;
        static constexpr unsigned beat_lens_off = 0x19332c;
        static constexpr unsigned beat_lens_on = 0x68ffc7;
        static constexpr unsigned beat_glint_off = 0x274439;
        static constexpr unsigned beat_glint_on = 0xe8fff5;
        // knobs (on the cream panel and on the dark deck)
        static constexpr unsigned dial_warm = 0xff8041;         // PATCH LEVEL and OUTPUT's arc
        static constexpr unsigned dial_mint = 0x93e6c5;         // EFFECT, DIRECT, DIRECT PAN's arc
        static constexpr unsigned dial_orange = 0xf65c1c;       // the first knobs of a bank
        static constexpr unsigned dial_teal = 0x007b76;         // the rest of a bank
        static constexpr unsigned plate_cream = 0xebe8dd;
        static constexpr unsigned plate_deck = 0x394343;
        static constexpr unsigned ticks_cream = 0x797b71;
        static constexpr unsigned ticks_deck = 0x78817f;
        static constexpr unsigned knob_shadow_cream = 0xbdbcb3;
        static constexpr unsigned knob_shadow_deck = 0x1b1d1e;
        static constexpr unsigned knob_skirt = 0x141617;
        static constexpr unsigned knob_body = 0x101112;
        static constexpr unsigned knurl_lit = 0x515354;
        static constexpr unsigned knurl_dark = 0x363839;
        static constexpr unsigned knob_face = 0x535656;
        static constexpr unsigned knob_face_hot = 0x686c6c;
        static constexpr unsigned knob_face_bottom = 0x191b1c;
        static constexpr unsigned knob_rim = 0x0f1112;
        static constexpr unsigned pointer = 0xfffbe9;
    };
    using Pedal = PedalFinish;


    void PedalKey(RECT r, const wchar_t* caption, bool hot, unsigned colour = 0, bool available = true) {
        auto& g = graphics_;
        g.Block(r, Pedal::key_well, 6);
        InflateRect(&r, -Px(1), -Px(1));
        r.bottom -= Px(3);
        const bool amber = colour == Pedal::solo_amber;
        const unsigned top = colour ? (amber ? Pedal::solo_top : Pedal::key_lit_top) : Pedal::key_top;
        const unsigned bottom = colour ? (amber ? Pedal::solo_bottom : Pedal::key_lit_bottom) : Pedal::key_bottom;
        g.Block(r, hot ? Pedal::key_rim_hot : colour ? Pedal::key_rim_lit : Pedal::key_rim, 5);
        InflateRect(&r, -Px(1), -Px(1));
        g.Shade(r, hot ? (colour ? Pedal::key_lit_hot_top : Pedal::key_hot_top) : top, bottom, 4);
        g.Label(r, caption, V::Strong, !available ? Pedal::key_text_off : colour ? Pedal::key_text_lit : Pedal::ivory);
    }

    RECT ScopeBox() const { return Box(451, 129, 613, 190); }
    RECT LampBox() const { return Box(866, 548, 894, 576); }

    void PedalScope() {
        auto& g = graphics_;
        const int focus = state_.selected_band;
        const auto& tap = state_.seen.patch.band[focus];
        const bool moving = tap.depth > 0;
        const double phase = moving ? turns_[focus] : 0;
        // Vertical scale follows the knob so even the first few percent remain legible.
        const double height = Px(22) * (moving ? std::sqrt(tap.depth / 10.0) : 0.80);
        g.Block(ScopeBox(), Pedal::glass);
        for (int y = 131; y < 190; y += 3) {
            g.Stroke(Px(451), Px(y), Px(613), Px(y), Pedal::glass_grid);
        }
        for (int x = 458; x <= 606; x += 37) {
            g.Stroke(Px(x), Px(132), Px(x), Px(186), x == 532 ? Pedal::scope_centre : Pedal::scope_grid);
        }
        g.Stroke(Px(458), Px(159), Px(606), Px(159), Pedal::scope_axis);
        // Two cycles moving left. The centre dot is the actual position in the LFO cycle.
        double previous = 0;
        const double step = (Px(606) - Px(458)) / 148.0;
        for (int i = 0; i <= 148; ++i) {
            const float turns = static_cast<float>(Fraction(phase + i / 74.0));
            const double y = Px(159) - height * ud::Engine::ModulationShape(tap.wave, turns);
            if (i) {
                const double x = Px(458) + i * step;
                if (moving) {
                    g.Stroke(x - step, previous, x, y, Pedal::trace_glow, 3.6f);
                }
                g.Stroke(x - step, previous, x, y, moving ? Pedal::phosphor : Pedal::trace_still, moving ? 1.7f : 1.3f);
            }
            previous = y;
        }
        if (moving) {
            const double y = Px(159) - height * ud::Engine::ModulationShape(tap.wave, static_cast<float>(phase));
            g.Disc(Px(532), y, 4.7f, Pedal::dot_halo);
            g.Disc(Px(532), y, 3.0f, Pedal::dot);
            g.Disc(Px(532), y, 1.7f, Pedal::dot_core);
        } else {
            g.Stroke(Px(458), Px(159), Px(606), Px(159), Pedal::scope_axis_lit, 1.6f);
        }
    }

    void TempoLamp() {
        auto& g = graphics_;
        const int x = Px(880), y = Px(562);
        // Reproduce the exact base plate behind the halo on partial repaints too.
        g.PushClip(LampBox());
        g.Shade(Box(866, 506, 894, 700), Pedal::deck_light, Pedal::body, 0);
        g.PopClip();
        const auto shade = [this](unsigned from, unsigned to) {
            const auto channel = [&](int shift) {
                return (((from >> shift) & 255) * (255 - tempo_light_) + ((to >> shift) & 255) * tempo_light_) / 255;
            };
            return (channel(16) << 16) | (channel(8) << 8) | channel(0);
        };
        g.Disc(x, y, 12, shade(Pedal::beat_ring_off, Pedal::beat_ring_on));
        g.Disc(x, y, 9, shade(Pedal::beat_body_off, Pedal::beat_body_on));
        g.Disc(x, y, 6, Pedal::beat_hole);
        g.Disc(x, y, 4.8f, shade(Pedal::beat_lens_off, Pedal::beat_lens_on));
        g.Disc(x - Px(1), y - Px(1), 2.5f, shade(Pedal::beat_glint_off, Pedal::beat_glint_on));
    }

    void PedalScreen() {
        auto& g = graphics_;
        g.Block(Box(38, 88, 1082, 214), Pedal::bezel_light, 10);
        g.Block(Box(38, 86, 1082, 212), Pedal::bezel, 10);
        g.Block(Box(43, 91, 1077, 207), Pedal::bezel_inner, 7);
        g.Block(Box(45, 93, 1075, 205), Pedal::glass, 6);
        for (int y = 98; y < 204; y += 3) {
            g.Stroke(Px(47), Px(y), Px(789), Px(y), Pedal::glass_grid);
        }
        for (int x : {444, 620, 790}) {
            g.Stroke(Px(x), Px(105), Px(x), Px(193), Pedal::glass_divider);
        }
        if (list_open_ || hover_.spot == Spot::Name) {
            g.Block(NameBox(), Pedal::glass_field, 5);
        }
        const int place = plugin_.shown_place();
        wchar_t text[64];
        plugin_.DraftNumber(place, text, 64);
        g.Label(Box(61, 103, 149, 128), L"P R E S E T", V::Caption, Pedal::etch, V::Left);
        g.Label(Box(59, 125, 143, 185), text, std::wcslen(text) > 3 ? V::Value : V::Digits, Pedal::phosphor, V::Left);
        const auto name = plugin_.DraftName(place);
        const bool edited = plugin_.edited(place);
        const std::wstring expression = plugin_.ExpressionName(place);
        // Keep the sound name prominent and the controller suffix on a separate line.
        const auto split = name.find(L" - ");
        if (!expression.empty()) {                 // the preset's pedal under its name: "EXP  Tape Speed"
            g.Label(Box(141, 104, 357, 137), name.empty() ? L"(empty)" : name.c_str(),
                    name.size() <= 17 ? V::Lcd : name.size() <= 26 ? V::Header : V::Regular, Pedal::phosphor, V::Left);
            g.Label(Box(141, 134, 357, 157), (L"EXP  " + expression).c_str(), V::Regular, Pedal::phosphor, V::Left);
        } else if (split != std::wstring::npos && split <= 17 && name.size() > 17) {
            g.Label(Box(141, 104, 357, 137), name.substr(0, split).c_str(), V::Lcd, Pedal::phosphor, V::Left);
            g.Label(Box(141, 134, 357, 157), name.c_str() + split + 3, V::Regular, Pedal::phosphor, V::Left);
        } else {
            g.Label(Box(141, 109, 357, 160), name.empty() ? L"(empty)" : name.c_str(),
                    name.size() <= 17 ? V::Lcd : name.size() <= 26 ? V::Header : V::Regular, Pedal::phosphor, V::Left);
        }
        int count = 0;
        for (const auto& band : state_.seen.patch.band) {
            count += band.on ? 1 : 0;
        }
        WideFormat(text, 64, L"%ls   /   %d TAP%ls ON%ls", plugin_.Scene(place) ? L"DEMO" : IsUser(place) ? L"USER" : L"FACTORY", count,
                      count == 1 ? L"" : L"S", edited ? L"   *" : L"");
        g.Label(Box(141, 160, 359, 188), text, V::Caption, edited ? Pedal::edited : Pedal::etch, V::Left);
        for (int i = 0; i < 2; ++i) {
            const RECT arrow = i ? NextBox() : PreviousBox();
            if (hover_.spot == (i ? Spot::Next : Spot::Previous)) {
                g.Block(arrow, Pedal::glass_key, 4);
            }
            const bool allowed = i ? place < kPlaces - 1 : place > 0;
            g.Label(arrow, i ? L"\u203a" : L"\u2039", V::Large, allowed ? Pedal::phosphor : Pedal::glass_key_off);
        }
        // The trace previews the selected modulation shape, not a second signal meter.
        const int wave = Within(Whole(ValueOf(state_.seen.patch, state_.selected_band, Field::Wave)), 0, 3);
        const wchar_t* shapes[] = {L"SINE", L"TRIANGLE", L"SAW UP", L"SAW DOWN"};
        WideFormat(text, 64, L"MOD    /    %ls", shapes[wave]);
        g.Label(Box(458, 103, 609, 128), text, V::Caption, Pedal::etch, V::Left);
        PedalScope();
        const bool sync = plugin_.sync_host();
        if (!sync && (hover_.spot == Spot::Tempo || drag_ == Drag::Tempo)) {
            g.Block(TempoCell(), Pedal::glass_field, 5);
        }
        g.Label(Box(628, 103, 782, 125), L"TEMPO    /    BPM", V::Caption, Pedal::etch);
        WideFormat(text, 64, L"%.1f", static_cast<double>(state_.seen.bpm));
        g.Label(Box(628, 121, 782, 158), text, V::Large, Pedal::phosphor);
        RECT sync_box = SyncButton();
        g.Block(sync_box, hover_.spot == Spot::Sync ? Pedal::sync_hot : sync ? Pedal::phosphor : Pedal::sync_off, 5);
        InflateRect(&sync_box, -Px(1), -Px(1));
        g.Block(sync_box, sync ? Pedal::phosphor : hover_.spot == Spot::Sync ? Pedal::glass_key : Pedal::glass, 4);
        g.Label(sync_box, L"HOST SYNC", V::Caption, sync ? Pedal::glass : Pedal::etch);
    }

    void PedalKeys() {
        auto& g = graphics_;
        const int focus = state_.selected_band;
        const auto solo = plugin_.solo();
        if (solo) {
            PedalKey(SoloClearBox(), L"Clear Solo", hover_.spot == Spot::ClearSolo, Pedal::solo_amber);
        } else {
            g.Label(SoloClearBox(), L"T A P", V::Strong, Pedal::bakelite);
        }
        for (int i = 0; i < ud::kBands; ++i) {
            const RECT key = PickBox(i);
            const bool selected = i == focus, on = state_.seen.patch.band[i].on;
            wchar_t number[8];
            WideFormat(number, 8, L"  %02d", i + 1);
            PedalKey(key, number, hover_.spot == Spot::Pick && hover_.band == i, selected ? Pedal::key_selected : 0);
            const int lamp = key.left + Px(15);
            g.Disc(lamp, Px(256), 4.7f, Pedal::led_socket);
            if (on) {
                g.Disc(lamp, Px(256), 3.6f, selected ? Pedal::led_selected : Pedal::led_on);
            }
            if (solo & (1u << i)) {
                g.Block({key.left + Px(26), Px(274), key.right - Px(26), Px(278)}, Pedal::solo_bar, 2);
            }
        }
        const bool on = state_.seen.patch.band[focus].on;
        PedalKey(HeaderCell(focus), on ? L"ON" : L"OFF", hover_.spot == Spot::Header);
        g.Disc(Px(909), Px(256), 4, on ? Pedal::power_on : Pedal::power_off);
        PedalKey(SoloCell(focus), L"SOLO", hover_.spot == Spot::Solo, (solo & (1u << focus)) ? Pedal::solo_amber : 0,
                 SoloAvailable(focus));
    }

    void PedalDial(const RECT& r, const wchar_t* label, const wchar_t* value, float fraction, unsigned colour,
                   bool lower, bool hot, bool assigned) {
        auto& g = graphics_;
        const int x = (r.left + r.right) / 2, y = Px(lower ? 604 : 410);
        const int body = lower ? 32 : 40, ring = body + 11;
        const unsigned ink = lower ? Pedal::ivory : Pedal::bakelite;
        const unsigned ticks = lower ? Pedal::ticks_deck : Pedal::ticks_cream;
        const int title = lower ? 536 : 334, readout = lower ? 661 : 475;
        if (hot) {
            g.Block(r, lower ? Pedal::plate_deck : Pedal::plate_cream, 9);
        }
        g.Label({r.left, Px(title - 13), r.right, Px(title + 13)}, label, V::Strong, ink);
        g.Label({r.left, Px(readout - 16), r.right, Px(readout + 16)}, value, lower ? V::Header : V::Title,
                hot ? colour : ink);
        if (assigned) {
            g.Disc(r.right - Px(14), Px(title), 3.5f, colour);
        }
        const double s = host_.Scale();
        const auto line = [&](double a, double b, double ra, double rb, unsigned tone, float width) {
            g.Stroke(x + std::sin(a) * ra * s, y - std::cos(a) * ra * s,
                     x + std::sin(b) * rb * s, y - std::cos(b) * rb * s, tone, width);
        };
        constexpr double sweep = 4.71238898038;
        const double position = (WithinF(fraction, 0, 1) - 0.5) * sweep;
        for (int tick = 0; tick <= 10; ++tick) {
            const double a = (tick / 10.0 - 0.5) * sweep;
            line(a, a, ring + 3, ring + (tick % 5 ? 5 : 8), ticks, 1.5f);
        }
        for (int i = 0; i < 72; ++i) {
            const double a = (i / 72.0 - 0.5) * sweep, b = a + sweep / 72.0;
            line(a, b + 0.005, ring, ring, ticks, 1.8f);
            if (position > a) {
                line(a, std::fmin(position, b + 0.012), ring, ring, colour, hot ? 5 : 4);
            }
        }
        g.Disc(x, y + Px(5), body + 1, lower ? Pedal::knob_shadow_deck : Pedal::knob_shadow_cream);
        g.Disc(x, y + Px(3), body + 1, Pedal::knob_skirt);
        g.Disc(x, y, body, Pedal::knob_body);
        for (int i = 0; i < 76; ++i) {
            const double a = i * 6.28318530718 / 76;
            line(a, a, body - 4, body - 1, std::cos(a) > 0 ? Pedal::knurl_lit : Pedal::knurl_dark, 1.4f);
        }
        const int face = Px(body - 5);
        g.Shade({x - face, y - face, x + face, y + face}, hot ? Pedal::knob_face_hot : Pedal::knob_face, Pedal::knob_face_bottom, body - 5);
        g.Disc(x, y, body - 5, Pedal::knob_rim, 0.9f);
        line(position, position, body * 0.51, body - 1, Pedal::pointer, 3.2f);
    }

    void PedalBank() {
        auto& g = graphics_;
        const int focus = state_.selected_band;
        const auto& patch = state_.seen.patch;
        const wchar_t* titles[] = {L"TIME", L"FEEDBACK", L"SPEED", L"DEPTH", L"PAN", L"LEVEL"};
        const wchar_t* detail[] = {L"TAP", L"LOW CUT", L"HIGH CUT", L"WAVE", L"SYNC", L"PHASE", L"SOURCE", L"GROUP", L"INPUT"};
        for (int i = 0; i < (page_ ? 9 : 6); ++i) {
            const Field field = page_ ? kEditFields[i] : kPlayFields[i];
            const RECT r = PedalField(field);
            const bool hot = (hover_.spot == Spot::Cell && hover_.field == field) ||
                ((drag_ == Drag::Value || drag_ == Drag::Note || drag_ == Drag::Choice) && drag_field_ == field);
            const bool assigned = plugin_.ControlOf(patch, focus, field) >= 0;
            const int note = NoteShownAt(focus, field);
            const float v = ValueOf(patch, focus, field);
            wchar_t text[32];
            TapText(focus, field, v, note, text);
            if (page_ && i >= 3) {
                if (field == Field::Connect && v > 0) {
                    WideFormat(text, 32, L"Tap %d", Whole(v));
                }
                g.Label({r.left, r.top, r.right, r.top + Px(25)}, detail[i], V::Caption, Pedal::bakelite);
                RECT key = r;
                key.top += Px(27);
                key.bottom -= Px(5);
                PedalKey(key, text, hot);
                g.Label({key.right - Px(28), key.top, key.right - Px(6), key.bottom - Px(3)},
                        field == Field::Phase || field == Field::Input ? L"\u21c4" : L"\u25be", V::Strong, Pedal::etch);
                if (assigned) {
                    g.Disc(key.left + Px(13), key.top + Px(22), 3, Pedal::phosphor);
                }
                continue;
            }
            float amount = v / 10.0f;
            if (field == Field::Time) {
                const float minimum = ud::scale::kMinTimeMs;
                amount = std::log(v / minimum) / std::log(Longest(focus) / minimum);
            } else if (field == Field::Tap) {
                amount = v / 100.0f;
            } else if (field == Field::Pan) {
                amount = (v + 10.0f) / 20.0f;
            }
            if (!note && (field == Field::Time || field == Field::Tap)) {
                std::wcsncat(text, field == Field::Time ? L" ms" : L" %", 31 - std::wcslen(text));
            }
            PedalDial(r, page_ ? detail[i] : titles[i], text, amount, i < (page_ ? 1 : 2) ? Pedal::dial_orange : Pedal::dial_teal,
                      false, hot, assigned);
        }
    }

    void PedalFoot(bool active) {
        auto& g = graphics_;
        const RECT button = FootBox(active);
        const int x = (button.left + button.right) / 2, y = Px(618);
        const bool lit = active && !plugin_.shown_bypass();
        const bool disabled = !active && plugin_.sync_host();
        const bool hot = !disabled && hover_.spot == (active ? Spot::Active : Spot::TapTempo);
        const unsigned light = active ? Pedal::foot_active : Pedal::phosphor;
        g.Label({button.left, Px(521), button.right, Px(551)}, active ? (lit ? L"ACTIVE" : L"BYPASS") : L"TAP TEMPO",
                V::Strong, disabled ? Pedal::foot_text_off : hot ? light : Pedal::ivory);
        if (!active) {
            TempoLamp();
        } else {
            if (lit) {
                g.Disc(x, Px(562), 11, Pedal::lamp_bezel);
                g.Disc(x, Px(562), 8, Pedal::lamp_lens);
            }
            g.Disc(x, Px(562), 5.6f, Pedal::lamp_hole);
            if (lit) {
                g.Disc(x, Px(562), 4.5f, light);
                g.Disc(x - Px(1), Px(561), 1.7f, Pedal::lamp_glint);
            }
        }
        const auto chrome = [&](int radius, unsigned top, unsigned bottom) {
            const int d = Px(radius);
            g.Shade({x - d, y - d, x + d, y + d}, top, bottom, radius);
        };
        g.Disc(x, y + Px(5), 40, Pedal::foot_shadow);
        g.Disc(x, y + Px(3), 39, hot ? light : Pedal::foot_well);
        chrome(36, Pedal::chrome_light, Pedal::chrome_dark);
        g.Disc(x, y, 31, Pedal::foot_ring);
        chrome(27, disabled ? Pedal::cap_off_light : Pedal::cap_light, disabled ? Pedal::cap_off_dark : Pedal::cap_dark);
        g.Disc(x, y, 25, disabled ? Pedal::cap_edge_off : Pedal::ivory, 1.2f);
    }

    void PaintVintage(const RECT& client) {
        auto& g = graphics_;
        g.Block(client, Pedal::body);
        g.Shade(Box(0, 0, 1120, 505), Pedal::cream_light, Pedal::cream_shade, 0);
        g.Shade(Box(0, 506, 1120, 700), Pedal::deck_light, Pedal::body, 0);
        const int bars[] = {8, 15, 11, 6};
        for (int i = 0; i < 4; ++i) {
            const int x = 39 + i * 7;
            g.Block(Box(x, 46 - bars[i], x + 4, 46 + bars[i]), Pedal::logo_bars, 2);
        }
        g.Label(Box(80, 11, 221, 28), L"ARCANE HARMONICS", V::Caption, Pedal::maker, V::Left);
        g.Label(Box(78, 25, 217, 70), L"Atavachron", V::Logo, Pedal::bakelite, V::Left);
        g.Label(Box(221, 34, 297, 64), L"D E L A Y", V::Strong, Pedal::bakelite, V::Left);
        g.Block(Box(295, 34, 334, 40), Pedal::stripe_red);
        g.Block(Box(295, 42, 334, 48), Pedal::stripe_orange);
        g.Block(Box(295, 50, 334, 56), Pedal::stripe_gold);
        CompareButtons();
        for (int i = 0; i < 2; ++i) {
            PedalKey(PageBox(i), i ? L"Edit" : L"Play", hover_.spot == Spot::Page && hover_.action == i,
                     page_ == i ? Pedal::key_lit : 0);
        }
        PedalKey(ControlsButton(), L"Macros", hover_.spot == Spot::ControlsButton, Strip() ? Pedal::key_lit : 0);
        PedalKey(ViewButton(), L"View  Vintage  \u25be", hover_.spot == Spot::ViewButton);
        PedalScreen();
        PedalKeys();
        g.Stroke(Px(39), Px(306), Px(1081), Px(306), Pedal::groove_shadow);
        g.Stroke(Px(39), Px(307), Px(1081), Px(307), Pedal::groove_light);
        if (page_) {
            g.Stroke(Px(559), Px(339), Px(559), Px(476), Pedal::divider);
        } else {
            for (int x : {382, 738}) {
                g.Stroke(Px(x), Px(339), Px(x), Px(476), Pedal::divider);
            }
        }
        PedalBank();
        const wchar_t* labels[] = {L"EFFECT", L"DIRECT", L"DIRECT PAN", L"PATCH LEVEL"};
        wchar_t value[32];
        for (int i = 0; i < kWholeFieldCount; ++i) {
            const Field field = kWholeFields[i];
            const bool hot = (hover_.spot == Spot::Whole && hover_.field == field) || (drag_ == Drag::Value && drag_field_ == field);
            const float v = ValueOf(state_.seen.patch, 0, field);
            float amount = v / 10.0f;
            if (field == Field::PatchLevel) {
                amount = (v - ud::kLevelLowestDb) / (ud::kLevelHighestDb - ud::kLevelLowestDb);
                WideFormat(value, 32, L"%.1f dB", static_cast<double>(v));
            } else {
                CellText(state_.seen.patch, 0, field, value, 32);
                if (field == Field::DirectPan) {
                    amount = (v + 10.0f) / 20.0f;
                    if (value[0] == L'r') {
                        value[0] = L'R';
                    }
                }
            }
            PedalDial(WholeCell(i), labels[i], value, amount, i == 3 ? Pedal::dial_warm : Pedal::dial_mint, true, hot,
                      plugin_.ControlOf(state_.seen.patch, 0, field) >= 0);
        }
        const int level = plugin_.shown_level();
        WideFormat(value, 32, L"%.1f dB", static_cast<double>(DbOfLevelStep(level)));
        PedalDial(LevelBox(), L"OUTPUT", value, static_cast<float>(NormalizedOfLevelStep(level)), Pedal::dial_warm, true,
                  hover_.spot == Spot::Level || drag_ == Drag::Level, false);
        g.Stroke(Px(803), Px(530), Px(803), Px(675), Pedal::deck_divider);
        PedalFoot(false);
        PedalFoot(true);
        for (int x : {15, 1105}) {
            for (int y : {15, 685}) {
                g.Disc(Px(x), Px(y), 6.5f, Pedal::screw_rim);
                g.Disc(Px(x), Px(y), 5.3f, Pedal::screw_head);
                g.Stroke(Px(x - 4), Px(y + 4), Px(x + 4), Px(y - 4), Pedal::screw_slot, 1.6f);
            }
        }
    }

    /// The surface of a 1120-wide layout, in the frame's pass.
    void PaintSurface(const RECT& client) {
        if constexpr (Vintage) {
            PaintVintage(client);
        } else if constexpr (Matrix) {
            graphics_.Block(client, PaperColour());
            WideTop();
            MatrixGrid();
            FullWidthFooter();
        } else if constexpr (Modern) {
            WideTop();
            ModernMap();
            ModernPanel();
            FullWidthFooter();
        } else {
            WideTop();
            WideMap();
            WideGrid();
            WideFooter();
        }
    }

    static constexpr int kMeterOffset = Vintage ? -77 : FullFooter ? 413 : 0;
    RECT MeterBounds() const override {
        if (Vintage) {
            return Box(792, 103, 1068, 194);
        }
        if (FullFooter) {
            return Box(823, 593, 1099, 684);
        }
        return Wide ? Box(823, 180, 1099, 271) : Box(341, 236, 614, 264);
    }

    // Left third: -60 .. -24 dBFS. Reserve the other two thirds for -24 .. +6 dBFS.
    int MeterX(float db) const {
        const int start = Vintage ? 848 : Wide ? 879 : 376;
        const int length = Wide ? 156 : 182;
        const float level = WithinF(db, SignalMeters::floor_db, 6.0f);
        const float fraction = level < -24.0f ? (level + 60.0f) / 108.0f : (level + 39.0f) / 45.0f;
        return Px(start) + static_cast<int>(fraction * Px(length) + 0.5f);
    }

    // A small GDI layer shared by both renderers. The numeric value is the higher held peak of L and R.
    void PaintMeters() {
        const Palette& p = Colours();
        const unsigned normal = p.meter_normal, amber = p.meter_warn, red = p.meter_clip;
        const unsigned track = p.meter_track, ink = p.meter_ink, faint = p.meter_faint;
        const auto& meters = plugin_.meters();
        const int first = MeterX(-60.0f), warn = MeterX(-6.0f), zero = MeterX(0.0f), last = MeterX(6.0f);
        VFill(MeterBounds(), p.meter_paper);
        face_ = V::UiSmall;
        if (Wide) {
            for (int label : {-60, -24, -12, 0, 6}) {
                const int x = MeterX(static_cast<float>(label));
                wchar_t value[8];
                WideFormat(value, 8, label > 0 ? L"+%d" : L"%d", label);
                VWrite(value, {x - Px(14), Px(182 + kMeterOffset), x + Px(14), Px(201 + kMeterOffset)}, faint, kCentred);
            }
            VWrite(L"dBFS", Box(Vintage ? 1018 : 1049, 182 + kMeterOffset, Vintage ? 1059 : 1090, 201 + kMeterOffset), faint, kCentred);
        }
        for (int pair = 0; pair < 2; ++pair) {
            const int centre = Wide ? 217 + kMeterOffset + pair * 34 : 243 + pair * 14;
            const auto& left = meters[2 * pair];
            const auto& right = meters[2 * pair + 1];
            const float peak = std::fmax(left.peak, right.peak);
            const bool overload = left.overload || right.overload;
            const int half = Wide ? 14 : 7;
            const int label_x = Vintage ? 800 : Wide ? 831 : 342;
            face_ = Wide ? V::UiName : V::UiSmall;
            VWrite(pair ? L"OUT" : L"IN", Box(label_x, centre - half, label_x + 35, centre + half), ink, kCentred);
            for (int channel = 0; channel < 2; ++channel) {
                const auto& lane = meters[2 * pair + channel];
                const int top = Px(centre + (channel ? 1 : (Wide ? -9 : -5)));
                const int bottom = Px(centre + (channel ? (Wide ? 9 : 5) : -1));
                const int end = MeterX(lane.bar);
                VFill({first, top, last, bottom}, track);
                const auto segment = [&](int x, int limit, unsigned colour) {
                    if (end > x) {
                        VFill({x, top, end < limit ? end : limit, bottom}, colour);
                    }
                };
                segment(first, warn, normal);
                segment(warn, zero, amber);
                segment(zero, last, red);
                const int notch = Px(1) > 0 ? Px(1) : 1;
                if (Wide) {
                    for (float db : {-24.0f, -12.0f, -6.0f}) {
                        const int x = MeterX(db);
                        VFill({x, top, x + notch, bottom}, p.meter_notch);
                    }
                }
                VFill({zero, top, zero + notch, bottom}, faint);
                if (lane.peak > SignalMeters::floor_db) {
                    const int x = MeterX(lane.peak);
                    VFill({x - notch, top, x + notch, bottom}, lane.peak >= 0 ? red : ink);
                }
                if (lane.overload) {
                    VFill({last + Px(3), top, last + Px(7), bottom}, red);
                }
            }
            wchar_t number[16];
            if (peak <= SignalMeters::floor_db) {
                WideFormat(number, 16, L"\u2212\u221e");
            } else {
                WideFormat(number, 16, peak > 0 ? L"+%.1f" : L"%.1f", static_cast<double>(peak));
            }
            face_ = Wide ? V::UiCell : V::UiSmall;
            const int edge = Px(Vintage ? 1059 : Wide ? 1090 : 611);
            VWrite(number, {last + Px(8), Px(centre - half), edge, Px(centre + half)},
                  overload ? red : peak >= -6.0f ? amber : peak <= SignalMeters::floor_db ? faint : ink,
                  DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        }
    }

    // WM_PAINT can combine three disjoint invalid regions. Do not redraw the knobs for a new
    // phase, beat or meter peak. Exposed surfaces, screenshots and overlays use the full painter.
    // ---- drawing, for the platform: whole frames and the parts that move between them ------------------------------------

    unsigned PaperRgb() const override { return PaperColour(); }

    /// The whole frame, in the canvas the platform has begun: the layout's surface, the meters and the grip, then
    /// everything over it.
    void Render(const RECT& client) override {
        if constexpr (Wide) {
            PaintSurface(client);
        } else {
            VFill(client, PaperColour());
            PaintGraph();
            PaintGrid();
        }
        PaintMeters();
        PaintStrip();
        PaintGrip();
        PaintOverlays(client);
    }

    /// While nothing lies over them, the meters (and in Vintage the scope and the tempo lamp) can be drawn alone,
    /// many times a second, without the rest of the frame.
    int Tiles(RECT* tiles, int room) override {
        const bool covered = about_open_ || Numeric() || tip_visible_ || menu_.open || panel_open_ || notes_open_ || list_open_
            || (Strip() && !host_.StripRoom());     // the strip over the layout's lower part
        if (covered || room < 3) {
            return 0;
        }
        int count = 0;
        if (Vintage && !naming_ && !notice_ticks_) {
            tiles[count++] = ScopeBox();
            tiles[count++] = LampBox();
        }
        tiles[count++] = MeterBounds();
        return count;
    }
    void RenderTile(const RECT& tile) override {
        if constexpr (Vintage) {
            const RECT scope = ScopeBox(), lamp = LampBox();
            if (tile.left == scope.left && tile.top == scope.top) {
                PedalScope();
                return;
            }
            if (tile.left == lamp.left && tile.top == lamp.top) {
                TempoLamp();
                return;
            }
        }
        PaintMeters();
    }

    // Keep the graph, table and D2D target idle while only levels are moving. When an overlay covers
    // meters, use normal compositing instead. WM_PRINTCLIENT also takes the normal path for a full DC.

    // One tooltip layer, anchored to the same rectangles as the mouse targets. No focus or input capture.
    mutable wchar_t history_tip_[128] = {}, long_tip_[320] = {};
    struct Tip {
        RECT anchor = {};
        const wchar_t* text = nullptr;
        const wchar_t* key = nullptr;
    };

    void HideTip() {
        tip_at_ = 0;
        if (tip_visible_) {
            tip_visible_ = false;
            Redraw();
        }
    }
    void ArmTip() {
        tip_visible_ = false;
        tip_at_ = plugin_.tooltips() ? NowMs() + 350 : 0;
    }

    const wchar_t* FieldTip(Field field) const {
        switch (field) {
            case Field::Time: return L"Delay time. Double-click to choose a note value.";
            case Field::LowCut: return L"Cut low frequencies in this delay line.";
            case Field::HighCut: return L"Cut high frequencies in this delay line.";
            case Field::Feedback: return L"Set how much of the delay feeds back into itself.";
            case Field::Tap: return L"Tap position as a percentage of delay time. Double-click for notes.";
            case Field::Speed: return L"Modulation rate. Double-click to choose a note value.";
            case Field::Depth: return L"Set how far modulation moves the delay time.";
            case Field::Pan: return L"Position this tap between the left and right channels.";
            case Field::Level: return L"Adjust the level of this tap in the wet mix.";
            case Field::Connect: return L"Choose the input or another tap as the source.";
            case Field::Group: return L"Group adjacent taps to share one delay line.";
            case Field::Sync: return L"Choose which tap to synchronize modulation with.";
            case Field::Wave: return L"Choose the modulation waveform.";
            case Field::Phase: return L"Switch this tap between normal and inverted polarity.";
            case Field::Input: return L"Allow or stop new signal entering this delay line.";
            case Field::EffectLevel: return L"Set the signal level sent into the delay network.";
            case Field::DirectLevel: return L"Adjust the dry signal level in this preset.";
            case Field::DirectPan: return L"Pan the dry signal left or right.";
            case Field::PatchLevel: return L"Adjust this preset's output level without changing other presets.";
            default: return nullptr;
        }
    }

    const wchar_t* MenuTip(const Item& item) const {
        switch (item.action) {
            case Action::SwitchView:
                if (item.value == static_cast<int>(UiMode::Vintage)) {
                    return L"Use the Vintage pedal with Play and Edit pages.";
                }
                if (item.value == static_cast<int>(UiMode::Modern)) {
                    return L"Edit the selected tap beside the interactive arrival map.";
                }
                if (item.value == static_cast<int>(UiMode::Matrix)) {
                    return L"Compare and edit all eight taps in the light Matrix layout.";
                }
                return item.value ? L"Show Expert Wide with the tap inspector." : L"Show the compact Expert layout.";
            case Action::Palette:
                switch (item.value) {
                    case 0: return L"Mint: teal light on graphite.";
                    case 1: return L"Sunset: warm coral on dusky plum.";
                    default: return L"Atavachron: slate and silver planes with a single red.";
                }
            case Action::ToggleTooltips: return L"Show or hide hover tips in every layout.";
            case Action::About: return L"Version and a quick guide to the controls.";
            case Action::ExpressionMorph:
                return plugin_.expression_morph() ? L"Give Expression its macros back. Morph stays where it is."
                    : L"Expression moves Morph instead of the macros: heel A, toe B. Morph stays where it is; what the EXP marks did to the sound goes.";
            case Action::ModWheel: return L"The controller's mod wheel, CC1. While Expression moves Morph it rests.";
            case Action::ToggleFlow: return L"Show signal moving along active routes. Short delays are slowed for clarity.";
            case Action::Number: return L"Type an exact value. Enter to apply, Esc to cancel.";
            case Action::Zoom: return L"Set the size of this layout.";
            case Action::Assign: return L"Map this parameter to a host automation control.";
            case Action::Release: return L"Remove the control assignment and keep the current value.";
            case Action::Factory: return L"Restore the saved value of this parameter.";
            case Action::Notes: return L"Choose a note value: it follows the tempo.";
            case Action::NoNote: return L"Use a plain value instead of the note. It stays as it sounds now.";
            case Action::Tools: return L"Compare or copy sounds without changing global output.";
            case Action::Lock: return item.value ? L"Override the preset without writing into the bank." : L"Restore this preset's own values.";
            case Action::History: return item.value < 0 ? L"Undo through this change." : L"Redo through this change.";
            case Action::Revert: return RevertTip(item.value);
            case Action::SwitchOn: return L"Turn this tap on or off.";
            case Action::Listen: return L"Use this source for the delay input.";
            case Action::WholeRange: return L"Reset both ends of this control's range.";
            case Action::Save: return L"Save changes to the current user preset.";
            case Action::SaveAs: return L"Choose a user slot and name the new preset.";
            case Action::Rename: return L"Change the name of this user preset.";
            case Action::Clear: return L"Delete the saved preset from this user slot.";
            default: return nullptr;
        }
    }

    Tip HoverTip() const {
        if (!plugin_.tooltips() || naming_ || Numeric() || drag_ != Drag::None) {
            return {};
        }
        if (menu_.open) {
            if (menu_.under < 0 || menu_.under >= menu_.count) {
                return {};
            }
            if (MotionRow(menu_.under)) {
                if (!plugin_.flow().Enabled()) {
                    return {menu_.box, L"Enable Animate signal flow to adjust the sliders."};
                }
                return {menu_.box, SettingAt(menu_.under) == MotionSetting::Speed
                    ? L"Pulse speed only. Shift for fine control. Double-click for 1.00x."
                    : L"Pulse brightness. Shift for fine control. Double-click for 100%."};
            }
            const Item& item = menu_.items[menu_.under];
            return {menu_.box, item.enabled ? MenuTip(item) : nullptr};
        }
        const Hit& hit = hover_;
        if ((list_open_ && !OfList(hit.spot)) || (notes_open_ && hit.spot != Spot::Note)) {
            return {};
        }
        if (hit.spot == Spot::Cell && hit.field == Field::Time && TimeHalvings(hit.band) > 0) {     // 3.5: halved to fit
            return {OnNumber(hit, mouse_x_, mouse_y_) ? ValueBox(hit) : FieldRect(hit.band, hit.field), kHalvedTimeTip};
        }
        if (OnNumber(hit, mouse_x_, mouse_y_)) {
            return {ValueBox(hit), hit.spot == Spot::Cell && CanBeNote(hit.field)
                ? L"Click to type. Double-click or right-click for notes." : L"Click to type. Drag right or up to increase, left or down to decrease."};
        }
        switch (hit.spot) {
            case Spot::Previous:
                return {PreviousBox(), plugin_.shown_place() ? L"Load the previous saved preset. Undo restores edits." : L"Already at the first preset.", L"\u2191"};
            case Spot::Next:
                return {NextBox(), plugin_.shown_place() + 1 < kPlaces ? L"Load the next saved preset. Undo restores edits." : L"Already at the last preset.", L"\u2193"};
            case Spot::Toolbar: {
                const RECT r = ToolBox(hit.action);
                switch (hit.action) {
                    case SideA: return {r, L"Switch to A. Right-click for copy and swap."};
                    case SideB: return {r, plugin_.HaveOther() ? L"Switch to B. Right-click for copy and swap." : L"Start B from the current sound."};
                    case Copy: return {r, plugin_.SideB() ? L"Overwrite A with B. Right-click to swap." : L"Overwrite B with A. Right-click to swap."};
                    case Undo:
                    case Redo: {
                        const bool redo = hit.action == Redo;
                        if (redo ? !plugin_.CanRedo() : !plugin_.CanUndo()) return {r, plugin_.StepTitle(redo)};
                        WideFormat(history_tip_, 128, L"%ls: %ls. Right-click for history.",
                                      redo ? L"Redo (Ctrl+Shift+Z)" : L"Undo (Ctrl+Z)", plugin_.StepTitle(redo));
                        return {r, history_tip_};
                    }
                    case LockMenu: return {r, L"Hold levels or tempo across presets, or use Send mode."};
                    default: return {r, L"Compare, copy, undo, redo and mix locks."};
                }
            }
            case Spot::Name: return {NameBox(), L"Browse presets. Ctrl+F to search. Right-click for actions."};
            case Spot::About: return {LogoBox(), L"About Atavachron: version and a quick guide to the controls."};
            case Spot::Level: return {LevelBox(), Vintage ? L"Drag to adjust output. Double-click for 0 dB."
                                                         : L"Adjust output across all presets. Double-click for 0 dB."};
            case Spot::ControlsButton:
                return {ControlsButton(), !Strip() ? L"Expression and the eight macros, in a strip under the window."
                                          : Page() == MacrosTab ? L"Close the strip." : L"Show the macros."};
            case Spot::ViewButton: return {ViewButton(), L"Choose a layout or toggle tips. Double-click to switch layouts."};
            case Spot::CenterMacro: return {MacroAction(1), L"Reset macro offsets only. Manual assignments are unchanged."};
            case Spot::MapMacro: return {hit.control >= 0 ? MacroCard(hit.control) : MacroAction(0), L"Assign free controls at neutral (50%)."};
            case Spot::Expression: {
                const std::wstring name = plugin_.ExpressionName(plugin_.shown_place());
                if (plugin_.ExpressionMorphShown()) {
                    return {ExpressionStrip(), L"Moves Morph, heel A, toe B: the host's Expression parameter. The macros marked EXP rest. "
                                               L"Switched by a right-click on Morph's bar."};
                }
                if (plugin_.expression_morph()) {
                    return {ExpressionStrip(), L"Moves the macros marked EXP until Morph has its two ends: then it moves Morph. "
                                               L"Switched by a right-click on Morph's bar."};
                }
                if (name.empty()) return {ExpressionStrip(), L"Expression moves nothing in this preset yet: tag macro cards with EXP."};
                WideFormat(long_tip_, 320, L"Moves %ls, the macros marked EXP: the host's Expression parameter. Drag to play it; double-click for 50%%, the saved sound.",
                           name.c_str());
                return {ExpressionStrip(), long_tip_};
            }
            case Spot::ExpressionTag:
                return {ExpressionTag(hit.control), !plugin_.expression_plan(plugin_.shown_place()).Moves(hit.control)
                                                        ? L"Let Expression move this macro in this preset."
                                                        : plugin_.ExpressionMorphShown()
                                                        ? L"Rests while Expression moves Morph (right-click on Morph's bar). Click to release it."
                                                        : L"Expression moves this macro in this preset. Click to release it."};
            case Spot::Morph: {
                const RECT box = MorphKey(hit.action);
                const bool ready = plugin_.Morph().Ready();
                switch (hit.action) {
                    case 0: return {box, L"Capture the current sound as end A."};
                    case 1: return {box, L"Capture the current sound as end B."};
                    case 2: return {box, L"Use the Compare A and B sounds as the two ends."};
                    case 3: return {box, L"Forget both ends. Undo brings them back."};
                    case 4: return {box, L"Routing, groups and switches change at the start of the way."};
                    case 5: return {box, L"Routing, groups and switches change halfway."};
                    case 6: return {box, L"Routing, groups and switches change at the end of the way."};
                    case 10:
                        return {box, plugin_.ExpressionMorphShown() ? kMorphByExpressionNote : ready ? kMorphBarTip : kMorphNoEndsTip};
                    case 11:
                    case 12:
                        return {box, ready ? L"Sweep there in the sweep time, recorded as automation while the host writes it. "
                                             L"While Morph moves, this instance uses about twice the CPU."
                                           : L"Capture a sound on each side first."};
                    case 13: return {box, L"Stop the sweep where it is."};
                    default:
                        return {box, hit.action < 10 ? L"Sweep in this time. While Morph moves, this instance uses about twice the CPU."
                                                     : L"Sweep in bars of the host's tempo, or the preset's without Host sync. While "
                                                       L"Morph moves, this instance uses about twice the CPU."};
                }
            }
            case Spot::Pattern:
                return {PatternKey(hit.action), hit.action < 6 ? L"Show this shape for the eight taps. Nothing changes until Apply."
                                              : hit.action < 9 ? L"How long the pattern is. Nothing changes until Apply."
                                              : hit.action < 12 ? L"How far the pattern spreads. Nothing changes until Apply."
                                              : L"Replaces all 8 paths with parallel taps. Mix and controls stay intact."};
            case Spot::Variation: {
                static const wchar_t* const words[kLockValues] = {
                    L"Randomize varies the sound a little.", L"Randomize varies the sound within musical limits.", L"Randomize goes far.",
                    L"Lock every value of every tap.", L"Let go of every lock.",
                    L"Vary every value that is not locked. Mix and routing never change. Undo brings the sound back.",
                    L"Every tap's values in a table, each with its lock."};
                return {VariationKey(hit.action), hit.action < kLockValues ? words[hit.action]
                                                : hit.action < kLockTaps ? L"Lock this value in all eight taps, or let go of it."
                                                                         : L"Lock all values of this tap, or let go of them."};
            }
            case Spot::Value: return {ValueKey(hit.action), L"Click a value, row or tap to lock. Dim values stay fixed. Mix and routing never change."};
            case Spot::Demo: {
                const auto& s = kShows[hit.action];
                WideFormat(long_tip_, 320, L"A   %ls   \u2192   B   %ls.   %ls\nLoads the sound and both Morph ends. Undo restores the previous sound; your saved presets are never overwritten.",
                           s.start, s.finish, s.cue);
                return {ShowKey(hit.action), long_tip_};
            }
            case Spot::PanelClose: return {PanelClose(), L"Close this table.", L"Esc"};
            case Spot::PanelHead: return {PanelHead(), L"Drag to move this table out of the way. Double-click puts it back."};
            case Spot::StripArrow: return {StripArrow(), L"Open the strip: macros, patterns, Morph and more."};
            case Spot::StripClose: return {StripClose(), L"Close the strip."};
            case Spot::StripPage: {
                static const wchar_t* const words[StripTabs] = {
                    L"Expression and the eight macros.",
                    L"Lay out all eight taps as a pattern.", L"Vary the sound within musical limits, with locks.",
                    L"Blend between two captured sounds.", L"Twelve sounds with both Morph ends ready.",
                    L"Edit the original host control assignments and ranges."};
                return {StripPage(hit.action), words[hit.action]};
            }
            case Spot::Grip: return {GripBox(), L"Drag to resize. Double-click for 100%. Right-click for sizes."};
            case Spot::Sync:
                return {SyncButton(), plugin_.sync_host() ? L"Switch back to the preset's own tempo. Right-click for In time and Snap to grid."
                                                          : L"Follow the DAW tempo and transport. Right-click for In time and Snap to grid."};
            case Spot::Tempo:
                return {TempoCell(), plugin_.sync_host() ? L"Turn off Host sync to edit the preset tempo."
                                                         : L"Drag to set BPM. Hold Shift for fine adjustment."};
            case Spot::Wire:
                return {ConnectBox(), wiring_ ? L"Click the source tap or IN. Escape cancels." : L"Choose a new source for the selected tap. Or Shift-drag it onto a source."};
            case Spot::Fit:
                return {FitBox(), fit_short_ ? L"Return to the standard time scale." : L"Fit the time scale to short delays without changing the sound."};
            case Spot::Pick:
                return {PickBox(hit.band), wiring_ ? L"Use this tap as the source." : L"Click to inspect. Double-click turns the tap on or off. Right-click for routing."};
            case Spot::Active:
                return {FootBox(true), plugin_.shown_bypass() ? L"Enable the effect." : L"Bypass the effect and clear Solo."};
            case Spot::TapTempo:
                return {FootBox(false), plugin_.sync_host() ? L"LED follows the DAW tempo. Turn off Host sync to tap a tempo."
                                                           : L"Tap twice for 30 to 300 BPM. The LED flashes on each beat."};
            case Spot::Page:
                if (Vintage) {
                    return {PageBox(hit.action), hit.action == 0 ? L"Show the six main tap knobs."
                        : L"Edit tap percentage, filters, waveform, sync and routing."};
                }
                return {PageBox(hit.action), hit.action == 0 ? L"Edit low cut and high cut."
                    : hit.action == 1 ? L"Edit speed, depth, wave and modulation sync." : L"Edit the source, group, input and phase."};
            case Spot::In:
                return Modern ? Tip{InBox(FitGraph()), wiring_ ? L"Use the input as the source." : L"Shift-drag a tap here to feed it from the input."} : Tip{};
            case Spot::Header: {
                RECT box = HeaderCell(hit.band);
                if (!SingleTap) {
                    box.right = SoloCell(hit.band).left;
                    return {box, L"Click to select. Double-click for on/off. Right-click for routing."};
                }
                return {box, state_.seen.patch.band[hit.band].on ? L"Turn this tap off. Right-click for routing."
                                                               : L"Turn this tap on. Right-click for routing."};
            }
            case Spot::Solo:
                if (!SoloAvailable(hit.band)) {
                    return {SoloCell(hit.band), plugin_.shown_bypass() ? L"Turn off bypass to audition taps." : L"Turn this tap on to use Solo."};
                }
                return {SoloCell(hit.band), plugin_.solo() == (1u << hit.band) ? L"Return to the full mix. Shift-click to add other taps."
                    : L"Listen to this tap alone. Shift-click to add or remove it."};
            case Spot::ClearSolo:
                return plugin_.solo() ? Tip{SoloClearBox(), L"Clear all solos and restore the full mix.", L"Esc"} : Tip{};
            case Spot::Node: {
                const RECT box = {mouse_x_ - Px(12), mouse_y_ - Px(16), mouse_x_ + Px(12), mouse_y_ + Px(16)};
                if (Modern && wiring_) {
                    return {box, L"Use this tap as the source of the selected tap."};
                }
                const GraphNodes stacked = DrawnNodes(FitGraph());
                if (StackCount(stacked, hit.band) > 1) {
                    return {box, L"These taps share pan and time. Click again for the next one; drag to pull it out."};
                }
                return {box, state_.seen.patch.band[hit.band].on ? L"Drag for pan and time. Shift-drag to connect. Double-click to turn off."
                                                                : L"Double-click to turn this tap on."};
            }
            case Spot::Cell:
                if (TapTrack(hit.field)) {
                    return {FieldRect(hit.band, hit.field), NoteAt(hit.band, hit.field)
                        ? L"Drag to change the note. Double-click for notes."
                        : L"Click to set. Drag freely. Shift for fine control."};
                }
                for (int row = 0; row < kGridRows; ++row) {
                    if (kRows[row] == hit.field) {
                        return {CellBox(row, hit.band), FieldTip(hit.field)};
                    }
                }
                break;
            case Spot::Whole:
                for (int i = 0; i < kWholeFieldCount; ++i) {
                    if (kWholeFields[i] == hit.field) {
                        if (FullFooter) {
                            return {WholeCell(i), L"Click to set. Drag freely. Shift for fine control."};
                        }
                        return {WholeCell(i), FieldTip(hit.field)};
                    }
                }
                break;
            case Spot::Star: return {FilterStrip(), L"Add or remove this preset from favorites without loading it."};
            case Spot::Browser:
                if (picking_) return {};
                if (hit.action == EndFilters) return {ShowShortcut(), L"Afterhours: 12 sounds with two Morph endpoints each."};
                if (hit.action == Search) return {FilterBox(Search), L"Search by name or number. Enter loads a match. Esc closes."};
                if (hit.action == Favorites) return {FilterBox(Favorites), L"Show only favorite presets."};
                if (hit.action == Reset) return {FilterBox(Reset), L"Clear the search and filters. Favorites are kept."};
                return {};
            case Spot::ListBar: return {BarHandle(), L"Drag to scroll through the preset bank."};
            case Spot::ListAction: {
                if (hit.action < 0 || hit.action >= kActionCount) {
                    return {};
                }
                const RECT box = ActionBox(hit.action);
                if (picking_) {
                    return hit.action == kActionCount - 1 ? Tip{box, L"Cancel Save As.", L"Esc"} : Tip{};
                }
                const bool enabled = ActionEnabled(hit.action);
                switch (static_cast<ListDo>(hit.action)) {
                    case ListDo::Save: return {box, plugin_.user_used(plugin_.shown_place()) ? L"Save changes to this user slot."
                                                                                       : L"Save a copy in the user bank."};
                    case ListDo::SaveAs: return {box, L"Choose a user slot and name the new preset."};
                    case ListDo::Rename: return {box, enabled ? L"Rename this user preset." : L"Select a saved user preset to rename it."};
                    case ListDo::Revert: return {box, enabled ? RevertTip(plugin_.shown_place()) : L"No changes to undo in this preset."};
                    case ListDo::Clear: return {box, enabled ? L"Ask before emptying this user slot." : L"Select a saved user preset to empty its slot."};
                }
                break;
            }
            case Spot::ControlName:
            case Spot::ControlLeast:
            case Spot::ControlMost:
            case Spot::ControlBar: {
                const int i = hit.control;
                if (!hit.routed) return {MacroCard(i), L"Drag to adjust. Click the number to type. Right-click to unmap."};
                const auto field = plugin_.assignment(i).target;
                const RECT row = MacroCard(i);
                if (field == ud::ControlTarget::Off) {
                    return {row, Vintage ? L"Right-click a pedal parameter to assign it to this control."
                                        : Modern ? L"Right-click a parameter in the inspector to assign it to this control."
                                        : L"Right-click a matrix parameter to assign it to this control."};
                }
                if (hit.spot == Spot::ControlBar) {
                    return {row, L"Drag to adjust the assigned parameter within its range."};
                }
                if (hit.spot == Spot::ControlName) {
                    return {row, OfPatch(FieldOf(field)) ? L"Right-click for control options." : L"Select the assigned tap. Right-click for options."};
                }
                return {row, hit.spot == Spot::ControlLeast ? L"Drag the lower limit. Double-click for the full range."
                                                           : L"Drag the upper limit. Double-click for the full range."};
            }
            case Spot::Note:
                if (hit.note > 0 && notes_field_ == Field::Time && HalvingsToFit(NoteMs(hit.note, state_.seen.bpm), Longest(notes_band_)) > 0) {
                    return {NoteEntry(hit.note), kHalvedTip};
                }
                if (hit.note >= 0) {
                    return {NoteEntry(hit.note), hit.note == 0 ? L"Use a numeric value instead of tempo sync." : L"Use this note duration at the current tempo."};
                }
                break;
            default: break;
        }
        return {};
    }

    void PaintTip() {
        if (!tip_visible_) {
            return;
        }
        Tip tip = HoverTip();
        if (!tip.text) {
            return;
        }
        // One line - or as many as the text has (a new line of its own) and the window's width asks for.
        const int pad = Px(6), beside = Px(tip.key ? 64 : 24), room = Px(kViewWidth) - 2 * pad - beside;
        std::vector<std::wstring> rows(1);
        for (const wchar_t* word = tip.text; *word != L'\0';) {
            const wchar_t* end = word;
            while (*end != L'\0' && *end != L' ' && *end != L'\n') ++end;
            const std::wstring next = rows.back().empty() ? std::wstring(word, end) : rows.back() + L' ' + std::wstring(word, end);
            if (!rows.back().empty() && graphics_.Measure(next.c_str(), V::UiCell) > room) {
                rows.emplace_back(word, end);
            } else {
                rows.back() = next;
            }
            if (*end == L'\n') rows.emplace_back();
            word = *end == L'\0' ? end : end + 1;
        }
        int measured = 0;
        for (const std::wstring& row : rows) {
            const int wide = graphics_.Measure(row.c_str(), V::UiCell);
            measured = wide > measured ? wide : measured;
        }
        const int row_height = Px(17), height = Px(34) + (static_cast<int>(rows.size()) - 1) * row_height;
        const int width = Within(measured + beside, Px(36), Px(kViewWidth) - 2 * pad);
        const int left = Within(static_cast<int>(tip.anchor.left), pad, Px(kViewWidth) - width - pad);
        const int above = tip.anchor.top - pad - height;
        const int limit = Px(Bottom()) - height - pad;
        const int top = Within(above >= pad ? above : static_cast<int>(tip.anchor.bottom) + pad, pad, limit);
        const RECT box = {left, top, left + width, top + height};
        const Palette& p = Colours();
        const unsigned gold = p.solo;
        const float radius = Wide ? 5.0f : 0.0f;
        graphics_.Shadow(box, radius, 0.9f);
        VFill(box, p.tip_paper, radius);
        VFrame(box, p.tip_edge, radius);
        VFill({box.left + Px(1), box.top + Px(1), box.left + Px(4), box.bottom - Px(1)}, gold, radius > 0 ? 1.5f : 0.0f);
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const int down = static_cast<int>(row) * row_height;
            VText(rows[row].c_str(), {box.left + Px(11), box.top + down, box.right - Px(tip.key ? 41 : 9), box.top + down + Px(34)}, p.tip_text, V::UiCell);
        }
        if (tip.key) {
            const RECT key = {box.right - Px(39), box.top + Px(6), box.right - Px(7), box.top + Px(28)};
            VFill(key, p.tip_key_paper, radius > 0 ? 3.0f : 0.0f);
            VText(tip.key, key, gold, V::UiSmall, V::Centre);
        }
    }

    // ---- the popups' vector pass: one Direct2D pass over the finished frame, in every layout ---------------------------

    /// Popup corners: rounded in the 1120-wide layouts, nearly square in Compact's technical style.
    static constexpr float kPopupRadius = Wide ? 6.0f : 2.0f;
    void VFill(const RECT& r, unsigned colour, float radius = 0) { graphics_.Block(r, colour, radius); }
    void VFrame(const RECT& r, unsigned colour, float radius = 0) { graphics_.Frame(r, colour, 1, radius); }
    void VText(const wchar_t* text, const RECT& r, unsigned colour, V::Face face, V::Align align = V::Left) {
        graphics_.Label(r, text, face, colour, align);
    }
    /// As GDI's DrawText with one line, vertically centred: `how` gives the side (DT_CENTER, DT_RIGHT or left),
    /// the face is the one chosen last (face_), as a font selected into a DC.
    void VWrite(const wchar_t* text, const RECT& r, unsigned colour, UINT how) {
        graphics_.Label(r, text, face_, colour, (how & DT_CENTER) ? V::Centre : (how & DT_RIGHT) ? V::Right : V::Left,
                        (how & DT_END_ELLIPSIS) != 0);
    }
    /// Where a text field's text began when it was drawn last, and in which face: a click is turned into a caret
    /// position with it.
    struct TypedLayout {
        int left = 0;
        V::Face face = V::UiCell;
    };

    /// A one-line text field: its text, the selection and the caret. The text starts at `left`; when it is wider than
    /// `clip`, it moves left so that the caret stays in view. Everything is clipped to `clip`; the selection and the
    /// caret span `marks` vertically. Returns where the text began.
    TypedLayout PaintTyped(const std::wstring& text, const TextCaret& at, V::Face face, const RECT& clip, int left,
                           const RECT& marks, unsigned ink, unsigned chosen_ink, unsigned chosen_paper, unsigned caret_ink,
                           int caret_width, bool show_caret) {
        const auto width_of = [&](std::size_t chars) {
            return chars > 0 ? graphics_.Measure(text.substr(0, chars).c_str(), face) : 0;
        };
        const std::size_t first = std::min(at.First(), text.size());
        const std::size_t last = std::min(at.Last(), text.size());
        const std::size_t caret = std::min(at.caret, text.size());
        const int caret_x = width_of(caret);
        if (left + caret_x > clip.right - Px(2)) {
            left = clip.right - Px(2) - caret_x;
        }
        const int full = width_of(text.size());
        graphics_.PushClip(clip);
        if (last > first) {
            VFill(RECT{left + width_of(first) - Px(1), marks.top, left + width_of(last) + Px(1), marks.bottom}, chosen_paper);
        }
        const auto write = [&](std::size_t from, std::size_t to, unsigned colour) {
            if (to > from) {
                const int start = left + width_of(from);
                graphics_.Label(RECT{start, clip.top, left + full + Px(8), clip.bottom}, text.substr(from, to - from).c_str(), face,
                                colour, V::Left, false);
            }
        };
        write(0, first, ink);
        write(first, last, chosen_ink);
        write(last, text.size(), ink);
        if (show_caret && first == last) {
            VFill(RECT{left + caret_x, marks.top, left + caret_x + caret_width, marks.bottom}, caret_ink);
        }
        graphics_.PopClip();
        return TypedLayout{left, face};
    }

    /// A click in a text field: the caret goes to the gap between characters nearest to `x`; with Shift the selection
    /// stretches to it.
    void PlaceTypedCaret(const std::wstring& text, TextCaret& at, const TypedLayout& layout, int x, bool extend) {
        std::size_t best = 0;
        const auto distance_to = [x](int edge) { return x > edge ? x - edge : edge - x; };
        int nearest = distance_to(layout.left);
        for (std::size_t chars = 1; chars <= text.size(); ++chars) {
            const int distance = distance_to(layout.left + graphics_.Measure(text.substr(0, chars).c_str(), layout.face));
            if (distance < nearest) {
                nearest = distance;
                best = chars;
            }
        }
        at.Place(best, extend);
        Redraw();
    }

    /// Menus, the tip, the typed value and the About card, drawn last. A failed pass (a lost device) is drawn
    /// again with the next frame.
    /// What lies over the layout's own surface, in the frame's single pass: Compact's top row (or a name being typed),
    /// the notice, the panel, the notes, the preset list, menus, the tip, the typed value and the About card.
    void PaintOverlays(const RECT& client) {
        face_ = V::UiRow;
        if (!Wide) {
            PaintTop();
        } else if (naming_) {
            PaintNameBox();                         // the name being typed over the layout's own top row
        }
        PaintNotice();
        PaintPanel();
        PaintNotes();
        PaintList();
        PaintMenu();
        PaintTip();
        PaintNumber();
        PaintAbout(client);
    }


    // ---- About ---------------------------------------------------------------------------------------------------------

    void OpenAbout() {
        if (Numeric()) {
            CancelNumber();
        }
        if (menu_.open) {
            CloseMenu();
        }
        if (list_open_) {
            OpenList(false);
        }
        if (notes_open_) {
            CloseNotes();
        }
        HideTip();
        about_open_ = true;
        Redraw();
    }

    /// The About card over the middle of the window, in the colours of the layout shown: the wordmark, the version
    /// and format, a short guide to the mouse and keys. Any click or Escape closes it.
    void PaintAbout(const RECT& client) {
        if (!about_open_) {
            return;
        }
        const auto wide_text = [](const char* from, wchar_t* to, int room) {
            int i = 0;
            for (; from[i] != 0 && i + 1 < room; ++i) {
                to[i] = static_cast<wchar_t>(static_cast<unsigned char>(from[i]));
            }
            to[i] = 0;
        };
        const RECT card = AboutCard(client);
        const int left = card.left, top = card.top;
        // The wordmark's own colour in the 1120-wide layouts but Vintage, the amber of the rest.
        const unsigned accent = Wide && !Vintage ? Colours().accent : AmberInkColour();
        const float radius = Wide ? 10.0f : 2.0f;
        graphics_.Opacity(Matrix ? 0.18f : 0.45f);   // the window recedes behind the card
        graphics_.Block(client, Colours().scrim);
        graphics_.Opacity(1);
        graphics_.Shadow(card, radius, 1.4f);
        VFill(card, MenuPaperColour(), radius);
        VFrame(card, EdgeColour(), radius);
        // The accent along the top, inside the rounded corners.
        graphics_.PushClip(RECT{card.left, card.top, card.right, card.top + Px(4)});
        VFill(card, accent, radius);
        graphics_.PopClip();
        const auto at = [&](int x, int y, int x1, int y1) { return RECT{left + Px(x), top + Px(y), left + Px(x1), top + Px(y1)}; };

        const int bars[] = {16, 30, 22, 12};
        for (int i = 0; i < 4; ++i) {
            const int x = 30 + 8 * i, half = bars[i] / 2 + 3;
            VFill(at(x, 54 - half, x + 5, 54 + half), accent, 2);
        }
        VText(L"A R C A N E   H A R M O N I C S", at(76, 22, 520, 40), FaintInkColour(), V::UiSmall);
        VText(L"Atavachron", at(74, 34, 520, 82), InkColour(), V::UiWordmark);

        wchar_t version[24], line[96];
        wide_text(kVersion, version, 24);
        VText(L"Eight-line modulation delay", at(30, 92, 520, 112), FaintInkColour(), V::UiCell);
#if defined(_WIN32)
        WideFormat(line, 96, L"Version %ls   \u00b7   VST3   \u00b7   Windows 64-bit", version);
#elif defined(__APPLE__)
        WideFormat(line, 96, L"Version %ls   \u00b7   VST3 / AU   \u00b7   macOS (alpha)", version);
#else
        WideFormat(line, 96, L"Version %ls   \u00b7   VST3   \u00b7   Linux x86-64 (alpha)", version);
#endif
        VText(line, at(30, 114, 520, 136), InkColour(), V::UiName);
        VText(L"Stereo in and out   \u00b7   zero latency   \u00b7   any sample rate", at(30, 136, 520, 154), DimInkColour(), V::UiSmall);

        VFill(at(30, 166, 510, 167), EdgeColour());
        VText(L"QUICK GUIDE", at(30, 174, 510, 192), accent, V::UiSmall);
        static constexpr const wchar_t* kGuide[][2] = {
            {L"Drag", L"Any direction. Right or up increases, Shift for fine steps."},
            {L"Click a value", L"Type an exact number. Tab moves to the next one."},
            {L"Double-click", L"Restore the saved value. On a tap number: on / off."},
            {L"Right-click", L"Host control assignment, routing, copy and history."},
            {L"Ctrl+Z", L"Undo. Ctrl+Shift+Z redoes."},
            {L"Ctrl+F", L"Search the preset browser."},
            {L"Esc", L"Close a menu or this card, then clear Solo."},
        };
        for (int i = 0; i < 7; ++i) {
            const int y = 196 + 23 * i;
            VText(kGuide[i][0], at(30, y, 160, y + 22), InkColour(), V::UiName);
            VText(kGuide[i][1], at(160, y, 516, y + 22), FaintInkColour(), V::UiCell);
        }

        VFill(at(30, 366, 510, 367), EdgeColour());
        VText(L"\u00a9 2026 Arcane Harmonics", at(30, 376, 300, 396), DimInkColour(), V::UiSmall);

        // Support: the QR code of the page at the top right - dark on light, as a phone reads it - and a button under the
        // guide; both open the page.
        const RECT code = AboutCode(client);
        VFill(code, 0xffffff, 4);
        const int quiet = 2, span = kSupportCodeSize + 2 * quiet;
        const double cell = static_cast<double>(code.right - code.left) / span;
        for (int row = 0; row < kSupportCodeSize; ++row) {
            for (int col = 0; col < kSupportCodeSize; ++col) {
                if ((kSupportCode[row] >> col & 1u) == 0) {
                    continue;
                }
                const auto edge = [&](int k) { return static_cast<LONG>(std::floor(code.left + (k + quiet) * cell + 0.5)); };
                const auto edge_y = [&](int k) { return static_cast<LONG>(std::floor(code.top + (k + quiet) * cell + 0.5)); };
                graphics_.Block(RECT{edge(col), edge_y(row), edge(col + 1), edge_y(row + 1)}, 0x101014);
            }
        }
        VText(L"boosty.to/a_nee", at(404, 114, 526, 132), FaintInkColour(), V::UiSmall);
        const RECT support = AboutSupport(client);
        const bool hot = Inside(support, mouse_x_, mouse_y_) || Inside(code, mouse_x_, mouse_y_);
        graphics_.Opacity(hot ? 1.0f : 0.88f);
        VFill(support, accent, Wide ? 6.0f : 2.0f);
        graphics_.Opacity(1);
        VText(L"\u2665   Support Atavachron", support, MenuPaperColour(), V::UiName, V::Centre);
    }
    /// The About card over the middle of the window, and its parts: the QR code and the Support button.
    RECT AboutCard(const RECT& client) const {
        const int width = Px(540) < client.right - Px(24) ? Px(540) : static_cast<int>(client.right) - Px(24);
        const int height = Px(412) < client.bottom - Px(24) ? Px(412) : static_cast<int>(client.bottom) - Px(24);
        const int left = (client.right - width) / 2, top = (client.bottom - height) / 2;
        return RECT{left, top, left + width, top + height};
    }
    RECT AboutCode(const RECT& client) const {
        const RECT card = AboutCard(client);
        return RECT{card.left + Px(420), card.top + Px(18), card.left + Px(510), card.top + Px(108)};
    }
    RECT AboutSupport(const RECT& client) const {
        const RECT card = AboutCard(client);
        return RECT{card.left + Px(338), card.top + Px(371), card.left + Px(510), card.top + Px(399)};
    }
    bool OverSupport(int x, int y) const {
        const RECT client = host_.Client();
        return Inside(AboutSupport(client), x, y) || Inside(AboutCode(client), x, y);
    }

    /// A small solid triangle around (x, y), pointing `way`: `half_long` from the middle of its base to either end,
    /// `half_short` from there to its point and back.
    void Triangle(int x, int y, Way way, int half_long, int half_short, unsigned colour) {
        POINT points[3] = {};
        switch (way) {
            case Way::Left:
                points[0] = POINT{x + half_short, y - half_long};
                points[1] = POINT{x + half_short, y + half_long};
                points[2] = POINT{x - half_short, y};
                break;
            case Way::Right:
                points[0] = POINT{x - half_short, y - half_long};
                points[1] = POINT{x - half_short, y + half_long};
                points[2] = POINT{x + half_short, y};
                break;
            case Way::Down:
                points[0] = POINT{x - half_long, y - half_short};
                points[1] = POINT{x + half_long, y - half_short};
                points[2] = POINT{x, y + half_short};
                break;
            case Way::Up:
                points[0] = POINT{x - half_long, y + half_short};
                points[1] = POINT{x + half_long, y + half_short};
                points[2] = POINT{x, y - half_short};
                break;
        }
        graphics_.Polygon(points, 3, colour);
    }

    /// The row along the top: the arrows to the patch before and after, the patch - the button of its list -, LEVEL's
    /// bar and the controls' button.
    void PaintTop() {
        const int place = plugin_.shown_place();
        PaintStep(PreviousBox(), Way::Left, place > 0, hover_.spot == Spot::Previous);
        PaintStep(NextBox(), Way::Right, place < kPlaces - 1, hover_.spot == Spot::Next);
        PaintNameBox();
        if (Vintage && naming_) {
            return;
        }
        PaintTopRest();
    }

    /// The patch: its number in the list's colour, a star when the window has changed it, its name; the arrow at
    /// the right says that a list drops down. While a name is typed: the slot, the text and a caret.
    void PaintNameBox() {
        const int place = plugin_.shown_place();
        const RECT name = NameBox();
        VFill(name, list_open_ || hover_.spot == Spot::Name ? UnderMousePaperColour() : ListPaperColour());
        VFrame(name, list_open_ ? BarHeldInkColour() : EdgeColour());
        face_ = V::UiName;
        wchar_t wide[128];
        if (naming_) {                              // a name being typed: the slot's number, the text, a caret
            VFill(name, UnderMousePaperColour());
            VFrame(name, AmberInkColour());
            CountOf(naming_to_, wide, 128);
            VWrite(wide, RECT{name.left + Px(4), name.top, name.left + Px(30), name.bottom}, BlueInkColour(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            const RECT field = {name.left + Px(40), name.top + Px(4), name.right - Px(6), name.bottom - Px(4)};
            name_layout_ = PaintTyped(name_text_, name_at_, face_, RECT{field.left, name.top, field.right, name.bottom},
                                      field.left, field, Colours().strong_text, Colours().selection_text,
                                      Colours().selection_paper, Colours().strong_text, Px(1), true);
        } else {
            plugin_.DraftNumber(place, wide, 128);
            VWrite(wide, RECT{name.left + Px(4), name.top, name.left + Px(30), name.bottom}, BlueInkColour(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            if (plugin_.edited(place)) {
                VWrite(L"*", RECT{name.left + Px(32), name.top, name.left + Px(40), name.bottom}, AmberInkColour(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
            const std::wstring patch_name = plugin_.DraftName(place);
            VWrite(patch_name.empty() ? L"(empty)" : patch_name.c_str(), RECT{name.left + Px(42), name.top, name.right - Px(24), name.bottom},
                  patch_name.empty() ? FaintInkColour() : Colours().strong_text, kLeft);
            Triangle(static_cast<int>(name.right) - Px(13), static_cast<int>(name.top + name.bottom) / 2, list_open_ ? Way::Up : Way::Down,
                     Px(4), Px(2), FaintInkColour());
        }
    }

    void PaintTopRest() {
        wchar_t wide[128];
        PaintTools();
        const RECT view = ViewButton();
        VFill(view, hover_.spot == Spot::ViewButton ? UnderMousePaperColour() : ListPaperColour());
        VFrame(view, EdgeColour());
        face_ = V::UiCell;
        VWrite(L"View", view, TempoInkColour(), kCentred);
        PaintLevel();
        // The Macros button: lit while the strip is open; how many of the controls have something assigned.
        const RECT button = ControlsButton();
        const bool open = Strip();
        VFill(button, open ? ChosenPaperColour() : (hover_.spot == Spot::ControlsButton ? UnderMousePaperColour() : ListPaperColour()));
        VFrame(button, open ? BarHeldInkColour() : EdgeColour());
        int assigned = 0;
        for (int control = 0; control < kControls; ++control) {
            assigned += plugin_.assignment(control).target != ud::ControlTarget::Off ? 1 : 0;
        }
        if (assigned > 0) {
            WideFormat(wide, 128, L"Macros %d", assigned);
        } else {
            WideFormat(wide, 128, L"Macros");
        }
        face_ = V::UiCell;
        VWrite(wide, RECT{button.left + Px(2), button.top, button.right - Px(14), button.bottom}, InkColour(), kCentred);
        Triangle(static_cast<int>(button.right) - Px(10), static_cast<int>(button.top + button.bottom) / 2,
                 open ? Way::Up : Way::Down, Px(4), Px(2), FaintInkColour());
    }

    /// The grip in the lower right corner: three short slanting lines, brighter under the mouse and while held.
    void PaintGrip() {
        const RECT grip = GripBox();
        const bool lit = drag_ == Drag::Grip || hover_.spot == Spot::Grip;
        pen_ = VPen{lit ? InkColour() : DimInkColour(), static_cast<float>(1), V::Solid};
        const int right = static_cast<int>(grip.right) - Px(2), bottom = static_cast<int>(grip.bottom) - Px(2);
        for (int line = 1; line <= 3; ++line) {
            const int reach = Px(3 * line);
            VLine(right - reach, bottom, right + 1, bottom - reach - 1);
        }
    }

    /// One of the arrows: dim where there is no patch that way.
    void PaintStep(const RECT& box, Way way, bool possible, bool under_mouse) {
        VFill(box, possible && under_mouse ? UnderMousePaperColour() : ListPaperColour());
        VFrame(box, EdgeColour());
        Triangle(static_cast<int>(box.left + box.right) / 2, static_cast<int>(box.top + box.bottom) / 2, way, Px(5), Px(3),
                 possible ? InkColour() : DimInkColour());
    }

    /// LEVEL's bar: filled as far as the level reaches from -20 dB, a mark at 0 dB, and the value written on it - grey
    /// while the effect is bypassed, LEVEL then having nothing to do.
    void PaintLevel() {
        const int step = plugin_.shown_level();
        const bool bypassed = !Unpack(state_.pedal_state).effect_on;
        const RECT box = LevelBox();
        VFill(box, ListPaperColour());
        const int width = static_cast<int>(box.right - box.left);
        const int reach = static_cast<int>(box.left) + (step + 1) * width / kLevelSteps;
        VFill(RECT{box.left, box.top, reach, box.bottom}, drag_ == Drag::Level ? BarHeldInkColour() : (bypassed ? BypassedInkColour() : LevelInkColour()));
        const int zero = static_cast<int>(box.left) + (kLevelZeroStep + 1) * width / kLevelSteps;
        VFill(RECT{zero - 1, box.top, zero + 1, box.bottom}, InkColour());
        VFrame(box, EdgeColour());
        char level[24];
        LevelText(step, level, sizeof(level));
        char text[48];
        std::snprintf(text, sizeof(text), "%s  %s", bypassed ? "Bypassed" : Wide ? "Output" : "Level", level);
        wchar_t wide[48];
        PutText(wide, text);
        face_ = V::UiName;
        VWrite(wide, RECT{box.left + Px(2), box.top, zero - Px(2), box.bottom}, Colours().strong_text, kCentred);   // clear of the mark
    }

    /// The list, dropped down under the name: the rows in sight, and the bar that tells where in the list they are.
    void PaintList() {
        if (!list_open_) {
            return;
        }
        const RECT list = ListBox();
        if (Wide) {
            const RECT top = ActionsBox();
            graphics_.Shadow(RECT{top.left - 1, top.top - 1, list.right + 1, list.bottom + 1}, 2);
        }
        VFill(list, ListPaperColour());
        PaintActions();
        PaintFilters();
        if (!state_.library.count) {
            VWrite(L"No matching presets. Try a different search or Reset.", list, FaintInkColour(), kCentred);
        }
        const int chosen = plugin_.shown_place();
        const int row_height = Px(kRowHeight);
        face_ = V::UiRow;
        for (int row = 0; row < kRowsShown && top_row_ + row < state_.library.count; ++row) {
            const int place = state_.library.places[top_row_ + row];
            const RECT box = {list.left, list.top + row * row_height, list.right - Px(kBarWidth), list.top + (row + 1) * row_height};
            PaintRow(place, box, place == chosen, place == under_mouse_);
        }
        RECT handle = BarHandle();
        handle.left += Px(2);
        handle.right -= Px(2);
        if (TopLimit()) VFill(handle, drag_ == Drag::ListBar ? BarHeldInkColour() : BarInkColour());
        const RECT actions = ActionsBox();
        VFrame(RECT{actions.left - 1, actions.top - 1, list.right + 1, list.bottom + 1}, BarHeldInkColour());
    }

    /// The buttons along the list's top - or, while Save as waits for a slot, what it waits for and Cancel.
    void PaintActions() {
        const RECT bar = ActionsBox();
        VFill(bar, MenuPaperColour());
        VFill(RECT{bar.left, bar.bottom - 1, bar.right, bar.bottom}, EdgeColour());
        face_ = V::UiCell;
        if (picking_) {
            wchar_t line[96], count[16];
            CountOf(pick_from_, count, 16);
            WideFormat(line, 96, L"Save %ls as: click a user slot (U1 .. U90)", count);
            const RECT cancel = ActionBox(kActionCount - 1);
            VWrite(line, RECT{bar.left + Px(8), bar.top, cancel.left - Px(4), bar.bottom}, AmberInkColour(), kLeft);
            const bool under = hover_.spot == Spot::ListAction && hover_.action == kActionCount - 1;
            VFill(cancel, under ? UnderMousePaperColour() : ListPaperColour());
            VFrame(cancel, EdgeColour());
            VWrite(L"Cancel", cancel, InkColour(), kCentred);
            return;
        }
        const wchar_t* const names[kActionCount] = {L"Save", L"Save as ...", L"Rename ...", L"Revert", L"Empty ..."};
        for (int action = 0; action < kActionCount; ++action) {
            const RECT button = ActionBox(action);
            const bool enabled = ActionEnabled(action);
            const bool under = enabled && hover_.spot == Spot::ListAction && hover_.action == action;
            VFill(button, under ? UnderMousePaperColour() : ListPaperColour());
            VFrame(button, EdgeColour());
            // Save in amber while there is something to save.
            const bool urgent = action == static_cast<int>(ListDo::Save) && plugin_.edited(plugin_.shown_place());
            VWrite(names[action], button, !enabled ? DimInkColour() : (urgent ? AmberInkColour() : InkColour()), kCentred);
        }
    }

    /// A word for the user along the graph's top: what a name being typed is for, or what went wrong.
    void PaintNotice() {
        std::wstring line;
        if (naming_) {
            wchar_t count[16];
            CountOf(naming_to_, count, 16);
            line = naming_rename_ ? std::wstring(L"A new name for ") + count : std::wstring(L"Save as ") + count;
            if (!naming_rename_ && plugin_.user_used(naming_to_) && naming_to_ != naming_from_) {
                line += L" - in place of \"" + plugin_.UserName(naming_to_) + L"\"";
            }
            line += L":  type the name, Return keeps it, Escape leaves it";
        } else if (notice_ticks_ > 0) {
            line = notice_;
        } else {
            return;
        }
        const RECT box = Box(kRightLeft + 1, kGraphTop + 1, kRightLeft + kRightWidth - 1, kGraphTop + 22);
        VFill(box, MenuPaperColour());
        face_ = V::UiCell;
        VWrite(line.c_str(), RECT{box.left + Px(8), box.top, box.right - Px(8), box.bottom}, AmberInkColour(), kLeft);
    }

    /// One row: the number in the list in the display's colour, a star when the window has changed the patch, the name;
    /// a line where the original's next hundred - its next kind of patch - begins.
    void PaintRow(int place, const RECT& box, bool chosen, bool under_mouse) {
        if (chosen || under_mouse) {
            VFill(box, chosen ? ChosenPaperColour() : UnderMousePaperColour());
        }
        if (chosen) {
            VFill(RECT{box.left, box.top, box.left + Px(3), box.bottom}, BlueInkColour());
        } else if (place > 0 && NumberOf(place) / 100 != NumberOf(place - 1) / 100) {
            VFill(RECT{box.left, box.top, box.right, box.top + 1}, EdgeColour());
        }
        wchar_t wide[128];
        CountOf(place, wide, 128);
        VWrite(wide, RECT{box.left + Px(4), box.top, box.left + Px(30), box.bottom}, BlueInkColour(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        if (plugin_.edited(place)) {
            VWrite(L"*", RECT{box.left + Px(32), box.top, box.left + Px(40), box.bottom}, AmberInkColour(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        const std::wstring name = plugin_.Name(place);
        const unsigned ink = name.empty() ? FaintInkColour() : chosen ? Colours().strong_text : InkColour();
        const RECT icon = StarBox(box);
        int right = icon.left;
        if (CanStar(place)) {
            const bool starred = state_.library.star[place];
            const bool pointed = under_mouse && hover_.spot == Spot::Star;
            VWrite(starred || pointed ? L"\u2605" : L"\u2606", icon, starred || pointed ? AmberInkColour() : DimInkColour(), kCentred);
            if (Wide) {
                const auto bits = state_.library.tags[place];
                const int priority[] = {PresetLibrary::Reverb, PresetLibrary::Rhythm, PresetLibrary::Chorus,
                                        PresetLibrary::Mod, PresetLibrary::Delay, PresetLibrary::Other};
                for (int tag : priority) {
                    if (state_.library.family != PresetLibrary::Any && tag != state_.library.family) continue;
                    if (!(bits & PresetLibrary::Mask(tag))) continue;
                    const RECT badge = {icon.left - Px(68), box.top + Px(4), icon.left - Px(2), box.bottom - Px(4)};
                    VFill(badge, chosen ? ListPaperColour() : MenuPaperColour());
                    face_ = V::UiSmall;
                    VWrite(PresetLibrary::types[tag], badge, chosen ? TempoInkColour() : FaintInkColour(), kCentred);
                    face_ = V::UiRow;
                    right = badge.left - Px(5);
                    break;
                }
            }
        }
        VWrite(name.empty() ? L"(empty)" : name.c_str(), RECT{box.left + Px(42), box.top, right - Px(4), box.bottom}, ink, kLeft);
    }

    /// A key of the strip or of the panel; `active`: lit.
    void DeckKey(RECT r, const wchar_t* label, bool active, bool hot) {
        const int inset = Wide ? Px(4) : 0;
        VFill(r, active ? TempoPaperColour() : hot ? UnderMousePaperColour() : ListPaperColour(), Wide ? 4.0f : 0.0f);
        VWrite(label, r, active ? TempoInkColour() : InkColour(), kCentred);
        if (active || hot) VFill({r.left + inset, r.bottom - Px(2), r.right - inset, r.bottom}, TempoInkColour(), Wide ? 1.0f : 0.0f);
    }
    // A sweep is one gesture of the host's parameter - no step of Undo (variant 3). If host recall, a program change,
    // the strip closed or a new gesture intervenes, never resume writing afterwards.
    double sweep_start_ = 0, sweep_seconds_ = 0, sweep_last_tick_ = 0;
    float sweep_from_ = 0, sweep_to_ = 1;
    int sweep_place_ = -1;
    unsigned sweep_revision_ = 0;
    bool running_ = false;
    // Morph's page: 0, 1 Capture A and B; 2 Use A/B; 3 Clear; 4..6 the switches; 7..9 0.5, 2 and 8 s; 10 the bar;
    // 11, 12 To A and To B; 13 Stop; 14..17 1, 2, 4 and 8 bars.
    static constexpr int kMorphKeys = 18;
    RECT MorphKey(int action) const {
        const int time = action < 10 ? action - 7 : action - 11, way = action == 11 ? 0 : action == 13 ? 1 : 2;
        if (Wide) {
            if (action < 2) return InStrip(action ? 604 : 16, 42, 131, 27);
            if (action < 4) return InStrip(action == 2 ? 16 : 83, 100, 64, 27);
            if (action < 7) return InStrip(300 + 97 * (action - 4), 100, 94, 27);
            if (action == 10) return InStrip(164, 42, 424, 31);
            if (action >= 11 && action <= 13) return InStrip(750 + 119 * way, 100, 116, 27);
            return InStrip(750 + 51 * time, 59, 48, 26);
        }
        if (action < 2) return InStrip(action ? 515 : 12, 69, 101, 25);
        if (action < 4) return InStrip(action == 2 ? 12 : 81, 111, 66, 22);
        if (action < 7) return InStrip(160 + 76 * (action - 4), 111, 73, 22);
        if (action == 10) return InStrip(126, 69, 376, 25);
        if (action >= 11 && action <= 13) return InStrip(402 + 72 * way, 111, 70, 22);
        return InStrip(64 + 79 * time, 135, 76, 22);
    }
    /// `cut`: the sweep stops because something else changed (a project recalled, an edit, another preset, the strip
    /// closed): its gesture ends without a last value.
    void StopSweep(bool cut = false) {
        if (!running_) return;
        running_ = false;
        EndMorphGesture(cut);
        plugin_.EndStep();
        Redraw();
    }
    bool morph_gesture_ = false;                    // a gesture of Morph's parameter is open (the bar or a sweep)
    void MorphGesture(float fraction) {
        plugin_.MorphInWindow(fraction, !morph_gesture_, false);
        morph_gesture_ = true;
    }
    void EndMorphGesture(bool cut = false) {
        if (!morph_gesture_) return;
        morph_gesture_ = false;
        plugin_.EndMorphInWindow(!cut);
    }
    void SweepTick() {
        if (!running_) return;
        if (plugin_.shown_place() != sweep_place_ || !Strip() || plugin_.EditRevision() != sweep_revision_) {
            StopSweep(true);
            return;
        }
        // The sweep ends on the tick nearest its end, not the first after it: within half a tick either way (the
        // window's timer ticks about every 40 ms; Windows makes that some 47).
        const double now = EditorSeconds();
        const double tick = WithinF(static_cast<float>(sweep_last_tick_ > 0 ? now - sweep_last_tick_ : kTimerMs / 1000.0), 0.01f, 0.1f);
        sweep_last_tick_ = now;
        const double into = now - sweep_start_;
        const bool last = sweep_seconds_ - into < 0.5 * tick;
        const double u = last ? 1.0 : into / sweep_seconds_;
        const float curve = static_cast<float>(u * u * (3 - 2 * u));
        MorphGesture(last ? sweep_to_ : sweep_from_ + curve * (sweep_to_ - sweep_from_));
        if (last) StopSweep();
        Look();
    }
    void SetMorphX(int x) {
        const RECT track = MorphKey(10);
        MorphGesture(static_cast<float>(x - track.left) / (track.right - track.left));
        Look();
    }
    void MorphAction(int action, int x) {
        const auto& m = plugin_.Morph();
        if (action < 10 || action >= 14) {
            plugin_.PinMorph(action);
            Redraw();
            return;
        }
        if (!m.Ready() || action == 13 || plugin_.ExpressionMorphShown()) return;     // Expression moves it
        if (action == 10) {
            drag_ = Drag::Morph;
            host_.CapturePointer();
            SetMorphX(x);
            return;
        }
        sweep_place_ = plugin_.shown_place();
        sweep_revision_ = plugin_.EditRevision();
        sweep_from_ = m.position;
        sweep_to_ = action == 11 ? 0.f : 1.f;
        if (sweep_from_ == sweep_to_) {
            MorphGesture(sweep_to_);
            EndMorphGesture();
            Look();
            return;
        }
        sweep_seconds_ = MorphSweepSeconds(m.duration);
        running_ = true;
        sweep_start_ = EditorSeconds();
        sweep_last_tick_ = 0;
        Redraw();
    }
    /// A sweep's length in seconds: 0.5, 2 or 8 - or bars at the tempo the notes play at now (the host's with Host
    /// sync, else the preset's), in the host's time signature when it gives one, else 4/4.
    double MorphSweepSeconds(unsigned duration) const {
        const int bars = MorphBars(duration);
        if (bars == 0) return duration == 0 ? .5 : duration == 2 ? 8.0 : 2.0;
        const double bpm = state_.seen.bpm > 0.f ? state_.seen.bpm : kTempoAtFirst;
        return bars * plugin_.bar_quarters() * 60.0 / bpm;
    }
    void PaintMorph() {
        const auto& m = plugin_.Morph();
        const wchar_t* labels[kMorphKeys] = {L"Capture A", L"Capture B", L"Use A/B", L"Clear", L"At start", L"Midpoint", L"At end",
                                             L"0.5 s", L"2 s", L"8 s", L"", L"\u2039   To A", L"To B   \u203a", L"Stop",
                                             L"1 bar", L"2 bars", L"4 bars", L"8 bars"};
        face_ = V::UiCell;
        for (int i = 0; i < kMorphKeys; ++i) {
            if (i == 10) continue;
            const bool duration = i < 14 ? i == 7 + static_cast<int>(m.duration) && m.duration < kMorphFirstBars
                                         : i == 11 + static_cast<int>(m.duration);
            const bool active = (i < 2 && m.pin[i].place >= 0) || (i == 4 + static_cast<int>(m.switches))
                || duration || (running_ && (i == 13 || i == 11 + static_cast<int>(sweep_to_)));
            const bool disabled = (i == 2 && !plugin_.HaveOther()) || (i == 3 && !m.Used()) || (i > 10 && i < 14 && !m.Ready())
                || (i == 13 && !running_) || (i > 10 && i < 13 && plugin_.ExpressionMorphShown());
            const RECT box = MorphKey(i);
            if (disabled) VWrite(labels[i], box, DimInkColour(), kCentred);
            else DeckKey(box, labels[i], active, hover_.spot == Spot::Morph && hover_.action == i);
        }
        // Under the bar: what each end is, and between them where Morph stands.
        face_ = V::UiSmall;
        for (int i = 0; i < 2; ++i) {
            const int place = m.pin[i].place;
            const int id = m.pin[i].scene;
            const std::wstring text = place < 0 ? L"Not captured" : !id ? plugin_.Label(place)
                : std::wstring(kShows[id - 1].title) + L"  /  " + (i ? kShows[id - 1].finish : kShows[id - 1].start);
            const RECT r = Wide ? InStrip(i ? 470 : 16, 74, i ? 265 : 266, 20) : InStrip(i ? 410 : 12, 95, 206, 15);
            VWrite(text.c_str(), r, FaintInkColour(), (i ? DT_RIGHT : DT_LEFT) | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        const RECT track = MorphKey(10);
        const int x = track.left + Whole((track.right - track.left) * m.position);
        const int cy = track.top + Px(Wide ? 14 : 12), half = Px(Wide ? 12 : 10);
        const unsigned ink = m.Ready() ? TempoInkColour() : DimInkColour();
        VFill({track.left, cy - Px(2), track.right, cy + Px(2)}, EdgeColour());
        if (m.Ready()) VFill({track.left, cy - Px(2), x, cy + Px(2)}, ink);
        for (int tick = 0; tick <= 20 && Wide; ++tick) {
            const int sx = track.left + (track.right - track.left) * tick / 20;
            VFill({sx, cy + Px(8), sx + Px(1), cy + Px(tick % 5 ? 11 : 15)}, BarInkColour());
        }
        if (m.Ready()) VFill({x - Px(4), cy - half, x + Px(4), cy + half}, ink);
        wchar_t text[48];
        if (plugin_.ExpressionMorphShown()) WideFormat(text, 48, L"%.1f%%  by Expression", 100. * m.position);
        else WideFormat(text, 48, L"%.1f%%", 100. * m.position);
        face_ = Wide ? V::UiName : V::UiCell;
        VWrite(m.Ready() ? text : L"\u2014", Wide ? InStrip(286, 74, 180, 20) : InStrip(222, 95, 184, 15), ink, kCentred);
        face_ = V::UiSmall;
        if (Wide) {
            VWrite(L"SWITCHES & ROUTING", InStrip(157, 100, 141, 27), FaintInkColour(), kLeft);
            VWrite(L"SWEEP TIME", InStrip(750, 42, 354, 15), FaintInkColour(), kLeft);
        } else {
            VWrite(L"SWEEP", InStrip(12, 135, 50, 22), FaintInkColour(), kLeft);
        }
    }

    // Randomize in the strip: 0 Subtle, 1 Musical, 2 Bold, 3 Lock all, 4 Unlock all, 5 Randomize, 6 Values..., then a lock for
    // each of the nine values in all taps, and one for each tap with all its values.
    static constexpr int kLockValues = 7, kLockTaps = kLockValues + 9, kVariationKeys = kLockTaps + ud::kBands;
    RECT VariationKey(int key) const {
        if (key >= kLockValues) {
            const bool taps = key >= kLockTaps;
            const int i = key - (taps ? kLockTaps : kLockValues), of = taps ? ud::kBands : 9;
            const int left = Wide ? 112 : 12, all = Wide ? 995 : 607, from = all * i / of;
            return InStrip(left + from, Wide ? (taps ? 103 : 73) : (taps ? 131 : 100), all * (i + 1) / of - from - 3, Wide ? 25 : 24);
        }
        if (key < 3) return Wide ? InStrip(16 + 82 * key, 42, 79, 26) : InStrip(12 + 67 * key, 69, 64, 24);
        if (key == 5) return Wide ? InStrip(948, 42, 156, 26) : InStrip(480, 69, 136, 24);
        const int i = key == 6 ? 2 : key - 3;
        return Wide ? InStrip(660 + 92 * i, 42, 89, 26) : InStrip(222 + 84 * i, 69, 81, 24);
    }
    /// The table behind Values...: ten rows of nine - the taps' numbers, then a value's name and its eight.
    static constexpr int kValueCells = 90;
    RECT ValueKey(int key) const {
        const int row = key / 9, col = key % 9;
        const int w = (kDeckWidth - 119) / 8;
        return Deck(col ? 107 + (col - 1) * w : 12, 45 + 22 * row, col ? w - 2 : 93, 20);
    }
    /// A value (0..8; -1 all) of a tap (0..7; -1 all) is locked, with what is linked to it. The strip and the table show and
    /// switch the same locks.
    bool Locked(int row, int col) const {
        for (int r = 0; r < 9; ++r) {
            if (row >= 0 && r != row) continue;
            const unsigned mask = col < 0 ? 255 : plugin_.Linked(r, col);
            if ((plugin_.locks[r] & mask) != mask) return false;
        }
        return true;
    }
    void ToggleLock(int row, int col) {
        if (row < 0 && col < 0) return;
        const bool all = Locked(row, col);
        for (int r = 0; r < 9; ++r) {
            if (row >= 0 && r != row) continue;
            const unsigned mask = col < 0 ? 255 : plugin_.Linked(r, col);
            if (all) plugin_.locks[r] &= ~mask;
            else plugin_.locks[r] |= mask;
        }
        Redraw();
    }
    void VariationClick(int key) {
        if (key < 3) plugin_.intensity = key;
        else if (key <= 4) {
            for (auto& mask : plugin_.locks) mask = key == 3 ? 255 : 0;
        } else if (key == 5) {
            plugin_.Randomize();
            Look();
        } else if (key == 6) {
            ShowPanel(!panel_open_);
        } else if (key < kLockTaps) {
            ToggleLock(key - kLockValues, -1);
        } else {
            ToggleLock(-1, key - kLockTaps);
        }
        Redraw();
    }
    static const wchar_t* VariationName(int row) {
        static const wchar_t* const names[9] = {L"Time", L"Tap %", L"Level", L"Pan", L"Feedback", L"Low cut", L"High cut", L"Speed", L"Depth"};
        return names[row];
    }
    void PaintVariation() {
        const wchar_t* keys[kLockValues] = {L"Subtle", L"Musical", L"Bold", L"Lock all", L"Unlock all", L"Randomize", L"Values\u2026"};
        const auto hot = [&](int key) { return hover_.spot == Spot::Variation && hover_.action == key; };
        face_ = V::UiCell;
        for (int key = 0; key < kLockValues; ++key) {
            DeckKey(VariationKey(key), keys[key], key == plugin_.intensity || key == 5 || (key == 6 && panel_open_), hot(key));
        }
        if (!Wide) face_ = V::UiSmall;              // "Feedback" in the ninth of a Compact row
        for (int row = 0; row < 9; ++row) DeckKey(VariationKey(kLockValues + row), VariationName(row), Locked(row, -1), hot(kLockValues + row));
        face_ = V::UiCell;
        for (int i = 0; i < ud::kBands; ++i) {
            wchar_t number[8];
            WideFormat(number, 8, L"%02d", i + 1);
            DeckKey(VariationKey(kLockTaps + i), number, Locked(-1, i), hot(kLockTaps + i));
        }
        if (Wide) {
            face_ = V::UiSmall;
            VWrite(L"LOCK VALUES", InStrip(16, 73, 92, 25), FaintInkColour(), kLeft);
            VWrite(L"LOCK TAPS", InStrip(16, 103, 92, 25), FaintInkColour(), kLeft);
        }
    }
    /// The panel: every value Randomize works on, each with its lock.
    void PaintPanel() {
        if (!panel_open_) {
            return;
        }
        const RECT panel = PanelBox();
        if (Wide) {
            graphics_.Shadow(panel, 2);
        }
        VFill(panel, MenuPaperColour());
        VFrame(panel, BarHeldInkColour());
        const bool held = drag_ == Drag::Panel || hover_.spot == Spot::PanelHead;
        face_ = V::UiName;
        VWrite(L"Randomize  /  Values", Deck(16, 6, 300, 26), held ? TempoInkColour() : InkColour(), kLeft);
        VWrite(L"\u00d7", PanelClose(), hover_.spot == Spot::PanelClose ? TempoInkColour() : InkColour(), kCentred);
        VFill(Deck(12, 37, kDeckWidth - 24, 1), EdgeColour());
        const auto hot = [&](int key) { return hover_.spot == Spot::Value && hover_.action == key; };
        face_ = V::UiSmall;
        VWrite(L"LOCKS", ValueKey(0), FaintInkColour(), kCentred);
        const auto& patch = state_.seen.patch;
        for (int i = 0; i < ud::kBands; ++i) {
            wchar_t number[8];
            WideFormat(number, 8, L"%02d", i + 1);
            DeckKey(ValueKey(1 + i), number, Locked(-1, i), hot(1 + i));
        }
        for (int row = 0; row < 9; ++row) {
            const int first = 9 * (row + 1);
            DeckKey(ValueKey(first), VariationName(row), Locked(row, -1), hot(first));
            const Field field = plugin_.VariationField(row);
            for (int i = 0; i < ud::kBands; ++i) {
                const int key = first + i + 1;
                const auto cell = ValueKey(key);
                const bool frozen = plugin_.Protected(row, i), locked = (plugin_.locks[row] & plugin_.Linked(row, i)) != 0;
                VFill(cell, locked ? TempoPaperColour() : hot(key) ? UnderMousePaperColour() : ListPaperColour());
                wchar_t number[32];
                ValueText(field, ValueOf(patch, i, field), number, 32);
                VWrite(number, cell, frozen ? DimInkColour() : locked ? TempoInkColour() : InkColour(), kCentred);
                if (locked) VFill({cell.left, cell.top, cell.left + Px(3), cell.bottom}, TempoInkColour());
            }
        }
        VWrite(L"Click a value, row or tap to lock. Dim values stay fixed. Mix and routing never change.", Deck(16, 268, kDeckWidth - 32, 27), FaintInkColour(), kLeft);
    }

    /// Patterns: the shape, its size and width, what it would lay out - each tap's time, note and pan -, Apply.
    void PaintPatterns() {
        const wchar_t* labels[kPatternKeys] = {L"Ping Pong", L"Stereo Spread", L"Rhythmic", L"Golden Ratio", L"Cluster", L"Reverse Spread",
                                               L"Short", L"Mid", L"Long", L"50%", L"75%", L"100%", L"Apply"};
        face_ = V::UiCell;
        for (int i = 0; i < kPatternKeys; ++i) {
            const bool selected = i == pattern_ || i == 6 + size_ || i == 9 + width_ || i == 12;
            DeckKey(PatternKey(i), labels[i], selected, hover_.spot == Spot::Pattern && hover_.action == i);
        }
        ud::Patch patch;
        Tempo tempo;
        PatternPreview(patch, tempo);
        if (Wide) {
            VFill(InStrip(590, 41, 407, 88), ListPaperColour());
            VFill(InStrip(598, 69, 391, 1), EdgeColour());
        }
        for (int i = 0; i < ud::kBands; ++i) {
            const auto& b = patch.band[i];
            wchar_t number[8], time[32], pan[32], line[80];
            WideFormat(number, 8, L"%d", i + 1);
            ValueText(Field::Time, b.time_ms, time, 32);
            ValueText(Field::Pan, b.pan, pan, 32);
            // The note, its Dot or Trip by the first letter: eight side by side.
            wchar_t note[16] = L"";
            if (tempo.time[i]) {
                WideFormat(note, 16, L"%ls", kNotes[tempo.time[i] - 1].name);
                if (wchar_t* kind = std::wcschr(note, L' ')) kind[2] = L'\0';
            }
            if (Wide) {
                const int x = 594 + 50 * i, y = 69 + Whole(b.pan * 1.6f);       // C on the line, left above it, right below
                VFill(InStrip(x + 25, 46, 1, 46), EdgeColour());
                face_ = V::UiSmall;
                DeckKey(InStrip(x + 15, y - 8, 21, 16), number, true, false);
                VWrite(time, InStrip(x, 93, 50, 17), InkColour(), kCentred);
                VWrite(note[0] ? note : pan, InStrip(x, 109, 50, 17), FaintInkColour(), kCentred);
            } else {
                const int x = 12 + 604 * i / 8, w = 604 * (i + 1) / 8 - 604 * i / 8;
                face_ = V::UiSmall;
                WideFormat(line, 80, L"%ls   %ls", number, time);
                VWrite(line, InStrip(x, 121, w, 18), InkColour(), kCentred);
                if (note[0]) WideFormat(line, 80, L"%ls  %ls", note, pan);
                else WideFormat(line, 80, L"%ls", pan);
                VWrite(line, InStrip(x, 139, w, 18), FaintInkColour(), kCentred);
            }
        }
        if (Wide) {
            face_ = V::UiSmall;
            VWrite(L"Replaces all 8 paths with parallel taps. Mix and controls stay intact.", InStrip(16, 104, 557, 22), FaintInkColour(), kLeft);
        }
    }

    RECT ShowKey(int i) const {
        return Wide ? InStrip(16 + 182 * (i % 6), 41 + 45 * (i / 6), 178, 42) : InStrip(12 + 152 * (i % 4), 69 + 30 * (i / 4), 148, 27);
    }
    void PaintShows() {
        const int current = plugin_.Scene(plugin_.shown_place());
        for (int i = 0; i < kShowCount; ++i) {
            const auto& s = kShows[i];
            const auto r = ShowKey(i);
            const bool selected = i + 1 == current;
            const bool hot = hover_.spot == Spot::Demo && hover_.action == i;
            VFill(r, selected ? TempoPaperColour() : hot ? UnderMousePaperColour() : ListPaperColour());
            if (selected || hot) VFill({r.left, r.top, r.left + Px(3), r.bottom}, TempoInkColour());
            wchar_t label[40];
            WideFormat(label, 40, L"%02d", i + 1);
            face_ = V::UiSmall;
            VWrite(label, {r.left + Px(Wide ? 9 : 6), r.top, r.left + Px(Wide ? 31 : 22), r.bottom}, TempoInkColour(), kLeft);
            if (Wide) {
                WideFormat(label, 40, L"%ls   /   %d", s.family, s.bpm);
                VWrite(label, {r.left + Px(34), r.top + Px(21), r.right - Px(4), r.bottom - Px(3)}, FaintInkColour(), kLeft);
                face_ = V::UiCell;
                VWrite(s.title, {r.left + Px(34), r.top + Px(3), r.right - Px(4), r.top + Px(22)}, InkColour(), kLeft);
            } else {
                WideFormat(label, 40, L"%d", s.bpm);
                VWrite(label, {r.right - Px(26), r.top, r.right - Px(5), r.bottom}, FaintInkColour(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                face_ = V::UiCell;
                VWrite(s.title, {r.left + Px(23), r.top, r.right - Px(27), r.bottom}, InkColour(), kLeft);
            }
        }
    }

    /// Expression in the strip's head: EXPRESSION, what it moves in this preset, its bar from the middle, its value.
    void PaintExpression() {
        const bool to_morph = plugin_.ExpressionMorphShown();
        const std::wstring name = to_morph ? std::wstring(L"Morph A \u2192 B") : plugin_.ExpressionName(plugin_.shown_place());
        const bool hot = hover_.spot == Spot::Expression || drag_ == Drag::Expression;
        VFill(ExpressionStrip(), hot ? UnderMousePaperColour() : ListPaperColour());
        face_ = V::UiSmall;
        VWrite(L"EXPRESSION", InStrip(Wide ? 24 : 20, 8, 78, 25), FaintInkColour(), kLeft);
        VWrite(name.empty() ? L"tag with EXP" : name.c_str(), InStrip(Wide ? 104 : 100, 8, Wide ? 98 : 94, 25),
               name.empty() ? FaintInkColour() : InkColour(), kLeft | DT_END_ELLIPSIS);
        const float position = plugin_.shown_expression();
        const RECT bar = ExpressionBar();
        const int cy = (bar.top + bar.bottom) / 2, mid = (bar.left + bar.right) / 2;
        const int x = bar.left + Whole((bar.right - bar.left) * position);
        const auto ink = name.empty() ? DimInkColour() : TempoInkColour();
        VFill({bar.left, cy - Px(2), bar.right, cy + Px(2)}, EdgeColour());
        VFill({x < mid ? x : mid, cy - Px(2), x < mid ? mid : x, cy + Px(2)}, ink);
        VFill({mid, cy - Px(5), mid + Px(1), cy + Px(5)}, BarHeldInkColour());
        VFill({x - Px(2), cy - Px(7), x + Px(2), cy + Px(7)}, ink);
        wchar_t value[16];
        WideFormat(value, 16, L"%d%%", Whole(100.0f * position));
        face_ = V::UiCell;
        VWrite(value, ExpressionValue(), ink, kCentred);
    }

    /// The arrow that opens the strip or closes it: two short lines, brighter under the mouse.
    void PaintArrow(const RECT& box, bool down, bool hot) {
        const int x = (box.left + box.right) / 2, y = (box.top + box.bottom) / 2, half = Px(6), rise = Px(down && !Wide ? 2 : 3);
        pen_ = VPen{hot ? TempoInkColour() : InkColour(), 1.6f * host_.Scale(), V::Solid};
        const int ends = down ? y - rise : y + rise, point = down ? y + rise : y - rise;
        VLine(x - half, ends, x, point);
        VLine(x, point, x + half, ends);
    }

    /// The strip under the layout (UI-03, UI-04): Expression, the six tabs and the page of the one that is open - or, while it
    /// is closed, the arrow that opens it.
    void PaintStrip() {
        if (!Strip()) {
            const bool hot = hover_.spot == Spot::StripArrow;
            VFill(StripArrow(), Between(ListPaperColour(), InkColour(), hot ? 0.3 : 0.16), Wide ? 3.0f : 0.0f);
            PaintArrow(StripArrow(), true, hot);
            return;
        }
        const RECT strip = StripBox();
        VFill(strip, MenuPaperColour());
        VFill({strip.left, strip.top, strip.right, strip.top + Px(1)}, BarHeldInkColour());
        PaintExpression();
        const wchar_t* const tabs[StripTabs] = {L"Macros", L"Patterns", L"Randomize", L"Morph", L"Demos", L"Routing"};
        for (int i = 0; i < StripTabs; ++i) {
            DeckKey(StripPage(i), tabs[i], Page() == i, hover_.spot == Spot::StripPage && hover_.action == i);
        }
        PaintArrow(StripClose(), false, hover_.spot == Spot::StripClose);
        switch (Page()) {
            case PatternsTab: PaintPatterns(); break;
            case RandomizeTab: PaintVariation(); break;
            case MorphTab: PaintMorph(); break;
            case DemosTab: PaintShows(); break;
            case RoutingTab: PaintRouting(); break;
            default: PaintMacros(); break;
        }
    }

    /// Macros: Auto map and Center beside the tabs, the eight cards in a row.
    void PaintMacros() {
        face_ = V::UiSmall;
        DeckKey(MacroAction(0), L"Auto map", false, hover_.spot == Spot::MapMacro && hover_.control < 0);
        DeckKey(MacroAction(1), L"Center", false, hover_.spot == Spot::CenterMacro);
        const ExpressionPlan plan = plugin_.expression_plan(plugin_.shown_place());
        for (int i = 0; i < kControls; ++i) {
            const auto& lane = plugin_.assignment(i);
            const bool vacant = lane.target == ud::ControlTarget::Off;
            const bool hot = hover_.control == i && !hover_.routed;
            const auto ink = vacant ? DimInkColour() : TempoInkColour();
            const RECT card = MacroCard(i);
            VFill(card, hot ? UnderMousePaperColour() : ListPaperColour());
            const int left = card.left + Px(kCardPad), right = card.right - Px(kCardPad), mid = (right + left) / 2, y = card.top;
            wchar_t text[48];
            WideFormat(text, 48, L"C%d", i + 1);
            face_ = V::UiSmall;
            VWrite(text, {left, y + Px(3), right, y + Px(24)}, ink, kLeft);
            if (vacant) {
                WideFormat(text, 48, L"%ls", MacroName(i, plugin_.shown_place(), SceneRole(plugin_.Scene(plugin_.shown_place()))));
            } else ControlSummary(i, text, 48);
            face_ = Wide ? V::UiName : V::UiSmall;
            VWrite(text, {card.left, y + Px(20), card.right, y + Px(42)}, InkColour(), kCentred);
            const float pos = vacant ? .5f : plugin_.shown_position(i);
            const int x = left + Whole((right - left) * pos), cy = y + Px(51);
            VFill({left, cy - Px(2), right, cy + Px(2)}, EdgeColour());
            const int anchor = IsMacro(lane) ? mid : left;
            if (!vacant) VFill({x < anchor ? x : anchor, cy - Px(2), x < anchor ? anchor : x, cy + Px(2)}, ink);
            VFill({mid, cy - Px(5), mid + Px(1), cy + Px(5)}, BarHeldInkColour());
            if (!vacant) VFill({x - Px(2), cy - Px(7), x + Px(2), cy + Px(7)}, ink);
            if (vacant) WideFormat(text, 48, L"+ Map");
            else if (IsMacro(lane)) WideFormat(text, 48, L"%.1f%%", 100.0 * pos);
            else if (Wide) ControlText(lane, pos, text, 48);
            else ControlValueText(lane, pos, text, 48);     // half as wide: the name is above it
            face_ = V::UiCell;
            VWrite(text, MacroNumber(i), vacant ? FaintInkColour() : ink, kCentred);
            // EXP, on every card of every preset: filled where Expression moves the macro, an outline to click where it does
            // not. While Expression moves Morph they do nothing: the same marks, dimmed (the author, 23.12.2026) - a click
            // still sets one or takes it back - until Morph is let go.
            const RECT tag = ExpressionTag(i);
            const bool over = hover_.spot == Spot::ExpressionTag && hover_.control == i;
            const bool set = plan.Moves(i), rests = plugin_.ExpressionMorphShown();
            const unsigned paper = ListPaperColour();
            const unsigned lit = rests ? Between(paper, TempoInkColour(), 0.32) : TempoInkColour();
            const unsigned plain = over ? DimInkColour() : FaintInkColour(), edge = over ? DimInkColour() : EdgeColour();
            face_ = V::UiSmall;
            if (set) {
                VFill(tag, lit);
                VWrite(L"EXP", tag, rests ? Between(paper, TempoInkColour(), 0.72) : paper, kCentred);
            } else {
                VFrame(tag, rests ? Between(paper, edge, 0.6) : edge);
                VWrite(L"EXP", tag, rests ? Between(paper, plain, 0.5) : plain, kCentred);
            }
        }
    }

    /// Where an assigned control puts its value, without the name: the way of TIME in per cent, else as the value's cell.
    static void ControlValueText(const ud::ControlSetting& setting, float position, wchar_t* text, int room) {
        const Field field = FieldOf(setting.target);
        const float value = ud::ControlValue(setting, position);
        if (field == Field::Time) {
            WideFormat(text, room, L"%.0f%%", static_cast<double>(value));
        } else {
            ValueText(field, value, text, room);
        }
    }

    /// Routing: the eight controls as cards - the number in its colour, what it is assigned to, the values at its two ends,
    /// and where it stands.
    void PaintRouting() {
        for (int control = 0; control < kControls; ++control) {
            const ud::ControlSetting& setting = plugin_.assignment(control);
            const bool assigned = setting.target != ud::ControlTarget::Off;
            const Field field = FieldOf(setting.target);
            const bool under = hover_.routed && hover_.control == control;
            face_ = V::UiSmall;
            VFill(MacroCard(control), under && hover_.spot == Spot::ControlName ? UnderMousePaperColour() : ListPaperColour());
            const RECT number = ControlPart(control, 0);
            VFill(number, Matrix ? (assigned ? TempoPaperColour() : MenuPaperColour()) : Mix(kHues[control], assigned ? 0.85 : 0.3));
            wchar_t text[48];
            WideFormat(text, 48, L"C%d", control + 1);
            VWrite(text, number, assigned ? Colours().chip_text : FaintInkColour(), kCentred);
            if (assigned) {
                ControlSummary(control, text, 48);
            } else {
                WideFormat(text, 48, L"\u2014");
            }
            face_ = Wide ? V::UiCell : V::UiSmall;
            VWrite(text, ControlPart(control, 1), assigned ? InkColour() : DimInkColour(), kCentred);
            face_ = V::UiSmall;
            if (assigned) {
                const RECT least = ControlPart(control, 2), most = ControlPart(control, 3);
                VWrite(L"\u2026", {least.right, least.top, most.left, least.bottom}, FaintInkColour(), kCentred);
                for (int end = 0; end < 2; ++end) {
                    const RECT cell = end == 0 ? least : most;
                    const float value = end == 0 ? setting.minimum : setting.maximum;
                    if (under && hover_.spot == (end == 0 ? Spot::ControlLeast : Spot::ControlMost) && !IsMacro(setting)) {
                        VFrame(cell, BarInkColour());
                    }
                    if (IsMacro(setting)) {         // a macro's whole way, not to be set
                        WideFormat(text, 48, end == 0 ? L"0" : L"100");
                    } else if (field == Field::Time) {
                        WideFormat(text, 48, L"%.0f%%", static_cast<double>(value));
                    } else {
                        ValueText(field, value, text, 48);
                    }
                    VWrite(text, cell, FaintInkColour(), kCentred);
                }
            }
            const RECT bar = ControlPart(control, 4);
            VFill(bar, ListPaperColour());
            const float position = plugin_.shown_position(control);
            const int reach = static_cast<int>(bar.left) + static_cast<int>(position * static_cast<float>(bar.right - bar.left) + 0.5f);
            const bool moving = drag_ == Drag::ControlBar && drag_control_ == control;
            VFill(RECT{bar.left, bar.top, reach, bar.bottom},
                 Matrix ? (moving ? ChosenPaperColour() : TempoPaperColour()) : Mix(kHues[control], moving ? 0.8 : 0.5));
            if (assigned && !IsMacro(setting)) {
                ControlValueText(setting, position, text, 48);
            } else {
                WideFormat(text, 48, L"%.0f%%", 100.0 * position);
            }
            VWrite(text, bar, InkColour(), kCentred);
            VFrame(bar, under && hover_.spot == Spot::ControlBar ? BarHeldInkColour() : EdgeColour());
        }
    }

    /// A line with the current pen bowed `bend` pixels off the straight way (lines into one stack).
    void VBentLine(double from_x, double from_y, double to_x, double to_y, double bend) {
        if (bend == 0) {
            VLine(from_x, from_y, to_x, to_y);
            return;
        }
        const auto path = VectorCanvas::BentPath(from_x, from_y, to_x, to_y, false, bend);
        graphics_.Curve(path.x0, path.y0, path.x1, path.y1, path.x2, path.y2, path.x3, path.y3, pen_.colour,
                        pen_.width / static_cast<float>(host_.Scale()), pen_.style);
    }
    /// A line with the current pen along a loop between touching circles (LinkLoop), or bowed as VBentLine.
    void VLinkLine(const GraphFrame& frame, const GraphNodes& nodes, int band, double from_x, double from_y, double bend) {
        VectorCanvas::Bent loop{};
        if (!LinkLoop(frame, nodes, band, loop)) {
            VBentLine(from_x, from_y, nodes.x[band], nodes.y[band], bend);
            return;
        }
        graphics_.Curve(loop.x0, loop.y0, loop.x1, loop.y1, loop.x2, loop.y2, loop.x3, loop.y3, pen_.colour,
                        pen_.width / static_cast<float>(host_.Scale()), pen_.style);
    }
    /// A line with the current pen, from and to whole pixels as GDI drew it.
    void VLine(double from_x, double from_y, double to_x, double to_y) {
        graphics_.Line(std::floor(from_x + 0.5), std::floor(from_y + 0.5), std::floor(to_x + 0.5), std::floor(to_y + 0.5),
                       pen_.colour, pen_.width, pen_.style);
    }

    /// A circle round a whole pixel, outlined with the current pen and filled with `fill` (none: kNoFill).
    void VCircle(double x, double y, int radius, unsigned fill = V::kNoFill) {
        graphics_.Circle(std::floor(x + 0.5), std::floor(y + 0.5), static_cast<float>(radius), fill, pen_.colour, pen_.width);
    }

    /// The band the graph says most about: the one held, the one under the mouse, or the one picked.
    int TalkedAbout() const {
        if (drag_ == Drag::Node || drag_ == Drag::Connect) {
            return drag_band_;
        }
        return under_node_ >= 0 ? under_node_ : state_.selected_band;
    }

    /// CONNECT as ChowMatrix draws its delays, stood upright: PAN across, how late an echo comes up.
    void PaintGraph() {
        const RECT box = GraphBox();
        VFill(box, ListPaperColour());
        const GraphFrame frame = FitGraph();
        const GraphNodes nodes = DrawnNodes(frame);
        graphics_.PushClip(box);
        face_ = V::UiSmall;
        const int left = static_cast<int>(frame.left + 0.5), right = static_cast<int>(frame.right + 0.5);
        const int top = static_cast<int>(frame.top + 0.5), bottom = static_cast<int>(frame.bottom + 0.5);
        // The scale of time: a line across at 1, 10 and 100 ms, 1 and 10 s, as far up as the graph reaches - one too
        // close to the one below it left out; IN's line at the bottom. The ends of PAN, L10 and r10, up the sides.
        {
            pen_ = VPen{EdgeColour(), static_cast<float>(1), V::Dotted};
            const double times[5] = {1.0, 10.0, 100.0, 1000.0, 10000.0};
            const wchar_t* const names[5] = {L"1 ms", L"10 ms", L"100 ms", L"1 s", L"10 s"};
            int below = bottom;
            for (int line = 0; line < 5 && times[line] <= frame.longest_ms; ++line) {
                const int y = static_cast<int>(frame.bottom - Rise(times[line], frame.longest_ms) * (frame.bottom - frame.top) + 0.5);
                if (below - y < Px(10)) {
                    continue;
                }
                VLine(left, y, right, y);
                VWrite(names[line], RECT{box.left + Px(2), y - Px(7), left - Px(14), y + Px(7)}, DimInkColour(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                below = y;
            }
            VLine(left, top, left, bottom);
            VLine(right, top, right, bottom);
        }
        {
            pen_ = VPen{BarInkColour(), static_cast<float>(1), V::Solid};
            VLine(left, bottom, right, bottom);
        }
        VWrite(L"L10", RECT{left - Px(18), top - Px(14), left + Px(18), top - Px(1)}, DimInkColour(), kCentred);
        VWrite(L"r10", RECT{right - Px(18), top - Px(14), right + Px(18), top - Px(1)}, DimInkColour(), kCentred);
        PaintBloomPlate(frame);
        // What each band listens to: a line from there; red and broken where the engine opens a ring.
        for (int band = 0; band < ud::kBands; ++band) {
            if (nodes.tray[band]) {
                continue;
            }
            const ud::BandParams& params = state_.seen.patch.band[band];
            const int parent = nodes.parent[band];
            const double from_x = parent >= 0 ? nodes.x[parent] : frame.in_x(), from_y = parent >= 0 ? nodes.y[parent] : frame.in_y();
            const int head = ud::GroupHead(state_.seen.patch, band);
            const double bend = LinkBend(nodes, band);
            if (nodes.opened[band]) {
                pen_ = VPen{kHues[3], static_cast<float>(1), V::Dashed};
                VLinkLine(frame, nodes, band, from_x, from_y, bend);
            } else if (!params.on) {
                pen_ = VPen{DimInkColour(), static_cast<float>(1), V::Dotted};
                VLinkLine(frame, nodes, band, from_x, from_y, bend);
            } else {
                pen_ = VPen{Mix(kHues[head], 0.55), static_cast<float>(Px(2)), V::Solid};
                VLinkLine(frame, nodes, band, from_x, from_y, bend);
            }
        }
        // The bands of a group: one delay line, read at each band's TAP - a dotted line from the head to each.
        for (int band = 0; band < ud::kBands; ++band) {
            const int head = ud::GroupHead(state_.seen.patch, band);
            if (head != band && !nodes.tray[band] && !nodes.tray[head]) {
                pen_ = VPen{kHues[head], static_cast<float>(1), V::Dotted};
                VLine(nodes.x[head], nodes.y[head], nodes.x[band], nodes.y[band]);
            }
        }
        // The bands: their colour as bright as their LEVEL; a ring as thick as FEEDBACK; the one picked ringed white.
        // Those off that nothing listens to wait in a row at the bottom.
        bool any_in_tray = false;
        for (int band = 0; band < ud::kBands; ++band) {
            any_in_tray = any_in_tray || nodes.tray[band];
        }
        if (any_in_tray) {
            VWrite(L"off:", RECT{box.left + Px(8), box.bottom - Px(22), box.left + Px(34), box.bottom - Px(4)}, DimInkColour(), kLeft);
        }
        PaintBloomMarks(nodes);
        face_ = V::UiNode;
        for (int pass : {0, 1}) {                   // the selected band last: it lies on top where circles touch
            for (int band = 0; band < ud::kBands; ++band) {
                if ((band == state_.selected_band) != (pass == 1) || !DrawnAlone(nodes, band)) {
                    continue;
                }
                const ud::BandParams& params = state_.seen.patch.band[band];
                const int head = ud::GroupHead(state_.seen.patch, band);
                const int count = StackCount(nodes, band);
                const int radius = static_cast<int>(Px(9) * graph::StackRadius(1.0, count) + 0.5);
                if (count > 1) {                    // a stack: the edge of a second circle behind
                    pen_ = VPen{DimInkColour(), 1.0f, V::Solid};
                    VCircle(nodes.x[band] + Px(3), nodes.y[band] - Px(3), radius, Colours().list_paper);
                }
                if (params.on) {
                    const double bright = 0.35 + 0.065 * params.level;
                    pen_ = VPen{kHues[band], 1.0f, V::Solid};
                    VCircle(nodes.x[band], nodes.y[band], radius, Mix(kHues[band], bright));
                    const double feedback = state_.seen.patch.band[head].feedback;
                    if (band == head && feedback > 0.0) {
                        pen_ = VPen{Mix(kHues[band], 0.75), static_cast<float>(1 + static_cast<int>(feedback * 0.3 * host_.Scale())), V::Solid};
                        VCircle(nodes.x[band], nodes.y[band], radius + Px(4));
                    }
                } else {
                    pen_ = VPen{DimInkColour(), static_cast<float>(1), V::Solid};
                    VCircle(nodes.x[band], nodes.y[band], radius);
                }
                if (band == state_.selected_band) {
                    pen_ = VPen{Colours().strong_text, static_cast<float>(Px(2) > 1 ? Px(2) : 1), V::Solid};
                    VCircle(nodes.x[band], nodes.y[band], radius + Px(2));
                }
                wchar_t number[24];
                StackLabel(nodes, band, number, 24);
                const int cx = static_cast<int>(nodes.x[band] + 0.5), cy = static_cast<int>(nodes.y[band] + 0.5);
                const bool dark = params.on && 0.35 + 0.065 * params.level > 0.6;
                face_ = count > 1 ? V::UiSmall : V::UiNode;
                VWrite(number, RECT{cx - radius, cy - radius, cx + radius + 1, cy + radius + 1}, dark ? Colours().chip_text : InkColour(), kCentred);
            }
        }
        // IN.
        const RECT in = InBox(frame);
        const bool dropping_on_in = drag_ == Drag::Connect && Inside(in, mouse_x_, mouse_y_);
        VFill(in, dropping_on_in ? ChosenPaperColour() : Colours().in_paper);
        VFrame(in, BarHeldInkColour());
        face_ = V::UiCell;
        VWrite(L"IN", in, InkColour(), kCentred);
        // A CONNECT being dragged: a broken line to the mouse.
        if (drag_ == Drag::Connect) {
            pen_ = VPen{Colours().strong_text, static_cast<float>(1), V::Dashed};
            VLine(nodes.x[drag_band_], nodes.y[drag_band_], mouse_x_, mouse_y_);
        }
        // At the top right, when it is worth saying: no sound runs through the plug-in (the window shows what the
        // pedal will play), or it runs at another rate than the pedal's.
        wchar_t status[64] = L"";
        if (!state_.running) {
            WideFormat(status, 64, L"no sound is running");
        } else if (state_.rate != 48000) {
            WideFormat(status, 64, L"at %.1f kHz (the pedal: 48)", state_.rate / 1000.0);
        }
        int line_right = static_cast<int>(box.right) - Px(8);
        if (status[0] != 0) {
            const SIZE extent = {graphics_.Measure(status, face_), 0};
            VWrite(status, RECT{line_right - static_cast<int>(extent.cx), box.top + Px(4), line_right, box.top + Px(20)}, FaintInkColour(),
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            line_right -= static_cast<int>(extent.cx) + Px(16);
        }
        // What the band talked about is, in a line at the top: what it listens to, how long after that it is heard
        // and how long after the input.
        const int band = TalkedAbout();
        if (band >= 0 && band < ud::kBands) {
            const ud::BandParams& params = state_.seen.patch.band[band];
            const int head = ud::GroupHead(state_.seen.patch, band), end = ud::GroupEnd(state_.seen.patch, head);
            wchar_t heard[16], arrival[16], tap[16], pan[16], feedback[16], level[16], from[24], group[24];
            ValueText(Field::Time, static_cast<float>(nodes.heard_ms[band]), heard, 16);
            ValueText(Field::Time, static_cast<float>(nodes.arrival_ms[band]), arrival, 16);
            ValueText(Field::Tap, params.tap, tap, 16);
            ValueText(Field::Pan, params.pan, pan, 16);
            ValueText(Field::Feedback, state_.seen.patch.band[head].feedback, feedback, 16);
            ValueText(Field::Level, params.level, level, 16);
            if (nodes.parent[band] >= 0) {
                WideFormat(from, 24, L"band %d", nodes.parent[band] + 1);
            } else {
                WideFormat(from, 24, L"%ls", nodes.opened[band] ? L"IN (a ring, opened)" : L"IN");
            }
            group[0] = 0;
            if (end > head) {
                WideFormat(group, 24, L"  group %d-%d", head + 1, end + 1);
            }
            wchar_t line[200];
            WideFormat(line, 200, L"Band %d%ls  from %ls  +%ls ms (TAP %ls%%) = %ls ms after IN  PAN %ls  FB %ls  LEVEL %ls%ls", band + 1,
                          params.on ? L"" : L" (off)", from, heard, tap, arrival, pan, feedback, level, group);
            VWrite(line, RECT{box.left + Px(8), box.top + Px(4), line_right, box.top + Px(20)}, InkColour(), kLeft);
        }
        graphics_.PopClip();
        VFrame(RECT{box.left - 1, box.top - 1, box.right + 1, box.bottom + 1}, EdgeColour());
    }

    /// The control that scales DELAY TIME of a band's group, or -1.
    int TimeControlOf(int band) const {
        const int head = ud::GroupHead(state_.seen.patch, band), end = ud::GroupEnd(state_.seen.patch, head);
        for (int control = 0; control < kControls; ++control) {
            const ud::ControlSetting& setting = plugin_.assignment(control);
            if (setting.target == ud::ControlTarget::Time && setting.band >= head + 1 && setting.band <= end + 1) {
                return control;
            }
        }
        return -1;
    }

    /// One value of the grid: amber where it is not the factory's, in a control's colour where a control has it, dim
    /// where the band shows its group's; a control's mark at its left edge.
    void PaintValue(const RECT& cell, int band, Field field, bool hovered, bool held) {
        if (held) {
            VFill(cell, ChosenPaperColour());
        }
        if (hovered) {
            VFrame(cell, BarInkColour());
        }
        const int owner = OfPatch(field) ? band : OwnerOf(state_.seen.patch, band, field);
        const int control = plugin_.ControlOf(state_.seen.patch, band, field);
        if (control >= 0) {
            VFill(RECT{cell.left + 1, cell.top + 2, cell.left + 1 + Px(3), cell.bottom - 2}, kHues[control]);
        }
        wchar_t text[32];
        CellText(state_.seen.patch, band, field, text, 32);
        const int note = OfPatch(field) ? 0 : NoteShownAt(band, field);
        if (note != 0) {                            // a note: its name, in the tempo's colour
            WideFormat(text, 32, L"%ls", kNotes[note - 1].name);
        }
        const bool factory = ValueOf(plugin_.Stored(state_.seen.place), band, field) == ValueOf(state_.seen.patch, band, field);
        const bool on = OfPatch(field) || state_.seen.patch.band[band].on;
        unsigned ink = on ? InkColour() : FaintInkColour();
        if (owner != band) {
            ink = DimInkColour();
        } else if (note != 0) {
            ink = TempoInkColour();
        } else if (control >= 0 && field != Field::Time) {
            ink = kHues[control];
        } else if (!factory) {
            ink = AmberInkColour();
        }
        VWrite(text, cell, ink, kCentred);
        if (field == Field::Time && owner == band) {
            const int timed = TimeControlOf(band);
            const float scale = state_.seen.time_scale[timed >= 0 ? plugin_.assignment(timed).band - 1 : band];
            if (timed >= 0) {
                const int width = static_cast<int>((cell.right - cell.left - Px(8)) * scale + 0.5f);
                VFill(RECT{cell.left + Px(4), cell.bottom - Px(3), cell.left + Px(4) + width, cell.bottom - Px(1)}, kHues[timed]);
            }
        }
    }

    /// The eight bands, as the original's panel sets them.
    // Also keep Modern usable on systems without Direct2D, using its real hit boxes, not the Wide table.

    void PaintGrid() {
        const RECT area = Box(kRightLeft, kGridTop, kRightLeft + kRightWidth, RowTop(kGridRows));
        VFill(area, ListPaperColour());
        const RECT picked = CellBox(0, state_.selected_band);
        // Expert Compact (the only layout with this grid): the selected band's column in a warm tint of the
        // buttons' amber, with an amber rule under its header and faint amber edges, so that it reads at a
        // glance; hovered cells keep their frame and held cells their own fill on top of it.
        const Palette& p = Colours();
        const RECT column{picked.left, area.top, picked.right, area.bottom};
        VFill(column, p.column_paper);
        VFill(RECT{column.left, column.top, column.left + 1, column.bottom}, p.column_edge);
        VFill(RECT{column.right - 1, column.top, column.right, column.bottom}, p.column_edge);
        const RECT header = HeaderCell(state_.selected_band);
        VFill(RECT{column.left, header.bottom - Px(2), column.right, header.bottom}, p.amber_ink);
        // The bands' buttons: lit while the band is on, as the original's EFFECT BAND 1-8.
        face_ = V::UiSmall;
        const unsigned mask = plugin_.solo();
        const unsigned gold = p.solo;
        if (mask) {
            VFill(SoloClearBox(), p.solo_clear_paper);
            VWrite(L"Clear solo", SoloClearBox(), gold, kCentred);
        } else {
            VWrite(L"BAND", Box(kRightLeft + 6, kGridTop, kRightLeft + kGridLabelWidth, kGridTop + kHeaderHeight), FaintInkColour(), kLeft);
        }
        face_ = V::UiName;
        for (int band = 0; band < ud::kBands; ++band) {
            RECT button = HeaderCell(band);
            RECT solo = SoloCell(band);
            button.right = solo.left;
            InflateRect(&button, -Px(3), -Px(3));
            solo.top = button.top;
            solo.bottom = button.bottom;
            solo.right -= Px(2);
            const bool active = (mask & (1u << band)) != 0;
            const bool over = hover_.spot == Spot::Solo && hover_.band == band && SoloAvailable(band);
            VFill(solo, active ? gold : over ? p.solo_hover : p.solo_idle);
            VWrite(L"S", solo, active ? p.solo_text : over ? gold : SoloAvailable(band) ? p.ink : p.dim_ink, kCentred);
            const bool on = state_.seen.patch.band[band].on;
            VFill(button, on ? p.amber_ink : p.band_off);
            if (band == state_.selected_band) {
                VFrame(button, p.strong_text);
            } else if (hover_.spot == Spot::Header && hover_.band == band) {
                VFrame(button, BarHeldInkColour());
            }
            wchar_t number[4];
            WideFormat(number, 4, L"%d", band + 1);
            VWrite(number, button, on ? p.chip_text : p.faint_ink, kCentred);
        }
        face_ = V::UiCell;
        for (int row = 0; row < kGridRows; ++row) {
            const Field field = kRows[row];
            RECT label = RowBox(row);
            label.left += Px(6);
            label.right = label.left + Px(kGridLabelWidth - 8);
            VWrite(NameOf(field), label, FaintInkColour(), kLeft);
            if (field == Field::Connect) {                  // the switches begin
                const RECT line = RowBox(row);
                VFill(RECT{line.left, line.top, line.right, line.top + 1}, EdgeColour());
            }
            for (int band = 0; band < ud::kBands; ++band) {
                const bool hovered = hover_.spot == Spot::Cell && hover_.band == band && hover_.field == field;
                const bool held = (drag_ == Drag::Value || drag_ == Drag::Choice) && drag_band_ == band && drag_field_ == field;
                PaintValue(CellBox(row, band), band, field, hovered, held);
            }
        }
        VFrame(RECT{area.left - 1, area.top - 1, area.right + 1, area.bottom + 1}, EdgeColour());
        PaintFooter();
    }

    void PaintFooter() {
        // The patch's own: EFFECT LEVEL, DIRECT LEVEL, DIRECT PAN, LEVEL.
        for (int index = 0; index < kWholeFieldCount; ++index) {
            const Field field = kWholeFields[index];
            RECT label = WholeLabel(index);
            label.right -= Px(6);
            if (!Wide) {
                VWrite(NameOf(field), label, FaintInkColour(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
            const RECT cell = WholeCell(index);
            VFill(cell, ListPaperColour());
            VFrame(cell, EdgeColour());
            const bool hovered = hover_.spot == Spot::Whole && hover_.field == field;
            const bool held = (drag_ == Drag::Value) && drag_field_ == field;
            PaintValue(cell, 0, field, hovered, held);
        }
        // The tempo the notes go by: the patch's own - to be moved -, or with Sync to host the host's (grey: not the
        // window's to move; when the host gives none, the patch's own still counts).
        RECT label = TempoLabel();
        label.right -= Px(6);
        if (!Wide) {
            VWrite(L"TEMPO", label, FaintInkColour(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        const RECT tempo = TempoCell();
        const bool synced = plugin_.sync_host();
        VFill(tempo, drag_ == Drag::Tempo ? ChosenPaperColour() : ListPaperColour());
        VFrame(tempo, !synced && hover_.spot == Spot::Tempo ? BarInkColour() : EdgeColour());
        wchar_t text[32];
        WideFormat(text, 32, L"%.1f", static_cast<double>(state_.seen.bpm));
        VWrite(text, tempo, synced ? (state_.seen.host_tempo ? FaintInkColour() : DimInkColour()) : TempoInkColour(), kCentred);
        const RECT sync = SyncButton();
        VFill(sync, synced ? TempoPaperColour() : (hover_.spot == Spot::Sync ? UnderMousePaperColour() : ListPaperColour()));
        VFrame(sync, synced ? TempoInkColour() : EdgeColour());
        VWrite(L"Sync to host", sync, synced ? TempoInkColour() : FaintInkColour(), kCentred);
    }

    /// The notes' list over the graph: "a number" first, then the 78 notes, each with what it comes to at the tempo of
    /// now - longer than the band can be, grey. The note the value is, marked; the one under the mouse, lit.
    void PaintNotes() {
        if (!notes_open_) {
            return;
        }
        const RECT box = NotesBox();
        if (Wide) {
            graphics_.Shadow(box, 2);
        }
        VFill(box, Colours().notes_paper);
        VFrame(box, BarHeldInkColour());
        const Field field = notes_field_;
        const int band = notes_band_;
        const int now = NoteOf(state_.seen.tempo, band, field);
        const double bpm = state_.seen.bpm;
        const float limit_ms = field == Field::Time ? Longest(band)
                             : (field == Field::Tap ? state_.seen.patch.band[ud::GroupHead(state_.seen.patch, band)].time_ms : 0.0f);
        wchar_t head[128];
        WideFormat(head, 128, L"%ls  band %d   -   tempo %.1f (%ls)   -   %ls at this tempo on the right", ShortNameOf(field), band + 1,
                      bpm, state_.seen.host_tempo ? L"host" : L"patch", field == Field::Speed ? L"one turn a note, Hz" : L"ms");
        face_ = V::UiCell;
        VWrite(head, RECT{box.left + Px(8), box.top, box.right - Px(8), box.top + Px(kNotesHead - 2)}, FaintInkColour(), kLeft);
        VFill(RECT{box.left + 1, box.top + Px(kNotesHead - 2), box.right - 1, box.top + Px(kNotesHead - 1)}, EdgeColour());
        face_ = V::UiSmall;
        for (int index = 0; index <= kNoteCount; ++index) {
            const RECT entry = NoteEntry(index);
            const bool chosen = index == now;
            if (chosen) {
                VFill(entry, TempoPaperColour());
                VFill(RECT{entry.left, entry.top, entry.left + Px(2), entry.bottom}, TempoInkColour());
            } else if (hover_.spot == Spot::Note && hover_.note == index) {
                VFill(entry, UnderMousePaperColour());
            }
            wchar_t name[32], amount[32];
            bool too_long = false;
            if (index == 0) {
                WideFormat(name, 32, L"%ls", field == Field::Time ? L"time ms" : (field == Field::Tap ? L"TAP %" : L"SPEED"));
                ValueText(field, ValueOf(state_.seen.patch, band, field), amount, 32, band);
            } else {                                // TIME: a note too long halved, as it plays, and marked (3.5)
                const NoteWords words = WordsOfNote(field, index, bpm, limit_ms);
                WideFormat(name, 32, L"%ls", words.name);
                WideFormat(amount, 32, L"%ls", words.amount);
                too_long = words.too_long;
            }
            const unsigned ink = too_long ? DimInkColour() : (chosen ? TempoInkColour() : InkColour());
            VWrite(name, RECT{entry.left + Px(6), entry.top, entry.right - Px(40), entry.bottom}, ink, kLeft);
            VWrite(amount, RECT{entry.right - Px(46), entry.top, entry.right - Px(4), entry.bottom}, too_long ? DimInkColour() : FaintInkColour(),
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    void PaintMotionRow(int index, const RECT& row) {
        const bool enabled = plugin_.flow().Enabled();
        const bool active = enabled && (menu_.under == index || menu_.drag_row == index);
        const auto which = SettingAt(index);
        const int value = plugin_.motion().Value(which);
        const RECT track = MotionTrack(index);
        const int centre = (track.left + track.right) / 2, y = (track.top + track.bottom) / 2;
        const int thumb = MotionX(index, value);
        const Palette& p = Colours();
        const unsigned tint = enabled ? p.wide_menu_mark : p.wide_menu_mark_off;
        const unsigned label = enabled ? p.wide_menu_text : p.wide_menu_text_off;
        if (active) {
            VFill(row, p.wide_menu_motion_hover, 4);
        }
        wchar_t number[24];
        if (which == MotionSetting::Speed) {
            WideFormat(number, 24, L"%.2f\u00d7", value / 100.0);
        } else {
            WideFormat(number, 24, L"%d%%", value);
        }
        const RECT caption = {track.left, row.top + Px(3), track.right, row.top + Px(25)};
        VText(menu_.items[index].text, caption, label, V::UiCell);
        VText(number, caption, tint, V::UiName, V::Right);
        VFill({track.left, y - Px(2), track.right, y + Px(2)}, p.wide_menu_track, 2);
        VFill({track.left, y - Px(2), thumb, y + Px(2)}, enabled ? p.wide_menu_fill : p.wide_menu_fill_off, 2);
        VFill({centre, y - Px(5), centre + Px(1), y + Px(5)}, p.wide_menu_centre);
        graphics_.Disc(thumb + 0.5, y + 0.5, active ? 7.0f : 6.0f, tint);
    }

    /// The menu that is open, on top of everything.
    void PaintMenu() {
        if (!menu_.open) {
            return;
        }
        const bool modern = MotionMenu() || EditMenu();
        const Palette& p = Colours();
        graphics_.Shadow(menu_.box, kPopupRadius);
        VFill(menu_.box, modern ? p.wide_menu_paper : p.menu_paper, kPopupRadius);
        VFrame(menu_.box, modern ? p.wide_menu_edge : p.bar_held_ink, kPopupRadius);
        for (int index = 0; index < menu_.count; ++index) {
            const Item& item = menu_.items[index];
            const RECT row = MenuRow(index);
            if (item.rule) {
                const int y = row.top - (Px(kMenuRuleGap) + 1) / 2;
                VFill({menu_.box.left + Px(modern ? 14 : 8), y, menu_.box.right - Px(modern ? 14 : 8), y + 1},
                      modern ? p.wide_menu_rule : p.edge);
            }
            if (MotionRow(index)) {
                PaintMotionRow(index, row);
                continue;
            }
            if (item.caption) {
                VText(item.text, {row.left + Px(modern ? 13 : 7), row.top + Px(2), row.right - Px(6), row.bottom},
                      modern ? p.wide_menu_text_off : p.faint_ink, V::UiSmall);
                continue;
            }
            const bool flow = item.action == Action::ToggleFlow;
            const bool check = item.action == Action::ToggleTooltips || flow || item.action == Action::Triplet ||
                               item.action == Action::ExpressionMorph || item.action == Action::ModWheel ||
                               (item.action == Action::Lock && item.value != 0 && item.value != MixHold::Pair);
            const bool marked = flow ? plugin_.flow().Enabled() : item.checked;
            const float row_radius = Wide ? 4.0f : 0.0f;
            if (index == menu_.under && item.enabled) {
                VFill(row, modern ? p.wide_menu_hover : p.chosen_paper, row_radius);
            } else if (modern && !check && marked) {
                VFill(row, p.wide_menu_marked, row_radius);
            }
            const int indent = Px(modern ? 32 : 20);
            if (marked) {
                VText(check ? L"\u2713" : L"\u25CF", {row.left + Px(modern ? 10 : 4), row.top, row.left + indent - Px(2), row.bottom},
                      !item.enabled ? DimInkColour() : modern ? p.wide_menu_mark : p.amber_ink, V::UiCell, V::Centre);
            }
            const auto ink = modern ? (marked && !check ? p.wide_menu_mark : p.wide_menu_text) : p.ink;
            VText(item.text, {row.left + indent, row.top, row.right - Px(6), row.bottom}, item.enabled ? ink : DimInkColour(), V::UiCell);
        }
    }

    // ---- input, for the platform ------------------------------------------------------------------------------------------

    void PointerDown(int x, int y, bool twice, bool shift, bool control) override {
        MouseDown(x, y, twice, shift, control);
        CommitAction();
    }
    void PointerMoved(int x, int y, bool shift) override { MouseMoved(x, y, shift); }
    void PointerUp(int x, int y) override {
        MouseUp(x, y);
        CommitAction();
    }
    void PointerRight(int x, int y) override { RightButton(x, y); }
    void PointerLost() override {
        if (drag_ != Drag::None) {
            DragLost();
            CommitAction();
        }
    }
    void PointerLeft() override {
        HideTip();
        bloom_want_ = false;                        // an open group closes
        bloom_candidate_ = 0;
        menu_.under = -1;
        watching_mouse_ = false;
        under_mouse_ = -1;
        under_node_ = -1;
        hover_ = Hit{};
        Redraw();
    }
    bool WantsTyping() const override { return Numeric(); }
    void FocusLost() override {
        if (Numeric()) CancelNumber();
        if (searching_) SearchFocus(false);
    }

    /// The pointer's shape over (x, y); Default where the platform's own arrow will do.
    Cursor CursorAt(int x, int y) override {
        if (about_open_) {
            return OverSupport(x, y) ? Cursor::Hand : Cursor::Arrow;
        }
        if (Numeric() || (list_open_ && !menu_.open)) {
            return Inside(Numeric() ? input_box_ : FilterBox(Search), x, y) ? Cursor::Text : Cursor::Arrow;
        }
        if (menu_.open && MotionMenu()) {
            if (drag_ == Drag::Motion || (Inside(menu_.box, x, y) && MotionRow(MenuItemAt(y)))) {
                return plugin_.flow().Enabled() ? Cursor::Arrow : Cursor::Forbidden;
            }
        }
        if (!menu_.open && drag_ == Drag::None) {
            const Hit hit = HitAt(x, y);
            if (HasNumber(hit) || hit.spot == Spot::Header) {
                return hit.spot == Spot::Header ? Cursor::Hand : Cursor::Arrow;
            }
            if (hit.spot == Spot::About) {
                return Cursor::Hand;
            }
            if (hit.spot == Spot::Toolbar) {
                return ToolEnabled(hit.action) ? Cursor::Hand : Cursor::Arrow;
            }
            if (hit.spot == Spot::ClearSolo || hit.spot == Spot::Solo) {
                return hit.spot == Spot::ClearSolo || SoloAvailable(hit.band) ? Cursor::Hand : Cursor::Forbidden;
            }
        }
        if (Wide && !menu_.open && drag_ != Drag::Grip) {
            const Hit hit = HitAt(x, y);
            if (Vintage && hit.spot == Spot::TapTempo && plugin_.sync_host()) {
                return Cursor::Forbidden;
            }
            if (SingleTap && (hit.spot == Spot::Pick || hit.spot == Spot::Page || hit.spot == Spot::Wire || hit.spot == Spot::Fit
                           || hit.spot == Spot::Active || hit.spot == Spot::TapTempo
                           || (wiring_ && (hit.spot == Spot::Node || hit.spot == Spot::In)))) {
                return Cursor::Hand;
            }
            if (hit.spot == Spot::Node || hit.spot == Spot::ViewButton || (hit.spot == Spot::Cell && IsChoice(hit.field))) {
                return hit.spot == Spot::Node ? Cursor::Move : Cursor::Hand;
            }
        }
        if (drag_ == Drag::Grip || Inside(GripBox(), x, y)) {
            return Cursor::ResizeDiagonal;
        }
        if (drag_ == Drag::Panel || (!menu_.open && drag_ == Drag::None && HitAt(x, y).spot == Spot::PanelHead)) {
            return Cursor::Move;
        }
        return Cursor::Default;
    }

    /// A key the window itself received (where a host gave it the keyboard): `code` is one of the kKey codes or 0,
    /// `letter` the key's letter or digit (upper case) or 0.
    bool WindowKey(int code, wchar_t letter, HeldKeys held) override {
        if (held.control && !held.alt && letter && TextShortcut(letter)) return true;
        if (Typing()) {
            if (!keys_by_host_ && code) {
                keys_by_window_ = true;
                EditKey(code, 0, held.shift);
            }
            return true;
        }
        if (letter == L'Z' && held.control && !held.alt && HistoryKey(held.shift)) return true;
        // Only where a host has put the keyboard's focus on this window by itself.
        if ((code == kKeyEscape && Dismiss()) || (code == kKeyReturn && CloseList())) {
            return true;
        }
        const bool moves = code == kKeyUp || code == kKeyDown || code == kKeyPageUp || code == kKeyPageDown
                        || code == kKeyHome || code == kKeyEnd;
        return Key(moves ? code : 0);
    }
    bool WindowChar(wchar_t letter) override {
        if (!Typing()) {
            return false;
        }
        if (!keys_by_host_ && letter >= 32) {
            keys_by_window_ = true;
            EditKey(0, letter);
        }
        return true;
    }

    unsigned edit_revision_ = 0;
    int page_ = 0;                                  // Modern detail tab or Vintage Play/Edit
    double last_beat_ = 0.0;
    double clock_time_ = 0, beat_fraction_ = 0;
    double turns_[ud::kBands] = {};
    unsigned timing_serial_ = 0;
    int tempo_light_ = 0;
    bool wiring_ = false, fit_short_ = false, wired_click_ = false;
    bool about_open_ = false, about_closed_click_ = false;    // the About card; its closing click was the first of two
    VectorCanvas& graphics_;                        // the platform's canvas, shared by all layouts
    struct VPen {                                   // the pen VLine and VCircle draw with, as a DC's selected pen
        unsigned colour = Rgb(255, 255, 255);
        float width = 1;
        VectorCanvas::LineStyle style = VectorCanvas::Solid;
    };
    VPen pen_{};
    VectorCanvas::Face face_ = VectorCanvas::UiRow;   // the face VWrite sets text in, as a DC's selected font
    RECT input_box_{};

    // The patch and its list.
    bool searching_ = false, browser_error_ = false;
    TextCaret query_at_;                            // the search text's caret and selection
    bool list_open_ = false;                        // dropped down under the name
    int top_row_ = 0;                               // the place in the list's first row
    int under_mouse_ = -1;                          // the place in the list the mouse is over, -1: none
    bool watching_mouse_ = false;
    int held_at_ = 0;                               // the scroll bar's handle is held by this point of it, from its top
    int wheel_kept_ = 0;                            // what the wheel has turned short of a whole row ...
    int value_wheel_kept_ = 0;                      // ... and short of a notch, over anything else
    bool panel_open_ = false;                       // the panel: the table of all values behind Values...
    int panel_x_ = 0, panel_y_ = 0;                 // how far the panel has been dragged from its place, at 100 % ...
    int panel_from_x_ = 0, panel_from_y_ = 0;       // ... and where it was when its head was taken
    int pattern_ = 0, size_ = 1, width_ = 2;
    bool notes_open_ = false;                       // the notes' list, over the graph ...
    int notes_band_ = 0;                            // ... for this band ...
    Field notes_field_ = Field::Time;               // ... and this of its values
    int drag_start_note_ = 0;                       // a note dragged: where it began
    bool picking_ = false;                          // Save as: the list waits for a user slot to be clicked ...
    int pick_from_ = 0;                             // ... for the patch at this place
    bool naming_ = false;                           // a name is typed in the patch's box ...
    int naming_to_ = 0, naming_from_ = 0;           // ... for this slot, of the patch at this place ...
    bool naming_rename_ = false;                    // ... only to rename it
    UserSlot naming_base_, pick_sound_, pick_source_base_;
    std::wstring name_text_;                        // what is typed so far ...
    TextCaret name_at_;                             // ... the caret and the selection in it
    TypedLayout name_layout_, query_layout_, number_layout_;
    bool keys_by_host_ = false, keys_by_window_ = false;   // which way the keys come (IPlugView::onKeyDown, or Windows)
    std::wstring notice_;                           // a word for the user, along the graph's top ...
    int notice_ticks_ = 0;                          // ... for so many ticks yet ...
    bool notice_from_bank_ = false;                 // ... and whether it says the bank could not be written

    // The patch: the grid, the graph, the controls.
    int under_node_ = -1;                           // the band whose circle the mouse is over
    std::uint64_t tip_at_ = 0;
    mutable wchar_t tempo_tip_[160] = {};          // the tip over TEMPO while Expression is its factor (3.6)
    bool tip_visible_ = false;
    Hit hover_;                                     // what else it is over
    Drag drag_ = Drag::None;                        // what the held mouse does ...
    int drag_x_ = 0, drag_y_ = 0;                   // ... from where ...
    bool drag_moved_ = false;                       // ... and whether it has moved far enough to be a drag
    int drag_band_ = 0;
    Field drag_field_ = Field::On;
    bool drag_routed_ = false;                      // ... by its card of Routing
    int drag_control_ = -1;
    bool drag_least_ = false;                       // a control's lower end, not its upper one
    float drag_start_value_ = 0.0f, drag_last_value_ = 0.0f, drag_last_pan_ = 0.0f;
    double drag_offset_x_ = 0.0, drag_offset_y_ = 0.0;   // a band in the graph: where it is against where the mouse took it
    bool drag_moved_across_ = false, drag_moved_up_ = false;
    bool stack_cycle_ = false;                      // this click on a stack brings its next tap on top when let go
    int stack_cycled_from_ = -1;                    // the tap the last such click took off the top
    unsigned bloom_group_ = 0;                      // the hovered group that opens, a bit a tap ...
    unsigned bloom_candidate_ = 0;                  // ... the one the mouse rests on ...
    std::uint64_t bloom_candidate_since_ = 0;       // ... since when ...
    std::uint64_t bloom_stepped_at_ = 0;            // ... the timer's last step ...
    bool bloom_want_ = false;                       // ... whether it is to be open ...
    double bloom_open_ = 0.0;                       // ... and how far open it is, 0..1
    int last_drag_x_ = 0, last_drag_y_ = 0, travel_fifths_ = 0;
    bool fine_time_ = false;
    Hit pressed_number_{};
    bool over_number_ = false;
    bool time_gesture_open_ = false, pan_gesture_open_ = false;
    bool gesture_open_ = false;                     // the drag has told the host "begin"
    GraphFrame held_frame_;                         // the graph's scale while a band is dragged
    int mouse_x_ = 0, mouse_y_ = 0;
    Hit numeric_menu_;
    Menu menu_;
};

}  // namespace expert

// ---- the VST3 view and its window's lifetime (Win32 or X11), independent of the active editor ----------------------------

class View final : private EditorHost {
  public:
    explicit View(Plugin& plugin) : plugin_(plugin), compact_(*this, canvas_, plugin, state_), wide_(*this, canvas_, plugin, state_),
                                    matrix_(*this, canvas_, plugin, state_), modern_(*this, canvas_, plugin, state_),
                                    vintage_(*this, canvas_, plugin, state_) {
        view_ = Face{&kViewTable, this};
        scaling_ = Face{&kScalingTable, this};
        plugin_.Keep();
#if defined(_WIN32)
        base_scale_ = ScaleOf(nullptr);
#elif defined(__APPLE__)
        base_scale_ = 1.0f;                         // points: the screen's pixels are the canvas's density, not the layout's
#else
        timer_ = Face{&kTimerTable, this};
        events_ = Face{&kEventTable, this};
        base_scale_ = 1.0f;                         // the screen's, read from the X server when the window opens
#endif
        surface_ = Surface(plugin_.mode());
        zoom_ = plugin_.view_zoom(plugin_.mode());
        TakeStrip();
        scale_ = base_scale_ * zoom_;
        objects_alive.fetch_add(1, std::memory_order_relaxed);
    }
    ~View() {
        Close();
        if (frame_ != nullptr) {
            frame_->lpVtbl->release(frame_);
        }
        plugin_.Drop();
        objects_alive.fetch_sub(1, std::memory_order_relaxed);
    }

    Steinberg_IPlugView* AsPlugView() { return reinterpret_cast<Steinberg_IPlugView*>(&view_); }

    // ---- FUnknown ---------------------------------------------------------------------------------------------------------
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        View& view = Of<View>(face);
        if (object == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        Face* found = nullptr;
        if (SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IPlugView_iid)) {
            found = &view.view_;
        } else if (SameId(iid, Steinberg_IPlugViewContentScaleSupport_iid)) {
            found = &view.scaling_;
        }
        *object = found;
        if (found == nullptr) {
            return Steinberg_kNoInterface;
        }
        view.references_.fetch_add(1, std::memory_order_relaxed);
        return Steinberg_kResultOk;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE AddRef(void* face) {
        return Of<View>(face).references_.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Release(void* face) {
        View& view = Of<View>(face);
        const std::uint32_t left = view.references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (left == 0) {
            delete &view;
        }
        return left;
    }

    // ---- IPlugView --------------------------------------------------------------------------------------------------------
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE IsPlatformTypeSupported(void*, Steinberg_FIDString type) {
#if defined(_WIN32)
        const char* ours = Steinberg_kPlatformTypeHWND;
#elif defined(__APPLE__)
        const char* ours = Steinberg_kPlatformTypeNSView;
#else
        const char* ours = Steinberg_kPlatformTypeX11EmbedWindowID;
#endif
        return type != nullptr && std::strcmp(type, ours) == 0 ? Steinberg_kResultTrue : Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Attached(void* face, void* parent, Steinberg_FIDString type) {
        View& view = Of<View>(face);
        if (parent == nullptr || IsPlatformTypeSupported(face, type) != Steinberg_kResultTrue || view.open_) {
            return Steinberg_kResultFalse;
        }
#if defined(_WIN32)
        return view.Open(static_cast<HWND>(parent)) ? Steinberg_kResultOk : Steinberg_kResultFalse;
#elif defined(__APPLE__)
        return view.Open(static_cast<mac::id>(parent)) ? Steinberg_kResultOk : Steinberg_kResultFalse;
#else
        return view.Open(static_cast<x11::Window>(reinterpret_cast<std::uintptr_t>(parent))) ? Steinberg_kResultOk : Steinberg_kResultFalse;
#endif
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Removed(void* face) {
        Of<View>(face).Close();
        return Steinberg_kResultOk;
    }
    /// The wheel, when the host has it and passes it on: `distance` in notches, away from the user counted up.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE OnWheel(void* face, float distance) {
        View& view = Of<View>(face);
#if defined(_WIN32)
        POINT mouse;
        if (view.window_ == nullptr || !GetCursorPos(&mouse) || !ScreenToClient(view.window_, &mouse)) {
            return Steinberg_kResultFalse;
        }
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
#else
        if (!view.Shown()) {
            return Steinberg_kResultFalse;
        }
        const POINT mouse = view.PointerAt();
        const bool shift = view.Held().shift;
#endif
        return view.surface_->Wheel(mouse.x, mouse.y, static_cast<int>(distance * WHEEL_DELTA), shift) ? Steinberg_kResultTrue : Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE OnKeyDown(void* face, Steinberg_char16 key, Steinberg_int16 code, Steinberg_int16 modifiers) {
        const bool used = Of<View>(face).surface_->KeyDown(static_cast<wchar_t>(key), code, modifiers);
        return used ? Steinberg_kResultTrue : Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE OnKeyUp(void* face, Steinberg_char16, Steinberg_int16 code, Steinberg_int16 modifiers) {
        return Of<View>(face).surface_->KeyUp(code, modifiers) ? Steinberg_kResultTrue : Steinberg_kResultFalse;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetSize(void* face, Steinberg_ViewRect* size) {
        View& view = Of<View>(face);
        if (size == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        *size = view.Size();
        view.told_width_ = size->right;
        view.told_height_ = size->bottom;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE OnSize(void* face, Steinberg_ViewRect* size) {
        View& view = Of<View>(face);
        if (size == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        // The host's size - after checkSizeConstraint() one of the window's own - says the zoom.
        const int width = size->right - size->left, height = size->bottom - size->top;
        view.ApplyZoom(view.ZoomFor(width, height, view.zoom_));
        view.ResizeWindow(width, height);
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE OnFocus(void*, Steinberg_TBool) { return Steinberg_kResultOk; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetFrame(void* face, Steinberg_IPlugFrame* frame) {
        View& view = Of<View>(face);
        if (frame != nullptr) {
            frame->lpVtbl->addRef(frame);
        }
        if (view.frame_ != nullptr) {
            view.frame_->lpVtbl->release(view.frame_);
        }
        view.frame_ = frame;
        return Steinberg_kResultOk;
    }
    /// The window can be made larger and smaller - all of it at once, in its own proportions: by the host's frame, by
    /// the grip in its corner, by the grip's menu.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE CanResize(void*) { return Steinberg_kResultTrue; }
    /// A size the host would give is turned into the nearest of the window's own, wherever the host puts it.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE CheckSizeConstraint(void* face, Steinberg_ViewRect* rect) {
        if (rect == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        const View& view = Of<View>(face);
        const Steinberg_ViewRect size = view.SizeAt(view.ZoomFor(rect->right - rect->left, rect->bottom - rect->top, view.zoom_));
        rect->right = rect->left + size.right;
        rect->bottom = rect->top + size.bottom;
        return Steinberg_kResultTrue;
    }

    // ---- IPlugViewContentScaleSupport -----------------------------------------------------------------------------------
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetContentScaleFactor(void* face, Steinberg_IPlugViewContentScaleSupport_ScaleFactor factor) {
        View& view = Of<View>(face);
#if defined(__APPLE__)
        (void)view;
        return Steinberg_kResultFalse;              // macOS sizes are points; AppKit gives the screen's pixels by itself
#endif
        if (!(factor >= 0.25f && factor <= 8.0f)) {
            return Steinberg_kResultFalse;
        }
        view.scale_named_ = true;
        view.Rescale(factor);
        return Steinberg_kResultOk;
    }

    static const Steinberg_IPlugViewVtbl kViewTable;
    static const Steinberg_IPlugViewContentScaleSupportVtbl kScalingTable;

  private:
    Steinberg_ViewRect Size() const { return SizeAt(zoom_); }
    Steinberg_ViewRect SizeAt(float zoom) const override {
        return surface_->Layout().SizeAt(base_scale_ * zoom);
    }
    float ZoomFor(int width, int height, float from) const override {
        return surface_->Layout().ZoomFor(width, height, base_scale_, from);
    }

    // ---- opening and closing ---------------------------------------------------------------------------------------------
#if defined(_WIN32)
    bool Open(HWND parent) {
        if (!scale_named_) {
            base_scale_ = ScaleOf(parent);
        }
        surface_ = Surface(plugin_.mode());
        zoom_ = plugin_.view_zoom(plugin_.mode());
        TakeStrip();
        scale_ = base_scale_ * zoom_;
        wchar_t name[64];
        ClassName(name);
        if (windows_open == 0) {
            WNDCLASSEXW kind = {};
            kind.cbSize = sizeof(kind);
            kind.lpfnWndProc = &View::Messages;
            kind.hInstance = module_handle;
            kind.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            kind.lpszClassName = name;
            kind.style = CS_DBLCLKS;                // a double click: LEVEL to 0 dB, a value to the factory's, a band on or off
            if (RegisterClassExW(&kind) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                return false;
            }
        }
        ++windows_open;
        open_ = true;
        plugin_.EditorOpened();
        plugin_.meters().Attach();
        state_.Attached();
        surface_->Prepare();
        plugin_.Look(state_.seen);                  // a synchronous paint can arrive inside CreateWindowExW
        Steinberg_ViewRect size = Size();
        window_ = CreateWindowExW(0, name, L"Atavachron", WS_CHILD | WS_VISIBLE, 0, 0, size.right, size.bottom, parent, nullptr,
                                  module_handle, this);
        if (window_ == nullptr) {
            Close();
            return false;
        }
        surface_->Tick();
        InvalidateRect(window_, nullptr, FALSE);
        SetTimer(window_, kTimerId, kTimerMs, nullptr);
        // The host was given a size for the screen's scale, and its window turns out to have another: it is told.
        if (frame_ != nullptr && told_width_ != 0 && (size.right != told_width_ || size.bottom != told_height_)) {
            told_width_ = size.right;
            told_height_ = size.bottom;
            frame_->lpVtbl->resizeView(frame_, AsPlugView(), &size);
        }
        return true;
    }

    void Close() {
        if (window_ != nullptr) {
            KillTimer(window_, kTimerId);
            DestroyWindow(window_);                 // WM_NCDESTROY forgets it
        }
        window_ = nullptr;
        if (!open_) {
            return;
        }
        open_ = false;
        plugin_.EditorClosed();
        plugin_.meters().Detach();
        surface_->Finish();
        canvas_.Release();                          // the window's device resources go with the window
        if (--windows_open == 0) {
            wchar_t name[64];
            ClassName(name);
            UnregisterClassW(name, module_handle);  // Windows does not do that by itself when the file is unloaded
        }
    }
#elif defined(__APPLE__)
    /// A subview of the host's NSView: an NSView of a class made here at run time (Objective-C's runtime, no SDK),
    /// drawn from the canvas's bitmap; the 40 ms tick is a timer of the main run loop.
    bool Open(mac::id parent) {
        mac::Api& m = mac::Api::Get();
        mac::Class kind = m.loaded ? ViewClass() : nullptr;
        if (kind == nullptr) {
            return false;
        }
        KeepLoaded();
        surface_ = Surface(plugin_.mode());
        zoom_ = plugin_.view_zoom(plugin_.mode());
        TakeStrip();
        scale_ = base_scale_ * zoom_;
        open_ = true;
        plugin_.EditorOpened();
        plugin_.meters().Attach();
        state_.Attached();
        surface_->Prepare();
        plugin_.Look(state_.seen);
        Steinberg_ViewRect size = Size();
        width_ = size.right;
        height_ = size.bottom;
        mac::id made = m.Send<mac::id>(static_cast<mac::id>(kind), "alloc");
        window_ = m.Send<mac::id, mac::CGRect>(made, "initWithFrame:", mac::CGRect{{0, 0}, {double(width_), double(height_)}});
        if (window_ == nullptr) {
            Close();
            return false;
        }
        m.object_setIvar(window_, m.class_getInstanceVariable(kind, kOwnerIvar), static_cast<mac::id>(this));
        // The pointer's moves and its leaving, wherever the view is shown.
        mac::id area = m.Send<mac::id>(static_cast<mac::id>(m.objc_getClass("NSTrackingArea")), "alloc");
        area = m.Send<mac::id, mac::CGRect, unsigned long, mac::id, mac::id>(
            area, "initWithRect:options:owner:userInfo:", mac::CGRect{{0, 0}, {0, 0}},
            mac::kTrackingMouseEnteredAndExited | mac::kTrackingMouseMoved | mac::kTrackingActiveAlways | mac::kTrackingInVisibleRect,
            window_, nullptr);
        if (area != nullptr) {
            m.Send<void, mac::id>(window_, "addTrackingArea:", area);
            m.Send<void>(area, "release");          // the view keeps it
        }
        m.Send<void, mac::id>(parent, "addSubview:", window_);
        density_ = Density();
        mac::CFRunLoopTimerContext context = {0, this, nullptr, nullptr, nullptr};
        timer_ = m.CFRunLoopTimerCreate(nullptr, m.CFAbsoluteTimeGetCurrent() + kTimerMs / 1000.0, kTimerMs / 1000.0, 0, 0, &View::OnTick,
                                        &context);
        if (timer_ != nullptr) {
            m.CFRunLoopAddTimer(m.CFRunLoopGetMain(), timer_, *m.kCFRunLoopCommonModes);
        }
        surface_->Tick();
        RepaintAll();
        if (frame_ != nullptr && told_width_ != 0 && (size.right != told_width_ || size.bottom != told_height_)) {
            told_width_ = size.right;
            told_height_ = size.bottom;
            frame_->lpVtbl->resizeView(frame_, AsPlugView(), &size);
        }
        return true;
    }

    void Close() {
        mac::Api& m = mac::Api::Get();
        if (timer_ != nullptr) {
            m.CFRunLoopTimerInvalidate(timer_);
            m.CFRelease(timer_);
            timer_ = nullptr;
        }
        if (window_ != nullptr) {
            m.object_setIvar(window_, m.class_getInstanceVariable(ViewClass(), kOwnerIvar), nullptr);   // no calls back any more
            m.Send<void>(window_, "removeFromSuperview");
            m.Send<void>(window_, "release");
            window_ = nullptr;
        }
        cursor_shown_ = -1;
        dirty_count_ = 0;
        if (!open_) {
            return;
        }
        open_ = false;
        plugin_.EditorClosed();
        plugin_.meters().Detach();
        surface_->Finish();
        canvas_.Release();
    }

    /// The screen's pixels a point where the view is shown (2 on a Retina screen), else on the main screen.
    float Density() const {
        mac::Api& m = mac::Api::Get();
        mac::id window = window_ != nullptr ? m.Send<mac::id>(window_, "window") : nullptr;
        mac::id screen = window == nullptr ? m.SendClass<mac::id>("NSScreen", "mainScreen") : nullptr;
        const double density = window != nullptr ? m.Send<double>(window, "backingScaleFactor")
                             : screen != nullptr ? m.Send<double>(screen, "backingScaleFactor") : 1.0;
        return density >= 1.0 && density <= 8.0 ? static_cast<float>(density) : 1.0f;
    }

    /// The file stays loaded while the process lives: the view's class, made at run time, points into it, and a host
    /// may let the file go and load it again.
    static void KeepLoaded() {
        static bool kept = false;
        Dl_info info = {};
        if (!kept && dladdr(reinterpret_cast<void*>(&View::KeepLoaded), &info) != 0 && info.dli_fname != nullptr) {
            kept = dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NODELETE) != nullptr;
        }
    }

    /// The NSView subclass, made once a process: a name of its own for every copy of the file (the VST3 and the AU can
    /// be loaded side by side), the methods AppKit calls, and one variable - the View it belongs to.
    static mac::Class ViewClass() {
        static mac::Class made = nullptr;
        if (made != nullptr) {
            return made;
        }
        mac::Api& m = mac::Api::Get();
        char name[64];
        std::snprintf(name, sizeof(name), "AtavachronView_%p", reinterpret_cast<void*>(&View::ViewClass));
        mac::Class kind = m.objc_getClass(name);
        const bool fresh = kind == nullptr;
        if (fresh) {
            kind = m.objc_allocateClassPair(m.objc_getClass("NSView"), name, 0);
            if (kind == nullptr) {
                return nullptr;
            }
            m.class_addIvar(kind, kOwnerIvar, sizeof(void*), 3, "^v");
        }
#if defined(__aarch64__)
        const char* yes = "B@:";
        const char* yes_for = "B@:@";
#else
        const char* yes = "c@:";
        const char* yes_for = "c@:@";
#endif
        const auto put = [&](const char* selector, auto function, const char* types) {
            m.class_replaceMethod(kind, m.sel_registerName(selector), reinterpret_cast<mac::IMP>(function), types);
        };
        put("isFlipped", &View::Yes, yes);
        put("isOpaque", &View::Yes, yes);
        put("acceptsFirstResponder", &View::Yes, yes);
        put("acceptsFirstMouse:", &View::YesFor, yes_for);
        put("drawRect:", &View::DrawRect, "v@:{CGRect={CGPoint=dd}{CGSize=dd}}");
        put("mouseDown:", &View::MouseDown, "v@:@");
        put("mouseUp:", &View::MouseUp, "v@:@");
        put("mouseDragged:", &View::MouseMoved, "v@:@");
        put("mouseMoved:", &View::MouseMoved, "v@:@");
        put("mouseExited:", &View::MouseExited, "v@:@");
        put("rightMouseDown:", &View::RightMouseDown, "v@:@");
        put("scrollWheel:", &View::ScrollWheel, "v@:@");
        put("keyDown:", &View::KeyDownEvent, "v@:@");
        put("resignFirstResponder", &View::ResignFirstResponder, yes);
        put("viewDidChangeBackingProperties", &View::BackingChanged, "v@:");
        if (fresh) {
            m.objc_registerClassPair(kind);
        }
        made = kind;
        return made;
    }
#else
    /// A child of the host's window on a connection of its own to the X server; its events and the 40 ms tick come
    /// through the host's run loop (IRunLoop, which a Linux host gives with the frame).
    bool Open(x11::Window parent) {
        x11::Api& X = x11::Api::Get();
        if (!X.loaded || !cairo::Api::Get().loaded) {
            return false;
        }
        display_ = X.XOpenDisplay(nullptr);
        if (display_ == nullptr) {
            return false;
        }
        if (!scale_named_) {
            base_scale_ = ScreenScale();
        }
        surface_ = Surface(plugin_.mode());
        zoom_ = plugin_.view_zoom(plugin_.mode());
        TakeStrip();
        scale_ = base_scale_ * zoom_;
        open_ = true;
        plugin_.EditorOpened();
        plugin_.meters().Attach();
        state_.Attached();
        surface_->Prepare();
        plugin_.Look(state_.seen);
        Steinberg_ViewRect size = Size();
        width_ = size.right;
        height_ = size.bottom;
        window_ = X.XCreateSimpleWindow(display_, parent, 0, 0, static_cast<unsigned>(width_), static_cast<unsigned>(height_), 0, 0,
                                        surface_->PaperRgb());
        if (window_ == 0) {
            Close();
            return false;
        }
        X.XSelectInput(display_, window_, x11::ExposureMask | x11::ButtonPressMask | x11::ButtonReleaseMask | x11::PointerMotionMask
                                              | x11::LeaveWindowMask | x11::EnterWindowMask | x11::KeyPressMask | x11::KeyReleaseMask
                                              | x11::FocusChangeMask | x11::StructureNotifyMask);
        // XEmbed: version 0, mapped - for the hosts that embed by that protocol
        const long embed[2] = {0, 1};
        const x11::Atom info = X.XInternAtom(display_, "_XEMBED_INFO", 0);
        X.XChangeProperty(display_, window_, info, info, 32, x11::PropModeReplace, reinterpret_cast<const unsigned char*>(embed), 2);
        gc_ = X.XCreateGC(display_, window_, 0, nullptr);
        X.XMapWindow(display_, window_);
        X.XFlush(display_);
        if (frame_ != nullptr && run_loop_ == nullptr) {
            void* loop = nullptr;
            if (frame_->lpVtbl->queryInterface(frame_, Steinberg_Linux_IRunLoop_iid, &loop) == Steinberg_kResultOk && loop != nullptr) {
                run_loop_ = static_cast<Steinberg_Linux_IRunLoop*>(loop);
            }
        }
        if (run_loop_ != nullptr) {
            run_loop_->lpVtbl->registerEventHandler(run_loop_, reinterpret_cast<Steinberg_Linux_IEventHandler*>(&events_),
                                                    X.XConnectionNumber(display_));
            run_loop_->lpVtbl->registerTimer(run_loop_, reinterpret_cast<Steinberg_Linux_ITimerHandler*>(&timer_), kTimerMs);
        }
        surface_->Tick();
        RepaintAll();
        Paint();
        // The host was given a size for the screen's scale, and the window turns out to have another: it is told.
        if (frame_ != nullptr && told_width_ != 0 && (size.right != told_width_ || size.bottom != told_height_)) {
            told_width_ = size.right;
            told_height_ = size.bottom;
            frame_->lpVtbl->resizeView(frame_, AsPlugView(), &size);
        }
        return true;
    }

    void Close() {
        x11::Api& X = x11::Api::Get();
        if (run_loop_ != nullptr) {
            run_loop_->lpVtbl->unregisterTimer(run_loop_, reinterpret_cast<Steinberg_Linux_ITimerHandler*>(&timer_));
            run_loop_->lpVtbl->unregisterEventHandler(run_loop_, reinterpret_cast<Steinberg_Linux_IEventHandler*>(&events_));
            run_loop_->lpVtbl->release(run_loop_);
            run_loop_ = nullptr;
        }
        if (display_ != nullptr) {
            // The host may have taken its window away first, and ours with it: what the server says then is let pass.
            const x11::ErrorHandler before = X.XSetErrorHandler(&View::IgnoreError);
            X.XSync(display_, 0);
            Events();                               // a DestroyNotify of ours forgets the window
            if (window_ != 0) {
                X.XDestroyWindow(display_, window_);
            }
            for (x11::CursorId& cursor : cursors_) {
                if (cursor != 0) {
                    X.XFreeCursor(display_, cursor);
                    cursor = 0;
                }
            }
            if (gc_ != nullptr) {
                X.XFreeGC(display_, gc_);
                gc_ = nullptr;
            }
            X.XSync(display_, 0);
            X.XSetErrorHandler(before);
            X.XCloseDisplay(display_);
            display_ = nullptr;
        }
        window_ = 0;
        cursor_shown_ = -1;
        if (!open_) {
            return;
        }
        open_ = false;
        plugin_.EditorClosed();
        plugin_.meters().Detach();
        surface_->Finish();
        canvas_.Release();
    }
    static int IgnoreError(x11::Display*, x11::XErrorEvent*) { return 0; }

    /// The screen's scale: Xft.dpi of the X server's resources (what desktops set when they scale), over 96.
    float ScreenScale() const {
        const char* resources = x11::Api::Get().XResourceManagerString(display_);
        const char* at = resources != nullptr ? std::strstr(resources, "Xft.dpi:") : nullptr;
        if (at == nullptr) {
            return 1.0f;
        }
        const double dpi = std::strtod(at + 8, nullptr);
        return dpi >= 48 && dpi <= 960 ? static_cast<float>(dpi / 96.0) : 1.0f;
    }
#endif

    /// The window drawn at another zoom: everything laid out again, the plug-in told for the project. The host has
    EditorSurface* Surface(UiMode mode) {
        switch (mode) {
            case UiMode::Wide: return &wide_;
            case UiMode::Matrix: return &matrix_;
            case UiMode::Modern: return &modern_;
            case UiMode::Vintage: return &vintage_;
            default: return &compact_;
        }
    }

    // A host may synchronously call checkSizeConstraint, onSize or paint inside resizeView. Prepare the
    // target first, retain the old resources until success, and leave both zoom preferences intact on refusal.
    bool SwitchView(UiMode mode) override {
        EditorSurface* next = Surface(mode);
        if (next == surface_) {
            return true;
        }
        if (switching_ || !Shown() || Dragging()) {
            return false;
        }
        switching_ = true;
        EditorSurface* old = surface_;
        const float old_zoom = zoom_;
        const float wanted = plugin_.view_zoom(mode);
        const int old_w = told_width_, old_h = told_height_;
        surface_ = next;
        zoom_ = wanted;
        scale_ = zoom_ * base_scale_;
        next->Prepare();
        Steinberg_ViewRect size = Size();
        const Steinberg_ViewRect original = old->Layout().SizeAt(old_zoom * base_scale_);
        const bool same_size = original.right == size.right && original.bottom == size.bottom;
        const bool accepted = same_size || !frame_ || frame_->lpVtbl->resizeView(frame_, AsPlugView(), &size) == Steinberg_kResultTrue;
        if (accepted && Shown()) {
            old->Finish();
            plugin_.RememberView(mode, old->Mode());
            plugin_.set_view_zoom(mode, zoom_);
            size = Size();
            told_width_ = size.right;
            told_height_ = size.bottom;
        } else {
            next->Finish();
            surface_ = old;
            zoom_ = old_zoom;
            scale_ = zoom_ * base_scale_;
            told_width_ = old_w;
            told_height_ = old_h;
            size = Size();
            if (!open_) {
                old->Finish();
            }
        }
        switching_ = false;
        if (Shown()) {
            ResizeWindow(size.right, size.bottom);
            RepaintAll();
        }
        return accepted && Shown();
    }

    /// already given the room, or is not to be asked.
    void ApplyZoom(float zoom) {
        if (zoom == zoom_) {
            return;
        }
        zoom_ = zoom;
        scale_ = base_scale_ * zoom_;
        if (!switching_) {
            plugin_.set_view_zoom(surface_->Mode(), zoom_);
        }
        if (!open_ || !Shown()) {
            return;
        }
        surface_->ScaleChanged();
        const Steinberg_ViewRect size = Size();
        told_width_ = size.right;
        told_height_ = size.bottom;
        RepaintAll();
    }

    /// The grip or its menu asks for a zoom: the host is asked for the room - it may refuse it, and then nothing
    /// changes; most hosts answer by onSize() before they return.
    void AskZoom(float wanted) override {
        const float zoom = ZoomWithin(wanted);
        if (zoom == zoom_ || !Shown()) {
            return;
        }
        Steinberg_ViewRect size = SizeAt(zoom);
        if (frame_ != nullptr && frame_->lpVtbl->resizeView(frame_, AsPlugView(), &size) != Steinberg_kResultTrue) {
            return;
        }
        ApplyZoom(zoom);
        ResizeWindow(size.right, size.bottom);
    }

    /// The strip as the project has it: closed, or open on a tab, the window that much taller from the start.
    void TakeStrip() {
        const int tab = plugin_.strip_tab();
        strip_ = strip_room_ = tab != 0;
        if (tab != 0) {
            state_.strip_page = tab - 1;
        }
    }

    /// The strip under the layout (UI-03): the window grows by it at the same zoom, or gives the room back. A host that
    /// gives no room has the same strip over the layout's lower part (UI-04); one that takes none back leaves it open. The
    /// host may ask for the size, or give it, before resizeView() returns.
    bool AskStrip(bool open) override {
        if (open == strip_) {
            return true;
        }
        if (switching_ || !Shown()) {
            return false;
        }
        if (!open && !strip_room_) {                // it lay over the layout: no room to give back
            strip_ = false;
            plugin_.set_strip_tab(0);
            RepaintAll();
            return true;
        }
        strip_ = strip_room_ = open;
        Steinberg_ViewRect size = Size();
        const int old_width = told_width_, old_height = told_height_;
        if (frame_ != nullptr && frame_->lpVtbl->resizeView(frame_, AsPlugView(), &size) != Steinberg_kResultTrue) {
            strip_ = true;
            strip_room_ = !open;
            told_width_ = old_width;
            told_height_ = old_height;
            size = Size();
            if (Shown()) {
                ResizeWindow(size.right, size.bottom);
                RepaintAll();
            }
            if (open) {
                plugin_.set_strip_tab(state_.strip_page + 1);
            }
            return open;
        }
        plugin_.set_strip_tab(open ? state_.strip_page + 1 : 0);
        size = Size();
        told_width_ = size.right;
        told_height_ = size.bottom;
        if (Shown()) {
            ResizeWindow(size.right, size.bottom);
            RepaintAll();
        }
        return true;
    }

    /// Another scale of the screen, or named by the host: everything is laid out again at the same zoom, and the host
    /// is asked for the room.
    void Rescale(float scale) {
        if (scale == base_scale_) {
            return;
        }
        base_scale_ = scale;
        scale_ = base_scale_ * zoom_;
        if (!open_ || !Shown()) {
            return;
        }
        surface_->ScaleChanged();
        Steinberg_ViewRect size = Size();
        ResizeWindow(size.right, size.bottom);
        RepaintAll();
        told_width_ = size.right;
        told_height_ = size.bottom;
        if (frame_ != nullptr) {
            frame_->lpVtbl->resizeView(frame_, AsPlugView(), &size);
        }
    }

    // ---- messages -----------------------------------------------------------------------------------------------------------
#if defined(_WIN32)
    void ResizeWindow(int width, int height) {
        if (window_ != nullptr) {
            SetWindowPos(window_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    void RepaintAll() {
        if (window_ != nullptr) {
            InvalidateRect(window_, nullptr, FALSE);
        }
    }
    bool Dragging() const { return window_ != nullptr && GetCapture() == window_; }

    static LRESULT CALLBACK Messages(HWND window, UINT message, WPARAM wide, LPARAM value) {
        if (message == WM_NCCREATE) {
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(value)->lpCreateParams));
        }
        View* view = reinterpret_cast<View*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (view == nullptr) {
            return DefWindowProcW(window, message, wide, value);
        }
        switch (message) {
            case WM_PAINT: {
                PAINTSTRUCT paint;
                HDC target = BeginPaint(window, &paint);
                view->Draw(target);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_PRINTCLIENT:
                view->Draw(reinterpret_cast<HDC>(wide));
                return 0;
            case WM_ERASEBKGND:
                return 1;                               // Paint covers everything
            case WM_TIMER:
                if (wide == kTimerId) {
                    view->surface_->Tick();
                }
                return 0;
            case WM_NCDESTROY:
                // Gone - also when the host took its own window away without a word.
                view->window_ = nullptr;
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                break;
            default:
                if (view->Input(message, wide, value)) {
                    return message == WM_SETCURSOR ? TRUE : message == WM_GETDLGCODE ? DLGC_WANTTAB | DLGC_WANTCHARS | DLGC_WANTARROWS : 0;
                }
                break;
        }
        return DefWindowProcW(window, message, wide, value);
    }

    /// Win32's messages as the surface's events. True: handled, nothing for DefWindowProc.
    bool Input(UINT message, WPARAM wide, LPARAM value) {
        EditorSurface& surface = *surface_;
        const int x = static_cast<short>(LOWORD(value)), y = static_cast<short>(HIWORD(value));      // of the mouse, where it has one
        const bool shift = (wide & MK_SHIFT) != 0, control = (wide & MK_CONTROL) != 0;
        switch (message) {
            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
                surface.PointerDown(x, y, message == WM_LBUTTONDBLCLK, shift, control);
                return true;
            case WM_MOUSEMOVE:
                surface.PointerMoved(x, y, shift);
                return true;
            case WM_LBUTTONUP:
                surface.PointerUp(x, y);
                return true;
            case WM_RBUTTONDOWN:
                surface.PointerRight(x, y);
                return true;
            case WM_RBUTTONUP:
                return true;                            // the menu opened on the press; nothing for the host's own menu
            case WM_CAPTURECHANGED:
                if (reinterpret_cast<HWND>(value) != window_) {
                    surface.PointerLost();
                }
                return true;
            case WM_SETCURSOR: {
                if (LOWORD(value) != HTCLIENT) {
                    return false;
                }
                const POINT mouse = PointerAt();
                const Cursor shape = surface.CursorAt(mouse.x, mouse.y);
                if (shape == Cursor::Default) {
                    return false;
                }
                const LPCWSTR names[] = {IDC_ARROW, IDC_ARROW, IDC_HAND, IDC_IBEAM, IDC_NO, IDC_SIZEALL, IDC_SIZENWSE};
                SetCursor(LoadCursorW(nullptr, names[static_cast<int>(shape)]));
                return true;
            }
            case WM_MOUSELEAVE:
                surface.PointerLeft();
                return true;
            case WM_MOUSEWHEEL: {
                POINT mouse = {x, y};                   // this one comes in the screen's coordinates
                ScreenToClient(window_, &mouse);
                return surface.Wheel(mouse.x, mouse.y, GET_WHEEL_DELTA_WPARAM(wide), (GET_KEYSTATE_WPARAM(wide) & MK_SHIFT) != 0);
            }
            case WM_GETDLGCODE:
                return surface.WantsTyping();
            case WM_KILLFOCUS:
                surface.FocusLost();
                return false;
            case WM_KEYDOWN: {
                const int code = wide == VK_RETURN ? kKeyReturn : wide == VK_ESCAPE ? kKeyEscape : wide == VK_BACK ? kKeyBack
                               : wide == VK_DELETE ? kKeyDelete : wide == VK_UP ? kKeyUp : wide == VK_DOWN ? kKeyDown
                               : wide == VK_PRIOR ? kKeyPageUp : wide == VK_NEXT ? kKeyPageDown
                               : wide == VK_HOME ? kKeyHome : wide == VK_END ? kKeyEnd : wide == VK_TAB ? kKeyTab
                               : wide == VK_LEFT ? kKeyLeft : wide == VK_RIGHT ? kKeyRight : 0;
                const bool alphanumeric = (wide >= 'A' && wide <= 'Z') || (wide >= '0' && wide <= '9');
                return surface.WindowKey(code, alphanumeric ? static_cast<wchar_t>(wide) : 0, Held());
            }
            case WM_CHAR:
                return surface.WindowChar(static_cast<wchar_t>(wide));
            default:
                return false;
        }
    }

    // ---- drawing --------------------------------------------------------------------------------------------------------

    /// A frame into `target`: only the parts that moved when nothing else is to be drawn again, else the whole
    /// frame in a buffer of its own, shown at once.
    void Draw(HDC target) {
        RECT tiles[3];
        const int count = surface_->Tiles(tiles, 3);
        if (count > 0 && DrawTiles(target, tiles, count)) {
            return;
        }
        RECT client;
        GetClientRect(window_, &client);
        HDC canvas = CreateCompatibleDC(target);
        HBITMAP bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
        HGDIOBJ bitmap_before = SelectObject(canvas, bitmap);
        Direct2DCanvas& g = canvas_;
        bool drawn = g.Begin(canvas, client, scale_);
        if (drawn) {
            surface_->Render(client);
            drawn = g.End();
        }
        if (!drawn) {                               // a lost device: plain paper now, the whole frame again next tick
            const unsigned paper = surface_->PaperRgb();
            Fill(canvas, client, RGB((paper >> 16) & 0xff, (paper >> 8) & 0xff, paper & 0xff));
            surface_->LostFrame();
        }
        BitBlt(target, 0, 0, client.right, client.bottom, canvas, 0, 0, SRCCOPY);
        SelectObject(canvas, bitmap_before);
        DeleteObject(bitmap);
        DeleteDC(canvas);
    }

    /// The parts alone, when what is to be drawn again lies wholly within them.
    bool DrawTiles(HDC target, const RECT* tiles, int count) {
        const int saved = SaveDC(target);
        if (!saved) {
            return false;
        }
        for (int i = 0; i < count; ++i) {
            ExcludeClipRect(target, tiles[i].left, tiles[i].top, tiles[i].right, tiles[i].bottom);
        }
        RECT remaining;
        const bool local = GetClipBox(target, &remaining) == NULLREGION;
        RestoreDC(target, saved);
        if (!local) {
            return false;
        }
        bool any = false;
        Direct2DCanvas& g = canvas_;
        for (int i = 0; i < count; ++i) {
            const RECT& box = tiles[i];
            if (!RectVisible(target, &box)) {
                continue;
            }
            const RECT tile = {0, 0, box.right - box.left, box.bottom - box.top};
            HDC dc = CreateCompatibleDC(target);
            HBITMAP buffer = dc ? CreateCompatibleBitmap(target, tile.right, tile.bottom) : nullptr;
            bool ok = dc && buffer;
            HGDIOBJ original = ok ? SelectObject(dc, buffer) : nullptr;
            if (ok && (ok = g.Begin(dc, tile, scale_))) {
                g.Origin(-box.left, -box.top);
                surface_->RenderTile(box);
                g.Origin(0, 0);
                ok = g.End() && BitBlt(target, box.left, box.top, tile.right, tile.bottom, dc, 0, 0, SRCCOPY) != 0;
            }
            if (original) {
                SelectObject(dc, original);
            }
            if (buffer) {
                DeleteObject(buffer);
            }
            if (dc) {
                DeleteDC(dc);
            }
            if (!ok) {
                return false;
            }
            any = true;
        }
        return any;
    }

    // ---- the platform's services to the surface (EditorHost) ------------------------------------------------------

    bool Shown() const override { return window_ != nullptr; }
    void Invalidate(const RECT* area) override {
        if (window_ != nullptr) {
            InvalidateRect(window_, area, FALSE);
        }
    }
    void CapturePointer() override {
        if (window_ != nullptr) {
            SetCapture(window_);
        }
    }
    void ReleasePointer() override {
        if (window_ != nullptr && GetCapture() == window_) {
            ReleaseCapture();
        }
    }
    bool WatchPointerLeaving() override {
        TRACKMOUSEEVENT watch = {sizeof(TRACKMOUSEEVENT), TME_LEAVE, window_, 0};
        return window_ != nullptr && TrackMouseEvent(&watch) != 0;
    }
    POINT PointerAt() const override {
        POINT point = {};
        GetCursorPos(&point);
        if (window_ != nullptr) {
            ScreenToClient(window_, &point);
        }
        return point;
    }
    HeldKeys Held() const override {
        HeldKeys held;
        held.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        held.control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        held.alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        return held;
    }
    void TakeFocus() override {
        if (window_ != nullptr) {
            focus_before_ = GetFocus();
            SetFocus(window_);
        }
    }
    void ReturnFocus() override {
        HWND before = focus_before_;
        focus_before_ = nullptr;
        if (window_ != nullptr && GetFocus() == window_ && before && IsWindow(before)) {
            SetFocus(before);
        }
    }
    void SetTitle(const wchar_t* title) override {
        if (window_ != nullptr) {
            SetWindowTextW(window_, title);
        }
    }
    RECT Client() const override {
        RECT client = {};
        if (window_ != nullptr) {
            GetClientRect(window_, &client);
        }
        return client;
    }
    /// The browser opens the page - through the shell, loaded only now: no plug-in that is never asked pays for it.
    /// For the checks, MULTITAP_LINK_LOG names a file the link is written to instead.
    void OpenLink(const wchar_t* url) override {
        const std::wstring log = os::Environment(L"MULTITAP_LINK_LOG");
        if (!log.empty()) {
            os::AppendLine(log, url);
            return;
        }
        using Execute = HINSTANCE(WINAPI*)(HWND, const wchar_t*, const wchar_t*, const wchar_t*, const wchar_t*, int);
        HMODULE shell = LoadLibraryW(L"shell32.dll");
        if (shell == nullptr) {
            return;
        }
        const auto execute = reinterpret_cast<Execute>(reinterpret_cast<void*>(GetProcAddress(shell, "ShellExecuteW")));
        if (execute != nullptr) {
            execute(window_, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
        }
        FreeLibrary(shell);
    }
#elif defined(__APPLE__)
    // ---- AppKit: the view's size, its events, its frame ---------------------------------------------------------------
    void ResizeWindow(int width, int height) {
        if (window_ != nullptr && width > 0 && height > 0 && (width != width_ || height != height_)) {
            width_ = width;
            height_ = height;
            mac::Api::Get().Send<void, mac::CGSize>(window_, "setFrameSize:", mac::CGSize{double(width), double(height)});
            RepaintAll();
        }
    }
    void RepaintAll() { Invalidate(nullptr); }
    bool Dragging() const { return window_ != nullptr && captured_; }

    /// The View an NSView of ours belongs to (none once it is closing).
    static View* Owner(mac::id self) {
        mac::Api& m = mac::Api::Get();
        return static_cast<View*>(m.object_getIvar(self, m.class_getInstanceVariable(ViewClass(), kOwnerIvar)));
    }
    static mac::ObjBool Yes(mac::id, mac::SEL) { return 1; }
    static mac::ObjBool YesFor(mac::id, mac::SEL, mac::id) { return 1; }     // the first click in a window that was behind counts

    static void OnTick(mac::CFRunLoopTimerRef, void* info) {
        View& view = *static_cast<View*>(info);
        if (view.window_ == nullptr) {
            return;
        }
        view.surface_->Tick();
        view.AskDisplay();
    }
    /// The parts to be drawn again are put on the screen by AppKit at the end of this turn of the run loop.
    void AskDisplay() {
        if (window_ == nullptr || drawing_ || dirty_count_ == 0 || display_asked_) {
            return;
        }
        mac::Api& m = mac::Api::Get();
        if (dirty_all_) {
            m.Send<void, mac::ObjBool>(window_, "setNeedsDisplay:", 1);
        } else {
            for (int d = 0; d < dirty_count_; ++d) {
                const RECT& part = dirty_[d];
                m.Send<void, mac::CGRect>(window_, "setNeedsDisplayInRect:",
                                          mac::CGRect{{double(part.left), double(part.top)},
                                                      {double(part.right - part.left), double(part.bottom - part.top)}});
            }
        }
        display_asked_ = true;
    }

    static void DrawRect(mac::id self, mac::SEL, mac::CGRect) {
        if (View* view = Owner(self)) {
            view->Present();
        }
    }
    /// drawRect: what is to be drawn again into the canvas's bitmap - the tiles alone when nothing else moved, else the
    /// whole frame -, then the bitmap into the view.
    void Present() {
        mac::Api& m = mac::Api::Get();
        drawing_ = true;
        display_asked_ = false;
        Render();
        drawing_ = false;
        mac::CGImageRef image = canvas_.Image();
        mac::id graphics = m.SendClass<mac::id>("NSGraphicsContext", "currentContext");
        mac::CGContextRef target = graphics != nullptr ? m.Send<mac::CGContextRef>(graphics, "CGContext") : nullptr;
        if (image != nullptr && target != nullptr) {
            // The view is flipped (y down) and an image is drawn y up: turned over once more for it.
            m.CGContextSaveGState(target);
            m.CGContextTranslateCTM(target, 0, height_);
            m.CGContextScaleCTM(target, 1, -1);
            m.CGContextSetInterpolationQuality(target, mac::kCGInterpolationNone);
            m.CGContextDrawImage(target, mac::CGRect{{0, 0}, {double(canvas_.Width()), double(canvas_.Height())}}, image);
            m.CGContextRestoreGState(target);
        }
        if (image != nullptr) {
            m.CGImageRelease(image);
        }
        AskDisplay();                               // what was asked for while drawing
    }
    void Render() {
        CoreGraphicsCanvas& g = canvas_;
        const bool same = g.Width() == width_ && g.Height() == height_ && g.Density() == density_;
        if (dirty_count_ == 0 && same) {
            return;
        }
        RECT tiles[3];
        const int count = surface_->Tiles(tiles, 3);
        bool local = same && count > 0 && !dirty_all_;
        for (int d = 0; local && d < dirty_count_; ++d) {
            bool within = false;
            for (int t = 0; t < count && !within; ++t) {
                within = dirty_[d].left >= tiles[t].left && dirty_[d].top >= tiles[t].top && dirty_[d].right <= tiles[t].right
                         && dirty_[d].bottom <= tiles[t].bottom;
            }
            local = within;
        }
        dirty_count_ = 0;
        dirty_all_ = false;
        if (local && g.Begin(width_, height_, density_, scale_, false)) {
            for (int t = 0; t < count; ++t) {
                g.PushClip(tiles[t]);
                surface_->RenderTile(tiles[t]);
                g.PopClip();
            }
            if (g.End()) {
                return;
            }
        }
        const RECT client = {0, 0, width_, height_};
        bool drawn = g.Begin(width_, height_, density_, scale_);
        if (drawn) {
            surface_->Render(client);
            drawn = g.End();
        }
        if (!drawn) {
            surface_->LostFrame();                  // the whole frame again at the next tick
        }
    }

    /// Where an event happened, in the view's points (y down).
    POINT Where(mac::id event) const {
        mac::Api& m = mac::Api::Get();
        const mac::CGPoint in_window = m.Send<mac::CGPoint>(event, "locationInWindow");
        const mac::CGPoint here = m.Send<mac::CGPoint, mac::CGPoint, mac::id>(window_, "convertPoint:fromView:", in_window, nullptr);
        return POINT{static_cast<LONG>(std::floor(here.x)), static_cast<LONG>(std::floor(here.y))};
    }
    /// The keys held: Command is what Ctrl is on the other systems (Cmd+Z, Cmd+click), Option is Alt.
    static HeldKeys HeldOf(unsigned long flags) {
        HeldKeys held;
        held.shift = (flags & mac::kEventModifierShift) != 0;
        held.control = (flags & mac::kEventModifierCommand) != 0;
        held.alt = (flags & mac::kEventModifierOption) != 0;
        return held;
    }
    static void MouseDown(mac::id self, mac::SEL, mac::id event) {
        View* view = Owner(self);
        if (view == nullptr) {
            return;
        }
        mac::Api& m = mac::Api::Get();
        const POINT at = view->Where(event);
        const unsigned long flags = m.Send<unsigned long>(event, "modifierFlags");
        if ((flags & mac::kEventModifierControl) != 0) {          // Ctrl and a click: the right button, as on every Mac
            view->surface_->PointerRight(at.x, at.y);
            view->AskDisplay();
            return;
        }
        const long clicks = m.Send<long>(event, "clickCount");
        const HeldKeys held = HeldOf(flags);
        view->pressed_ = true;
        view->surface_->PointerDown(at.x, at.y, clicks >= 2 && clicks % 2 == 0, held.shift, held.control);
        view->AskDisplay();
    }
    static void MouseUp(mac::id self, mac::SEL, mac::id event) {
        View* view = Owner(self);
        if (view == nullptr || !view->pressed_) {
            return;
        }
        const POINT at = view->Where(event);
        view->pressed_ = false;
        view->surface_->PointerUp(at.x, at.y);
        view->captured_ = false;
        view->AskDisplay();
    }
    static void MouseMoved(mac::id self, mac::SEL, mac::id event) {
        View* view = Owner(self);
        if (view == nullptr) {
            return;
        }
        const POINT at = view->Where(event);
        const unsigned long flags = mac::Api::Get().Send<unsigned long>(event, "modifierFlags");
        view->surface_->PointerMoved(at.x, at.y, (flags & mac::kEventModifierShift) != 0);
        view->ShowCursor(view->surface_->CursorAt(at.x, at.y));
        view->AskDisplay();
    }
    static void MouseExited(mac::id self, mac::SEL, mac::id) {
        View* view = Owner(self);
        if (view != nullptr && !view->pressed_) {
            view->surface_->PointerLeft();
            view->ShowCursor(Cursor::Default);
            view->AskDisplay();
        }
    }
    static void RightMouseDown(mac::id self, mac::SEL, mac::id event) {
        View* view = Owner(self);
        if (view != nullptr) {
            const POINT at = view->Where(event);
            view->surface_->PointerRight(at.x, at.y);
            view->AskDisplay();
        }
    }
    /// The wheel and the trackpad: away from the user is up, whatever "natural scrolling" says; a trackpad's points
    /// gathered into notches; the slide after the fingers left is let pass.
    static void ScrollWheel(mac::id self, mac::SEL, mac::id event) {
        View* view = Owner(self);
        if (view == nullptr) {
            return;
        }
        mac::Api& m = mac::Api::Get();
        if (m.Send<unsigned long>(event, "momentumPhase") != 0) {
            return;
        }
        const unsigned long flags = m.Send<unsigned long>(event, "modifierFlags");
        const bool shift = (flags & mac::kEventModifierShift) != 0;
        double delta = m.Send<double>(event, "scrollingDeltaY");
        if (delta == 0 && shift) {
            delta = m.Send<double>(event, "scrollingDeltaX");  // Shift turns a mouse's wheel sideways
        }
        if (m.Send<mac::ObjBool>(event, "isDirectionInvertedFromDevice")) {
            delta = -delta;
        }
        const bool precise = m.Send<mac::ObjBool>(event, "hasPreciseScrollingDeltas");
        if (precise) {
            view->wheel_rest_ += delta / 16.0;
        } else if (delta != 0) {
            view->wheel_rest_ += std::fabs(delta) < 1 ? (delta > 0 ? 1 : -1) : delta;
        }
        const POINT at = view->Where(event);
        while (view->wheel_rest_ >= 1) {
            view->wheel_rest_ -= 1;
            view->surface_->Wheel(at.x, at.y, WHEEL_DELTA, shift);
        }
        while (view->wheel_rest_ <= -1) {
            view->wheel_rest_ += 1;
            view->surface_->Wheel(at.x, at.y, -WHEEL_DELTA, shift);
        }
        view->AskDisplay();
    }
    /// A key: what the window does with it, else it goes on to the host (the space bar, the host's shortcuts).
    static void KeyDownEvent(mac::id self, mac::SEL, mac::id event) {
        View* view = Owner(self);
        mac::Api& m = mac::Api::Get();
        bool used = false;
        if (view != nullptr) {
            const unsigned short key = m.Send<unsigned short>(event, "keyCode");
            const unsigned long flags = m.Send<unsigned long>(event, "modifierFlags");
            const int code = key == mac::kKeyCodeReturn || key == mac::kKeyCodeEnter ? kKeyReturn : key == mac::kKeyCodeEscape ? kKeyEscape
                           : key == mac::kKeyCodeDelete ? kKeyBack : key == mac::kKeyCodeForwardDelete ? kKeyDelete
                           : key == mac::kKeyCodeUp ? kKeyUp : key == mac::kKeyCodeDown ? kKeyDown : key == mac::kKeyCodePageUp ? kKeyPageUp
                           : key == mac::kKeyCodePageDown ? kKeyPageDown : key == mac::kKeyCodeHome ? kKeyHome
                           : key == mac::kKeyCodeEnd ? kKeyEnd : key == mac::kKeyCodeTab ? kKeyTab
                           : key == mac::kKeyCodeLeft ? kKeyLeft : key == mac::kKeyCodeRight ? kKeyRight : 0;
            const wchar_t plain = FirstCharacter(m.Send<mac::id>(event, "charactersIgnoringModifiers"));
            wchar_t letter = 0;                     // as Windows' virtual keys: a letter in capitals, a digit as it is
            if (plain >= L'a' && plain <= L'z') {
                letter = static_cast<wchar_t>(plain - L'a' + L'A');
            } else if ((plain >= L'A' && plain <= L'Z') || (plain >= L'0' && plain <= L'9')) {
                letter = plain;
            }
            used = view->surface_->WindowKey(code, letter, HeldOf(flags));
            const wchar_t sign = FirstCharacter(m.Send<mac::id>(event, "characters"));
            if ((flags & mac::kEventModifierCommand) == 0 && sign >= 32 && sign != 127 && !(sign >= 0xF700 && sign <= 0xF8FF)) {
                used = view->surface_->WindowChar(sign) || used;
            }
            view->AskDisplay();
        }
        if (!used) {
            m.SendSuper<void, mac::id>(self, m.objc_getClass("NSView"), "keyDown:", event);
        }
    }
    /// The first character of an NSString (a CFString as well), a pair of UTF-16 halves joined.
    static wchar_t FirstCharacter(mac::id string) {
        mac::Api& m = mac::Api::Get();
        if (string == nullptr || m.CFStringGetLength(string) < 1) {
            return 0;
        }
        const std::uint32_t first = m.CFStringGetCharacterAtIndex(string, 0);
        if (first >= 0xD800 && first <= 0xDBFF && m.CFStringGetLength(string) >= 2) {
            const std::uint32_t second = m.CFStringGetCharacterAtIndex(string, 1);
            return static_cast<wchar_t>(0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00));
        }
        return static_cast<wchar_t>(first);
    }
    static mac::ObjBool ResignFirstResponder(mac::id self, mac::SEL) {
        if (View* view = Owner(self)) {
            view->surface_->FocusLost();
            view->AskDisplay();
        }
        return 1;
    }
    static void BackingChanged(mac::id self, mac::SEL) {
        if (View* view = Owner(self)) {
            view->density_ = view->Density();
            view->RepaintAll();
        }
    }

    /// The cursor's shape over the view, changed only when it changes.
    void ShowCursor(Cursor shape) {
        const int index = static_cast<int>(shape);
        if (index == cursor_shown_ || window_ == nullptr || index < 0 || index >= 7) {
            return;
        }
        static const char* const shapes[7] = {"arrowCursor", "arrowCursor", "pointingHandCursor", "IBeamCursor", "operationNotAllowedCursor",
                                              "openHandCursor", "crosshairCursor"};
        mac::Api& m = mac::Api::Get();
        mac::id cursor = m.SendClass<mac::id>("NSCursor", shapes[index]);
        if (cursor != nullptr) {
            m.Send<void>(cursor, "set");
        }
        cursor_shown_ = index;
    }

    // ---- the platform's services to the surface (EditorHost) ------------------------------------------------------

    bool Shown() const override { return window_ != nullptr; }
    /// Drawn again when AppKit next draws the view: a few parts, or all.
    void Invalidate(const RECT* area) override {
        if (window_ == nullptr) {
            return;
        }
        if (area == nullptr || dirty_count_ == kDirtyRoom) {
            dirty_all_ = true;
            dirty_[0] = RECT{0, 0, width_, height_};
            dirty_count_ = 1;
        } else if (!dirty_all_) {
            dirty_[dirty_count_++] = *area;
        }
        if (!drawing_) {
            display_asked_ = false;
            AskDisplay();
        }
    }
    // AppKit sends the pointer's drags to the view it was pressed in by itself; what is kept is only that a drag holds
    // the pointer, as Windows' capture says - a click on a menu is no drag.
    void CapturePointer() override { captured_ = window_ != nullptr; }
    void ReleasePointer() override { captured_ = false; }
    bool WatchPointerLeaving() override { return window_ != nullptr; }   // the tracking area says mouseExited:
    POINT PointerAt() const override {
        POINT point = {};
        mac::Api& m = mac::Api::Get();
        mac::id window = window_ != nullptr ? m.Send<mac::id>(window_, "window") : nullptr;
        if (window != nullptr) {
            const mac::CGPoint in_window = m.Send<mac::CGPoint>(window, "mouseLocationOutsideOfEventStream");
            const mac::CGPoint here = m.Send<mac::CGPoint, mac::CGPoint, mac::id>(window_, "convertPoint:fromView:", in_window, nullptr);
            point.x = static_cast<LONG>(std::floor(here.x));
            point.y = static_cast<LONG>(std::floor(here.y));
        }
        return point;
    }
    HeldKeys Held() const override {
        return HeldOf(mac::Api::Get().SendClass<unsigned long>("NSEvent", "modifierFlags"));
    }
    void TakeFocus() override {
        mac::Api& m = mac::Api::Get();
        mac::id window = window_ != nullptr ? m.Send<mac::id>(window_, "window") : nullptr;
        if (window != nullptr) {
            m.Send<mac::ObjBool, mac::id>(window, "makeFirstResponder:", window_);
        }
    }
    void ReturnFocus() override {
        mac::Api& m = mac::Api::Get();
        mac::id window = window_ != nullptr ? m.Send<mac::id>(window_, "window") : nullptr;
        if (window != nullptr && m.Send<mac::id>(window, "firstResponder") == window_) {
            m.Send<mac::ObjBool, mac::id>(window, "makeFirstResponder:", nullptr);
        }
    }
    void SetTitle(const wchar_t*) override {}         // a subview has no title of its own
    RECT Client() const override { return RECT{0, 0, window_ != nullptr ? width_ : 0, window_ != nullptr ? height_ : 0}; }
    /// The browser opens the page (open(1), in the background). For the checks, MULTITAP_LINK_LOG names a file the
    /// link is written to instead.
    void OpenLink(const wchar_t* url) override {
        const std::wstring log = os::Environment(L"MULTITAP_LINK_LOG");
        if (!log.empty()) {
            os::AppendLine(log, url);
            return;
        }
        const std::string address = os::Utf8(url);
        char program[] = "/usr/bin/open";
        std::vector<char> argument(address.begin(), address.end());
        argument.push_back('\0');
        char* arguments[] = {program, argument.data(), nullptr};
        pid_t child = 0;
        if (posix_spawn(&child, program, nullptr, nullptr, arguments, environ) == 0) {
            int status = 0;
            waitpid(child, &status, 0);             // open(1) hands the page to the browser and returns
        }
    }
#else
    // ---- X11: the window's size, its events, its frame -------------------------------------------------------------------
    void ResizeWindow(int width, int height) {
        if (window_ != 0 && width > 0 && height > 0 && (width != width_ || height != height_)) {
            width_ = width;
            height_ = height;
            x11::Api::Get().XResizeWindow(display_, window_, static_cast<unsigned>(width), static_cast<unsigned>(height));
            x11::Api::Get().XFlush(display_);
        }
    }
    void RepaintAll() { Invalidate(nullptr); }
    bool Dragging() const { return window_ != 0 && captured_; }

    // The host's run loop: the X connection has something to read, and the 40 ms tick.
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE HandlerQuery(void* face, const Steinberg_TUID iid, void** object) {
        if (object == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        View& view = Of<View>(face);
        Face* found = nullptr;
        if (SameId(iid, Steinberg_FUnknown_iid)) {
            found = static_cast<Face*>(face);
        } else if (SameId(iid, Steinberg_Linux_ITimerHandler_iid)) {
            found = &view.timer_;
        } else if (SameId(iid, Steinberg_Linux_IEventHandler_iid)) {
            found = &view.events_;
        }
        *object = found;
        return found != nullptr ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE HandlerHold(void*) { return 1; }      // they live as long as the View
    static void SMTG_STDMETHODCALLTYPE OnTimer(void* face) {
        View& view = Of<View>(face);
        if (view.window_ == 0) {
            return;
        }
        view.Events();                              // also where a run loop is slow to say the connection has some
        view.surface_->Tick();
        view.Paint();
    }
    static void SMTG_STDMETHODCALLTYPE OnFdIsSet(void* face, Steinberg_Linux_FileDescriptor) {
        View& view = Of<View>(face);
        view.Events();
        view.Paint();
    }

    /// What the X server has sent, handled in its order.
    void Events() {
        x11::Api& X = x11::Api::Get();
        while (display_ != nullptr && X.XPending(display_) > 0) {
            x11::XEvent event;
            X.XNextEvent(display_, &event);
            if (window_ != 0 && event.xany.window == window_) {
                Handle(event);
            }
        }
    }

    /// One event as the surface's: the same calls the Win32 messages make.
    void Handle(const x11::XEvent& event) {
        EditorSurface& surface = *surface_;
        switch (event.type) {
            case x11::Expose: {
                const RECT area = {event.xexpose.x, event.xexpose.y, event.xexpose.x + event.xexpose.width, event.xexpose.y + event.xexpose.height};
                Invalidate(&area);
                break;
            }
            case x11::ConfigureNotify:
                width_ = event.xconfigure.width;
                height_ = event.xconfigure.height;
                break;
            case x11::DestroyNotify:
                if (event.xdestroywindow.window == window_) {
                    window_ = 0;                    // gone with the host's window
                }
                break;
            case x11::ButtonPress: {
                const x11::XButtonEvent& press = event.xbutton;
                held_ = press.state;
                const bool shift = (press.state & x11::ShiftMask) != 0, control = (press.state & x11::ControlMask) != 0;
                if (press.button == x11::Button1) {
                    // X has no double click: a second press soon and near the first is one, as Windows makes it
                    const std::uint64_t now = NowMs();
                    const bool twice = now - last_press_ms_ <= kDoubleClickMs && std::abs(press.x - last_press_x_) <= 4
                                       && std::abs(press.y - last_press_y_) <= 4;
                    last_press_ms_ = twice ? 0 : now;
                    last_press_x_ = press.x;
                    last_press_y_ = press.y;
                    pressed_ = true;
                    surface.PointerDown(press.x, press.y, twice, shift, control);
                } else if (press.button == x11::Button3) {
                    surface.PointerRight(press.x, press.y);
                } else if (press.button == x11::Button4 || press.button == x11::Button5) {
                    surface.Wheel(press.x, press.y, press.button == x11::Button4 ? WHEEL_DELTA : -WHEEL_DELTA, shift);
                }
                break;
            }
            case x11::ButtonRelease:
                held_ = event.xbutton.state;
                if (event.xbutton.button == x11::Button1 && pressed_) {
                    pressed_ = false;
                    surface.PointerUp(event.xbutton.x, event.xbutton.y);
                    captured_ = false;          // the implicit grab ends with the button
                }
                break;
            case x11::MotionNotify: {
                held_ = event.xmotion.state;
                surface.PointerMoved(event.xmotion.x, event.xmotion.y, (event.xmotion.state & x11::ShiftMask) != 0);
                ShowCursor(surface.CursorAt(event.xmotion.x, event.xmotion.y));
                break;
            }
            case x11::LeaveNotify:
                if (event.xcrossing.mode == x11::NotifyNormal && !pressed_) {
                    surface.PointerLeft();
                }
                break;
            case x11::FocusOut: {
                // Not lost: the focus the pointer gave (PointerRoot) turning into this window's own when it takes the
                // keyboard for a value typed, a grab's coming and going, or a focus back here by the time this is read.
                const x11::XFocusChangeEvent& change = event.xfocus;
                x11::Window focus = 0;
                int revert = 0;
                x11::Api::Get().XGetInputFocus(display_, &focus, &revert);
                if (change.detail != x11::NotifyPointer && change.mode != x11::NotifyGrab && change.mode != x11::NotifyUngrab
                    && focus != window_) {
                    surface.FocusLost();
                }
                break;
            }
            case x11::KeyPress: {
                x11::XKeyEvent key = event.xkey;
                held_ = key.state;
                char typed[16] = {};
                x11::KeySym symbol = 0;
                const int length = x11::Api::Get().XLookupString(&key, typed, sizeof(typed) - 1, &symbol, nullptr);
                const int code = symbol == x11::XK_Return || symbol == x11::XK_KP_Enter ? kKeyReturn : symbol == x11::XK_Escape ? kKeyEscape
                               : symbol == x11::XK_BackSpace ? kKeyBack : symbol == x11::XK_Delete ? kKeyDelete : symbol == x11::XK_Up ? kKeyUp
                               : symbol == x11::XK_Down ? kKeyDown : symbol == x11::XK_Page_Up ? kKeyPageUp
                               : symbol == x11::XK_Page_Down ? kKeyPageDown : symbol == x11::XK_Home ? kKeyHome : symbol == x11::XK_End ? kKeyEnd
                               : symbol == x11::XK_Tab || symbol == x11::XK_ISO_Left_Tab ? kKeyTab
                               : symbol == x11::XK_Left ? kKeyLeft : symbol == x11::XK_Right ? kKeyRight : 0;
                // as Windows' virtual keys: a letter in capitals, a digit as it is
                wchar_t letter = 0;
                if (symbol >= 'a' && symbol <= 'z') {
                    letter = static_cast<wchar_t>(symbol - 'a' + 'A');
                } else if ((symbol >= 'A' && symbol <= 'Z') || (symbol >= '0' && symbol <= '9')) {
                    letter = static_cast<wchar_t>(symbol);
                }
                surface.WindowKey(code, letter, Held());
                const wchar_t sign = Character(symbol, typed, length);
                if (sign >= 32 && sign != 127) {
                    surface.WindowChar(sign);
                }
                break;
            }
            default:
                break;
        }
    }

    /// The character a key typed: Latin-1 as XLookupString gives it, Cyrillic and the rest by their key symbols.
    static wchar_t Character(x11::KeySym symbol, const char* typed, int length) {
        if (symbol >= 0x01000100 && symbol <= 0x0110FFFF) {
            return static_cast<wchar_t>(symbol - 0x01000000);           // Unicode key symbols
        }
        if (symbol >= 0x6a1 && symbol <= 0x6ff) {                     // Cyrillic (keysymdef.h, 0x6a1 to 0x6ff)
            static const char16_t cyrillic[] =
                u"\u0452\u0453\u0451\u0454\u0455\u0456\u0457\u0458\u0459\u045a\u045b\u045c\u0491\u045e\u045f\u2116"
                u"\u0402\u0403\u0401\u0404\u0405\u0406\u0407\u0408\u0409\u040a\u040b\u040c\u0490\u040e\u040f"
                u"\u044e\u0430\u0431\u0446\u0434\u0435\u0444\u0433\u0445\u0438\u0439\u043a\u043b\u043c\u043d\u043e"
                u"\u043f\u044f\u0440\u0441\u0442\u0443\u0436\u0432\u044c\u044b\u0437\u0448\u044d\u0449\u0447\u044a"
                u"\u042e\u0410\u0411\u0426\u0414\u0415\u0424\u0413\u0425\u0418\u0419\u041a\u041b\u041c\u041d\u041e"
                u"\u041f\u042f\u0420\u0421\u0422\u0423\u0416\u0412\u042c\u042b\u0417\u0428\u042d\u0429\u0427\u042a";
            return static_cast<wchar_t>(cyrillic[symbol - 0x6a1]);
        }
        if (length == 1) {
            return static_cast<wchar_t>(static_cast<unsigned char>(typed[0]));
        }
        return 0;
    }

    /// The cursor's shape over the window, changed only when it changes.
    void ShowCursor(Cursor shape) {
        x11::Api& X = x11::Api::Get();
        const int index = static_cast<int>(shape);
        if (index == cursor_shown_ || window_ == 0 || index < 0 || index >= 7) {
            return;
        }
        static const unsigned shapes[7] = {x11::XC_left_ptr, x11::XC_left_ptr, x11::XC_hand2, x11::XC_xterm, x11::XC_X_cursor,
                                           x11::XC_fleur, x11::XC_bottom_right_corner};
        if (cursors_[index] == 0) {
            cursors_[index] = X.XCreateFontCursor(display_, shapes[index]);
        }
        X.XDefineCursor(display_, window_, cursors_[index]);
        cursor_shown_ = index;
    }

    // ---- drawing --------------------------------------------------------------------------------------------------------

    /// What is to be drawn again, if anything: only the parts that moved when nothing else is (the tiles: meters, scope,
    /// lamp), else the whole frame; then put on the window.
    void Paint() {
        if (window_ == 0 || dirty_count_ == 0) {
            return;
        }
        RECT tiles[3];
        const int count = surface_->Tiles(tiles, 3);
        bool local = count > 0 && !dirty_all_;
        for (int d = 0; local && d < dirty_count_; ++d) {
            bool within = false;
            for (int t = 0; t < count && !within; ++t) {
                within = dirty_[d].left >= tiles[t].left && dirty_[d].top >= tiles[t].top && dirty_[d].right <= tiles[t].right
                         && dirty_[d].bottom <= tiles[t].bottom;
            }
            local = within;
        }
        dirty_count_ = 0;
        dirty_all_ = false;
        CairoCanvas& g = canvas_;
        if (local && g.Width() == width_ && g.Height() == height_ && g.Begin(width_, height_, scale_, false)) {
            for (int t = 0; t < count; ++t) {
                g.PushClip(tiles[t]);
                surface_->RenderTile(tiles[t]);
                g.PopClip();
            }
            if (g.End()) {
                for (int t = 0; t < count; ++t) {
                    Show(tiles[t]);
                }
                return;
            }
        }
        const RECT client = {0, 0, width_, height_};
        bool drawn = g.Begin(width_, height_, scale_);
        if (drawn) {
            surface_->Render(client);
            drawn = g.End();
        }
        if (!drawn) {
            surface_->LostFrame();                  // the whole frame again at the next tick
            return;
        }
        Show(client);
    }

    /// A part of the frame put on the window.
    void Show(const RECT& part) {
        x11::Api& X = x11::Api::Get();
        const unsigned char* pixels = canvas_.Pixels();
        if (pixels == nullptr || window_ == 0) {
            return;
        }
        const int screen = X.XDefaultScreen(display_);
        const x11::Visual* visual = X.XDefaultVisual(display_, screen);
        x11::XImage image = {};
        image.width = canvas_.Width();
        image.height = canvas_.Height();
        image.format = x11::ZPixmap;
        image.data = reinterpret_cast<char*>(const_cast<unsigned char*>(pixels));
        image.byte_order = x11::LSBFirst;
        image.bitmap_unit = 32;
        image.bitmap_bit_order = x11::LSBFirst;
        image.bitmap_pad = 32;
        image.depth = X.XDefaultDepth(display_, screen);
        image.bytes_per_line = canvas_.Stride();
        image.bits_per_pixel = 32;
        image.red_mask = visual->red_mask;
        image.green_mask = visual->green_mask;
        image.blue_mask = visual->blue_mask;
        if (X.XInitImage(&image) == 0) {
            return;
        }
        const int left = part.left > 0 ? part.left : 0, top = part.top > 0 ? part.top : 0;
        const int right = part.right < image.width ? part.right : image.width, bottom = part.bottom < image.height ? part.bottom : image.height;
        if (right > left && bottom > top) {
            X.XPutImage(display_, window_, gc_, &image, left, top, left, top, static_cast<unsigned>(right - left), static_cast<unsigned>(bottom - top));
            X.XFlush(display_);
        }
    }

    // ---- the platform's services to the surface (EditorHost) ------------------------------------------------------

    bool Shown() const override { return window_ != 0; }
    /// Drawn again at the end of this batch of events or at the next tick: a few parts, or all.
    void Invalidate(const RECT* area) override {
        if (window_ == 0) {
            return;
        }
        if (area == nullptr || dirty_count_ == kDirtyRoom) {
            dirty_all_ = true;
            dirty_[0] = RECT{0, 0, width_, height_};
            dirty_count_ = 1;
            return;
        }
        if (!dirty_all_) {
            dirty_[dirty_count_++] = *area;
        }
    }
    // While a button is held, X sends the pointer's events to the window it was pressed in (an implicit grab); what
    // is kept is only that a drag holds the pointer, as Windows' capture says - a click on a menu is no drag.
    void CapturePointer() override { captured_ = window_ != 0; }
    void ReleasePointer() override { captured_ = false; }
    bool WatchPointerLeaving() override { return window_ != 0; }       // LeaveNotify comes by itself
    POINT PointerAt() const override {
        POINT point = {};
        if (window_ != 0) {
            x11::Window root = 0, child = 0;
            int root_x = 0, root_y = 0, x = 0, y = 0;
            unsigned mask = 0;
            x11::Api::Get().XQueryPointer(display_, window_, &root, &child, &root_x, &root_y, &x, &y, &mask);
            point.x = x;
            point.y = y;
        }
        return point;
    }
    HeldKeys Held() const override {
        unsigned mask = held_;
        if (window_ != 0) {
            x11::Window root = 0, child = 0;
            int root_x = 0, root_y = 0, x = 0, y = 0;
            x11::Api::Get().XQueryPointer(display_, window_, &root, &child, &root_x, &root_y, &x, &y, &mask);
        }
        HeldKeys held;
        held.shift = (mask & x11::ShiftMask) != 0;
        held.control = (mask & x11::ControlMask) != 0;
        held.alt = (mask & x11::Mod1Mask) != 0;
        return held;
    }
    void TakeFocus() override {
        if (window_ != 0) {
            x11::Api::Get().XSetInputFocus(display_, window_, x11::RevertToParent, x11::CurrentTime);
            x11::Api::Get().XFlush(display_);
        }
    }
    // The keyboard goes back by itself when the user clicks elsewhere; another program's window is not ours to name.
    void ReturnFocus() override {}
    void SetTitle(const wchar_t*) override {}         // a child window has no title of its own
    RECT Client() const override { return RECT{0, 0, window_ != 0 ? width_ : 0, window_ != 0 ? height_ : 0}; }
    /// The browser opens the page (xdg-open, in the background). For the checks, MULTITAP_LINK_LOG names a file the
    /// link is written to instead.
    void OpenLink(const wchar_t* url) override {
        const std::wstring log = os::Environment(L"MULTITAP_LINK_LOG");
        if (!log.empty()) {
            os::AppendLine(log, url);
            return;
        }
        const std::string address = os::Utf8(url);
        char shell[] = "/bin/sh", option[] = "-c", program[] = "xdg-open \"$1\" > /dev/null 2>&1 &", name[] = "sh";
        std::vector<char> argument(address.begin(), address.end());
        argument.push_back('\0');
        char* arguments[] = {shell, option, program, name, argument.data(), nullptr};
        pid_t child = 0;
        if (posix_spawn(&child, "/bin/sh", nullptr, nullptr, arguments, environ) == 0) {
            int status = 0;
            waitpid(child, &status, 0);             // the shell returns at once; xdg-open goes on alone
        }
    }
#endif

    Face view_, scaling_;
    std::atomic<std::uint32_t> references_{1};
    Plugin& plugin_;
    Steinberg_IPlugFrame* frame_ = nullptr;
    bool open_ = false;                             // between attached() and removed()
    float base_scale_ = 1.0f;
    bool scale_named_ = false;                      // by the host: then its word counts, not the window's
    int told_width_ = 0, told_height_ = 0;          // the size the host was given last

    EditorState state_;
#if defined(_WIN32)
    Direct2DCanvas canvas_;                         // before the layouts, which draw in it
#elif defined(__APPLE__)
    CoreGraphicsCanvas canvas_;                     // before the layouts, which draw in it
#else
    CairoCanvas canvas_;                            // before the layouts, which draw in it
#endif
    expert::TapView<UiMode::Compact> compact_;
    expert::TapView<UiMode::Wide> wide_;
    expert::TapView<UiMode::Matrix> matrix_;
    expert::TapView<UiMode::Modern> modern_;
    expert::TapView<UiMode::Vintage> vintage_;
    EditorSurface* surface_ = nullptr;
    bool switching_ = false;
#if defined(_WIN32)
    HWND window_ = nullptr;                         // the window the host gave us a child in
    HWND focus_before_ = nullptr;                   // where the keyboard was before a typed value took it
#elif defined(__APPLE__)
    static constexpr const char* kOwnerIvar = "atavachronView";
    static constexpr int kDirtyRoom = 8;            // parts to be drawn again kept apart; more: all of it
    mac::id window_ = nullptr;                      // our NSView, a subview of the host's
    mac::CFRunLoopTimerRef timer_ = nullptr;        // the 40 ms tick on the main run loop
    int width_ = 0, height_ = 0;                    // points
    float density_ = 1.0f;                          // the screen's pixels a point (2 on a Retina screen)
    RECT dirty_[kDirtyRoom] = {};
    int dirty_count_ = 0;
    bool dirty_all_ = false;
    bool drawing_ = false;                          // inside drawRect: - parts asked for then wait for the next tick
    bool display_asked_ = false;
    bool pressed_ = false;                          // the left button is down in the view
    bool captured_ = false;                         // and a drag holds the pointer (CapturePointer)
    double wheel_rest_ = 0;                         // a trackpad's scrolling, gathered into the wheel's notches
    int cursor_shown_ = -1;
#else
    static constexpr std::uint64_t kDoubleClickMs = 400;
    static constexpr int kDirtyRoom = 8;            // parts to be drawn again kept apart; more: all of it
    x11::Display* display_ = nullptr;               // the window's own connection to the X server
    x11::Window window_ = 0;                        // ours, a child of the host's
    x11::GC gc_ = nullptr;
    Steinberg_Linux_IRunLoop* run_loop_ = nullptr;  // the host's, from its frame
    Face timer_, events_;                           // ITimerHandler and IEventHandler, for the run loop
    int width_ = 0, height_ = 0;
    RECT dirty_[kDirtyRoom] = {};
    int dirty_count_ = 0;
    bool dirty_all_ = false;
    bool pressed_ = false;                          // the left button is down in the window
    bool captured_ = false;                         // and a drag holds the pointer (CapturePointer)
    unsigned held_ = 0;                             // the modifier keys of the last event
    std::uint64_t last_press_ms_ = 0;               // the last press, for a double click
    int last_press_x_ = 0, last_press_y_ = 0;
    x11::CursorId cursors_[7] = {};
    int cursor_shown_ = -1;

  public:
    static const Steinberg_Linux_ITimerHandlerVtbl kTimerTable;
    static const Steinberg_Linux_IEventHandlerVtbl kEventTable;
#endif
};

const Steinberg_IPlugViewVtbl View::kViewTable = {
    &View::Query, &View::AddRef, &View::Release,
    &View::IsPlatformTypeSupported, &View::Attached, &View::Removed, &View::OnWheel, &View::OnKeyDown, &View::OnKeyUp,
    &View::GetSize, &View::OnSize, &View::OnFocus, &View::SetFrame, &View::CanResize, &View::CheckSizeConstraint,
};

const Steinberg_IPlugViewContentScaleSupportVtbl View::kScalingTable = {
    &View::Query, &View::AddRef, &View::Release,
    &View::SetContentScaleFactor,
};

#if !defined(_WIN32) && !defined(__APPLE__)
const Steinberg_Linux_ITimerHandlerVtbl View::kTimerTable = {
    &View::HandlerQuery, &View::HandlerHold, &View::HandlerHold,
    &View::OnTimer,
};
const Steinberg_Linux_IEventHandlerVtbl View::kEventTable = {
    &View::HandlerQuery, &View::HandlerHold, &View::HandlerHold,
    &View::OnFdIsSet,
};
#endif

Steinberg_IPlugView* SMTG_STDMETHODCALLTYPE Plugin::CreateView(void* face, Steinberg_FIDString name) {
    if (name == nullptr || std::strcmp(name, Steinberg_Vst_ViewType_kEditor) != 0) {
        return nullptr;
    }
    View* view = new (std::nothrow) View(Of<Plugin>(face));
    return view == nullptr ? nullptr : view->AsPlugView();
}


// ---- the factory: what a host asks first -----------------------------------------------------------------------------------

struct Factory {
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        if (object == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IPluginFactory_iid)
            || SameId(iid, Steinberg_IPluginFactory2_iid) || SameId(iid, Steinberg_IPluginFactory3_iid);
        *object = known ? face : nullptr;
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    // One factory, there for as long as the file is loaded: nothing to count.
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE AddRef(void*) { return 1; }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Release(void*) { return 1; }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE GetFactoryInfo(void*, Steinberg_PFactoryInfo* info) {
        if (info == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        std::memset(info, 0, sizeof(*info));
        PutText(info->vendor, kVendor);
        PutText(info->url, kSupportUrl);
        info->flags = Steinberg_PFactoryInfo_FactoryFlags_kUnicode;
        return Steinberg_kResultOk;
    }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE CountClasses(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE ClassInfo(void*, Steinberg_int32 index, Steinberg_PClassInfo* info) {
        if (index != 0 || info == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, kClassId, sizeof(Steinberg_TUID));
        info->cardinality = Steinberg_PClassInfo_ClassCardinality_kManyInstances;
        PutText(info->category, "Audio Module Class");
        PutText(info->name, kPluginName);
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE CreateInstance(void*, Steinberg_FIDString class_id, Steinberg_FIDString iid, void** object) {
        if (object == nullptr || class_id == nullptr || iid == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        *object = nullptr;
        if (!SameId(class_id, kClassId)) {
            return Steinberg_kNoInterface;
        }
        Plugin* plugin = new (std::nothrow) Plugin;
        if (plugin == nullptr) {
            return Steinberg_kOutOfMemory;
        }
        Face any = Face{nullptr, plugin};           // Query only wants to be led to the object
        const Steinberg_tresult result = Plugin::Query(&any, iid, object);
        plugin->Drop();                             // the factory's own hold: the host has the object now, or nobody
        return result;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE ClassInfo2(void*, Steinberg_int32 index, Steinberg_PClassInfo2* info) {
        if (index != 0 || info == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, kClassId, sizeof(Steinberg_TUID));
        info->cardinality = Steinberg_PClassInfo_ClassCardinality_kManyInstances;
        PutText(info->category, "Audio Module Class");
        PutText(info->name, kPluginName);
        info->classFlags = 0;                       // not "distributable": processor and controller are one object
        PutText(info->subCategories, Steinberg_Vst_PlugType_kFxDelay);
        PutText(info->vendor, kVendor);
        PutText(info->version, kVersion);
        PutText(info->sdkVersion, Steinberg_Vst_SDKVersionString);
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE ClassInfoUnicode(void*, Steinberg_int32 index, Steinberg_PClassInfoW* info) {
        if (index != 0 || info == nullptr) {
            return Steinberg_kInvalidArgument;
        }
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, kClassId, sizeof(Steinberg_TUID));
        info->cardinality = Steinberg_PClassInfo_ClassCardinality_kManyInstances;
        PutText(info->category, "Audio Module Class");
        PutText(info->name, kPluginName);
        info->classFlags = 0;
        PutText(info->subCategories, Steinberg_Vst_PlugType_kFxDelay);
        PutText(info->vendor, kVendor);
        PutText(info->version, kVersion);
        PutText(info->sdkVersion, Steinberg_Vst_SDKVersionString);
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE SetHostContext(void*, Steinberg_FUnknown*) { return Steinberg_kNotImplemented; }
};

const Steinberg_IPluginFactory3Vtbl kFactoryTable = {
    &Factory::Query, &Factory::AddRef, &Factory::Release,
    &Factory::GetFactoryInfo, &Factory::CountClasses, &Factory::ClassInfo, &Factory::CreateInstance,
    &Factory::ClassInfo2,
    &Factory::ClassInfoUnicode, &Factory::SetHostContext,
};

Face factory = Face{&kFactoryTable, nullptr};


#if defined(__APPLE__)
#include "au_wrapper.h"
#endif

}  // namespace

// ---- what the file offers a host ---------------------------------------------------------------------------------------------

extern "C" {

#if defined(_WIN32)
__declspec(dllexport) bool InitDll() { return true; }
__declspec(dllexport) bool ExitDll() { return true; }

__declspec(dllexport) Steinberg_IPluginFactory* SMTG_STDMETHODCALLTYPE GetPluginFactory() {
    return reinterpret_cast<Steinberg_IPluginFactory*>(&factory);
}

/// Not VST3's, the check program's: plug-ins and windows that have been made and not yet let go of.
__declspec(dllexport) int MultiTapObjectsAlive() { return objects_alive.load(std::memory_order_relaxed); }

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        module_handle = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
#else
#define ATAVACHRON_EXPORT __attribute__((visibility("default")))
#if defined(__APPLE__)
// macOS: the host calls bundleEntry with the bundle (a CFBundleRef) once it is loaded and bundleExit before it lets it go.
ATAVACHRON_EXPORT bool bundleEntry(void*) { return true; }
ATAVACHRON_EXPORT bool bundleExit() { return true; }
/// The Audio Unit's factory, named in the AU bundle's Info.plist: a new instance for every AU the host opens.
ATAVACHRON_EXPORT void* AtavachronAUFactory(const void*) {
    au::Unit* unit = new (std::nothrow) au::Unit();
    return unit != nullptr ? &unit->interface : nullptr;
}
#else
// Linux: the host calls ModuleEntry with the file's handle once it is loaded and ModuleExit before it lets it go.
ATAVACHRON_EXPORT bool ModuleEntry(void*) { return true; }
ATAVACHRON_EXPORT bool ModuleExit() { return true; }
#endif

ATAVACHRON_EXPORT Steinberg_IPluginFactory* GetPluginFactory() {
    return reinterpret_cast<Steinberg_IPluginFactory*>(&factory);
}

/// Not VST3's, the check program's: plug-ins and windows that have been made and not yet let go of.
ATAVACHRON_EXPORT int MultiTapObjectsAlive() { return objects_alive.load(std::memory_order_relaxed); }
#endif

}  // extern "C"
