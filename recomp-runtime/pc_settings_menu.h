/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_PC_SETTINGS_MENU_H
#define DOA3_RECOMP_PC_SETTINGS_MENU_H

#include "input_model.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* PC Settings. Rows in the game's own menus open it (menu_settings.h), and
   F4, or Start with Back held, from any menu or fight. It is drawn with the
   game's plates and lettering, or by the runner's overlay online and where the
   game draws no 2D. It works on launcher.json's settings (pc_settings.h).
   While it is open the game reads idle pads, and an offline fight's scene is
   frozen (scene_freeze_adapter.h). */

typedef enum RecompPcSettingsMode {
    RECOMP_PC_SETTINGS_OFFLINE,
    RECOMP_PC_SETTINGS_ONLINE, /* only this PC's own settings, and the game runs on */
    RECOMP_PC_SETTINGS_OFF,    /* input logs and SyncTest: the page never opens */
} RecompPcSettingsMode;

/* Call at each boot. sample_pads samples every port through the runner's
   filters, for a frozen scene, whose game stops polling. */
void recomp_pc_settings_menu_install(RecompPcSettingsMode mode, void (*sample_pads)(void));
/* Sees each port's sampled pad (NULL when unconnected); while the page is open,
   and until the pad's buttons are let go after it closes, the game gets an idle pad. */
void recomp_pc_settings_menu_filter(uint32_t port, RecompInputGamepad *pad);
bool recomp_pc_settings_menu_open(void);

#ifdef __cplusplus
}
#endif

#endif
