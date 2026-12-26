#ifndef DOA3_COSTUME_PAGES_ADAPTER_H
#define DOA3_COSTUME_PAGES_ADAPTER_H

#include "runtime.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The hand-written costume functions bound to a (USA) guest address, or NULL. */
RecompFunction recomp_costume_pages_lookup(uint32_t address);

/* Per boot: whether this boot rewinds guest RAM (a netplay session, a replay
   or SyncTest). Snapshots stop at the game's 64 MiB, so a save costume that
   needs the memory above it then falls back to the disc's. */
void recomp_costume_pages_install(bool frames_rewind);

/* What a player (0-3) last loaded: the .xpr's guest address and sizes, and a
   save costume's file name ("" for a disc costume). */
typedef struct {
    uint32_t xpr, header_size, total_size;
    char name[16];
} RecompLoadedCostume;
/* False until that player has loaded a costume. */
bool recomp_costume_loaded(unsigned player, RecompLoadedCostume *out);

/* Diagnostic, off unless RECOMP_FORCE_COSTUME is set: at a battle's start,
   writes its costumes over the picks, given the five fighters per side, their
   costumes and the first fighter's record of side 0. */
void recomp_costume_force_picks(uint32_t picks, uint32_t costumes, uint32_t fighter, uint32_t side_record);

#ifdef __cplusplus
}
#endif

#endif
