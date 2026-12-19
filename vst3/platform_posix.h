// What the plug-in's code takes from Windows besides Windows itself: the plain types and numbers its layout and text
// code is written in (RECT, POINT, the DrawText alignment flags, the wheel's notch), with Windows' own layout and
// values, for the systems that are not Windows. Nothing here calls anything.
#pragma once

#include <cstdint>

using LONG = std::int32_t;          // 32 bits as on Windows, where long is 32 bits wide
using UINT = unsigned int;
using DWORD = std::uint32_t;
using BOOL = int;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

struct RECT {
    LONG left, top, right, bottom;
};

struct POINT {
    LONG x, y;
};

struct SIZE {
    LONG cx, cy;
};

// The two rectangle functions of user32 the layout code uses, as Windows defines them
inline BOOL InflateRect(RECT* r, int dx, int dy) {
    if (r == nullptr) {
        return FALSE;
    }
    r->left -= dx;
    r->top -= dy;
    r->right += dx;
    r->bottom += dy;
    return TRUE;
}
inline BOOL IsRectEmpty(const RECT* r) { return r == nullptr || r->right <= r->left || r->bottom <= r->top; }

constexpr int MAX_PATH = 260;
constexpr int WHEEL_DELTA = 120;    // one notch of a mouse wheel

// DrawText's alignment flags, as the canvas takes them
constexpr UINT DT_TOP = 0x0000;
constexpr UINT DT_LEFT = 0x0000;
constexpr UINT DT_CENTER = 0x0001;
constexpr UINT DT_RIGHT = 0x0002;
constexpr UINT DT_VCENTER = 0x0004;
constexpr UINT DT_BOTTOM = 0x0008;
constexpr UINT DT_WORDBREAK = 0x0010;
constexpr UINT DT_SINGLELINE = 0x0020;
constexpr UINT DT_NOPREFIX = 0x0800;
constexpr UINT DT_END_ELLIPSIS = 0x8000;
