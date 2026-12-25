/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_MENU_SETTINGS_H
#define DOA3_RECOMP_MENU_SETTINGS_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The runner's rows in the game's own menus: PC SETTINGS in Options, QUICK
   SETTINGS in the fight's pause menu and in Sparring's. A confirm on one
   calls open; the menu then waits on that row, its pads idle, until the page
   closes. Addresses and evidence: docs/doa3-settings-menus.md. */

/* Call at each boot, after the XBE is mapped. rows false leaves every menu
   as on the disc: online, in replays, input logs and SyncTest. open gets
   true from Options, false from a paused fight. */
void recomp_menu_settings_install(bool rows, void (*open)(bool options));

/* The wrapped game functions (program_forwards*.c): Options' list and its
   update, the pause menu's opening, frame and drawing, Sparring's menu frame
   and drawing, and the help line every menu draws. */
void recomp_menu_settings_options_list(RecompFunction original);
void recomp_menu_settings_options_update(RecompFunction original);
void recomp_menu_settings_pause_begin(RecompFunction original);
void recomp_menu_settings_pause_frame(RecompFunction original);
void recomp_menu_settings_pause_draw(RecompFunction original);
void recomp_menu_settings_sparring_frame(RecompFunction original);
void recomp_menu_settings_sparring_draw(RecompFunction original);
void recomp_menu_settings_help(RecompFunction original);

/* The settings page's drawing, in the game's 720x480 2D space, for use inside
   a recomp_hud_text draw callback. begin drops what the game queued for this
   frame and draws the page's surroundings: Options' own backdrop, or a dimmed
   picture with a title bar. False when the frame cannot take the page. */
bool recomp_menu_page_begin(bool options);
/* A row's plate in the menu's own style; selected ones glow. */
void recomp_menu_page_plate(int x, int y, int width, bool selected);
void recomp_menu_page_end(void);
/* 0x23 moves, 0x24 confirms, 0x29 goes back. */
void recomp_menu_page_sound(uint32_t sound);

#ifdef __cplusplus
}
#endif

#endif
