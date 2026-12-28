/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_COSTUME_CHECK_H
#define DOA3_RECOMP_COSTUME_CHECK_H

#include "input_model.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Diagnostics for a costume run (docs/runtime-options.md), USA and Japan only
   and off by default. RECOMP_COSTUME_CHECK=1 follows player 1's costume through a
   fight: every draw of its parts is checked against the loaded .xpr, and a
   standing, a hit and a knocked-down frame are saved as screenshots. After
   the last of RECOMP_FORCE_COSTUME's entries the run stops with
   costume-check:done. */

/* One indexed draw, with its WORLD matrix (row vectors). */
void recomp_costume_check_draw(uint32_t swap, uint32_t count, uint32_t index_data,
    uint32_t vertex_data, uint32_t stride, const uint16_t *indices, const float world[16]);
/* Whether RECOMP_COSTUME_CHECK is on, read once. */
bool recomp_costume_check_enabled(void);
/* At a battle's start: the RECOMP_FORCE_COSTUME entry it should wear, the
   next one once the last is done. */
unsigned recomp_costume_check_battle(void);
/* Port 0 for an unattended run: walks to a Versus match against the CPU,
   stands still during fights, and presses A everywhere else. */
bool recomp_costume_check_pad(uint32_t port, RecompInputGamepad *pad);

#ifdef __cplusplus
}
#endif

#endif
