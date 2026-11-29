#pragma once

#include <array>
#include <cstdint>

namespace sacdmmvfs {

constexpr std::array<std::uint8_t, 256> MakeBitReverseTable() noexcept {
    std::array<std::uint8_t, 256> table{};
    for (int value = 0; value < 256; ++value) {
        std::uint8_t bits = static_cast<std::uint8_t>(value);
        std::uint8_t reversed = 0;
        for (int bit = 0; bit < 8; ++bit) {
            reversed = static_cast<std::uint8_t>((reversed << 1) | (bits & 0x01));
            bits = static_cast<std::uint8_t>(bits >> 1);
        }
        table[static_cast<std::size_t>(value)] = reversed;
    }
    return table;
}

inline constexpr std::array<std::uint8_t, 256> kBitReverse = MakeBitReverseTable();

static_assert(kBitReverse[0x01] == 0x80);
static_assert(kBitReverse[0x80] == 0x01);
static_assert(kBitReverse[0xF0] == 0x0F);
static_assert(kBitReverse[0x00] == 0x00);
static_assert(kBitReverse[0xFF] == 0xFF);
static_assert(kBitReverse[0x69] == 0x96);

}  // namespace sacdmmvfs
