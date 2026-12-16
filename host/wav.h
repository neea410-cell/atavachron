// A small reader and writer of WAV files for the PC-side tools. Not part of the firmware.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace wav {

struct Sound {
    int sample_rate = 48000;
    std::vector<float> left;
    std::vector<float> right;      // the same as `left` when the file is mono
};

inline std::uint32_t Read32(const unsigned char* bytes) {
    return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}

inline std::uint16_t Read16(const unsigned char* bytes) {
    return static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8));
}

/// Reads PCM of 16, 24 or 32 bits, or 32-bit float; one or two channels. `error` says what went wrong.
inline bool Read(const std::string& path, Sound& sound, std::string& error) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<unsigned char> bytes;
    unsigned char chunk[65536];
    std::size_t got = 0;
    while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
        bytes.insert(bytes.end(), chunk, chunk + got);
    }
    std::fclose(file);
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        error = path + " is not a WAV file";
        return false;
    }
    int format = 0, channels = 0, bits = 0;
    const unsigned char* data = nullptr;
    std::size_t data_size = 0;
    for (std::size_t at = 12; at + 8 <= bytes.size();) {
        const std::size_t size = Read32(bytes.data() + at + 4);
        const unsigned char* body = bytes.data() + at + 8;
        if (at + 8 + size > bytes.size() && std::memcmp(bytes.data() + at, "data", 4) != 0) {
            break;
        }
        if (std::memcmp(bytes.data() + at, "fmt ", 4) == 0 && size >= 16) {
            format = Read16(body);
            channels = Read16(body + 2);
            sound.sample_rate = static_cast<int>(Read32(body + 4));
            bits = Read16(body + 14);
            if (format == 0xFFFE && size >= 26) {
                format = Read16(body + 24);        // "extensible": the real format is the start of the sub-format
            }
        } else if (std::memcmp(bytes.data() + at, "data", 4) == 0) {
            data = body;
            data_size = size < bytes.size() - at - 8 ? size : bytes.size() - at - 8;
        }
        at += 8 + size + (size & 1);
    }
    const bool pcm = format == 1 && (bits == 16 || bits == 24 || bits == 32);
    const bool floating = format == 3 && bits == 32;
    if (data == nullptr || (channels != 1 && channels != 2) || !(pcm || floating)) {
        error = path + ": only PCM of 16, 24 or 32 bits or 32-bit float, mono or stereo, can be read";
        return false;
    }
    const std::size_t width = static_cast<std::size_t>(bits / 8);
    const std::size_t frames = data_size / (width * static_cast<std::size_t>(channels));
    sound.left.resize(frames);
    sound.right.resize(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        float values[2] = {0.0f, 0.0f};
        for (int channel = 0; channel < channels; ++channel) {
            const unsigned char* sample = data + (frame * static_cast<std::size_t>(channels) + static_cast<std::size_t>(channel)) * width;
            if (floating) {
                std::memcpy(&values[channel], sample, 4);
            } else if (bits == 16) {
                values[channel] = static_cast<float>(static_cast<std::int16_t>(Read16(sample))) / 32768.0f;
            } else if (bits == 24) {
                const std::int32_t whole = static_cast<std::int32_t>((sample[0] << 8) | (sample[1] << 16) | (static_cast<std::uint32_t>(sample[2]) << 24)) >> 8;
                values[channel] = static_cast<float>(whole) / 8388608.0f;
            } else {
                values[channel] = static_cast<float>(static_cast<std::int32_t>(Read32(sample))) / 2147483648.0f;
            }
        }
        sound.left[frame] = values[0];
        sound.right[frame] = channels == 2 ? values[1] : values[0];
    }
    return true;
}

/// Writes stereo PCM of 24 bits.
inline bool Write(const std::string& path, const Sound& sound) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const std::uint32_t frames = static_cast<std::uint32_t>(sound.left.size());
    const std::uint32_t data_size = frames * 6;
    const auto put32 = [&](std::uint32_t value) { std::fwrite(&value, 4, 1, file); };
    const auto put16 = [&](std::uint16_t value) { std::fwrite(&value, 2, 1, file); };
    std::fwrite("RIFF", 1, 4, file);
    put32(36 + data_size);
    std::fwrite("WAVEfmt ", 1, 8, file);
    put32(16);
    put16(1);
    put16(2);
    put32(static_cast<std::uint32_t>(sound.sample_rate));
    put32(static_cast<std::uint32_t>(sound.sample_rate) * 6);
    put16(6);
    put16(24);
    std::fwrite("data", 1, 4, file);
    put32(data_size);
    std::vector<unsigned char> bytes(data_size);
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const float values[2] = {sound.left[frame], sound.right[frame]};
        for (int channel = 0; channel < 2; ++channel) {
            float value = values[channel];
            value = value > 0.9999999f ? 0.9999999f : (value < -1.0f ? -1.0f : value);
            const std::int32_t whole = static_cast<std::int32_t>(value * 8388608.0f);
            unsigned char* sample = bytes.data() + (frame * 2 + static_cast<std::uint32_t>(channel)) * 3;
            sample[0] = static_cast<unsigned char>(whole & 0xFF);
            sample[1] = static_cast<unsigned char>((whole >> 8) & 0xFF);
            sample[2] = static_cast<unsigned char>((whole >> 16) & 0xFF);
        }
    }
    std::fwrite(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    return true;
}

}  // namespace wav
