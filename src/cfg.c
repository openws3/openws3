#include "cfg.h"
#include "hal.h"

#define BYTES ((uint8_t XD *)&settings)
#define CFG_LAYOUT_OLD 0xB5u
#define CFG_OLD_SIZE   16u

void cfg_load(void)
{
    uint8_t k, layout = hal_ee_read(CFG_ADDR);
    if (layout == CFG_LAYOUT) {
        for (k = 0; k < sizeof settings; k++) BYTES[k] = hal_ee_read(CFG_ADDR + 1 + k);
    } else if (layout == CFG_LAYOUT_OLD) {
        /* The first 16 bytes retain the exact v0.1 configuration layout. */
        for (k = 0; k < CFG_OLD_SIZE; k++) BYTES[k] = hal_ee_read(CFG_ADDR + 1 + k);
        settings.complete_sound = settings.button_sound;
        settings.charge_progress = 0;
        settings.cell_resistance = 0;
    } else {
        for (k = 0; k < sizeof settings; k++) BYTES[k] = 0xFF;
    }
    cfg_validate();
    if (layout == CFG_LAYOUT_OLD) cfg_save();
    hal_profile_allow();
}

void cfg_save(void)
{
    uint8_t k, same = hal_ee_read(CFG_ADDR) == CFG_LAYOUT;
    cfg_validate();
    for (k = 0; k < sizeof settings && same; k++) same = hal_ee_read(CFG_ADDR + 1 + k) == BYTES[k];
    if (same) return;
    hal_ee_erase(CFG_ADDR);
    hal_delay_ms(6);
    for (k = 0; k < sizeof settings; k++) hal_ee_write(CFG_ADDR + 1 + k, BYTES[k]);
    hal_ee_write(CFG_ADDR, CFG_LAYOUT);
}
