// MultiTap Delay - the patches the pedal offers: the 90 of Yamaha's list, and the three ways the pedal can play
// their dry sound - its modes (decisions of 2026-12-15; DryPath and Settings::dry in ud_pedal.h).
//
//   Studio   the dry sound analogue - it never meets the converters - and always at full level. A patch that turns
//            its direct sound down is kept in balance by turning the WET sound up instead, by 6 dB at the most
//            (PlanDry, ud_control.h): the patch then sounds louder than the original by what its DIRECT LEVEL takes
//            off, and ten factory patches come out drier than Yamaha wrote them, "Chorus 1" by 10 dB
//            (ComesOutDrier). With the effect off the analogue dry sound passes alone. For recording, where the
//            level of each patch is set at the desk. A patch that the analogue path cannot play at all takes its
//            dry sound through the engine here too (NeedsDigitalDry).
//   Live     the dry sound through the converters and the engine, at the patch's DIRECT LEVEL and DIRECT PAN, as in
//            the original: every patch in its own balance and at its own level. With the effect off the dry sound
//            stays on that way, at full level: no relay moves, nothing is muted, and on and off differ as they do
//            in the original. Everything is some 0.4 to 0.8 ms late (the converters, hardware.h) - like standing a
//            quarter of a metre further from the amplifier. For playing live.
//   Patch    each patch its own way (Patch::dry_way): the analogue one where it plays the patch as written, the
//            engine's for the others. The factory list (below): analogue for the 41 patches with DIRECT LEVEL 10.0
//            that an analogue path can play; the engine's for the 30 that turn the direct sound down (the analogue
//            way would make them louder, ten of them drier), the 9 an analogue path cannot play and the 10 without
//            a dry sound (DIRECT LEVEL 0: on the engine's way the effect goes off and on without the relays' pause).
//
// And each patch has a LEVEL, -20..+6 dB (LevelGain, ud_control.h): what the effect gives out, so that on and off
// and one patch and the next can be made equally loud. With the effect off the pedal passes the input as it came.
// On this board LEVEL works wherever all of the sound comes out of the engine; the analogue dry sound stays at full
// level (the next board turns it too). The factory patches have 0 dB. Changing and keeping LEVEL and the way of a
// patch needs the menu and the patches' memory, which are still to come.
//
// Until 2026-12-15 the ten patches that the Studio way leaves drier stood in the list a second time, with their dry
// sound through the engine ("011d"); the modes take their place. MIDI: bank select (controller 0) 0, 1 or 2 chooses
// the mode, program change 0..89 the patch, in Yamaha's order and the same in every mode.
#pragma once

#include <cstdint>

#include "factory_patches.h"
#include "ud_control.h"
#include "ud_pedal.h"

namespace ud {

/// How many places the list has: one for every factory patch.
inline constexpr int kPedalPatchCount = kFactoryPatchCount;

/// What a tap must keep from the dry sound for the factory list to give a patch the analogue way: a little more
/// than the converters and blocks take (hardware.h) - the patches that come nearer take the engine's way.
inline constexpr float kFactoryLatencyMs = 1.0f;

/// The way the factory list gives a patch in the Patch mode: the analogue one only where it plays the patch as
/// written - all of the dry sound (DIRECT LEVEL 10.0), and an analogue path can play it.
constexpr DryWay FactoryDryWay(const Patch& patch) {
    const bool as_written = patch.direct_level >= 10.0f && !NeedsDigitalDry(patch, kFactoryLatencyMs);
    return as_written ? DryWay::Analogue : DryWay::Engine;
}

struct PedalPatches {
    Patch patch[kPedalPatchCount];
    std::uint16_t number[kPedalPatchCount];         ///< as displayed (912 is "9.1.2")
    std::uint8_t factory[kPedalPatchCount];         ///< the place in the factory tables: for the name
};

constexpr PedalPatches MakePedalPatches() {
    PedalPatches list{};
    for (int index = 0; index < kFactoryPatchCount; ++index) {
        list.patch[index] = kFactoryPatches[index];
        list.patch[index].dry_way = FactoryDryWay(kFactoryPatches[index]);
        list.number[index] = kFactoryPatchNames[index].number;
        list.factory[index] = static_cast<std::uint8_t>(index);
    }
    return list;
}

inline constexpr PedalPatches kPedalPatches = MakePedalPatches();

/// The place in `list` of the patch with this number (11 for "0.1.1"); -1 when there is none.
constexpr int PedalPlace(const PedalPatches& list, int number) {
    for (int place = 0; place < kPedalPatchCount; ++place) {
        if (static_cast<int>(list.number[place]) == number) {
            return place;
        }
    }
    return -1;
}

/// MIDI program change: programs 0..89 are the factory patches in Yamaha's order, in every mode. -1: there is no
/// such program.
constexpr int PlaceOfProgram(const PedalPatches& list, int program) {
    if (program < 0 || program >= kPedalPatchCount) {
        return -1;
    }
    for (int place = 0; place < kPedalPatchCount; ++place) {
        if (static_cast<int>(list.factory[place]) == program) {
            return place;
        }
    }
    return -1;
}

/// The MIDI channel messages the pedal answers, as libDaisy hands them over (main.cpp).
enum class MidiMessage : std::uint8_t { ProgramChange, ControlChange, Other };

/// What a MIDI message asks of the pedal - Request::Kind::None when it asks nothing. `first` and `second` are the
/// message's two data bytes (a program change has one).
///   program change 0..89                 the factory patch in Yamaha's order, in the mode that is chosen
///   controller 0, bank select: 0, 1, 2   the Studio, the Live or the Patch mode - at once, not with the next
///                                        program change
///   controller 32, the bank's low byte   nothing: there is one bank
///   any other controller                 the controller settings (ControlSource::MidiControlChange), 0..127 as 0..1
constexpr Request MidiRequest(const PedalPatches& list, MidiMessage message, int first, int second) {
    Request request;
    if (message == MidiMessage::ProgramChange) {
        const int place = PlaceOfProgram(list, first);
        if (place >= 0) {
            request.kind = Request::Kind::SelectPatch;
            request.number = place;
        }
    } else if (message == MidiMessage::ControlChange) {
        if (first == 0) {
            if (second >= 0 && second < kDryModes) {
                request.kind = Request::Kind::SelectMode;
                request.number = second;
            }
        } else if (first != 32) {
            request.kind = Request::Kind::MidiControl;
            request.number = first;
            request.value = static_cast<float>(second) / 127.0f;
        }
    }
    return request;
}

}  // namespace ud
