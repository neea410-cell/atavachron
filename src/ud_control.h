// MultiTap Delay - the parts the pedal is made of around the delay engine: tap tempo, a footswitch, an encoder,
// the band switch of the original's tap mode, the assignable controllers, DIRECT LEVEL with an analogue dry path,
// the order in which the relays may be switched, and the queue that hands requests to the audio interrupt.
// ud_pedal.h puts them together.
//
// No hardware in here either: time comes in as a count, pins go out as levels. The tests run all of it inside the
// compiler, like the engine.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "ud_engine.h"

namespace ud {

// ---- tap tempo ---------------------------------------------------------------------------------------------------

/// Manual p. 22: "tap on Footswitch 3 in the tempo you want to set the delay time to ... the Delay Time will be
/// rewritten every time the Footswitch is pressed". The time between two taps is the delay time.
/// Time is counted in ticks of the caller's choice: the pedal counts samples, so that a tapped time is as exact
/// as the audio itself.
class TapTempo {
  public:
    /// `shortest`: taps closer together than this are a bouncing switch, not a tempo. `longest`: taps further
    /// apart start a new series (the longest delay there is, 5.9 s, has to fit).
    constexpr void SetLimits(std::uint32_t shortest, std::uint32_t longest) {
        shortest_ = shortest;
        longest_ = longest;
    }

    /// A tap at `now`. Returns the time it sets, in ticks, or 0 when it only starts a series.
    constexpr std::uint32_t Tap(std::uint32_t now) {
        const std::uint32_t since = now - last_;    // right also when the counter runs over
        if (tapped_ && since < shortest_) {
            return 0;
        }
        const bool counts = tapped_ && since <= longest_;
        tapped_ = true;
        last_ = now;
        return counts ? since : 0;
    }

    constexpr void Reset() { tapped_ = false; }

  private:
    bool tapped_ = false;
    std::uint32_t last_ = 0;
    std::uint32_t shortest_ = 40;                   // as milliseconds, until SetLimits says otherwise
    std::uint32_t longest_ = 6000;
};

// ---- a footswitch -------------------------------------------------------------------------------------------------------

/// A momentary switch, read once every audio block. The first change of level counts AT ONCE - a tap and the start
/// of a loop must not wait for a debounce time - and for `lockout` ticks after it further changes are ignored:
/// that is the contact bouncing. (The board filters each switch with 10 k and 100 nF, which takes out spikes.)
class Footswitch {
  public:
    constexpr void Init(std::uint32_t lockout, std::uint32_t hold) {
        lockout_ = lockout;
        hold_ = hold;
    }

    /// `down`: the level now, true when the switch is closed. `elapsed`: ticks since the last call.
    constexpr void Read(bool down, std::uint32_t elapsed) {
        pressed_ = false;
        released_ = false;
        held_ = false;
        quiet_for_ = quiet_for_ > 0xFFFFFFFFu - elapsed ? 0xFFFFFFFFu : quiet_for_ + elapsed;
        if (down != down_ && quiet_for_ >= lockout_) {
            down_ = down;
            quiet_for_ = 0;
            pressed_ = down;
            released_ = !down;
            if (down) {
                down_for_ = 0;
                was_held_ = false;
            }
        } else if (down_) {
            down_for_ = down_for_ > 0xFFFFFFFFu - elapsed ? 0xFFFFFFFFu : down_for_ + elapsed;
            if (!was_held_ && down_for_ >= hold_) {
                was_held_ = true;
                held_ = true;
            }
        }
    }

    constexpr bool Down() const { return down_; }
    constexpr bool Pressed() const { return pressed_; }      ///< went down at this reading
    constexpr bool Released() const { return released_; }    ///< came up at this reading
    constexpr bool Held() const { return held_; }            ///< has been down for the hold time at this reading
    /// Came up at this reading without having been held: a short step.
    constexpr bool Stepped() const { return released_ && !was_held_; }

  private:
    std::uint32_t lockout_ = 0;
    std::uint32_t hold_ = 0xFFFFFFFFu;
    std::uint32_t quiet_for_ = 0xFFFFFFFFu;         // ticks since the last accepted change
    std::uint32_t down_for_ = 0;
    bool down_ = false;
    bool pressed_ = false;
    bool released_ = false;
    bool held_ = false;
    bool was_held_ = false;
};

// ---- a rotary encoder ----------------------------------------------------------------------------------------------------

/// A rotary encoder with detents, read once every audio block. `a` and `b` are true while the contact is closed.
/// Read() returns the click turned at this reading: +1 clockwise, -1 the other way, 0 mostly.
///
/// From one click to the next the two contacts go through their states in a fixed order - one way round, or the
/// other. Every step in that order is counted, forward or back, so a contact that bounces counts up and down and
/// adds up to nothing. A click is reported when the count is most of a click ahead, and a whole click is then
/// taken off it: what is left over stays, the next click is as long as this one, and a knob that is turned back
/// from there has two steps to go before it counts the other way - a bounce at that very place does not reach.
/// Nothing is assumed about which state the encoder rests in; the cheap ones rest right on an edge.
///
/// (libDaisy's Encoder takes one edge of A while B is open for a click. It reads a thousand times a second; this
/// one is read with every audio block, and sees every bounce.)
///
/// `steps_a_click`: 4 for an encoder whose contacts go through one full cycle for every click (the panel's
/// Bourns PEC11R-4215F-S0024 with 24 clicks and 24 pulses a turn; the KY-040 modules); 2 for one with a click
/// every half cycle (Alps EC11 with 30 clicks and 15 pulses).
class Encoder {
  public:
    constexpr void Init(int steps_a_click) { steps_a_click_ = steps_a_click == 2 ? 2 : 4; }

    constexpr int Read(bool a, bool b) {
        const int now = (a ? 1 : 0) | (b ? 2 : 0);
        if (!started_) {
            started_ = true;                        // wherever it rests: that is where the count starts
            state_ = now;
            return 0;
        }
        if (now == state_) {
            return 0;
        }
        // Clockwise: a closes, b closes, a opens, b opens - states 0, 1, 3, 2, 0.
        const int after[4] = {1, 3, 0, 2};          // the state that follows each state, clockwise
        if (after[state_] == now) {
            ++steps_;
        } else if (after[now] == state_) {
            --steps_;
        }                                           // anything else: both contacts at once - not counted
        state_ = now;
        const int enough = steps_a_click_ == 2 ? 2 : 3;
        if (steps_ >= enough) {
            steps_ -= steps_a_click_;
            return 1;
        }
        if (steps_ <= -enough) {
            steps_ += steps_a_click_;
            return -1;
        }
        return 0;
    }

  private:
    int steps_a_click_ = 4;
    int state_ = 0;
    int steps_ = 0;
    bool started_ = false;
};

// ---- the band switch of the tap mode -------------------------------------------------------------------------------

/// Footswitch 2 of the original's tap mode steps the selected band through three states (manual p. 22):
///   off                      -> on, input open (SW1 and SW2 on, lamp lit);
///   on                       -> input closed (SW1 off, lamp flashing): "the delay that is present ... will
///                               continue to sound but the delay circuit will not accept additional input";
///   input closed             -> on again.
/// A band is switched off altogether from the panel, not from the footswitch.
constexpr BandParams NextBandSwitch(BandParams band) {
    if (!band.on) {
        band.on = true;
        band.input_on = true;
    } else {
        band.input_on = !band.input_on;
    }
    return band;
}

// ---- from the main loop to the audio interrupt ----------------------------------------------------------------------

/// A count that one side writes and the other reads. The firmware uses std::atomic (below); the compile-time
/// tests use this plain one, which has the same two calls.
struct PlainCount {
    std::uint32_t value = 0;
    constexpr std::uint32_t load(std::memory_order = std::memory_order_seq_cst) const { return value; }
    constexpr void store(std::uint32_t to, std::memory_order = std::memory_order_seq_cst) { value = to; }
};

/// A queue for one writer and one reader that never waits: the main loop puts changes in, the audio interrupt
/// takes them out at the start of a block. That way the engine is only ever touched from the audio interrupt,
/// and never in the middle of a block. `Size` must be a power of two; one place stays empty.
template <typename Item, std::size_t Size, typename Count = std::atomic<std::uint32_t>>
class Queue {
  public:
    /// False when the queue is full: the item was not taken.
    constexpr bool Push(const Item& item) {
        const std::uint32_t head = head_.load(std::memory_order_relaxed);
        const std::uint32_t next = (head + 1) & (Size - 1);
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        items_[head] = item;
        head_.store(next, std::memory_order_release);       // only now may the reader see the item
        return true;
    }

    /// False when there is nothing to take.
    constexpr bool Pop(Item& item) {
        const std::uint32_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        item = items_[tail];
        tail_.store((tail + 1) & (Size - 1), std::memory_order_release);
        return true;
    }

  private:
    static_assert(Size >= 2 && (Size & (Size - 1)) == 0, "the size of a Queue is a power of two");
    Item items_[Size] = {};
    Count head_{};
    Count tail_{};
};

/// A change for the engine, small enough to queue.
struct Command {
    enum class Kind : std::uint8_t {
        None, SetBand, SetTimeMs, SetTimeScale, SetEffectLevel, SetOutput, SetInputEnabled, SetOutputEnabled,
        LoopArm, LoopRecord, LoopOverdub, LoopClear,
    };
    Kind kind = Kind::None;
    std::uint8_t band = 0;            ///< 0..7
    bool flag = false;                ///< SetBand: more bands follow, the lines are worked out with the last of them
    float value = 0.0f;
    float ceiling = 1.0f;             ///< SetOutput only: `value` is the gain
    BandParams params = BandOff(1);
};

/// Carries a command out. Called from the audio interrupt.
constexpr void Execute(const Command& command, Engine& engine) {
    switch (command.kind) {
        case Command::Kind::SetBand:          engine.SetBand(command.band, command.params, !command.flag); break;
        case Command::Kind::SetTimeMs:        engine.SetTimeMs(command.band, command.value);      break;
        case Command::Kind::SetTimeScale:     engine.SetTimeScale(command.band, command.value);   break;
        case Command::Kind::SetEffectLevel:   engine.SetEffectLevel(command.value);               break;
        case Command::Kind::SetOutput:        engine.SetOutput(command.value, command.ceiling);   break;
        case Command::Kind::SetInputEnabled:  engine.SetInputEnabled(command.flag);               break;
        case Command::Kind::SetOutputEnabled: engine.SetOutputEnabled(command.flag);              break;
        case Command::Kind::LoopArm:          engine.LoopArm(command.band);                       break;
        case Command::Kind::LoopRecord:       engine.LoopRecord(command.flag);                    break;
        case Command::Kind::LoopOverdub:      engine.LoopOverdub(command.flag);                   break;
        case Command::Kind::LoopClear:        engine.LoopClear();                                 break;
        case Command::Kind::None:             break;
    }
}

// ---- the assignable controllers (manual p. 24) -------------------------------------------------------------------

enum class ControlSource : std::uint8_t { Off, ExpressionPedal, AssignableControl, MidiControlChange };

/// The parameters a controller can move, in the order of the original's display:
/// ti, LF, HF, Fb, tP, SP, dP, Pn, LE for a band, then EF.L, di.L, di.P for the patch.
enum class ControlTarget : std::uint8_t {
    Off, Time, LowCut, HighCut, Feedback, Tap, Speed, Depth, Pan, Level, EffectLevel, DirectLevel, DirectPan,
};

/// One of the eight controller settings that a patch carries.
struct ControlSetting {
    ControlSource source = ControlSource::Off;
    std::uint8_t midi_cc = 0;         ///< for MidiControlChange: 1..31 or 64..95
    ControlTarget target = ControlTarget::Off;
    std::uint8_t band = 1;            ///< 1..8; not used by the three targets of the whole patch
    float minimum = 0.0f;             ///< the parameter's value with the controller at its lowest ...
    float maximum = 10.0f;            ///< ... and at its highest, in the parameter's own units (TIME: percent)
};

constexpr int kControlSettings = 8;

/// The value a controller at `position` (0..1) gives its parameter, kept inside what the parameter can be.
constexpr float ControlValue(const ControlSetting& setting, float position) {
    const float at = scale::Clamp(position, 0.0f, 1.0f);
    const float value = setting.minimum + (setting.maximum - setting.minimum) * at;
    switch (setting.target) {
        case ControlTarget::Time:
        case ControlTarget::Tap:
            return scale::Clamp(value, 0.0f, 100.0f);
        case ControlTarget::Pan:
        case ControlTarget::DirectPan:
            return scale::Clamp(value, -10.0f, 10.0f);
        default:
            return scale::Clamp(value, 0.0f, 10.0f);
    }
}

/// What a moved controller asks for: a command for the engine (Kind::None when there is none), and whether
/// DIRECT LEVEL or DIRECT PAN changed - those are for the output stage (PlanDry), not for the engine.
struct ControlResult {
    Command command;
    bool dry_changed = false;
};

/// A controller moved to `position` (0..1). `patch` is the main loop's copy of the playing patch, the one that
/// gets stored.
/// - TIME "alters the delay time between 0 and 100 % without changing the actual delay time value": the patch
///   is left alone.
/// - Every other target changes the parameter itself, "so when the patch is stored those changes will also be
///   saved".
constexpr ControlResult MoveControl(const ControlSetting& setting, float position, Patch& patch) {
    ControlResult result;
    const float value = ControlValue(setting, position);
    switch (setting.target) {
        case ControlTarget::Off:
            return result;
        case ControlTarget::EffectLevel:
            patch.effect_level = value;
            result.command.kind = Command::Kind::SetEffectLevel;
            result.command.value = value;
            return result;
        case ControlTarget::DirectLevel:
            patch.direct_level = value;
            result.dry_changed = true;
            return result;
        case ControlTarget::DirectPan:
            patch.direct_pan = value;
            result.dry_changed = true;
            return result;
        default:
            break;
    }
    const int index = static_cast<int>(setting.band) - 1;
    if (index < 0 || index >= kBands) {
        return result;
    }
    result.command.band = static_cast<std::uint8_t>(index);
    if (setting.target == ControlTarget::Time) {
        result.command.kind = Command::Kind::SetTimeScale;
        result.command.value = value * 0.01f;
        return result;
    }
    BandParams& band = patch.band[index];
    switch (setting.target) {
        case ControlTarget::LowCut:   band.low_cut = value;  break;
        case ControlTarget::HighCut:  band.high_cut = value; break;
        case ControlTarget::Feedback: band.feedback = value; break;
        case ControlTarget::Tap:      band.tap = value;      break;
        case ControlTarget::Speed:    band.speed = value;    break;
        case ControlTarget::Depth:    band.depth = value;    break;
        case ControlTarget::Pan:      band.pan = value;      break;
        case ControlTarget::Level:    band.level = value;    break;
        default:                      return result;
    }
    result.command.kind = Command::Kind::SetBand;
    result.command.params = band;
    return result;
}

// ---- DIRECT LEVEL with an analogue dry path (the Studio mode, and the analogue way in the Patch mode) -------------

/// The original turns its (digital) direct sound down with DIRECT LEVEL. On the analogue way this pedal's dry sound
/// is always at full level; all the hardware can do is switch it off. So:
/// - DIRECT LEVEL 0.0 switches the dry sound off (Kill Dry) - 10 of the 90 factory patches;
/// - below 10.0 the WET sound is turned up by the same ratio instead, so that the patch keeps its balance of
///   direct and effect; the pedal as a whole is then louder than the original by that ratio. The ratio is the
///   original's own (scale::LevelToGain, measured): DIRECT LEVEL 8.5 is 3 dB down, 7.5 is 6 dB, 5.0 is 16 dB. The
///   boost stops at kMostWetBoost, 6 dB: a patch with DIRECT LEVEL under 7.5 comes out drier than written - ten
///   factory patches, "Chorus 1" (5.0) by 10 dB (ComesOutDrier below). The Live mode plays them as written: its dry
///   sound goes through the engine (pedal_patches.h).
/// With `keep_balance` false the wet sound is left as it is and such patches simply sound drier.
struct DryPlan {
    bool kill_dry;
    float wet_boost;
};

constexpr float kMostWetBoost = 2.0f;

constexpr DryPlan PlanDry(float direct_level, bool keep_balance) {
    if (direct_level <= 0.0f) {
        return DryPlan{true, 1.0f};
    }
    if (!keep_balance || direct_level >= 10.0f) {
        return DryPlan{false, 1.0f};
    }
    const float left_of_it = scale::LevelToGain(direct_level);          // what the original leaves of its direct sound
    return DryPlan{false, left_of_it * kMostWetBoost < 1.0f ? kMostWetBoost : 1.0f / left_of_it};
}

/// Does the analogue dry path, with all the boost PlanDry gives the wet sound, still leave a patch with this
/// DIRECT LEVEL drier than it is written - by more than a decibel? That is DIRECT LEVEL 7.2 and under, but not 0:
/// at 7.5 the original takes 6.04 dB off its direct sound and the boost gives 6.02; at 7.3 it takes 6.82, at 7.2
/// 7.29, at 5.0 16.08. Ten factory patches are like that (the highest of them has 7.0): in the Studio mode they come
/// out drier, in the Live mode they are in balance.
constexpr float kDrierBy = 0.8913f;                 // a decibel

constexpr bool ComesOutDrier(float direct_level) {
    if (direct_level <= 0.0f || direct_level >= 10.0f) {
        return false;                               // no dry sound at all, or all of it: nothing to make up for
    }
    return scale::LevelToGain(direct_level) * kMostWetBoost < kDrierBy;
}

// ---- LEVEL: the patch's volume - the pedal's own parameter, not the original's -----------------------------------

constexpr float kLevelLowestDb = -20.0f;
constexpr float kLevelHighestDb = 6.0f;
constexpr float kLevelStepDb = 0.5f;                // the step of the analogue regulator the next board is to have

/// LEVEL as the pedal keeps it: within -20..+6 dB, on the nearest step of 0.5 dB.
constexpr float LevelInRange(float db) {
    const float clamped = scale::Clamp(db, kLevelLowestDb, kLevelHighestDb);
    const float steps = clamped / kLevelStepDb;
    const int whole = static_cast<int>(steps + (steps < 0.0f ? -0.5f : 0.5f));
    return static_cast<float>(whole) * kLevelStepDb;
}

/// LEVEL as a gain; 0 dB is exactly 1. It turns the pedal's output while the effect is on and ALL of the sound
/// comes out of the engine - the dry sound with it, or none at all (Kill Dry). This board's analogue dry sound is
/// at full level whatever LEVEL says: turning the wet sound alone would only change the balance, so it is left
/// alone (the next board, with its regulator in the dry path, turns both - BRIEF.md, rev 0.9).
constexpr float LevelGain(float db) {
    const float in_range = LevelInRange(db);
    return in_range == 0.0f ? 1.0f : static_cast<float>(scale::Exp(static_cast<double>(in_range) * 0.11512925464970229));
}

/// Can an ANALOGUE dry path play this patch as it is written? It cannot when
/// - DIRECT PAN is off centre: the analogue dry sound cannot be panned (factory patches 432 and 531); or
/// - the dry sound is on and a band's tap can come nearer to it than `latency_ms`, the time the wet sound loses
///   on its way through the converters. The engine reads every tap that much earlier, but it cannot read
///   earlier than "now" (flangers sweeping down to zero; taps of 0.02 ms that serve as a second direct sound).
/// For such a patch the dry sound has to take the wet sound's way: Kill Dry, and Engine::SetDirect.
constexpr bool NeedsDigitalDry(const Patch& patch, float latency_ms) {
    if (patch.direct_level <= 0.0f) {
        return false;                               // the patch has no dry sound at all
    }
    if (patch.direct_pan != 0.0f) {
        return true;
    }
    for (int index = 0; index < kBands; ++index) {
        const BandParams& band = patch.band[index];
        if (!band.on || band.level <= 0.0f) {
            continue;
        }
        const BandParams& head = patch.band[GroupHead(patch, index)];
        // A band that a patch stops rests on TIME when the patch is recalled; a synced band is taken to move.
        const bool moving = band.depth > 0.0f && (band.sync != 0 || scale::SpeedToSteps(band.speed) > 0);
        const float heard = scale::TapToFraction(band.tap) * head.time_ms;
        const float nearest = heard - (moving ? scale::DepthToMs(band.depth, heard) : 0.0f);
        if (nearest < latency_ms) {
            return true;
        }
    }
    return false;
}

// ---- the output stage: relays and mute -----------------------------------------------------------------------------

/// What the relays of the board are asked to be. All false is the board without power: true bypass.
struct OutputSetting {
    bool relays_on = false;       ///< RELAY_EN: the jacks go through the pedal's circuit (dry and wet)
    bool dry_kill = false;        ///< DRY_KILL
    bool in_line = false;         ///< IN_LINE: the input stage expects line level
    bool out_line = false;        ///< OUT_LINE
    constexpr bool operator==(const OutputSetting& other) const {
        return relays_on == other.relays_on && dry_kill == other.dry_kill && in_line == other.in_line && out_line == other.out_line;
    }
};

struct OutputPins {
    bool mute;                    ///< MUTE, active high
    OutputSetting setting;
};

/// Switches the relays the way the board asks for (DESIGN-LOG, sheets Bypass IO and Analog Out Mix): MUTE first,
/// then the relays, then at least 10 ms of quiet before MUTE is taken away. A new wish that arrives in between is
/// taken along; the mute is only lifted when nothing has changed for the full wait.
///
/// The mute is the board's own (it silences dry and wet alike), so it is used only where a relay has to move.
/// Effect on/off in the ordinary bypass and a change of patch need no relay: the engine fades its wet output.
///
/// Time comes in as ticks of the caller's choice. The pedal counts samples: counted in whole milliseconds, the
/// first of the five would be whatever was left of the millisecond in which the mute came on.
class OutputStage {
  public:
    static constexpr std::uint32_t kMuteSettleMs = 5;     ///< for the mute's opto-relay to close
    static constexpr std::uint32_t kRelaySettleMs = 15;   ///< the board's notes ask for 10 ms at least

    /// How many ticks the two waits are. Without this call a tick is a millisecond.
    constexpr void SetWaits(std::uint32_t mute_settle, std::uint32_t relay_settle) {
        mute_settle_ = mute_settle;
        relay_settle_ = relay_settle;
    }

    constexpr void Want(const OutputSetting& setting) { wanted_ = setting; }
    constexpr const OutputSetting& wanted() const { return wanted_; }

    /// Call with every block, with the time. Returns the levels for the pins.
    /// The first call starts the power-up sequence: the board holds MUTE high by itself until then.
    constexpr OutputPins Update(std::uint32_t now) {
        switch (state_) {
            case State::PowerUp:
                since_ = now;
                state_ = State::Muting;
                break;
            case State::Settled:
                if (!(wanted_ == applied_)) {
                    muted_ = true;
                    since_ = now;
                    state_ = State::Muting;
                }
                break;
            case State::Muting:
                if (now - since_ >= mute_settle_) {
                    applied_ = wanted_;
                    since_ = now;
                    state_ = State::Switching;
                }
                break;
            case State::Switching:
                if (!(wanted_ == applied_)) {
                    applied_ = wanted_;
                    since_ = now;
                } else if (now - since_ >= relay_settle_) {
                    muted_ = false;
                    state_ = State::Settled;
                }
                break;
        }
        return OutputPins{muted_, applied_};
    }

    constexpr bool Settled() const { return state_ == State::Settled; }

  private:
    enum class State : std::uint8_t { PowerUp, Muting, Switching, Settled };
    State state_ = State::PowerUp;
    bool muted_ = true;
    std::uint32_t since_ = 0;
    std::uint32_t mute_settle_ = kMuteSettleMs;
    std::uint32_t relay_settle_ = kRelaySettleMs;
    OutputSetting wanted_;
    OutputSetting applied_;
};

}  // namespace ud
