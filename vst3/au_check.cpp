// au_check: the Audio Unit as Logic meets it - found by the system among the installed components, opened, played
// through, its window asked for - and compared with the VST3 of the same file: the same sound, to the bit. Then a new
// instance's window as the VST3's new instance draws it (U01), and in one instance the five layouts by the View menu,
// four sizes by the corner's menu and the window closed and opened ten times (U03); a project's user patch keeps the
// project's name through ClassInfo (G18); the window's view, Snap to grid's step with it, is kept in ClassInfo (R-24); one of the new
// presets in a project, and which preset plays when the window, a project and the host's Patch have spoken (NP, R-42); with Host sync
// on the tempo and the beat the host's callbacks give, as the VST3 has them of its process context (G11).
//   au_check <the VST3's binary (Atavachron.vst3/Contents/MacOS/Atavachron)> <folder for its pictures>
// Between versions (S06, U01, R03), with whichever AU is installed, through files in <exchange folder>:
//   au_check --step old1 <exchange folder>   0.6.0 installed: a new instance and a project's state (ClassInfo) recorded
//   au_check --step new <exchange folder>    the candidate installed: both compared, the candidate's state recorded
//   au_check --step old2 <exchange folder>   0.6.0 installed again: the candidate's state reopened
// The component must be installed (~/Library/Audio/Plug-Ins/Components) and the system told (build_mac.sh does both).
// macOS only; nothing of Apple's SDK: AudioToolbox and AppKit are opened at run time, as the plug-in opens them.

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-const-variable"
#endif
#include "../reference/vst3_c_api/vst3_c_api.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#include "../host/png.h"
#include "platform_mac.h"
#include "new_presets.h"

namespace {

int passed = 0, failed = 0;
void Report(bool ok, const char* format, ...) {
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", line);
    (ok ? passed : failed) += 1;
}

// ---- the AU's side: AudioToolbox --------------------------------------------------------------------------------------
using OSStatus = std::int32_t;
using AudioUnit = void*;
struct AudioComponentDescription {
    std::uint32_t componentType, componentSubType, componentManufacturer, componentFlags, componentFlagsMask;
};
struct AudioStreamBasicDescription {
    double mSampleRate;
    std::uint32_t mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel, mReserved;
};
struct AudioBuffer {
    std::uint32_t mNumberChannels, mDataByteSize;
    void* mData;
};
struct AudioBufferList {
    std::uint32_t mNumberBuffers;
    AudioBuffer mBuffers[2];
};
struct AudioTimeStamp {
    double mSampleTime;
    std::uint64_t mHostTime;
    double mRateScalar;
    std::uint64_t mWordClockTime;
    std::uint8_t mSMPTETime[24];
    std::uint32_t mFlags, mReserved;
};
using RenderCallback = OSStatus (*)(void*, std::uint32_t*, const AudioTimeStamp*, std::uint32_t, std::uint32_t, AudioBufferList*);
struct RenderCallbackStruct {
    RenderCallback proc;
    void* data;
};
struct CocoaViewInfo {
    mac::CFTypeRef bundle;
    mac::CFStringRef name;
};

struct Toolbox {
    void* (*AudioComponentFindNext)(void*, const AudioComponentDescription*) = nullptr;
    OSStatus (*AudioComponentInstanceNew)(void*, AudioUnit*) = nullptr;
    OSStatus (*AudioComponentInstanceDispose)(AudioUnit) = nullptr;
    OSStatus (*AudioUnitInitialize)(AudioUnit) = nullptr;
    OSStatus (*AudioUnitUninitialize)(AudioUnit) = nullptr;
    OSStatus (*AudioUnitSetProperty)(AudioUnit, std::uint32_t, std::uint32_t, std::uint32_t, const void*, std::uint32_t) = nullptr;
    OSStatus (*AudioUnitGetProperty)(AudioUnit, std::uint32_t, std::uint32_t, std::uint32_t, void*, std::uint32_t*) = nullptr;
    OSStatus (*AudioUnitRender)(AudioUnit, std::uint32_t*, const AudioTimeStamp*, std::uint32_t, std::uint32_t, AudioBufferList*) = nullptr;
    bool loaded = false;
    Toolbox() {
        void* library = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_NOW | RTLD_GLOBAL);
        if (library == nullptr) {
            return;
        }
        AudioComponentFindNext = reinterpret_cast<decltype(AudioComponentFindNext)>(dlsym(library, "AudioComponentFindNext"));
        AudioComponentInstanceNew = reinterpret_cast<decltype(AudioComponentInstanceNew)>(dlsym(library, "AudioComponentInstanceNew"));
        AudioComponentInstanceDispose = reinterpret_cast<decltype(AudioComponentInstanceDispose)>(dlsym(library, "AudioComponentInstanceDispose"));
        AudioUnitInitialize = reinterpret_cast<decltype(AudioUnitInitialize)>(dlsym(library, "AudioUnitInitialize"));
        AudioUnitUninitialize = reinterpret_cast<decltype(AudioUnitUninitialize)>(dlsym(library, "AudioUnitUninitialize"));
        AudioUnitSetProperty = reinterpret_cast<decltype(AudioUnitSetProperty)>(dlsym(library, "AudioUnitSetProperty"));
        AudioUnitGetProperty = reinterpret_cast<decltype(AudioUnitGetProperty)>(dlsym(library, "AudioUnitGetProperty"));
        AudioUnitRender = reinterpret_cast<decltype(AudioUnitRender)>(dlsym(library, "AudioUnitRender"));
        loaded = AudioComponentFindNext && AudioComponentInstanceNew && AudioComponentInstanceDispose && AudioUnitInitialize
                 && AudioUnitUninitialize && AudioUnitSetProperty && AudioUnitGetProperty && AudioUnitRender;
    }
};

// ---- the sound both are given: notes that die away and a burst of noise, not the same left and right -------------------
constexpr double kRate = 48000.0;
constexpr int kBlock = 512, kBlocks = 300;          // 3.2 seconds
std::vector<float> test_left, test_right;
void MakeTestSound() {
    const int frames = kBlock * kBlocks;
    test_left.assign(frames, 0.0f);
    test_right.assign(frames, 0.0f);
    std::uint32_t seed = 2026;
    for (int n = 0; n < frames; ++n) {
        const double time = n / kRate;
        double left = 0, right = 0;
        const double starts[3] = {0.05, 0.6, 1.3}, hertz[3] = {196.0, 293.66, 659.26};
        for (int k = 0; k < 3; ++k) {
            if (time >= starts[k]) {
                const double since = time - starts[k];
                const double value = 0.3 * std::sin(6.283185307179586 * hertz[k] * since) * std::exp(-5.0 * since);
                left += value * (k == 2 ? 0.2 : 1.0);
                right += value * (k == 1 ? 0.3 : 1.0);
            }
        }
        if (time >= 2.0 && time < 2.1) {
            seed = seed * 1664525u + 1013904223u;
            left += (static_cast<double>(seed >> 8) / 8388608.0 - 1.0) * 0.2;
            seed = seed * 1664525u + 1013904223u;
            right += (static_cast<double>(seed >> 8) / 8388608.0 - 1.0) * 0.2;
        }
        test_left[n] = static_cast<float>(left);
        test_right[n] = static_cast<float>(right);
    }
}
int au_block = 0;
OSStatus FeedAu(void*, std::uint32_t*, const AudioTimeStamp*, std::uint32_t, std::uint32_t frames, AudioBufferList* io) {
    const float* from[2] = {test_left.data() + au_block * kBlock, test_right.data() + au_block * kBlock};
    for (std::uint32_t c = 0; c < io->mNumberBuffers && c < 2; ++c) {
        std::memcpy(io->mBuffers[c].mData, from[c], frames * sizeof(float));
    }
    return 0;
}


// ---- what the checks between versions and of the window share --------------------------------------------------------
struct AUPreset {
    std::int32_t presetNumber;
    mac::CFStringRef presetName;
};

/// CoreFoundation's property lists, data, dictionaries and arrays, opened at run time.
struct Core {
    const void* (*CFPropertyListCreateData)(void*, const void*, long, unsigned long, void**) = nullptr;
    const void* (*CFPropertyListCreateWithData)(void*, const void*, unsigned long, long*, void**) = nullptr;
    const void* (*CFDataCreate)(void*, const std::uint8_t*, long) = nullptr;
    const std::uint8_t* (*CFDataGetBytePtr)(const void*) = nullptr;
    long (*CFDataGetLength)(const void*) = nullptr;
    const void* (*CFDictionaryGetValue)(const void*, const void*) = nullptr;
    long (*CFArrayGetCount)(const void*) = nullptr;
    const void* (*CFArrayGetValueAtIndex)(const void*, long) = nullptr;
    unsigned char (*CFStringGetCString)(const void*, char*, long, std::uint32_t) = nullptr;
    void* (*objc_autoreleasePoolPush)() = nullptr;
    void (*objc_autoreleasePoolPop)(void*) = nullptr;
    OSStatus (*AudioUnitSetParameter)(AudioUnit, std::uint32_t, std::uint32_t, std::uint32_t, float, std::uint32_t) = nullptr;
    OSStatus (*AudioUnitGetParameter)(AudioUnit, std::uint32_t, std::uint32_t, std::uint32_t, float*) = nullptr;
    void (*objc_msgSend_stret)() = nullptr;
    std::size_t (*CGImageGetWidth)(mac::CGImageRef) = nullptr;
    std::size_t (*CGImageGetHeight)(mac::CGImageRef) = nullptr;
    int (*CFRunLoopRunInMode)(mac::CFStringRef, double, mac::ObjBool) = nullptr;
    mac::CFStringRef* kCFRunLoopDefaultMode = nullptr;
    bool loaded = false;
    template <typename F>
    static void Find(F& into, const char* name) { into = reinterpret_cast<F>(dlsym(RTLD_DEFAULT, name)); }
    Core() {
        Find(CFPropertyListCreateData, "CFPropertyListCreateData");
        Find(CFPropertyListCreateWithData, "CFPropertyListCreateWithData");
        Find(CFDataCreate, "CFDataCreate");
        Find(CFDataGetBytePtr, "CFDataGetBytePtr");
        Find(CFDataGetLength, "CFDataGetLength");
        Find(CFDictionaryGetValue, "CFDictionaryGetValue");
        Find(CFArrayGetCount, "CFArrayGetCount");
        Find(CFArrayGetValueAtIndex, "CFArrayGetValueAtIndex");
        Find(CFStringGetCString, "CFStringGetCString");
        Find(objc_autoreleasePoolPush, "objc_autoreleasePoolPush");
        Find(objc_autoreleasePoolPop, "objc_autoreleasePoolPop");
        Find(AudioUnitSetParameter, "AudioUnitSetParameter");
        Find(AudioUnitGetParameter, "AudioUnitGetParameter");
        Find(objc_msgSend_stret, "objc_msgSend_stret");
        Find(CGImageGetWidth, "CGImageGetWidth");
        Find(CGImageGetHeight, "CGImageGetHeight");
        Find(CFRunLoopRunInMode, "CFRunLoopRunInMode");
        Find(kCFRunLoopDefaultMode, "kCFRunLoopDefaultMode");
        loaded = CFPropertyListCreateData && CFPropertyListCreateWithData && CFDataCreate && CFDataGetBytePtr && CFDataGetLength
                 && CFDictionaryGetValue && CFArrayGetCount && CFArrayGetValueAtIndex && CFStringGetCString && objc_autoreleasePoolPush
                 && objc_autoreleasePoolPop && AudioUnitSetParameter && AudioUnitGetParameter && CGImageGetWidth && CGImageGetHeight
                 && CFRunLoopRunInMode && kCFRunLoopDefaultMode;
    }
    void Pump(double seconds) const { CFRunLoopRunInMode(*kCFRunLoopDefaultMode, seconds, 0); }
};

using Bytes = std::vector<std::uint8_t>;

Bytes ReadFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}
bool WriteFile(const std::string& path, const void* data, std::size_t size) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(out);
}

/// The unit found among the system's components, given the test's formats and its input, initialized.
AudioUnit OpenUnit(Toolbox& t) {
    const AudioComponentDescription description{0x61756678, 0x41747663, 0x41726348, 0, 0};    // aufx Atvc ArcH
    void* found = t.AudioComponentFindNext(nullptr, &description);
    AudioUnit unit = nullptr;
    if (found == nullptr || t.AudioComponentInstanceNew(found, &unit) != 0 || unit == nullptr) {
        return nullptr;
    }
    const AudioStreamBasicDescription format{kRate, 0x6C70636D, 1u | 8u | (1u << 5), 4, 1, 4, 2, 32, 0};
    const std::uint32_t largest = kBlock;
    const RenderCallbackStruct feed{&FeedAu, nullptr};
    if (t.AudioUnitSetProperty(unit, 8, 1, 0, &format, sizeof(format)) != 0 || t.AudioUnitSetProperty(unit, 8, 2, 0, &format, sizeof(format)) != 0
        || t.AudioUnitSetProperty(unit, 14, 0, 0, &largest, sizeof(largest)) != 0 || t.AudioUnitSetProperty(unit, 23, 1, 0, &feed, sizeof(feed)) != 0
        || t.AudioUnitInitialize(unit) != 0) {
        t.AudioComponentInstanceDispose(unit);
        return nullptr;
    }
    return unit;
}
void CloseUnit(Toolbox& t, AudioUnit unit) {
    if (unit == nullptr) return;
    t.AudioUnitUninitialize(unit);
    t.AudioComponentInstanceDispose(unit);
}
/// `blocks` of the test sound through the unit, from its start; left then right, as bytes.
Bytes Render(Toolbox& t, AudioUnit unit, int blocks = kBlocks) {
    std::vector<float> left(static_cast<std::size_t>(blocks) * kBlock), right(left.size());
    bool rendered = unit != nullptr;
    for (au_block = 0; rendered && au_block < blocks; ++au_block) {
        AudioBufferList out{};
        out.mNumberBuffers = 2;
        out.mBuffers[0] = AudioBuffer{1, kBlock * 4, left.data() + au_block * kBlock};
        out.mBuffers[1] = AudioBuffer{1, kBlock * 4, right.data() + au_block * kBlock};
        AudioTimeStamp stamp{};
        stamp.mSampleTime = static_cast<double>(au_block) * kBlock;
        stamp.mFlags = 1;
        std::uint32_t flags = 0;
        rendered = t.AudioUnitRender(unit, &flags, &stamp, 0, kBlock, &out) == 0;
    }
    if (!rendered) return {};
    Bytes bytes(left.size() * 8);
    std::memcpy(bytes.data(), left.data(), left.size() * 4);
    std::memcpy(bytes.data() + left.size() * 4, right.data(), right.size() * 4);
    return bytes;
}
bool Loud(const Bytes& sound) {
    for (std::size_t at = 0; at + 4 <= sound.size(); at += 4) {
        float value = 0;
        std::memcpy(&value, sound.data() + at, 4);
        if (std::fabs(value) > 0.01f) return true;
    }
    return false;
}
/// Every parameter the unit lists, "id value" a line.
std::string Parameters(Toolbox& t, Core& c, AudioUnit unit) {
    std::uint32_t ids[64] = {};
    std::uint32_t size = sizeof(ids);
    std::string lines;
    if (t.AudioUnitGetProperty(unit, 3, 0, 0, ids, &size) != 0) return lines;
    for (std::uint32_t at = 0; at < size / 4; ++at) {
        float value = -1;
        c.AudioUnitGetParameter(unit, ids[at], 0, 0, &value);
        char line[64];
        std::snprintf(line, sizeof(line), "%u %.9g\n", ids[at], static_cast<double>(value));
        lines += line;
    }
    return lines;
}
/// The lines of `one` whose parameter `other` lists too, compared: how many there are and how many agree.
std::pair<int, int> SameParameters(const std::string& one, const std::string& other) {
    const auto split = [](const std::string& text) {
        std::vector<std::pair<unsigned, std::string>> lines;
        std::size_t at = 0;
        while (at < text.size()) {
            const std::size_t end = text.find('\n', at);
            const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
            lines.push_back({static_cast<unsigned>(std::strtoul(line.c_str(), nullptr, 10)), line});
            at = end == std::string::npos ? text.size() : end + 1;
        }
        return lines;
    };
    const auto a = split(one), b = split(other);
    int both = 0, agree = 0;
    for (const auto& line : a) {
        for (const auto& with : b) {
            if (with.first == line.first) {
                ++both;
                agree += with.second == line.second ? 1 : 0;
            }
        }
    }
    return {both, agree};
}
std::string Text(Core& c, const void* string) {
    char buffer[256] = {};
    if (string == nullptr || !c.CFStringGetCString(string, buffer, sizeof(buffer), 0x08000100 /* UTF-8 */)) return {};
    return buffer;
}
/// The factory presets the host lists: "number name" a line.
std::string Presets(Toolbox& t, Core& c, mac::Api& m, AudioUnit unit) {
    const void* array = nullptr;
    std::uint32_t size = sizeof(array);
    std::string lines;
    if (t.AudioUnitGetProperty(unit, 24, 0, 0, &array, &size) != 0 || array == nullptr) return lines;
    for (long at = 0; at < c.CFArrayGetCount(array); ++at) {
        const auto* preset = static_cast<const AUPreset*>(c.CFArrayGetValueAtIndex(array, at));
        lines += std::to_string(preset->presetNumber) + " " + Text(c, preset->presetName) + "\n";
    }
    m.CFRelease(array);
    return lines;
}
/// The presets of two such lists compared, 0.6.0's and the candidate's: the same 90 numbers in their order, each with its name, but for the four the list of
/// 0.8 calls otherwise (the author's decision 29 of 26.12.2026: Blank is 128, Loop Sampling 1 .. 3 have no number) - those by the names they had and have.
struct PresetLists {
    int numbers = 0, same = 0, renamed = 0;
    bool Right() const { return numbers == 90 && same == 86 && renamed == 4; }
};
PresetLists ComparePresets(const std::string& was, const std::string& now) {
    constexpr struct {
        int number;
        const char *was, *now;
    } kRenamed[] = {{81, "82 Blank", "128 Blank"},
                    {87, "88 Loop Sampling 1", "Loop Sampling 1"},
                    {88, "89 Loop Sampling 2", "Loop Sampling 2"},
                    {89, "90 Loop Sampling 3", "Loop Sampling 3"}};
    const auto split = [](const std::string& text) {
        std::vector<std::string> lines;
        std::istringstream stream(text);
        for (std::string line; std::getline(stream, line);) lines.push_back(line);
        return lines;
    };
    const std::vector<std::string> before = split(was), after = split(now);
    PresetLists found;
    if (before.size() != 90 || after.size() != 90) return found;
    for (int at = 0; at < 90; ++at) {
        const std::string number = std::to_string(at) + " ";
        const std::string &there = before[static_cast<std::size_t>(at)], &here = after[static_cast<std::size_t>(at)];
        if (there.compare(0, number.size(), number) != 0 || here.compare(0, number.size(), number) != 0) continue;
        ++found.numbers;
        const auto* other = std::find_if(std::begin(kRenamed), std::end(kRenamed), [at](const auto& one) { return one.number == at; });
        if (other != std::end(kRenamed)) found.renamed += there == number + other->was && here == number + other->now ? 1 : 0;
        else found.same += here == there && here.size() > number.size() ? 1 : 0;
    }
    return found;
}
std::string PresentPreset(Toolbox& t, Core& c, mac::Api& m, AudioUnit unit) {
    AUPreset preset{-1, nullptr};
    std::uint32_t size = sizeof(preset);
    if (t.AudioUnitGetProperty(unit, 36, 0, 0, &preset, &size) != 0) return {};
    const std::string line = std::to_string(preset.presetNumber) + " " + Text(c, preset.presetName);
    if (preset.presetName != nullptr) m.CFRelease(preset.presetName);
    return line;
}
/// The project's state as the host keeps it: ClassInfo as an XML property list.
Bytes TakeState(Toolbox& t, Core& c, mac::Api& m, AudioUnit unit) {
    const void* info = nullptr;
    std::uint32_t size = sizeof(info);
    if (t.AudioUnitGetProperty(unit, 0, 0, 0, &info, &size) != 0 || info == nullptr) return {};
    const void* data = c.CFPropertyListCreateData(nullptr, info, 100 /* XML */, 0, nullptr);
    Bytes bytes;
    if (data != nullptr) {
        bytes.assign(c.CFDataGetBytePtr(data), c.CFDataGetBytePtr(data) + c.CFDataGetLength(data));
        m.CFRelease(data);
    }
    m.CFRelease(info);
    return bytes;
}
bool GiveState(Toolbox& t, Core& c, mac::Api& m, AudioUnit unit, const Bytes& plist) {
    const void* data = c.CFDataCreate(nullptr, plist.data(), static_cast<long>(plist.size()));
    const void* info = data != nullptr ? c.CFPropertyListCreateWithData(nullptr, data, 0, nullptr, nullptr) : nullptr;
    const bool given = info != nullptr && t.AudioUnitSetProperty(unit, 0, 0, 0, &info, sizeof(info)) == 0;
    if (info != nullptr) m.CFRelease(info);
    if (data != nullptr) m.CFRelease(data);
    return given;
}
/// One entry of a state's dictionary, as bytes (the plug-in's own state: "data").
Bytes StateEntry(Core& c, mac::Api& m, const Bytes& plist, const char* key) {
    const void* data = c.CFDataCreate(nullptr, plist.data(), static_cast<long>(plist.size()));
    const void* info = data != nullptr ? c.CFPropertyListCreateWithData(nullptr, data, 0, nullptr, nullptr) : nullptr;
    Bytes bytes;
    if (info != nullptr) {
        const mac::String name(key);
        const void* entry = c.CFDictionaryGetValue(info, name.get());
        if (entry != nullptr) bytes.assign(c.CFDataGetBytePtr(entry), c.CFDataGetBytePtr(entry) + c.CFDataGetLength(entry));
        m.CFRelease(info);
    }
    if (data != nullptr) m.CFRelease(data);
    return bytes;
}
/// Bytes as base64, as a property list keeps <data>.
std::string Base64(const Bytes& bytes) {
    static const char* letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    for (std::size_t at = 0; at < bytes.size(); at += 3) {
        const std::uint32_t word = static_cast<std::uint32_t>(bytes[at]) << 16 | (at + 1 < bytes.size() ? bytes[at + 1] << 8 : 0)
                                   | (at + 2 < bytes.size() ? bytes[at + 2] : 0);
        text += letters[(word >> 18) & 63];
        text += letters[(word >> 12) & 63];
        text += at + 1 < bytes.size() ? letters[(word >> 6) & 63] : '=';
        text += at + 2 < bytes.size() ? letters[word & 63] : '=';
    }
    return text;
}

/// A state's XML property list with the <data> of `key` replaced by `value` - or, with `value` null, the key and its
/// data taken out. Empty when the key is not there.
Bytes WithData(const Bytes& plist, const char* key, const Bytes* value) {
    std::string text(plist.begin(), plist.end());
    const std::string tag = std::string("<key>") + key + "</key>";
    const std::size_t at = text.find(tag);
    if (at == std::string::npos) return {};
    const std::size_t open = text.find("<data>", at), close = text.find("</data>", at);
    if (open == std::string::npos || close == std::string::npos || close < open) return {};
    text = value != nullptr ? text.substr(0, open + 6) + Base64(*value) + text.substr(close) : text.substr(0, at) + text.substr(close + 7);
    return Bytes(text.begin(), text.end());
}

// ---- a project put together from the description of the state (multitap_vst3.cpp, "what a project keeps") -----------------
void PutNumber(Bytes& bytes, std::uint32_t number) {
    for (int byte = 0; byte < 4; ++byte) bytes.push_back(static_cast<std::uint8_t>(number >> (8 * byte)));
}
void PutFloat(Bytes& bytes, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    PutNumber(bytes, bits);
}
/// A preset's edit: its number, the patch, its tempo, and the notes of TIME, TAP and SPEED of each line by their places in the list, 0 for none.
Bytes EditBytes(int number, const ud::Patch& patch, float bpm, const std::array<std::uint8_t, 24>& notes = {}) {
    Bytes record;
    PutNumber(record, static_cast<std::uint32_t>(number));
    for (const ud::BandParams& band : patch.band) {
        for (const int choice : {band.on ? 1 : 0, band.input_on ? 1 : 0, static_cast<int>(band.connect), band.phase_reverse ? 1 : 0,
                                 static_cast<int>(band.group_first), static_cast<int>(band.group_last), static_cast<int>(band.sync), static_cast<int>(band.wave)}) {
            record.push_back(static_cast<std::uint8_t>(choice));
        }
        for (const float knob : {band.time_ms, band.low_cut, band.high_cut, band.feedback, band.tap, band.speed, band.depth, band.pan, band.level}) PutFloat(record, knob);
    }
    for (const float level : {patch.effect_level, patch.direct_level, patch.direct_pan}) PutFloat(record, level);
    PutNumber(record, 1);                           // the dry sound through the engine
    PutFloat(record, patch.level_db);
    PutFloat(record, bpm);
    record.insert(record.end(), notes.begin(), notes.end());
    return record;
}
constexpr std::size_t kEditsAt = 24 + 4 + 8 * 20;   // the head, the controls; then the bytes of an edit, how many, each
/// Whether a new instance's state is what ProjectOf takes it for: 011, nothing edited, no names, and of the settings Host sync alone, the last number.
bool LaidOut(const Bytes& plain) { return plain.size() == kEditsAt + 8 + 8 + 4 + 4 && plain[8] == 11; }
/// A new instance's state (LaidOut) with another preset chosen, one edit when there is one, and Host sync as given.
Bytes ProjectOf(const Bytes& plain, int number, const Bytes& edit = {}, bool host_sync = false) {
    Bytes state = plain;
    state[8] = static_cast<std::uint8_t>(number & 0xFF);
    state[9] = static_cast<std::uint8_t>(number >> 8);
    state[state.size() - 4] = host_sync ? 1 : 0;
    if (!edit.empty()) {
        state[kEditsAt + 4] = 1;
        state.insert(state.begin() + static_cast<std::ptrdiff_t>(kEditsAt + 8), edit.begin(), edit.end());
    }
    return state;
}

// ---- what the host says of the tempo (G11): to the AU by its host's callbacks, to the VST3 in the process context ----------
/// A song in 4/4, rolling: the tempo and the beat at the start of each block of the test sound.
struct Song {
    std::vector<double> bpm, beat;
    explicit Song(const std::vector<std::pair<int, double>>& tempos, double first_beat = 0.0) {       // from each block on, that tempo
        double at = first_beat;
        for (int block = 0; block < kBlocks; ++block) {
            double now = tempos.front().second;
            for (const auto& one : tempos) now = block >= one.first ? one.second : now;
            bpm.push_back(now);
            beat.push_back(at);
            at += static_cast<double>(kBlock) / kRate * now / 60.0;
        }
    }
    double Downbeat(int block) const { return 4.0 * std::floor(beat[static_cast<std::size_t>(block)] / 4.0); }
};
/// kAudioUnitProperty_HostCallbacks (27), of the song at the block Render plays.
struct SongCallbacks {
    const Song* song;
    OSStatus (*beat_and_tempo)(void*, double*, double*) = [](void* data, double* beat, double* tempo) -> OSStatus {
        const Song& song = *static_cast<const Song*>(data);
        *beat = song.beat[static_cast<std::size_t>(au_block)];
        *tempo = song.bpm[static_cast<std::size_t>(au_block)];
        return 0;
    };
    OSStatus (*time_location)(void*, std::uint32_t*, float*, std::uint32_t*, double*) =
        [](void* data, std::uint32_t* to_next_beat, float* numerator, std::uint32_t* denominator, double* downbeat) -> OSStatus {
        *to_next_beat = 0;
        *numerator = 4.0f;
        *denominator = 4;
        *downbeat = static_cast<const Song*>(data)->Downbeat(au_block);
        return 0;
    };
    OSStatus (*transport)(void*, std::uint8_t*, std::uint8_t*, double*, std::uint8_t*, double*, double*) =
        [](void*, std::uint8_t* playing, std::uint8_t* changed, double* sample, std::uint8_t* cycling, double* cycle_from, double* cycle_to) -> OSStatus {
        *playing = 1;
        *changed = 0;
        *sample = static_cast<double>(au_block) * kBlock;
        *cycling = 0;
        *cycle_from = *cycle_to = 0.0;
        return 0;
    };
    void* transport2 = nullptr;
};
/// A state for the VST3 to read: of IBStream what that takes.
struct StateStream {
    const Steinberg_IBStreamVtbl* table = &kTable;
    const Bytes& bytes;
    std::int64_t at = 0;
    explicit StateStream(const Bytes& state) : bytes(state) {}
    Steinberg_IBStream* AsStream() { return reinterpret_cast<Steinberg_IBStream*>(this); }
    static StateStream& Of(void* face) { return *static_cast<StateStream*>(face); }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void*, const Steinberg_TUID, void** object) {
        *object = nullptr;
        return Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Hold(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Read(void* face, void* buffer, Steinberg_int32 count, Steinberg_int32* done) {
        StateStream& stream = Of(face);
        const std::int64_t left = static_cast<std::int64_t>(stream.bytes.size()) - stream.at;
        const std::int64_t taken = std::max<std::int64_t>(0, std::min<std::int64_t>(count, left));
        if (taken > 0) std::memcpy(buffer, stream.bytes.data() + stream.at, static_cast<std::size_t>(taken));
        stream.at += taken;
        if (done != nullptr) *done = static_cast<Steinberg_int32>(taken);
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Write(void*, void*, Steinberg_int32, Steinberg_int32*) { return Steinberg_kResultFalse; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Seek(void* face, Steinberg_int64 to, Steinberg_int32 mode, Steinberg_int64* result) {
        StateStream& stream = Of(face);
        const std::int64_t from = mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekSet ? 0
                                  : mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekCur ? stream.at : static_cast<std::int64_t>(stream.bytes.size());
        stream.at = std::max<std::int64_t>(0, from + to);
        if (result != nullptr) *result = stream.at;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Tell(void* face, Steinberg_int64* at) {
        *at = Of(face).at;
        return Steinberg_kResultOk;
    }
    static const Steinberg_IBStreamVtbl kTable;
};
const Steinberg_IBStreamVtbl StateStream::kTable = {&StateStream::Query, &StateStream::Hold, &StateStream::Hold, &StateStream::Read,
                                                    &StateStream::Write, &StateStream::Seek, &StateStream::Tell};
/// The test sound through a new VST3 given a project's state once it runs, as the AU's wrapper gives it; left then right, as bytes. `song` null: the host says
/// nothing of the tempo.
Bytes RenderVst3(Steinberg_IPluginFactory* factory, const Bytes& state, const Song* song) {
    Steinberg_PClassInfo info{};
    void* object = nullptr;
    if (factory == nullptr || factory->lpVtbl->getClassInfo(factory, 0, &info) != Steinberg_kResultOk
        || factory->lpVtbl->createInstance(factory, info.cid, Steinberg_Vst_IComponent_iid, &object) != Steinberg_kResultOk) {
        return {};
    }
    auto* component = static_cast<Steinberg_Vst_IComponent*>(object);
    component->lpVtbl->initialize(component, nullptr);
    component->lpVtbl->queryInterface(component, Steinberg_Vst_IAudioProcessor_iid, &object);
    auto* processor = static_cast<Steinberg_Vst_IAudioProcessor*>(object);
    component->lpVtbl->queryInterface(component, Steinberg_Vst_IEditController_iid, &object);
    auto* controller = static_cast<Steinberg_Vst_IEditController*>(object);
    Steinberg_Vst_SpeakerArrangement in = Steinberg_Vst_SpeakerArr_kStereo, out = Steinberg_Vst_SpeakerArr_kStereo;
    Steinberg_Vst_ProcessSetup setup{};
    setup.processMode = Steinberg_Vst_ProcessModes_kRealtime;
    setup.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    setup.maxSamplesPerBlock = kBlock;
    setup.sampleRate = kRate;
    processor->lpVtbl->setBusArrangements(processor, &in, 1, &out, 1);
    processor->lpVtbl->setupProcessing(processor, &setup);
    component->lpVtbl->setActive(component, 1);
    processor->lpVtbl->setProcessing(processor, 1);
    StateStream stream(state);
    const bool given = component->lpVtbl->setState(component, stream.AsStream()) == Steinberg_kResultOk;
    stream.at = 0;
    controller->lpVtbl->setComponentState(controller, stream.AsStream());
    std::vector<float> in_left(kBlock), in_right(kBlock), left(test_left.size()), right(test_right.size());
    for (int block = 0; block < kBlocks; ++block) {
        const std::size_t at = static_cast<std::size_t>(block) * kBlock;
        std::memcpy(in_left.data(), test_left.data() + at, kBlock * sizeof(float));
        std::memcpy(in_right.data(), test_right.data() + at, kBlock * sizeof(float));
        float* ins[2] = {in_left.data(), in_right.data()};
        float* outs[2] = {left.data() + at, right.data() + at};
        Steinberg_Vst_AudioBusBuffers in_bus{}, out_bus{};
        in_bus.numChannels = out_bus.numChannels = 2;
        in_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = ins;
        out_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = outs;
        Steinberg_Vst_ProcessContext context{};
        context.sampleRate = kRate;
        context.projectTimeSamples = static_cast<Steinberg_int64>(at);
        if (song != nullptr) {
            context.tempo = song->bpm[static_cast<std::size_t>(block)];
            context.projectTimeMusic = song->beat[static_cast<std::size_t>(block)];
            context.barPositionMusic = song->Downbeat(block);
            context.timeSigNumerator = 4;
            context.timeSigDenominator = 4;
            context.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying | Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid
                            | Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid | Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid
                            | Steinberg_Vst_ProcessContext_StatesAndFlags_kBarPositionValid;
        }
        Steinberg_Vst_ProcessData data{};
        data.processMode = Steinberg_Vst_ProcessModes_kRealtime;
        data.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        data.numSamples = kBlock;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &in_bus;
        data.outputs = &out_bus;
        data.processContext = &context;
        processor->lpVtbl->process(processor, &data);
    }
    processor->lpVtbl->setProcessing(processor, 0);
    component->lpVtbl->setActive(component, 0);
    component->lpVtbl->terminate(component);
    controller->lpVtbl->release(controller);
    processor->lpVtbl->release(processor);
    component->lpVtbl->release(component);
    if (!given) return {};
    Bytes bytes(left.size() * 8);
    std::memcpy(bytes.data(), left.data(), left.size() * 4);
    std::memcpy(bytes.data() + left.size() * 4, right.data(), right.size() * 4);
    return bytes;
}

std::uint32_t Bypassed(Toolbox& t, AudioUnit unit) {
    std::uint32_t on = 7;
    std::uint32_t size = sizeof(on);
    t.AudioUnitGetProperty(unit, 21, 0, 0, &on, &size);
    return on;
}
/// G11's projects, of a new instance's state: Host sync on.
std::vector<Bytes> SyncedProjects(const Bytes& plain) {
    ud::Patch swirl = ud::BlankPatch();
    ud::BandParams& line = swirl.band[0];
    line.on = true;
    line.time_ms = 20.0f;
    line.speed = 4.0f;
    line.depth = 8.0f;
    line.level = 10.0f;
    std::array<std::uint8_t, 24> notes = {};
    notes[16] = 7;                                  // SPEED of line 1 on 1/4, the list's seventh
    return {ProjectOf(plain, 732, {}, true), ProjectOf(plain, 713, {}, true), ProjectOf(plain, 721, {}, true), ProjectOf(plain, 11, EditBytes(11, swirl, 120.0f, notes), true)};
}
/// G11's songs: five of one tempo, one of three, and the third again from another beat.
constexpr std::size_t kSteadySongs = 5;
std::vector<Song> SongsOfG11() {
    return {Song({{0, 60.0}}), Song({{0, 90.0}}), Song({{0, 120.0}}), Song({{0, 150.0}}), Song({{0, 180.0}}), Song({{0, 90.0}, {100, 150.0}, {200, 70.0}}), Song({{0, 120.0}}, 2.5)};
}
/// The test sound itself, as Render puts it: what a unit bypassed from its start gives.
Bytes InputSound(int blocks = kBlocks) {
    const std::size_t frames = static_cast<std::size_t>(blocks) * kBlock;
    Bytes bytes(frames * 8);
    std::memcpy(bytes.data(), test_left.data(), frames * 4);
    std::memcpy(bytes.data() + frames * 4, test_right.data(), frames * 4);
    return bytes;
}

// ---- the window: pictures and clicks ---------------------------------------------------------------------------------
struct Pixels {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgb;
    unsigned At(int x, int y) const {
        const std::uint8_t* p = rgb.data() + (static_cast<std::size_t>(y) * width + x) * 3;
        return static_cast<unsigned>(p[0]) << 16 | static_cast<unsigned>(p[1]) << 8 | p[2];
    }
};
mac::CGRect FrameOf(mac::Api& m, Core& c, mac::id view) {
#if defined(__x86_64__)
    mac::CGRect frame{};
    using Method = void (*)(mac::CGRect*, mac::id, mac::SEL);
    reinterpret_cast<Method>(c.objc_msgSend_stret)(&frame, view, m.sel_registerName("frame"));
    return frame;
#else
    (void)c;
    return m.Send<mac::CGRect>(view, "frame");
#endif
}
/// A view drawn into a bitmap by AppKit itself (cacheDisplayInRect:).
Pixels Snap(mac::Api& m, Core& c, mac::id view) {
    Pixels shot;
    if (view == nullptr) return shot;
    const mac::CGRect frame = FrameOf(m, c, view);
    const mac::CGRect bounds{{0, 0}, {frame.size.width, frame.size.height}};
    if (bounds.size.width < 1 || bounds.size.height < 1) return shot;
    mac::id rep = m.Send<mac::id, mac::CGRect>(view, "bitmapImageRepForCachingDisplayInRect:", bounds);
    if (rep == nullptr) return shot;
    m.Send<void, mac::CGRect, mac::id>(view, "cacheDisplayInRect:toBitmapImageRep:", bounds, rep);
    mac::CGImageRef image = m.Send<mac::CGImageRef>(rep, "CGImage");
    if (image == nullptr) return shot;
    shot.width = static_cast<int>(c.CGImageGetWidth(image));
    shot.height = static_cast<int>(c.CGImageGetHeight(image));
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(shot.width) * shot.height * 4);
    mac::CGColorSpaceRef space = m.CGColorSpaceCreateWithName(*m.kCGColorSpaceSRGB);
    mac::CGContextRef into = m.CGBitmapContextCreate(rgba.data(), shot.width, shot.height, 8, static_cast<std::size_t>(shot.width) * 4, space, 1);
    m.CGContextDrawImage(into, mac::CGRect{{0, 0}, {double(shot.width), double(shot.height)}}, image);
    m.CGContextRelease(into);
    m.CGColorSpaceRelease(space);
    shot.rgb.resize(static_cast<std::size_t>(shot.width) * shot.height * 3);
    for (std::size_t i = 0; i < static_cast<std::size_t>(shot.width) * shot.height; ++i) {
        shot.rgb[i * 3] = rgba[i * 4];
        shot.rgb[i * 3 + 1] = rgba[i * 4 + 1];
        shot.rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }
    return shot;
}
/// Something is drawn: many colours, and the paper does not cover nearly all of it.
bool Drawn(const Pixels& shot) {
    if (shot.width == 0) return false;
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
/// The share of the pixels two pictures differ in (all when their sizes differ).
double Apart(const Pixels& one, const Pixels& other) {
    if (one.width != other.width || one.height != other.height || one.width == 0) return 1.0;
    std::size_t changed = 0;
    for (std::size_t at = 0; at + 2 < one.rgb.size(); at += 3) {
        changed += one.rgb[at] != other.rgb[at] || one.rgb[at + 1] != other.rgb[at + 1] || one.rgb[at + 2] != other.rgb[at + 2] ? 1 : 0;
    }
    return static_cast<double>(changed) / (static_cast<double>(one.width) * one.height);
}
/// A mouse event into `window` at a point of its content (y down), as AppKit sends a user's.
void Mouse(mac::Api& m, mac::id window, double content_height, unsigned long type, int x, int y, long clicks, double& clock) {
    clock += 0.05;
    const long number = m.Send<long>(window, "windowNumber");
    const bool up = type == 2 || type == 4;
    mac::id event = m.SendClass<mac::id, unsigned long, mac::CGPoint, unsigned long, double, long, mac::id, long, long, float>(
        "NSEvent", "mouseEventWithType:location:modifierFlags:timestamp:windowNumber:context:eventNumber:clickCount:pressure:",
        type, mac::CGPoint{x + 0.5, content_height - y - 0.5}, 0ul, clock, number, nullptr, 0, clicks, up ? 0.0f : 1.0f);
    m.Send<void, mac::id>(window, "sendEvent:", event);
}

/// A key into `window`, down and up, as AppKit sends a user's: `characters` and the key's code.
void Key(mac::Api& m, mac::id window, const char* characters, unsigned short code, double& clock) {
    const mac::String typed(characters);
    clock += 0.05;
    const long number = m.Send<long>(window, "windowNumber");
    for (unsigned long type : {10ul, 11ul}) {       // NSEventTypeKeyDown, NSEventTypeKeyUp
        mac::id event = m.SendClass<mac::id, unsigned long, mac::CGPoint, unsigned long, double, long, mac::id, mac::id, mac::id,
                                    mac::ObjBool, unsigned short>(
            "NSEvent", "keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:charactersIgnoringModifiers:isARepeat:keyCode:",
            type, mac::CGPoint{0, 0}, 0ul, clock, number, nullptr, const_cast<void*>(typed.get()), const_cast<void*>(typed.get()), 0, code);
        m.Send<void, mac::id>(window, "sendEvent:", event);
    }
}
int VisibleWindows(mac::Api& m) {
    mac::id application = m.SendClass<mac::id>("NSApplication", "sharedApplication");
    mac::id windows = m.Send<mac::id>(application, "windows");
    const unsigned long count = windows != nullptr ? m.Send<unsigned long>(windows, "count") : 0;
    int visible = 0;
    for (unsigned long at = 0; at < count; ++at) {
        visible += m.Send<mac::ObjBool>(m.Send<mac::id, unsigned long>(windows, "objectAtIndex:", at), "isVisible") ? 1 : 0;
    }
    return visible;
}

/// S06, U01 and R03 between 0.6.0 and the candidate, each step with the AU that is installed. The user bank
/// (MULTITAP_USER_BANK) holds U1 = 511 named "Bank U1"; no step may write it.
int Step(const std::string& step, const std::string& folder) {
    mac::Api& m = mac::Api::Get();
    Toolbox t;
    Core c;
    if (!m.loaded || !t.loaded || !c.loaded) {
        Report(false, "AudioToolbox, CoreFoundation and AppKit to check the AU with");
        return 1;
    }
    MakeTestSound();
    const char* bank_path = std::getenv("MULTITAP_USER_BANK");
    const Bytes bank_before = bank_path != nullptr ? ReadFile(bank_path) : Bytes();
    const auto put = [&](const char* name, const Bytes& bytes) { WriteFile(folder + "/" + name, bytes.data(), bytes.size()); };
    const auto put_text = [&](const char* name, const std::string& text) { WriteFile(folder + "/" + name, text.data(), text.size()); };
    const auto get = [&](const char* name) { return ReadFile(folder + "/" + name); };
    const auto get_text = [&](const char* name) {
        const Bytes bytes = get(name);
        return std::string(bytes.begin(), bytes.end());
    };
    if (step == "old1") {
        // A new instance: its parameters, sound, presets.
        AudioUnit unit = OpenUnit(t);
        const std::string fresh_parameters = unit != nullptr ? Parameters(t, c, unit) : std::string();
        const Bytes fresh_sound = Render(t, unit);
        const std::string presets = unit != nullptr ? Presets(t, c, m, unit) : std::string();
        CloseUnit(t, unit);
        put_text("new.params", fresh_parameters);
        put("new.render", fresh_sound);
        put_text("presets.txt", presets);
        // A project: U1 (the bank's), Controls 1 and 4, Expression; then the same bypassed.
        unit = OpenUnit(t);
        bool made = unit != nullptr && c.AudioUnitSetParameter(unit, 0, 0, 0, 90.0f, 0) == 0 && c.AudioUnitSetParameter(unit, 3, 0, 0, 0.25f, 0) == 0
                    && c.AudioUnitSetParameter(unit, 6, 0, 0, 0.75f, 0) == 0 && c.AudioUnitSetParameter(unit, 11, 0, 0, 0.6f, 0) == 0;
        Render(t, unit, 20);
        const Bytes state_a = unit != nullptr ? TakeState(t, c, m, unit) : Bytes();
        const std::uint32_t on = 1;
        made = made && t.AudioUnitSetProperty(unit, 21, 0, 0, &on, sizeof(on)) == 0;
        Render(t, unit, 4);
        const Bytes state_b = unit != nullptr ? TakeState(t, c, m, unit) : Bytes();
        CloseUnit(t, unit);
        put("a.plist", state_a);
        put("b.plist", state_b);
        // A as a project reopens it in this version.
        unit = OpenUnit(t);
        const bool given = unit != nullptr && GiveState(t, c, m, unit, state_a);
        const std::string parameters = given ? Parameters(t, c, unit) : std::string();
        const std::string present = given ? PresentPreset(t, c, m, unit) : std::string();
        const Bytes sound = given ? Render(t, unit) : Bytes();
        CloseUnit(t, unit);
        put_text("a.params", parameters);
        put_text("a.preset", present);
        put("a.render", sound);
        Report(!fresh_parameters.empty() && Loud(fresh_sound) && !presets.empty(),
               "0.6.0's AU, a new instance recorded: its parameters, 3.2 s of its sound, its %zu factory presets",
               static_cast<std::size_t>(std::count(presets.begin(), presets.end(), '\n')));
        // A state given back names the preset by the state's own name (the wrapper's number for it: -1).
        Report(made && !state_a.empty() && !state_b.empty() && given && Loud(sound) && present.find("U1 Bank U1") != std::string::npos,
               "0.6.0's AU, a project recorded: U1 chosen, Control 1 at 0.25, Control 4 at 0.75, Expression at 0.6 (ClassInfo %zu bytes), the same "
               "bypassed; reopened in 0.6.0 it shows \"%s\" and plays", state_a.size(), present.c_str());
    } else if (step == "new") {
        // U01: a new instance as 0.6.0's.
        AudioUnit unit = OpenUnit(t);
        const std::string fresh_parameters = unit != nullptr ? Parameters(t, c, unit) : std::string();
        const Bytes fresh_sound = Render(t, unit);
        const std::string presets = unit != nullptr ? Presets(t, c, m, unit) : std::string();
        CloseUnit(t, unit);
        const auto fresh_same = SameParameters(get_text("new.params"), fresh_parameters);
        Report(fresh_same.first >= 11 && fresh_same.first == fresh_same.second && fresh_sound == get("new.render") && Loud(fresh_sound),
               "U01 AU: a new instance as 0.6.0's - the %d parameters 0.6.0 has (patch, LEVEL, the controls, Expression) %d the same, "
               "the same bits of sound (%d)", fresh_same.first, fresh_same.second, fresh_sound == get("new.render"));
        // The list of factory presets - and what compares it: the same list with one name, one number or one of the four renamed wrong is refused.
        const std::string presets_there = get_text("presets.txt");
        const PresetLists lists = ComparePresets(presets_there, presets);
        const auto refused = [&](const std::string& line, const std::string& wrong) {
            std::string list = "\n" + presets;
            const std::size_t at = list.find("\n" + line);
            if (at == std::string::npos) return 0;
            return ComparePresets(presets_there, list.replace(at + 1, line.size(), wrong).substr(1)).Right() ? 0 : 1;
        };
        const int refusals = refused("10 ", "10 x") + refused("20 ", "21 ") + refused("81 128 Blank", "81 82 Blank");
        Report(lists.Right() && refusals == 3,
               "S06 AU: the factory presets the host lists beside 0.6.0's - the same numbers in the same order %d/90, the same names %d/86, the four the list of "
               "0.8 calls otherwise as it has them, 128 Blank and Loop Sampling 1 .. 3 without a number, %d/4; the list with a name, a number or one of the "
               "four wrong is refused (%d/3)", lists.numbers, lists.same, lists.renamed, refusals);
        // S06: 0.6.0's project reopened.
        const Bytes state_a = get("a.plist");
        unit = OpenUnit(t);
        const bool given = unit != nullptr && GiveState(t, c, m, unit, state_a);
        const std::string parameters = given ? Parameters(t, c, unit) : std::string();
        const std::string present = given ? PresentPreset(t, c, m, unit) : std::string();
        const Bytes resaved = given ? TakeState(t, c, m, unit) : Bytes();
        const Bytes sound = given ? Render(t, unit) : Bytes();
        CloseUnit(t, unit);
        put("a-rc.plist", resaved);
        const auto same = SameParameters(get_text("a.params"), parameters);
        const bool same_state = !resaved.empty() && StateEntry(c, m, resaved, "data") == StateEntry(c, m, state_a, "data")
                                && StateEntry(c, m, resaved, "atavachron-parameters") == StateEntry(c, m, state_a, "atavachron-parameters");
        Report(given && same.first >= 11 && same.first == same.second && present == get_text("a.preset") && sound == get("a.render") && Loud(sound),
               "S06 AU: 0.6.0's project (U1, Controls 1 and 4, Expression) given by ClassInfo - the %d parameters %d as in 0.6.0, the preset "
               "shown \"%s\" as in 0.6.0 (%d), the bits 0.6.0 played (%d)", same.first, same.second, present.c_str(),
               present == get_text("a.preset"), sound == get("a.render"));
        Report(same_state, "S06 AU: saved again by the candidate, the project holds the same state - the plug-in's bytes and the "
               "parameters a host keeps - as 0.6.0 saved");
        // The same project bypassed.
        unit = OpenUnit(t);
        const bool given_b = unit != nullptr && GiveState(t, c, m, unit, get("b.plist"));
        const std::uint32_t bypass = given_b ? Bypassed(t, unit) : 7;
        const Bytes through = given_b ? Render(t, unit) : Bytes();
        CloseUnit(t, unit);
        Report(given_b && bypass == 1 && through == InputSound(),
               "S06 AU: the same project bypassed - the host is told the bypass is on (%u), the input comes out to the bit", bypass);
        // Saved by the candidate and reopened by it.
        unit = OpenUnit(t);
        const bool again = unit != nullptr && GiveState(t, c, m, unit, resaved);
        const std::string parameters_again = again ? Parameters(t, c, unit) : std::string();
        const Bytes sound_again = again ? Render(t, unit) : Bytes();
        CloseUnit(t, unit);
        Report(again && parameters_again == parameters && sound_again == sound,
               "S06 AU: the candidate's own save reopened in the candidate - the same parameters and bits");
        Report(bank_path != nullptr && !bank_before.empty() && ReadFile(bank_path) == bank_before,
               "S06 AU: the user bank (%s) byte for byte as it was", bank_path != nullptr ? bank_path : "not set");
    } else if (step == "old2") {
        // R03: the candidate's project back in 0.6.0.
        AudioUnit unit = OpenUnit(t);
        const bool given = unit != nullptr && GiveState(t, c, m, unit, get("a-rc.plist"));
        const std::string parameters = given ? Parameters(t, c, unit) : std::string();
        const std::string present = given ? PresentPreset(t, c, m, unit) : std::string();
        const Bytes sound = given ? Render(t, unit) : Bytes();
        CloseUnit(t, unit);
        Report(given && parameters == get_text("a.params") && present == get_text("a.preset") && sound == get("a.render") && Loud(sound),
               "R03 AU rolled back: the candidate's save of 0.6.0's project reopened in 0.6.0 - its parameters, preset \"%s\" and bits as "
               "0.6.0's own", present.c_str());
        Report(bank_path != nullptr && !bank_before.empty() && ReadFile(bank_path) == bank_before,
               "R03 AU: the user bank (%s) byte for byte as it was", bank_path != nullptr ? bank_path : "not set");
    } else {
        Report(false, "--step old1, new or old2");
    }
    std::printf("%d checks passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace

int main(int count, char** arguments) {
    if (count == 4 && std::string(arguments[1]) == "--step") {
        return Step(arguments[2], arguments[3]);
    }
    if (count < 3) {
        std::printf("au_check <Atavachron.vst3/Contents/MacOS/Atavachron> <folder for its pictures>\n");
        return 2;
    }
    const std::string vst3_path = arguments[1], folder = arguments[2];
    mac::Api& m = mac::Api::Get();
    Toolbox t;
    if (!m.loaded || !t.loaded) {
        Report(false, "AudioToolbox and AppKit to check the AU with");
        return 1;
    }
    MakeTestSound();

    // ---- the VST3 of the same file, played as a VST3 host plays it ----
    std::vector<float> vst3_left(test_left.size()), vst3_right(test_right.size());
    void* library = dlopen(vst3_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    using Enter = bool (*)(void*);
    using GetFactory = Steinberg_IPluginFactory* (*)();
    const auto enter = library != nullptr ? reinterpret_cast<Enter>(dlsym(library, "bundleEntry")) : nullptr;
    const auto get_factory = library != nullptr ? reinterpret_cast<GetFactory>(dlsym(library, "GetPluginFactory")) : nullptr;
    bool vst3_played = false;
    if (enter != nullptr && get_factory != nullptr && enter(nullptr)) {
        Steinberg_IPluginFactory* factory = get_factory();
        Steinberg_PClassInfo info{};
        factory->lpVtbl->getClassInfo(factory, 0, &info);
        void* object = nullptr;
        factory->lpVtbl->createInstance(factory, info.cid, Steinberg_Vst_IComponent_iid, &object);
        auto* component = static_cast<Steinberg_Vst_IComponent*>(object);
        component->lpVtbl->initialize(component, nullptr);
        component->lpVtbl->queryInterface(component, Steinberg_Vst_IAudioProcessor_iid, &object);
        auto* processor = static_cast<Steinberg_Vst_IAudioProcessor*>(object);
        Steinberg_Vst_SpeakerArrangement in = Steinberg_Vst_SpeakerArr_kStereo, out = Steinberg_Vst_SpeakerArr_kStereo;
        Steinberg_Vst_ProcessSetup setup{};
        setup.processMode = Steinberg_Vst_ProcessModes_kRealtime;
        setup.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        setup.maxSamplesPerBlock = kBlock;
        setup.sampleRate = kRate;
        processor->lpVtbl->setBusArrangements(processor, &in, 1, &out, 1);
        processor->lpVtbl->setupProcessing(processor, &setup);
        component->lpVtbl->setActive(component, 1);
        processor->lpVtbl->setProcessing(processor, 1);
        std::vector<float> in_left(kBlock), in_right(kBlock);
        for (int block = 0; block < kBlocks; ++block) {
            std::memcpy(in_left.data(), test_left.data() + block * kBlock, kBlock * sizeof(float));
            std::memcpy(in_right.data(), test_right.data() + block * kBlock, kBlock * sizeof(float));
            float* ins[2] = {in_left.data(), in_right.data()};
            float* outs[2] = {vst3_left.data() + block * kBlock, vst3_right.data() + block * kBlock};
            Steinberg_Vst_AudioBusBuffers in_bus{}, out_bus{};
            in_bus.numChannels = 2;
            in_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = ins;
            out_bus.numChannels = 2;
            out_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = outs;
            Steinberg_Vst_ProcessContext context{};
            context.sampleRate = kRate;
            context.projectTimeSamples = static_cast<Steinberg_int64>(block) * kBlock;   // as the AU gives its time stamps
            Steinberg_Vst_ProcessData data{};
            data.processMode = Steinberg_Vst_ProcessModes_kRealtime;
            data.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
            data.numSamples = kBlock;
            data.numInputs = 1;
            data.numOutputs = 1;
            data.inputs = &in_bus;
            data.outputs = &out_bus;
            data.processContext = &context;
            processor->lpVtbl->process(processor, &data);
        }
        processor->lpVtbl->setProcessing(processor, 0);
        component->lpVtbl->setActive(component, 0);
        component->lpVtbl->terminate(component);
        processor->lpVtbl->release(processor);
        component->lpVtbl->release(component);
        factory->lpVtbl->release(factory);
        vst3_played = true;
    }
    Report(vst3_played, "the VST3 (%s) played 3.2 s at 48 kHz, as a VST3 host plays it", vst3_path.c_str());

    // ---- the AU: found by the system, opened, given its formats and its input, initialized, played ----
    const AudioComponentDescription description{0x61756678, 0x41747663, 0x41726348, 0, 0};    // aufx Atvc ArcH
    void* found = t.AudioComponentFindNext(nullptr, &description);
    AudioUnit unit = nullptr;
    const bool opened = found != nullptr && t.AudioComponentInstanceNew(found, &unit) == 0 && unit != nullptr;
    Report(opened, "the AU found among the system's components (aufx Atvc ArcH) and opened");
    if (!opened) {
        std::printf("%d checks passed, %d failed\n", passed, failed);
        return 1;
    }
    const AudioStreamBasicDescription format{kRate, 0x6C70636D, 1u | 8u | (1u << 5), 4, 1, 4, 2, 32, 0};
    const std::uint32_t largest = kBlock;
    const RenderCallbackStruct feed{&FeedAu, nullptr};
    const bool set_up = t.AudioUnitSetProperty(unit, 8, 1, 0, &format, sizeof(format)) == 0      // StreamFormat, input
                        && t.AudioUnitSetProperty(unit, 8, 2, 0, &format, sizeof(format)) == 0   // StreamFormat, output
                        && t.AudioUnitSetProperty(unit, 14, 0, 0, &largest, sizeof(largest)) == 0   // MaximumFramesPerSlice
                        && t.AudioUnitSetProperty(unit, 23, 1, 0, &feed, sizeof(feed)) == 0         // SetRenderCallback
                        && t.AudioUnitInitialize(unit) == 0;
    std::vector<float> au_left(test_left.size()), au_right(test_right.size());
    bool rendered = set_up;
    for (au_block = 0; rendered && au_block < kBlocks; ++au_block) {
        AudioBufferList out{};
        out.mNumberBuffers = 2;
        out.mBuffers[0] = AudioBuffer{1, kBlock * 4, au_left.data() + au_block * kBlock};
        out.mBuffers[1] = AudioBuffer{1, kBlock * 4, au_right.data() + au_block * kBlock};
        AudioTimeStamp stamp{};
        stamp.mSampleTime = static_cast<double>(au_block) * kBlock;
        stamp.mFlags = 1;                            // kAudioTimeStampSampleTimeValid
        std::uint32_t flags = 0;
        rendered = t.AudioUnitRender(unit, &flags, &stamp, 0, kBlock, &out) == 0;
    }
    std::size_t differ = 0;
    double loudest = 0;
    for (std::size_t n = 0; n < au_left.size(); ++n) {
        differ += au_left[n] != vst3_left[n] || au_right[n] != vst3_right[n] ? 1 : 0;
        loudest = std::fmax(loudest, std::fabs(static_cast<double>(au_left[n])));
    }
    Report(rendered && vst3_played && differ == 0 && loudest > 0.01,
           "the AU played the same 3.2 s through its render callback: the bits of the VST3 (%zu samples differ), the loudest %.2f",
           differ, loudest);

    // ---- the project's state brings every parameter back, the controls too (the plug-in's own state leaves them to
    // a VST3 host): Control 4 to 0.25, the state taken (ClassInfo), Control 4 to 0.75, the state given back ----
    {
        using SetParameter = OSStatus (*)(AudioUnit, std::uint32_t, std::uint32_t, std::uint32_t, float, std::uint32_t);
        using GetParameter = OSStatus (*)(AudioUnit, std::uint32_t, std::uint32_t, std::uint32_t, float*);
        void* toolbox = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_NOW | RTLD_GLOBAL);
        const auto set_parameter = reinterpret_cast<SetParameter>(dlsym(toolbox, "AudioUnitSetParameter"));
        const auto get_parameter = reinterpret_cast<GetParameter>(dlsym(toolbox, "AudioUnitGetParameter"));
        const std::uint32_t control = 3 + 3;         // kFirstControlParameter (3) + Control 4's index
        const void* state = nullptr;
        std::uint32_t state_size = sizeof(state);
        float before = -1, after = -1;
        const bool taken = set_parameter(unit, control, 0, 0, 0.25f, 0) == 0
                           && t.AudioUnitGetProperty(unit, 0, 0, 0, &state, &state_size) == 0 && state != nullptr;
        bool given = false;
        if (taken) {
            set_parameter(unit, control, 0, 0, 0.75f, 0);
            get_parameter(unit, control, 0, 0, &before);
            given = t.AudioUnitSetProperty(unit, 0, 0, 0, &state, sizeof(state)) == 0;
            get_parameter(unit, control, 0, 0, &after);
            m.CFRelease(state);
        }
        Report(taken && given && before == 0.75f && after == 0.25f,
               "the AU's state (ClassInfo) brings Control 4 back: 0.25 kept, moved to %.2f, %.2f after the state was given back",
               static_cast<double>(before), static_cast<double>(after));
    }

    // ---- G18 AU (3.10, LM-02): a user patch a project brings keeps the project's name, through ClassInfo. The project is
    // the AU's own: U1 chosen with a bank naming it "Project U1". Opened with a bank whose U1 is another patch named
    // "Other U1", and with no bank: among the Patch parameter's values U1 is "U1 Project U1", U7 - not in the project - the
    // bank's; saved again, the same state. With a bank whose U1 is the same patch renamed: the bank's name (R-19). No
    // bank written ----
    {
        Core core;
        const char* source_variable = std::getenv("MULTITAP_USER_BANK");
        const std::string source = source_variable != nullptr ? source_variable : "";     // a copy: setenv below replaces it
        // A bank of U1 and U7 named so; `effect` the EFFECT LEVEL of U1's patch (the patch's 372 bytes from the slot's 100th:
        // eight bands of 44, then EFFECT LEVEL) - 0 for all but the other computer's.
        const auto bank_named = [](const char* first, const char* seventh, float effect) {
            Bytes bank(45016, 0);
            const std::uint32_t header[4] = {0x42554455u /* "UDUB" */, 2, 90, 500};
            std::memcpy(bank.data(), header, sizeof(header));
            const float bpm = 120.0f;
            const std::pair<int, const char*> slots[] = {{0, first}, {6, seventh}};
            for (const auto& slot : slots) {
                const std::size_t at = 16 + static_cast<std::size_t>(slot.first) * 500;
                bank[at] = 1;
                for (std::size_t sign = 0; slot.second[sign] != '\0'; ++sign) bank[at + 4 + 2 * sign] = static_cast<std::uint8_t>(slot.second[sign]);
                std::memcpy(bank.data() + at + 472, &bpm, sizeof(bpm));
            }
            std::memcpy(bank.data() + 16 + 100 + 8 * 44, &effect, sizeof(effect));
            return bank;
        };
        const Bytes project_bank = bank_named("Project U1", "Project U7", 0.0f), other_bank = bank_named("Other U1", "Other U7", 5.0f);
        const Bytes renamed_bank = bank_named("Renamed U1", "Renamed U7", 0.0f);
        const std::string project_path = folder + "/g18-project.bank", other_path = folder + "/g18-other.bank";
        const std::string none_path = folder + "/g18-none.bank", renamed_path = folder + "/g18-renamed.bank";
        WriteFile(project_path, project_bank.data(), project_bank.size());
        WriteFile(other_path, other_bank.data(), other_bank.size());
        WriteFile(renamed_path, renamed_bank.data(), renamed_bank.size());
        std::remove(none_path.c_str());
        // The Patch parameter's values as a host lists them (ParameterValueStrings): U1's and U7's.
        const auto names = [&](AudioUnit one) {
            const void* array = nullptr;
            std::uint32_t size = sizeof(array);
            std::string seen;
            if (one != nullptr && t.AudioUnitGetProperty(one, 16, 0, 0, &array, &size) == 0 && array != nullptr) {
                if (core.CFArrayGetCount(array) > 96) {
                    seen = Text(core, core.CFArrayGetValueAtIndex(array, 90)) + " / " + Text(core, core.CFArrayGetValueAtIndex(array, 96));
                }
                m.CFRelease(array);
            }
            return seen;
        };
        setenv("MULTITAP_USER_BANK", project_path.c_str(), 1);
        AudioUnit maker = OpenUnit(t);
        const bool chosen = maker != nullptr && core.AudioUnitSetParameter(maker, 0, 0, 0, 90.0f, 0) == 0;
        Render(t, maker, 4);
        const Bytes project = maker != nullptr ? TakeState(t, core, m, maker) : Bytes();
        CloseUnit(t, maker);
        const auto opened_with = [&](const std::string& path, std::string& seen) {
            setenv("MULTITAP_USER_BANK", path.c_str(), 1);
            AudioUnit opened_here = OpenUnit(t);
            bool same = false;
            if (opened_here != nullptr && GiveState(t, core, m, opened_here, project)) {
                seen = names(opened_here);
                same = StateEntry(core, m, TakeState(t, core, m, opened_here), "data") == StateEntry(core, m, project, "data");
            }
            CloseUnit(t, opened_here);
            return same;
        };
        std::string with_other, with_none, with_renamed;
        const bool kept_other = opened_with(other_path, with_other);
        const bool kept_none = opened_with(none_path, with_none);
        opened_with(renamed_path, with_renamed);
        if (!source.empty()) {
            setenv("MULTITAP_USER_BANK", source.c_str(), 1);
        } else {
            unsetenv("MULTITAP_USER_BANK");
        }
        Report(chosen && !project.empty() && kept_other && kept_none && with_other == "U1 Project U1 / U7 Other U7"
                   && with_none == "U1 Project U1 / U7 (empty)" && with_renamed == "U1 Renamed U1 / U7 Renamed U7"
                   && ReadFile(other_path) == other_bank && ReadFile(renamed_path) == renamed_bank && ReadFile(none_path).empty(),
               "G18 AU: a project with U1 chosen, named \"Project U1\" (ClassInfo %zu bytes), opened with a bank whose U1 is another patch "
               "named \"Other U1\": \"%s\"; with no bank: \"%s\"; saved again, the same state (%d, %d); with the same patch renamed in "
               "the bank: \"%s\" (R-19); no bank written",
               project.size(), with_other.c_str(), with_none.c_str(), kept_other, kept_none, with_renamed.c_str());
    }

    // ---- G06 AU (R-24): the window's view - Snap to grid's step with it - kept in the project, as for a VST3 host: a key of
    // ClassInfo of its own ("atavachron-view", the controller's state). A view with Modern at 150 % and the step 1/8
    // triplet given to another instance comes back byte for byte; a project of 0.6 or 0.7 (no such key) opens with the
    // view of a new instance, the plug-in's state the same ----
    {
        Core core;
        AudioUnit first = OpenUnit(t);
        const Bytes plist = first != nullptr ? TakeState(t, core, m, first) : Bytes();
        CloseUnit(t, first);
        const Bytes view = StateEntry(core, m, plist, "atavachron-view");
        Bytes changed = view;
        bool made = view.size() == 60 && std::memcmp(view.data(), "UDMV", 4) == 0;
        if (made) {
            const float zoom = 1.5f;
            std::memcpy(changed.data() + 36, &zoom, sizeof(zoom));    // Modern's size
            const std::uint8_t grid[12] = {'G', 'S', '0', '1', 8, 0, 0, 0, 1, 0, 0, 0};
            changed.insert(changed.end(), grid, grid + 12);
        }
        const Bytes given = made ? WithData(plist, "atavachron-view", &changed) : Bytes();
        AudioUnit second = OpenUnit(t);
        const bool taken = second != nullptr && !given.empty() && GiveState(t, core, m, second, given);
        const Bytes back = taken ? StateEntry(core, m, TakeState(t, core, m, second), "atavachron-view") : Bytes();
        CloseUnit(t, second);
        const Bytes old_project = made ? WithData(plist, "atavachron-view", nullptr) : Bytes();
        AudioUnit third = OpenUnit(t);
        const bool old_taken = third != nullptr && !old_project.empty() && GiveState(t, core, m, third, old_project);
        const Bytes old_back = old_taken ? TakeState(t, core, m, third) : Bytes();
        CloseUnit(t, third);
        const bool round_trip = taken && back == changed;
        const bool old_right = old_taken && StateEntry(core, m, old_back, "atavachron-view") == view
                               && StateEntry(core, m, old_back, "data") == StateEntry(core, m, plist, "data");
        Report(made && round_trip && old_right,
               "G06 AU (R-24): the window's view in ClassInfo (\"atavachron-view\", %zu bytes, the controller's state) (%d); Modern at "
               "150 %% and Snap to grid's step 1/8 triplet given to another instance come back byte for byte (%d); a project without the "
               "key, as 0.6 and 0.7 keep one, opens with a new instance's view and the same state (%d)",
               view.size(), made, round_trip, old_right);
    }

    // ---- NP AU (0.8, the author's decision 27): one of the new presets in a project - from the middle of the table, Patch at 1
    // under it - in the AU, whose list of parameters ends before New Patch: it plays, to the bit as the patch that stands in for it
    // would, Patch shows 1, and the state saved again is the same; Patch moved by the host is the way back ----
    {
        Core core;
        const programs::Preset* preset = std::begin(programs::kTable) + std::size(programs::kTable) / 2;     // whichever are there (R-44)
        AudioUnit first = OpenUnit(t);
        const Bytes plist = first != nullptr ? TakeState(t, core, m, first) : Bytes();
        CloseUnit(t, first);
        const Bytes plain = StateEntry(core, m, plist, "data");
        const bool laid_out = LaidOut(plain);
        Bytes stand_in, with_tail;
        if (laid_out) {
            stand_in = ProjectOf(plain, 931, EditBytes(931, programs::PatchOf(*preset), preset->bpm));
            with_tail = stand_in;
            with_tail.insert(with_tail.end(), {'N', 'P', '0', '1'});
            for (const int number : {32, 931, 2000 + preset->program, 11, 0, 0, 0, 404, 0}) PutNumber(with_tail, static_cast<std::uint32_t>(number));
        }
        const auto play = [&](const Bytes& data, Bytes& saved, float& patch_shown) {
            Bytes sound;
            AudioUnit one = OpenUnit(t);
            const Bytes given = laid_out ? WithData(plist, "data", &data) : Bytes();
            if (one != nullptr && !given.empty() && GiveState(t, core, m, one, given)) {
                core.AudioUnitGetParameter(one, 0, 0, 0, &patch_shown);
                sound = Render(t, one, 40);
                saved = StateEntry(core, m, TakeState(t, core, m, one), "data");
            }
            CloseUnit(t, one);
            return sound;
        };
        Bytes saved_new, saved_stand_in;
        float shown_new = -1.0f, shown_stand_in = -1.0f;
        const Bytes as_new = play(with_tail, saved_new, shown_new), as_stand_in = play(stand_in, saved_stand_in, shown_stand_in);
        const bool plays = Loud(as_new) && as_new == as_stand_in && shown_new == 0.0f && shown_stand_in == 87.0f;
        const bool kept = !with_tail.empty() && saved_new == with_tail;
        AudioUnit back = OpenUnit(t);
        const Bytes given = laid_out ? WithData(plist, "data", &with_tail) : Bytes();
        bool way_back = false;
        if (back != nullptr && !given.empty() && GiveState(t, core, m, back, given)) {
            Render(t, back, 4);
            core.AudioUnitSetParameter(back, 0, 0, 0, 44.0f, 0);
            Render(t, back, 4);
            const Bytes after = StateEntry(core, m, TakeState(t, core, m, back), "data");
            const auto number = [&](std::size_t at) { return at + 4 <= after.size() ? after[at] | after[at + 1] << 8 | after[at + 2] << 16 | after[at + 3] << 24 : -1; };
            // 45 is the original's 433. The patch given is the preset's without its notes - an edit of it, which the project keeps, as
            // any preset's that a lane leaves: behind the settings, where 0.7 does not read.
            const std::size_t tail = plain.size();
            way_back = after.size() == tail + 8 + 32 + 404 && number(8) == 433 && number(28 + 160 + 4) == 0 && std::memcmp(after.data() + tail, "NP01", 4) == 0
                && number(tail + 12) == 0 && number(tail + 36) == 1 && number(tail + 40) == 2000 + preset->program;
        }
        CloseUnit(t, back);
        Report(laid_out && plays && kept && way_back,
               "NP AU: a project with the new preset %d and Patch at 1 (%zu bytes): the patch that stands in for it plays to the bit (%d), Patch shows %.0f, the state saved again the same "
               "(%d); Patch moved by the host to 45 plays 45, the edit of %d kept behind the settings (%d)",
               preset->program, with_tail.size(), plays, static_cast<double>(shown_new) + 1.0, kept, preset->program, way_back);
    }

    // ---- G11 AU (0.8): with Host sync on the tempo and the beat of the host's callbacks move what is on notes, as the process context does in the VST3 - two
    // rhythmic presets of one loop, one of them halved to fit, one of two, and a line whose SPEED is on 1/4, which hears where the beat is. A host that says
    // nothing of the tempo: the preset's own, there too ----
    {
        Core core;
        AudioUnit first = OpenUnit(t);
        const Bytes plist = first != nullptr ? TakeState(t, core, m, first) : Bytes();
        CloseUnit(t, first);
        const Bytes plain = StateEntry(core, m, plist, "data");
        const bool laid_out = LaidOut(plain);
        std::vector<Bytes> projects;
        if (laid_out) projects = SyncedProjects(plain);
        const std::vector<Song> songs = SongsOfG11();
        Steinberg_IPluginFactory* factory = get_factory != nullptr ? get_factory() : nullptr;
        int same = 0, all = 0, apart = 0, pairs = 0, untold = 0;
        bool by_beat = false;
        const auto play_au = [&](const Bytes& project, const Song* song) {
            Bytes sound;
            AudioUnit one = OpenUnit(t);
            const Bytes with_state = WithData(plist, "data", &project), given = WithData(with_state, "atavachron-parameters", nullptr);
            const SongCallbacks callbacks{song};
            if (one != nullptr && !given.empty() && GiveState(t, core, m, one, given)
                && (song == nullptr || t.AudioUnitSetProperty(one, 27, 0, 0, &callbacks, sizeof(callbacks)) == 0)) {
                sound = Render(t, one);
            }
            CloseUnit(t, one);
            return sound;
        };
        for (const Bytes& project : projects) {
            std::vector<Bytes> sounds;
            for (const Song& song : songs) {
                sounds.push_back(RenderVst3(factory, project, &song));
                ++all;
                same += Loud(sounds.back()) && play_au(project, &song) == sounds.back() ? 1 : 0;
            }
            for (std::size_t at = 1; at < kSteadySongs; ++at) {
                ++pairs;
                apart += sounds[at] != sounds[at - 1] ? 1 : 0;
            }
            if (&project == &projects.back()) by_beat = sounds.back() != sounds[2];         // 120 BPM both, half a bar and a half beat later
            const Bytes alone = RenderVst3(factory, project, nullptr);
            untold += Loud(alone) && alone != sounds.front() && play_au(project, nullptr) == alone ? 1 : 0;
        }
        if (factory != nullptr) factory->lpVtbl->release(factory);
        Report(laid_out && all == 28 && same == all && pairs == 16 && apart == pairs && by_beat && untold == 4,
               "G11 AU: Host sync by the host's callbacks - 732, 713, 721 and a line with SPEED on 1/4 in projects with it on, the host at 60, 90, 120, 150 and 180 BPM, jumping "
               "90, 150, 70, and in the middle of a bar: the bits of the VST3 told the same %d/%d; each tempo sounds otherwise %d/%d, another beat too (%d); a host that "
               "says nothing: the preset's own tempo, as in the VST3 %d/4", same, all, apart, pairs, by_beat, untold);
    }

    // ---- its window, as Logic asks for it: the view's bundle and class (CocoaUI), the factory's view ----
    mac::id application = m.SendClass<mac::id>("NSApplication", "sharedApplication");
    m.Send<mac::ObjBool, long>(application, "setActivationPolicy:", 0);
    CocoaViewInfo cocoa{};
    std::uint32_t size = sizeof(cocoa);
    bool shown = false;
    int width = 0, height = 0;
    std::size_t colours = 0;
    if (t.AudioUnitGetProperty(unit, 31, 0, 0, &cocoa, &size) == 0 && cocoa.bundle != nullptr && cocoa.name != nullptr) {
        mac::id bundle = m.SendClass<mac::id, mac::id>("NSBundle", "bundleWithURL:", const_cast<void*>(cocoa.bundle));
        mac::id kind = bundle != nullptr ? m.Send<mac::id, mac::id>(bundle, "classNamed:", const_cast<void*>(cocoa.name)) : nullptr;
        mac::id factory = kind != nullptr ? m.Send<mac::id>(m.Send<mac::id>(kind, "alloc"), "init") : nullptr;
        mac::id view = factory != nullptr ? m.Send<mac::id, AudioUnit, mac::CGSize>(factory, "uiViewForAudioUnit:withSize:", unit, mac::CGSize{0, 0})
                                          : nullptr;
        mac::id path = bundle != nullptr ? m.Send<mac::id>(bundle, "bundlePath") : nullptr;
        std::printf("      CocoaUI: bundle %s, class %s found %d, factory %d, view %d\n",
                    path != nullptr ? m.Send<const char*>(path, "UTF8String") : "(none)",
                    m.Send<const char*>(const_cast<void*>(cocoa.name), "UTF8String"), kind != nullptr, factory != nullptr, view != nullptr);
        if (view != nullptr) {
            mac::id window = m.SendClass<mac::id>("NSWindow", "alloc");
            window = m.Send<mac::id, mac::CGRect, unsigned long, unsigned long, mac::ObjBool>(
                window, "initWithContentRect:styleMask:backing:defer:", mac::CGRect{{100, 100}, {1120, 700}}, 1 | 2, 2, 0);
            m.Send<void, mac::id>(window, "setContentView:", view);
            m.Send<void, mac::id>(window, "makeKeyAndOrderFront:", nullptr);
            using RunInMode = int (*)(mac::CFStringRef, double, mac::ObjBool);
            const auto run = reinterpret_cast<RunInMode>(dlsym(RTLD_DEFAULT, "CFRunLoopRunInMode"));
            const auto mode = reinterpret_cast<mac::CFStringRef*>(dlsym(RTLD_DEFAULT, "kCFRunLoopDefaultMode"));
            run(*mode, 0.5, 0);
            mac::id content = m.Send<mac::id>(window, "contentView");
            // the rectangle of what is shown: the window's content, 1120 x 700 or the view's own size
            const mac::CGRect bounds{{0, 0}, {1120, 700}};
            mac::id rep = m.Send<mac::id, mac::CGRect>(content, "bitmapImageRepForCachingDisplayInRect:", bounds);
            if (rep != nullptr) {
                m.Send<void, mac::CGRect, mac::id>(content, "cacheDisplayInRect:toBitmapImageRep:", bounds, rep);
                mac::CGImageRef image = m.Send<mac::CGImageRef>(rep, "CGImage");
                using Dimension = std::size_t (*)(mac::CGImageRef);
                const auto image_width = reinterpret_cast<Dimension>(dlsym(RTLD_DEFAULT, "CGImageGetWidth"));
                const auto image_height = reinterpret_cast<Dimension>(dlsym(RTLD_DEFAULT, "CGImageGetHeight"));
                width = static_cast<int>(image_width(image));
                height = static_cast<int>(image_height(image));
                std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4), rgb(static_cast<std::size_t>(width) * height * 3);
                mac::CGColorSpaceRef space = m.CGColorSpaceCreateWithName(*m.kCGColorSpaceSRGB);
                mac::CGContextRef into = m.CGBitmapContextCreate(rgba.data(), width, height, 8, static_cast<std::size_t>(width) * 4, space, 1);
                m.CGContextDrawImage(into, mac::CGRect{{0, 0}, {double(width), double(height)}}, image);
                m.CGContextRelease(into);
                m.CGColorSpaceRelease(space);
                std::vector<unsigned> seen;
                for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i) {
                    rgb[i * 3] = rgba[i * 4];
                    rgb[i * 3 + 1] = rgba[i * 4 + 1];
                    rgb[i * 3 + 2] = rgba[i * 4 + 2];
                    const unsigned colour = static_cast<unsigned>(rgba[i * 4]) << 16 | static_cast<unsigned>(rgba[i * 4 + 1]) << 8 | rgba[i * 4 + 2];
                    if (i % 7 == 0 && seen.size() < 400 && std::find(seen.begin(), seen.end(), colour) == seen.end()) {
                        seen.push_back(colour);
                    }
                }
                colours = seen.size();
                png::WriteRgb(folder + "/au_view.png", rgb.data(), width, height);
            }
            m.Send<void, mac::id>(window, "setContentView:", nullptr);   // the view let go of: its NSView lets the plug-in's view go
            m.Send<void>(window, "close");
            run(*mode, 0.2, 0);
            shown = colours > 40;
        }
        m.Send<void>(factory, "release");
        m.CFRelease(cocoa.bundle);
        m.CFRelease(cocoa.name);
    }
    Report(shown, "the AU's window as Logic asks for it - the view's bundle and class (CocoaUI), the class from the bundle, its view: drawn, %d x %d pixels, %zu colours",
           width, height, colours);

    // ---- U01 AU: a new instance's window - Modern at 100 % in Dusk, as the VST3's new instance draws it - and opening it
    // changes nothing a project keeps. U03 AU: in that instance the five layouts by the View menu, three sizes by the
    // corner's menu and back to 100 % by a double click on it, the window closed and opened ten times; the host's window
    // follows its view's size each time, as an AU host does. ----
    {
        Core c;
        AudioUnit fresh = c.loaded ? OpenUnit(t) : nullptr;
        const Bytes state_before = fresh != nullptr ? TakeState(t, c, m, fresh) : Bytes();
        const std::string parameters_before = fresh != nullptr ? Parameters(t, c, fresh) : std::string();
        mac::id factory = nullptr;
        CocoaViewInfo fresh_cocoa{};
        std::uint32_t fresh_size = sizeof(fresh_cocoa);
        if (fresh != nullptr && t.AudioUnitGetProperty(fresh, 31, 0, 0, &fresh_cocoa, &fresh_size) == 0 && fresh_cocoa.bundle != nullptr) {
            mac::id bundle = m.SendClass<mac::id, mac::id>("NSBundle", "bundleWithURL:", const_cast<void*>(fresh_cocoa.bundle));
            mac::id kind = bundle != nullptr ? m.Send<mac::id, mac::id>(bundle, "classNamed:", const_cast<void*>(fresh_cocoa.name)) : nullptr;
            factory = kind != nullptr ? m.Send<mac::id>(m.Send<mac::id>(kind, "alloc"), "init") : nullptr;
        }
        mac::id host_window = m.SendClass<mac::id>("NSWindow", "alloc");
        host_window = m.Send<mac::id, mac::CGRect, unsigned long, unsigned long, mac::ObjBool>(
            host_window, "initWithContentRect:styleMask:backing:defer:", mac::CGRect{{140, 140}, {1120, 700}}, 1 | 2, 2, 0);
        m.Send<void, mac::id>(host_window, "makeKeyAndOrderFront:", nullptr);
        mac::id host_content = m.Send<mac::id>(host_window, "contentView");
        mac::id container = nullptr;
        AudioUnit shown_unit = fresh;                 // the unit whose view is asked for
        double clock = 9000.0;
        const auto size_now = [&](int& width, int& height) {
            const mac::CGRect frame = container != nullptr ? FrameOf(m, c, container) : mac::CGRect{};
            width = static_cast<int>(std::lround(frame.size.width));
            height = static_cast<int>(std::lround(frame.size.height));
        };
        const auto follow = [&]() {                  // the host's window as large as its view, the view at its corner
            if (container == nullptr) return;
            const mac::CGRect frame = FrameOf(m, c, container);
            m.Send<void, mac::CGSize>(host_window, "setContentSize:", frame.size);
            m.Send<void, mac::CGPoint>(container, "setFrameOrigin:", mac::CGPoint{0, 0});
            c.Pump(0.2);
        };
        const auto open_view = [&]() {
            void* pool = c.objc_autoreleasePoolPush();
            container = factory != nullptr ? m.Send<mac::id, AudioUnit, mac::CGSize>(factory, "uiViewForAudioUnit:withSize:", shown_unit,
                                                                                     mac::CGSize{0, 0})
                                           : nullptr;
            if (container != nullptr) m.Send<void, mac::id>(host_content, "addSubview:", container);
            c.objc_autoreleasePoolPop(pool);
            follow();
            c.Pump(0.4);
            return container != nullptr;
        };
        const auto close_view = [&]() {
            void* pool = c.objc_autoreleasePoolPush();
            if (container != nullptr) m.Send<void>(container, "removeFromSuperview");     // its last hold: the plug-in's view goes
            c.objc_autoreleasePoolPop(pool);
            container = nullptr;
            c.Pump(0.1);
        };
        const auto press = [&](int x, int y, unsigned long down, long clicks) {
            int width = 0, height = 0;
            size_now(width, height);
            Mouse(m, host_window, height, down, x, y, 1, clock);
            Mouse(m, host_window, height, down + 1, x, y, 1, clock);
            if (clicks == 2) {
                Mouse(m, host_window, height, down, x, y, 2, clock);
                Mouse(m, host_window, height, down + 1, x, y, 2, clock);
            }
            c.Pump(0.45);
        };
        const auto save = [&](const std::string& name, const Pixels& shot) {
            if (shot.width > 0) png::WriteRgb(folder + "/" + name, shot.rgb.data(), shot.width, shot.height);
        };

        // U01: the AU's new instance and the VST3's, side by side.
        const bool opened = c.loaded && open_view();
        int width = 0, height = 0;
        size_now(width, height);
        const Pixels au_new = Snap(m, c, container);
        save("au_new_instance.png", au_new);
        const bool quiet = fresh != nullptr && StateEntry(c, m, TakeState(t, c, m, fresh), "data") == StateEntry(c, m, state_before, "data")
                           && Parameters(t, c, fresh) == parameters_before;
        Pixels vst3_new;
        if (get_factory != nullptr && c.loaded) {
            Steinberg_IPluginFactory* vst3_factory = get_factory();
            Steinberg_PClassInfo info{};
            vst3_factory->lpVtbl->getClassInfo(vst3_factory, 0, &info);
            void* object = nullptr;
            vst3_factory->lpVtbl->createInstance(vst3_factory, info.cid, Steinberg_Vst_IComponent_iid, &object);
            auto* component = static_cast<Steinberg_Vst_IComponent*>(object);
            if (component != nullptr && component->lpVtbl->initialize(component, nullptr) == Steinberg_kResultOk
                && component->lpVtbl->queryInterface(component, Steinberg_Vst_IEditController_iid, &object) == Steinberg_kResultOk) {
                auto* controller = static_cast<Steinberg_Vst_IEditController*>(object);
                Steinberg_IPlugView* view = controller->lpVtbl->createView(controller, "editor");
                mac::id vst3_window = m.SendClass<mac::id>("NSWindow", "alloc");
                vst3_window = m.Send<mac::id, mac::CGRect, unsigned long, unsigned long, mac::ObjBool>(
                    vst3_window, "initWithContentRect:styleMask:backing:defer:", mac::CGRect{{160, 160}, {1120, 700}}, 1 | 2, 2, 0);
                m.Send<void, mac::id>(vst3_window, "makeKeyAndOrderFront:", nullptr);
                mac::id vst3_content = m.Send<mac::id>(vst3_window, "contentView");
                if (view != nullptr && view->lpVtbl->attached(view, vst3_content, "NSView") == Steinberg_kResultOk) {
                    c.Pump(0.5);
                    mac::id subviews = m.Send<mac::id>(vst3_content, "subviews");
                    if (subviews != nullptr && m.Send<unsigned long>(subviews, "count") == 1) {
                        vst3_new = Snap(m, c, m.Send<mac::id, unsigned long>(subviews, "objectAtIndex:", 0));
                    }
                    view->lpVtbl->removed(view);
                }
                if (view != nullptr) view->lpVtbl->release(view);
                m.Send<void>(vst3_window, "close");
                controller->lpVtbl->release(controller);
            }
            if (component != nullptr) {
                component->lpVtbl->terminate(component);
                component->lpVtbl->release(component);
            }
            vst3_factory->lpVtbl->release(vst3_factory);
        }
        save("vst3_new_instance.png", vst3_new);
        const double apart = Apart(au_new, vst3_new);
        Report(opened && width == 1120 && height == 700 && Drawn(au_new) && apart < 0.02 && quiet,
               "U01 AU: a new instance's window - %d x %d, drawn as the VST3's new instance draws it (Modern at 100 %% in Dusk; %.2f %% of "
               "the pixels other); opening it changes nothing the project keeps (%d)", width, height, apart * 100, quiet);

        // U03: the layouts by the View menu - from Modern - and back to Modern.
        struct Move {
            int button_x, button_y, item_x, item_y, width, height;
            const char* name;
        };
        const Move moves[] = {{1035, 30, 1035, 69, 1120, 700, "wide"},     {1035, 30, 1035, 117, 1120, 700, "matrix"},
                              {1035, 30, 1035, 165, 1120, 700, "vintage"},  {1035, 43, 1035, 109, 628, 608, "compact"},
                              {593, 25, 590, 55, 1120, 700, "wide-again"}, {1035, 30, 1035, 141, 1120, 700, "modern"}};
        int moved = 0;
        std::string wrong;
        Pixels last = au_new;
        for (const Move& move : moves) {
            if (container == nullptr) break;
            press(move.button_x, move.button_y, 1, 1);
            press(move.item_x, move.item_y, 1, 1);
            follow();
            size_now(width, height);
            const Pixels shot = Snap(m, c, container);
            save(std::string("au_layout_") + move.name + ".png", shot);
            const double changed = Apart(shot, last);
            const bool good = width == move.width && height == move.height && Drawn(shot) && changed > 0.3;
            moved += good ? 1 : 0;
            if (!good) wrong += std::string(" [") + move.name + ": " + std::to_string(width) + " x " + std::to_string(height) + "]";
            last = shot;
        }
        Report(moved == 6, "U03 AU: the View menu in the AU's window - Expert Wide, Matrix, Vintage, Expert Compact, Expert Wide, Modern - "
               "each at its size, the host's window following, drawn and other than the layout before: %d/6%s", moved, wrong.c_str());

        // Sizes by the corner's menu (a right click on it): 75 % from 100, 150 % from 75, 200 % from 150; a double click
        // on the corner: 100 %.
        struct Size {
            int grip_x, grip_y, item_x, item_y, width, height;
        };
        const Size sizes[] = {{1112, 692, 1090, 565, 840, 525}, {834, 519, 817, 478, 1680, 1050}, {1668, 1038, 1635, 1027, 2240, 1400}};
        int sized = 0;
        std::string sizes_seen;
        for (const Size& size : sizes) {
            if (container == nullptr) break;
            press(size.grip_x, size.grip_y, 3, 1);   // NSEventTypeRightMouseDown, Up
            press(size.item_x, size.item_y, 1, 1);
            follow();
            size_now(width, height);
            const Pixels shot = Snap(m, c, container);
            save("au_size_" + std::to_string(size.width) + ".png", shot);
            sized += width == size.width && height == size.height && Drawn(shot) ? 1 : 0;
            sizes_seen += " " + std::to_string(width) + " x " + std::to_string(height);
        }
        press(2224, 1384, 1, 2);
        follow();
        size_now(width, height);
        sized += width == 1120 && height == 700 && Drawn(Snap(m, c, container)) ? 1 : 0;
        sizes_seen += ", " + std::to_string(width) + " x " + std::to_string(height);
        Report(sized == 4, "U03 AU: the corner's menu to 75, 150 and 200 %% and its double click to 100 %% - the window that size, drawn: "
               "%d/4 (%s)", sized, sizes_seen.c_str());

        // 150 %, then the window closed and opened ten times.
        press(1112, 692, 3, 1);
        press(1090, 637, 1, 1);
        follow();
        int reopened = 0;
        for (int time = 0; time < 10; ++time) {
            close_view();
            const bool again = open_view();
            size_now(width, height);
            reopened += again && width == 1680 && height == 1050 && Drawn(Snap(m, c, container)) ? 1 : 0;
        }
        close_view();
        const bool kept = fresh != nullptr && StateEntry(c, m, TakeState(t, c, m, fresh), "data") == StateEntry(c, m, state_before, "data");
        Report(reopened == 10 && kept, "U03 AU: the window closed and opened again 10 times in one instance - Modern at 150 %% each time "
               "(1680 x 1050), drawn: %d/10; the project's state untouched (%d)", reopened, kept);
        // U04 AU: in the AU's window (Expert Wide) a new instance's patch, edited, saved to U2 by the list while the bank is busy (its lock
        // held), damaged (not a bank) or unreadable (a folder where the file should be): refused, the file as it was, a
        // notice in the window and no window of its own; the cause taken away, the same save goes through. Escape while
        // the name is typed saves nothing. A unit of its own for each, made with the bank as 0.6.0 writes it.
        {
            // The bank of the checks when one is given (MULTITAP_USER_BANK), else an empty one as 0.6.0 writes it.
            const char* source_variable = std::getenv("MULTITAP_USER_BANK");
            const std::string source = source_variable != nullptr ? source_variable : "";     // a copy: setenv below replaces it
            Bytes good = !source.empty() ? ReadFile(source) : Bytes();
            if (good.size() != 45016) {
                good.assign(45016, 0);
                const std::uint32_t header[4] = {0x42554455u /* "UDUB" */, 2, 90, 500};
                std::memcpy(good.data(), header, sizeof(header));
            }
            const std::string bank = folder + "/u04-au.bank";
            const char* causes[3] = {"busy", "damaged", "unreadable"};
            const auto slot_used = [&](int slot, const char* name) {
                const Bytes bytes = ReadFile(bank);
                const std::size_t at = 16 + static_cast<std::size_t>(slot) * 500;
                if (bytes.size() != 45016 || bytes[at] != 1) return false;
                for (std::size_t sign = 0; sign <= std::strlen(name); ++sign) {
                    if (bytes[at + 4 + 2 * sign] != static_cast<std::uint8_t>(name[sign]) || bytes[at + 5 + 2 * sign] != 0) return false;
                }
                return true;
            };
            const auto save_by_list = [&](bool cancel) {
                Key(m, host_window, "\x1b", 53, clock);
                c.Pump(0.05);
                press(346, 31, 1, 1);                // the name: the list drops down
                press(277, 67, 1, 1);                // its Save
                press(335, 162 + 27 + 13, 1, 1);     // the second row: U2
                for (const char* digit : {"4", "0", "4"}) {
                    Key(m, host_window, digit, digit[0] == '4' ? 21 : 29, clock);
                }
                Key(m, host_window, cancel ? "\x1b" : "\r", cancel ? 53 : 36, clock);
                c.Pump(0.25);
            };
            int refused = 0, again = 0, cancelled = 0;
            bool no_dialog = true;
            std::string wrong;
            for (int cause = 0; cause < 3 && !good.empty(); ++cause) {
                rmdir(bank.c_str());
                std::remove(bank.c_str());
                std::remove((bank + ".lock").c_str());
                std::remove((bank + ".bak").c_str());
                WriteFile(bank, good.data(), good.size());
                setenv("MULTITAP_USER_BANK", bank.c_str(), 1);
                shown_unit = OpenUnit(t);
                if (shown_unit == nullptr || !open_view()) {
                    wrong += std::string(" [") + causes[cause] + ": the unit or its view]";
                    CloseUnit(t, shown_unit);
                    continue;
                }
                const int windows_open = VisibleWindows(m);
                press(1035, 30, 1, 1);               // View > Expert Wide
                press(1035, 69, 1, 1);
                follow();
                press(223 + 120 * 4, 326, 1, 1);     // tap 5's TIME, typed: 310 ms
                for (const char* digit : {"3", "1", "0"}) {
                    Key(m, host_window, digit, digit[0] == '3' ? 20 : digit[0] == '1' ? 18 : 29, clock);
                }
                Key(m, host_window, "\r", 36, clock);
                c.Pump(0.2);
                save_by_list(true);
                cancelled += ReadFile(bank) == good ? 1 : 0;
                int lock = -1;
                bool caused = true;
                if (cause == 0) {
                    lock = open((bank + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
                    caused = lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0;
                }
                if (cause == 1) caused = WriteFile(bank, "Bad", 3);
                if (cause == 2) {
                    std::remove(bank.c_str());
                    caused = mkdir(bank.c_str(), 0755) == 0;
                }
                const Pixels before = Snap(m, c, container);
                save_by_list(false);
                const Pixels failed = Snap(m, c, container);
                save(std::string("au_u04_") + causes[cause] + ".png", failed);
                const std::string present_failed = PresentPreset(t, c, m, shown_unit);
                const bool untouched = cause == 0 ? ReadFile(bank) == good : cause == 1 ? ReadFile(bank) == Bytes{'B', 'a', 'd'} : ReadFile(bank).empty();
                const bool refused_here = caused && untouched && Apart(before, failed) > 0.0005 && present_failed.find("U2") == std::string::npos;
                refused += refused_here ? 1 : 0;
                no_dialog = no_dialog && VisibleWindows(m) == windows_open;
                if (lock >= 0) close(lock);
                if (cause == 1) WriteFile(bank, good.data(), good.size());
                if (cause == 2) {
                    rmdir(bank.c_str());
                    WriteFile(bank, good.data(), good.size());
                }
                save_by_list(false);
                const Pixels saved = Snap(m, c, container);
                save(std::string("au_u04_") + causes[cause] + "-again.png", saved);
                const std::string present_saved = PresentPreset(t, c, m, shown_unit);
                const bool through = slot_used(1, "404") && present_saved.find("U2 404") != std::string::npos && Apart(failed, saved) > 0.0005;
                again += through ? 1 : 0;
                no_dialog = no_dialog && VisibleWindows(m) == windows_open;
                if (!refused_here || !through) {
                    wrong += std::string(" [") + causes[cause] + ": caused " + std::to_string(caused) + ", file as it was " + std::to_string(untouched)
                             + ", shown \"" + present_failed + "\"; again \"" + present_saved + "\"]";
                }
                close_view();
                CloseUnit(t, shown_unit);
                shown_unit = nullptr;
            }
            rmdir(bank.c_str());
            if (!source.empty()) {
                setenv("MULTITAP_USER_BANK", source.c_str(), 1);
            } else {
                unsetenv("MULTITAP_USER_BANK");
            }
            Report(refused == 3 && again == 3 && cancelled == 3 && no_dialog,
                   "U04 AU: in the AU's window (Expert Wide) the save of the edited patch to U2 with the bank busy, damaged and unreadable "
                   "refused with a notice, the file as it was: %d/3; the cause taken away, the same save goes through: %d/3; Escape while "
                   "naming saves nothing %d/3; no window of its own %d%s", refused, again, cancelled, no_dialog, wrong.c_str());
        }
        // NP/R-42 AU: the window, a project and the host's Patch one after the other, the unit played or not in between - a channel that is
        // not played passes nothing on. Patch is the host's only word here, so it plays, in the song and standing; but the window's own value
        // on its way back does not take away a new preset chosen after it, nor does the project's own, given again with the first
        // block while the song stands. A project that comes ends the waiting for what was chosen before it. 86 and 87 of the list are the
        // original's 922 and 923, the last before the new ones from 88 on; the arrows go 86, 87 and the first of those the browser has.
        {
            const programs::Preset* first_new = nullptr;
            for (const programs::Preset& one : programs::kTable) {
                if (first_new == nullptr && one.program >= programs::kRunFirst && one.browser == programs::Listed) first_new = &one;
            }
            const int program = first_new != nullptr ? first_new->program : -1;
            constexpr int k86 = 85, k87 = 86, k87Number = 923;
            struct HostCallbacks {
                void* data;
                void* beat_and_tempo;
                void* time_location;
                OSStatus (*transport)(void*, std::uint8_t*, std::uint8_t*, double*, std::uint8_t*, double*, double*);
                void* transport2;
            };
            bool rolling = false;
            const HostCallbacks callbacks{&rolling, nullptr, nullptr,
                                          [](void* data, std::uint8_t* playing, std::uint8_t* changed, double* sample, std::uint8_t* cycling, double*, double*) -> OSStatus {
                                              *playing = *static_cast<const bool*>(data) ? 1 : 0;
                                              *changed = 0;
                                              *sample = 0.0;
                                              *cycling = 0;
                                              return 0;
                                          },
                                          nullptr};
            shown_unit = OpenUnit(t);
            const bool ready = shown_unit != nullptr && t.AudioUnitSetProperty(shown_unit, 27, 0, 0, &callbacks, sizeof(callbacks)) == 0 && open_view();
            const auto patch = [&](int place) { c.AudioUnitSetParameter(shown_unit, 0, 0, 0, static_cast<float>(place), 0); };      // as the host's lane does
            const auto play = [&](bool song) {
                rolling = song;
                Render(t, shown_unit, 4);
                c.Pump(0.1);
            };
            // What a project saved now has: a new preset's number in the list, or the original's number.
            const auto plays = [&]() {
                const Bytes data = StateEntry(c, m, TakeState(t, c, m, shown_unit), "data");
                const char mark[] = {'N', 'P', '0', '1'};
                const auto tail = std::search(data.begin(), data.end(), mark, mark + 4);
                const auto number = [&](std::size_t at) { return at + 4 <= data.size() ? data[at] | data[at + 1] << 8 | data[at + 2] << 16 | data[at + 3] << 24 : -1; };
                const int playing = tail != data.end() ? number(static_cast<std::size_t>(tail - data.begin()) + 12) : 0;
                return playing != 0 ? playing - 2000 : number(8);
            };
            const auto arrow = [&](int x) { press(x, 31, 1, 1); };      // Modern's arrows, at 100 %: 165 the preset before, 195 the next
            std::string steps;
            const auto note = [&](bool good) { steps += good ? "1" : "0"; };
            Bytes project;
            if (ready) {
                patch(k86);
                play(false);
                arrow(195);                         // 87, told the host ...
                arrow(195);                         // ... and the first of the new, of which it knows nothing; not a block between
                note(plays() == program);
                play(true);
                note(plays() == program);           // 87's own value came back with the first block of the song
                project = TakeState(t, c, m, shown_unit);
                patch(k87);
                play(true);
                note(plays() == k87Number);         // a lane at 87
                patch(k86);
                play(false);
                arrow(195);                         // 87 again, on its way when the project comes
                note(GiveState(t, c, m, shown_unit, project) && plays() == program);
                patch(k87);
                play(true);
                note(plays() == k87Number);         // and the lane's first value there is the lane's
                note(GiveState(t, c, m, shown_unit, project));
                patch(k87);
                play(false);
                note(plays() == program);           // what the project has, given again with its first block
                play(false);
                const mac::String name("87");
                const AUPreset same{k87, name.get()};
                note(t.AudioUnitSetProperty(shown_unit, 36, 0, 0, &same, sizeof(same)) == 0);
                play(false);
                note(plays() == k87Number);         // chosen in the host's menu of presets, the song standing
                // The last chosen plays, wherever: the host's 87 waits at the wrapper as the window goes on to the first of the new; and
                // 87 in the window, that new one, then 87 in the host's menu, some time on and with no block between.
                patch(k86);
                play(false);
                patch(k87);
                c.Pump(0.1);
                arrow(195);
                note(plays() == program);
                play(true);
                note(plays() == program);
                patch(k86);
                play(false);
                arrow(195);
                arrow(195);
                c.Pump(0.4);
                note(plays() == program && t.AudioUnitSetProperty(shown_unit, 36, 0, 0, &same, sizeof(same)) == 0);
                c.Pump(0.15);
                note(plays() == k87Number);         // a project saved now has it, no block since
                play(false);
                note(plays() == k87Number);
                // A project, its own Patch given again by the host, then the next of the new in the window, and only now the song: that is what plays.
                note(GiveState(t, c, m, shown_unit, project));
                patch(k87);
                c.Pump(0.15);
                arrow(195);
                const int next = plays();
                play(true);
                note(next > program && next <= programs::kRunLast && plays() == next);
            }
            close_view();
            CloseUnit(t, shown_unit);
            shown_unit = nullptr;
            Report(steps == "1111111111111111", "NP/R-42 AU: 87 and %d by the window's arrows with no block between - %d, with 87's value back, too; a lane at 87 plays 87; 87 chosen and not passed on, "
                   "a project of %d over 87: a lane at 87 plays 87; the project's own Patch given again with its first block leaves %d, 87 in the host's menu of presets plays 87; 87 by the host "
                   "and then %d in the window plays %d, and 87 in the menu after both of them 87, kept at once, with no block between; the project's own 87 again, and then the next new one in the window plays that (%s)",
                   program, program, program, program, program, program, steps.c_str());
        }
        m.Send<void>(host_window, "close");
        if (factory != nullptr) m.Send<void>(factory, "release");
        if (fresh_cocoa.bundle != nullptr) m.CFRelease(fresh_cocoa.bundle);
        if (fresh_cocoa.name != nullptr) m.CFRelease(fresh_cocoa.name);
        CloseUnit(t, fresh);
    }

    t.AudioUnitUninitialize(unit);
    t.AudioComponentInstanceDispose(unit);
    std::printf("%d checks passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
