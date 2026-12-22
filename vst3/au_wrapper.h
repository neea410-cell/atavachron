// The Audio Unit (version 2) of the plug-in, for Logic, GarageBand and every other AU host on macOS. It is a small VST3
// host inside the plug-in: an AU instance makes the plug-in through its own factory and drives it through the same
// interfaces a VST3 host uses - the sound through process(), the project's state through getState()/setState(), the
// host's parameters as parameter changes, the window as the IPlugView that VST3 hosts attach. Apple's AU interface is
// C: the few structures it passes are declared here with Apple's layouts, and AudioToolbox and CoreFoundation are
// opened at run time, as the window's libraries are. Part of multitap_vst3.cpp, inside its namespace, on macOS only.

namespace au {

using OSStatus = std::int32_t;
using AudioUnit = void*;
using AudioUnitPropertyID = std::uint32_t;
using AudioUnitScope = std::uint32_t;
using AudioUnitElement = std::uint32_t;
using AudioUnitParameterID = std::uint32_t;
using Boolean = unsigned char;

constexpr OSStatus kNoErr = 0, kParamError = -50, kInvalidProperty = -10879, kInvalidParameter = -10878, kInvalidElement = -10877,
                   kNoConnection = -10876, kTooManyFramesToProcess = -10874, kFormatNotSupported = -10868, kUninitialized = -10867,
                   kInvalidScope = -10866, kPropertyNotWritable = -10865, kInvalidPropertyValue = -10851, kInitialized = -10849;
constexpr AudioUnitScope kGlobal = 0, kInput = 1, kOutput = 2;
constexpr AudioUnitPropertyID kClassInfo = 0, kMakeConnection = 1, kSampleRate = 2, kParameterList = 3, kParameterInfo = 4,
                              kCPULoad = 6, kStreamFormat = 8, kElementCount = 11, kLatency = 12, kSupportedNumChannels = 13,
                              kMaximumFramesPerSlice = 14, kParameterValueStrings = 16, kTailTime = 20, kBypassEffect = 21,
                              kLastRenderError = 22, kSetRenderCallback = 23, kFactoryPresets = 24, kRenderQuality = 26,
                              kHostCallbacks = 27, kInPlaceProcessing = 29, kCocoaUI = 31, kParameterStringFromValue = 33,
                              kPresentPreset = 36, kOfflineRender = 37, kShouldAllocateBuffer = 51, kNickName = 54;
constexpr AudioUnitPropertyID kOwnInstance = 0x41746176;    // 'Atav': the instance behind an AudioUnit, for our own view's factory
constexpr std::uint32_t kFormatLinearPCM = 0x6C70636D;      // 'lpcm'
constexpr std::uint32_t kFormatFlagsFloat = 1u, kFormatFlagIsPacked = 8u, kFormatFlagIsNonInterleaved = 1u << 5;
constexpr std::uint32_t kParameterUnitGeneric = 0, kParameterUnitIndexed = 1;
constexpr std::uint32_t kParameterFlagCFNameRelease = 1u << 4, kParameterFlagValuesHaveStrings = 1u << 21,
                        kParameterFlagHasCFNameString = 1u << 27, kParameterFlagIsReadable = 1u << 30, kParameterFlagIsWritable = 1u << 31;
constexpr std::uint32_t kRenderPre = 1u << 2, kRenderPost = 1u << 3;
constexpr std::uint32_t kTypeEffect = 0x61756678, kSubtype = 0x41747663, kManufacturer = 0x41726348;   // 'aufx' 'Atvc' 'ArcH'
// The selectors of AudioComponentPlugInInterface's Lookup
constexpr std::int16_t kInitializeSelect = 1, kUninitializeSelect = 2, kGetPropertyInfoSelect = 3, kGetPropertySelect = 4,
                       kSetPropertySelect = 5, kGetParameterSelect = 6, kSetParameterSelect = 7, kResetSelect = 9,
                       kAddPropertyListenerSelect = 10, kRemovePropertyListenerSelect = 11, kRenderSelect = 14,
                       kAddRenderNotifySelect = 15, kRemoveRenderNotifySelect = 16, kScheduleParametersSelect = 17,
                       kRemovePropertyListenerWithUserDataSelect = 18;

struct AudioStreamBasicDescription {
    double mSampleRate;
    std::uint32_t mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel, mReserved;
};
struct AudioBuffer {
    std::uint32_t mNumberChannels;
    std::uint32_t mDataByteSize;
    void* mData;
};
struct AudioBufferList {
    std::uint32_t mNumberBuffers;
    AudioBuffer mBuffers[2];                        // as many as this plug-in ever has
};
struct SMPTETime {
    std::int16_t mSubframes, mSubframeDivisor;
    std::uint32_t mCounter, mType, mFlags;
    std::int16_t mHours, mMinutes, mSeconds, mFrames;
};
struct AudioTimeStamp {
    double mSampleTime;
    std::uint64_t mHostTime;
    double mRateScalar;
    std::uint64_t mWordClockTime;
    SMPTETime mSMPTETime;
    std::uint32_t mFlags, mReserved;
};
using AURenderCallback = OSStatus (*)(void*, std::uint32_t*, const AudioTimeStamp*, std::uint32_t, std::uint32_t, AudioBufferList*);
struct AURenderCallbackStruct {
    AURenderCallback inputProc;
    void* inputProcRefCon;
};
struct AudioUnitConnection {
    AudioUnit sourceAudioUnit;
    std::uint32_t sourceOutputNumber, destInputNumber;
};
struct AUChannelInfo {
    std::int16_t inChannels, outChannels;
};
struct AudioUnitParameterInfo {
    char name[52];
    mac::CFStringRef unitName;
    std::uint32_t clumpID;
    mac::CFStringRef cfNameString;
    std::uint32_t unit;
    float minValue, maxValue, defaultValue;
    std::uint32_t flags;
};
struct AUPreset {
    std::int32_t presetNumber;
    mac::CFStringRef presetName;
};
struct AudioUnitCocoaViewInfo {
    mac::CFTypeRef mCocoaAUViewBundleLocation;      // a CFURL
    mac::CFStringRef mCocoaAUViewClass[1];
};
struct AudioUnitParameterStringFromValue {
    AudioUnitParameterID inParamID;
    const float* inValue;
    mac::CFStringRef outString;
};
struct HostCallbackInfo {
    void* hostUserData;
    OSStatus (*beatAndTempoProc)(void*, double*, double*);
    OSStatus (*musicalTimeLocationProc)(void*, std::uint32_t*, float*, std::uint32_t*, double*);
    OSStatus (*transportStateProc)(void*, Boolean*, Boolean*, double*, Boolean*, double*, double*);
    OSStatus (*transportStateProc2)(void*, Boolean*, Boolean*, Boolean*, double*, Boolean*, double*, double*);
};
struct AudioUnitParameter {
    AudioUnit mAudioUnit;
    AudioUnitParameterID mParameterID;
    AudioUnitScope mScope;
    AudioUnitElement mElement;
};
struct AudioUnitEvent {
    std::uint32_t mEventType;                       // 1: a gesture begins, 2: it ends
    union {
        AudioUnitParameter mParameter;
        struct {
            AudioUnit mAudioUnit;
            AudioUnitPropertyID mPropertyID;
            AudioUnitScope mScope;
            AudioUnitElement mElement;
        } mProperty;
    } mArgument;
};
struct AudioUnitParameterEvent {
    AudioUnitScope scope;
    AudioUnitElement element;
    AudioUnitParameterID parameter;
    std::uint32_t eventType;                        // 1: immediate, 2: ramped
    union {
        struct {
            std::int32_t startBufferOffset;
            std::uint32_t durationInFrames;
            float startValue, endValue;
        } ramp;
        struct {
            std::uint32_t bufferOffset;
            float value;
        } immediate;
    } eventValues;
};
using PropertyListener = void (*)(void*, AudioUnit, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement);
using AudioComponentMethod = void (*)();
struct AudioComponentPlugInInterface {
    OSStatus (*Open)(void* self, AudioUnit instance);
    OSStatus (*Close)(void* self);
    AudioComponentMethod (*Lookup)(std::int16_t selector);
    void* reserved;
};

/// What the AU calls of AudioToolbox and CoreFoundation besides the window's (platform_mac.h).
struct Api {
    OSStatus (*AudioUnitRender)(AudioUnit, std::uint32_t*, const AudioTimeStamp*, std::uint32_t, std::uint32_t, AudioBufferList*) = nullptr;
    OSStatus (*AudioUnitGetProperty)(AudioUnit, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement, void*, std::uint32_t*) = nullptr;
    OSStatus (*AUParameterListenerNotify)(void*, void*, const AudioUnitParameter*) = nullptr;
    OSStatus (*AUEventListenerNotify)(void*, void*, const AudioUnitEvent*) = nullptr;
    mac::CFTypeRef (*CFDataCreate)(const void*, const std::uint8_t*, mac::CFIndex) = nullptr;
    mac::CFIndex (*CFDataGetLength)(mac::CFTypeRef) = nullptr;
    const std::uint8_t* (*CFDataGetBytePtr)(mac::CFTypeRef) = nullptr;
    void* (*CFDictionaryCreateMutable)(const void*, mac::CFIndex, const void*, const void*) = nullptr;
    void (*CFDictionarySetValue)(void*, const void*, const void*) = nullptr;
    const void* (*CFDictionaryGetValue)(mac::CFDictionaryRef, const void*) = nullptr;
    unsigned long (*CFGetTypeID)(mac::CFTypeRef) = nullptr;
    unsigned long (*CFDataGetTypeID)() = nullptr;
    unsigned long (*CFDictionaryGetTypeID)() = nullptr;
    mac::CFTypeRef (*CFArrayCreate)(const void*, const void**, mac::CFIndex, const void*) = nullptr;
    const void* kCFTypeArrayCallBacks = nullptr;
    mac::CFTypeRef (*CFURLCreateFromFileSystemRepresentation)(const void*, const std::uint8_t*, mac::CFIndex, Boolean) = nullptr;
    mac::CFTypeRef (*CFRetain)(mac::CFTypeRef) = nullptr;
    unsigned long (*CFStringGetTypeID)() = nullptr;
    bool loaded = false;

    static Api& Get() {
        static Api api = Load();
        return api;
    }

  private:
    template <typename Function>
    static bool Find(void* library, const char* name, Function& function) {
        function = reinterpret_cast<Function>(dlsym(library, name));
        return function != nullptr;
    }
    static Api Load() {
        Api api;
        void* toolbox = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_NOW | RTLD_GLOBAL);
        void* core = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
        if (toolbox == nullptr || core == nullptr || !mac::Api::Get().loaded) {
            return api;
        }
        api.loaded = Find(toolbox, "AudioUnitRender", api.AudioUnitRender) && Find(toolbox, "AudioUnitGetProperty", api.AudioUnitGetProperty)
            && Find(toolbox, "AUParameterListenerNotify", api.AUParameterListenerNotify)
            && Find(toolbox, "AUEventListenerNotify", api.AUEventListenerNotify) && Find(core, "CFDataCreate", api.CFDataCreate)
            && Find(core, "CFDataGetLength", api.CFDataGetLength) && Find(core, "CFDataGetBytePtr", api.CFDataGetBytePtr)
            && Find(core, "CFDictionaryCreateMutable", api.CFDictionaryCreateMutable)
            && Find(core, "CFDictionarySetValue", api.CFDictionarySetValue) && Find(core, "CFDictionaryGetValue", api.CFDictionaryGetValue)
            && Find(core, "CFGetTypeID", api.CFGetTypeID) && Find(core, "CFDataGetTypeID", api.CFDataGetTypeID)
            && Find(core, "CFDictionaryGetTypeID", api.CFDictionaryGetTypeID) && Find(core, "CFArrayCreate", api.CFArrayCreate)
            && Find(core, "kCFTypeArrayCallBacks", api.kCFTypeArrayCallBacks)
            && Find(core, "CFURLCreateFromFileSystemRepresentation", api.CFURLCreateFromFileSystemRepresentation)
            && Find(core, "CFRetain", api.CFRetain) && Find(core, "CFStringGetTypeID", api.CFStringGetTypeID);
        return api;
    }
};

/// A CFString of a VST3 string (UTF-16), owned by whoever it is given to.
inline mac::CFStringRef MakeString(const Steinberg_char16* text) {
    std::size_t length = 0;
    while (length < 128 && text[length] != 0) {
        ++length;
    }
    return mac::Api::Get().CFStringCreateWithCharacters(nullptr, reinterpret_cast<const std::uint16_t*>(text), static_cast<mac::CFIndex>(length));
}

/// The plug-in's state bytes, written and read as the VST3 host's stream does.
struct Bytes {
    Face face;
    std::vector<unsigned char> bytes;
    std::int64_t at = 0;
    Bytes() { face = Face{&kTable, this}; }
    Steinberg_IBStream* AsStream() { return reinterpret_cast<Steinberg_IBStream*>(&face); }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IBStream_iid);
        *object = known ? face : nullptr;
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Hold(void*) { return 1; }      // it lives on the caller's stack
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Read(void* face, void* buffer, Steinberg_int32 count, Steinberg_int32* done) {
        Bytes& stream = Of<Bytes>(face);
        const std::int64_t left = static_cast<std::int64_t>(stream.bytes.size()) - stream.at;
        const std::int32_t taken = count < 0 ? 0 : static_cast<std::int32_t>(left < count ? (left > 0 ? left : 0) : count);
        if (taken > 0) {
            std::memcpy(buffer, stream.bytes.data() + stream.at, static_cast<std::size_t>(taken));
        }
        stream.at += taken;
        if (done != nullptr) {
            *done = taken;
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Write(void* face, void* buffer, Steinberg_int32 count, Steinberg_int32* done) {
        Bytes& stream = Of<Bytes>(face);
        if (count < 0) {
            return Steinberg_kInvalidArgument;
        }
        if (stream.at + count > static_cast<std::int64_t>(stream.bytes.size())) {
            stream.bytes.resize(static_cast<std::size_t>(stream.at + count));
        }
        std::memcpy(stream.bytes.data() + stream.at, buffer, static_cast<std::size_t>(count));
        stream.at += count;
        if (done != nullptr) {
            *done = count;
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Seek(void* face, Steinberg_int64 to, Steinberg_int32 mode, Steinberg_int64* result) {
        Bytes& stream = Of<Bytes>(face);
        const std::int64_t from = mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekSet ? 0
            : mode == Steinberg_IBStream_IStreamSeekMode_kIBSeekCur ? stream.at : static_cast<std::int64_t>(stream.bytes.size());
        stream.at = from + to < 0 ? 0 : from + to;
        if (result != nullptr) {
            *result = stream.at;
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Tell(void* face, Steinberg_int64* at) {
        *at = Of<Bytes>(face).at;
        return Steinberg_kResultOk;
    }
    static const Steinberg_IBStreamVtbl kTable;
};
const Steinberg_IBStreamVtbl Bytes::kTable = {&Bytes::Query, &Bytes::Hold, &Bytes::Hold, &Bytes::Read, &Bytes::Write, &Bytes::Seek, &Bytes::Tell};

class Unit;

/// The parameters' new values for one block, as a VST3 host hands them to process(): one value each.
struct Changes {
    struct Queue {
        Face face;
        Steinberg_Vst_ParamID id = 0;
        double value = 0.0;
    };
    Face face;
    Queue queues[kParameterCount + 1];
    int count = 0;
    Changes() {
        face = Face{&kTable, this};
        for (Queue& queue : queues) {
            queue.face = Face{&kQueueTable, &queue};
        }
    }
    Steinberg_Vst_IParameterChanges* AsChanges() { return reinterpret_cast<Steinberg_Vst_IParameterChanges*>(&face); }
    void Add(Steinberg_Vst_ParamID id, double value) {
        if (count < kParameterCount + 1) {
            queues[count].id = id;
            queues[count].value = value;
            ++count;
        }
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IParameterChanges_iid);
        *object = known ? face : nullptr;
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Hold(void*) { return 1; }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE Count(void* face) { return Of<Changes>(face).count; }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE Data(void* face, Steinberg_int32 index) {
        Changes& changes = Of<Changes>(face);
        return index >= 0 && index < changes.count ? reinterpret_cast<Steinberg_Vst_IParamValueQueue*>(&changes.queues[index].face) : nullptr;
    }
    static Steinberg_Vst_IParamValueQueue* SMTG_STDMETHODCALLTYPE AddData(void*, const Steinberg_Vst_ParamID*, Steinberg_int32*) { return nullptr; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE QueueQuery(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IParamValueQueue_iid);
        *object = known ? face : nullptr;
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_Vst_ParamID SMTG_STDMETHODCALLTYPE Id(void* face) { return Of<Queue>(face).id; }
    static Steinberg_int32 SMTG_STDMETHODCALLTYPE Points(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Point(void* face, Steinberg_int32 index, Steinberg_int32* offset, Steinberg_Vst_ParamValue* value) {
        if (index != 0) {
            return Steinberg_kInvalidArgument;
        }
        *offset = 0;
        *value = Of<Queue>(face).value;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE AddPoint(void*, Steinberg_int32, Steinberg_Vst_ParamValue, Steinberg_int32*) {
        return Steinberg_kResultFalse;
    }
    static const Steinberg_Vst_IParameterChangesVtbl kTable;
    static const Steinberg_Vst_IParamValueQueueVtbl kQueueTable;
};
const Steinberg_Vst_IParameterChangesVtbl Changes::kTable = {&Changes::Query, &Changes::Hold, &Changes::Hold, &Changes::Count, &Changes::Data,
                                                             &Changes::AddData};
const Steinberg_Vst_IParamValueQueueVtbl Changes::kQueueTable = {&Changes::QueueQuery, &Changes::Hold, &Changes::Hold, &Changes::Id,
                                                                 &Changes::Points, &Changes::Point, &Changes::AddPoint};

/// One Audio Unit: the plug-in it made, the formats and connections the host set, the parameters as the host sees them.
class Unit {
  public:
    AudioComponentPlugInInterface interface;        // first: the host's pointer to it is the instance's
    AudioUnit instance = nullptr;

    Unit() {
        interface = AudioComponentPlugInInterface{&Unit::Open, &Unit::Close, &Unit::Lookup, nullptr};
        handler_ = Face{&kHandlerTable, this};
        for (int i = 0; i < kParameterCount; ++i) {
            values_[i].store(0.0f, std::memory_order_relaxed);
            pending_[i].store(false, std::memory_order_relaxed);
        }
    }
    static Unit& Of(void* self) { return *static_cast<Unit*>(self); }

    // ---- the parameters the AU shows: the VST3 parameters but the bypass (a property in AU) ----------------------------
    struct Shown {
        Steinberg_Vst_ParamID id;
        int index;                                  // the VST3 parameter's index
        int steps;                                  // > 0: an AU indexed parameter of steps + 1 values (the patch)
        float fallback;
    };
    int ShownCount() const { return static_cast<int>(shown_.size()); }
    const Shown* Find(AudioUnitParameterID id) const {
        for (const Shown& shown : shown_) {
            if (shown.id == id) {
                return &shown;
            }
        }
        return nullptr;
    }
    /// The AU's value of a parameter as VST3's normalized value, and back.
    static double Normalized(const Shown& shown, float value) {
        return shown.steps > 0 ? std::clamp(static_cast<double>(value), 0.0, double(shown.steps)) / shown.steps
                               : std::clamp(static_cast<double>(value), 0.0, 1.0);
    }
    static float FromNormalized(const Shown& shown, double normalized) {
        return shown.steps > 0 ? static_cast<float>(std::lround(normalized * shown.steps)) : static_cast<float>(normalized);
    }

    /// A parameter set: kept for GetParameter, handed to process() at the next block, shown in the window. The slot's
    /// count of writes is odd while it is written and moves on with each write: RefreshValues sees a value the host sets
    /// meanwhile, whatever the order its stores are seen in.
    void Set(const Shown& shown, float value, bool tell_listeners) {
        const int slot = shown.index;
        writes_[slot].fetch_add(1, std::memory_order_acq_rel);
        values_[slot].store(value, std::memory_order_release);     // seen with it: the count already moved
        pending_[slot].store(true, std::memory_order_release);
        to_show_[slot].store(true, std::memory_order_release);
        writes_[slot].fetch_add(1, std::memory_order_release);
        if (tell_listeners) {
            Notify(shown.id);
        }
    }
    void Notify(AudioUnitParameterID id) {
        Api& a = Api::Get();
        const AudioUnitParameter parameter{instance, id, kGlobal, 0};
        a.AUParameterListenerNotify(nullptr, nullptr, &parameter);
    }
    void Gesture(AudioUnitParameterID id, std::uint32_t type) {
        AudioUnitEvent event{};
        event.mEventType = type;
        event.mArgument.mParameter = AudioUnitParameter{instance, id, kGlobal, 0};
        Api::Get().AUEventListenerNotify(nullptr, nullptr, &event);
    }
    void PropertyChanged(AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element) {
        const std::vector<Listener> listeners = listeners_;
        for (const Listener& listener : listeners) {
            if (listener.id == id) {
                listener.proc(listener.data, instance, id, scope, element);
            }
        }
    }
    /// What the window shows follows the host's values (on the main thread, from the timer).
    void ShowValues() {
        if (bypass_to_show_.exchange(false, std::memory_order_acq_rel)) {
            controller_->lpVtbl->setParamNormalized(controller_, kBypassParameter, bypass_ ? 1.0 : 0.0);
        }
        for (const Shown& shown : shown_) {
            if (to_show_[shown.index].exchange(false, std::memory_order_acq_rel)) {
                controller_->lpVtbl->setParamNormalized(controller_, shown.id, Normalized(shown, values_[shown.index].load(std::memory_order_relaxed)));
            }
        }
    }
    /// After a state was recalled: the host's values from the plug-in's, and the host told.
    void TakeValues() {
        for (const Shown& shown : shown_) {
            values_[shown.index].store(FromNormalized(shown, controller_->lpVtbl->getParamNormalized(controller_, shown.id)), std::memory_order_relaxed);
            pending_[shown.index].store(false, std::memory_order_relaxed);
            Notify(shown.id);
        }
        bypass_ = controller_->lpVtbl->getParamNormalized(controller_, kBypassParameter) >= 0.5;
    }
    /// The plug-in has changed Morph of its own (restartComponent with kParamValuesChanged: Capture, Use A/B, a demo,
    /// 0.7): the host's value follows the controller's and its listeners are told - Logic then shows and records where
    /// Morph is. The processor has it already. Morph alone: the plug-in moves no other parameter without telling the host
    /// by an edit, and LEVEL's value in the controller is its step's, not the host's. A value the host has just set and
    /// the window not yet shown is newer and stays - also one the host sets while this looks: the slot's count of writes
    /// (Set) is read before and after; if it moved, what the host wrote is put back and handed to the processor again.
    void RefreshValues() {
        const Shown* morph = Find(kMorphParameter);
        if (morph == nullptr) {
            return;
        }
        const int slot = morph->index;
        const std::uint32_t writes = writes_[slot].load(std::memory_order_acquire);
        if ((writes & 1u) != 0) {
            return;                                 // the host is setting it just now: its value is the newer
        }
        const float before = values_[slot].load(std::memory_order_acquire);
        if (pending_[slot].load(std::memory_order_acquire) || to_show_[slot].load(std::memory_order_acquire)) {
            return;
        }
        const float value = FromNormalized(*morph, controller_->lpVtbl->getParamNormalized(controller_, morph->id));
        float seen = before;
        if (value == before || !values_[slot].compare_exchange_strong(seen, value, std::memory_order_acq_rel)) {
            return;
        }
        if (writes_[slot].load(std::memory_order_acquire) != writes) {
            float mine = value;
            values_[slot].compare_exchange_strong(mine, before, std::memory_order_acq_rel);
            pending_[slot].store(true, std::memory_order_release);
            return;
        }
        Notify(morph->id);
    }

    // ---- what the window's edits tell the host (the VST3 component handler) -----------------------------------------
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE HandlerQuery(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_Vst_IComponentHandler_iid);
        *object = known ? face : nullptr;
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE HandlerHold(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE BeginEdit(void* face, Steinberg_Vst_ParamID id) {
        Unit& unit = ::Of<Unit>(face);
        if (unit.Find(id) != nullptr) {
            unit.Gesture(id, 1);
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE PerformEdit(void* face, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue value) {
        Unit& unit = ::Of<Unit>(face);
        if (id == kBypassParameter) {
            unit.bypass_ = value >= 0.5;
            unit.pending_bypass_.store(true, std::memory_order_release);
            unit.PropertyChanged(kBypassEffect, kGlobal, 0);
        } else if (const Shown* shown = unit.Find(id)) {
            unit.values_[shown->index].store(FromNormalized(*shown, value), std::memory_order_relaxed);
            unit.pending_[shown->index].store(true, std::memory_order_release);
            unit.Notify(id);
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE EndEdit(void* face, Steinberg_Vst_ParamID id) {
        Unit& unit = ::Of<Unit>(face);
        if (unit.Find(id) != nullptr) {
            unit.Gesture(id, 2);
        }
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Restart(void* face, Steinberg_int32 flags) {
        Unit& unit = ::Of<Unit>(face);
        if ((flags & Steinberg_Vst_RestartFlags_kParamValuesChanged) != 0) {
            unit.RefreshValues();
        }
        unit.PropertyChanged(kParameterList, kGlobal, 0);   // the controls' names follow the patch
        return Steinberg_kResultOk;
    }
    static const Steinberg_Vst_IComponentHandlerVtbl kHandlerTable;

    // ---- AudioComponentPlugInInterface ------------------------------------------------------------------------------
    static OSStatus Open(void* self, AudioUnit instance) {
        Unit& unit = Of(self);
        unit.instance = instance;
        void* object = nullptr;
        auto* plugins = reinterpret_cast<Steinberg_IPluginFactory*>(&factory);
        if (!Api::Get().loaded
            || plugins->lpVtbl->createInstance(plugins, kClassId, Steinberg_Vst_IComponent_iid, &object) != Steinberg_kResultOk) {
            return kParamError;
        }
        KeepLoaded();
        unit.component_ = static_cast<Steinberg_Vst_IComponent*>(object);
        unit.component_->lpVtbl->initialize(unit.component_, nullptr);
        unit.component_->lpVtbl->queryInterface(unit.component_, Steinberg_Vst_IAudioProcessor_iid, &object);
        unit.processor_ = static_cast<Steinberg_Vst_IAudioProcessor*>(object);
        unit.component_->lpVtbl->queryInterface(unit.component_, Steinberg_Vst_IEditController_iid, &object);
        unit.controller_ = static_cast<Steinberg_Vst_IEditController*>(object);
        unit.controller_->lpVtbl->setComponentHandler(unit.controller_, reinterpret_cast<Steinberg_Vst_IComponentHandler*>(&unit.handler_));
        const int count = unit.controller_->lpVtbl->getParameterCount(unit.controller_);
        for (int index = 0; index < count && index < kParameterCount; ++index) {
            Steinberg_Vst_ParameterInfo info{};
            unit.controller_->lpVtbl->getParameterInfo(unit.controller_, index, &info);
            if (info.id == kBypassParameter) {
                continue;
            }
            const int steps = info.id == kPatchParameter ? info.stepCount : 0;
            Shown shown{info.id, index, steps, 0.0f};
            shown.fallback = FromNormalized(shown, info.defaultNormalizedValue);
            unit.shown_.push_back(shown);
            unit.values_[index].store(FromNormalized(shown, unit.controller_->lpVtbl->getParamNormalized(unit.controller_, info.id)),
                                      std::memory_order_relaxed);
        }
        // The window's values follow the host's on the main thread.
        mac::Api& m = mac::Api::Get();
        mac::CFRunLoopTimerContext context = {0, &unit, nullptr, nullptr, nullptr};
        unit.timer_ = m.CFRunLoopTimerCreate(nullptr, m.CFAbsoluteTimeGetCurrent() + 0.05, 0.05, 0, 0, &Unit::OnTimer, &context);
        if (unit.timer_ != nullptr) {
            m.CFRunLoopAddTimer(m.CFRunLoopGetMain(), unit.timer_, *m.kCFRunLoopCommonModes);
        }
        return kNoErr;
    }
    static void OnTimer(mac::CFRunLoopTimerRef, void* info) { static_cast<Unit*>(info)->ShowValues(); }
    static OSStatus Close(void* self) {
        Unit* unit = &Of(self);
        mac::Api& m = mac::Api::Get();
        if (unit->timer_ != nullptr) {
            m.CFRunLoopTimerInvalidate(unit->timer_);
            m.CFRelease(unit->timer_);
        }
        if (unit->initialized_) {
            Uninitialize(self);
        }
        if (unit->component_ != nullptr) {
            unit->controller_->lpVtbl->setComponentHandler(unit->controller_, nullptr);
            unit->component_->lpVtbl->terminate(unit->component_);
            unit->controller_->lpVtbl->release(unit->controller_);
            unit->processor_->lpVtbl->release(unit->processor_);
            unit->component_->lpVtbl->release(unit->component_);
        }
        delete unit;
        return kNoErr;
    }
    static AudioComponentMethod Lookup(std::int16_t selector) {
        switch (selector) {
            case kInitializeSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::Initialize);
            case kUninitializeSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::Uninitialize);
            case kGetPropertyInfoSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::GetPropertyInfo);
            case kGetPropertySelect: return reinterpret_cast<AudioComponentMethod>(&Unit::GetProperty);
            case kSetPropertySelect: return reinterpret_cast<AudioComponentMethod>(&Unit::SetProperty);
            case kAddPropertyListenerSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::AddPropertyListener);
            case kRemovePropertyListenerSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::RemovePropertyListener);
            case kRemovePropertyListenerWithUserDataSelect:
                return reinterpret_cast<AudioComponentMethod>(&Unit::RemovePropertyListenerWithUserData);
            case kAddRenderNotifySelect: return reinterpret_cast<AudioComponentMethod>(&Unit::AddRenderNotify);
            case kRemoveRenderNotifySelect: return reinterpret_cast<AudioComponentMethod>(&Unit::RemoveRenderNotify);
            case kGetParameterSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::GetParameter);
            case kSetParameterSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::SetParameter);
            case kScheduleParametersSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::ScheduleParameters);
            case kRenderSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::Render);
            case kResetSelect: return reinterpret_cast<AudioComponentMethod>(&Unit::Reset);
            default: return nullptr;
        }
    }

    // ---- AudioUnit ------------------------------------------------------------------------------------------------------
    static OSStatus Initialize(void* self) {
        Unit& unit = Of(self);
        if (unit.initialized_) {
            return kNoErr;
        }
        Steinberg_Vst_SpeakerArrangement in = Steinberg_Vst_SpeakerArr_kStereo, out = Steinberg_Vst_SpeakerArr_kStereo;
        Steinberg_Vst_ProcessSetup setup{};
        setup.processMode = unit.offline_ ? Steinberg_Vst_ProcessModes_kOffline : Steinberg_Vst_ProcessModes_kRealtime;
        setup.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        setup.maxSamplesPerBlock = static_cast<Steinberg_int32>(unit.max_frames_);
        setup.sampleRate = unit.sample_rate_;
        if (unit.processor_->lpVtbl->setBusArrangements(unit.processor_, &in, 1, &out, 1) != Steinberg_kResultTrue
            || unit.processor_->lpVtbl->setupProcessing(unit.processor_, &setup) != Steinberg_kResultOk) {
            return kFormatNotSupported;
        }
        for (auto* buffer : {&unit.in_left_, &unit.in_right_, &unit.out_left_, &unit.out_right_, &unit.pulled_left_, &unit.pulled_right_}) {
            buffer->assign(unit.max_frames_, 0.0f);
        }
        if (unit.component_->lpVtbl->setActive(unit.component_, 1) != Steinberg_kResultOk) {
            return kParamError;
        }
        unit.processor_->lpVtbl->setProcessing(unit.processor_, 1);
        unit.initialized_ = true;
        return kNoErr;
    }
    static OSStatus Uninitialize(void* self) {
        Unit& unit = Of(self);
        if (unit.initialized_) {
            unit.processor_->lpVtbl->setProcessing(unit.processor_, 0);
            unit.component_->lpVtbl->setActive(unit.component_, 0);
            unit.initialized_ = false;
        }
        return kNoErr;
    }
    /// The delays emptied, as when the host stops or jumps.
    static OSStatus Reset(void* self, AudioUnitScope, AudioUnitElement) {
        Unit& unit = Of(self);
        if (unit.initialized_) {
            unit.processor_->lpVtbl->setProcessing(unit.processor_, 0);
            unit.component_->lpVtbl->setActive(unit.component_, 0);
            unit.component_->lpVtbl->setActive(unit.component_, 1);
            unit.processor_->lpVtbl->setProcessing(unit.processor_, 1);
        }
        return kNoErr;
    }

    static AudioStreamBasicDescription Format(double sample_rate, std::uint32_t channels) {
        return AudioStreamBasicDescription{sample_rate, kFormatLinearPCM, kFormatFlagsFloat | kFormatFlagIsPacked | kFormatFlagIsNonInterleaved,
                                           4, 1, 4, channels, 32, 0};
    }

    static OSStatus GetPropertyInfo(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, std::uint32_t* size,
                                    Boolean* writable) {
        Unit& unit = Of(self);
        // Where each property is: most are the whole unit's (global scope); the formats are the input's and the output's.
        const bool global = scope == kGlobal, input = scope == kInput, output = scope == kOutput;
        const bool in_or_out = (input || output) && element == 0;
        std::uint32_t bytes = 0;
        bool can_write = false;
        bool here = global;
        switch (id) {
            case kClassInfo: bytes = sizeof(void*); can_write = true; break;
            case kMakeConnection: here = input && element == 0; bytes = sizeof(AudioUnitConnection); can_write = true; break;
            case kSetRenderCallback: here = input && element == 0; bytes = sizeof(AURenderCallbackStruct); can_write = true; break;
            case kSampleRate: here = in_or_out; bytes = sizeof(double); can_write = true; break;
            case kStreamFormat: here = in_or_out; bytes = sizeof(AudioStreamBasicDescription); can_write = true; break;
            case kShouldAllocateBuffer: here = in_or_out; bytes = sizeof(std::uint32_t); can_write = true; break;
            case kElementCount: here = global || input || output; bytes = sizeof(std::uint32_t); break;
            case kParameterList:
                here = global || input || output;
                bytes = global ? static_cast<std::uint32_t>(unit.ShownCount() * sizeof(AudioUnitParameterID)) : 0;
                break;
            case kParameterInfo: bytes = sizeof(AudioUnitParameterInfo); break;
            case kLatency: case kTailTime: bytes = sizeof(double); break;
            case kSupportedNumChannels: bytes = 2 * sizeof(AUChannelInfo); break;
            case kMaximumFramesPerSlice: bytes = sizeof(std::uint32_t); can_write = true; break;
            case kParameterValueStrings: bytes = sizeof(void*); break;
            case kBypassEffect: case kInPlaceProcessing: case kOfflineRender: case kRenderQuality:
                bytes = sizeof(std::uint32_t); can_write = true; break;
            case kLastRenderError: bytes = sizeof(OSStatus); break;
            case kFactoryPresets: bytes = sizeof(void*); break;
            case kHostCallbacks: bytes = sizeof(HostCallbackInfo); can_write = true; break;
            case kCocoaUI: bytes = sizeof(AudioUnitCocoaViewInfo); break;
            case kParameterStringFromValue: bytes = sizeof(AudioUnitParameterStringFromValue); break;
            case kPresentPreset: bytes = sizeof(AUPreset); can_write = true; break;
            case kNickName: bytes = sizeof(void*); can_write = true; break;
            case kOwnInstance: bytes = sizeof(void*); break;
            default: return kInvalidProperty;
        }
        if (!here) {
            return global || input || output ? kInvalidElement : kInvalidScope;
        }
        if (size != nullptr) {
            *size = bytes;
        }
        if (writable != nullptr) {
            *writable = can_write ? 1 : 0;
        }
        return kNoErr;
    }

    static OSStatus GetProperty(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, void* data, std::uint32_t* size) {
        Unit& unit = Of(self);
        mac::Api& m = mac::Api::Get();
        Api& a = Api::Get();
        std::uint32_t needed = 0;
        Boolean writable = 0;
        const OSStatus known = GetPropertyInfo(self, id, scope, element, &needed, &writable);
        if (known != kNoErr) {
            return known;
        }
        if (data == nullptr || size == nullptr || *size < needed) {
            return kParamError;
        }
        switch (id) {
            case kClassInfo: {
                *static_cast<const void**>(data) = unit.ClassInfo();
                break;
            }
            case kSampleRate:
                *static_cast<double*>(data) = unit.sample_rate_;
                break;
            case kParameterList: {
                auto* ids = static_cast<AudioUnitParameterID*>(data);
                for (const Shown& shown : unit.shown_) {
                    *ids++ = shown.id;
                }
                break;
            }
            case kParameterInfo: {
                const Shown* shown = scope == kGlobal ? unit.Find(element) : nullptr;
                if (shown == nullptr) {
                    return kInvalidParameter;
                }
                Steinberg_Vst_ParameterInfo info{};
                unit.controller_->lpVtbl->getParameterInfo(unit.controller_, shown->index, &info);
                AudioUnitParameterInfo& out = *static_cast<AudioUnitParameterInfo*>(data);
                std::memset(&out, 0, sizeof(out));
                for (int i = 0; i < 51 && info.title[i] != 0; ++i) {
                    out.name[i] = info.title[i] < 128 ? static_cast<char>(info.title[i]) : '?';
                }
                out.cfNameString = MakeString(info.title);
                out.unit = shown->steps > 0 ? kParameterUnitIndexed : kParameterUnitGeneric;
                out.minValue = 0;
                out.maxValue = shown->steps > 0 ? float(shown->steps) : 1.0f;
                out.defaultValue = shown->fallback;
                out.flags = kParameterFlagIsReadable | kParameterFlagIsWritable | kParameterFlagHasCFNameString | kParameterFlagCFNameRelease
                            | (shown->steps > 0 ? 0u : kParameterFlagValuesHaveStrings);
                break;
            }
            case kStreamFormat: {
                if ((scope != kInput && scope != kOutput) || element != 0) {
                    return scope == kGlobal ? kInvalidScope : kInvalidElement;
                }
                *static_cast<AudioStreamBasicDescription*>(data) = Format(unit.sample_rate_, scope == kInput ? unit.in_channels_ : 2);
                break;
            }
            case kElementCount:
                *static_cast<std::uint32_t*>(data) = 1;
                break;
            case kLatency:
                *static_cast<double*>(data) = 0.0;
                break;
            case kTailTime:
                *static_cast<double*>(data) = 20.0;          // the longest delay with high feedback: some seconds of sound
                break;
            case kSupportedNumChannels: {
                auto* channels = static_cast<AUChannelInfo*>(data);
                channels[0] = AUChannelInfo{2, 2};
                channels[1] = AUChannelInfo{1, 2};          // a mono track in, stereo out
                break;
            }
            case kMaximumFramesPerSlice:
                *static_cast<std::uint32_t*>(data) = unit.max_frames_;
                break;
            case kParameterValueStrings: {
                const Shown* shown = unit.Find(element);
                if (shown == nullptr || shown->steps <= 0) {
                    return kInvalidProperty;
                }
                std::vector<const void*> names;
                for (int step = 0; step <= shown->steps; ++step) {
                    Steinberg_Vst_String128 text{};
                    unit.controller_->lpVtbl->getParamStringByValue(unit.controller_, shown->id, double(step) / shown->steps, text);
                    names.push_back(MakeString(text));
                }
                *static_cast<const void**>(data) = a.CFArrayCreate(nullptr, names.data(), static_cast<mac::CFIndex>(names.size()), a.kCFTypeArrayCallBacks);
                for (const void* name : names) {
                    m.CFRelease(name);
                }
                break;
            }
            case kBypassEffect:
                *static_cast<std::uint32_t*>(data) = unit.bypass_ ? 1 : 0;
                break;
            case kInPlaceProcessing:
                *static_cast<std::uint32_t*>(data) = 0;      // the output has buffers of its own
                break;
            case kOfflineRender:
                *static_cast<std::uint32_t*>(data) = unit.offline_ ? 1 : 0;
                break;
            case kShouldAllocateBuffer:
                *static_cast<std::uint32_t*>(data) = 1;
                break;
            case kRenderQuality:
                *static_cast<std::uint32_t*>(data) = 127;
                break;
            case kLastRenderError:
                *static_cast<OSStatus*>(data) = 0;
                break;
            case kFactoryPresets: {
                if (unit.presets_.empty()) {
                    for (int place = 0; place < kFactoryPlaces; ++place) {
                        Steinberg_Vst_String128 text{};
                        unit.controller_->lpVtbl->getParamStringByValue(unit.controller_, kPatchParameter, NormalizedOf(place), text);
                        unit.presets_.push_back(AUPreset{place, MakeString(text)});
                    }
                }
                std::vector<const void*> presets;
                for (const AUPreset& preset : unit.presets_) {
                    presets.push_back(&preset);
                }
                // The presets themselves stay the unit's; the array only points at them (no callbacks).
                *static_cast<const void**>(data) = a.CFArrayCreate(nullptr, presets.data(), static_cast<mac::CFIndex>(presets.size()), nullptr);
                break;
            }
            case kCocoaUI: {
                // The host asks the bundle named here for the class (NSBundle classNamed:). A class made at run time
                // belongs to no file's image, and AppKit counts it to the bundle it names for it (bundleForClass:) - the
                // host's own -, where classNamed: finds it; that bundle is named, not the component's.
                AudioUnitCocoaViewInfo& info = *static_cast<AudioUnitCocoaViewInfo*>(data);
                mac::Class factory_class = ViewFactory();
                mac::id owner = factory_class != nullptr ? m.SendClass<mac::id, mac::Class>("NSBundle", "bundleForClass:", factory_class) : nullptr;
                mac::id owner_path = owner != nullptr ? m.Send<mac::id>(owner, "bundlePath") : nullptr;
                std::string bundle = BundlePath();
                if (owner_path != nullptr) {
                    const char* utf8 = m.Send<const char*>(owner_path, "UTF8String");
                    if (utf8 != nullptr) {
                        bundle = utf8;
                    }
                }
                info.mCocoaAUViewBundleLocation = a.CFURLCreateFromFileSystemRepresentation(
                    nullptr, reinterpret_cast<const std::uint8_t*>(bundle.data()), static_cast<mac::CFIndex>(bundle.size()), 1);
                info.mCocoaAUViewClass[0] = m.CFStringCreateWithCString(nullptr, ViewFactoryName(), mac::kCFStringEncodingUTF8);
                break;
            }
            case kParameterStringFromValue: {
                AudioUnitParameterStringFromValue& asked = *static_cast<AudioUnitParameterStringFromValue*>(data);
                const Shown* shown = unit.Find(asked.inParamID);
                if (shown == nullptr) {
                    return kInvalidParameter;
                }
                const float value = asked.inValue != nullptr ? *asked.inValue : unit.values_[shown->index].load(std::memory_order_relaxed);
                Steinberg_Vst_String128 text{};
                unit.controller_->lpVtbl->getParamStringByValue(unit.controller_, shown->id, Normalized(*shown, value), text);
                asked.outString = MakeString(text);
                break;
            }
            case kPresentPreset:
                *static_cast<AUPreset*>(data) = unit.Present();
                break;
            case kNickName:
                *static_cast<const void**>(data) = m.CFStringCreateWithCString(nullptr, "Atavachron", mac::kCFStringEncodingUTF8);
                break;
            case kOwnInstance:
                *static_cast<Unit**>(data) = &unit;
                break;
            default:
                return kInvalidProperty;
        }
        *size = needed;
        return kNoErr;
    }

    static OSStatus SetProperty(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, const void* data,
                                std::uint32_t size) {
        Unit& unit = Of(self);
        if (data == nullptr && id != kMakeConnection && id != kSetRenderCallback) {
            return kParamError;
        }
        switch (id) {
            case kClassInfo:
                if (size < sizeof(void*)) {
                    return kParamError;
                }
                return unit.SetClassInfo(*static_cast<const void* const*>(data));
            case kMakeConnection: {
                if (scope != kInput || element != 0) {
                    return kInvalidElement;
                }
                if (data == nullptr || size < sizeof(AudioUnitConnection)) {
                    unit.connection_ = AudioUnitConnection{};
                } else {
                    unit.connection_ = *static_cast<const AudioUnitConnection*>(data);
                }
                break;
            }
            case kSetRenderCallback: {
                if (scope != kInput || element != 0) {
                    return kInvalidElement;
                }
                unit.callback_ = data != nullptr && size >= sizeof(AURenderCallbackStruct) ? *static_cast<const AURenderCallbackStruct*>(data)
                                                                                            : AURenderCallbackStruct{};
                break;
            }
            case kSampleRate:
            case kStreamFormat: {
                if (unit.initialized_) {
                    return kInitialized;
                }
                double rate = unit.sample_rate_;
                std::uint32_t channels = scope == kInput ? unit.in_channels_ : 2;
                if (id == kSampleRate) {
                    rate = *static_cast<const double*>(data);
                } else {
                    if (size < sizeof(AudioStreamBasicDescription) || element != 0 || (scope != kInput && scope != kOutput)) {
                        return scope == kGlobal ? kInvalidScope : kInvalidElement;
                    }
                    const AudioStreamBasicDescription& format = *static_cast<const AudioStreamBasicDescription*>(data);
                    const bool ours = format.mFormatID == kFormatLinearPCM && (format.mFormatFlags & kFormatFlagsFloat) != 0
                                      && (format.mFormatFlags & kFormatFlagIsNonInterleaved) != 0 && format.mBitsPerChannel == 32;
                    const bool fits = scope == kInput ? (format.mChannelsPerFrame == 1 || format.mChannelsPerFrame == 2) : format.mChannelsPerFrame == 2;
                    if (!ours || !fits) {
                        return kFormatNotSupported;
                    }
                    rate = format.mSampleRate;
                    channels = format.mChannelsPerFrame;
                }
                if (!(rate >= 8000.0 && rate <= 768000.0)) {
                    return kInvalidPropertyValue;
                }
                const bool changed = rate != unit.sample_rate_ || (scope == kInput && channels != unit.in_channels_);
                unit.sample_rate_ = rate;
                if (scope == kInput) {
                    unit.in_channels_ = channels;
                }
                if (changed) {
                    unit.PropertyChanged(kStreamFormat, kInput, 0);
                    unit.PropertyChanged(kStreamFormat, kOutput, 0);
                    unit.PropertyChanged(kSampleRate, kInput, 0);
                    unit.PropertyChanged(kSampleRate, kOutput, 0);
                }
                break;
            }
            case kMaximumFramesPerSlice: {
                if (unit.initialized_) {
                    return kInitialized;
                }
                const std::uint32_t frames = *static_cast<const std::uint32_t*>(data);
                if (frames == 0 || frames > 65536) {
                    return kInvalidPropertyValue;
                }
                unit.max_frames_ = frames;
                unit.PropertyChanged(kMaximumFramesPerSlice, kGlobal, 0);
                break;
            }
            case kBypassEffect: {
                const bool bypass = *static_cast<const std::uint32_t*>(data) != 0;
                if (bypass != unit.bypass_) {
                    unit.bypass_ = bypass;
                    unit.pending_bypass_.store(true, std::memory_order_release);
                    unit.bypass_to_show_.store(true, std::memory_order_release);
                    unit.PropertyChanged(kBypassEffect, kGlobal, 0);
                }
                break;
            }
            case kHostCallbacks:
                unit.callbacks_ = HostCallbackInfo{};
                std::memcpy(&unit.callbacks_, data, size < sizeof(HostCallbackInfo) ? size : sizeof(HostCallbackInfo));
                break;
            case kPresentPreset: {
                // A factory preset (0 and up) is the patch of that number; a user's (below 0) is only its name, which the
                // host keeps with the state it saved.
                const AUPreset& preset = *static_cast<const AUPreset*>(data);
                const Shown* patch = unit.Find(kPatchParameter);
                if (preset.presetNumber >= 0) {
                    if (patch == nullptr || preset.presetNumber > patch->steps) {
                        return kInvalidPropertyValue;
                    }
                    unit.Set(*patch, float(preset.presetNumber), true);
                    unit.Name(-1, nullptr);
                } else {
                    unit.Name(preset.presetNumber, preset.presetName);
                }
                unit.PropertyChanged(kPresentPreset, kGlobal, 0);
                break;
            }
            case kOfflineRender:
                unit.offline_ = *static_cast<const std::uint32_t*>(data) != 0;
                break;
            case kInPlaceProcessing: case kShouldAllocateBuffer: case kRenderQuality: case kNickName:
                break;
            default:
                return kInvalidProperty;
        }
        return kNoErr;
    }

    // ---- the project's state: the plug-in's own bytes in the AU's ClassInfo ---------------------------------------
    const void* ClassInfo() {
        mac::Api& m = mac::Api::Get();
        Api& a = Api::Get();
        Bytes stream;
        component_->lpVtbl->getState(component_, stream.AsStream());
        void* info = a.CFDictionaryCreateMutable(nullptr, 0, m.kCFTypeDictionaryKeyCallBacks, m.kCFTypeDictionaryValueCallBacks);
        const auto put_number = [&](const char* key, std::int32_t value) {
            const mac::String name(key);
            mac::CFNumberRef number = m.CFNumberCreate(nullptr, 3 /* kCFNumberSInt32Type */, &value);
            a.CFDictionarySetValue(info, name.get(), number);
            m.CFRelease(number);
        };
        put_number("version", 0);
        put_number("type", static_cast<std::int32_t>(kTypeEffect));
        put_number("subtype", static_cast<std::int32_t>(kSubtype));
        put_number("manufacturer", static_cast<std::int32_t>(kManufacturer));
        const mac::String name_key("name"), data_key("data");
        const AUPreset present = Present();
        a.CFDictionarySetValue(info, name_key.get(), present.presetName);
        m.CFRelease(present.presetName);
        mac::CFTypeRef bytes = a.CFDataCreate(nullptr, stream.bytes.data(), static_cast<mac::CFIndex>(stream.bytes.size()));
        a.CFDictionarySetValue(info, data_key.get(), bytes);
        m.CFRelease(bytes);
        // The parameters the plug-in's state leaves to a VST3 host (the controls and Expression): an AU host expects the
        // state to bring them back too - their ids and values, four bytes each, low byte first.
        std::vector<std::uint8_t> values;
        for (const Shown& shown : shown_) {
            if (!HostKept(shown.id)) {
                continue;
            }
            std::uint32_t words[2] = {shown.id, 0};
            const float value = values_[shown.index].load(std::memory_order_relaxed);
            std::memcpy(&words[1], &value, sizeof(value));
            for (const std::uint32_t word : words) {
                for (int byte = 0; byte < 4; ++byte) {
                    values.push_back(static_cast<std::uint8_t>(word >> (8 * byte)));
                }
            }
        }
        const mac::String values_key("atavachron-parameters");
        mac::CFTypeRef kept = a.CFDataCreate(nullptr, values.data(), static_cast<mac::CFIndex>(values.size()));
        a.CFDictionarySetValue(info, values_key.get(), kept);
        m.CFRelease(kept);
        // The window's view - its layout, sizes, palette, tips, Snap to grid's step (0.8) -: what a VST3 host keeps of the
        // controller (getState) beside the plug-in's state. 0.6 and 0.7 kept none here, and step over the key.
        Bytes view;
        if (controller_->lpVtbl->getState(controller_, view.AsStream()) == Steinberg_kResultOk && !view.bytes.empty()) {
            const mac::String view_key("atavachron-view");
            mac::CFTypeRef view_data = a.CFDataCreate(nullptr, view.bytes.data(), static_cast<mac::CFIndex>(view.bytes.size()));
            a.CFDictionarySetValue(info, view_key.get(), view_data);
            m.CFRelease(view_data);
        }
        return info;
    }
    /// What the plug-in's own state does not hold: what a VST3 host keeps for it.
    static bool HostKept(Steinberg_Vst_ParamID id) {
        return id != kPatchParameter && id != kLevelParameter && id != kBypassParameter && id != kMorphParameter;   // Morph: in the state
    }
    OSStatus SetClassInfo(const void* info) {
        Api& a = Api::Get();
        if (info == nullptr || a.CFGetTypeID(info) != a.CFDictionaryGetTypeID()) {
            return kInvalidPropertyValue;
        }
        const mac::String data_key("data");
        const void* bytes = a.CFDictionaryGetValue(info, data_key.get());
        if (bytes == nullptr || a.CFGetTypeID(bytes) != a.CFDataGetTypeID()) {
            return kInvalidPropertyValue;
        }
        Bytes stream;
        const std::uint8_t* from = a.CFDataGetBytePtr(bytes);
        stream.bytes.assign(from, from + a.CFDataGetLength(bytes));
        if (component_->lpVtbl->setState(component_, stream.AsStream()) != Steinberg_kResultOk) {
            return kInvalidPropertyValue;
        }
        stream.at = 0;
        controller_->lpVtbl->setComponentState(controller_, stream.AsStream());
        TakeValues();
        const mac::String values_key("atavachron-parameters");
        const void* kept = a.CFDictionaryGetValue(info, values_key.get());
        if (kept != nullptr && a.CFGetTypeID(kept) == a.CFDataGetTypeID()) {
            const std::uint8_t* bytes_at = a.CFDataGetBytePtr(kept);
            const mac::CFIndex length = a.CFDataGetLength(kept);
            for (mac::CFIndex at = 0; at + 8 <= length; at += 8) {
                std::uint32_t words[2] = {0, 0};
                for (int w = 0; w < 2; ++w) {
                    for (int byte = 0; byte < 4; ++byte) {
                        words[w] |= static_cast<std::uint32_t>(bytes_at[at + w * 4 + byte]) << (8 * byte);
                    }
                }
                float value = 0;
                std::memcpy(&value, &words[1], sizeof(value));
                const Shown* shown = Find(words[0]);
                if (shown != nullptr && HostKept(shown->id) && value >= 0.0f && value <= 1.0f) {
                    Set(*shown, value, true);
                }
            }
        }
        // The window's view, when the project keeps it (0.8 on): given back as a VST3 host gives the controller its state.
        // A project of 0.6 or 0.7 has none - the view stays as it is.
        const mac::String view_key("atavachron-view");
        const void* view = a.CFDictionaryGetValue(info, view_key.get());
        if (view != nullptr && a.CFGetTypeID(view) == a.CFDataGetTypeID()) {
            Bytes given;
            const std::uint8_t* view_at = a.CFDataGetBytePtr(view);
            given.bytes.assign(view_at, view_at + a.CFDataGetLength(view));
            controller_->lpVtbl->setState(controller_, given.AsStream());
        }
        const mac::String name_key("name");
        const void* name = a.CFDictionaryGetValue(info, name_key.get());
        Name(-1, name != nullptr && a.CFGetTypeID(name) == a.CFStringGetTypeID() ? name : nullptr);
        PropertyChanged(kPresentPreset, kGlobal, 0);
        PropertyChanged(kBypassEffect, kGlobal, 0);
        return kNoErr;
    }

    // ---- listeners and notifications ---------------------------------------------------------------------------------
    struct Listener {
        AudioUnitPropertyID id;
        PropertyListener proc;
        void* data;
    };
    static OSStatus AddPropertyListener(void* self, AudioUnitPropertyID id, PropertyListener proc, void* data) {
        Of(self).listeners_.push_back(Listener{id, proc, data});
        return kNoErr;
    }
    static OSStatus RemovePropertyListener(void* self, AudioUnitPropertyID id, PropertyListener proc) {
        auto& list = Of(self).listeners_;
        list.erase(std::remove_if(list.begin(), list.end(), [&](const Listener& l) { return l.id == id && l.proc == proc; }), list.end());
        return kNoErr;
    }
    static OSStatus RemovePropertyListenerWithUserData(void* self, AudioUnitPropertyID id, PropertyListener proc, void* data) {
        auto& list = Of(self).listeners_;
        list.erase(std::remove_if(list.begin(), list.end(), [&](const Listener& l) { return l.id == id && l.proc == proc && l.data == data; }),
                   list.end());
        return kNoErr;
    }
    struct Notifier {
        AURenderCallback proc;
        void* data;
    };
    static OSStatus AddRenderNotify(void* self, AURenderCallback proc, void* data) {
        Unit& unit = Of(self);
        if (unit.notifier_count_ < 8) {
            unit.notifiers_[unit.notifier_count_] = Notifier{proc, data};
            unit.notifier_count_ += 1;
        }
        return kNoErr;
    }
    static OSStatus RemoveRenderNotify(void* self, AURenderCallback proc, void* data) {
        Unit& unit = Of(self);
        for (int i = 0; i < unit.notifier_count_; ++i) {
            if (unit.notifiers_[i].proc == proc && unit.notifiers_[i].data == data) {
                unit.notifiers_[i] = unit.notifiers_[unit.notifier_count_ - 1];
                unit.notifier_count_ -= 1;
                break;
            }
        }
        return kNoErr;
    }

    // ---- parameters ---------------------------------------------------------------------------------------------------
    static OSStatus GetParameter(void* self, AudioUnitParameterID id, AudioUnitScope scope, AudioUnitElement, float* value) {
        Unit& unit = Of(self);
        const Shown* shown = scope == kGlobal ? unit.Find(id) : nullptr;
        if (shown == nullptr || value == nullptr) {
            return kInvalidParameter;
        }
        *value = unit.values_[shown->index].load(std::memory_order_relaxed);
        return kNoErr;
    }
    static OSStatus SetParameter(void* self, AudioUnitParameterID id, AudioUnitScope scope, AudioUnitElement, float value, std::uint32_t) {
        Unit& unit = Of(self);
        const Shown* shown = scope == kGlobal ? unit.Find(id) : nullptr;
        if (shown == nullptr) {
            return kInvalidParameter;
        }
        unit.Set(*shown, shown->steps > 0 ? std::clamp(value, 0.0f, float(shown->steps)) : std::clamp(value, 0.0f, 1.0f), false);
        return kNoErr;
    }
    static OSStatus ScheduleParameters(void* self, const AudioUnitParameterEvent* events, std::uint32_t count) {
        for (std::uint32_t i = 0; i < count; ++i) {
            const AudioUnitParameterEvent& event = events[i];
            const float value = event.eventType == 2 ? event.eventValues.ramp.endValue : event.eventValues.immediate.value;
            SetParameter(self, event.parameter, event.scope, event.element, value, 0);
        }
        return kNoErr;
    }

    // ---- sound --------------------------------------------------------------------------------------------------------
    /// The host's tempo and position, as a VST3 host gives them.
    void Context(Steinberg_Vst_ProcessContext& context, const AudioTimeStamp* stamp) const {
        context = Steinberg_Vst_ProcessContext{};
        context.sampleRate = sample_rate_;
        if (stamp != nullptr) {
            context.projectTimeSamples = static_cast<Steinberg_int64>(stamp->mSampleTime);
        }
        if (callbacks_.beatAndTempoProc != nullptr) {
            double beat = 0, tempo = 0;
            if (callbacks_.beatAndTempoProc(callbacks_.hostUserData, &beat, &tempo) == kNoErr && tempo > 0) {
                context.tempo = tempo;
                context.projectTimeMusic = beat;
                context.state |= Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid
                                 | Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid;
            }
        }
        if (callbacks_.musicalTimeLocationProc != nullptr) {
            std::uint32_t offset = 0, denominator = 0;
            float numerator = 0;
            double downbeat = 0;
            if (callbacks_.musicalTimeLocationProc(callbacks_.hostUserData, &offset, &numerator, &denominator, &downbeat) == kNoErr
                && numerator > 0 && denominator > 0) {
                context.timeSigNumerator = static_cast<Steinberg_int32>(numerator);
                context.timeSigDenominator = static_cast<Steinberg_int32>(denominator);
                context.barPositionMusic = downbeat;
                context.state |= Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid
                                 | Steinberg_Vst_ProcessContext_StatesAndFlags_kBarPositionValid;
            }
        }
        if (callbacks_.transportStateProc != nullptr) {
            Boolean playing = 0, changed = 0, cycling = 0;
            double sample = 0, cycle_start = 0, cycle_end = 0;
            if (callbacks_.transportStateProc(callbacks_.hostUserData, &playing, &changed, &sample, &cycling, &cycle_start, &cycle_end) == kNoErr) {
                if (playing) {
                    context.state |= Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
                }
                context.projectTimeSamples = static_cast<Steinberg_int64>(sample);
            }
        }
    }

    static OSStatus Render(void* self, std::uint32_t* flags, const AudioTimeStamp* stamp, std::uint32_t bus, std::uint32_t frames,
                           AudioBufferList* io) {
        Unit& unit = Of(self);
        if (!unit.initialized_) {
            return kUninitialized;
        }
        if (bus != 0 || io == nullptr || io->mNumberBuffers < 1) {
            return kParamError;
        }
        if (frames > unit.max_frames_) {
            return kTooManyFramesToProcess;
        }
        std::uint32_t pre = (flags != nullptr ? *flags : 0) | kRenderPre;
        for (int i = 0; i < unit.notifier_count_; ++i) {
            unit.notifiers_[i].proc(unit.notifiers_[i].data, &pre, stamp, bus, frames, io);
        }
        // The input: pulled from the host's callback or the unit connected before this one.
        AudioBufferList input{};
        input.mNumberBuffers = unit.in_channels_;
        float* pulled[2] = {unit.pulled_left_.data(), unit.pulled_right_.data()};
        for (std::uint32_t c = 0; c < unit.in_channels_; ++c) {
            input.mBuffers[c] = AudioBuffer{1, frames * 4, pulled[c]};
        }
        std::uint32_t pull_flags = 0;
        OSStatus pulled_status = kNoConnection;
        if (unit.callback_.inputProc != nullptr) {
            pulled_status = unit.callback_.inputProc(unit.callback_.inputProcRefCon, &pull_flags, stamp, 0, frames, &input);
        } else if (unit.connection_.sourceAudioUnit != nullptr) {
            pulled_status = Api::Get().AudioUnitRender(unit.connection_.sourceAudioUnit, &pull_flags, stamp, unit.connection_.sourceOutputNumber,
                                                       frames, &input);
        }
        if (pulled_status != kNoErr) {
            return pulled_status;
        }
        // Copied before anything is written: the host may give the same buffers for both ways (in place).
        const float* in_left = static_cast<const float*>(input.mBuffers[0].mData);
        const float* in_right = unit.in_channels_ > 1 ? static_cast<const float*>(input.mBuffers[1].mData) : in_left;
        std::memcpy(unit.in_left_.data(), in_left, frames * sizeof(float));
        std::memcpy(unit.in_right_.data(), in_right, frames * sizeof(float));

        Changes changes;
        for (const Shown& shown : unit.shown_) {
            if (unit.pending_[shown.index].exchange(false, std::memory_order_acq_rel)) {
                changes.Add(shown.id, Normalized(shown, unit.values_[shown.index].load(std::memory_order_relaxed)));
            }
        }
        if (unit.pending_bypass_.exchange(false, std::memory_order_acq_rel)) {
            changes.Add(kBypassParameter, unit.bypass_ ? 1.0 : 0.0);
        }
        Steinberg_Vst_ProcessContext context;
        unit.Context(context, stamp);
        float* in_channels[2] = {unit.in_left_.data(), unit.in_right_.data()};
        float* out_channels[2] = {unit.out_left_.data(), unit.out_right_.data()};
        Steinberg_Vst_AudioBusBuffers in_bus{}, out_bus{};
        in_bus.numChannels = 2;
        in_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = in_channels;
        out_bus.numChannels = 2;
        out_bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = out_channels;
        Steinberg_Vst_ProcessData data{};
        data.processMode = unit.offline_ ? Steinberg_Vst_ProcessModes_kOffline : Steinberg_Vst_ProcessModes_kRealtime;
        data.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
        data.numSamples = static_cast<Steinberg_int32>(frames);
        data.numInputs = 1;
        data.numOutputs = 1;
        data.inputs = &in_bus;
        data.outputs = &out_bus;
        data.inputParameterChanges = changes.AsChanges();
        data.processContext = &context;
        unit.processor_->lpVtbl->process(unit.processor_, &data);

        // The output: into the host's buffers, or ours where it gave none.
        for (std::uint32_t c = 0; c < io->mNumberBuffers && c < 2; ++c) {
            if (io->mBuffers[c].mData == nullptr) {
                io->mBuffers[c].mData = out_channels[c];
            } else {
                std::memcpy(io->mBuffers[c].mData, out_channels[c], frames * sizeof(float));
            }
            io->mBuffers[c].mDataByteSize = frames * 4;
        }
        std::uint32_t post = (flags != nullptr ? *flags : 0) | kRenderPost;
        for (int i = 0; i < unit.notifier_count_; ++i) {
            unit.notifiers_[i].proc(unit.notifiers_[i].data, &post, stamp, bus, frames, io);
        }
        return kNoErr;
    }

    // ---- the window: an NSView the host asks a factory class of ours for (kAudioUnitProperty_CocoaUI) ---------------
    static std::string BundlePath() {
        Dl_info info = {};
        if (dladdr(reinterpret_cast<void*>(&Unit::BundlePath), &info) == 0 || info.dli_fname == nullptr) {
            return std::string();
        }
        std::string path = info.dli_fname;             // .../Atavachron.component/Contents/MacOS/Atavachron
        for (int up = 0; up < 3; ++up) {
            const std::size_t slash = path.find_last_of('/');
            path = slash == std::string::npos ? std::string() : path.substr(0, slash);
        }
        return path;
    }
    static const char* ViewFactoryName() {
        static char name[64] = {};
        if (name[0] == 0) {
            std::snprintf(name, sizeof(name), "AtavachronAUViewFactory_%p", reinterpret_cast<void*>(&Unit::ViewFactoryName));
        }
        return name;
    }
    struct Editor;
    static mac::Class ViewFactory();
    static mac::Class Container();

    Steinberg_Vst_IEditController* controller() const { return controller_; }

    ~Unit() {
        for (const AUPreset& preset : presets_) {
            mac::Api::Get().CFRelease(preset.presetName);
        }
        Name(0, nullptr);
    }
    /// The preset the host shows: a name of its own (a user's preset, or one recalled with a state), else the patch's.
    void Name(std::int32_t number, mac::CFStringRef name) {
        if (user_name_ != nullptr) {
            mac::Api::Get().CFRelease(user_name_);
            user_name_ = nullptr;
        }
        if (name != nullptr) {
            user_name_ = Api::Get().CFRetain(name);
            user_number_ = number;
        }
    }
    AUPreset Present() const {
        if (user_name_ != nullptr) {
            return AUPreset{user_number_, Api::Get().CFRetain(user_name_)};
        }
        const Shown* patch = Find(kPatchParameter);
        const int place = patch != nullptr ? static_cast<int>(values_[patch->index].load(std::memory_order_relaxed)) : 0;
        Steinberg_Vst_String128 text{};
        controller_->lpVtbl->getParamStringByValue(controller_, kPatchParameter, NormalizedOf(place), text);
        return AUPreset{place, MakeString(text)};
    }
    /// The file stays loaded while the process lives: the classes made at run time point into it.
    static void KeepLoaded() {
        static bool kept = false;
        Dl_info info = {};
        if (!kept && dladdr(reinterpret_cast<void*>(&Unit::KeepLoaded), &info) != 0 && info.dli_fname != nullptr) {
            kept = dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NODELETE) != nullptr;
        }
    }

  private:
    Face handler_;
    Steinberg_Vst_IComponent* component_ = nullptr;
    Steinberg_Vst_IAudioProcessor* processor_ = nullptr;
    Steinberg_Vst_IEditController* controller_ = nullptr;
    std::vector<Shown> shown_;
    std::atomic<float> values_[kParameterCount];
    std::atomic<bool> pending_[kParameterCount];
    std::atomic<bool> to_show_[kParameterCount] = {};
    std::atomic<std::uint32_t> writes_[kParameterCount] = {};     // Set's writes, a slot each (RefreshValues)
    std::atomic<bool> pending_bypass_{false}, bypass_to_show_{false};
    bool bypass_ = false;
    bool initialized_ = false, offline_ = false;
    double sample_rate_ = 44100.0;
    std::uint32_t max_frames_ = 4096;
    std::uint32_t in_channels_ = 2;
    std::vector<float> in_left_, in_right_, out_left_, out_right_, pulled_left_, pulled_right_;
    AudioUnitConnection connection_{};
    AURenderCallbackStruct callback_{};
    HostCallbackInfo callbacks_{};
    std::vector<Listener> listeners_;
    Notifier notifiers_[8] = {};
    int notifier_count_ = 0;
    std::vector<AUPreset> presets_;
    mac::CFStringRef user_name_ = nullptr;
    std::int32_t user_number_ = -1;
    mac::CFRunLoopTimerRef timer_ = nullptr;
};

const Steinberg_Vst_IComponentHandlerVtbl Unit::kHandlerTable = {
    &Unit::HandlerQuery, &Unit::HandlerHold, &Unit::HandlerHold, &Unit::BeginEdit, &Unit::PerformEdit, &Unit::EndEdit, &Unit::Restart,
};

/// The plug-in's view inside the NSView the host shows: attached as a VST3 host attaches it, and its frame asks for
/// room by resizing that NSView (an AU host follows its view's size).
struct Unit::Editor {
    Face frame_face;
    Steinberg_IPlugView* view = nullptr;
    mac::id container = nullptr;
    Editor() { frame_face = Face{&kFrameTable, this}; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        const bool known = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IPlugFrame_iid);
        *object = known ? face : nullptr;
        return known ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_uint32 SMTG_STDMETHODCALLTYPE Hold(void*) { return 1; }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Resize(void* face, Steinberg_IPlugView* view, Steinberg_ViewRect* size) {
        Editor& editor = ::Of<Editor>(face);
        if (editor.container != nullptr && size != nullptr) {
            mac::Api::Get().Send<void, mac::CGSize>(editor.container, "setFrameSize:",
                                                    mac::CGSize{double(size->right - size->left), double(size->bottom - size->top)});
        }
        return view->lpVtbl->onSize(view, size);
    }
    static const Steinberg_IPlugFrameVtbl kFrameTable;
};
const Steinberg_IPlugFrameVtbl Unit::Editor::kFrameTable = {&Unit::Editor::Query, &Unit::Editor::Hold, &Unit::Editor::Hold, &Unit::Editor::Resize};

/// The NSView the host gets: it holds the plug-in's view, and lets it go when the host lets the NSView go.
mac::Class Unit::Container() {
    static mac::Class made = nullptr;
    if (made != nullptr) {
        return made;
    }
    mac::Api& m = mac::Api::Get();
    char name[64];
    std::snprintf(name, sizeof(name), "AtavachronAUView_%p", reinterpret_cast<void*>(&Unit::Container));
    mac::Class kind = m.objc_getClass(name);
    const bool fresh = kind == nullptr;
    if (fresh) {
        kind = m.objc_allocateClassPair(m.objc_getClass("NSView"), name, 0);
        if (kind == nullptr) {
            return nullptr;
        }
        m.class_addIvar(kind, "atavachronEditor", sizeof(void*), 3, "^v");
    }
    struct Methods {
        static void Dealloc(mac::id self, mac::SEL) {
            mac::Api& api = mac::Api::Get();
            mac::Ivar ivar = api.class_getInstanceVariable(Container(), "atavachronEditor");
            Editor* editor = static_cast<Editor*>(api.object_getIvar(self, ivar));
            if (editor != nullptr) {
                api.object_setIvar(self, ivar, nullptr);
                editor->view->lpVtbl->removed(editor->view);
                editor->view->lpVtbl->setFrame(editor->view, nullptr);
                editor->view->lpVtbl->release(editor->view);
                delete editor;
            }
            api.SendSuper<void>(self, api.objc_getClass("NSView"), "dealloc");
        }
#if defined(__aarch64__)
        static bool Flipped(mac::id, mac::SEL) { return true; }
#else
        static signed char Flipped(mac::id, mac::SEL) { return 1; }
#endif
    };
    m.class_replaceMethod(kind, m.sel_registerName("dealloc"), reinterpret_cast<mac::IMP>(&Methods::Dealloc), "v@:");
#if defined(__aarch64__)
    m.class_replaceMethod(kind, m.sel_registerName("isFlipped"), reinterpret_cast<mac::IMP>(&Methods::Flipped), "B@:");
#else
    m.class_replaceMethod(kind, m.sel_registerName("isFlipped"), reinterpret_cast<mac::IMP>(&Methods::Flipped), "c@:");
#endif
    if (fresh) {
        m.objc_registerClassPair(kind);
    }
    made = kind;
    return made;
}

/// The class the host asks for the view (AUCocoaUIBase): uiViewForAudioUnit:withSize: and interfaceVersion.
mac::Class Unit::ViewFactory() {
    static mac::Class made = nullptr;
    if (made != nullptr) {
        return made;
    }
    mac::Api& m = mac::Api::Get();
    mac::Class kind = m.objc_getClass(ViewFactoryName());
    const bool fresh = kind == nullptr;
    if (fresh) {
        kind = m.objc_allocateClassPair(m.objc_getClass("NSObject"), ViewFactoryName(), 0);
        if (kind == nullptr) {
            return nullptr;
        }
        using AddProtocol = mac::ObjBool (*)(mac::Class, void*);
        using GetProtocol = void* (*)(const char*);
        const auto get_protocol = reinterpret_cast<GetProtocol>(dlsym(RTLD_DEFAULT, "objc_getProtocol"));
        const auto add_protocol = reinterpret_cast<AddProtocol>(dlsym(RTLD_DEFAULT, "class_addProtocol"));
        void* protocol = get_protocol != nullptr ? get_protocol("AUCocoaUIBase") : nullptr;
        if (protocol != nullptr && add_protocol != nullptr) {
            add_protocol(kind, protocol);
        }
    }
    struct Methods {
        static unsigned InterfaceVersion(mac::id, mac::SEL) { return 0; }
        static mac::id ViewFor(mac::id, mac::SEL, AudioUnit unit_handle, mac::CGSize) {
            mac::Api& api = mac::Api::Get();
            Unit* unit = nullptr;
            std::uint32_t size = sizeof(unit);
            if (Api::Get().AudioUnitGetProperty(unit_handle, kOwnInstance, kGlobal, 0, &unit, &size) != kNoErr || unit == nullptr) {
                return nullptr;
            }
            Steinberg_IPlugView* view = unit->controller()->lpVtbl->createView(unit->controller(), Steinberg_Vst_ViewType_kEditor);
            if (view == nullptr) {
                return nullptr;
            }
            Steinberg_ViewRect rect{};
            view->lpVtbl->getSize(view, &rect);
            mac::id container = api.Send<mac::id>(static_cast<mac::id>(Container()), "alloc");
            container = api.Send<mac::id, mac::CGRect>(container, "initWithFrame:",
                                                       mac::CGRect{{0, 0}, {double(rect.right - rect.left), double(rect.bottom - rect.top)}});
            Editor* editor = new Editor();
            editor->view = view;
            editor->container = container;
            api.object_setIvar(container, api.class_getInstanceVariable(Container(), "atavachronEditor"), static_cast<mac::id>(editor));
            view->lpVtbl->setFrame(view, reinterpret_cast<Steinberg_IPlugFrame*>(&editor->frame_face));
            if (view->lpVtbl->attached(view, container, Steinberg_kPlatformTypeNSView) != Steinberg_kResultOk) {
                api.Send<void>(container, "release");     // its dealloc lets the view go
                return nullptr;
            }
            return api.Send<mac::id>(container, "autorelease");
        }
    };
    m.class_replaceMethod(kind, m.sel_registerName("interfaceVersion"), reinterpret_cast<mac::IMP>(&Methods::InterfaceVersion), "I@:");
    m.class_replaceMethod(kind, m.sel_registerName("uiViewForAudioUnit:withSize:"), reinterpret_cast<mac::IMP>(&Methods::ViewFor),
                          "@@:^{ComponentInstanceRecord=[1q]}{CGSize=dd}");
    if (fresh) {
        m.objc_registerClassPair(kind);
    }
    made = kind;
    return made;
}

}  // namespace au
