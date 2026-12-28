#ifndef DOA3_RECOMP_SUIT_HEAD_H
#define DOA3_RECOMP_SUIT_HEAD_H

#include "d3d_presenter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Which of DOA3's own draws on a fighter's head bone suit mode hides, so the
   suit's neck takes their place. Positions are in the head bone's frame:
   metres from the head joint, y up, z toward the face. */

/* The position of the vertex that a draw's index i names, or NULL if the draw
   does not carry it. The draw must have both buffers, and i must be below its
   index_count. A draw carries only the vertices it uses, from first_vertex on,
   while its indices still count from the start of the game's buffer. */
const uint8_t *recomp_suit_draw_vertex(const RecompD3dPresenterDrawCommand *draw, uint32_t i);

/* DOA3 neckwear (Kasumi's chokers, collars): a separate piece that lies
   wholly in a band just under the face. */
bool recomp_suit_neckwear(const RecompD3dPresenterDrawCommand *draw);

/* A larger neck piece: it ends below the jaw, sits around the neck and
   either wears the face's material (Lei Fang's and Helena's neck skin, which
   would stand out past the suit's neck) or reaches 2 cm below the head joint
   (collars). Not the teeth and tongue, in front of the neck and on Hitomi in
   her face's material, nor Kasumi's braid and its ribbon behind it. Hair is
   blended and stays. `material` and `face` are D3DMATERIAL8 floats. */
bool recomp_suit_hides_head_piece(const RecompD3dPresenterDrawCommand *draw, const float *material, const float *face);

#ifdef __cplusplus
}
#endif

#endif
