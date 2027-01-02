// SPDX-License-Identifier: GPL-3.0-or-later
/* Small environment-flag and hashing helpers shared by timing, capture,
   interpolation and presenter code without pulling GPU headers in. */
#ifndef DOA3_RECOMP_D3D_ENV_H
#define DOA3_RECOMP_D3D_ENV_H

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

inline bool recompD3dEnvFlag(const char *name, bool default_value = false)
{
    const char *value = std::getenv(name);
    if (value == nullptr || value[0] == '\0') return default_value;
    const auto ieq = [value](const char *other) {
        for (size_t i = 0u;; ++i) {
            unsigned char a = static_cast<unsigned char>(value[i]);
            unsigned char b = static_cast<unsigned char>(other[i]);
            if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + ('a' - 'A'));
            if (a != b) return false;
            if (a == '\0') return true;
        }
    };
    if (ieq("0") || ieq("false") || ieq("off") || ieq("no")) return false;
    if (ieq("1") || ieq("true") || ieq("on") || ieq("yes")) return true;
    return default_value;
}

// RECOMP_UNPACED=1 skips host waits, so the game runs faster than 60 Hz.
inline bool recompD3dUnpacedRun()
{
    static const bool unpaced = recompD3dEnvFlag("RECOMP_UNPACED", false);
    return unpaced;
}

inline uint64_t recompD3dTextureFingerprint(const void *bytes, size_t size)
{
    uint64_t hash = 0xcbf29ce484222325ull ^ size;
    if (bytes == nullptr || size == 0u) return hash;
    const auto *data = static_cast<const uint8_t *>(bytes);
    if (size <= 1024u) {
        size_t i = 0u;
        for (; i + 8u <= size; i += 8u) {
            uint64_t word = 0u;
            std::memcpy(&word, data + i, 8u);
            hash = (hash ^ word) * 0x100000001b3ull;
        }
        for (; i < size; ++i) {
            hash = (hash ^ data[i]) * 0x100000001b3ull;
        }
        return hash;
    }
    constexpr size_t kSamples = 128u;
    for (size_t i = 0u; i < kSamples; ++i) {
        uint64_t word = 0u;
        std::memcpy(&word, data + static_cast<uint64_t>(size - 8u) * i / (kSamples - 1u), 8u);
        hash = (hash ^ word) * 0x100000001b3ull;
    }
    return hash;
}

#endif
