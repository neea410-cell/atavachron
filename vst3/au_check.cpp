// au_check: the Audio Unit as Logic meets it - found by the system among the installed components, opened, played
// through, its window asked for - and compared with the VST3 of the same file: the same sound, to the bit.
//   au_check <the VST3's binary (Atavachron.vst3/Contents/MacOS/Atavachron)> <folder for its pictures>
// The component must be installed (~/Library/Audio/Plug-Ins/Components) and the system told (build_mac.sh does both).
// macOS only; nothing of Apple's SDK: AudioToolbox and AppKit are opened at run time, as the plug-in opens them.

#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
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

}  // namespace

int main(int count, char** arguments) {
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

    t.AudioUnitUninitialize(unit);
    t.AudioComponentInstanceDispose(unit);
    std::printf("%d checks passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
