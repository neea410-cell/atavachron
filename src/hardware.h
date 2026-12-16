// MultiTap Delay - the board as the firmware sees it: which pin of the Daisy Seed3 does what, and the levels of the
// analogue path around the codec. From the schematic MultiTap-Delay-1590BB (sheets DSP, Bypass IO, Analog In,
// Analog Out Mix, MIDI, UI) and its DESIGN-LOG.md; the board is rev 0.8.
//
// Nothing here depends on libDaisy: the pins are the numbers of the Seed's "D" names (D15 is 15).
#pragma once

namespace hw {

// ---- pins (sheet DSP, "Распределение выводов Seed3") ---------------------------------------------------------------
// The panel: two encoders with a push switch each. A and B idle high (10 k pull-ups and RC filters on the board),
// the contacts and the switch close to GND.
constexpr int kEncoder1A = 0;
constexpr int kEncoder1B = 1;
constexpr int kEncoder1Switch = 2;
constexpr int kEncoder2A = 3;
constexpr int kEncoder2B = 4;
constexpr int kEncoder2Switch = 5;
/// Steps of the contacts for one click: 4 for the Bourns PEC11R-4215F-S0024 (24 clicks and 24 pulses a turn) and
/// for the KY-040 modules of the mock-up; 2 for the stand-in, Alps EC11B15242AE (30 clicks, 15 pulses).
/// See ud::Encoder.
constexpr int kEncoderStepsAClick = 4;

// The display: 1.3" IPS, 240 x 240, ST7789 on SPI1, write only (SCK D8, MOSI D10). It runs in SPI mode 3, at
// 12.5 MHz: the port's clock is 25 MHz (libDaisy, src/sys/system.cpp) and its smallest divider is 2. A row of the
// screen then takes 0.31 ms, a whole frame 74 ms.
constexpr int kDisplayReset = 6;
constexpr int kDisplayChipSelect = 7;     // see kDisplayHasChipSelect
constexpr int kDisplayClock = 8;
constexpr int kDisplayDataCommand = 9;
constexpr int kDisplayData = 10;
/// The 7-pin module in use has no chip select: on it the line of D7 arrives at the module's BLK pin, and a HIGH
/// keeps the backlight on (the board pulls the line high by itself). An 8-pin module has CS there, active LOW.
constexpr bool kDisplayHasChipSelect = false;
/// How the panel is fitted: the ST7789's "memory data access control" (0x00: the way the module is printed) and
/// what its numbering of the rows is ahead of the picture's. Turned upside down: 0xC0 and 80.
constexpr int kDisplayOrientation = 0x00;
constexpr int kDisplayRowOffset = 0;

// Spare: I2C1 (SCL, SDA) or UART4 (RX, TX), on J401.
constexpr int kSpare1 = 11;
constexpr int kSpare2 = 12;

// MIDI on USART1: IN through an H11L1 opto-coupler, OUT through an open-drain buffer. THRU is done in software.
constexpr int kMidiTx = 13;
constexpr int kMidiRx = 14;

// The second UART, USART2, on J401 (for a radio module one day).
constexpr int kExtRx = 16;
constexpr int kExtTx = 28;

// The analogue path. All of these are outputs; every one is LOW after reset except MUTE.
constexpr int kRelayEnable = 15;          // HIGH: both bypass relays pull in, the jacks go through the circuit.
                                          // LOW or no power: true bypass, jack to jack.
constexpr int kInputLine = 17;            // HIGH: the input expects line level (attenuator of 7.4 dB in)
constexpr int kOutputLine = 18;           // HIGH: the output stage gives line level (7.4 dB more)
constexpr int kDryKill = 21;              // HIGH: the dry sound is taken out of the mix (-47 dB)
constexpr int kMute = 22;                 // HIGH: the output stage is muted (-56 dB), dry and wet alike.
                                          // The board pulls this line HIGH until the firmware drives it.
constexpr int kMonoSum = 23;              // not used by the board (100 k to GND): keep LOW

// Plug detection of the two R jacks. With the jacks fitted (Switchcraft 12A type, their one switch contact is
// used for the L-to-R link) both lines always read HIGH: the firmware cannot see whether a plug is in.
constexpr int kInputRightDetect = 19;
constexpr int kOutputRightDetect = 20;

// Three lamps (HIGH lights them; 1 uF on each line softens the edge so that it does not click in the audio) and
// three momentary footswitches (closing to GND, pull-ups and RC filters on the board).
constexpr int kLamp1 = 24;
constexpr int kLamp2 = 25;
constexpr int kLamp3 = 26;                // no hardware PWM on this pin
constexpr int kFootswitch1 = 27;
constexpr int kFootswitch2 = 29;
constexpr int kFootswitch3 = 30;

// ---- audio -----------------------------------------------------------------------------------------------------------
constexpr float kSampleRate = 48000.0f;

/// Samples in an audio block: two, for two reasons.
///
/// Noise. The processor does its work in bursts, one a block, and the supply and the ground of the board feel
/// them: a tone at the block rate ("callback noise" - with libDaisy's usual 48 samples a whistle at 1 kHz).
/// Electrosmith's first remedy is this number: "Try changing your block size to 2 samples. This will push the
/// callback noise to 24kHz" (https://docs.daisy.audio/tutorials/eliminating-callback-noise/). At half the sample
/// rate it cannot be heard, and whatever of it the ADC picks up stays at 24 kHz or lands on 0 Hz. Everything the
/// firmware does to a pin it does once a block (ud_pedal.h), so that has the same rhythm. The price is the
/// interrupt's own overhead 24 000 times a second - to be measured on the board; if the processor cannot afford
/// it, 4 is the next choice (12 kHz).
///
/// Time. The dry sound is analogue: whatever the wet path adds in time cannot be taken off a delay that is
/// shorter than it. libDaisy hands over the half of its buffer that has just been filled while the other half is
/// being sent (src/per/sai.cpp), so two blocks pass between a sample coming in and the sample computed from it
/// going out; the converter's own delay comes on top. Read from the source, not measured.
constexpr int kBlockSize = 2;

/// ADC and DAC of the TAC5242 together, in samples - NOT MEASURED, and so left at 0 for now. TI's data sheet gives
/// the group delay of the codec's filters at 48 kHz: with the linear-phase ones 17 samples for the ADC and 17.3 for
/// the DAC, 34.3 together (0.71 ms); with the low-latency ones 6.6 and 7.19, 13.8 together (0.29 ms). Which of them
/// libDaisy chooses on the Seed3 is not known. Until it is measured, the taps come that much later than written
/// against the analogue dry sound: 0.3 to 0.7 ms. Measure the whole latency on the bench (a click into IN L, dry
/// killed, a band with TIME 0.02 ms: the delay of the click at OUT L) and put here what it has more than the two
/// blocks.
constexpr float kConverterDelaySamples = 0.0f;

/// What the engine takes off every tap (ud::Engine::SetLatencyCompensation).
constexpr float kLatencySamples = 2.0f * kBlockSize + kConverterDelaySamples;

// ---- levels (sheets Analog In and Analog Out Mix; "Шум и уровни" in DESIGN-LOG.md) -----------------------------------
// The dry sound passes the pedal at unity gain in both level settings. The wet sound goes jack -> ADC -> engine ->
// DAC -> jack; with the engine at a gain of 1 that path has a gain between 1.03 and 1.31, depending on a property
// of the codec that the Seed3's data sheet gives only as a graph. MEASURE it (a tone, dry killed, one band at
// LEVEL 10.0) and put the number here; the firmware turns the wet sound down by it.
constexpr float kWetPathGain = 1.03f;
constexpr float kWetTrim = 1.0f / kWetPathGain;

/// The highest level the engine may send to the DAC, 1 being full scale. In the line setting the DAC's full
/// scale would be 12.9 V at the output stage, which clips at 10.5 V: -1.8 dBFS is the limit there.
constexpr float kCeilingInstrument = 0.98f;
constexpr float kCeilingLine = 0.81f;

// Both the path to the ADC and the filter behind the DAC invert, so the wet sound leaves the pedal in phase with
// the dry sound: the firmware has nothing to turn over.
//
// With one cable in IN L only, the jacks put the same signal on both inputs of the codec; the engine takes the
// mean of the two, which then is that signal.

}  // namespace hw
