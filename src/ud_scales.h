// MultiTap Delay - what the numbers of a patch mean.
//
// The UD-Stomp shows every knob as 0..10 and its manual gives only a few anchors:
//   FEEDBACK 10.0 repeats for ever; LEVEL 10.0 is as loud as the direct sound; LCF and HCF at 10.0 cut at
//   1 kHz and at 0 are off; TAP is a percentage of the delay time; a synced band's SPEED is its phase,
//   5.0 being 180 degrees; SPEED 0.0 stops the modulation.
// Everything between those anchors is NOT documented. It has been measured on a MagicStomp - the same eight-band
// delays with the same knobs - in two sessions of the bench (firmware/bench/RESULTS.md), and what is marked
// "measured" below is what that pedal does:
// - the laws of both filters and what the filters are, CONNECT, the way back of a saw (S16);
// - one curve of 21 values in dB for LEVEL, EFFECT LEVEL and DIRECT LEVEL, which is also the share of its delay that
//   DEPTH moves a band by and the share of its fastest rate that SPEED turns the modulation at; the scale of 0..255
//   on which the original keeps its knobs; the balance that PAN is (S17).
// Whether a UD-Stomp does the same nobody has measured: the MagicStomp is the nearest there is.
// All of it is kept in this one file, so that it can be changed without touching the engine.
//
// What this makes of Yamaha's own patches (firmware/patches/factory_patches.json):
// - LEVEL 5.0 is -16 dB, not half: the levels of a patch are further apart than its numbers look.
// - The voices of "Chorus 1" (SPEED 3.5..4.7, DEPTH 2.5 on 24..48 ms) turn at 0.55..1.18 Hz and move their delays
//   by 3 % of them: 0.7..1.4 ms each way. "Simple Flanger" (4.07 ms, DEPTH 9.6, SPEED 1.8) sweeps from 0.45 to
//   7.7 ms once in 12 seconds - a share of the delay cannot reach beyond "no delay".
// - A SPEED under 1.3 does not move at all. Of the heads of the tape echoes (SPEED 0.7..1.5) only those at 1.5 turn,
//   and "Tape Echo w/Abnormal Head" (0.6 and 0.7 with DEPTH 10.0) stands still on the MagicStomp; so they do here.
#pragma once

namespace ud {
namespace scale {

// ---- e^x and ln x that a compiler can work out ---------------------------------------------------------------------
// The standard library's are constant expressions only as an extension of GCC, and the tests of this project are
// run by compilers. These two are plain C++, worked in double and good to a float's last digit. They run when a
// knob moves - never for every sample.

/// e to the power of x, for |x| up to a few dozen.
constexpr double Exp(double x) {
    const double ln2 = 0.6931471805599453;
    const double halves = x / ln2;
    const long doublings = static_cast<long>(halves < 0.0 ? halves - 0.5 : halves + 0.5);
    const double rest = x - static_cast<double>(doublings) * ln2;       // within ln 2 / 2 of zero
    double term = 1.0;
    double sum = 1.0;
    for (int n = 1; n <= 13; ++n) {
        term *= rest / static_cast<double>(n);
        sum += term;
    }
    double power = 1.0;
    for (long n = 0; n < (doublings < 0 ? -doublings : doublings); ++n) {
        power *= 2.0;
    }
    return doublings < 0 ? sum / power : sum * power;
}

/// The natural logarithm of x, x above zero.
constexpr double Log(double x) {
    const double ln2 = 0.6931471805599453;
    int doublings = 0;
    double part = x;
    while (part > 1.4142135623730951) {
        part *= 0.5;
        ++doublings;
    }
    while (part < 0.7071067811865476) {
        part *= 2.0;
        --doublings;
    }
    const double z = (part - 1.0) / (part + 1.0);                       // within 0.172 of zero
    const double z2 = z * z;
    double term = z;
    double sum = 0.0;
    for (int n = 1; n <= 21; n += 2) {
        sum += term / static_cast<double>(n);
        term *= z2;
    }
    return 2.0 * sum + static_cast<double>(doublings) * ln2;
}

/// The square root of x.
constexpr double Sqrt(double x) {
    if (x <= 0.0) {
        return 0.0;
    }
    double root = x > 1.0 ? x : 1.0;
    for (int n = 0; n < 64; ++n) {                                      // Newton: twice the digits with every step
        root = 0.5 * (root + x / root);
    }
    return root;
}

/// The tangent of x, for |x| under 1.5: a filter's angle never reaches a quarter of a turn.
constexpr double Tan(double x) {
    const double x2 = x * x;
    double sine = x;
    double cosine = 1.0;
    double sine_term = x;
    double cosine_term = 1.0;
    for (int n = 1; n <= 16; ++n) {
        cosine_term *= -x2 / static_cast<double>((2 * n - 1) * (2 * n));
        sine_term *= -x2 / static_cast<double>((2 * n) * (2 * n + 1));
        cosine += cosine_term;
        sine += sine_term;
    }
    return sine / cosine;
}

/// The angle whose tangent is x, x from zero up.
constexpr double Atan(double x) {
    double y = x;
    for (int halving = 0; halving < 3; ++halving) {                     // atan x = 2 atan(x / (1 + sqrt(1 + x x)))
        y = y / (1.0 + Sqrt(1.0 + y * y));
    }
    const double y2 = y * y;                                            // y is under 0.2 now
    double term = y;
    double sum = 0.0;
    for (int n = 1; n <= 27; n += 2) {
        sum += term / static_cast<double>(n);
        term *= -y2;
    }
    return 8.0 * sum;
}

// ---- what can be tried otherwise -----------------------------------------------------------------------------
// Each of these can be given on the compiler's command line when the PC program is built (host\listen.ps1 does
// that): -DUD_CONNECT_AFTER_LEVEL=false. The firmware and the tests use the values written here.
#ifndef UD_LOW_CUT_MIN_HZ
#define UD_LOW_CUT_MIN_HZ 20.0f
#endif
#ifndef UD_HIGH_CUT_MAX_HZ
#define UD_HIGH_CUT_MAX_HZ 20000.0f
#endif
#ifndef UD_CONNECT_AFTER_LEVEL
#define UD_CONNECT_AFTER_LEVEL true
#endif
#ifndef UD_RECALL_RESTS_STOPPED_BANDS
#define UD_RECALL_RESTS_STOPPED_BANDS true
#endif
/// CONNECT: is a band's delay passed on to the next band after its LEVEL knob (true) or before it (false)?
/// After it, for two reasons.
/// - The manual: LEVEL "sets the output level of the delay" (p. 8), and what CONNECT passes on is "the output
///   signal of Effect Band 1 (the original sound mixed with the delay sound)" (p. 16).
/// - Patch 4.2.3, "Reverse Delay": eight bands in a row, LEVEL 3, 4, 5 ... 10, delay times up to 350 ms. Passed on
///   after LEVEL, a click comes back as repeats that grow, which is what the name says. Passed on before LEVEL, every
///   band would hand the next one all it has at full level.
/// Measured since, on the MagicStomp's "8 Band Series Delay" (firmware/bench/RESULTS.md): of 24 rules this one
/// alone explains the echoes - all that the band received, plus its own delay after LEVEL, taken at its TAP, with
/// its PHASE. A band turned down to nothing then feeds nothing but the original to the band that listens to it.
constexpr bool kConnectAfterLevel = UD_CONNECT_AFTER_LEVEL;
/// A band whose modulation stands still while its DEPTH is up: where does it rest when a patch is recalled?
/// Measured on the MagicStomp, with patches sent into its edit buffer: where it stopped - TIME moved by as much as
/// its DEPTH happened to have moved it at that moment - and it stays there. What the pedal does when a patch is
/// recalled from its memory is not known. Yamaha's patches say that it cannot be the same: 8.2.2, "Steel Drum",
/// tunes six resonators with TIME 1.46..4.75 ms, DEPTH 10.0 and SPEED 0.0, and 4.2.3 times a band of 90 ms with
/// DEPTH 7.5 and SPEED 0.0 - left wherever the patch before them happened to stop, the one would be out of tune and
/// the other out of time in a new way with every recall.
/// true: a recalled patch puts such a band at the start of its turn, where it rests on TIME (this project's choice).
/// false: nothing is done at a recall, as in the measurement.
/// Either way a band stopped by turning its SPEED down while the sound goes on stays where it is, as measured.
constexpr bool kRecallRestsStoppedBands = UD_RECALL_RESTS_STOPPED_BANDS;
constexpr float kLowCutMinHz = UD_LOW_CUT_MIN_HZ;     ///< LCF just above "off"; measured: 20 Hz
constexpr float kHighCutMaxHz = UD_HIGH_CUT_MAX_HZ;   ///< HCF just above "off"; measured: 20 kHz
// ---- measured on the MagicStomp ----------------------------------------------------------------------------
constexpr float kOriginalRate = 44100.0f;      ///< the original's sample rate: its filters stand where that rate puts them
constexpr float kHighShelfZeroHz = 5000.0f;    ///< with the high cut comes a shelf, the same at every setting: above it
constexpr float kHighShelfPoleHz = 3535.534f;  ///< the sound passes at pole / zero = 1 / sqrt 2, 3 dB down
constexpr float kSawBack = 1.0f / 32.0f;       ///< the part of its turn in which a saw goes back
constexpr int kKnobSteps = 255;                ///< the scale on which the original keeps a knob of 0.0 .. 10.0
constexpr int kSpeedSteps = 208;               ///< SPEED 10.0: this many steps of ...
constexpr float kSpeedStepHz = 44100.0f / 1048576.0f;      ///< ... 0.04206 Hz, in which its modulation turns
constexpr float kDepthShare = 0.9872f;         ///< DEPTH 10.0 moves a band by this share of the delay it is heard at ...
constexpr float kDepthLessMs = 1000.0f / 44100.0f;         ///< ... less one of the original's samples ...
constexpr float kDepthReachMs = 2048.0f * 1000.0f / 44100.0f;      ///< ... and of no more than 2048 of them: 46.44 ms
// ---- from the manual ---------------------------------------------------------------------------------------
constexpr float kCutAtTenHz = 1000.0f;     ///< both filters at 10.0
constexpr float kMinTimeMs = 0.02f;        ///< the shortest delay the display shows

constexpr float Clamp(float value, float low, float high) {
    return value < low ? low : (value > high ? high : value);
}

/// A knob of 0.0 .. 10.0 as the original keeps it: its tenths on a scale of 0..255, cut down to a whole number.
/// 5.0 is step 127 of 255 - not half way - and 9.5 is step 242 (measured: FEEDBACK 9.5 repeats at 0.9490 = 242 / 255,
/// and every level between two anchors of the curve below lies where its step puts it, to 0.01 dB).
constexpr int KnobToSteps(float knob) {
    const int tenths = static_cast<int>(Clamp(knob, 0.0f, 10.0f) * 10.0f + 0.5f);
    return tenths * kKnobSteps / 100;
}

/// The curve of the original's knobs, in dB at 0.5, 1.0, 1.5 ... 10.0 (index 1 .. 20; at 0.0 there is nothing).
/// Measured through LEVEL at 19 settings from 1.0 to 10.0, every one within 0.01 dB (0.5 and 0.2, close to the
/// noise, within 0.02 and 0.7 dB), and at three settings each through EFFECT LEVEL and DIRECT LEVEL.
constexpr float kCurveDb[21] = {0.0f,  -70.0f, -50.0f, -40.0f, -34.0f, -30.0f, -27.0f, -24.0f, -21.0f, -18.0f, -16.0f,
                                -14.0f, -12.0f, -10.0f, -8.0f,  -6.0f,  -4.0f,  -3.0f,  -2.0f,  -1.0f,  0.0f};

/// The curve at a step of the knob's scale: straight lines in dB from one of its values to the next, and from the
/// lowest (0.5 on the knob) straight down to nothing. In double: SPEED counts the whole steps of what comes out.
constexpr double CurveAtStep(int step) {
    const int below = step * 4 / 51;                // 255 steps are 20 half units of the knob: 51 steps are 4
    if (below >= 20) {
        return 1.0;
    }
    const double part = static_cast<double>(step * 4 - below * 51) / 51.0;
    const double ln10_by_20 = 0.11512925464970229;
    if (below == 0) {
        return part * Exp(static_cast<double>(kCurveDb[1]) * ln10_by_20);
    }
    const double db = static_cast<double>(kCurveDb[below]) + part * static_cast<double>(kCurveDb[below + 1] - kCurveDb[below]);
    return Exp(db * ln10_by_20);
}

/// A knob of 0..10 through the curve: 10.0 is exactly 1, 8.0 is -4 dB, 5.0 is -16.08 dB, 2.0 is -34 dB, 0.0 is nothing.
constexpr float Curve(float knob) {
    return static_cast<float>(CurveAtStep(KnobToSteps(knob)));
}

/// SPEED 0..10 to the steps of 0.04206 Hz in which the original's modulation turns: as many whole steps as the curve
/// leaves of the 208 of SPEED 10.0. Measured at 2.0, 3.0 ... 10.0: 4, 9, 18, 32, 52, 82, 131, 164 and 208 steps, each
/// rate within 0.02 % (2.0: 0.15 %) - and at 0.1, 0.5 and 1.0, where the curve leaves less than one step: the
/// modulation stands still. By the curve it does so up to 1.2; 1.3 is the first to move, a turn in 24 seconds.
/// (The manual says "stops" only of 0.0.) The settings in between are the curve's, not measured one by one.
constexpr int SpeedToSteps(float speed) {
    return static_cast<int>(static_cast<double>(kSpeedSteps) * CurveAtStep(KnobToSteps(speed)));
}

/// SPEED 0..10 to hertz: 8.748 Hz at 10.0, 1.346 Hz at 5.0, 0.168 Hz at 2.0, nothing under 1.3.
constexpr float SpeedToHz(float speed) {
    return static_cast<float>(SpeedToSteps(speed)) * kSpeedStepHz;
}

/// A synced band's SPEED as a phase offset in turns: 5.0 is half a turn (manual, p. 17; not measured).
constexpr float SpeedToTurns(float speed) {
    const float turns = Clamp(speed, 0.0f, 10.0f) * 0.1f;
    return turns >= 1.0f ? 0.0f : turns;
}

/// DEPTH 0..10 to the share of its delay by which a band is moved each way: 0.9872 at 10.0, and by the curve below
/// that - 0.155 at 5.0, 0.0304 at 2.5, 0.0197 at 2.0. Measured at eleven settings, each within 0.2 % from 1.0 up.
constexpr float DepthToShare(float depth) {
    return kDepthShare * Curve(depth);
}

/// What that share is taken of: the delay the band is heard at - TAP % of TIME - less one of the original's samples,
/// and never more than 46.44 ms. Measured with DEPTH 5.0 at nine delay times from 5 to 300 ms, with TAP at 50 %,
/// and on another band. (Whether a tap heard before 46 ms on a longer TIME is limited by itself or by TIME is not
/// measured: here by itself.)
constexpr float DepthReachMs(float heard_ms) {
    const float reach = heard_ms - kDepthLessMs;
    return reach < 0.0f ? 0.0f : (reach > kDepthReachMs ? kDepthReachMs : reach);
}

/// How far DEPTH moves a band that is heard `heard_ms` after the input, in milliseconds each way: 6.2 ms for
/// DEPTH 5.0 at 40 ms, 39.5 ms for DEPTH 10.0 there, and 45.8 ms for DEPTH 10.0 on any delay from 46.5 ms up.
constexpr float DepthToMs(float depth, float heard_ms) {
    return DepthToShare(depth) * DepthReachMs(heard_ms);
}

/// The tangent that sets a filter of one pole, at this engine's sample rate, where the original's stands when the
/// law of its knob says `hertz`.
/// The original takes pi f / 44100 for the tangent of the pole's angle without working a tangent out, so its filter
/// is 3 dB down not at f but at 44100 / pi * atan(pi f / 44100): at 998 Hz for 1 kHz, at 9.3 kHz for 11 kHz. This
/// engine puts its pole at that frequency whatever its own rate is; at 44.1 kHz it is the original's filter exactly.
/// Nothing is asked for above 0.45 of the sample rate.
constexpr double CutTangent(float hertz, float sample_rate) {
    const double pi = 3.141592653589793;
    const double angle = static_cast<double>(kOriginalRate) / static_cast<double>(sample_rate)
                       * Atan(pi * static_cast<double>(hertz) / static_cast<double>(kOriginalRate));
    return Tan(angle < 0.45 * pi ? angle : 0.45 * pi);
}

/// LCF 0.1..10 to hertz, logarithmic from kLowCutMinHz up to 1 kHz (measured: within 0.1 %). Call only when the
/// knob is not at "off".
constexpr float LowCutToHz(float knob) {
    const float k = Clamp(knob, 0.0f, 10.0f) * 0.1f;
    return static_cast<float>(static_cast<double>(kLowCutMinHz) * Exp(static_cast<double>(k) * Log(static_cast<double>(kCutAtTenHz / kLowCutMinHz))));
}

/// HCF 0.1..10 to hertz, logarithmic from kHighCutMaxHz down to 1 kHz (measured: within 0.03 % from 2.0 to 10.0).
constexpr float HighCutToHz(float knob) {
    const float k = Clamp(knob, 0.0f, 10.0f) * 0.1f;
    return static_cast<float>(static_cast<double>(kHighCutMaxHz) * Exp(static_cast<double>(k) * Log(static_cast<double>(kCutAtTenHz / kHighCutMaxHz))));
}

/// FEEDBACK 0..10 to the gain of the loop: the knob's step of 255. 10.0 is exactly 1, 8.0 is 0.8, 5.0 is 127 / 255
/// (measured at 2.0, 8.0 and 9.5: 0.2000, 0.7999 and 0.9490).
constexpr float FeedbackToGain(float feedback) {
    return static_cast<float>(KnobToSteps(feedback)) / static_cast<float>(kKnobSteps);
}

/// LEVEL, EFFECT LEVEL and DIRECT LEVEL 0..10 to gain: the curve. 10.0 is exactly 1.
constexpr float LevelToGain(float level) {
    return Curve(level);
}

/// PAN -10..+10 on the original's scale of 0..255: hard left is 0, the centre 127, hard right 255.
constexpr int PanToSteps(float pan) {
    const int tenths = static_cast<int>((Clamp(pan, -10.0f, 10.0f) + 10.0f) * 10.0f + 0.5f);
    return tenths * kKnobSteps / 200;
}

/// PAN is a balance: the output a band is panned to stays at full level and the other one is turned down - in the
/// centre both are at full level, so that a centred band at LEVEL 10 is as loud as the direct sound in each output.
/// This is the gain of an output that is `steps` of the scale away from being switched off. Measured at steps 25,
/// 63, 64 and 102 (PAN 8, 5 and 2 either way: 0.112, 0.341 and 0.348, 0.699) and at both ends; between those it is
/// drawn straight, which the original need not do: a few tenths of a dB may be missing there.
constexpr float PanCurve(int steps) {
    const int at[6] = {0, 25, 63, 64, 102, 127};
    const float gain[6] = {0.0f, 0.11208f, 0.34052f, 0.34782f, 0.69862f, 1.0f};
    if (steps <= 0) {
        return 0.0f;
    }
    for (int index = 1; index < 6; ++index) {
        if (steps <= at[index]) {
            const float part = static_cast<float>(steps - at[index - 1]) / static_cast<float>(at[index] - at[index - 1]);
            return gain[index - 1] + part * (gain[index] - gain[index - 1]);
        }
    }
    return 1.0f;
}

/// PAN -10..+10 to the gains of the two outputs. The scale has no step in its middle - the centre is step 127 of
/// 255 - so that +5.0 leaves the left output a little more than -5.0 leaves the right one, as measured.
constexpr float PanToLeft(float pan) {
    return PanCurve(kKnobSteps - PanToSteps(pan));
}
constexpr float PanToRight(float pan) {
    return PanCurve(PanToSteps(pan));
}

/// TAP 0..100 % to a fraction of the delay time.
constexpr float TapToFraction(float tap) {
    return Clamp(tap, 0.0f, 100.0f) * 0.01f;
}

}  // namespace scale
}  // namespace ud
