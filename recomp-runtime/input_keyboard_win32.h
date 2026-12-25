/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_INPUT_KEYBOARD_WIN32_H
#define DOA2U_INPUT_KEYBOARD_WIN32_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { RECOMP_INPUT_KEY_COUNT = 256u };

void recomp_input_keyboard_event(uint32_t key, bool down);
void recomp_input_keyboard_reset(void);
/* Consume press edges while preserving keys still held by the window. */
void recomp_input_keyboard_sample(uint8_t keys[RECOMP_INPUT_KEY_COUNT]);
/* Typed ASCII characters, including Enter, Backspace and Esc, from WM_CHAR.
   Up to 64 wait; take moves them out. */
void recomp_input_keyboard_char(uint32_t character);
size_t recomp_input_keyboard_take_text(char *out, size_t capacity);
/* The mouse's main button went down in the window, at x and y in its client
   area. Take tells whether it did since the last take and where, so a click
   shorter than a frame still counts, on what it was pressed on. */
void recomp_input_keyboard_click(float x, float y);
bool recomp_input_keyboard_take_click(float *x, float *y);

#ifdef __cplusplus
}
#endif
#endif
