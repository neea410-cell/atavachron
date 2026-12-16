// Where the taps' circles go on an arrival map (pan across, time up), when some of them would cover each other.
//
// The map must not lie about pan or time. So circles stay on their true points, with two exceptions:
//   - Two circles closer than a small overlap move apart along the line that joins their true points, symmetric
//     about its middle, until they share only a small sector (kShare): the same pan stacks them vertically, the same
//     time sets them side by side, a little of both sets them diagonally - always the way the taps really differ.
//   - Circles on the same point (within `eps`) cannot show a direction: they form a stack, one circle on the true
//     point whose size grows with the number of taps in it (StackRadius).
// A dragged circle (`fixed`) never moves; whatever it touches gives way to it.
// Hovered, a group of touching circles opens for a moment (Bloom): each tap a circle of its own, a dotted line back
// to its true point - so that the one wanted can be picked.
//
// Plain C++ without the plug-in: vst3_check.cpp tests the geometry directly.
#pragma once

#include <cmath>

namespace graph {

constexpr int kMaxNodes = 8;
// The distance between the centres of two touching circles as a share of their diameters: what overlaps is a small
// sector, so they read as one group and each number stays visible.
constexpr double kShare = 0.77;

/// A stack of `count` taps on one point: one circle, larger for three and more so that all numbers fit.
inline double StackRadius(double radius, int count) { return count > 2 ? radius * (1.0 + 0.28 * (count - 2)) : radius; }

/// The layout for `count` circles of `radius` (device pixels). `x`/`y` hold the true points and receive the drawn
/// ones; `use[i]` false leaves a circle out (the tray of taps that are off). `stack[i]` receives the lowest tap of
/// the stack the tap is in, or -1; `size[i]` the number of taps in that stack (for its lowest tap), else 1.
inline void Spread(int count, double* x, double* y, const bool* use, int fixed, double radius, double eps, int* stack, int* size) {
    if (count > kMaxNodes) {
        count = kMaxNodes;
    }
    // Stacks: taps on one point, joined to the lowest tap already on it.
    for (int i = 0; i < count; ++i) {
        stack[i] = -1;
        size[i] = 1;
    }
    for (int i = 0; i < count; ++i) {
        if (!use[i]) {
            continue;
        }
        for (int j = 0; j < i; ++j) {
            if (use[j] && std::hypot(x[i] - x[j], y[i] - y[j]) <= eps) {
                const int root = stack[j] >= 0 ? stack[j] : j;
                stack[j] = root;
                stack[i] = root;
                break;
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        if (stack[i] >= 0 && stack[i] != i) {
            ++size[stack[i]];
        }
    }
    // One unit per stack or single tap: its true point, radius and whether it holds the dragged tap.
    int unit_of[kMaxNodes] = {};
    double tx[kMaxNodes] = {}, ty[kMaxNodes] = {}, px[kMaxNodes] = {}, py[kMaxNodes] = {}, r[kMaxNodes] = {};
    bool held[kMaxNodes] = {};
    int units = 0;
    for (int i = 0; i < count; ++i) {
        if (!use[i]) {
            unit_of[i] = -1;
            continue;
        }
        if (stack[i] >= 0 && stack[i] != i) {
            unit_of[i] = unit_of[stack[i]];
            held[unit_of[i]] = held[unit_of[i]] || i == fixed;
            continue;
        }
        tx[units] = px[units] = x[i];
        ty[units] = py[units] = y[i];
        r[units] = StackRadius(radius, stack[i] == i ? size[i] : 1);
        held[units] = i == fixed;
        unit_of[i] = units++;
    }
    // Pairs closer than they may be move apart along their true direction until they only touch.
    for (int round = 0; round < 32; ++round) {
        bool moved = false;
        for (int a = 0; a < units; ++a) {
            for (int b = a + 1; b < units; ++b) {
                const double need = (r[a] + r[b]) * kShare;
                const double d = std::hypot(px[b] - px[a], py[b] - py[a]);
                if (d >= need - 1e-6 || (held[a] && held[b])) {
                    continue;
                }
                double ux = tx[b] - tx[a], uy = ty[b] - ty[a];
                const double length = std::hypot(ux, uy);
                if (length > 1e-9) {
                    ux /= length;
                    uy /= length;
                } else {
                    ux = 0.0;
                    uy = -1.0;
                }
                // The separation along the true direction that is still missing.
                const double along = (px[b] - px[a]) * ux + (py[b] - py[a]) * uy;
                const double deficit = need - (along > 0.0 ? along : 0.0);
                if (deficit <= 1e-6) {
                    continue;
                }
                const double share_a = held[a] ? 0.0 : held[b] ? 1.0 : 0.5;
                px[a] -= ux * deficit * share_a;
                py[a] -= uy * deficit * share_a;
                px[b] += ux * deficit * (1.0 - share_a);
                py[b] += uy * deficit * (1.0 - share_a);
                moved = true;
            }
        }
        if (!moved) {
            break;
        }
    }
    for (int i = 0; i < count; ++i) {
        if (unit_of[i] >= 0) {
            x[i] = px[unit_of[i]];
            y[i] = py[unit_of[i]];
        }
    }
}

/// A hovered group opens - the map's taps whose circles touch, `member[i]`: every tap gets a circle of its own with
/// `gap` between neighbours, for as long as the mouse stays over it. Taps on one point fan out round it in their order:
/// up to four on an arc above it (below it where the arc would leave the map at `top`), more on a ring. The others
/// move further apart along the way they really differ, as in Spread, the fans along theirs. `x`/`y` hold the drawn
/// points and receive the open ones; `tx`/`ty` are the true points. Only members move.
inline void Bloom(int count, double* x, double* y, const double* tx, const double* ty, const bool* member, double radius, double gap,
                  double eps, double top) {
    if (count > kMaxNodes) {
        count = kMaxNodes;
    }
    constexpr double kPi = 3.14159265358979323846;
    const double need = 2.0 * radius + gap;
    double px[kMaxNodes] = {}, py[kMaxNodes] = {};
    bool done[kMaxNodes] = {};
    for (int i = 0; i < count; ++i) {
        px[i] = member[i] ? tx[i] : x[i];
        py[i] = member[i] ? ty[i] : y[i];
    }
    // Taps on one point: a fan round it.
    for (int i = 0; i < count; ++i) {
        if (!member[i] || done[i]) {
            continue;
        }
        int fan[kMaxNodes] = {}, n = 0;
        for (int j = i; j < count; ++j) {
            if (member[j] && !done[j] && std::hypot(tx[j] - tx[i], ty[j] - ty[i]) <= eps) {
                fan[n++] = j;
            }
        }
        if (n < 2) {
            continue;
        }
        const bool ring = n > 4;
        const double spacing = ring ? 2.0 * kPi / n : kPi / 3.0;
        const double distance = need / (2.0 * std::sin(spacing / 2.0));
        const bool up = ring || ty[i] - distance - radius >= top;
        for (int k = 0; k < n; ++k) {
            const double angle = ring ? kPi / 2.0 - spacing * k : kPi / 2.0 + spacing * ((n - 1) / 2.0 - k);
            px[fan[k]] = tx[i] + distance * std::cos(angle);
            py[fan[k]] = ty[i] - (up ? 1.0 : -1.0) * distance * std::sin(angle);
            done[fan[k]] = true;
        }
    }
    // Then apart along the way they differ until each has its gap.
    for (int round = 0; round < 48; ++round) {
        bool moved = false;
        for (int a = 0; a < count; ++a) {
            for (int b = a + 1; b < count; ++b) {
                if (!member[a] || !member[b] || std::hypot(px[b] - px[a], py[b] - py[a]) >= need - 1e-6) {
                    continue;
                }
                double ux = tx[b] - tx[a], uy = ty[b] - ty[a];
                if (std::hypot(ux, uy) <= eps) {        // one fan: along the fan
                    ux = px[b] - px[a];
                    uy = py[b] - py[a];
                }
                const double length = std::hypot(ux, uy);
                if (length > 1e-9) {
                    ux /= length;
                    uy /= length;
                } else {
                    ux = 0.0;
                    uy = -1.0;
                }
                const double along = (px[b] - px[a]) * ux + (py[b] - py[a]) * uy;
                const double deficit = need - (along > 0.0 ? along : 0.0);
                if (deficit <= 1e-6) {
                    continue;
                }
                px[a] -= ux * deficit / 2.0;
                py[a] -= uy * deficit / 2.0;
                px[b] += ux * deficit / 2.0;
                py[b] += uy * deficit / 2.0;
                moved = true;
            }
        }
        if (!moved) {
            break;
        }
    }
    for (int i = 0; i < count; ++i) {
        if (member[i]) {
            x[i] = px[i];
            y[i] = py[i];
        }
    }
}

}  // namespace graph
