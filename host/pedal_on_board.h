// MultiTap Delay on the PC - the pedal on its board: ud::BasicPedal, and around it a model of what the board does
// to the sound. Not part of the firmware.
//
//   jack in --+------------------ dry sound, analogue: at once, x1 (x0.0045 with the Kill Dry relay) --+
//             |                                                                                       (+)--> MUTE --> jack out
//             +--> ADC --> the engine, block by block --> DAC: `latency` samples behind the dry sound --+
//
//   On the engine's way (the Live mode; the Patch mode for such patches) the Kill Dry relay is in for good and the
//   dry sound comes out of the engine, with the wet one.
//   relays dropped (effect off as true bypass): jack in --> jack out, nothing else
//
//   Without the board (BoardModel::board false): what the engine computes is what comes out - no analogue path, no
//   converters, no relays, no ceiling of the DAC. The pedal as the original UD-Stomp: the VST3 plug-in plays so.
//
// ud_host renders its WAV files through this, the VST3 plug-in (vst3\) plays through it in a DAW: one
// model, so that both give the very same samples (ud_host: --board none, for the plug-in's way).
//
// What the model leaves out: the converters' filters and noise, the tolerances of the analogue stages (the wet
// path has a gain of exactly 1) and their clipping, the relays' clicks. See hardware.h for what is still to be
// measured on the real board.
#pragma once

#include <cstddef>
#include <vector>

#include "../src/hardware.h"
#include "../src/pedal_patches.h"
#include "../src/ud_pedal.h"

namespace host {

/// What can be chosen about the board and the pedal's settings.
struct BoardModel {
    /// Samples (at 48 kHz) that ADC and DAC delay the wet sound, on top of the two blocks the firmware needs. Not
    /// measured for the TAC5242: its data sheet gives 13.8 with its low-latency filters and 34.3 with its linear-phase
    /// ones (hardware.h); 16 is an estimate. At another sample rate the same time is kept.
    int converter_delay = 16;
    /// The mode the pedal starts in (pedal_patches.h).
    ud::DryPath dry = ud::DryPath::Studio;
    /// What "effect off" means (the menu's setting). The firmware's default: trails.
    ud::BypassMode bypass = ud::BypassMode::Trails;
    /// False: no board around the pedal - see above. Use it with the Live mode: there is no analogue dry sound.
    bool board = true;
};

/// Samples the wet sound is behind the analogue dry sound, at a sample rate; without the board none.
inline int LatencySamples(float sample_rate, const BoardModel& model) {
    if (!model.board) {
        return 0;
    }
    const float at_48k = static_cast<float>(2 * hw::kBlockSize + model.converter_delay);
    return static_cast<int>(at_48k * sample_rate / hw::kSampleRate + 0.5f);
}

/// `Count`: ud::PlainCount when one thread does everything; std::atomic, the firmware's own, otherwise.
template <typename Count = std::atomic<std::uint32_t>>
class PedalOnBoard {
  public:
    static constexpr float kDryKilled = 0.0045f;    ///< what the Kill Dry relay leaves of the dry sound: -47 dB
    static constexpr float kMuted = 0.0016f;        ///< what MUTE leaves of everything: -56 dB

    /// The power comes on: the pedal starts with the patch at `place` of its list (pedal_patches.h), with the
    /// effect on - or off, as footswitch 1 leaves it, when `effect_on` is false - and is given a second of silence:
    /// the relays' sequence, the choice of the patch. False: it did not settle on them.
    /// `patches`: the list's patches as they are to be played - the factory's when none are given; otherwise
    /// `patch_count` of them (ud::kPedalPatchCount unless said), in the list's order, and they have to stay where
    /// they are (the VST3 plug-in hands over its own - the factory's and the user's, with what its window has edited).
    /// Takes memory: not for the audio thread.
    bool PowerUp(float sample_rate, int place, const BoardModel& model = BoardModel{}, bool effect_on = true,
                 const ud::Patch* patches = nullptr, int patch_count = ud::kPedalPatchCount) {
        const std::size_t block = static_cast<std::size_t>(hw::kBlockSize);
        latency_ = LatencySamples(sample_rate, model);
        board_ = model.board;
        rate_ = sample_rate;

        ud::Board board;
        board.wet_trim = 1.0f;                           // the model's wet path has a gain of exactly 1
        board.ceiling_instrument = model.board ? hw::kCeilingInstrument : kNoCeiling;
        board.ceiling_line = model.board ? hw::kCeilingLine : kNoCeiling;
        board.latency_samples = static_cast<float>(latency_);
        memory_.assign(ud::MemorySamples(sample_rate), 0.0f);
        pedal_.Init(sample_rate, memory_.data(), memory_.size(), patches != nullptr ? patches : ud::kPedalPatches.patch,
                    patches != nullptr ? patch_count : ud::kPedalPatchCount, board);
        ud::Request request;
        request.kind = ud::Request::Kind::SetSettings;
        request.settings.dry = model.dry;
        request.settings.bypass = model.bypass;
        pedal_.Ask(request);
        Select(place);
        if (!effect_on) {
            SetEffect(false);
        }

        std::vector<float> silence(block, 0.0f), dac_left(block), dac_right(block);
        for (int n = 0; n < static_cast<int>(sample_rate) / hw::kBlockSize; ++n) {
            levels_ = pedal_.Block(pins_, silence.data(), silence.data(), dac_left.data(), dac_right.data(), block);
        }
        late_left_.assign(static_cast<std::size_t>(latency_) + 1, 0.0f);
        late_right_.assign(late_left_.size(), 0.0f);
        late_at_ = 0;
        peak_ = 0.0f;
        const ud::Status now = pedal_.status();
        return now.patch == place && now.effect_on == effect_on && !now.changing_patch && !levels_.mute;
    }

    /// Silence for a while, as PowerUp gives it: for what was asked after the power came on to settle (glides,
    /// relays). Takes memory: not for the audio thread.
    void Rest(float seconds) {
        const std::size_t block = static_cast<std::size_t>(hw::kBlockSize);
        std::vector<float> silence(block, 0.0f), dac_left(block), dac_right(block);
        const int blocks = static_cast<int>(seconds * rate_) / hw::kBlockSize;
        for (int n = 0; n < blocks; ++n) {
            levels_ = pedal_.Block(pins_, silence.data(), silence.data(), dac_left.data(), dac_right.data(), block);
        }
    }

    /// Anything else the main loop of the firmware could ask (ud::Request). False: the queue is full, ask again later.
    bool Ask(const ud::Request& request) { return pedal_.Ask(request); }

    /// Another patch, by its place in the list. False: the pedal's queue is full, ask again later.
    bool Select(int place) {
        ud::Request request;
        request.kind = ud::Request::Kind::SelectPatch;
        request.number = place;
        return pedal_.Ask(request);
    }

    /// The effect on or off, as footswitch 1 switches it; what "off" means is the BoardModel's bypass mode. False:
    /// the pedal's queue is full, ask again later.
    bool SetEffect(bool on) {
        ud::Request request;
        request.kind = ud::Request::Kind::SetEffect;
        request.number = on ? 1 : 0;
        return pedal_.Ask(request);
    }

    /// Another mode, as MIDI bank select or encoder 1 held chooses it. False: the pedal's queue is full, ask again
    /// later.
    bool SelectMode(ud::DryPath mode) {
        ud::Request request;
        request.kind = ud::Request::Kind::SelectMode;
        request.number = static_cast<int>(mode);
        return pedal_.Ask(request);
    }

    /// Plays `frames` samples from jack to jack. The pedal works in blocks of hw::kBlockSize, as the firmware
    /// does; what is left over at the end is played as a shorter block. In and out may be the same memory.
    /// Nothing in here waits or takes memory: this is for the audio thread.
    template <class Monitor = std::nullptr_t>
    void Play(const float* in_left, const float* in_right, float* out_left, float* out_right,
              std::size_t frames, Monitor monitor = nullptr) {
        const std::size_t whole = static_cast<std::size_t>(hw::kBlockSize);
        float left_in[hw::kBlockSize], right_in[hw::kBlockSize], dac_left[hw::kBlockSize], dac_right[hw::kBlockSize];
        for (std::size_t start = 0; start < frames;) {
            const std::size_t block = frames - start < whole ? frames - start : whole;
            for (std::size_t n = 0; n < block; ++n) {
                left_in[n] = in_left[start + n];
                right_in[n] = in_right[start + n];
            }
            levels_ = pedal_.Block(pins_, left_in, right_in, dac_left, dac_right, block, monitor);
            if (!board_) {                                  // the engine's output is all there is
                for (std::size_t n = 0; n < block; ++n) {
                    out_left[start + n] = dac_left[n];
                    out_right[start + n] = dac_right[n];
                    const float left_size = dac_left[n] < 0.0f ? -dac_left[n] : dac_left[n];
                    const float right_size = dac_right[n] < 0.0f ? -dac_right[n] : dac_right[n];
                    peak_ = left_size > peak_ ? left_size : peak_;
                    peak_ = right_size > peak_ ? right_size : peak_;
                }
                start += block;
                continue;
            }
            for (std::size_t n = 0; n < block; ++n) {
                late_left_[late_at_] = dac_left[n];
                late_right_[late_at_] = dac_right[n];
                late_at_ = late_at_ + 1 == late_left_.size() ? 0 : late_at_ + 1;
                const float wet_left = late_left_[late_at_];           // what went to the DAC `latency` samples ago
                const float wet_right = late_right_[late_at_];
                const float dry = levels_.dry_kill ? kDryKilled : 1.0f;
                float left = left_in[n] * dry + wet_left;
                float right = right_in[n] * dry + wet_right;
                if (levels_.mute) {
                    left *= kMuted;
                    right *= kMuted;
                }
                if (!levels_.relays_on) {
                    left = left_in[n];
                    right = right_in[n];
                }
                out_left[start + n] = left;
                out_right[start + n] = right;
                const float left_size = left < 0.0f ? -left : left;
                const float right_size = right < 0.0f ? -right : right;
                peak_ = left_size > peak_ ? left_size : peak_;
                peak_ = right_size > peak_ ? right_size : peak_;
            }
            start += block;
        }
    }

    ud::Status status() const { return pedal_.status(); }
    /// The pedal's copy of the patch that plays, with every change made to it.
    const ud::Patch& patch() const { return pedal_.patch(); }
    /// Read on the processing thread after Play; the UI only receives a copy.
    float modulation_phase(int band) const { return pedal_.engine().ModulationPhase(band); }
    /// The levels of the board's control lines after the block played last.
    const ud::PinsOut& levels() const { return levels_; }
    /// Samples the wet sound is behind the analogue dry sound.
    int latency() const { return latency_; }
    /// The highest level that left the output jacks since the power came on, 1 being the DAC's full scale.
    float peak() const { return peak_; }
    bool powered() const { return !memory_.empty(); }

  private:
    static constexpr float kNoCeiling = 1.0e6f;     ///< without the board nothing limits the engine's output

    ud::BasicPedal<Count> pedal_;
    std::vector<float> memory_;
    std::vector<float> late_left_, late_right_;
    std::size_t late_at_ = 0;
    ud::PinsIn pins_;                               // nobody touches a switch
    ud::PinsOut levels_;
    int latency_ = 0;
    bool board_ = true;
    float rate_ = 48000.0f;
    float peak_ = 0.0f;
};

}  // namespace host
