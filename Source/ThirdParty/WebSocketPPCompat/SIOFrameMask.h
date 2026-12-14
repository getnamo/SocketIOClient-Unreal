// Copyright 2026-current Getnamo. All Rights Reserved
#pragma once

#include <websocketpp/frame.hpp>
#include <cstdint>
#include <cstring>

// Include before WebSocket++ defines its processors in every consuming module.
// Specialize only the contiguous string copy used by 0.8.2's hybi13 writer.
// WebSocket++ still generates an independent key for every client frame.
namespace websocketpp { namespace frame {
    template<>
    inline void byte_mask<std::string::const_iterator, std::string::iterator>(
        std::string::const_iterator first, std::string::const_iterator last, std::string::iterator result,
        const masking_key_type& key, size_t offset)
    {
        if (first == last) return;
        const auto length = static_cast<size_t>(last - first);
        const char* src = &*first;
        char* dst = &*result;
        offset %= 4;
        size_t pos = 0;
        // The processor uses offset zero. memcpy also handles unaligned input,
        // strict aliasing and in-place writes when source and destination match.
        if (!offset && length >= sizeof(std::uint64_t))
        {
            const std::uint64_t word = key.i;
            const std::uint64_t mask = word | (word << 32);
            for (; length - pos >= sizeof(mask); pos += sizeof(mask))
            {
                std::uint64_t value;
                std::memcpy(&value, src + pos, sizeof(value));
                value ^= mask;
                std::memcpy(dst + pos, &value, sizeof(value));
            }
        }
        for (; pos < length; ++pos)
            dst[pos] = static_cast<char>(src[pos] ^ key.c[(pos + offset) % 4]);
    }
}}
