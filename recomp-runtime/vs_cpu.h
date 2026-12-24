/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_VS_CPU_H
#define DOA3_RECOMP_VS_CPU_H

#include "runtime.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Versus against the CPU with one controller (vs_cpu.c). Ported from DOA2U's
   vs_cpu.c; DOA3's front end is another layout, so the hooks differ.
   The forwards files wrap these game functions (USA addresses); each takes
   the original. */
void recomp_vs_cpu_install(bool online);                  /* each boot; online (a session, replay, input log or SyncTest) keeps retail Versus */
bool recomp_vs_cpu_available(void);                       /* installed, and not online */
void recomp_vs_cpu_slots(RecompFunction original);       /* 0x000cfce0: the menu's mode slots */
void recomp_vs_cpu_battle_type(RecompFunction original); /* 0x000d1d40: the Normal/Tag screen's input */
void recomp_vs_cpu_banner(RecompFunction original);      /* 0x000c9460: its help line and warning */
void recomp_vs_cpu_handoff(RecompFunction original);     /* 0x000ceb20: the match hand-off */
void recomp_vs_cpu_versus(RecompFunction original);      /* 0x00052c20, 0x000711f0, 0x00077ff0: the fight's stage label, match end and round end */
void recomp_vs_cpu_start(RecompFunction original);       /* 0x00077a30: the battle start, with the hand-off's picks */
void recomp_vs_cpu_fight_state(RecompFunction original); /* Japan 0x00072f50, Europe 0x00072d90: the dispatcher that holds the battle start, match end and round end */
void recomp_vs_cpu_rematch(RecompFunction original);     /* 0x00082780: the result menu's AGAIN and CHARACTER SELECT */
void recomp_vs_cpu_rematch_picks(RecompFunction original); /* 0x000ce2c0: AGAIN's re-roll of Random picks */

#ifdef __cplusplus
}
#endif

#endif
