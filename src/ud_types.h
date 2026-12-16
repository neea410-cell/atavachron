// MultiTap Delay - a patch as the Yamaha UD-Stomp describes it.
//
// Every value is kept in the units of the original's display (FEEDBACK 0..10, TAP in percent, PAN L10..R10
// and so on), so that the factory patch list can be loaded as printed. What a unit means in hertz, milliseconds
// or gain is decided in one place, ud_scales.h.
#pragma once

#include <cstdint>

namespace ud {

constexpr int kBands = 8;

enum class Wave : std::uint8_t { Sine, Triangle, SawUp, SawDown };

/// CONNECT: where a band takes its input from. 0 is the pedal's input ("in"), 1..8 the output of that band.
constexpr std::uint8_t kConnectIn = 0;

/// One Effect Band. For a band inside a group only the head's time, filters, feedback, connect and input
/// switch count; tap, modulation, phase, pan and level are each band's own.
struct BandParams {
    bool on;                  ///< the band sounds (the manual's SW2)
    bool input_on;            ///< the delay circuit accepts input (SW1); off: what is in it keeps repeating
    std::uint8_t connect;     ///< kConnectIn, or 1..8
    bool phase_reverse;       ///< PHASE: nor / rEu
    std::uint8_t group_first; ///< GROUP "a->b": 1..8; a == b when the band is on its own
    std::uint8_t group_last;
    std::uint8_t sync;        ///< SYNC: 0 = off, 1..8 = the band whose modulation this one follows
    Wave wave;
    float time_ms;            ///< DELAY TIME: 0.02..696 for one band, up to 5890 for a group of eight
    float low_cut;            ///< LCF: 0 = off, 0.1..10 (10 = 1 kHz)
    float high_cut;           ///< HCF: 0 = off, 0.1..10 (10 = 1 kHz)
    float feedback;           ///< 0..10 (10 = repeats for ever)
    float tap;                ///< 0..100 % of the delay time: where the sound is taken out of the loop
    float speed;              ///< 0..10; for a synced band: its phase, 0..10 = 0..360 degrees
    float depth;              ///< 0..10
    float pan;                ///< -10 (L10) .. 0 (C) .. +10 (r10)
    float level;              ///< 0..10 (10 = as loud as the direct sound)
};

/// A band that is switched off, on its own. `number` is 1..8.
constexpr BandParams BandOff(int number) {
    return BandParams{
        false, true, kConnectIn, false, static_cast<std::uint8_t>(number), static_cast<std::uint8_t>(number), 0, Wave::Sine,
        0.02f, 0.0f, 0.0f, 0.0f, 100.0f, 0.0f, 0.0f, 0.0f, 10.0f,
    };
}

/// A band that is switched off inside GROUP first->last: the loop-sampling patches 9.31-9.33 are made of these
/// (their bands are switched on by the loop sampler itself).
constexpr BandParams BandOff(int number, int group_first, int group_last) {
    BandParams band = BandOff(number);
    band.group_first = static_cast<std::uint8_t>(group_first);
    band.group_last = static_cast<std::uint8_t>(group_last);
    return band;
}

/// The way a patch's dry sound takes in the pedal's Patch mode (DryPath::PerPatch, ud_pedal.h).
enum class DryWay : std::uint8_t {
    Analogue,     ///< the board's own dry path: at once and never converted - and always at full level
    Engine,       ///< through the converters and the engine, at DIRECT LEVEL and DIRECT PAN, as in the original
};

struct Patch {
    BandParams band[kBands];
    float effect_level;       ///< 0..10: what is sent into the bands that listen to the input
    /// 0..10: the dry sound. Through the engine it is the original's; the analogue dry sound is always at full
    /// level, and this is kept by turning the wet sound up (PlanDry in ud_control.h; the modes: pedal_patches.h).
    float direct_level;
    float direct_pan;         ///< -10..+10 through the engine; the analogue dry goes left to left, right to right
    // The pedal's own, not the original's (which has neither):
    DryWay dry_way = DryWay::Engine;  ///< in the Patch mode; the factory list gives each patch its own (pedal_patches.h)
    float level_db = 0.0f;            ///< LEVEL, -20..+6 dB: the pedal's output while the effect is on (LevelGain)
};

/// The manual's patch 9.11: nothing switched on.
constexpr Patch BlankPatch() {
    return Patch{
        {BandOff(1), BandOff(2), BandOff(3), BandOff(4), BandOff(5), BandOff(6), BandOff(7), BandOff(8)},
        10.0f, 10.0f, 0.0f,
    };
}

/// GROUP: the last band (0..7) of the group that the band `head` (0..7) heads. A band heads a group when its
/// GROUP starts at itself and reaches further; otherwise it is on its own and the answer is `head`.
constexpr int GroupEnd(const Patch& patch, int head) {
    const BandParams& params = patch.band[head];
    if (static_cast<int>(params.group_first) == head + 1 && static_cast<int>(params.group_last) > head + 1) {
        return (params.group_last > kBands ? kBands : static_cast<int>(params.group_last)) - 1;
    }
    return head;
}

/// The band (0..7) that heads the group `band` belongs to. Time, filters, feedback, CONNECT and the input
/// switch of a group are its head's; tap tempo and loop sampling work on heads only (manual, p. 22).
constexpr int GroupHead(const Patch& patch, int band) {
    int head = 0;
    while (head < kBands) {
        const int last = GroupEnd(patch, head);
        if (band <= last) {
            return head;
        }
        head = last + 1;
    }
    return band;
}

struct PatchName {
    std::uint16_t number;     ///< 11 = "0.1.1": group 0, bank 1, patch 1
    const char* name;
};

}  // namespace ud
