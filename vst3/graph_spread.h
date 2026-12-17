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
// A link between circles that touch would lie under them - one from a tap into another of its own stack has no length at
// all. Such a link loops out through free space and back (LoopPath).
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

/// A cubic Bezier from (x0, y0) to (x3, y3).
struct Cubic {
    double x0, y0, x1, y1, x2, y2, x3, y3;
    void At(double t, double& x, double& y) const {
        const double mt = 1.0 - t;
        x = mt * mt * mt * x0 + 3.0 * mt * mt * t * x1 + 3.0 * mt * t * t * x2 + t * t * t * x3;
        y = mt * mt * mt * y0 + 3.0 * mt * mt * t * y1 + 3.0 * mt * t * t * y2 + t * t * t * y3;
    }
};

/// Whether a straight link from the circle at (sx, sy) of radius `rs` to the one at (tx, ty) of radius `rt` shows less
/// than `least` between their edges: the circles touch, or nearly - or they are one stack.
inline bool HiddenLink(double sx, double sy, double rs, double tx, double ty, double rt, double least) {
    return std::hypot(tx - sx, ty - sy) - rs - rt < least;
}

/// Where a loop may go: the part of the map it must stay in (the names of pan and time lie outside), and the ways the
/// other lines leave the place it starts from (unit vectors, any length given) - a loop does not lie along them.
struct LoopRoom {
    static constexpr int kMostBusy = 24;
    double left = -1e9, right = 1e9, top = -1e9, bottom = 1e9;
    int busy = 0;
    double bx[kMostBusy] = {}, by[kMostBusy] = {};
    void Busy(double dx, double dy) {
        const double length = std::hypot(dx, dy);
        if (length > 1e-9 && busy < kMostBusy) {
            bx[busy] = dx / length;
            by[busy] = dy / length;
            ++busy;
        }
    }
};

/// Such a link as a loop: out of the source circle, round through free space and into the target, its middle `clearance`
/// beyond the edge of the larger circle. It goes the first way that stays in `room` and keeps 60 degrees from the other
/// lines there:
///   - out of a stack (a tap fed by another on its own point) up first - the way it really differs: later, by less than a
///     pixel -, then up and to the left (the circle behind a stack peeks out up and to the right), up and to the right,
///     to the side towards the middle of the map, the other side, down towards the middle, down away from it, down.
///     Round, so that it leaves and enters the circle well apart.
///   - between two circles apart it bows off the line that joins them: up where they stand side by side, towards the
///     middle where one stands above the other - or the other way.
/// Where no way is free it takes the one in the room farthest from the nearest line; where none stays in the room (the
/// circles themselves stand past its edge), the one farthest from the nearest line. `fan` turns it then (radians), so
/// that loops from one source part. It runs at its middle from the source's side to the target's - out of a stack going
/// up, left to right.
inline Cubic LoopPath(double sx, double sy, double rs, double tx, double ty, double rt, double clearance, double fan, const LoopRoom& room) {
    const double dx = tx - sx, dy = ty - sy, length = std::hypot(dx, dy);
    const double reach = (rs > rt ? rs : rt) + clearance;     // from the middle between the centres to the loop's middle
    const double cx = (sx + tx) / 2.0, cy = (sy + ty) / 2.0;
    const double middle = (room.left + room.right) / 2.0;
    const bool stack = length <= 1.0;
    const double width = stack ? 1.2 : 0.62;                  // control points apart, a share of how far out they stand
    const double out = reach / 0.75;                          // a cubic's middle lies 3/4 of the way to its control points
    const double side = out * width;
    const auto path = [&](double nx, double ny, double turn) {
        // the way it runs at its middle: from source to target, or for a stack a quarter turn on from the way out
        double mx = stack ? -ny : dx / length, my = stack ? nx : dy / length;
        const double c = std::cos(turn), s = std::sin(turn);
        const double fx = nx * c - ny * s, fy = nx * s + ny * c;
        const double gx = mx * c - my * s, gy = mx * s + my * c;
        return Cubic{sx, sy, sx + out * fx - side * gx, sy + out * fy - side * gy, tx + out * fx + side * gx, ty + out * fy + side * gy, tx, ty};
    };
    const auto inside = [&](const Cubic& loop) {
        for (int k = 1; k < 16; ++k) {
            double x = 0.0, y = 0.0;
            loop.At(k / 16.0, x, y);
            if (x < room.left || x > room.right || y < room.top || y > room.bottom) {
                return false;
            }
        }
        return true;
    };
    // How close the nearest line comes: the cosine of the angle to it (-1 with none).
    const auto nearest = [&](double nx, double ny) {
        double most = -1.0;
        for (int i = 0; i < room.busy; ++i) {
            const double along = nx * room.bx[i] + ny * room.by[i];
            most = along > most ? along : most;
        }
        return most;
    };
    double ways[8][2] = {};
    int count = 0;
    const double towards = middle >= cx ? 1.0 : -1.0;
    if (stack) {
        constexpr double k = 0.70710678118654752;
        const double list[8][2] = {{0.0, -1.0}, {-k, -k}, {k, -k}, {towards, 0.0}, {-towards, 0.0}, {towards * k, k}, {-towards * k, k}, {0.0, 1.0}};
        for (const auto& way : list) {
            ways[count][0] = way[0];
            ways[count][1] = way[1];
            ++count;
        }
    } else {
        double nx = dy / length, ny = -dx / length;
        const bool flip = std::fabs(dx) >= std::fabs(dy) ? ny > 0.0 : nx * (middle - cx) < 0.0;
        if (flip) {
            nx = -nx;
            ny = -ny;
        }
        ways[0][0] = nx;
        ways[0][1] = ny;
        ways[1][0] = -nx;
        ways[1][1] = -ny;
        count = 2;
    }
    int chosen = -1, roomy = -1, any = 0;
    double roomy_nearest = 2.0, any_nearest = 2.0;
    for (int i = 0; i < count && chosen < 0; ++i) {
        const double close = nearest(ways[i][0], ways[i][1]);
        if (close < any_nearest) {
            any = i;
            any_nearest = close;
        }
        if (inside(path(ways[i][0], ways[i][1], 0.0))) {
            if (close <= 0.5) {                               // 60 degrees or more from every line
                chosen = i;
            } else if (close < roomy_nearest) {
                roomy = i;
                roomy_nearest = close;
            }
        }
    }
    const int way = chosen >= 0 ? chosen : roomy >= 0 ? roomy : any;
    return path(ways[way][0], ways[way][1], fan);
}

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
