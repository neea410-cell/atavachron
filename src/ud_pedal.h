// MultiTap Delay - the pedal: everything that has to happen in step with the audio, in one place.
//
// Block() is called from the audio interrupt, once for every block of samples. In that one call the pedal
//   - reads the three footswitches and the two encoders (the levels of their pins are handed in);
//   - acts on them: effect on / off, patches, the original's tap mode with tap tempo and loop sampling, the
//     assignable controller;
//   - takes one request of the main loop (MIDI now, the menu one day);
//   - moves a change of patch one step on;
//   - runs the relays' sequence - MUTE, relays, wait, MUTE off;
//   - plays the block through the engine;
//   - and returns the levels for the relay pins and the three lamps.
//
// Why here and not in the main loop: every pin of the pedal is read and written in step with the audio, the way
// the Daisy pedals that are known to work do it (GuitarML's FunBox reads its switches and writes its lamps in the
// audio callback and leaves its main loop MIDI and the flash memory). Time is counted in samples here: a tapped
// tempo and the length of a recorded loop are exact to one block, the relays' sequence never waits for anything,
// and what the engine does about the dry sound changes in the very block in which the Kill Dry relay is switched.
// And nothing on the board is done in a rhythm of the main loop's own, which would be a rhythm one can hear.
//
// The main loop only puts requests into a queue (Ask) and takes a Status to draw (ud_display.h).
// No hardware in here: main.cpp reads and writes the pins; the tests run the pedal inside the compiler.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "ud_control.h"

namespace ud {

/// What "effect off" means.
enum class BypassMode : std::uint8_t {
    Trails,        ///< the relays stay in, the delays get no more input and ring out
    Dry,           ///< the relays stay in, the wet sound is faded out at once
    TrueBypass,    ///< the relays drop and join the jacks - what the pedal also does without power
};

/// Which way the dry sound takes: the pedal's three modes (pedal_patches.h), numbered as MIDI bank select numbers
/// them, and one more for comparisons.
enum class DryPath : std::uint8_t {
    Studio = 0,    ///< analogue; through the engine only for the patches the analogue path cannot play
                   ///< (NeedsDigitalDry). Effect off: the analogue dry sound
    Live = 1,      ///< always through the engine, as in the original. Effect off: still through the engine, at full
                   ///< level - no relay moves (a true bypass, if that is what "off" means, excepted)
    PerPatch = 2,  ///< the PATCH mode: each patch its own way (Patch::dry_way) - Live for one, Studio for another
    Analogue = 3,  ///< always analogue (for comparison: such patches then differ from the original)
};

/// How many of them encoder 1 and MIDI bank select choose from: Studio, Live and PerPatch.
constexpr int kDryModes = 3;

/// The mode after `mode` when encoder 1 is held: Studio, Live, Patch and round again.
constexpr DryPath NextDryMode(DryPath mode) {
    return mode == DryPath::Studio ? DryPath::Live : (mode == DryPath::Live ? DryPath::PerPatch : DryPath::Studio);
}

/// The settings a menu will own.
struct Settings {
    BypassMode bypass = BypassMode::Trails;
    DryPath dry = DryPath::Studio;
    bool input_line = false;      ///< the input expects line level
    bool output_line = false;     ///< the output gives line level
    bool keep_balance = true;     ///< analogue dry: DIRECT LEVEL below 10 turns the wet sound up (PlanDry)
};

/// What the pedal has to know about the board (hardware.h has the numbers of the real one).
struct Board {
    float wet_trim = 1.0f;            ///< engine output for unity gain from jack to jack
    float ceiling_instrument = 1.0f;  ///< highest level for the DAC, instrument level out ...
    float ceiling_line = 1.0f;        ///< ... and line level out
    float latency_samples = 0.0f;     ///< what the wet sound loses against the analogue dry sound
    int encoder_steps_a_click = 4;    ///< 4 or 2: see Encoder
};

struct PinsIn {
    bool footswitch[3] = {false, false, false};     ///< true: the switch is closed
    bool encoder_a[2] = {false, false};             ///< true: the contact is closed
    bool encoder_b[2] = {false, false};
    bool encoder_push[2] = {false, false};          ///< true: the encoder is pressed
};

struct PinsOut {
    bool mute = true;
    bool relays_on = false;
    bool dry_kill = false;
    bool input_line = false;
    bool output_line = false;
    bool lamp[3] = {false, false, false};
};

/// Something the main loop wants done.
struct Request {
    enum class Kind : std::uint8_t {
        None,
        SelectPatch,   ///< `number`: the patch's place in the table
        MidiControl,   ///< `number`: the controller's number, `value`: 0..1
        SetSettings,   ///< `settings`
        SetControl,    ///< `number`: which of the eight controller settings, `control`: the setting
        Change,        ///< `command`: a change of the playing patch (an edited band, a new time ...)
        SetEffect,     ///< `number`: 1 the effect on, 0 off - what footswitch 1 does (MIDI one day; a DAW's bypass now)
        SelectMode,    ///< `number`: 0 Studio, 1 Live, 2 Patch (MIDI bank select; encoder 1 held steps through them)
        SetLevel,      ///< `value`: LEVEL of the patch that plays, dB (the menu's, one day)
        SetDirectLevel,///< `value`: DIRECT LEVEL of the patch that plays, 0..10 (an editor's: the VST3 plug-in's window)
        SetDirectPan,  ///< `value`: DIRECT PAN of the patch that plays, -10..+10
        SetRate,       ///< `number`: a band 0..7, `value`: its modulation's pace in Hz, 0 for its SPEED's (an editor's tempo sync)
        SetPhase,      ///< `number`: a band 0..7, `value`: where its modulation stands in its turn, 0..1 (in step with bars)
    };
    Kind kind = Kind::None;
    int number = 0;
    float value = 0.0f;
    Settings settings;
    ControlSetting control;
    Command command;
};

/// What the main loop may show, and what was done at the encoders. Written once a block by the audio interrupt;
/// BasicPedal::status() hands out a copy that is whole.
struct Status {
    int patch = 0;
    bool effect_on = true;
    bool tap_mode = false;
    bool digital_dry = false;         ///< the dry sound goes through the engine now
    DryPath mode = DryPath::Studio;   ///< the pedal's mode
    bool engine_way = false;          ///< in this mode the patch's dry sound takes the engine's way: its number is blue
    bool changing_patch = false;
    std::uint8_t band = 0;            ///< the band chosen in the tap mode, 0..7
    LoopState loop = LoopState::Off;
    float time_ms = 0.0f;             ///< of that band's group
    float control = 0.0f;             ///< where the assignable controller (encoder 2) stands, 0..1
    std::int32_t turned[2] = {0, 0};  ///< clicks each encoder was turned since the start, clockwise counted up
    std::uint32_t pushed[2] = {0, 0}; ///< how often each encoder was pressed since the start
};

template <typename Count = std::atomic<std::uint32_t>>
class BasicPedal {
  public:
    static constexpr float kLockoutMs = 20.0f;      ///< a footswitch is not read again this long after a change
    static constexpr float kHoldMs = 800.0f;        ///< how long "held" is
    static constexpr float kTapShortestMs = 40.0f;
    static constexpr float kTapLongestMs = 6000.0f;
    static constexpr int kControlClicks = 48;       ///< clicks of encoder 2 from one end of its controller to the other

    /// Before the audio starts. `patches` is the table that SelectPatch chooses from; it must stay where it is.
    /// `settings`: what the pedal starts with - the firmware starts in the Live mode (main.cpp).
    constexpr void Init(float sample_rate, float* memory, std::size_t memory_samples, const Patch* patches, int patch_count,
                        const Board& board, const Settings& settings = Settings{}) {
        board_ = board;
        settings_ = settings;
        patches_ = patches;
        patch_count_ = patch_count;
        per_ms_ = sample_rate / 1000.0f;
        whole_ms_ = per_ms_ < 1.0f ? 1u : static_cast<std::uint32_t>(per_ms_ + 0.5f);
        const std::uint32_t lockout = static_cast<std::uint32_t>(kLockoutMs * per_ms_);
        const std::uint32_t hold = static_cast<std::uint32_t>(kHoldMs * per_ms_);
        for (Footswitch& footswitch : switch_) {
            footswitch.Init(lockout, hold);
        }
        for (int index = 0; index < 2; ++index) {
            encoder_[index].Init(board.encoder_steps_a_click);
            push_[index].Init(lockout, hold);
        }
        tap_.SetLimits(static_cast<std::uint32_t>(kTapShortestMs * per_ms_), static_cast<std::uint32_t>(kTapLongestMs * per_ms_));
        // The relays' waits in samples, rounded up: never shorter than asked for, whatever the size of a block.
        output_.SetWaits(static_cast<std::uint32_t>(static_cast<float>(OutputStage::kMuteSettleMs) * per_ms_ + 0.999f),
                         static_cast<std::uint32_t>(static_cast<float>(OutputStage::kRelaySettleMs) * per_ms_ + 0.999f));
        engine_.Init(sample_rate, memory, memory_samples);
        patch_index_ = 0;
        patch_ = patch_count_ > 0 ? patches_[0] : BlankPatch();
        engine_.SetPatch(patch_);
        ApplyEffect();
        FollowRelays(OutputPins{true, OutputSetting{}});
    }

    // ---- for the main loop --------------------------------------------------------------------------------------------

    /// False when the queue is full: ask again later.
    constexpr bool Ask(const Request& request) { return requests_.Push(request); }

    /// The status, whole: the audio interrupt counts every time it has rewritten it, and a copy during which
    /// that count moved is taken again.
    constexpr Status status() const {
        Status copy;
        std::uint32_t written = 0;
        do {
            written = status_written_.load(std::memory_order_acquire);
            copy = status_;
        } while (written != status_written_.load(std::memory_order_acquire));
        return copy;
    }

    // ---- for the audio interrupt ------------------------------------------------------------------------------------------

    template <class Monitor = std::nullptr_t>
    constexpr PinsOut Block(const PinsIn& pins, const float* in_left, const float* in_right, float* out_left, float* out_right,
                            std::size_t size, Monitor monitor = nullptr) {
        const std::uint32_t elapsed = static_cast<std::uint32_t>(size);
        now_ += elapsed;                            // in samples; runs over after a day, differences stay right
        since_ms_ += elapsed;
        while (since_ms_ >= whole_ms_) {
            since_ms_ -= whole_ms_;
            ++now_ms_;                              // in milliseconds, for the lamps
        }
        for (int index = 0; index < 3; ++index) {
            switch_[index].Read(pins.footswitch[index], elapsed);
        }
        Footswitches();
        for (int index = 0; index < 2; ++index) {
            const int clicks = encoder_[index].Read(pins.encoder_a[index], pins.encoder_b[index]);
            push_[index].Read(pins.encoder_push[index], elapsed);
            Turned(index, clicks);
            status_.turned[index] += clicks;
            status_.pushed[index] += push_[index].Pressed() ? 1u : 0u;
        }
        Pushes();
        Request request;
        if (change_ == Change::None && requests_.Pop(request)) {      // one a block: a change costs time
            Take(request);
        }
        StepPatchChange();
        const OutputPins output = output_.Update(now_);
        FollowRelays(output);
        engine_.Process(in_left, in_right, out_left, out_right, size, monitor);

        PinsOut out;
        out.mute = output.mute;
        out.relays_on = output.setting.relays_on;
        out.dry_kill = output.setting.dry_kill;
        out.input_line = output.setting.in_line;
        out.output_line = output.setting.out_line;
        Lamps(out);
        status_.patch = patch_index_;
        status_.effect_on = effect_on_;
        status_.tap_mode = tap_mode_;
        status_.digital_dry = digital_now_;
        status_.mode = settings_.dry;
        status_.engine_way = engine_way_;
        status_.changing_patch = change_ != Change::None;
        status_.band = static_cast<std::uint8_t>(selected_);
        status_.loop = engine_.loop_state();
        status_.time_ms = patch_.band[selected_].time_ms;
        status_.control = ControlPosition();
        status_written_.store(status_written_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
        return out;
    }

    constexpr const Engine& engine() const { return engine_; }
    constexpr const Patch& patch() const { return patch_; }

  private:
    enum class Change : std::uint8_t { None, Closing, Emptying };

    // ---- footswitches --------------------------------------------------------------------------------------------------
    // Play mode:  1 effect on / off        2 patch down          3 patch up          1 held: the tap mode
    // Tap mode:   1 the next band          2 the band's switch   3 a tap of the tempo
    //             (manual p. 22)           2 held: loop standby  3 with a loop armed: recording while it is down
    constexpr void Footswitches() {
        if (switch_[0].Held()) {
            tap_mode_ = !tap_mode_;
            selected_ = GroupHead(patch_, selected_);
            tap_.Reset();
        }
        if (!tap_mode_) {
            if (switch_[0].Stepped()) {
                effect_on_ = !effect_on_;
                ApplyEffect();
            }
            if (switch_[1].Pressed()) {
                SelectPatch(wanted_patch_ - 1);
            }
            if (switch_[2].Pressed()) {
                SelectPatch(wanted_patch_ + 1);
            }
            return;
        }
        if (switch_[0].Stepped()) {
            do {
                selected_ = (selected_ + 1) % kBands;         // only a band that heads a group can be chosen
            } while (GroupHead(patch_, selected_) != selected_);
            tap_.Reset();
        }
        if (switch_[1].Held()) {                              // "LS.n": standby; held again: the loop is emptied
            if (engine_.loop_state() == LoopState::Off) {
                engine_.LoopArm(selected_);
            } else {
                engine_.LoopClear();
            }
            KeepBands();
        }
        if (switch_[1].Stepped()) {
            const LoopState loop = engine_.loop_state();
            if (loop == LoopState::Playing || loop == LoopState::Overdub) {
                engine_.LoopOverdub(loop == LoopState::Playing);
            } else {
                patch_.band[selected_] = NextBandSwitch(patch_.band[selected_]);
                engine_.SetBand(selected_, patch_.band[selected_]);
            }
        }
        if (switch_[2].Pressed()) {
            if (engine_.loop_state() == LoopState::Armed) {
                engine_.LoopRecord(true);                     // the loop starts with this block
            } else {
                const std::uint32_t samples = tap_.Tap(now_);
                if (samples > 0) {
                    const float longest = engine_.MaxTimeMs(selected_);
                    const float time_ms = static_cast<float>(samples) / per_ms_;
                    patch_.band[selected_].time_ms = time_ms > longest ? longest : time_ms;
                    engine_.SetTimeMs(selected_, patch_.band[selected_].time_ms);
                }
            }
        }
        if (switch_[2].Released() && engine_.loop_state() == LoopState::Recording) {
            engine_.LoopRecord(false);                        // ... and is as long as the switch was down
            KeepBands();
        }
    }

    // ---- encoders ---------------------------------------------------------------------------------------------------------
    // 1 turned: the patch, a click a patch.
    // 2 turned: the original's assignable controller (manual p. 24) - what it moves is in the controller settings.
    // 1 held down (kHoldMs) in the play mode: the next mode - Studio, Live, Patch (Pushes).
    // A short press does nothing yet: the presses are counted in the Status, for the menu that is to come.
    constexpr void Turned(int which, int clicks) {
        if (clicks == 0) {
            return;
        }
        if (which == 0) {
            SelectPatch(wanted_patch_ + clicks);
            return;
        }
        const int wanted = control_clicks_ + clicks;
        control_clicks_ = wanted < 0 ? 0 : (wanted > kControlClicks ? kControlClicks : wanted);
        MoveControls(ControlSource::AssignableControl, 0, ControlPosition());
    }

    constexpr void Pushes() {
        if (push_[0].Held() && !tap_mode_) {
            ChooseMode(NextDryMode(settings_.dry));
        }
    }

    /// Another mode: the patch plays on, its dry sound takes the way of the new mode. Where that is another way,
    /// Kill Dry moves - under MUTE, as the relays' sequence does it. Asked for the mode it is in: nothing changes.
    constexpr void ChooseMode(DryPath mode) {
        if (settings_.dry != mode) {
            settings_.dry = mode;
            ApplyEffect();
        }
    }

    /// Where the assignable controller stands, 0..1. Counted in clicks, so that it comes back to where it was.
    constexpr float ControlPosition() const { return static_cast<float>(control_clicks_) / static_cast<float>(kControlClicks); }

    /// A controller moved: every setting that listens to it (`midi_cc` counts for MIDI only) moves its parameter.
    constexpr void MoveControls(ControlSource source, int midi_cc, float position) {
        bool dry_changed = false;
        for (const ControlSetting& setting : controls_) {
            const bool listens = setting.source == source
                && (source != ControlSource::MidiControlChange || static_cast<int>(setting.midi_cc) == midi_cc);
            if (listens) {
                const ControlResult result = MoveControl(setting, position, patch_);
                Execute(result.command, engine_);
                dry_changed = dry_changed || result.dry_changed;
            }
        }
        if (dry_changed) {
            ApplyEffect();
        }
    }

    /// After the engine has changed the playing patch by itself (the loop sampler does): the pedal's copy takes
    /// the bands over. DIRECT LEVEL and PAN stay the pedal's own - the engine does not hear of them.
    constexpr void KeepBands() {
        const Patch& playing = engine_.patch();
        for (int index = 0; index < kBands; ++index) {
            patch_.band[index] = playing.band[index];
        }
        patch_.effect_level = playing.effect_level;
    }

    // ---- requests of the main loop ---------------------------------------------------------------------------------------
    constexpr void Take(const Request& request) {
        switch (request.kind) {
            case Request::Kind::SelectPatch:
                SelectPatch(request.number);
                break;
            case Request::Kind::MidiControl:
                MoveControls(ControlSource::MidiControlChange, request.number, request.value);
                break;
            case Request::Kind::SetSettings:
                settings_ = request.settings;
                ApplyEffect();
                break;
            case Request::Kind::SetControl:
                if (request.number >= 0 && request.number < kControlSettings) {
                    controls_[request.number] = request.control;
                }
                break;
            case Request::Kind::Change:
                Execute(request.command, engine_);
                KeepBands();
                break;
            case Request::Kind::SetEffect:               // as footswitch 1, but it says which: asked twice, the same
                if (effect_on_ != (request.number != 0)) {
                    effect_on_ = request.number != 0;
                    ApplyEffect();
                }
                break;
            case Request::Kind::SelectMode:
                if (request.number >= 0 && request.number < kDryModes) {
                    ChooseMode(static_cast<DryPath>(request.number));
                }
                break;
            case Request::Kind::SetLevel:               // FollowRelays takes it over, gliding
                patch_.level_db = LevelInRange(request.value);
                level_gain_ = LevelGain(patch_.level_db);
                break;
            // DIRECT LEVEL and PAN are the pedal's, not the engine's (KeepBands): they decide the way of the dry sound
            // and the relays, so the plan is made again - as a controller that moves them makes it (MoveControls).
            case Request::Kind::SetDirectLevel:
                patch_.direct_level = scale::Clamp(request.value, 0.0f, 10.0f);
                ApplyEffect();
                break;
            case Request::Kind::SetDirectPan:
                patch_.direct_pan = scale::Clamp(request.value, -10.0f, 10.0f);
                ApplyEffect();
                break;
            case Request::Kind::SetRate:
                engine_.SetModulationRate(request.number, request.value);
                break;
            case Request::Kind::SetPhase:
                engine_.SetModulationPhase(request.number, request.value);
                break;
            case Request::Kind::None:
                break;
        }
    }

    // ---- a change of patch, in steps (see Engine::SetPatch) --------------------------------------------------------------
    constexpr void SelectPatch(int index) {
        if (patch_count_ <= 0) {
            return;
        }
        wanted_patch_ = ((index % patch_count_) + patch_count_) % patch_count_;
        if (change_ == Change::None) {
            engine_.SetOutputEnabled(false);
            change_ = Change::Closing;
        }                                                     // already on the way: it will load the newest wish
    }

    constexpr void StepPatchChange() {
        if (change_ == Change::Closing && engine_.OutputClosed()) {
            engine_.Halt();
            change_ = Change::Emptying;
        } else if (change_ == Change::Emptying && engine_.Emptied()) {
            patch_index_ = wanted_patch_;
            patch_ = patches_[patch_index_];
            engine_.SetPatch(patch_);
            selected_ = 0;
            tap_.Reset();
            change_ = Change::None;
            ApplyEffect();                                    // opens the wet output again, if the effect is on
        }
    }

    // ---- effect on / off, the dry sound, the relays -------------------------------------------------------------------------

    /// Does the dry sound of the patch that plays take the engine's way in this mode? (Whether the effect is on,
    /// and whether an analogue path could play the patch at all, is another matter: ApplyEffect.)
    constexpr bool EngineWay() const {
        return settings_.dry == DryPath::Live || (settings_.dry == DryPath::PerPatch && patch_.dry_way == DryWay::Engine);
    }

    /// What is wanted of relays and engine, from: effect on or off, the patch's DIRECT LEVEL, PAN, way and LEVEL,
    /// the mode and the other settings.
    constexpr void ApplyEffect() {
        const float latency_ms = board_.latency_samples / per_ms_;
        engine_way_ = EngineWay();
        level_gain_ = LevelGain(patch_.level_db);
        // The engine's way with the effect off: the dry sound stays in the engine, at full level (FollowRelays) -
        // unless "off" is a true bypass, where the relays drop and the jacks are joined.
        engine_off_ = engine_way_ && !effect_on_ && settings_.bypass != BypassMode::TrueBypass;
        // An analogue way that cannot play the patch takes the engine's all the same - but not when "always
        // analogue" is asked for.
        const bool analogue_cannot = settings_.dry != DryPath::Analogue && NeedsDigitalDry(patch_, latency_ms);
        wants_digital_ = engine_off_ || (effect_on_ && patch_.direct_level > 0.0f && (engine_way_ || analogue_cannot));
        const DryPlan plan = wants_digital_ ? DryPlan{true, 1.0f} : PlanDry(patch_.direct_level, settings_.keep_balance);
        wet_boost_ = plan.wet_boost;
        OutputSetting setting;
        setting.relays_on = effect_on_ || settings_.bypass != BypassMode::TrueBypass;
        // Effect off lets the analogue dry sound through - on the analogue way; on the engine's it stays killed.
        setting.dry_kill = plan.kill_dry && (effect_on_ || engine_off_);
        setting.in_line = settings_.input_line;
        setting.out_line = settings_.output_line;
        output_.Want(setting);
        engine_.SetInputEnabled(effect_on_);
        if (change_ == Change::None) {
            engine_.SetOutputEnabled(effect_on_ || settings_.bypass == BypassMode::Trails);
        }
    }

    /// What the engine does about the dry sound follows the Kill Dry relay ITSELF, not the wish for it: the relay
    /// moves while the board is muted, and so then do the direct sound and the latency compensation.
    constexpr void FollowRelays(const OutputPins& output) {
        digital_now_ = wants_digital_ && output.setting.dry_kill;
        // The engine's way with the effect off: the dry sound at full level and in the middle - the input as it came.
        engine_.SetDirect(digital_now_, engine_off_ ? 10.0f : patch_.direct_level, engine_off_ ? 0.0f : patch_.direct_pan);
        // Dry and wet through the same converters: nothing to compensate. On the engine's way that holds for every
        // patch, also one without a dry sound - its echoes then keep their time when the effect goes off and on again.
        const bool same_way = digital_now_ || (engine_way_ && output.setting.dry_kill);
        engine_.SetLatencyCompensation(same_way ? 0.0f : board_.latency_samples);
        // LEVEL turns the output while the effect is on and all of the sound comes out of the engine (LevelGain).
        const bool levelled = output.setting.dry_kill && !engine_off_;
        engine_.SetOutput(board_.wet_trim * (digital_now_ ? 1.0f : wet_boost_) * (levelled ? level_gain_ : 1.0f),
                          output.setting.out_line ? board_.ceiling_line : board_.ceiling_instrument);
    }

    // ---- lamps ---------------------------------------------------------------------------------------------------------------
    constexpr void Lamps(PinsOut& out) {
        // 1: the effect is on. In the tap mode it winks to say so.
        out.lamp[0] = tap_mode_ ? (now_ms_ % 500) < 400 : effect_on_;
        // 2: in the tap mode, the tempo of the chosen band: a short flash at the start of every delay time.
        const float time_ms = patch_.band[selected_].time_ms;
        if (time_ms >= 100.0f && now_ms_ - tempo_lit_ms_ >= static_cast<std::uint32_t>(time_ms)) {
            tempo_lit_ms_ = now_ms_;
        }
        out.lamp[1] = tap_mode_ && time_ms >= 100.0f && now_ms_ - tempo_lit_ms_ < 40;
        // 3: the loop. Standby: flashing; recording and overdub: lit; playing: lit with a short gap.
        switch (engine_.loop_state()) {
            case LoopState::Armed:     out.lamp[2] = (now_ms_ % 250) < 125;  break;
            case LoopState::Recording:
            case LoopState::Overdub:   out.lamp[2] = true;                   break;
            case LoopState::Playing:   out.lamp[2] = (now_ms_ % 1000) < 900; break;
            default:                   out.lamp[2] = false;                  break;
        }
    }

    Engine engine_;
    OutputStage output_;
    Footswitch switch_[3];
    Encoder encoder_[2];
    Footswitch push_[2];                            // the encoders' own switches
    TapTempo tap_;
    Queue<Request, 16, Count> requests_;
    Board board_;
    Settings settings_;
    ControlSetting controls_[kControlSettings];
    const Patch* patches_ = nullptr;
    int patch_count_ = 0;
    int patch_index_ = 0;                           // the patch that plays ...
    int wanted_patch_ = 0;                          // ... and the one that was asked for last
    Patch patch_ = BlankPatch();                    // a copy of what the engine plays, with every change made to it
    Change change_ = Change::None;
    bool effect_on_ = true;
    bool tap_mode_ = false;
    bool wants_digital_ = false;
    bool digital_now_ = false;
    bool engine_way_ = false;                       // the patch's dry sound takes the engine's way in this mode ...
    bool engine_off_ = false;                       // ... and the effect is off: the dry sound stays there, x1
    int selected_ = 0;                              // the band chosen in the tap mode: always the head of a group
    float wet_boost_ = 1.0f;
    float level_gain_ = 1.0f;                       // LEVEL of the patch that plays
    int control_clicks_ = 0;                        // the assignable controller: 0..kControlClicks
    float per_ms_ = 48.0f;
    std::uint32_t whole_ms_ = 48;                   // samples in a millisecond, as a whole number
    std::uint32_t now_ = 0;
    std::uint32_t since_ms_ = 0;
    std::uint32_t now_ms_ = 0;
    std::uint32_t tempo_lit_ms_ = 0;
    Status status_;
    Count status_written_{};
};

using Pedal = BasicPedal<>;

}  // namespace ud
