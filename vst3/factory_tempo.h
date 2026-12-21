// The factory's rhythmic patches (0.8): the tempo each was made at and the note of each of its loops - the TIME of the
// head of each sounding group. The pedal had no tempo: each tempo is worked out from the patch's milliseconds so that
// its note comes to them exactly (the specification of 0.8, 3.1, group A and 711). The TAPs keep their percentages, so
// the pattern inside a loop stays as it was made, with Host sync too.
//
// Not here, and so in milliseconds without notes as the pedal has them: the 27 patches of Allan Holdsworth's (011 -
// 233), the choruses, flangers, reverbs and sound effects, the four multi-tap patches whose loops keep to no grid (431,
// 422, 631, 511), Loop Sampling, the parameters' samples (911 - 933) and the demos.
//
// The table is the first of its kind: the author tunes the tempos by ear on the working synchronisation (5.5). The
// plug-in and its checks both read it from here. Shared by multitap_vst3.cpp and the checks; no dependency of its own.
#pragma once

namespace factory_tempo {

/// A note of a loop as a fraction of a whole note: 1/2, 3/8 (a dotted quarter), 7/16 ...
struct Loop {
    int band;                                       // 0 .. 7: the head of a group
    int numerator, denominator;
};

struct Record {
    int number;                                     // the pedal's number of the patch: 712 ...
    double bpm;                                     // the tempo it was made at: its notes come to its milliseconds
    int loops;
    Loop loop[8];
};

/// The tempo at which `numerator`/`denominator` of a whole note lasts `ms` milliseconds.
constexpr double TempoOf(int numerator, int denominator, double ms) { return 240000.0 * numerator / denominator / ms; }

constexpr Record kRecords[] = {
    {712, TempoOf(1, 1, 2400.0), 1, {{0, 1, 1}}},                          // Rhythm Delay 2: 1 at 100
    {713, TempoOf(3, 2, 3670.0), 1, {{0, 3, 2}}},                          // Rhythm Delay 3: 1 dotted at 98.09
    {721, TempoOf(1, 2, 800.0), 2, {{0, 1, 2}, {2, 1, 2}}},                // Rhythm Delay 4: two loops of 1/2 at 150
    {732, TempoOf(1, 2, 1150.0), 1, {{0, 1, 2}}},                          // Rhythm Delay 5: 1/2 at 104.35
    {733, TempoOf(1, 4, 486.0), 1, {{0, 1, 4}}},                           // Dotted 8th Sequence Phrase: 1/4 at 123.46
    {921, TempoOf(1, 4, 459.0), 1, {{0, 1, 4}}},                           // 16-Beat: 1/4 at 130.72
    {432, TempoOf(1, 2, 1330.0), 1, {{0, 1, 2}}},                          // Multi Tap Ping-Pong Delay: 1/2 at 90.23
    {512, TempoOf(1, 2, 1120.0), 1, {{0, 1, 2}}},                          // 4-Head Monaural Tape Echo: 1/2 at 107.14
    {513, TempoOf(1, 1, 1400.0), 1, {{0, 1, 1}}},                          // 5-Head Monaural Tape Echo: 1 at 171.43
    {632, TempoOf(2, 1, 5890.0), 1, {{0, 2, 1}}},                          // Long Stereo Delay: 2 at 81.49
    {633, TempoOf(1, 1, 1800.0), 1, {{0, 1, 1}}},                          // Tremolo Delay: 1 at 133.33
    {722, TempoOf(1, 1, 1800.0), 1, {{0, 1, 1}}},                          // Ritardando: 1 at 133.33
    {723, TempoOf(1, 1, 1600.0), 1, {{0, 1, 1}}},                          // Accelerando: 1 at 150
    {832, TempoOf(1, 1, 1970.0), 1, {{0, 1, 1}}},                          // Doppler Effect: 1 at 121.83
    {433, TempoOf(1, 1, 1970.0), 1, {{0, 1, 1}}},                          // Volume Style Delay: 1 at 121.83
    // Rhythm Delay 1: five loops at 120 - 750, 1000 and 250 ms exactly; 377 and 876 ms become 375 (1/8 dotted) and 875
    // (7/16): 2 and 1 ms shorter, the author's decision of 21.12.2026 (5.2).
    {711, 120.0, 5, {{0, 3, 8}, {2, 1, 2}, {4, 3, 16}, {5, 1, 8}, {6, 7, 16}}},
};
constexpr int kRecordCount = static_cast<int>(sizeof(kRecords) / sizeof(kRecords[0]));

/// The record of a patch by its number; nullptr: it has none - it keeps its milliseconds.
constexpr const Record* RecordOf(int number) {
    for (int at = 0; at < kRecordCount; ++at) {
        if (kRecords[at].number == number) return &kRecords[at];
    }
    return nullptr;
}

}  // namespace factory_tempo
