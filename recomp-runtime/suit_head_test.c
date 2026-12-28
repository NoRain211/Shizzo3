/* suit_head.c on made-up boxes the size of a fighter's head pieces, each a
   slice from the middle of a shared vertex buffer, as the game draws them. */
#include "suit_head.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

enum { FIRST = 1778, CORNERS = 8, BOXES = 16 };
typedef struct Vertex { float position[3], rest[5]; } Vertex;
static const float face[17] = {1, 1, 1, 1, 0.95f, 0.9f, 0.9f, 1}, cloth[17] = {1, 0.9f, 0.8f, 1, 1, 1, 1, 1};

static const RecompD3dPresenterDrawCommand *box(float x0, float x1, float y0, float y1, float z0, float z1)
{
    static Vertex vertices[BOXES][CORNERS];
    static uint16_t indices[BOXES][CORNERS];
    static RecompD3dPresenterDrawCommand draws[BOXES];
    static unsigned count;
    const unsigned n = count++;
    for (unsigned i = 0; i < CORNERS; ++i) {
        const float p[3] = {i & 1 ? x1 : x0, i & 2 ? y1 : y0, i & 4 ? z1 : z0};
        memcpy(vertices[n][i].position, p, sizeof p);
        indices[n][i] = (uint16_t)(FIRST + i);
    }
    draws[n].first_vertex = FIRST;
    draws[n].vertex_count = draws[n].index_count = CORNERS;
    draws[n].vertex_stride = sizeof(Vertex);
    draws[n].vertex_bytes = vertices[n];
    draws[n].index_bytes = indices[n];
    draws[n].has_texture = true;
    return &draws[n];
}

int main(void)
{
    /* The skin with the ears, from the nape to the crown (issue 226). */
    const RecompD3dPresenterDrawCommand *skin = box(-0.085f, 0.085f, 0.02f, 0.23f, -0.07f, 0.10f);
    CHECK(!recomp_suit_neckwear(skin));
    CHECK(!recomp_suit_hides_head_piece(skin, face, face));

    const RecompD3dPresenterDrawCommand *neck = box(-0.04f, 0.045f, -0.01f, 0.053f, -0.05f, 0.04f);
    CHECK(recomp_suit_hides_head_piece(neck, face, face));

    const RecompD3dPresenterDrawCommand *teeth = box(-0.04f, 0.04f, 0.033f, 0.051f, 0.045f, 0.096f);
    CHECK(!recomp_suit_neckwear(teeth));
    CHECK(!recomp_suit_hides_head_piece(teeth, face, face));

    const RecompD3dPresenterDrawCommand *collar = box(-0.045f, 0.055f, -0.058f, 0.045f, -0.05f, 0.05f);
    CHECK(!recomp_suit_neckwear(collar));
    CHECK(recomp_suit_hides_head_piece(collar, cloth, face));

    const RecompD3dPresenterDrawCommand *choker = box(-0.04f, 0.04f, -0.01f, 0.04f, -0.035f, 0.05f);
    CHECK(recomp_suit_neckwear(choker));

    /* A braid hangs from the back of the head, its ribbon loose below it. */
    CHECK(!recomp_suit_hides_head_piece(box(-0.015f, 0.12f, -0.035f, 0.067f, -0.09f, 0.03f), cloth, face));
    CHECK(!recomp_suit_hides_head_piece(box(0.03f, 0.13f, -0.055f, 0.027f, -0.12f, -0.04f), cloth, face));

    /* An index outside the vertices the draw carries names none. */
    RecompD3dPresenterDrawCommand cut = *neck;
    CHECK(recomp_suit_draw_vertex(&cut, 0) == neck->vertex_bytes);
    cut.first_vertex = FIRST + 1;
    CHECK(recomp_suit_draw_vertex(&cut, 0) == NULL);
    CHECK(recomp_suit_draw_vertex(&cut, CORNERS - 1) != NULL);

    if (failures) return 1;
    puts("suit head: ok");
    return 0;
}
