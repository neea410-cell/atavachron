// The window on macOS takes what every Mac has: the Objective-C runtime (libobjc) and AppKit for the view and its
// events, CoreFoundation for the timer and strings, CoreGraphics for drawing, CoreText for type. None of them is linked:
// they are opened when the first window opens, and only what the plug-in calls is declared here - with Apple's own
// layouts of the few structures it passes (points, rectangles, the timer's context), which are part of their ABIs.
// No header of Apple's SDK is needed to build it.
#pragma once

#include <dlfcn.h>

#include <cstddef>
#include <cstdint>

namespace mac {

// ---- the Objective-C runtime ---------------------------------------------------------------------------------------------
using id = void*;
using SEL = void*;
using Class = void*;
using Ivar = void*;
using IMP = void (*)();
#if defined(__aarch64__)
using ObjBool = bool;                               // BOOL: bool on ARM64, signed char on x86-64
#else
using ObjBool = signed char;
#endif
struct ObjSuper {
    id receiver;
    Class super_class;
};

// ---- CoreGraphics' geometry (CGFloat is double on 64-bit) -------------------------------------------------------------
struct CGPoint {
    double x, y;
};
struct CGSize {
    double width, height;
};
struct CGRect {
    CGPoint origin;
    CGSize size;
};
struct CGAffineTransform {
    double a, b, c, d, tx, ty;
};

// ---- CoreFoundation, CoreGraphics and CoreText objects: all opaque, released with CFRelease ---------------------------
using CFTypeRef = const void*;
using CFStringRef = const void*;
using CFDictionaryRef = const void*;
using CFAttributedStringRef = const void*;
using CFNumberRef = const void*;
using CFRunLoopRef = void*;
using CFRunLoopTimerRef = void*;
using CGContextRef = void*;
using CGColorSpaceRef = void*;
using CGImageRef = void*;
using CGGradientRef = void*;
using CTFontRef = const void*;
using CTFontDescriptorRef = const void*;
using CTLineRef = const void*;
using CFIndex = long;
struct CFRunLoopTimerContext {
    CFIndex version;
    void* info;
    const void* (*retain)(const void*);
    void (*release)(const void*);
    CFStringRef (*copyDescription)(const void*);
};
using CFRunLoopTimerCallBack = void (*)(CFRunLoopTimerRef, void*);

constexpr std::uint32_t kCFStringEncodingUTF8 = 0x08000100;
constexpr int kCFNumberDoubleType = 13;
constexpr std::uint32_t kCGImageAlphaPremultipliedFirst = 2, kCGBitmapByteOrder32Little = 2u << 12;
constexpr int kCGLineCapButt = 0, kCGLineJoinMiter = 0, kCGInterpolationNone = 1;
constexpr std::uint32_t kCTFontUIFontSystem = 2, kCTFontUIFontEmphasizedSystem = 3;

// ---- AppKit's numbers the view uses -------------------------------------------------------------------------------------
constexpr unsigned long kTrackingMouseEnteredAndExited = 0x01, kTrackingMouseMoved = 0x02, kTrackingActiveAlways = 0x80,
                        kTrackingInVisibleRect = 0x200;
constexpr unsigned long kEventModifierShift = 1ul << 17, kEventModifierControl = 1ul << 18, kEventModifierOption = 1ul << 19,
                        kEventModifierCommand = 1ul << 20;
// Virtual key codes (Carbon's kVK_...), the same on every keyboard layout
constexpr unsigned short kKeyCodeReturn = 36, kKeyCodeTab = 48, kKeyCodeDelete = 51, kKeyCodeEscape = 53, kKeyCodeEnter = 76,
                         kKeyCodeHome = 115, kKeyCodePageUp = 116, kKeyCodeForwardDelete = 117, kKeyCodeEnd = 119,
                         kKeyCodePageDown = 121, kKeyCodeLeft = 123, kKeyCodeRight = 124, kKeyCodeDown = 125, kKeyCodeUp = 126;

/// The functions the window and its canvas call, found the first time a window opens.
struct Api {
    // libobjc
    Class (*objc_getClass)(const char*) = nullptr;
    SEL (*sel_registerName)(const char*) = nullptr;
    void (*objc_msgSend)() = nullptr;                // cast to the method's own type at each call
    void (*objc_msgSendSuper)() = nullptr;
    Class (*objc_allocateClassPair)(Class, const char*, std::size_t) = nullptr;
    void (*objc_registerClassPair)(Class) = nullptr;
    ObjBool (*class_addMethod)(Class, SEL, IMP, const char*) = nullptr;
    IMP (*class_replaceMethod)(Class, SEL, IMP, const char*) = nullptr;
    ObjBool (*class_addIvar)(Class, const char*, std::size_t, std::uint8_t, const char*) = nullptr;
    Ivar (*class_getInstanceVariable)(Class, const char*) = nullptr;
    id (*object_getIvar)(id, Ivar) = nullptr;
    void (*object_setIvar)(id, Ivar, id) = nullptr;
    // CoreFoundation
    void (*CFRelease)(CFTypeRef) = nullptr;
    CFStringRef (*CFStringCreateWithCharacters)(const void*, const std::uint16_t*, CFIndex) = nullptr;
    CFStringRef (*CFStringCreateWithCString)(const void*, const char*, std::uint32_t) = nullptr;
    CFIndex (*CFStringGetLength)(CFStringRef) = nullptr;
    std::uint16_t (*CFStringGetCharacterAtIndex)(CFStringRef, CFIndex) = nullptr;
    CFDictionaryRef (*CFDictionaryCreate)(const void*, const void**, const void**, CFIndex, const void*, const void*) = nullptr;
    CFAttributedStringRef (*CFAttributedStringCreate)(const void*, CFStringRef, CFDictionaryRef) = nullptr;
    CFNumberRef (*CFNumberCreate)(const void*, int, const void*) = nullptr;
    CFRunLoopRef (*CFRunLoopGetMain)() = nullptr;
    CFRunLoopTimerRef (*CFRunLoopTimerCreate)(const void*, double, double, unsigned long, CFIndex, CFRunLoopTimerCallBack,
                                              CFRunLoopTimerContext*) = nullptr;
    void (*CFRunLoopAddTimer)(CFRunLoopRef, CFRunLoopTimerRef, CFStringRef) = nullptr;
    void (*CFRunLoopTimerInvalidate)(CFRunLoopTimerRef) = nullptr;
    double (*CFAbsoluteTimeGetCurrent)() = nullptr;
    CFStringRef* kCFRunLoopCommonModes = nullptr;    // data: the address of each constant
    CFTypeRef* kCFBooleanTrue = nullptr;
    const void* kCFTypeDictionaryKeyCallBacks = nullptr;
    const void* kCFTypeDictionaryValueCallBacks = nullptr;
    // CoreGraphics
    CGColorSpaceRef (*CGColorSpaceCreateWithName)(CFStringRef) = nullptr;
    void (*CGColorSpaceRelease)(CGColorSpaceRef) = nullptr;
    CFStringRef* kCGColorSpaceSRGB = nullptr;
    CGContextRef (*CGBitmapContextCreate)(void*, std::size_t, std::size_t, std::size_t, std::size_t, CGColorSpaceRef, std::uint32_t) = nullptr;
    CGImageRef (*CGBitmapContextCreateImage)(CGContextRef) = nullptr;
    void (*CGImageRelease)(CGImageRef) = nullptr;
    void (*CGContextRelease)(CGContextRef) = nullptr;
    void (*CGContextSaveGState)(CGContextRef) = nullptr;
    void (*CGContextRestoreGState)(CGContextRef) = nullptr;
    void (*CGContextTranslateCTM)(CGContextRef, double, double) = nullptr;
    void (*CGContextScaleCTM)(CGContextRef, double, double) = nullptr;
    void (*CGContextSetRGBFillColor)(CGContextRef, double, double, double, double) = nullptr;
    void (*CGContextSetRGBStrokeColor)(CGContextRef, double, double, double, double) = nullptr;
    void (*CGContextFillRect)(CGContextRef, CGRect) = nullptr;
    void (*CGContextBeginPath)(CGContextRef) = nullptr;
    void (*CGContextMoveToPoint)(CGContextRef, double, double) = nullptr;
    void (*CGContextAddLineToPoint)(CGContextRef, double, double) = nullptr;
    void (*CGContextAddCurveToPoint)(CGContextRef, double, double, double, double, double, double) = nullptr;
    void (*CGContextAddArc)(CGContextRef, double, double, double, double, double, int) = nullptr;
    void (*CGContextAddRect)(CGContextRef, CGRect) = nullptr;
    void (*CGContextClosePath)(CGContextRef) = nullptr;
    void (*CGContextFillPath)(CGContextRef) = nullptr;
    void (*CGContextStrokePath)(CGContextRef) = nullptr;
    void (*CGContextClip)(CGContextRef) = nullptr;
    void (*CGContextClipToRect)(CGContextRef, CGRect) = nullptr;
    void (*CGContextSetLineWidth)(CGContextRef, double) = nullptr;
    void (*CGContextSetLineCap)(CGContextRef, int) = nullptr;
    void (*CGContextSetLineJoin)(CGContextRef, int) = nullptr;
    void (*CGContextSetLineDash)(CGContextRef, double, const double*, std::size_t) = nullptr;
    void (*CGContextDrawImage)(CGContextRef, CGRect, CGImageRef) = nullptr;
    void (*CGContextSetInterpolationQuality)(CGContextRef, int) = nullptr;
    void (*CGContextSetTextMatrix)(CGContextRef, CGAffineTransform) = nullptr;
    void (*CGContextSetTextPosition)(CGContextRef, double, double) = nullptr;
    CGGradientRef (*CGGradientCreateWithColorComponents)(CGColorSpaceRef, const double*, const double*, std::size_t) = nullptr;
    void (*CGGradientRelease)(CGGradientRef) = nullptr;
    void (*CGContextDrawLinearGradient)(CGContextRef, CGGradientRef, CGPoint, CGPoint, std::uint32_t) = nullptr;
    void (*CGContextDrawRadialGradient)(CGContextRef, CGGradientRef, CGPoint, double, CGPoint, double, std::uint32_t) = nullptr;
    // CoreText
    CTFontRef (*CTFontCreateWithName)(CFStringRef, double, const void*) = nullptr;
    CTFontRef (*CTFontCreateUIFontForLanguage)(std::uint32_t, double, CFStringRef) = nullptr;
    CTFontDescriptorRef (*CTFontCopyFontDescriptor)(CTFontRef) = nullptr;
    CTFontDescriptorRef (*CTFontDescriptorCreateCopyWithAttributes)(CTFontDescriptorRef, CFDictionaryRef) = nullptr;
    CTFontRef (*CTFontCreateWithFontDescriptor)(CTFontDescriptorRef, double, const void*) = nullptr;
    double (*CTFontGetAscent)(CTFontRef) = nullptr;
    double (*CTFontGetDescent)(CTFontRef) = nullptr;
    CTLineRef (*CTLineCreateWithAttributedString)(CFAttributedStringRef) = nullptr;
    double (*CTLineGetTypographicBounds)(CTLineRef, double*, double*, double*) = nullptr;
    void (*CTLineDraw)(CTLineRef, CGContextRef) = nullptr;
    CFStringRef* kCTFontAttributeName = nullptr;
    CFStringRef* kCTForegroundColorFromContextAttributeName = nullptr;
    CFStringRef* kCTFontTraitsAttribute = nullptr;
    CFStringRef* kCTFontWeightTrait = nullptr;
    bool loaded = false;

    static Api& Get() {
        static Api api = Load();
        return api;
    }

    // ---- Objective-C calls: objc_msgSend cast to each method's type ----------------------------------------------------
    SEL Selector(const char* name) const { return sel_registerName(name); }
    template <typename Result = void, typename... Arguments>
    Result Send(id receiver, const char* selector, Arguments... arguments) const {
        using Method = Result (*)(id, SEL, Arguments...);
        return reinterpret_cast<Method>(objc_msgSend)(receiver, sel_registerName(selector), arguments...);
    }
    template <typename Result = void, typename... Arguments>
    Result SendClass(const char* class_name, const char* selector, Arguments... arguments) const {
        return Send<Result>(static_cast<id>(objc_getClass(class_name)), selector, arguments...);
    }
    template <typename Result = void, typename... Arguments>
    Result SendSuper(id receiver, Class super_class, const char* selector, Arguments... arguments) const {
        ObjSuper to{receiver, super_class};
        using Method = Result (*)(ObjSuper*, SEL, Arguments...);
        return reinterpret_cast<Method>(objc_msgSendSuper)(&to, sel_registerName(selector), arguments...);
    }

  private:
    template <typename Function>
    static bool Find(void* library, const char* name, Function& function) {
        function = reinterpret_cast<Function>(dlsym(library, name));
        return function != nullptr;
    }
    static Api Load() {
        Api api;
        void* objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
        void* core = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
        void* graphics = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
        void* text = dlopen("/System/Library/Frameworks/CoreText.framework/CoreText", RTLD_NOW | RTLD_GLOBAL);
        void* appkit = dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL);   // its classes
        if (objc == nullptr || core == nullptr || graphics == nullptr || text == nullptr || appkit == nullptr) {
            return api;
        }
        api.loaded = Find(objc, "objc_getClass", api.objc_getClass) && Find(objc, "sel_registerName", api.sel_registerName)
            && Find(objc, "objc_msgSend", api.objc_msgSend) && Find(objc, "objc_msgSendSuper", api.objc_msgSendSuper)
            && Find(objc, "objc_allocateClassPair", api.objc_allocateClassPair)
            && Find(objc, "objc_registerClassPair", api.objc_registerClassPair) && Find(objc, "class_addMethod", api.class_addMethod)
            && Find(objc, "class_replaceMethod", api.class_replaceMethod) && Find(objc, "class_addIvar", api.class_addIvar)
            && Find(objc, "class_getInstanceVariable", api.class_getInstanceVariable)
            && Find(objc, "object_getIvar", api.object_getIvar) && Find(objc, "object_setIvar", api.object_setIvar)
            && Find(core, "CFRelease", api.CFRelease) && Find(core, "CFStringCreateWithCharacters", api.CFStringCreateWithCharacters)
            && Find(core, "CFStringCreateWithCString", api.CFStringCreateWithCString) && Find(core, "CFStringGetLength", api.CFStringGetLength)
            && Find(core, "CFStringGetCharacterAtIndex", api.CFStringGetCharacterAtIndex)
            && Find(core, "CFDictionaryCreate", api.CFDictionaryCreate) && Find(core, "CFAttributedStringCreate", api.CFAttributedStringCreate)
            && Find(core, "CFNumberCreate", api.CFNumberCreate) && Find(core, "CFRunLoopGetMain", api.CFRunLoopGetMain)
            && Find(core, "CFRunLoopTimerCreate", api.CFRunLoopTimerCreate) && Find(core, "CFRunLoopAddTimer", api.CFRunLoopAddTimer)
            && Find(core, "CFRunLoopTimerInvalidate", api.CFRunLoopTimerInvalidate)
            && Find(core, "CFAbsoluteTimeGetCurrent", api.CFAbsoluteTimeGetCurrent)
            && Find(core, "kCFRunLoopCommonModes", api.kCFRunLoopCommonModes) && Find(core, "kCFBooleanTrue", api.kCFBooleanTrue)
            && Find(core, "kCFTypeDictionaryKeyCallBacks", api.kCFTypeDictionaryKeyCallBacks)
            && Find(core, "kCFTypeDictionaryValueCallBacks", api.kCFTypeDictionaryValueCallBacks)
            && Find(graphics, "CGColorSpaceCreateWithName", api.CGColorSpaceCreateWithName)
            && Find(graphics, "CGColorSpaceRelease", api.CGColorSpaceRelease) && Find(graphics, "kCGColorSpaceSRGB", api.kCGColorSpaceSRGB)
            && Find(graphics, "CGBitmapContextCreate", api.CGBitmapContextCreate)
            && Find(graphics, "CGBitmapContextCreateImage", api.CGBitmapContextCreateImage)
            && Find(graphics, "CGImageRelease", api.CGImageRelease) && Find(graphics, "CGContextRelease", api.CGContextRelease)
            && Find(graphics, "CGContextSaveGState", api.CGContextSaveGState) && Find(graphics, "CGContextRestoreGState", api.CGContextRestoreGState)
            && Find(graphics, "CGContextTranslateCTM", api.CGContextTranslateCTM) && Find(graphics, "CGContextScaleCTM", api.CGContextScaleCTM)
            && Find(graphics, "CGContextSetRGBFillColor", api.CGContextSetRGBFillColor)
            && Find(graphics, "CGContextSetRGBStrokeColor", api.CGContextSetRGBStrokeColor)
            && Find(graphics, "CGContextFillRect", api.CGContextFillRect) && Find(graphics, "CGContextBeginPath", api.CGContextBeginPath)
            && Find(graphics, "CGContextMoveToPoint", api.CGContextMoveToPoint)
            && Find(graphics, "CGContextAddLineToPoint", api.CGContextAddLineToPoint)
            && Find(graphics, "CGContextAddCurveToPoint", api.CGContextAddCurveToPoint) && Find(graphics, "CGContextAddArc", api.CGContextAddArc)
            && Find(graphics, "CGContextAddRect", api.CGContextAddRect) && Find(graphics, "CGContextClosePath", api.CGContextClosePath)
            && Find(graphics, "CGContextFillPath", api.CGContextFillPath) && Find(graphics, "CGContextStrokePath", api.CGContextStrokePath)
            && Find(graphics, "CGContextClip", api.CGContextClip) && Find(graphics, "CGContextClipToRect", api.CGContextClipToRect)
            && Find(graphics, "CGContextSetLineWidth", api.CGContextSetLineWidth) && Find(graphics, "CGContextSetLineCap", api.CGContextSetLineCap)
            && Find(graphics, "CGContextSetLineJoin", api.CGContextSetLineJoin) && Find(graphics, "CGContextSetLineDash", api.CGContextSetLineDash)
            && Find(graphics, "CGContextDrawImage", api.CGContextDrawImage)
            && Find(graphics, "CGContextSetInterpolationQuality", api.CGContextSetInterpolationQuality)
            && Find(graphics, "CGContextSetTextMatrix", api.CGContextSetTextMatrix)
            && Find(graphics, "CGContextSetTextPosition", api.CGContextSetTextPosition)
            && Find(graphics, "CGGradientCreateWithColorComponents", api.CGGradientCreateWithColorComponents)
            && Find(graphics, "CGGradientRelease", api.CGGradientRelease)
            && Find(graphics, "CGContextDrawLinearGradient", api.CGContextDrawLinearGradient)
            && Find(graphics, "CGContextDrawRadialGradient", api.CGContextDrawRadialGradient)
            && Find(text, "CTFontCreateWithName", api.CTFontCreateWithName)
            && Find(text, "CTFontCreateUIFontForLanguage", api.CTFontCreateUIFontForLanguage)
            && Find(text, "CTFontCopyFontDescriptor", api.CTFontCopyFontDescriptor)
            && Find(text, "CTFontDescriptorCreateCopyWithAttributes", api.CTFontDescriptorCreateCopyWithAttributes)
            && Find(text, "CTFontCreateWithFontDescriptor", api.CTFontCreateWithFontDescriptor)
            && Find(text, "CTFontGetAscent", api.CTFontGetAscent) && Find(text, "CTFontGetDescent", api.CTFontGetDescent)
            && Find(text, "CTLineCreateWithAttributedString", api.CTLineCreateWithAttributedString)
            && Find(text, "CTLineGetTypographicBounds", api.CTLineGetTypographicBounds) && Find(text, "CTLineDraw", api.CTLineDraw)
            && Find(text, "kCTFontAttributeName", api.kCTFontAttributeName)
            && Find(text, "kCTForegroundColorFromContextAttributeName", api.kCTForegroundColorFromContextAttributeName)
            && Find(text, "kCTFontTraitsAttribute", api.kCTFontTraitsAttribute) && Find(text, "kCTFontWeightTrait", api.kCTFontWeightTrait);
        return api;
    }
};

/// A CoreFoundation string of wide (UTF-32) text, released with the object.
class String {
  public:
    String(const wchar_t* text, std::size_t length) {
        std::uint16_t units[512];
        std::size_t count = 0;
        for (std::size_t i = 0; i < length && count + 2 <= sizeof(units) / sizeof(units[0]); ++i) {
            std::uint32_t c = static_cast<std::uint32_t>(text[i]);
            if (c >= 0x10000) {
                c -= 0x10000;
                units[count++] = static_cast<std::uint16_t>(0xD800 + (c >> 10));
                units[count++] = static_cast<std::uint16_t>(0xDC00 + (c & 0x3FF));
            } else {
                units[count++] = static_cast<std::uint16_t>(c);
            }
        }
        string_ = Api::Get().CFStringCreateWithCharacters(nullptr, units, static_cast<CFIndex>(count));
    }
    explicit String(const char* utf8) { string_ = Api::Get().CFStringCreateWithCString(nullptr, utf8, kCFStringEncodingUTF8); }
    ~String() {
        if (string_ != nullptr) {
            Api::Get().CFRelease(string_);
        }
    }
    String(const String&) = delete;
    String& operator=(const String&) = delete;
    CFStringRef get() const { return string_; }

  private:
    CFStringRef string_ = nullptr;
};

}  // namespace mac
