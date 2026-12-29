// MultiTap Delay - the delay engine: eight Effect Bands as the Yamaha UD-Stomp's manual describes them.
//
//   pedal input --EFFECT LEVEL--+--> band with CONNECT "in"
//                               |
//   one band (or one GROUP of neighbouring bands sharing a delay line):
//
//        arriving --SW1--(+)--> HCF --> LCF --> [ delay line, as long as the group's TIME ] --+
//                         ^                          |             |                          |
//                         +---- FEEDBACK <-----------+ at TIME     | at TAP % of TIME, one    |
//                                                                  v tap for every band       |
//                                              PHASE --> LEVEL --> PAN --> left / right mix
//        the band's output for another band's CONNECT = arriving + its tap at its LEVEL
//        (see kConnectAfterLevel in ud_scales.h)
//
//   left / right mix --wet on/off--(+)--> output gain --> ceiling --> the DAC
//                                   ^
//   left / right input --DIRECT LEVEL, DIRECT PAN (only when the dry sound is to go through the engine)
//
// - The filters stand where the loop is written, so the first repeat is filtered too (manual, p. 14). Both are
//   of one pole and stand where the original's stand; with the high cut comes the original's shelf of -3 dB.
// - SPEED, DEPTH and WAVE move each band's own tap around its place; the head band's modulation also moves the
//   feedback point. How far, is a share of the delay the band is heard at (ud_scales.h): no sweep reaches "no
//   delay". A saw does not jump back: it goes back in 1/32 of its turn, as the original's does.
// - The modulation of a band runs on when a patch is loaded: it starts when the power comes on and from then on
//   only stands still while its SPEED is too low to move it (under 1.3), to go on from where it stopped. A band
//   that is stopped stays where it stopped, with its DEPTH; a patch that is recalled puts the bands it stops with
//   their DEPTH up at the start of their turn, where they rest on TIME (scale::kRecallRestsStoppedBands).
// - A tap that nothing moves is read on a whole sample: its repeats are exact copies.
// - The engine has no hardware in it. It is written so that the compiler itself can run it (constexpr):
//   the tests in firmware/tests are evaluated while they compile, with the Daisy toolchain alone.
//
// All patch values are in the original's units (ud_types.h); what they mean is in ud_scales.h.
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "ud_scales.h"
#include "ud_types.h"

namespace ud {

/// Delay memory of one band and the part of it kept free above the longest delay time. The original has
/// 32768 samples a band at 44.1 kHz and stops 2048 samples short: 696 ms for one band, 5890 ms for eight.
constexpr float kSegmentMs = 32768.0f * 1000.0f / 44100.0f;
constexpr float kMarginMs = 2048.0f * 1000.0f / 44100.0f;

/// Samples of delay memory the engine wants at a sample rate (for all eight bands).
constexpr std::size_t MemorySamples(float sample_rate) {
    const float one_band = kSegmentMs * (sample_rate / 1000.0f);
    return (static_cast<std::size_t>(one_band) + 1) * kBands;
}

enum class LoopState : std::uint8_t { Off, Armed, Recording, Playing, Overdub };

class Engine {
  public:
    constexpr Engine() = default;

    /// `memory` holds `memory_samples` floats and stays the caller's (on the Daisy: a buffer in SDRAM).
    constexpr void Init(float sample_rate, float* memory, std::size_t memory_samples) {
        sample_rate_ = sample_rate;
        per_ms_ = sample_rate / 1000.0f;            // 48 exactly at 48 kHz: 250 ms is 12000 samples, not 12000.0001
        memory_ = memory;
        segment_ = memory_samples / kBands;
        std::size_t margin = static_cast<std::size_t>(kMarginMs * per_ms_) + 1;
        if (margin > segment_ / 2) {
            margin = segment_ / 2;
        }
        margin_ = margin < 8 ? 8 : margin;
        gain_step_ = Step(0.005f);
        gate_pace_ = 1.0f / (kGateMs * per_ms_);
        time_step_ = Step(0.040f);
        depth_step_ = Step(0.020f);
        depth_less_ = scale::kDepthLessMs * per_ms_;
        depth_reach_ = scale::kDepthReachMs * per_ms_;
        const double shelf_pole = scale::CutTangent(scale::kHighShelfPoleHz, sample_rate);
        const double shelf_zero = scale::CutTangent(scale::kHighShelfZeroHz, sample_rate);
        shelf_share_ = static_cast<float>(shelf_pole / (1.0 + shelf_pole));
        shelf_passes_ = static_cast<float>(shelf_pole / shelf_zero);    // 1 at a rate too low to hold the shelf
        for (int index = 0; index < kBands; ++index) {
            bands_[index].phase = 0;                // the power comes on: every modulation at the start of its turn
            rate_hz_[index] = 0.0f;                 // ... at the pace of its SPEED
        }
        effect_.Snap(1.0f);
        input_gate_.Snap(1.0f);
        output_gate_.Snap(1.0f);
        wet_gain_.Snap(1.0f);
        direct_left_.Snap(0.0f);
        direct_right_.Snap(0.0f);
        started_ = false;
        halted_ = false;
        memory_clean_ = false;                      // nobody knows what the memory holds when the power comes on
        patch_ = BlankPatch();
        Rebuild(true);
    }

    // ---- the patch -----------------------------------------------------------------------------------------

    /// Loads a patch. With `clear` the delay memory is emptied and nothing glides; without, the sound in the
    /// delays goes on.
    ///
    /// Emptying all of the memory at once takes milliseconds - too long for the audio interrupt. While the pedal
    /// plays, a patch is therefore changed in steps:
    ///   1. SetOutputEnabled(false), and wait for OutputClosed(): the wet sound has faded out;
    ///   2. Halt(), and wait for Emptied(): the delays stand still and are emptied a slice with every sample;
    ///   3. SetPatch(patch) - which now finds the memory empty and returns at once - and SetOutputEnabled(true).
    /// The direct sound (SetDirect) plays on through all of it.
    constexpr void SetPatch(const Patch& patch, bool clear = true) {
        patch_ = patch;
        loop_state_ = LoopState::Off;
        halted_ = false;
        Rebuild(clear);
    }

    constexpr void Halt() {
        halted_ = true;
        empty_from_ = memory_clean_ ? segment_ * kBands : 0;
    }
    constexpr bool Emptied() const { return halted_ && empty_from_ >= segment_ * kBands; }

    /// One band edited while the sound goes on. `band` is 0..7. A change of GROUP empties the bands involved.
    /// Without `rebuild` the band is only kept: more bands follow, and the lines are worked out with the last of them
    /// (an editor's: the plug-in's Morph changes every band at once; the firmware always rebuilds).
    constexpr void SetBand(int band, const BandParams& params, bool rebuild = true) {
        if (band >= 0 && band < kBands) {
            patch_.band[band] = params;
            if (rebuild) {
                Rebuild(false);
            }
        }
    }

    constexpr void SetEffectLevel(float level) {
        patch_.effect_level = level;
        effect_.target = scale::LevelToGain(level);
    }

    /// DELAY TIME of the group that `band` belongs to, in milliseconds (tap tempo, a knob). The time glides.
    constexpr void SetTimeMs(int band, float time_ms) {
        if (band >= 0 && band < kBands) {
            patch_.band[groups_[bands_[band].group].first].time_ms = time_ms;
            Rebuild(false);
        }
    }

    /// The manual's TIME controller: 0..1 of the stored delay time, without changing the stored value.
    constexpr void SetTimeScale(int band, float fraction) {
        if (band >= 0 && band < kBands) {
            Group& group = groups_[bands_[band].group];
            group.time_scale = scale::Clamp(fraction, 0.0f, 1.0f);
            SetGroupTime(group);
        }
    }

    constexpr const Patch& patch() const { return patch_; }

    // ---- the pedal around the engine -----------------------------------------------------------------------

    /// What the converters and the block size add to the wet path, in samples. Every tap is read that much
    /// earlier, so that a delay of TIME is TIME behind the ANALOGUE dry sound. The feedback loop is not touched.
    constexpr void SetLatencyCompensation(float samples) { latency_ = samples < 0.0f ? 0.0f : samples; }

    /// The modulation of `band` turns `hz` times a second instead of at its SPEED's pace; 0: at its SPEED's again. Not
    /// the original's: an editor's tempo sync (the VST3 plug-in's), exact where SPEED has steps of 0.042 Hz. It stays
    /// through patches until it is set back to 0; bands that follow `band` (SYNC) follow it at that pace.
    constexpr void SetModulationRate(int band, float hz) {
        if (band < 0 || band >= kBands) {
            return;
        }
        rate_hz_[band] = hz > 0.0f ? hz : 0.0f;
        for (int index = 0; index < kBands; ++index) {
            Pace(index);
        }
    }

    /// Where the modulation of `band` stands in its turn, 0 up to 1 - for an editor that keeps it in step with the bars
    /// of a song. Bands that follow it come along.
    constexpr void SetModulationPhase(int band, float turns) {
        if (band < 0 || band >= kBands) {
            return;
        }
        const float within = turns - static_cast<float>(static_cast<int>(turns));
        bands_[band].phase = Turns(static_cast<double>(within < 0.0f ? within + 1.0f : within));
    }

    /// Gain of the wet mix on its way to the converter, and the level it may not exceed (1 = full scale).
    /// The gain glides; the ceiling is a property of the hardware and is set once.
    constexpr void SetOutput(float gain, float ceiling) {
        wet_gain_.target = gain;
        if (!started_) {
            wet_gain_.Snap(gain);
        }
        ceiling_ = ceiling;
    }

    /// False: the wet output fades to silence in 5 ms while the delays go on working. For "effect off" without
    /// trails, and around a change of patch. OutputClosed() tells when the fade is done.
    constexpr void SetOutputEnabled(bool enabled) { output_gate_.target = enabled ? 1.0f : 0.0f; }
    constexpr bool OutputClosed() const { return output_gate_.value == 0.0f; }

    /// The dry sound through the engine ("digital dry"), as in the original: the left input goes to the left
    /// output and the right to the right, at DIRECT LEVEL (0..10) and DIRECT PAN (-10..+10). For the patches that
    /// an analogue dry path cannot play (a tap nearer to the dry sound than the converters' delay; DIRECT PAN).
    /// The board's own dry path has to be switched off then (Kill Dry), and no latency is to be compensated:
    /// dry and wet take the same way. `on` false fades the direct sound out.
    constexpr void SetDirect(bool on, float level, float pan) {
        const float gain = on ? scale::LevelToGain(level) : 0.0f;
        direct_left_.target = gain * scale::PanToLeft(pan);
        direct_right_.target = gain * scale::PanToRight(pan);
    }

    /// False: the bands that listen to the pedal's input hear nothing, what is in the delays rings out
    /// ("buffered bypass with trails").
    constexpr void SetInputEnabled(bool enabled) { input_gate_.target = enabled ? 1.0f : 0.0f; }

    constexpr void Clear() {
        for (int index = 0; index < group_count_; ++index) {
            ClearGroup(groups_[index]);
        }
    }

    // ---- audio ---------------------------------------------------------------------------------------------

    /// One block. The two inputs are mixed to mono for the bands (with one cable in, the pedal's jacks put the
    /// same signal on both); the outputs carry the wet sound, and the direct sound when SetDirect asks for it.
    /// The optional monitor weights the audible sum only, never the delay network. The default
    /// instantiation used on the pedal contains neither monitor state nor extra arithmetic.
    template <class Monitor = std::nullptr_t>
    constexpr void Process(const float* in_left, const float* in_right, float* out_left, float* out_right,
                           std::size_t count, Monitor monitor = nullptr) {
        for (std::size_t n = 0; n < count; ++n) {
            if constexpr (!std::is_same_v<Monitor, std::nullptr_t>) {
                monitor->Advance();
            }
            float left = 0.0f;
            float right = 0.0f;
            if (halted_) {
                EmptySome(kEmptyASample);
            } else {
                const float input = 0.5f * (in_left[n] + in_right[n]) * effect_.Next(gain_step_, kLeastGain)
                                  * input_gate_.Next(0.0f, gate_pace_);
                AdvanceModulation();
                for (int index = 0; index < group_count_; ++index) {
                    ProcessGroup(groups_[order_[index]], input, left, right, monitor);
                }
                if (loop_state_ == LoopState::Recording) {
                    ++loop_samples_;
                }
            }
            // What is switched on and off moves in a straight line (a step of nothing but its slowest pace):
            // it is there, or gone, after 5 ms exactly.
            const float gate = output_gate_.Next(0.0f, gate_pace_);
            const float gain = wet_gain_.Next(gain_step_, kLeastGain);
            float dry_l = in_left[n] * direct_left_.Next(0.0f, gate_pace_);
            float dry_r = in_right[n] * direct_right_.Next(0.0f, gate_pace_);
            if constexpr (!std::is_same_v<Monitor, std::nullptr_t>) {
                dry_l *= monitor->Direct();
                dry_r *= monitor->Direct();
            }
            left = left * gate + dry_l;
            right = right * gate + dry_r;
            out_left[n] = Saturate(left * gain, 0.75f * ceiling_, ceiling_);
            out_right[n] = Saturate(right * gain, 0.75f * ceiling_, ceiling_);
        }
        started_ = true;
    }

    // ---- loop sampling (manual, p. 22) -----------------------------------------------------------------------

    /// Standby: the group headed by `band` gets its longest time, takes no input and is emptied.
    constexpr bool LoopArm(int band) {
        if (band < 0 || band >= kBands || groups_[bands_[band].group].first != band) {
            return false;
        }
        loop_band_ = band;
        loop_state_ = LoopState::Armed;
        BandParams& head = patch_.band[band];
        head.on = true;
        head.input_on = false;
        head.tap = 100.0f;
        head.time_ms = MaxTimeMs(band);
        Rebuild(false);
        Group& group = groups_[bands_[band].group];
        group.time.Snap(group.time.target);
        group.input_gain.Snap(0.0f);
        ClearGroup(group);
        return true;
    }

    /// The footswitch held: record. Released: the phrase repeats, as long as the switch was held.
    constexpr void LoopRecord(bool held) {
        if (held && loop_state_ == LoopState::Armed) {
            patch_.band[loop_band_].input_on = true;
            groups_[bands_[loop_band_].group].input_gain.target = 1.0f;
            loop_samples_ = 0;
            loop_state_ = LoopState::Recording;
        } else if (!held && loop_state_ == LoopState::Recording) {
            Group& group = groups_[bands_[loop_band_].group];
            BandParams& head = patch_.band[loop_band_];
            head.input_on = false;
            group.input_gain.target = 0.0f;
            if (loop_samples_ == 0 || static_cast<float>(loop_samples_) > group.max_time) {
                ClearGroup(group);                       // longer than the memory: the sample is ignored
                loop_state_ = LoopState::Armed;
                return;
            }
            head.time_ms = static_cast<float>(loop_samples_) / per_ms_;
            head.feedback = 10.0f;
            loop_state_ = LoopState::Playing;       // from here the group's time is the count itself
            group.time.Snap(static_cast<float>(loop_samples_));
            group.feedback.Snap(1.0f);
        }
    }

    /// Adds what is played to the loop while on.
    constexpr void LoopOverdub(bool on) {
        if (loop_state_ == LoopState::Playing || loop_state_ == LoopState::Overdub) {
            patch_.band[loop_band_].input_on = on;
            groups_[bands_[loop_band_].group].input_gain.target = on ? 1.0f : 0.0f;
            loop_state_ = on ? LoopState::Overdub : LoopState::Playing;
        }
    }

    /// Empties the loop and waits for the next recording.
    constexpr void LoopClear() {
        if (loop_state_ != LoopState::Off) {
            LoopArm(loop_band_);
        }
    }

    constexpr LoopState loop_state() const { return loop_state_; }

    // ---- what the display and the tests ask ------------------------------------------------------------------

    /// Longest DELAY TIME of the group that `band` belongs to: 696 ms alone, 5890 ms for eight bands.
    constexpr float MaxTimeMs(int band) const {
        return groups_[bands_[band].group].max_time / per_ms_;
    }
    constexpr int GroupCount() const { return group_count_; }
    constexpr int GroupOf(int band) const { return bands_[band].group; }
    constexpr int GroupHead(int band) const { return groups_[bands_[band].group].first; }
    /// True when the patch connected bands in a ring; the ring was opened by giving a band the pedal's input.
    constexpr bool RoutingWasOpened() const { return routing_opened_; }
    /// Where the band's tap was read for the last sample, in samples behind the write point; and where the
    /// loop of its group was read. A double, to show fractions that a float of this size cannot hold.
    constexpr double TapDelay(int band) const { return AsSamples(bands_[band].last_tap); }
    constexpr double FeedbackDelay(int band) const { return AsSamples(groups_[bands_[band].group].last_loop); }
    /// Where the band's modulation is in its turn, 0..1.
    constexpr float ModulationPhase(int band) const { return AsTurns(bands_[band].phase); }
    /// Follows SYNC from band to band to the one that runs on its own. -1: `band` runs on its own.
    static constexpr int SyncRoot(const Patch& patch, int band) {
        int at = band;
        for (int hop = 0; hop < kBands; ++hop) {
            const int wanted = static_cast<int>(patch.band[at].sync) - 1;
            if (wanted < 0 || wanted >= kBands || wanted == at) {
                return at == band ? -1 : at;
            }
            at = wanted;
        }
        return -1;                                  // a ring of syncs: nobody leads
    }
    /// Read-only waveform preview for editors. Turns are in [0,1), as for ModulationPhase.
    static constexpr float ModulationShape(Wave wave, float turns) { return WaveAt(wave, turns); }
    constexpr float sample_rate() const { return sample_rate_; }

  private:
    /// A value on its way to its target: a fraction `step` of what is left each sample, but never less than
    /// `least`. Without that floor a float stops short of the target for good (the last steps are smaller than
    /// it can resolve); with it the value ARRIVES, exactly, after a time that is known.
    struct Smooth {
        float value = 0.0f;
        float target = 0.0f;
        constexpr void Snap(float to) {
            value = to;
            target = to;
        }
        constexpr float Next(float step, float least) {
            const float to_go = target - value;
            if (to_go != 0.0f) {
                const float move = step * to_go;
                if (move >= least || move <= -least) {
                    value += move;
                } else if (to_go > least) {
                    value += least;
                } else if (to_go < -least) {
                    value -= least;
                } else {
                    value = target;
                }
            }
            return value;
        }
    };

    /// A place in a delay line: whole samples behind the write point and the fraction beyond them.
    struct Position {
        std::size_t whole = 0;
        float fraction = 0.0f;
    };

    static constexpr double AsSamples(Position at) { return static_cast<double>(at.whole) + static_cast<double>(at.fraction); }

    struct Band {
        bool on = false;
        int group = 0;
        float tap_fraction = 1.0f;
        float sign = 1.0f;
        Wave wave = Wave::Sine;
        int follows = -1;             // the band whose modulation phase this one follows, -1: its own
        std::uint32_t phase_offset = 0;   // the phase is a counter: a full turn is 2^32, it wraps by itself
        std::uint32_t phase_step = 0;     // a sample
        std::uint32_t phase = 0;
        float wave_now = 0.0f;        // -1..1
        bool runs = false;            // its modulation turns: its SPEED - or that of the band it follows - moves it
        bool still = true;            // nothing moves the tap: DEPTH 0, or the modulation stands and DEPTH has settled
        Smooth share;                 // DEPTH: how far the delay moves each way, as a share of the delay it is heard at
        float share_now = 0.0f;
        Smooth gain_left;
        Smooth gain_right;
        float send = 0.0f;            // this band's output for another band's CONNECT
        Position last_tap;
    };

    struct Group {
        int first = 0;
        int last = 0;
        bool running = false;         // a band of it is on
        int source = -1;              // the band it listens to, -1: the pedal's input
        std::size_t offset = 0;       // its part of the memory
        std::size_t length = 0;
        std::size_t cursor = 0;       // where the current sample is written
        float max_time = 0.0f;        // samples
        float time_scale = 1.0f;
        Smooth time;                  // samples
        Smooth feedback;
        Smooth input_gain;
        bool high_cut_on = false;
        bool low_cut_on = false;
        float high_cut_share = 0.0f;  // of each filter: tangent / (1 + tangent), see OnePole
        float low_cut_share = 0.0f;
        float high_cut_state = 0.0f;
        float shelf_state = 0.0f;
        float low_cut_state = 0.0f;
        Position last_loop;
        std::size_t unflushed = 0;    // samples of the line that may still hold sound
    };

    static constexpr float kLoopKnee = 1.0f;        // the loop is linear up to full scale ...
    static constexpr float kLoopCeiling = 2.0f;     // ... and can never hold more than twice that
    static constexpr float kSilent = 1.0e-4f;
    // The slowest a value may still move in one sample on the last stretch to its target (see Smooth).
    static constexpr float kLeastGain = 1.0e-6f;            // -120 dB a sample
    static constexpr float kLeastTime = 1.0f / 16.0f;       // samples: a float holds 5.9 s at 48 kHz to 1/32
    static constexpr float kLeastShare = 1.0e-6f;           // of a delay: a thousandth of a sample at the longest sweep
    static constexpr float kGateMs = 5.0f;                  // wet output, input and direct sound: on or off in this time
    // While halted for a change of patch: samples of memory emptied with each sample played. 256 make 1 kB a
    // sample; the whole memory (285 328 samples at 48 kHz) is empty after 23 ms.
    static constexpr std::size_t kEmptyASample = 256;
    static constexpr double kTurn = 4294967296.0;           // 2^32

    /// Turns as a count of the phase counter; whole turns drop out.
    static constexpr std::uint32_t Turns(double turns) {
        const double within = turns - static_cast<double>(static_cast<long long>(turns));
        return within <= 0.0 ? 0u : static_cast<std::uint32_t>(within * kTurn);
    }
    /// The phase counter as turns, 0 up to but not including 1.
    static constexpr float AsTurns(std::uint32_t phase) {
        return static_cast<float>(phase >> 8) * (1.0f / 16777216.0f);
    }

    constexpr float Step(float seconds) const {
        return static_cast<float>(1.0 - scale::Exp(-1.0 / static_cast<double>(seconds * sample_rate_)));
    }

    /// Linear up to `knee`, then bending towards `ceiling`, which it never reaches.
    static constexpr float Saturate(float value, float knee, float ceiling) {
        const float size = value < 0.0f ? -value : value;
        if (size <= knee) {
            return value;
        }
        const float room = ceiling - knee;
        const float over = size - knee;
        const float bent = knee + room * over / (over + room);
        return value < 0.0f ? -bent : bent;
    }

    /// sin(2 pi phase) for phase 0..1, good to 2e-4.
    static constexpr float SineOfTurns(float phase) {
        const float x = phase < 0.25f ? phase : (phase < 0.75f ? 0.5f - phase : phase - 1.0f);
        const float x2 = x * x;
        return x * (6.2831853f + x2 * (-41.341702f + x2 * (81.605249f - 76.705860f * x2)));
    }

    /// A saw as the original's is (measured): no jump. For 31/32 of the turn the delay runs one way, in the
    /// 1/32 around the middle of the turn it runs back - 31 times as fast. -1..1, falling on the slow part.
    static constexpr float SawOfTurns(float phase) {
        const float slow = 1.0f - scale::kSawBack;          // the slow part of the turn, in two halves
        const float turn_back = 0.5f * slow;
        if (phase < turn_back) {
            return -phase / turn_back;                      // 0 down to -1
        }
        if (phase < turn_back + scale::kSawBack) {
            return (phase - turn_back) * (2.0f / scale::kSawBack) - 1.0f;      // back up to +1
        }
        return (1.0f - phase) / turn_back;                  // +1 down to 0
    }

    /// The wave as a deviation of the DELAY, -1..1. The manual names the saws by what the pitch does.
    /// Every wave is 0 at the start of its turn, where it stands when the power comes on.
    static constexpr float WaveAt(Wave wave, float phase) {
        switch (wave) {
            case Wave::Triangle:
                return phase < 0.25f ? 4.0f * phase : (phase < 0.75f ? 2.0f - 4.0f * phase : 4.0f * phase - 4.0f);
            case Wave::SawUp:
                return SawOfTurns(phase);           // the delay shrinks: the pitch is raised
            case Wave::SawDown:
                return -SawOfTurns(phase);          // the delay grows: the pitch is lowered
            default:
                return SineOfTurns(phase);
        }
    }

    /// A filter of one pole, worked out with the trapezoid rule: 3 dB down exactly where its tangent puts it, and
    /// nothing lost in what it passes. Returns the low part of `in`; the high part is `in` less that.
    /// `share` is tangent / (1 + tangent), tangent as scale::CutTangent gives it.
    static constexpr float OnePole(float in, float share, float& state) {
        const float step = (in - state) * share;
        const float low = state + step;
        state = low + step;
        return low;
    }

    constexpr void ClearGroup(Group& group) {
        if (!memory_clean_) {
            for (std::size_t index = 0; index < group.length; ++index) {
                memory_[group.offset + index] = 0.0f;
            }
        }
        group.high_cut_state = 0.0f;
        group.shelf_state = 0.0f;
        group.low_cut_state = 0.0f;
        group.unflushed = 0;
    }

    /// The next `samples` of the memory are emptied (while the engine is halted).
    constexpr void EmptySome(std::size_t samples) {
        const std::size_t total = segment_ * kBands;
        if (memory_ == nullptr) {
            empty_from_ = total;
        }
        for (std::size_t n = 0; n < samples && empty_from_ < total; ++n) {
            memory_[empty_from_++] = 0.0f;
        }
        if (empty_from_ >= total) {
            memory_clean_ = true;
        }
    }

    /// The sample written `back` samples before the current one.
    constexpr float At(const Group& group, std::size_t back) const {
        const std::size_t index = group.cursor >= back ? group.cursor - back : group.cursor + group.length - back;
        return memory_[group.offset + index];
    }

    /// The line at a place behind the current sample. `newest` is the youngest sample that exists:
    /// 1 before the current sample is written, 0 after.
    constexpr float Read(const Group& group, Position at, std::size_t newest) const {
        const float y0 = At(group, at.whole);
        if (at.fraction == 0.0f) {
            return y0;
        }
        const float y1 = At(group, at.whole + 1);
        if (at.whole < newest + 1) {
            return y0 + at.fraction * (y1 - y0);    // too close to the write point for four points
        }
        const float before = At(group, at.whole - 1);
        const float y2 = At(group, at.whole + 2);
        const float c1 = 0.5f * (y1 - before);
        const float c2 = before - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
        const float c3 = 0.5f * (y2 - before) + 1.5f * (y0 - y1);
        return ((c3 * at.fraction + c2) * at.fraction + c1) * at.fraction + y0;
    }

    /// Where a band reads: `base` samples of delay, moved by `sweep` samples times the band's `wave`, and never
    /// nearer to the write point than `lowest`.
    /// - The sweep is centred on `base` and, being a share of the delay, stays behind "now" by itself. What latency
    ///   compensation then asks for before `lowest` is cut off there.
    /// - `standing`: nothing moves the place. It is read on the nearest whole sample: nothing is interpolated,
    ///   a repeat is an exact copy and FEEDBACK 10.0 loses nothing however long it runs. At most 10 us off.
    /// - The modulation is added to the fraction alone. A float holds a delay of 300 ms at 48 kHz only to a
    ///   thousandth of a sample, and five seconds to a 64th: a sweep in such steps is heard as noise on high notes.
    ///   The fraction by itself is a small number: with a chorus's sweep of 70 samples added it keeps a hundred-
    ///   thousandth of a sample, with the deepest sweep there is (2200 samples at 48 kHz) a quarter of a thousandth.
    static constexpr Position Place(float base, float sweep, float wave, bool standing, std::size_t lowest, std::size_t highest) {
        long whole = static_cast<long>(base);
        if (static_cast<float>(whole) > base) {
            --whole;                                // towards minus infinity: latency compensation may ask for
        }                                           // a place before "now"
        const float moved = (base - static_cast<float>(whole)) + sweep * wave;
        long steps = static_cast<long>(moved);
        if (static_cast<float>(steps) > moved) {
            --steps;
        }
        whole += steps;
        float fraction = moved - static_cast<float>(steps);
        if (standing) {
            whole += fraction >= 0.5f ? 1 : 0;
            fraction = 0.0f;
        } else if (fraction >= 1.0f) {              // a hair under a whole sample, rounded up
            whole += 1;
            fraction = 0.0f;
        }
        if (whole < static_cast<long>(lowest)) {
            return Position{lowest, 0.0f};
        }
        if (whole >= static_cast<long>(highest)) {
            return Position{highest, 0.0f};
        }
        return Position{static_cast<std::size_t>(whole), fraction};
    }

    /// How much of a delay of `samples` DEPTH can take: all of it but one of the original's samples, and of no more
    /// than 2048 of them (scale::DepthReachMs).
    constexpr float Reach(float samples) const {
        const float reach = samples - depth_less_;
        return reach < 0.0f ? 0.0f : (reach > depth_reach_ ? depth_reach_ : reach);
    }

    /// The line where the band's modulation has moved `base` to - by its share of `heard`, the delay it is heard at;
    /// `where` gets that place. `lowest` is the youngest sample that may be read (see Read).
    constexpr float ReadMoved(const Group& group, float base, float heard, const Band& band, bool settled, std::size_t lowest,
                              std::size_t highest, Position& where) const {
        where = Place(base, band.share_now * Reach(heard), band.wave_now, settled && band.still, lowest, highest);
        return Read(group, where, lowest);
    }

    /// The pace of a band's modulation: of its SPEED, in whole steps of the original's and in double (a float could not
    /// hold the pace of a slow modulation to better than a few percent) - or what SetModulationRate gave its root. A band
    /// that follows another has no pace of its own: it takes the other's phase.
    constexpr void Pace(int index) {
        Band& state = bands_[index];
        const int root = state.follows >= 0 ? state.follows : index;
        const int steps = scale::SpeedToSteps(patch_.band[root].speed);
        const float set_hz = rate_hz_[root];
        state.runs = steps > 0 || set_hz > 0.0f;
        const double hz = set_hz > 0.0f ? static_cast<double>(set_hz) : static_cast<double>(steps) * static_cast<double>(scale::kSpeedStepHz);
        state.phase_step = state.follows >= 0 ? 0u : Turns(hz / static_cast<double>(sample_rate_));
    }

    constexpr void AdvanceModulation() {
        for (int index = 0; index < kBands; ++index) {
            Band& band = bands_[index];
            if (band.follows < 0) {
                band.phase += band.phase_step;      // every band's counter runs, also while its DEPTH is 0
            }
        }
        for (int index = 0; index < kBands; ++index) {
            Band& band = bands_[index];
            if (band.follows >= 0) {
                band.phase = bands_[band.follows].phase + band.phase_offset;
            }
            // A band whose modulation is stopped keeps its place in the turn and, with it, the place its DEPTH has
            // moved it to: nothing moves it, and it is read as a band that stands.
            band.share_now = band.share.Next(depth_step_, kLeastShare);
            band.wave_now = band.share_now > 0.0f ? WaveAt(band.wave, AsTurns(band.phase)) : 0.0f;
            band.still = band.share_now == 0.0f || (!band.runs && band.share_now == band.share.target);
        }
    }

    template <class Monitor>
    constexpr void ProcessGroup(Group& group, float input, float& left, float& right, Monitor monitor) {
        const float arriving = group.source < 0 ? input : bands_[group.source].send;
        if (!group.running && !StillAudible(group)) {
            // Nothing of this group is on. It passes the input on, and its line takes silence instead of
            // standing still: switched on again, it holds only what really entered it that long ago.
            for (int index = group.first; index <= group.last; ++index) {
                bands_[index].send = arriving;
            }
            if (group.unflushed > 0) {
                memory_[group.offset + group.cursor] = 0.0f;
                group.cursor = group.cursor + 1 == group.length ? 0 : group.cursor + 1;
                --group.unflushed;
                group.high_cut_state = 0.0f;
                group.shelf_state = 0.0f;
                group.low_cut_state = 0.0f;
            }
            return;
        }
        group.unflushed = group.length;
        memory_clean_ = false;
        const float time = group.time.Next(time_step_, kLeastTime);
        const bool settled = time == group.time.target;
        const std::size_t highest = group.length - 3;

        // The loop is read where the head band's modulation has moved TIME to: as a band heard at TIME is moved.
        const float returning = ReadMoved(group, time, time, bands_[group.first], settled, 1, highest, group.last_loop);
        float written = arriving * group.input_gain.Next(gain_step_, kLeastGain)
                      + group.feedback.Next(gain_step_, kLeastGain) * returning;
        if constexpr (!std::is_same_v<Monitor, std::nullptr_t>) {
            // The existing monitor is optional. Observe only the signal entering this line,
            // after the input switch and before feedback. Do not count a repeat as a new connection.
            monitor->ObserveLine(group.first, arriving * group.input_gain.value);
        }
        if (group.high_cut_on) {
            written = OnePole(written, group.high_cut_share, group.high_cut_state);
            // The shelf that comes with the original's high cut: what is above its pole passes 3 dB down.
            const float below = OnePole(written, shelf_share_, group.shelf_state);
            written = below + shelf_passes_ * (written - below);
        }
        if (group.low_cut_on) {
            written -= OnePole(written, group.low_cut_share, group.low_cut_state);
        }
        written = Saturate(written, kLoopKnee, kLoopCeiling);
        memory_[group.offset + group.cursor] = written;

        for (int index = group.first; index <= group.last; ++index) {
            Band& band = bands_[index];
            const float gain_left = band.gain_left.Next(gain_step_, kLeastGain);
            const float gain_right = band.gain_right.Next(gain_step_, kLeastGain);
            float tapped = 0.0f;
            if (band.on || gain_left > kSilent || gain_right > kSilent) {
                const float heard = band.tap_fraction * time;
                tapped = ReadMoved(group, heard - latency_, heard, band, settled, 0, highest, band.last_tap) * band.sign;
                float audible = tapped;
                if constexpr (!std::is_same_v<Monitor, std::nullptr_t>) {
                    audible *= monitor->Tap(index);
                }
                left += audible * gain_left;
                right += audible * gain_right;
            }
            // LEVEL is the larger of the two output gains: PAN leaves one side at full level.
            const float passed_on = scale::kConnectAfterLevel ? (gain_left > gain_right ? gain_left : gain_right) : 1.0f;
            band.send = arriving + (band.on ? tapped * passed_on : 0.0f);
        }
        group.cursor = group.cursor + 1 == group.length ? 0 : group.cursor + 1;
    }

    /// A band switched off fades out over a few milliseconds; until then its group is still worked through.
    constexpr bool StillAudible(const Group& group) const {
        for (int index = group.first; index <= group.last; ++index) {
            if (bands_[index].gain_left.value > kSilent || bands_[index].gain_right.value > kSilent) {
                return true;
            }
        }
        return false;
    }

    constexpr void SetGroupTime(Group& group) {
        const bool looping = loop_state_ == LoopState::Playing || loop_state_ == LoopState::Overdub;
        if (looping && group.first == loop_band_) {
            group.time.target = static_cast<float>(loop_samples_);     // a whole number of samples: the loop
            return;                                                     // passes through unchanged
        }
        const float wanted = patch_.band[group.first].time_ms * per_ms_ * group.time_scale;
        group.time.target = wanted > group.max_time ? group.max_time : (wanted < 0.0f ? 0.0f : wanted);
    }


    /// Everything the audio loop needs, worked out from the patch. With `snap` nothing glides and the memory
    /// is emptied; without, only the groups whose extent changed are emptied.
    constexpr void Rebuild(bool snap) {
        // The groups: a band heads one when GROUP starts at itself; the bands up to its end belong to it.
        int count = 0;
        int band = 0;
        while (band < kBands) {
            const BandParams& params = patch_.band[band];
            const int last = GroupEnd(patch_, band);
            Group& group = groups_[count];
            const bool moved = snap || group.first != band || group.last != last || group.length == 0;
            group.first = band;
            group.last = last;
            group.offset = static_cast<std::size_t>(band) * segment_;
            group.length = static_cast<std::size_t>(last - band + 1) * segment_;
            group.max_time = group.length > margin_ ? static_cast<float>(group.length - margin_) : 0.0f;
            group.running = false;
            for (int member = band; member <= last; ++member) {
                bands_[member].group = count;
                group.running = group.running || patch_.band[member].on;
            }
            const int wanted = static_cast<int>(params.connect) - 1;
            group.source = (wanted < 0 || wanted >= kBands || (wanted >= band && wanted <= last)) ? -1 : wanted;
            SetGroupTime(group);
            group.feedback.target = scale::FeedbackToGain(params.feedback);
            group.input_gain.target = params.input_on ? 1.0f : 0.0f;
            group.high_cut_on = params.high_cut > 0.0f;
            group.low_cut_on = params.low_cut > 0.0f;
            group.high_cut_share = group.high_cut_on ? CutShare(scale::HighCutToHz(params.high_cut)) : 0.0f;
            group.low_cut_share = group.low_cut_on ? CutShare(scale::LowCutToHz(params.low_cut)) : 0.0f;
            if (moved) {
                group.cursor = 0;
                group.time_scale = 1.0f;
                SetGroupTime(group);
                group.time.Snap(group.time.target);
                group.feedback.Snap(group.feedback.target);
                group.input_gain.Snap(group.input_gain.target);
                if (memory_ != nullptr) {
                    ClearGroup(group);
                }
            }
            band = last + 1;
            ++count;
        }
        for (int index = count; index < kBands; ++index) {
            groups_[index].length = 0;              // not in use: emptied when it comes back
        }
        group_count_ = count;
        if (snap && memory_ != nullptr) {
            memory_clean_ = true;                   // every group was emptied, and together they are all of it
        }

        for (int index = 0; index < kBands; ++index) {
            const BandParams& params = patch_.band[index];
            Band& state = bands_[index];
            state.on = params.on;
            state.tap_fraction = scale::TapToFraction(params.tap);
            state.sign = params.phase_reverse ? -1.0f : 1.0f;
            state.wave = params.wave;
            state.follows = SyncRoot(patch_, index);
            state.phase_offset = state.follows >= 0 ? Turns(static_cast<double>(scale::SpeedToTurns(params.speed))) : 0u;
            Pace(index);
            // A band that is stopped keeps its place in the turn - the original's modulation goes on from where it
            // stopped, also from one patch to the next - and its DEPTH with it: it stays where it stopped (measured).
            state.share.target = scale::DepthToShare(params.depth);
            const float level = params.on ? scale::LevelToGain(params.level) : 0.0f;
            state.gain_left.target = level * scale::PanToLeft(params.pan);
            state.gain_right.target = level * scale::PanToRight(params.pan);
            if (snap) {
                state.wave_now = 0.0f;
                state.still = true;
                state.send = 0.0f;
                state.share.Snap(state.share.target);
                state.gain_left.Snap(state.gain_left.target);
                state.gain_right.Snap(state.gain_right.target);
            }
        }
        if (snap && scale::kRecallRestsStoppedBands) {
            // A patch is recalled. A band that it stops while it - or a band that follows it - has DEPTH begins at the
            // start of its turn: there every wave is 0 and the band rests on TIME ("Steel Drum", see ud_scales.h).
            for (int index = 0; index < kBands; ++index) {
                if (bands_[index].follows >= 0 || bands_[index].runs) {
                    continue;
                }
                bool moved = false;
                for (int other = 0; other < kBands; ++other) {
                    moved = moved || ((other == index || bands_[other].follows == index) && patch_.band[other].depth > 0.0f);
                }
                if (moved) {
                    bands_[index].phase = 0;
                }
            }
        }
        effect_.target = scale::LevelToGain(patch_.effect_level);
        if (snap) {
            effect_.Snap(effect_.target);
        }
        SortGroups();
    }

    /// What OnePole needs to stand where the original's filter stands at `hertz` of its law.
    constexpr float CutShare(float hertz) const {
        const double tangent = scale::CutTangent(hertz, sample_rate_);
        return static_cast<float>(tangent / (1.0 + tangent));
    }

    /// The order in which the groups are worked through: a group after the one it listens to.
    constexpr void SortGroups() {
        bool placed[kBands] = {};
        int count = 0;
        routing_opened_ = false;
        while (count < group_count_) {
            bool progress = false;
            for (int index = 0; index < group_count_; ++index) {
                if (placed[index]) {
                    continue;
                }
                const int source = groups_[index].source;
                if (source < 0 || placed[bands_[source].group]) {
                    placed[index] = true;
                    order_[count++] = index;
                    progress = true;
                }
            }
            if (!progress) {                        // a ring: open it at its lowest group
                for (int index = 0; index < group_count_; ++index) {
                    if (!placed[index]) {
                        groups_[index].source = -1;
                        routing_opened_ = true;
                        break;
                    }
                }
            }
        }
    }

    float sample_rate_ = 48000.0f;
    float rate_hz_[kBands] = {};                    // SetModulationRate: 0 - each band at its SPEED's pace
    float per_ms_ = 48.0f;                          // samples in a millisecond
    float* memory_ = nullptr;
    std::size_t segment_ = 0;
    std::size_t margin_ = 8;
    float gain_step_ = 1.0f;
    float gate_pace_ = 1.0f;
    float time_step_ = 1.0f;
    float depth_step_ = 1.0f;
    float depth_less_ = 0.0f;                       // DEPTH is a share of a delay less this, samples ...
    float depth_reach_ = 0.0f;                      // ... and of no more than this
    float shelf_share_ = 0.0f;                      // the shelf of the high cut: its pole, as OnePole takes it ...
    float shelf_passes_ = 1.0f;                     // ... and what passes above it
    float latency_ = 0.0f;
    float ceiling_ = 1.0f;
    bool started_ = false;                          // a block has been played: from then on the wet gain glides
    bool halted_ = false;                           // between Halt() and the next SetPatch(): the delays stand still
    bool memory_clean_ = false;                     // every sample of the memory is zero
    std::size_t empty_from_ = 0;                    // while halted: the memory is empty below this
    Smooth wet_gain_;
    Smooth output_gate_;
    Smooth direct_left_;
    Smooth direct_right_;
    Smooth effect_;
    Smooth input_gate_;
    Patch patch_ = BlankPatch();
    Band bands_[kBands] = {};
    Group groups_[kBands] = {};
    int order_[kBands] = {};
    int group_count_ = 0;
    bool routing_opened_ = false;
    LoopState loop_state_ = LoopState::Off;
    int loop_band_ = 0;
    std::uint32_t loop_samples_ = 0;
};

}  // namespace ud
