/* Four-option Inertia settings menu. */
#ifndef MENU_H
#define MENU_H
#include "compat.h"
enum { MA_NONE = 0, MA_CHANGED, MA_EXIT, MA_LOCKED, MA_DIAG };
void menu_open(void);
uint8_t menu_event(uint8_t ev);
uint8_t menu_selected(void);
uint8_t menu_values(void);
#endif
