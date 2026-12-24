#pragma once

#include <cstdint>

namespace orderbook::core {

// The 64-bit FNV-1a hash (RFC 9923) of the numbers added so far, in order. Each number goes in
// as 8 bytes, lowest byte first, so every machine gives the same result. It catches accidental
// differences; it is no protection against someone forging a match on purpose.
class Fnv1a {
public:
    void add(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            const std::uint64_t byte = (value >> (8 * i)) & 0xFF;
            hash_ ^= byte;
            hash_ *= prime;
        }
    }

    std::uint64_t value() const { return hash_; }

private:
    std::uint64_t hash_{14695981039346656037ULL};

    static constexpr std::uint64_t prime{1099511628211};
};

} // namespace orderbook::core
