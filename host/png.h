// A PNG file from a frame of the display or from any other picture, with nothing but the standard library: the
// picture is stored, not compressed (a PNG may hold its data that way).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace png {

inline std::uint32_t Crc(const std::uint8_t* data, std::size_t size, std::uint32_t crc = 0xFFFFFFFFu) {
    for (std::size_t n = 0; n < size; ++n) {
        crc ^= data[n];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc;
}

inline void PutNumber(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

inline void PutChunk(std::vector<std::uint8_t>& out, const char* kind, const std::vector<std::uint8_t>& data) {
    PutNumber(out, static_cast<std::uint32_t>(data.size()));
    std::vector<std::uint8_t> body(kind, kind + 4);
    body.insert(body.end(), data.begin(), data.end());
    out.insert(out.end(), body.begin(), body.end());
    PutNumber(out, Crc(body.data(), body.size()) ^ 0xFFFFFFFFu);
}

/// Writes `width` x `height` pixels of three bytes each - red, green, blue - row after row from the top. False when
/// the file cannot be written.
inline bool WriteRgb(const std::string& path, const std::uint8_t* rgb, int width, int height) {
    std::vector<std::uint8_t> rows;                 // every row: a zero ("no filter"), then red, green, blue
    for (int y = 0; y < height; ++y) {
        rows.push_back(0);
        const std::uint8_t* row = rgb + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 3;
        rows.insert(rows.end(), row, row + static_cast<std::size_t>(width) * 3);
    }
    std::vector<std::uint8_t> packed = {0x78, 0x01};                // "deflate", in stored blocks of 65 535 bytes at most
    std::uint32_t sum_a = 1, sum_b = 0;                             // and its checksum (Adler-32)
    for (std::size_t at = 0; at < rows.size(); at += 65535) {
        const std::size_t size = rows.size() - at < 65535 ? rows.size() - at : 65535;
        packed.push_back(at + size == rows.size() ? 1 : 0);
        packed.push_back(static_cast<std::uint8_t>(size & 0xFF));
        packed.push_back(static_cast<std::uint8_t>(size >> 8));
        packed.push_back(static_cast<std::uint8_t>(~size & 0xFF));
        packed.push_back(static_cast<std::uint8_t>((~size >> 8) & 0xFF));
        packed.insert(packed.end(), rows.begin() + static_cast<std::ptrdiff_t>(at), rows.begin() + static_cast<std::ptrdiff_t>(at + size));
    }
    for (const std::uint8_t byte : rows) {
        sum_a = (sum_a + byte) % 65521u;
        sum_b = (sum_b + sum_a) % 65521u;
    }
    PutNumber(packed, (sum_b << 16) | sum_a);

    std::vector<std::uint8_t> file = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<std::uint8_t> header;
    PutNumber(header, static_cast<std::uint32_t>(width));
    PutNumber(header, static_cast<std::uint32_t>(height));
    header.insert(header.end(), {8, 2, 0, 0, 0});                   // 8 bits each of red, green and blue
    PutChunk(file, "IHDR", header);
    PutChunk(file, "IDAT", packed);
    PutChunk(file, "IEND", {});
    std::FILE* out = std::fopen(path.c_str(), "wb");
    if (out == nullptr) {
        return false;
    }
    const bool written = std::fwrite(file.data(), 1, file.size(), out) == file.size();
    return std::fclose(out) == 0 && written;
}

/// Writes `width` x `height` pixels of 16 bits (5 red, 6 green, 5 blue; high byte first - a frame of the display),
/// each as `scale` x `scale` pixels of the file. False when the file cannot be written.
inline bool WriteFrame(const std::string& path, const std::uint8_t* frame, int width, int height, int scale) {
    std::vector<std::uint8_t> rgb;
    for (int y = 0; y < height * scale; ++y) {
        for (int x = 0; x < width * scale; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y / scale) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x / scale)) * 2;
            const int pixel = (frame[at] << 8) | frame[at + 1];
            const int red = pixel >> 11, green = (pixel >> 5) & 0x3F, blue = pixel & 0x1F;
            rgb.push_back(static_cast<std::uint8_t>((red << 3) | (red >> 2)));
            rgb.push_back(static_cast<std::uint8_t>((green << 2) | (green >> 4)));
            rgb.push_back(static_cast<std::uint8_t>((blue << 3) | (blue >> 2)));
        }
    }
    return WriteRgb(path, rgb.data(), width * scale, height * scale);
}

}  // namespace png
