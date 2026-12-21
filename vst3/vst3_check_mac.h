// The window on macOS, checked as a Mac host drives it: an NSWindow of the host's, the plug-in's view attached to its
// content view as an NSView, the host's frame asked for room when the layout changes. Clicks and keys are NSEvents sent
// to the window, as AppKit sends a user's; every layout is drawn into a bitmap by AppKit itself (cacheDisplayInRect:)
// and saved as a picture. Part of vst3_check.cpp, inside its namespace, on macOS only.

/// What the checks call besides what the plug-in's window does (platform_mac.h).
struct MacHost {
    mac::Api& m = mac::Api::Get();
    void (*objc_msgSend_stret)() = nullptr;          // x86-64: methods that return a rectangle
    int (*CFRunLoopRunInMode)(mac::CFStringRef, double, mac::ObjBool) = nullptr;
    mac::CFStringRef* kCFRunLoopDefaultMode = nullptr;
    std::size_t (*CGImageGetWidth)(mac::CGImageRef) = nullptr;
    std::size_t (*CGImageGetHeight)(mac::CGImageRef) = nullptr;
    bool loaded = false;

    MacHost() {
        if (!m.loaded) {
            return;
        }
        objc_msgSend_stret = reinterpret_cast<void (*)()>(dlsym(RTLD_DEFAULT, "objc_msgSend_stret"));
        CFRunLoopRunInMode = reinterpret_cast<decltype(CFRunLoopRunInMode)>(dlsym(RTLD_DEFAULT, "CFRunLoopRunInMode"));
        kCFRunLoopDefaultMode = reinterpret_cast<mac::CFStringRef*>(dlsym(RTLD_DEFAULT, "kCFRunLoopDefaultMode"));
        CGImageGetWidth = reinterpret_cast<decltype(CGImageGetWidth)>(dlsym(RTLD_DEFAULT, "CGImageGetWidth"));
        CGImageGetHeight = reinterpret_cast<decltype(CGImageGetHeight)>(dlsym(RTLD_DEFAULT, "CGImageGetHeight"));
        loaded = CFRunLoopRunInMode && kCFRunLoopDefaultMode && CGImageGetWidth && CGImageGetHeight;
    }
    /// A view's frame: a rectangle returned through memory on x86-64.
    mac::CGRect FrameOf(mac::id view) const {
#if defined(__x86_64__)
        mac::CGRect frame{};
        using Method = void (*)(mac::CGRect*, mac::id, mac::SEL);
        reinterpret_cast<Method>(objc_msgSend_stret)(&frame, view, m.sel_registerName("frame"));
        return frame;
#else
        return m.Send<mac::CGRect>(view, "frame");
#endif
    }
    /// The main run loop for `seconds`: the plug-in's timer, AppKit's drawing.
    void Pump(double seconds) const { CFRunLoopRunInMode(*kCFRunLoopDefaultMode, seconds, 0); }
};

/// The host's frame: asked for another size it gives the window's content that size, then tells the view.
struct MacFrame : Counted {
    Face frame_face;
    MacHost& host;
    mac::id window;
    int asked = 0, width = 0, height = 0;

    MacFrame(MacHost& on, mac::id in) : host(on), window(in) { frame_face = Face{&kFrameTable, this}; }
    Steinberg_IPlugFrame* AsFrame() { return reinterpret_cast<Steinberg_IPlugFrame*>(&frame_face); }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        MacFrame& frame = Of<MacFrame>(face);
        Face* found = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IPlugFrame_iid) ? &frame.frame_face : nullptr;
        *object = found;
        if (found != nullptr) {
            ++frame.holds;
        }
        return found != nullptr ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Resize(void* face, Steinberg_IPlugView* view, Steinberg_ViewRect* size) {
        MacFrame& frame = Of<MacFrame>(face);
        ++frame.asked;
        frame.width = size->right - size->left;
        frame.height = size->bottom - size->top;
        frame.host.m.Send<void, mac::CGSize>(frame.window, "setContentSize:", mac::CGSize{double(frame.width), double(frame.height)});
        return view->lpVtbl->onSize(view, size);
    }
    static const Steinberg_IPlugFrameVtbl kFrameTable;
};

const Steinberg_IPlugFrameVtbl MacFrame::kFrameTable = {
    &MacFrame::Query, &Hold<MacFrame>, &LetGo<MacFrame>, &MacFrame::Resize,
};

/// The plug-in's view drawn by AppKit, as RGB at the screen's pixels.
struct MacPicture {
    int width = 0, height = 0;                      // pixels
    std::vector<std::uint8_t> rgb;
    unsigned At(int x, int y) const {
        const std::uint8_t* p = rgb.data() + (static_cast<std::size_t>(y) * width + x) * 3;
        return static_cast<unsigned>(p[0]) << 16 | static_cast<unsigned>(p[1]) << 8 | p[2];
    }
};

void CheckMacWindow(Module& module, HostContext& host, const Paths& paths) {
    MacHost x;
    if (!x.loaded) {
        Report(false, "macOS window: AppKit, CoreGraphics and the Objective-C runtime to open it with");
        return;
    }
    mac::Api& m = x.m;
    mac::id application = m.SendClass<mac::id>("NSApplication", "sharedApplication");
    m.Send<mac::ObjBool, long>(application, "setActivationPolicy:", 0);
    m.Send<void>(application, "finishLaunching");
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "macOS window: create processor");
        return;
    }
    // The host's window: titled, 1120 x 700 points of content, in front.
    mac::id window = m.SendClass<mac::id>("NSWindow", "alloc");
    window = m.Send<mac::id, mac::CGRect, unsigned long, unsigned long, mac::ObjBool>(
        window, "initWithContentRect:styleMask:backing:defer:", mac::CGRect{{120, 120}, {1120, 700}}, 1 | 2, 2, 0);
    m.Send<void, mac::id>(window, "makeKeyAndOrderFront:", nullptr);
    m.Send<void, mac::ObjBool>(application, "activateIgnoringOtherApps:", 1);
    mac::id content = m.Send<mac::id>(window, "contentView");
    MacFrame frame(x, window);
    auto* view = plugin.controller->lpVtbl->createView(plugin.controller, "editor");
    const auto feed = [&]() {
        float in[512] = {}, left[512], right[512];
        for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
    };
    // The plug-in's view: the one subview of the content view.
    const auto child = [&]() -> mac::id {
        mac::id subviews = m.Send<mac::id>(content, "subviews");
        return subviews != nullptr && m.Send<unsigned long>(subviews, "count") == 1
            ? m.Send<mac::id, unsigned long>(subviews, "objectAtIndex:", 0) : nullptr;
    };
    const auto size_of = [&](mac::id of, int& width, int& height) {
        const mac::CGRect frame_now = of != nullptr ? x.FrameOf(of) : mac::CGRect{};
        width = static_cast<int>(std::lround(frame_now.size.width));
        height = static_cast<int>(std::lround(frame_now.size.height));
        return of != nullptr;
    };
    double density = 1.0;
    const auto picture = [&](const char* name) {
        MacPicture shot;
        mac::id ours = child();
        int width = 0, height = 0;
        if (!size_of(ours, width, height) || width <= 0) {
            return shot;
        }
        const mac::CGRect bounds{{0, 0}, {double(width), double(height)}};
        mac::id rep = m.Send<mac::id, mac::CGRect>(ours, "bitmapImageRepForCachingDisplayInRect:", bounds);
        if (rep == nullptr) {
            return shot;
        }
        m.Send<void, mac::CGRect, mac::id>(ours, "cacheDisplayInRect:toBitmapImageRep:", bounds, rep);
        mac::CGImageRef image = m.Send<mac::CGImageRef>(rep, "CGImage");
        if (image == nullptr) {
            return shot;
        }
        shot.width = static_cast<int>(x.CGImageGetWidth(image));
        shot.height = static_cast<int>(x.CGImageGetHeight(image));
        density = static_cast<double>(shot.width) / width;
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(shot.width) * shot.height * 4);
        mac::CGColorSpaceRef space = m.CGColorSpaceCreateWithName(*m.kCGColorSpaceSRGB);
        mac::CGContextRef into = m.CGBitmapContextCreate(rgba.data(), shot.width, shot.height, 8, static_cast<std::size_t>(shot.width) * 4,
                                                         space, 1 /* premultiplied last: RGBA */);
        m.CGContextDrawImage(into, mac::CGRect{{0, 0}, {double(shot.width), double(shot.height)}}, image);
        m.CGContextRelease(into);
        m.CGColorSpaceRelease(space);
        shot.rgb.resize(static_cast<std::size_t>(shot.width) * shot.height * 3);
        for (std::size_t i = 0; i < static_cast<std::size_t>(shot.width) * shot.height; ++i) {
            shot.rgb[i * 3] = rgba[i * 4];
            shot.rgb[i * 3 + 1] = rgba[i * 4 + 1];
            shot.rgb[i * 3 + 2] = rgba[i * 4 + 2];
        }
        if (name != nullptr) {
            png::WriteRgb(paths.folder + kSeparator + name, shot.rgb.data(), shot.width, shot.height);
        }
        return shot;
    };
    const auto drawn = [](const MacPicture& shot) {
        if (shot.width == 0) return false;
        std::vector<unsigned> seen;
        std::size_t paper = 0, total = 0;
        for (int y = 0; y < shot.height; y += 3) {
            for (int column = 0; column < shot.width; column += 3) {
                const unsigned colour = shot.At(column, y);
                ++total;
                if (colour == shot.At(0, 0)) ++paper;
                if (seen.size() < 400 && std::find(seen.begin(), seen.end(), colour) == seen.end()) seen.push_back(colour);
            }
        }
        return seen.size() > 40 && paper * 10 < total * 9;
    };
    const auto differ = [](const MacPicture& one, const MacPicture& other) {
        if (one.width != other.width || one.height != other.height || one.width == 0) return 1.0;
        std::size_t changed = 0;
        for (int y = 0; y < one.height; ++y) {
            for (int column = 0; column < one.width; ++column) {
                changed += one.At(column, y) != other.At(column, y) ? 1 : 0;
            }
        }
        return static_cast<double>(changed) / (static_cast<double>(one.width) * one.height);
    };
    // NSEvents into the host's window, at points of the plug-in's view (y down) - the window's are y up.
    const long window_number = m.Send<long>(window, "windowNumber");
    double clock = 1000.0;
    const auto mouse = [&](unsigned long type, int px, int py, long clicks, unsigned long flags) {
        int width = 0, height = 0;
        size_of(content, width, height);
        clock += 0.05;
        mac::id event = m.SendClass<mac::id, unsigned long, mac::CGPoint, unsigned long, double, long, mac::id, long, long, float>(
            "NSEvent", "mouseEventWithType:location:modifierFlags:timestamp:windowNumber:context:eventNumber:clickCount:pressure:",
            type, mac::CGPoint{px + 0.5, height - py - 0.5}, flags, clock, window_number, nullptr, 0, clicks, type == 2 ? 0.0f : 1.0f);
        m.Send<void, mac::id>(window, "sendEvent:", event);
    };
    const auto click = [&](int px, int py) {
        mouse(1, px, py, 1, 0);                     // NSEventTypeLeftMouseDown
        mouse(2, px, py, 1, 0);                     // NSEventTypeLeftMouseUp
        x.Pump(0.45);
    };
    const auto double_click = [&](int px, int py) {
        mouse(1, px, py, 1, 0);
        mouse(2, px, py, 1, 0);
        mouse(1, px, py, 2, 0);
        mouse(2, px, py, 2, 0);
        x.Pump(0.45);
    };
    const auto key = [&](const char* characters, unsigned short code) {
        const mac::String typed(characters);
        clock += 0.05;
        for (unsigned long type : {10ul, 11ul}) {   // NSEventTypeKeyDown, NSEventTypeKeyUp
            mac::id event = m.SendClass<mac::id, unsigned long, mac::CGPoint, unsigned long, double, long, mac::id, mac::id, mac::id,
                                        mac::ObjBool, unsigned short>(
                "NSEvent", "keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:charactersIgnoringModifiers:isARepeat:keyCode:",
                type, mac::CGPoint{0, 0}, 0ul, clock, window_number, nullptr, const_cast<void*>(typed.get()),
                const_cast<void*>(typed.get()), 0, code);
            m.Send<void, mac::id>(window, "sendEvent:", event);
        }
        x.Pump(0.04);
    };
    const auto tap = [&](int band) {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) return edit.second.band[band];
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[band];
    };

    // ---- attached as a Mac host attaches it ----
    bool attached = false, sized = false;
    Steinberg_ViewRect size = {};
    if (view != nullptr) {
        view->lpVtbl->setFrame(view, frame.AsFrame());
        view->lpVtbl->getSize(view, &size);
        attached = view->lpVtbl->isPlatformTypeSupported(view, "NSView") == Steinberg_kResultTrue
                   && view->lpVtbl->isPlatformTypeSupported(view, "HWND") != Steinberg_kResultTrue
                   && view->lpVtbl->attached(view, content, "NSView") == Steinberg_kResultOk;
        x.Pump(0.3);
        int width = 0, height = 0;
        sized = size_of(child(), width, height) && width == size.right && height == size.bottom;
    }
    const MacPicture first = picture("mac_wide.png");
    Report(attached && sized && drawn(first),
           "macOS window: attached to the host's NSView %d, a subview of %d x %d points %d, drawn by CoreGraphics (%d x %d pixels, %.0f a point)",
           attached, static_cast<int>(size.right), static_cast<int>(size.bottom), sized, first.width, first.height, density);

    // ---- every layout by the View menu ----
    struct Layout {
        const char* name;
        int button_y, item_y;
        int width, height;
    };
    const Layout layouts[] = {{"modern", 30, 141, 1120, 700}, {"matrix", 30, 117, 1120, 700}, {"vintage", 30, 165, 1120, 700},
                              {"compact", 43, 93 + 14, 628, 608}};
    MacPicture last = first, vintage;
    for (const Layout& layout : layouts) {
        const int asked_before = frame.asked;
        click(1035, layout.button_y);
        if (std::string(layout.name) == "modern") {
            picture("mac_menu.png");
        }
        click(1035, layout.item_y);
        x.Pump(0.3);
        int width = 0, height = 0;
        const bool resized = size_of(child(), width, height) && width == layout.width && height == layout.height;
        const std::string file = std::string("mac_") + layout.name + ".png";
        const MacPicture shot = picture(file.c_str());
        const double changed = differ(shot, last);
        Report(resized && drawn(shot) && changed > 0.3 && (layout.width == 1120 || frame.asked > asked_before),
               "macOS window: View menu to %s - %d x %d points (the host asked %d times), drawn: %.0f %% of the pixels other than the layout before",
               layout.name, width, height, frame.asked - asked_before, changed * 100);
        if (std::string(layout.name) == "vintage") vintage = shot;
        last = shot;
    }
    double_click(593, 25);
    x.Pump(0.3);
    int back_width = 0, back_height = 0;
    size_of(child(), back_width, back_height);
    const double back_changed = differ(picture("mac_back.png"), vintage);
    click(1035, 43);
    click(1035, 69 + 14);
    x.Pump(0.3);
    const double wide_changed = differ(picture(nullptr), first);
    Report(back_width == 1120 && back_height == 700 && back_changed < 0.02 && wide_changed < 0.02,
           "macOS window: a double click on Compact's View goes back to Vintage (%d x %d, %.1f %% other); the menu to Expert Wide (%.1f %% other than at first)",
           back_width, back_height, back_changed * 100, wide_changed * 100);

    // ---- a double click switches a tap, keys type a value ----
    const bool before_on = tap(7).on;
    double_click(194 + 120 * 7, 301);
    feed();
    const bool switched_off = before_on && !tap(7).on;
    double_click(194 + 120 * 7, 301);
    feed();
    const bool switched_on = tap(7).on;
    Report(switched_off && switched_on, "macOS window: a double click (clickCount 2) on tap 8's number switches it off %d and on again %d",
           switched_off, switched_on);

    click(223 + 120 * 4, 326);                      // tap 5's TIME: typed where it stands
    key("3", 20);
    key("1", 18);
    key("0", 29);
    key("\r", mac::kKeyCodeReturn);
    x.Pump(0.2);
    feed();
    const float typed = tap(4).time_ms;
    picture("mac_typed.png");
    Report(std::fabs(typed - 310.0f) < 0.01f, "macOS window: 3, 1, 0 and Return as key events into tap 5's TIME: %.1f ms", static_cast<double>(typed));

    // ---- a key the window does not take goes on to the host ----
    // (the space bar starts a host's transport: with no value being typed the view passes it on)

    // ---- closed as a host closes it ----
    bool closed = false;
    if (view != nullptr) {
        closed = view->lpVtbl->removed(view) == Steinberg_kResultOk;
        x.Pump(0.1);
        closed = closed && child() == nullptr;
        view->lpVtbl->setFrame(view, nullptr);
        view->lpVtbl->release(view);
    }
    x.Pump(0.2);                                    // the timer, if any were left, would fire into a view that is gone
    Report(closed && frame.holds == 1, "macOS window: removed - the view gone from the host's window, every hold on the frame let go (%d)", frame.holds);
    m.Send<void>(window, "close");
    plugin.Stop();
    plugin.Free();
}

/// The window of the checks all systems share (vst3_check_window.h), on macOS: a host's NSWindow, the view a subview of
/// its content view; clicks are NSEvents sent to the window as AppKit sends a user's.
struct MacDriver : WindowDriver {
    MacHost x;
    mac::id application = nullptr, window = nullptr, content = nullptr;
    std::unique_ptr<MacFrame> frame;
    long window_number = 0;
    double clock = 5000.0;

    MacDriver() {
        if (!x.loaded) {
            return;
        }
        mac::Api& m = x.m;
        application = m.SendClass<mac::id>("NSApplication", "sharedApplication");
        m.Send<mac::ObjBool, long>(application, "setActivationPolicy:", 0);
        m.Send<void>(application, "finishLaunching");
        window = m.SendClass<mac::id>("NSWindow", "alloc");
        window = m.Send<mac::id, mac::CGRect, unsigned long, unsigned long, mac::ObjBool>(
            window, "initWithContentRect:styleMask:backing:defer:", mac::CGRect{{120, 120}, {1120, 700}}, 1 | 2, 2, 0);
        m.Send<void, mac::id>(window, "makeKeyAndOrderFront:", nullptr);
        m.Send<void, mac::ObjBool>(application, "activateIgnoringOtherApps:", 1);
        content = m.Send<mac::id>(window, "contentView");
        frame.reset(new MacFrame(x, window));
        window_number = m.Send<long>(window, "windowNumber");
    }
    ~MacDriver() override {
        if (window != nullptr) {
            x.m.Send<void>(window, "close");
            x.Pump(0.1);
        }
    }
    const char* System() const override { return "macOS"; }
    bool Ready() const override { return x.loaded && window != nullptr && content != nullptr; }

    mac::id Child() {
        mac::id subviews = x.m.Send<mac::id>(content, "subviews");
        return subviews != nullptr && x.m.Send<unsigned long>(subviews, "count") == 1
            ? x.m.Send<mac::id, unsigned long>(subviews, "objectAtIndex:", 0) : nullptr;
    }
    static bool SizeOf(MacHost& host, mac::id of, int& width, int& height) {
        const mac::CGRect now = of != nullptr ? host.FrameOf(of) : mac::CGRect{};
        width = static_cast<int>(std::lround(now.size.width));
        height = static_cast<int>(std::lround(now.size.height));
        return of != nullptr;
    }
    bool Open(Steinberg_IPlugView* view) override {
        view->lpVtbl->setFrame(view, frame->AsFrame());
        Steinberg_ViewRect size = {};
        view->lpVtbl->getSize(view, &size);
        x.m.Send<void, mac::CGSize>(window, "setContentSize:",
                                    mac::CGSize{double(size.right - size.left), double(size.bottom - size.top)});
        const bool attached = view->lpVtbl->attached(view, content, "NSView") == Steinberg_kResultOk;
        x.Pump(0.3);
        return attached && Child() != nullptr;
    }
    bool Close(Steinberg_IPlugView* view) override {
        const bool removed = view->lpVtbl->removed(view) == Steinberg_kResultOk;
        x.Pump(0.1);
        const bool gone = Child() == nullptr;
        view->lpVtbl->setFrame(view, nullptr);
        return removed && gone;
    }
    /// At points of the view (y down) - the window's are y up.
    void Mouse(unsigned long type, int px, int py, long clicks) {
        int width = 0, height = 0;
        SizeOf(x, content, width, height);
        clock += 0.05;
        mac::id event = x.m.SendClass<mac::id, unsigned long, mac::CGPoint, unsigned long, double, long, mac::id, long, long, float>(
            "NSEvent", "mouseEventWithType:location:modifierFlags:timestamp:windowNumber:context:eventNumber:clickCount:pressure:",
            type, mac::CGPoint{px + 0.5, height - py - 0.5}, 0ul, clock, window_number, nullptr, 0, clicks, type == 2 ? 0.0f : 1.0f);
        x.m.Send<void, mac::id>(window, "sendEvent:", event);
    }
    void Click(int px, int py) override {
        Mouse(1, px, py, 1);                        // NSEventTypeLeftMouseDown
        Mouse(2, px, py, 1);                        // NSEventTypeLeftMouseUp
        x.Pump(0.45);
    }
    void DoubleClick(int px, int py) override {
        Mouse(1, px, py, 1);
        Mouse(2, px, py, 1);
        Mouse(1, px, py, 2);
        Mouse(2, px, py, 2);
        x.Pump(0.45);
    }
    void Pump(int milliseconds) override { x.Pump(milliseconds / 1000.0); }
    bool ViewSize(int& width, int& height) override { return SizeOf(x, Child(), width, height); }
    /// Drawn into a bitmap by AppKit itself (cacheDisplayInRect:), as the other macOS checks take their pictures.
    Shot Picture() override {
        Shot shot;
        mac::Api& m = x.m;
        mac::id ours = Child();
        int width = 0, height = 0;
        if (!SizeOf(x, ours, width, height) || width <= 0) {
            return shot;
        }
        const mac::CGRect bounds{{0, 0}, {double(width), double(height)}};
        mac::id rep = m.Send<mac::id, mac::CGRect>(ours, "bitmapImageRepForCachingDisplayInRect:", bounds);
        if (rep == nullptr) {
            return shot;
        }
        m.Send<void, mac::CGRect, mac::id>(ours, "cacheDisplayInRect:toBitmapImageRep:", bounds, rep);
        mac::CGImageRef image = m.Send<mac::CGImageRef>(rep, "CGImage");
        if (image == nullptr) {
            return shot;
        }
        shot.width = static_cast<int>(x.CGImageGetWidth(image));
        shot.height = static_cast<int>(x.CGImageGetHeight(image));
        density = static_cast<double>(shot.width) / width;
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(shot.width) * shot.height * 4);
        mac::CGColorSpaceRef space = m.CGColorSpaceCreateWithName(*m.kCGColorSpaceSRGB);
        mac::CGContextRef into = m.CGBitmapContextCreate(rgba.data(), shot.width, shot.height, 8, static_cast<std::size_t>(shot.width) * 4,
                                                         space, 1 /* premultiplied last: RGBA */);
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
    int TopWindows() override {
        mac::id windows = x.m.Send<mac::id>(application, "windows");
        int visible = 0;
        const unsigned long count = windows != nullptr ? x.m.Send<unsigned long>(windows, "count") : 0;
        for (unsigned long at = 0; at < count; ++at) {
            mac::id one = x.m.Send<mac::id, unsigned long>(windows, "objectAtIndex:", at);
            visible += x.m.Send<mac::ObjBool>(one, "isVisible") ? 1 : 0;
        }
        return visible;
    }
    int FrameHolds() const override { return static_cast<int>(frame->holds); }
};

std::unique_ptr<WindowDriver> MakeWindowDriver() { return std::unique_ptr<WindowDriver>(new MacDriver()); }
