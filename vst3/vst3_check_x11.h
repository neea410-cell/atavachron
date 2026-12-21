// The window on Linux, checked as a Linux host drives it: a window of the host's on an X server (Xvfb when the checks
// run unseen), the plug-in's view attached to it as X11EmbedWindowID, and the host's run loop - IRunLoop, given with the
// frame - calling the view back when its connection to the server has something to read and every 40 ms. The checks
// press, wheel and type by X events sent to the plug-in's window, read its pixels back, and save a picture of every
// layout. Part of vst3_check.cpp, inside its namespace, on Linux only.

/// Xlib's functions the checks call besides those of the plug-in's window (platform_x11.h).
struct XHost {
    x11::Api& X = x11::Api::Get();
    x11::XImage* (*XGetImage)(x11::Display*, x11::Drawable, int, int, unsigned, unsigned, unsigned long, int) = nullptr;
    x11::Status (*XQueryTree)(x11::Display*, x11::Window, x11::Window*, x11::Window*, x11::Window**, unsigned*) = nullptr;
    x11::Status (*XSendEvent)(x11::Display*, x11::Window, x11::Bool, long, x11::XEvent*) = nullptr;
    unsigned char (*XKeysymToKeycode)(x11::Display*, x11::KeySym) = nullptr;
    x11::Status (*XGetGeometry)(x11::Display*, x11::Drawable, x11::Window*, int*, int*, unsigned*, unsigned*, unsigned*, unsigned*) = nullptr;
    int (*XFree)(void*) = nullptr;
    x11::Window (*XRootWindow)(x11::Display*, int) = nullptr;
    bool loaded = false;

    XHost() {
        void* library = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr || !X.loaded) {
            return;
        }
        XGetImage = reinterpret_cast<decltype(XGetImage)>(dlsym(library, "XGetImage"));
        XQueryTree = reinterpret_cast<decltype(XQueryTree)>(dlsym(library, "XQueryTree"));
        XSendEvent = reinterpret_cast<decltype(XSendEvent)>(dlsym(library, "XSendEvent"));
        XKeysymToKeycode = reinterpret_cast<decltype(XKeysymToKeycode)>(dlsym(library, "XKeysymToKeycode"));
        XGetGeometry = reinterpret_cast<decltype(XGetGeometry)>(dlsym(library, "XGetGeometry"));
        XFree = reinterpret_cast<decltype(XFree)>(dlsym(library, "XFree"));
        XRootWindow = reinterpret_cast<decltype(XRootWindow)>(dlsym(library, "XRootWindow"));
        loaded = XGetImage && XQueryTree && XSendEvent && XKeysymToKeycode && XGetGeometry && XFree && XRootWindow;
    }
};

/// The host's frame and run loop: asked for another size it gives the room; it watches the descriptors and keeps the
/// timers the view registers, and calls them while Pump runs - as a host's event loop does.
struct LinuxFrame : Counted {
    Face frame_face, loop_face;
    XHost& x;
    x11::Display* display = nullptr;
    x11::Window window = 0;
    int asked = 0, width = 0, height = 0;
    struct Watched {
        Steinberg_Linux_IEventHandler* handler;
        int fd;
    };
    struct Tick {
        Steinberg_Linux_ITimerHandler* handler;
        std::uint64_t interval, due;
    };
    std::vector<Watched> watches;
    std::vector<Tick> ticks;
    int watches_ever = 0, ticks_ever = 0;

    LinuxFrame(XHost& host, x11::Display* on, x11::Window in) : x(host), display(on), window(in) {
        frame_face = Face{&kFrameTable, this};
        loop_face = Face{&kLoopTable, this};
    }
    Steinberg_IPlugFrame* AsFrame() { return reinterpret_cast<Steinberg_IPlugFrame*>(&frame_face); }

    static std::uint64_t Now() {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    /// The loop for `ms`: what the watched descriptors have to read, and the timers that are due.
    void Pump(int ms) {
        const std::uint64_t end = Now() + static_cast<std::uint64_t>(ms);
        do {
            std::vector<Watched> now_watched = watches;
            std::vector<pollfd> polled;
            for (const Watched& watch : now_watched) {
                polled.push_back(pollfd{watch.fd, POLLIN, 0});
            }
            if (!polled.empty() && poll(polled.data(), polled.size(), 5) > 0) {
                for (std::size_t i = 0; i < polled.size(); ++i) {
                    if ((polled[i].revents & POLLIN) != 0) {
                        now_watched[i].handler->lpVtbl->onFDIsSet(now_watched[i].handler, now_watched[i].fd);
                    }
                }
            } else if (polled.empty()) {
                usleep(5000);
            }
            const std::uint64_t now = Now();
            for (std::size_t i = 0; i < ticks.size(); ++i) {
                if (ticks[i].due <= now) {
                    ticks[i].due = now + ticks[i].interval;
                    Steinberg_Linux_ITimerHandler* handler = ticks[i].handler;
                    handler->lpVtbl->onTimer(handler);
                }
            }
        } while (Now() < end);
    }

    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Query(void* face, const Steinberg_TUID iid, void** object) {
        LinuxFrame& frame = Of<LinuxFrame>(face);
        Face* found = SameId(iid, Steinberg_FUnknown_iid) || SameId(iid, Steinberg_IPlugFrame_iid) ? &frame.frame_face
                    : SameId(iid, Steinberg_Linux_IRunLoop_iid) ? &frame.loop_face : nullptr;
        *object = found;
        if (found != nullptr) {
            ++frame.holds;
        }
        return found != nullptr ? Steinberg_kResultOk : Steinberg_kNoInterface;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Resize(void* face, Steinberg_IPlugView* view, Steinberg_ViewRect* size) {
        LinuxFrame& frame = Of<LinuxFrame>(face);
        ++frame.asked;
        frame.width = size->right - size->left;
        frame.height = size->bottom - size->top;
        frame.x.X.XResizeWindow(frame.display, frame.window, static_cast<unsigned>(frame.width), static_cast<unsigned>(frame.height));
        frame.x.X.XFlush(frame.display);
        return view->lpVtbl->onSize(view, size);
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Watch(void* face, Steinberg_Linux_IEventHandler* handler, Steinberg_Linux_FileDescriptor fd) {
        LinuxFrame& frame = Of<LinuxFrame>(face);
        frame.watches.push_back({handler, fd});
        ++frame.watches_ever;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Unwatch(void* face, Steinberg_Linux_IEventHandler* handler) {
        auto& list = Of<LinuxFrame>(face).watches;
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (list[i].handler == handler) {
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                return Steinberg_kResultOk;
            }
        }
        return Steinberg_kInvalidArgument;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Time(void* face, Steinberg_Linux_ITimerHandler* handler, Steinberg_Linux_TimerInterval ms) {
        LinuxFrame& frame = Of<LinuxFrame>(face);
        frame.ticks.push_back({handler, ms, Now() + ms});
        ++frame.ticks_ever;
        return Steinberg_kResultOk;
    }
    static Steinberg_tresult SMTG_STDMETHODCALLTYPE Untime(void* face, Steinberg_Linux_ITimerHandler* handler) {
        auto& list = Of<LinuxFrame>(face).ticks;
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (list[i].handler == handler) {
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                return Steinberg_kResultOk;
            }
        }
        return Steinberg_kInvalidArgument;
    }
    static const Steinberg_IPlugFrameVtbl kFrameTable;
    static const Steinberg_Linux_IRunLoopVtbl kLoopTable;
};

const Steinberg_IPlugFrameVtbl LinuxFrame::kFrameTable = {
    &LinuxFrame::Query, &Hold<LinuxFrame>, &LetGo<LinuxFrame>, &LinuxFrame::Resize,
};
const Steinberg_Linux_IRunLoopVtbl LinuxFrame::kLoopTable = {
    &LinuxFrame::Query, &Hold<LinuxFrame>, &LetGo<LinuxFrame>,
    &LinuxFrame::Watch, &LinuxFrame::Unwatch, &LinuxFrame::Time, &LinuxFrame::Untime,
};

/// The plug-in's window as RGB, read back from the server.
struct XPicture {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgb;
    unsigned At(int x, int y) const {
        const std::uint8_t* p = rgb.data() + (static_cast<std::size_t>(y) * width + x) * 3;
        return static_cast<unsigned>(p[0]) << 16 | static_cast<unsigned>(p[1]) << 8 | p[2];
    }
};

void CheckLinuxWindow(Module& module, HostContext& host, const Paths& paths) {
    XHost x;
    x11::Display* display = x.loaded ? x.X.XOpenDisplay(nullptr) : nullptr;
    if (display == nullptr) {
        Report(false, "Linux window: an X server to open it on (DISPLAY: %s)", std::getenv("DISPLAY") != nullptr ? std::getenv("DISPLAY") : "none");
        return;
    }
    Instance plugin;
    if (!plugin.Make(module, host, nullptr) || !plugin.Recall(PlaceOfName("611")) || !plugin.Start(48000.0)) {
        Report(false, "Linux window: create processor");
        x.X.XCloseDisplay(display);
        return;
    }
    const x11::Window root = x.XRootWindow(display, x.X.XDefaultScreen(display));
    const x11::Window parent = x.X.XCreateSimpleWindow(display, root, 0, 0, 1120, 700, 0, 0, 0x202020);
    x.X.XMapWindow(display, parent);
    x.X.XSync(display, 0);
    LinuxFrame frame(x, display, parent);
    auto* view = plugin.controller->lpVtbl->createView(plugin.controller, "editor");
    const auto feed = [&]() {
        float in[512] = {}, left[512], right[512];
        for (int i = 0; i < 4; ++i) plugin.Play(in, in, left, right, 512);
    };
    // The plug-in's window: the one child of the host's.
    const auto child = [&]() -> x11::Window {
        x11::Window found_root = 0, found_parent = 0, *children = nullptr;
        unsigned count = 0;
        x11::Window found = 0;
        if (x.XQueryTree(display, parent, &found_root, &found_parent, &children, &count) != 0) {
            found = count == 1 ? children[0] : 0;
            if (children != nullptr) x.XFree(children);
        }
        return found;
    };
    const auto size_of = [&](x11::Window window, int& width, int& height) {
        x11::Window found_root = 0;
        int left = 0, top = 0;
        unsigned w = 0, h = 0, border = 0, depth = 0;
        const bool known = window != 0 && x.XGetGeometry(display, window, &found_root, &left, &top, &w, &h, &border, &depth) != 0;
        width = known ? static_cast<int>(w) : 0;
        height = known ? static_cast<int>(h) : 0;
        return known;
    };
    const auto picture = [&](const char* name) {
        XPicture shot;
        const x11::Window window = child();
        int width = 0, height = 0;
        if (!size_of(window, width, height)) {
            return shot;
        }
        x11::XImage* image = x.XGetImage(display, window, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height), ~0ul, x11::ZPixmap);
        if (image == nullptr) {
            return shot;
        }
        shot.width = width;
        shot.height = height;
        shot.rgb.resize(static_cast<std::size_t>(width) * height * 3);
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* row = reinterpret_cast<const std::uint8_t*>(image->data) + static_cast<std::size_t>(y) * image->bytes_per_line;
            for (int column = 0; column < width; ++column) {
                std::uint8_t* to = shot.rgb.data() + (static_cast<std::size_t>(y) * width + column) * 3;
                to[0] = row[column * 4 + 2];
                to[1] = row[column * 4 + 1];
                to[2] = row[column * 4 + 0];
            }
        }
        image->f.destroy_image(image);
        if (name != nullptr) {
            png::WriteRgb(paths.folder + kSeparator + name, shot.rgb.data(), shot.width, shot.height);
        }
        return shot;
    };
    // Something is drawn: many colours, and the paper does not cover nearly all of it.
    const auto drawn = [](const XPicture& shot) {
        if (shot.width == 0) return false;
        std::vector<unsigned> seen;
        std::size_t paper = 0, total = static_cast<std::size_t>(shot.width) * shot.height;
        for (int y = 0; y < shot.height; y += 3) {
            for (int column = 0; column < shot.width; column += 3) {
                const unsigned colour = shot.At(column, y);
                if (colour == shot.At(0, 0)) ++paper;
                if (seen.size() < 400 && std::find(seen.begin(), seen.end(), colour) == seen.end()) seen.push_back(colour);
            }
        }
        return seen.size() > 40 && paper * 9 < total * 9 / 10 * 1;      // under 90 % of the sampled pixels
    };
    // The share of pixels two pictures differ in (all of them when their sizes differ).
    const auto differ = [](const XPicture& one, const XPicture& other) {
        if (one.width != other.width || one.height != other.height || one.width == 0) return 1.0;
        std::size_t changed = 0;
        for (int y = 0; y < one.height; ++y) {
            for (int column = 0; column < one.width; ++column) {
                changed += one.At(column, y) != other.At(column, y) ? 1 : 0;
            }
        }
        return static_cast<double>(changed) / (static_cast<double>(one.width) * one.height);
    };
    const auto send = [&](x11::XEvent& event, long mask) {
        x.XSendEvent(display, event.xany.window, 0, mask, &event);
        x.X.XFlush(display);
    };
    const auto button = [&](int type, unsigned which, int px, int py, unsigned state) {
        x11::XEvent event = {};
        event.xbutton.type = type;
        event.xbutton.display = display;
        event.xbutton.window = child();
        event.xbutton.root = root;
        event.xbutton.x = px;
        event.xbutton.y = py;
        event.xbutton.x_root = px;
        event.xbutton.y_root = py;
        event.xbutton.state = state;
        event.xbutton.button = which;
        event.xbutton.same_screen = 1;
        send(event, type == x11::ButtonPress ? x11::ButtonPressMask : x11::ButtonReleaseMask);
    };
    // A click: press and release, and the run loop given time to hand them over - longer than a double click, so that
    // the next press at the same place is not taken for the second of two.
    const auto click = [&](int px, int py) {
        button(x11::ButtonPress, x11::Button1, px, py, 0);
        button(x11::ButtonRelease, x11::Button1, px, py, x11::Button1Mask);
        frame.Pump(450);
    };
    const auto double_click = [&](int px, int py) {
        button(x11::ButtonPress, x11::Button1, px, py, 0);
        button(x11::ButtonRelease, x11::Button1, px, py, x11::Button1Mask);
        button(x11::ButtonPress, x11::Button1, px, py, 0);
        button(x11::ButtonRelease, x11::Button1, px, py, x11::Button1Mask);
        frame.Pump(450);
    };
    const auto key = [&](x11::KeySym symbol) {
        x11::XEvent event = {};
        event.xkey.type = x11::KeyPress;
        event.xkey.display = display;
        event.xkey.window = child();
        event.xkey.root = root;
        event.xkey.keycode = x.XKeysymToKeycode(display, symbol);
        event.xkey.same_screen = 1;
        send(event, x11::KeyPressMask);
        event.xkey.type = x11::KeyRelease;
        send(event, x11::KeyReleaseMask);
        frame.Pump(40);
    };
    const auto tap = [&](int band) {
        std::vector<std::pair<int, ud::Patch>> edits;
        EditedIn(plugin.State(), &edits);
        for (const auto& edit : edits) {
            if (edit.first == 611) return edit.second.band[band];
        }
        return ud::kPedalPatches.patch[PlaceOfName("611")].band[band];
    };

    // ---- attached as a Linux host attaches it ----
    bool attached = false, sized = false, looped = false;
    Steinberg_ViewRect size = {};
    if (view != nullptr) {
        view->lpVtbl->setFrame(view, frame.AsFrame());
        void* scale_face = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        view->lpVtbl->getSize(view, &size);
        attached = view->lpVtbl->isPlatformTypeSupported(view, "X11EmbedWindowID") == Steinberg_kResultTrue
                   && view->lpVtbl->isPlatformTypeSupported(view, "HWND") != Steinberg_kResultTrue
                   && view->lpVtbl->attached(view, reinterpret_cast<void*>(static_cast<std::uintptr_t>(parent)), "X11EmbedWindowID") == Steinberg_kResultOk;
        frame.Pump(300);
        int width = 0, height = 0;
        sized = size_of(child(), width, height) && width == size.right && height == size.bottom;
        looped = frame.watches.size() == 1 && frame.ticks.size() == 1 && frame.ticks[0].interval == 40;
    }
    Report(attached && sized && looped,
           "Linux window: attached to the host's X window as X11EmbedWindowID (not HWND) %d, a child of %d x %d %d, its connection watched and a tick of 40 ms in the host's run loop %d",
           attached, static_cast<int>(size.right), static_cast<int>(size.bottom), sized, looped);
    const XPicture first = picture("linux_wide.png");
    Report(drawn(first), "Linux window: Expert Wide drawn by Cairo and put on the window (%d x %d, read back from the X server)", first.width, first.height);

    // ---- every layout by the View menu: the host is asked for the room, the window takes it, the layout is drawn ----
    // The menu hangs from the View button: at y 30 in Wide, Modern and Matrix, at 43 in Vintage, its items 14 lower.
    struct Layout {
        const char* name;
        int button_y, item_y;           // the button of the layout the menu is opened in, the item chosen
        int width, height;
    };
    const Layout layouts[] = {{"modern", 30, 141, 1120, 700}, {"matrix", 30, 117, 1120, 700}, {"vintage", 30, 165, 1120, 700},
                              {"compact", 43, 93 + 14, 628, 608}};
    XPicture last = first, layouts_vintage;
    for (const Layout& layout : layouts) {
        const int asked_before = frame.asked;
        click(1035, layout.button_y);
        if (std::string(layout.name) == "modern") {
            picture("linux_menu.png");                 // the View menu over Expert Wide, as it is drawn on Linux
        }
        click(1035, layout.item_y);
        frame.Pump(300);
        int width = 0, height = 0;
        const bool resized = size_of(child(), width, height) && width == layout.width && height == layout.height;
        const std::string file = std::string("linux_") + layout.name + ".png";
        const XPicture shot = picture(file.c_str());
        const double changed = differ(shot, last);
        Report(resized && drawn(shot) && changed > 0.3 && (layout.width == 1120 || frame.asked > asked_before),
               "Linux window: View menu to %s - %d x %d (the host asked %d times), drawn: %.0f %% of the pixels other than the layout before",
               layout.name, width, height, frame.asked - asked_before, changed * 100);
        if (std::string(layout.name) == "vintage") layouts_vintage = shot;
        last = shot;
    }
    // from Compact, a double click on View goes back to the large layout used last (Vintage), then the menu to Expert Wide
    double_click(593, 25);
    frame.Pump(300);
    int back_width = 0, back_height = 0;
    size_of(child(), back_width, back_height);
    const double back_changed = differ(picture("linux_back.png"), layouts_vintage);
    click(1035, 43);
    click(1035, 69 + 14);
    frame.Pump(300);
    int wide_width = 0, wide_height = 0;
    size_of(child(), wide_width, wide_height);
    const double wide_changed = differ(picture(nullptr), first);
    Report(back_width == 1120 && back_height == 700 && back_changed < 0.02 && wide_width == 1120 && wide_height == 700 && wide_changed < 0.02,
           "Linux window: a double click on Compact's View goes back to Vintage (%d x %d, %.1f %% of its pixels other); the menu to Expert Wide (%.1f %% other than at first)",
           back_width, back_height, back_changed * 100, wide_changed * 100);

    // ---- a double click switches a tap, the wheel moves a value, keys type one ----
    const bool before_on = tap(7).on;
    double_click(194 + 120 * 7, 301);
    feed();
    const bool switched_off = before_on && !tap(7).on;
    double_click(194 + 120 * 7, 301);
    feed();
    const bool switched_on = tap(7).on;
    Report(switched_off && switched_on, "Linux window: a double click on tap 8's number switches it off %d and on again %d - X has no double click, the window makes it",
           switched_off, switched_on);

    const float feedback_before = tap(5).feedback;
    button(x11::ButtonPress, x11::Button4, 223 + 120 * 5, 326 + 21 * 3, 0);
    button(x11::ButtonRelease, x11::Button4, 223 + 120 * 5, 326 + 21 * 3, 0);
    frame.Pump(200);
    feed();
    const float feedback_after = tap(5).feedback;
    Report(feedback_after > feedback_before, "Linux window: a notch of the wheel up (button 4) over tap 6's FEEDBACK raises it (%.1f to %.1f)",
           static_cast<double>(feedback_before), static_cast<double>(feedback_after));

    click(223 + 120 * 4, 326);                      // tap 5's TIME: typed where it stands
    key('3');
    key('1');
    key('0');
    key(x11::XK_Return);
    frame.Pump(200);
    feed();
    const float typed = tap(4).time_ms;
    picture("linux_typed.png");
    Report(std::fabs(typed - 310.0f) < 0.01f, "Linux window: 3, 1, 0 and Return typed by X key events into tap 5's TIME: %.1f ms", static_cast<double>(typed));

    // ---- the same by the server's own input (XTEST): the pointer moved, its button and the keys pressed as a user's -
    // with what X does then: the pointer's implicit grab, and the focus the pointer gave becoming the window's own when
    // it takes the keyboard for a value typed (a FocusOut that is no loss) ----
    void* xtest = dlopen("libXtst.so.6", RTLD_NOW | RTLD_LOCAL);
    using FakeMotion = int (*)(x11::Display*, int, int, int, unsigned long);
    using FakeButton = int (*)(x11::Display*, unsigned, x11::Bool, unsigned long);
    using FakeKey = int (*)(x11::Display*, unsigned, x11::Bool, unsigned long);
    const auto fake_motion = xtest != nullptr ? reinterpret_cast<FakeMotion>(dlsym(xtest, "XTestFakeMotionEvent")) : nullptr;
    const auto fake_button = xtest != nullptr ? reinterpret_cast<FakeButton>(dlsym(xtest, "XTestFakeButtonEvent")) : nullptr;
    const auto fake_key = xtest != nullptr ? reinterpret_cast<FakeKey>(dlsym(xtest, "XTestFakeKeyEvent")) : nullptr;
    if (fake_motion != nullptr && fake_button != nullptr && fake_key != nullptr) {
        const int screen = x.X.XDefaultScreen(display);
        const auto move = [&](int px, int py) {                 // the host's window is at the screen's corner
            fake_motion(display, screen, px, py, 0);
            x.X.XFlush(display);
            frame.Pump(30);
        };
        const auto press = [&](bool down) {
            fake_button(display, 1, down ? 1 : 0, 0);
            x.X.XFlush(display);
            frame.Pump(30);
        };
        const auto stroke = [&](x11::KeySym symbol) {
            const unsigned code = x.XKeysymToKeycode(display, symbol);
            fake_key(display, code, 1, 0);
            fake_key(display, code, 0, 0);
            x.X.XFlush(display);
            frame.Pump(40);
        };
        move(223 + 120 * 3, 326);                               // tap 4's TIME
        press(true);
        press(false);
        frame.Pump(450);
        // as REAPER does: the host's window takes the focus and gives it back before the plug-in reads its events -
        // both done by the server (XSync) before the plug-in looks: a flush alone may let it see the focus away between
        // the two, which is a real loss (once in some twenty runs on CI)
        x.X.XSetInputFocus(display, parent, x11::RevertToParent, x11::CurrentTime);
        x.X.XSetInputFocus(display, child(), x11::RevertToParent, x11::CurrentTime);
        x.X.XSync(display, 0);
        frame.Pump(100);
        stroke('2');
        stroke('0');
        stroke('5');
        stroke(x11::XK_Return);
        frame.Pump(200);
        feed();
        const float typed_by_user = tap(3).time_ms;
        const float before_drag = tap(6).feedback;               // tap 7's FEEDBACK dragged up 40 pixels
        move(223 + 120 * 6, 326 + 21 * 3);
        press(true);
        for (int step = 1; step <= 8; ++step) {
            move(223 + 120 * 6, 326 + 21 * 3 - step * 5);
        }
        press(false);
        frame.Pump(200);
        feed();
        const float after_drag = tap(6).feedback;
        move(1100, 690);
        Report(std::fabs(typed_by_user - 205.0f) < 0.01f && after_drag > before_drag,
               "Linux window, by the server's input (XTEST): a click on tap 4's TIME, the focus taken by the host and given back, 2, 0, 5 and Return: %.1f ms; tap 7's FEEDBACK dragged up: %.1f to %.1f",
               static_cast<double>(typed_by_user), static_cast<double>(before_drag), static_cast<double>(after_drag));
    } else {
        Report(false, "Linux window, by the server's input: XTEST (libXtst.so.6) to press and type with");
    }

    // ---- a host's scale (a screen of 144 dpi): the window asks for the room, takes it and draws at that size ----
    bool scaled = false, unscaled = false;
    int scaled_width = 0, scaled_height = 0;
    double scaled_drawn = 0;
    if (view != nullptr) {
        void* scale_face = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
            const int asked_before = frame.asked;
            const XPicture before = picture(nullptr);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.5f);
            frame.Pump(300);
            size_of(child(), scaled_width, scaled_height);
            const XPicture big = picture("linux_scaled.png");
            scaled_drawn = drawn(big) ? 1 : 0;
            scaled = scaled_width == 1680 && scaled_height == 1050 && frame.asked > asked_before && frame.width == 1680 && scaled_drawn > 0;
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            frame.Pump(300);
            int width = 0, height = 0;
            unscaled = size_of(child(), width, height) && width == 1120 && height == 700 && differ(picture(nullptr), before) < 0.02;
            dpi->lpVtbl->release(dpi);
        }
    }
    Report(scaled && unscaled, "Linux window: the host's scale 1.5 - the host asked for %d x %d, the window took it and drew it %d; back at 1.0 as before %d",
           scaled_width, scaled_height, scaled, unscaled);

    // ---- closed as a host closes it: the run loop let go of, the window gone ----
    bool closed = false;
    if (view != nullptr) {
        closed = view->lpVtbl->removed(view) == Steinberg_kResultOk;
        frame.Pump(50);
        closed = closed && frame.watches.empty() && frame.ticks.empty() && child() == 0;
        view->lpVtbl->setFrame(view, nullptr);
        view->lpVtbl->release(view);
    }
    Report(closed && frame.holds == 1, "Linux window: removed - the window gone, the run loop's watch and timer taken back (%d, %d registered), every hold on the frame let go (%d)",
           frame.watches_ever, frame.ticks_ever, frame.holds);
    x.X.XDestroyWindow(display, parent);
    x.X.XCloseDisplay(display);
    plugin.Stop();
    plugin.Free();
}

/// The window of the checks all systems share (vst3_check_window.h), on Linux: a host's X window, the view embedded in it
/// as X11EmbedWindowID, the host's run loop (LinuxFrame); clicks are X events sent to the view's window.
struct X11Driver : WindowDriver {
    XHost x;
    x11::Display* display = nullptr;
    x11::Window root = 0, parent = 0;
    std::unique_ptr<LinuxFrame> frame;
    int screen_width = 0, screen_height = 0;

    X11Driver() {
        display = x.loaded ? x.X.XOpenDisplay(nullptr) : nullptr;
        if (display == nullptr) {
            return;
        }
        root = x.XRootWindow(display, x.X.XDefaultScreen(display));
        x11::Window found_root = 0;
        int left = 0, top = 0;
        unsigned width = 0, height = 0, border = 0, depth = 0;
        x.XGetGeometry(display, root, &found_root, &left, &top, &width, &height, &border, &depth);
        screen_width = static_cast<int>(width);
        screen_height = static_cast<int>(height);
        parent = x.X.XCreateSimpleWindow(display, root, 0, 0, 1120, 700, 0, 0, 0x202020);
        x.X.XMapWindow(display, parent);
        x.X.XSync(display, 0);
        frame.reset(new LinuxFrame(x, display, parent));
    }
    ~X11Driver() override {
        if (display != nullptr) {
            frame.reset();
            x.X.XDestroyWindow(display, parent);
            x.X.XCloseDisplay(display);
        }
    }
    const char* System() const override { return "Linux"; }
    bool Ready() const override { return display != nullptr && x.loaded; }

    /// The plug-in's window: the one child of the host's.
    x11::Window Child() {
        x11::Window found_root = 0, found_parent = 0, *children = nullptr;
        unsigned count = 0;
        x11::Window found = 0;
        if (x.XQueryTree(display, parent, &found_root, &found_parent, &children, &count) != 0) {
            found = count == 1 ? children[0] : 0;
            if (children != nullptr) x.XFree(children);
        }
        return found;
    }
    bool Open(Steinberg_IPlugView* view) override {
        view->lpVtbl->setFrame(view, frame->AsFrame());
        void* scale_face = nullptr;
        if (view->lpVtbl->queryInterface(view, Steinberg_IPlugViewContentScaleSupport_iid, &scale_face) == Steinberg_kResultOk) {
            auto* dpi = static_cast<Steinberg_IPlugViewContentScaleSupport*>(scale_face);
            dpi->lpVtbl->setContentScaleFactor(dpi, 1.0f);
            dpi->lpVtbl->release(dpi);
        }
        Steinberg_ViewRect size = {};
        view->lpVtbl->getSize(view, &size);
        x.X.XResizeWindow(display, parent, static_cast<unsigned>(size.right - size.left), static_cast<unsigned>(size.bottom - size.top));
        x.X.XSync(display, 0);
        const bool attached =
            view->lpVtbl->attached(view, reinterpret_cast<void*>(static_cast<std::uintptr_t>(parent)), "X11EmbedWindowID") == Steinberg_kResultOk;
        frame->Pump(300);
        return attached && Child() != 0;
    }
    bool Close(Steinberg_IPlugView* view) override {
        const bool removed = view->lpVtbl->removed(view) == Steinberg_kResultOk;
        frame->Pump(50);
        const bool gone = Child() == 0 && frame->watches.empty() && frame->ticks.empty();
        view->lpVtbl->setFrame(view, nullptr);
        return removed && gone;
    }
    void Button(int type, unsigned which, int px, int py, unsigned state) {
        x11::XEvent event = {};
        event.xbutton.type = type;
        event.xbutton.display = display;
        event.xbutton.window = Child();
        event.xbutton.root = root;
        event.xbutton.x = px;
        event.xbutton.y = py;
        event.xbutton.x_root = px;
        event.xbutton.y_root = py;
        event.xbutton.state = state;
        event.xbutton.button = which;
        event.xbutton.same_screen = 1;
        x.XSendEvent(display, event.xany.window, 0, type == x11::ButtonPress ? x11::ButtonPressMask : x11::ButtonReleaseMask, &event);
        x.X.XFlush(display);
    }
    void Click(int px, int py) override {
        Button(x11::ButtonPress, x11::Button1, px, py, 0);
        Button(x11::ButtonRelease, x11::Button1, px, py, x11::Button1Mask);
        frame->Pump(450);
    }
    void DoubleClick(int px, int py) override {
        for (int time = 0; time < 2; ++time) {
            Button(x11::ButtonPress, x11::Button1, px, py, 0);
            Button(x11::ButtonRelease, x11::Button1, px, py, x11::Button1Mask);
        }
        frame->Pump(450);
    }
    void Pump(int milliseconds) override { frame->Pump(milliseconds); }
    bool ViewSize(int& width, int& height) override {
        const x11::Window window = Child();
        x11::Window found_root = 0;
        int left = 0, top = 0;
        unsigned w = 0, h = 0, border = 0, depth = 0;
        const bool known = window != 0 && x.XGetGeometry(display, window, &found_root, &left, &top, &w, &h, &border, &depth) != 0;
        width = known ? static_cast<int>(w) : 0;
        height = known ? static_cast<int>(h) : 0;
        return known;
    }
    /// Read back from the server - only when the whole window is on the screen: X refuses the rest (BadMatch).
    Shot Picture() override {
        Shot shot;
        const x11::Window window = Child();
        int width = 0, height = 0;
        if (!ViewSize(width, height) || width > screen_width || height > screen_height) {
            return shot;
        }
        x11::XImage* image = x.XGetImage(display, window, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height), ~0ul, x11::ZPixmap);
        if (image == nullptr) {
            return shot;
        }
        shot.width = width;
        shot.height = height;
        shot.rgb.resize(static_cast<std::size_t>(width) * height * 3);
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* row = reinterpret_cast<const std::uint8_t*>(image->data) + static_cast<std::size_t>(y) * image->bytes_per_line;
            for (int column = 0; column < width; ++column) {
                std::uint8_t* to = shot.rgb.data() + (static_cast<std::size_t>(y) * width + column) * 3;
                to[0] = row[column * 4 + 2];
                to[1] = row[column * 4 + 1];
                to[2] = row[column * 4 + 0];
            }
        }
        image->f.destroy_image(image);
        return shot;
    }
    int TopWindows() override {
        x11::Window found_root = 0, found_parent = 0, *children = nullptr;
        unsigned count = 0;
        if (x.XQueryTree(display, root, &found_root, &found_parent, &children, &count) == 0) {
            return -1;
        }
        if (children != nullptr) x.XFree(children);
        return static_cast<int>(count);
    }
    int FrameHolds() const override { return static_cast<int>(frame->holds); }
};

std::unique_ptr<WindowDriver> MakeWindowDriver() { return std::unique_ptr<WindowDriver>(new X11Driver()); }
