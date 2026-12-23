#include "menu.h"
#include "input.h"
#include "cfg.h"

static uint8_t XD selected;

void menu_open(void) { selected = 0; }
uint8_t menu_selected(void) { return selected; }
uint8_t menu_values(void)
{
    return (uint8_t)((settings.button_sound ? 1u : 0u) |
                     (settings.complete_sound ? 2u : 0u) |
                     (settings.charge_progress ? 4u : 0u) |
                     (settings.cell_resistance ? 8u : 0u));
}
uint8_t menu_event(uint8_t ev)
{
    uint8_t XD *v = 0;
    if (ev == EV_B2) {
        selected = (uint8_t)((selected + 1u) & 3u);
        return MA_CHANGED;
    }
    if (ev == EV_B1_LONG) {
        switch (selected) {
        case 0: v = &settings.button_sound; break;
        case 1: v = &settings.complete_sound; break;
        case 2: v = &settings.charge_progress; break;
        default: v = &settings.cell_resistance; break;
        }
        *v = (uint8_t)!*v;
        return MA_CHANGED;
    }
    if (ev == EV_BACK) return MA_EXIT;
    return MA_NONE;
}
