#include "movie_color_model.h"

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define MOVIE_COLOR_SSE2 1
#endif

static bool span_fits(size_t capacity, size_t stride, size_t row_bytes, uint32_t rows)
{
    return rows != 0u && row_bytes != 0u && stride >= row_bytes &&
        capacity >= row_bytes && (rows - 1u) <= (capacity - row_bytes) / stride;
}

#ifdef MOVIE_COLOR_SSE2
/* Returns how many pixels were written; the scalar loop finishes the row. */
static __m128i table_entry(const int16_t *entry)
{
    return _mm_loadl_epi64((const __m128i *)(const void *)entry);
}

static uint32_t table_row_sse2(const uint8_t *luma, const uint8_t *u, const uint8_t *v,
    const int16_t *table, uint8_t *out, uint32_t width)
{
    uint32_t x = 0u;
    for (; width - x >= 4u; x += 4u) {
        __m128i pair[2];
        for (uint32_t i = 0u; i < 2u; ++i) {
            const uint32_t at = x + i * 2u;
            const __m128i uv = _mm_add_epi16(table_entry(table + 1024u + (size_t)u[at / 2u] * 4u),
                table_entry(table + 2048u + (size_t)v[at / 2u] * 4u));
            const __m128i yy = _mm_unpacklo_epi64(table_entry(table + (size_t)luma[at] * 4u),
                table_entry(table + (size_t)luma[at + 1u] * 4u));
            pair[i] = _mm_srai_epi16(_mm_add_epi16(yy, _mm_unpacklo_epi64(uv, uv)), 6);
        }
        _mm_storeu_si128((__m128i *)(void *)(out + (size_t)x * 4u), _mm_packus_epi16(pair[0], pair[1]));
    }
    return x;
}
#endif

bool recomp_movie_color_convert(
    const RecompMoviePlane planes[3], uint32_t width, uint32_t height,
    const int16_t *color_table, size_t table_entries,
    uint8_t *destination, size_t destination_bytes, size_t destination_pitch)
{
    size_t row_bytes = (size_t)width * 4u;
    uint32_t chroma_width = width / 2u + width % 2u;
    uint32_t chroma_height = height / 2u + height % 2u;

    if (planes == NULL || color_table == NULL || destination == NULL ||
        table_entries < RECOMP_MOVIE_COLOR_TABLE_ENTRIES || width == 0u ||
        height == 0u || row_bytes / 4u != width ||
        !span_fits(destination_bytes, destination_pitch, row_bytes, height)) {
        return false;
    }
    for (unsigned plane = 0u; plane < 3u; ++plane) {
        if (planes[plane].data == NULL ||
            !span_fits(planes[plane].size_bytes, planes[plane].stride_bytes,
                plane == 0u ? width : chroma_width,
                plane == 0u ? height : chroma_height)) {
            return false;
        }
    }

    const uint32_t pairs = width / 2u;
    for (uint32_t y = 0u; y < height; ++y) {
        const uint8_t *luma = planes[0].data + y * planes[0].stride_bytes;
        const uint8_t *u = planes[1].data + (y / 2u) * planes[1].stride_bytes;
        const uint8_t *v = planes[2].data + (y / 2u) * planes[2].stride_bytes;
        uint8_t *out = destination + y * destination_pitch;
        uint32_t cx = 0u;
#ifdef MOVIE_COLOR_SSE2
        cx = table_row_sse2(luma, u, v, color_table, out, width) / 2u;
#endif
        for (; cx < chroma_width; ++cx) {
            const int16_t *uu = color_table + 1024u + (size_t)u[cx] * 4u;
            const int16_t *vv = color_table + 2048u + (size_t)v[cx] * 4u;
            const int32_t uv[4] = {
                (int32_t)uu[0] + vv[0],
                (int32_t)uu[1] + vv[1],
                (int32_t)uu[2] + vv[2],
                (int32_t)uu[3] + vv[3],
            };
            const uint32_t x = cx * 2u;
            const uint32_t count = cx < pairs ? 2u : 1u;
            for (uint32_t p = 0u; p < count; ++p) {
                const int16_t *yy = color_table + (size_t)luma[x + p] * 4u;
                uint8_t *dst = out + (size_t)(x + p) * 4u;
                for (unsigned channel = 0u; channel < 4u; ++channel) {
                    /* PADDW keeps the low 16 bits after both additions. */
                    uint16_t word = (uint16_t)((int32_t)yy[channel] + uv[channel]);
                    int32_t sum = word < 32768u ? (int32_t)word : (int32_t)word - 65536;
                    /* Clamp before dividing: every negative arithmetic-shift result
                       clamps to zero, without relying on signed right-shift rules. */
                    dst[channel] = sum <= 0 ? 0u :
                        sum >= 255 * 64 ? 255u : (uint8_t)(sum / 64);
                }
            }
        }
    }
    return true;
}
