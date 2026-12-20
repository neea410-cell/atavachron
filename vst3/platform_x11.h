// The window on Linux takes two libraries every desktop has: Xlib (libX11.so.6) for the window and its events, Cairo
// (libcairo.so.2) for drawing. Neither is linked: both are opened when the first window opens, and only the functions
// the plug-in calls are declared here - with Xlib's and Cairo's own layouts of what it reads (events, images, extents),
// which are part of their stable interfaces. Without them a host can still use the plug-in; only its window is missing.
#pragma once

#include <dlfcn.h>

#include <cstdint>

namespace x11 {

struct Display;
using XID = unsigned long;
using Window = XID;
using Drawable = XID;
using Font = XID;
using CursorId = XID;
using Atom = unsigned long;
using Time = unsigned long;
using KeySym = XID;
using Bool = int;
using Status = int;
struct GCStruct;
using GC = GCStruct*;

struct Visual {
    void* ext_data;
    XID visualid;
    int c_class;
    unsigned long red_mask, green_mask, blue_mask;
    int bits_per_rgb;
    int map_entries;
};

struct XImage;
struct ImageFunctions {
    XImage* (*create_image)(Display*, Visual*, unsigned int, int, int, char*, unsigned int, unsigned int, int, int);
    int (*destroy_image)(XImage*);
    unsigned long (*get_pixel)(XImage*, int, int);
    int (*put_pixel)(XImage*, int, int, unsigned long);
    XImage* (*sub_image)(XImage*, int, int, unsigned int, unsigned int);
    int (*add_pixel)(XImage*, long);
};
struct XImage {
    int width, height;
    int xoffset;
    int format;
    char* data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask;
    char* obdata;
    ImageFunctions f;
};

struct XAnyEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window window;
};
struct XKeyEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window window, root, subwindow;
    Time time;
    int x, y, x_root, y_root;
    unsigned int state;
    unsigned int keycode;
    Bool same_screen;
};
struct XButtonEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window window, root, subwindow;
    Time time;
    int x, y, x_root, y_root;
    unsigned int state;
    unsigned int button;
    Bool same_screen;
};
struct XMotionEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window window, root, subwindow;
    Time time;
    int x, y, x_root, y_root;
    unsigned int state;
    char is_hint;
    Bool same_screen;
};
struct XCrossingEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window window, root, subwindow;
    Time time;
    int x, y, x_root, y_root;
    int mode;
    int detail;
    Bool same_screen;
    Bool focus;
    unsigned int state;
};
struct XFocusChangeEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window window;
    int mode;
    int detail;
};
struct XExposeEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window window;
    int x, y, width, height;
    int count;
};
struct XConfigureEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window event, window;
    int x, y, width, height;
    int border_width;
    Window above;
    Bool override_redirect;
};
struct XDestroyWindowEvent {
    int type;
    unsigned long serial;
    Bool send_event;
    Display* display;
    Window event, window;
};
union XEvent {
    int type;
    XAnyEvent xany;
    XKeyEvent xkey;
    XButtonEvent xbutton;
    XMotionEvent xmotion;
    XCrossingEvent xcrossing;
    XFocusChangeEvent xfocus;
    XExposeEvent xexpose;
    XConfigureEvent xconfigure;
    XDestroyWindowEvent xdestroywindow;
    long pad[24];
};
struct XErrorEvent;
using ErrorHandler = int (*)(Display*, XErrorEvent*);

// Event types, masks, buttons and the rest, as X.h numbers them
constexpr int KeyPress = 2, KeyRelease = 3, ButtonPress = 4, ButtonRelease = 5, MotionNotify = 6, EnterNotify = 7, LeaveNotify = 8,
              FocusIn = 9, FocusOut = 10, Expose = 12, DestroyNotify = 17, ConfigureNotify = 22;
constexpr long KeyPressMask = 1L << 0, KeyReleaseMask = 1L << 1, ButtonPressMask = 1L << 2, ButtonReleaseMask = 1L << 3,
               EnterWindowMask = 1L << 4, LeaveWindowMask = 1L << 5, PointerMotionMask = 1L << 6, ExposureMask = 1L << 15,
               StructureNotifyMask = 1L << 17, FocusChangeMask = 1L << 21;
constexpr unsigned ShiftMask = 1u << 0, ControlMask = 1u << 2, Mod1Mask = 1u << 3, Button1Mask = 1u << 8;
constexpr unsigned Button1 = 1, Button3 = 3, Button4 = 4, Button5 = 5;
constexpr int NotifyNormal = 0, NotifyGrab = 1, NotifyUngrab = 2, NotifyPointer = 5;
constexpr int ZPixmap = 2, LSBFirst = 0, RevertToParent = 2, PropModeReplace = 0;
constexpr Time CurrentTime = 0;
// Cursor shapes of the cursor font (cursorfont.h)
constexpr unsigned XC_X_cursor = 0, XC_bottom_right_corner = 14, XC_fleur = 52, XC_hand2 = 60, XC_left_ptr = 68, XC_xterm = 152;
// Key symbols (keysymdef.h)
constexpr KeySym XK_BackSpace = 0xff08, XK_Tab = 0xff09, XK_Return = 0xff0d, XK_Escape = 0xff1b, XK_Home = 0xff50,
                 XK_Left = 0xff51, XK_Up = 0xff52, XK_Right = 0xff53, XK_Down = 0xff54, XK_Page_Up = 0xff55, XK_Page_Down = 0xff56, XK_End = 0xff57,
                 XK_KP_Enter = 0xff8d, XK_Delete = 0xffff, XK_ISO_Left_Tab = 0xfe20;

/// Xlib's functions the window calls, found in libX11.so.6 the first time a window opens.
struct Api {
    Display* (*XOpenDisplay)(const char*) = nullptr;
    int (*XCloseDisplay)(Display*) = nullptr;
    int (*XDefaultScreen)(Display*) = nullptr;
    Visual* (*XDefaultVisual)(Display*, int) = nullptr;
    int (*XDefaultDepth)(Display*, int) = nullptr;
    Window (*XCreateSimpleWindow)(Display*, Window, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long) = nullptr;
    int (*XSelectInput)(Display*, Window, long) = nullptr;
    int (*XMapWindow)(Display*, Window) = nullptr;
    int (*XDestroyWindow)(Display*, Window) = nullptr;
    int (*XResizeWindow)(Display*, Window, unsigned, unsigned) = nullptr;
    int (*XFlush)(Display*) = nullptr;
    int (*XSync)(Display*, Bool) = nullptr;
    int (*XPending)(Display*) = nullptr;
    int (*XNextEvent)(Display*, XEvent*) = nullptr;
    int (*XConnectionNumber)(Display*) = nullptr;
    Status (*XInitImage)(XImage*) = nullptr;
    int (*XPutImage)(Display*, Drawable, GC, XImage*, int, int, int, int, unsigned, unsigned) = nullptr;
    GC (*XCreateGC)(Display*, Drawable, unsigned long, void*) = nullptr;
    int (*XFreeGC)(Display*, GC) = nullptr;
    Bool (*XQueryPointer)(Display*, Window, Window*, Window*, int*, int*, int*, int*, unsigned*) = nullptr;
    int (*XSetInputFocus)(Display*, Window, int, Time) = nullptr;
    int (*XGetInputFocus)(Display*, Window*, int*) = nullptr;
    int (*XLookupString)(XKeyEvent*, char*, int, KeySym*, void*) = nullptr;
    CursorId (*XCreateFontCursor)(Display*, unsigned) = nullptr;
    int (*XDefineCursor)(Display*, Window, CursorId) = nullptr;
    int (*XFreeCursor)(Display*, CursorId) = nullptr;
    Atom (*XInternAtom)(Display*, const char*, Bool) = nullptr;
    int (*XChangeProperty)(Display*, Window, Atom, Atom, int, int, const unsigned char*, int) = nullptr;
    char* (*XResourceManagerString)(Display*) = nullptr;
    ErrorHandler (*XSetErrorHandler)(ErrorHandler) = nullptr;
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
        void* library = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            return api;
        }
        api.loaded = Find(library, "XOpenDisplay", api.XOpenDisplay) && Find(library, "XCloseDisplay", api.XCloseDisplay)
            && Find(library, "XDefaultScreen", api.XDefaultScreen) && Find(library, "XDefaultVisual", api.XDefaultVisual)
            && Find(library, "XDefaultDepth", api.XDefaultDepth) && Find(library, "XCreateSimpleWindow", api.XCreateSimpleWindow)
            && Find(library, "XSelectInput", api.XSelectInput) && Find(library, "XMapWindow", api.XMapWindow)
            && Find(library, "XDestroyWindow", api.XDestroyWindow) && Find(library, "XResizeWindow", api.XResizeWindow)
            && Find(library, "XFlush", api.XFlush) && Find(library, "XSync", api.XSync) && Find(library, "XPending", api.XPending)
            && Find(library, "XNextEvent", api.XNextEvent) && Find(library, "XConnectionNumber", api.XConnectionNumber)
            && Find(library, "XInitImage", api.XInitImage) && Find(library, "XPutImage", api.XPutImage)
            && Find(library, "XCreateGC", api.XCreateGC) && Find(library, "XFreeGC", api.XFreeGC)
            && Find(library, "XQueryPointer", api.XQueryPointer) && Find(library, "XSetInputFocus", api.XSetInputFocus)
            && Find(library, "XGetInputFocus", api.XGetInputFocus) && Find(library, "XLookupString", api.XLookupString)
            && Find(library, "XCreateFontCursor", api.XCreateFontCursor) && Find(library, "XDefineCursor", api.XDefineCursor)
            && Find(library, "XFreeCursor", api.XFreeCursor) && Find(library, "XInternAtom", api.XInternAtom)
            && Find(library, "XChangeProperty", api.XChangeProperty) && Find(library, "XResourceManagerString", api.XResourceManagerString)
            && Find(library, "XSetErrorHandler", api.XSetErrorHandler);
        return api;                                 // the library stays open for the life of the process
    }
};

}  // namespace x11

namespace cairo {

struct Surface;
struct Context;
struct Pattern;
struct ScaledFont;
struct Glyph {
    unsigned long index;
    double x, y;
};
struct TextExtents {
    double x_bearing, y_bearing, width, height, x_advance, y_advance;
};
struct FontExtents {
    double ascent, descent, height, max_x_advance, max_y_advance;
};
constexpr int FormatRgb24 = 1;
constexpr int SlantNormal = 0, WeightNormal = 0, WeightBold = 1;
constexpr int LineCapButt = 0, LineJoinMiter = 0;
constexpr int AntialiasDefault = 0, AntialiasNone = 1;
constexpr int StatusSuccess = 0;

/// Cairo's functions the canvas calls, found in libcairo.so.2 the first time a window opens.
struct Api {
    Surface* (*image_surface_create)(int, int, int) = nullptr;
    unsigned char* (*image_surface_get_data)(Surface*) = nullptr;
    int (*image_surface_get_stride)(Surface*) = nullptr;
    void (*surface_flush)(Surface*) = nullptr;
    void (*surface_destroy)(Surface*) = nullptr;
    int (*surface_status)(Surface*) = nullptr;
    Context* (*create)(Surface*) = nullptr;
    void (*destroy)(Context*) = nullptr;
    int (*status)(Context*) = nullptr;
    void (*save)(Context*) = nullptr;
    void (*restore)(Context*) = nullptr;
    void (*identity_matrix)(Context*) = nullptr;
    void (*translate)(Context*, double, double) = nullptr;
    void (*scale)(Context*, double, double) = nullptr;
    void (*set_source_rgba)(Context*, double, double, double, double) = nullptr;
    void (*set_source)(Context*, Pattern*) = nullptr;
    void (*set_antialias)(Context*, int) = nullptr;
    void (*paint)(Context*) = nullptr;
    void (*rectangle)(Context*, double, double, double, double) = nullptr;
    void (*fill)(Context*) = nullptr;
    void (*stroke)(Context*) = nullptr;
    void (*clip)(Context*) = nullptr;
    void (*new_path)(Context*) = nullptr;
    void (*new_sub_path)(Context*) = nullptr;
    void (*close_path)(Context*) = nullptr;
    void (*move_to)(Context*, double, double) = nullptr;
    void (*line_to)(Context*, double, double) = nullptr;
    void (*curve_to)(Context*, double, double, double, double, double, double) = nullptr;
    void (*arc)(Context*, double, double, double, double, double) = nullptr;
    void (*set_line_width)(Context*, double) = nullptr;
    void (*set_line_cap)(Context*, int) = nullptr;
    void (*set_line_join)(Context*, int) = nullptr;
    void (*set_dash)(Context*, const double*, int, double) = nullptr;
    Pattern* (*pattern_create_linear)(double, double, double, double) = nullptr;
    Pattern* (*pattern_create_radial)(double, double, double, double, double, double) = nullptr;
    void (*pattern_add_color_stop_rgba)(Pattern*, double, double, double, double, double) = nullptr;
    void (*pattern_destroy)(Pattern*) = nullptr;
    void (*select_font_face)(Context*, const char*, int, int) = nullptr;
    void (*set_font_size)(Context*, double) = nullptr;
    void (*text_extents)(Context*, const char*, TextExtents*) = nullptr;
    void (*font_extents)(Context*, FontExtents*) = nullptr;
    void (*show_text)(Context*, const char*) = nullptr;
    // To find which font has a character (Cairo 1.8): without them the text is set in its face's font alone.
    ScaledFont* (*get_scaled_font)(Context*) = nullptr;
    int (*scaled_font_text_to_glyphs)(ScaledFont*, double, double, const char*, int, Glyph**, int*, void**, int*, int*) = nullptr;
    void (*glyph_free)(Glyph*) = nullptr;
    bool glyphs = false;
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
        void* library = dlopen("libcairo.so.2", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            return api;
        }
        api.loaded = Find(library, "cairo_image_surface_create", api.image_surface_create)
            && Find(library, "cairo_image_surface_get_data", api.image_surface_get_data)
            && Find(library, "cairo_image_surface_get_stride", api.image_surface_get_stride)
            && Find(library, "cairo_surface_flush", api.surface_flush) && Find(library, "cairo_surface_destroy", api.surface_destroy)
            && Find(library, "cairo_surface_status", api.surface_status) && Find(library, "cairo_create", api.create)
            && Find(library, "cairo_destroy", api.destroy) && Find(library, "cairo_status", api.status)
            && Find(library, "cairo_save", api.save) && Find(library, "cairo_restore", api.restore)
            && Find(library, "cairo_identity_matrix", api.identity_matrix) && Find(library, "cairo_translate", api.translate)
            && Find(library, "cairo_scale", api.scale) && Find(library, "cairo_set_source_rgba", api.set_source_rgba)
            && Find(library, "cairo_set_source", api.set_source) && Find(library, "cairo_set_antialias", api.set_antialias)
            && Find(library, "cairo_paint", api.paint) && Find(library, "cairo_rectangle", api.rectangle)
            && Find(library, "cairo_fill", api.fill) && Find(library, "cairo_stroke", api.stroke) && Find(library, "cairo_clip", api.clip)
            && Find(library, "cairo_new_path", api.new_path) && Find(library, "cairo_new_sub_path", api.new_sub_path)
            && Find(library, "cairo_close_path", api.close_path) && Find(library, "cairo_move_to", api.move_to)
            && Find(library, "cairo_line_to", api.line_to) && Find(library, "cairo_curve_to", api.curve_to)
            && Find(library, "cairo_arc", api.arc) && Find(library, "cairo_set_line_width", api.set_line_width)
            && Find(library, "cairo_set_line_cap", api.set_line_cap) && Find(library, "cairo_set_line_join", api.set_line_join)
            && Find(library, "cairo_set_dash", api.set_dash) && Find(library, "cairo_pattern_create_linear", api.pattern_create_linear)
            && Find(library, "cairo_pattern_create_radial", api.pattern_create_radial)
            && Find(library, "cairo_pattern_add_color_stop_rgba", api.pattern_add_color_stop_rgba)
            && Find(library, "cairo_pattern_destroy", api.pattern_destroy) && Find(library, "cairo_select_font_face", api.select_font_face)
            && Find(library, "cairo_set_font_size", api.set_font_size) && Find(library, "cairo_text_extents", api.text_extents)
            && Find(library, "cairo_font_extents", api.font_extents) && Find(library, "cairo_show_text", api.show_text);
        api.glyphs = Find(library, "cairo_get_scaled_font", api.get_scaled_font)
            && Find(library, "cairo_scaled_font_text_to_glyphs", api.scaled_font_text_to_glyphs)
            && Find(library, "cairo_glyph_free", api.glyph_free);
        return api;
    }
};

}  // namespace cairo
