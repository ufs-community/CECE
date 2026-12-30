// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace cece {

/// Incremental SHA-256 calculator for fire configuration and file identities.
///
/// SHA-256 provides a compact, standardized, content-derived identity with a
/// negligible accidental-collision rate. CECE uses that property to bind
/// manifests, profiles, grids and normalized files to the exact bytes or
/// geometry they describe; a changed or mislabeled input therefore cannot
/// silently retain the same identity.
class FireSha256 {
   public:
    FireSha256() { Reset(); }

    void Update(std::string_view bytes) {
        for (char byte : bytes) {
            buffer_[buffer_size_++] = static_cast<unsigned char>(byte);
            bit_length_ += 8;
            if (buffer_size_ == buffer_.size()) {
                Transform();
                buffer_size_ = 0;
            }
        }
    }

    std::string Finish() {
        const std::uint64_t bit_length = bit_length_;
        buffer_[buffer_size_++] = 0x80;
        if (buffer_size_ > 56) {
            std::memset(buffer_.data() + buffer_size_, 0, buffer_.size() - buffer_size_);
            Transform();
            buffer_size_ = 0;
        }
        std::memset(buffer_.data() + buffer_size_, 0, 56 - buffer_size_);
        for (unsigned int i = 0; i < 8; ++i) {
            buffer_[63 - i] = static_cast<unsigned char>(bit_length >> (i * 8));
        }
        Transform();

        constexpr char hex[] = "0123456789abcdef";
        std::string result;
        result.reserve(64);
        for (std::uint32_t word : state_) {
            for (int shift = 28; shift >= 0; shift -= 4) {
                result.push_back(hex[(word >> shift) & 0x0f]);
            }
        }
        Reset();
        return result;
    }

   private:
    void Reset() {
        state_ = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        buffer_.fill(0);
        buffer_size_ = 0;
        bit_length_ = 0;
    }

    static std::uint32_t RotateRight(std::uint32_t value, unsigned int bits) {
        return (value >> bits) | (value << (32 - bits));
    }

    void Transform() {
        constexpr std::array<std::uint32_t, 64> constants = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        std::array<std::uint32_t, 64> words{};
        for (unsigned int i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(buffer_[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(buffer_[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(buffer_[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(buffer_[i * 4 + 3]);
        }
        for (unsigned int i = 16; i < words.size(); ++i) {
            const std::uint32_t s0 = RotateRight(words[i - 15], 7) ^ RotateRight(words[i - 15], 18) ^ (words[i - 15] >> 3);
            const std::uint32_t s1 = RotateRight(words[i - 2], 17) ^ RotateRight(words[i - 2], 19) ^ (words[i - 2] >> 10);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];
        for (unsigned int i = 0; i < words.size(); ++i) {
            const std::uint32_t s1 = RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
            const std::uint32_t choice = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + s1 + choice + constants[i] + words[i];
            const std::uint32_t s0 = RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{};
    std::array<unsigned char, 64> buffer_{};
    std::size_t buffer_size_ = 0;
    std::uint64_t bit_length_ = 0;
};

}  // namespace cece
