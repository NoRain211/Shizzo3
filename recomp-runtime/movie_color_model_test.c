#include "movie_color_model.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Movie color: line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

enum { WIDE = 512, TALL = 128 };

/* Scalar reference for Sofdec's MMX table conversion. */
static void reference(const RecompMoviePlane planes[3], uint32_t width, uint32_t height,
    const int16_t *table, uint8_t *out, size_t pitch)
{
    for (uint32_t y = 0u; y < height; ++y) {
        for (uint32_t x = 0u; x < width; ++x) {
            const int luma = planes[0].data[y * planes[0].stride_bytes + x];
            const int u = planes[1].data[y / 2u * planes[1].stride_bytes + x / 2u];
            const int v = planes[2].data[y / 2u * planes[2].stride_bytes + x / 2u];
            for (unsigned channel = 0u; channel < 4u; ++channel) {
                const uint16_t word = (uint16_t)((int32_t)table[luma * 4 + (int)channel] +
                    table[1024 + u * 4 + (int)channel] + table[2048 + v * 4 + (int)channel]);
                const int32_t sum = word < 32768u ? (int32_t)word : (int32_t)word - 65536;
                out[y * pitch + x * 4u + channel] = sum <= 0 ? 0u :
                    sum >= 255 * 64 ? 255u : (uint8_t)(sum / 64);
            }
        }
    }
}

/* Verify the SIMD and scalar-tail paths against the reference across full
   16-bit wraparound tables, odd widths, unaligned offsets, and padded pitches. */
static int test_bit_exact(void)
{
    static uint8_t y[WIDE * TALL], u[WIDE / 2 * TALL / 2], v[WIDE / 2 * TALL / 2];
    static uint8_t want[WIDE * TALL * 4], got[WIDE * TALL * 4];
    static int16_t noise[RECOMP_MOVIE_COLOR_TABLE_ENTRIES];
    uint32_t seed = 1u;
#define RANDOM() ((seed = seed * 1664525u + 1013904223u) >> 16)
    for (unsigned i = 0u; i < sizeof y; ++i) y[i] = (uint8_t)RANDOM();
    for (unsigned i = 0u; i < sizeof u; ++i) { u[i] = (uint8_t)RANDOM(); v[i] = (uint8_t)RANDOM(); }
    /* Full-range entries wrap the 16-bit sum both ways. */
    for (unsigned i = 0u; i < RECOMP_MOVIE_COLOR_TABLE_ENTRIES; ++i) noise[i] = (int16_t)RANDOM();
#undef RANDOM

    const RecompMoviePlane full[3] = {
        {y, sizeof y, WIDE}, {u, sizeof u, WIDE / 2}, {v, sizeof v, WIDE / 2}};
    reference(full, WIDE, TALL, noise, want, WIDE * 4u);
    CHECK(recomp_movie_color_convert(full, WIDE, TALL, noise,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, got, sizeof got, WIDE * 4u));
    CHECK(memcmp(want, got, sizeof want) == 0);

    for (uint32_t width = 1u; width <= 67u; ++width) {
        for (uint32_t height = 1u; height <= 3u; ++height) {
            /* Each plane ends at its last byte, and the pitch leaves padding. */
            const uint32_t chroma = (width + 1u) / 2u, rows = (height + 1u) / 2u;
            const size_t pitch = width * 4u + 5u, bytes = pitch * (height - 1u) + width * 4u;
            const RecompMoviePlane small[3] = {
                {y + 1, (width + 3u) * (height - 1u) + width, width + 3u},
                {u + 3, (chroma + 1u) * (rows - 1u) + chroma, chroma + 1u},
                {v + 5, (chroma + 2u) * (rows - 1u) + chroma, chroma + 2u}};
            memset(want, 0xa5, bytes + 1u);
            memset(got, 0xa5, bytes + 1u);
            reference(small, width, height, noise, want, pitch);
            CHECK(recomp_movie_color_convert(small, width, height, noise,
                RECOMP_MOVIE_COLOR_TABLE_ENTRIES, got, bytes, pitch));
            CHECK(memcmp(want, got, bytes + 1u) == 0);
        }
    }
    return 0;
}

int main(void)
{
    if (test_bit_exact() != 0) return 1;
    int16_t table[RECOMP_MOVIE_COLOR_TABLE_ENTRIES] = {0};
    const uint8_t y[] = {0, 1, 2, 238, 238, 3, 4, 5, 238, 238, 6, 7, 8};
    const uint8_t u[] = {10, 20, 238, 30, 40};
    const uint8_t v[] = {1, 2, 238, 238, 3, 4};
    const RecompMoviePlane planes[3] = {
        {y, sizeof y, 5u}, {u, sizeof u, 3u}, {v, sizeof v, 4u}
    };
    const uint8_t expected[3][12] = {
        {10, 0, 4, 255, 11, 0, 5, 255, 23, 1, 11, 255},
        {13, 1, 8, 255, 14, 2, 10, 255, 26, 3, 15, 255},
        {37, 4, 21, 255, 38, 4, 22, 255, 50, 5, 28, 255}
    };
    uint8_t output[49];

    /* Distinct synthetic contributions expose channel order, both chroma
       subsampling axes, independent strides, and six-bit truncation. */
    for (unsigned value = 0u; value < 256u; ++value) {
        table[value * 4u] = (int16_t)(value * 64u);
        table[value * 4u + 1u] = (int16_t)(value * 32u);
        table[value * 4u + 2u] = (int16_t)(value * 96u);
        table[value * 4u + 3u] = 0x3fc0;
        table[1024u + value * 4u] = (int16_t)(value * 64u);
        table[1024u + value * 4u + 1u] = (int16_t)(-(int)value * 4);
        table[1024u + value * 4u + 2u] = (int16_t)(value * 32u);
        table[2048u + value * 4u] = (int16_t)(value * 32u);
        table[2048u + value * 4u + 1u] = (int16_t)(value * 64u);
        table[2048u + value * 4u + 2u] = (int16_t)(-(int)value * 64);
    }
    memset(output, 0xa5, sizeof output);
    CHECK(recomp_movie_color_convert(planes, 3u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, 44u, 16u));
    for (unsigned row = 0u; row < 3u; ++row) {
        CHECK(memcmp(output + row * 16u, expected[row], 12u) == 0);
        for (unsigned padding = 12u; padding < 16u; ++padding) {
            CHECK(output[row * 16u + padding] == 0xa5u);
        }
    }
    CHECK(output[48] == 0xa5u);

    /* PADDW wraps modulo 16 bits before PSRAW and PACKUSWB. */
    memset(table, 0, sizeof table);
    table[0] = INT16_MAX;
    table[1024u + u[0] * 4u] = 1;
    table[1] = INT16_MIN;
    table[1024u + u[0] * 4u + 1u] = -1;
    table[2] = INT16_MAX;
    table[1024u + u[0] * 4u + 2u] = INT16_MAX;
    table[2048u + v[0] * 4u + 2u] = 130;
    table[3] = 0x3fc0;
    CHECK(recomp_movie_color_convert(planes, 1u, 1u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, 4u, 4u));
    CHECK(output[0] == 0u && output[1] == 255u && output[2] == 2u && output[3] == 255u);
    table[2] = 63;
    table[1024u + u[0] * 4u + 2u] = 0;
    table[2048u + v[0] * 4u + 2u] = 0;
    CHECK(recomp_movie_color_convert(planes, 1u, 1u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, 4u, 4u));
    CHECK(output[2] == 0u && output[3] == 255u);
    table[2] = 64;
    table[3] = 3200;
    table[1024u + u[0] * 4u + 3u] = 128;
    table[2048u + v[0] * 4u + 3u] = -64;
    CHECK(recomp_movie_color_convert(planes, 1u, 1u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, 4u, 4u));
    CHECK(output[2] == 1u && output[3] == 51u);

    /* Every rejection must precede writes, including a short last plane. */
    memset(output, 0xa5, sizeof output);
    CHECK(!recomp_movie_color_convert(NULL, 3u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
    CHECK(!recomp_movie_color_convert(planes, 3u, 3u, NULL,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
    CHECK(!recomp_movie_color_convert(planes, 3u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES - 1u, output, sizeof output, 16u));
    CHECK(!recomp_movie_color_convert(planes, 3u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, NULL, sizeof output, 16u));
    CHECK(!recomp_movie_color_convert(planes, 0u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
    CHECK(!recomp_movie_color_convert(planes, 3u, 0u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
    CHECK(!recomp_movie_color_convert(planes, 3u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, 43u, 16u));
    CHECK(!recomp_movie_color_convert(planes, 3u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 11u));
    CHECK(!recomp_movie_color_convert(planes, 1u, 3u, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, SIZE_MAX, SIZE_MAX));
    CHECK(!recomp_movie_color_convert(planes, UINT32_MAX, UINT32_MAX, table,
        RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
    for (unsigned plane = 0u; plane < 3u; ++plane) {
        RecompMoviePlane invalid[3];
        memcpy(invalid, planes, sizeof invalid);
        invalid[plane].data = NULL;
        CHECK(!recomp_movie_color_convert(invalid, 3u, 3u, table,
            RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
        invalid[plane] = planes[plane];
        --invalid[plane].size_bytes;
        CHECK(!recomp_movie_color_convert(invalid, 3u, 3u, table,
            RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
        invalid[plane] = planes[plane];
        invalid[plane].stride_bytes = plane == 0u ? 2u : 1u;
        CHECK(!recomp_movie_color_convert(invalid, 3u, 3u, table,
            RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, sizeof output, 16u));
        for (unsigned i = 0u; i < 3u; ++i) invalid[i].size_bytes = SIZE_MAX;
        invalid[plane].stride_bytes = SIZE_MAX;
        CHECK(!recomp_movie_color_convert(invalid, 3u, 5u, table,
            RECOMP_MOVIE_COLOR_TABLE_ENTRIES, output, SIZE_MAX, 16u));
    }
    for (unsigned i = 0u; i < sizeof output; ++i) CHECK(output[i] == 0xa5u);
    puts("Movie color: synthetic table and span checks passed");
    return 0;
}
