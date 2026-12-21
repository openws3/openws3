#include "ui.h"
#include "layout.h"
#include "theme.h"
#include "lcd.h"
#include "inertia_logo.h"
#include "cal.h"
#include "fmt.h"
#include "chg.h"
#include "sup.h"
#include "dbgscr.h"
#include "portset.h"
#include "version.h"
#include "version_build.h"
#include "hal.h"

static uint8_t slen(const char *s) { uint8_t n = 0; while (s[n]) n++; return n; }
static void scopy(char XD *d, const char *s) { while ((*d++ = *s++) != 0) ; }

/* Small rounded banner background, with a 3-pixel corner radius. */
static void iw_round_box(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint16_t color)
{
    lcd_fill(x + 2, y, w - 4, 1, color);
    lcd_fill(x + 1, y + 1, w - 2, 1, color);
    lcd_fill(x, y + 2, w, h - 4, color);
    lcd_fill(x + 1, y + h - 2, w - 2, 1, color);
    lcd_fill(x + 2, y + h - 1, w - 4, 1, color);
}

/* One-pixel rounded outline for cells with no connected battery. */
static void iw_round_outline(uint8_t x, uint8_t y, uint8_t w, uint8_t h,
                             uint16_t color)
{
    lcd_fill(x + 2, y, w - 4, 1, color);
    lcd_fill(x + 1, y + 1, w - 2, 1, color);
    lcd_fill(x, y + 2, 1, h - 4, color);
    lcd_fill(x + w - 1, y + 2, 1, h - 4, color);
    lcd_fill(x + 1, y + h - 2, w - 2, 1, color);
    lcd_fill(x + 2, y + h - 1, w - 4, 1, color);
}

/* Animate a cell's background without erasing its text.  Each scanline is
 * painted on either side of the text rectangle; lcd_text_transparent_bg()
 * then updates only the non-glyph pixels inside each text cell.  The lit
 * glyph pixels are never touched, so they cannot flicker during the fade. */
static void iw_round_box_behind_text(uint8_t x, uint8_t y, uint8_t w, uint8_t h,
                                     uint16_t color, const char *v, uint8_t vy,
                                     const char *extra, uint8_t ey)
{
    uint8_t row, left, right, rx = 0, rw = 0, active;
    uint8_t vw = (uint8_t)(slen(v) * 6u);
    uint8_t ew = (uint8_t)(slen(extra) * 6u);

    for (row = 0; row < h; row++) {
        if (row == 0u || row == (uint8_t)(h - 1u)) {
            left = (uint8_t)(x + 2u); right = (uint8_t)(x + w - 2u);
        } else if (row == 1u || row == (uint8_t)(h - 2u)) {
            left = (uint8_t)(x + 1u); right = (uint8_t)(x + w - 1u);
        } else {
            left = x; right = (uint8_t)(x + w);
        }

        active = 0;
        if (vw && row >= (uint8_t)(vy - y) && row < (uint8_t)(vy - y + 16u)) {
            rx = (uint8_t)(x + (w - vw) / 2u);
            rw = vw;
            active = 1;
        } else if (ew && row >= (uint8_t)(ey - y) && row < (uint8_t)(ey - y + 8u)) {
            rx = (uint8_t)(x + (w - ew) / 2u);
            rw = ew;
            active = 1;
        }

        if (active) {
            if (rx > left) lcd_fill(left, (uint8_t)(y + row), (uint8_t)(rx - left), 1u, color);
            if ((uint8_t)(rx + rw) < right)
                lcd_fill((uint8_t)(rx + rw), (uint8_t)(y + row),
                         (uint8_t)(right - rx - rw), 1u, color);
        } else {
            lcd_fill(left, (uint8_t)(y + row), (uint8_t)(right - left), 1u, color);
        }
    }

    if (vw) {
        rx = (uint8_t)(x + (w - vw) / 2u);
        lcd_text_transparent_bg(rx, vy, v, 1u, 2u, color);
    }
    if (ew) {
        rx = (uint8_t)(x + (w - ew) / 2u);
        lcd_text_transparent_bg(rx, ey, extra, 1u, 1u, color);
    }
}

/* Only the characters that changed are drawn: at the bus rate a whole row takes ~13 ms, a 1x2 glyph ~1 ms.  diff() finds the span
 * [d_first, d_last) of `s` (n characters) that differs from `was`, what the screen shows; 0 = nothing changed. */
static uint8_t XD d_first, d_last;
static uint8_t diff(const char XD *was, const char *s, uint8_t n)
{
    d_first = 0;
    while (d_first < n && was[d_first] == s[d_first]) d_first++;
    if (d_first == n && was[n] == 0) return 0;
    d_last = n;
    if (slen(was) == n) while (d_last > d_first && was[d_last - 1] == s[d_last - 1]) d_last--;
    return 1;
}

/* draw that span of `s`, whose first character sits at x */
static void draw_span(uint8_t x, uint8_t y, uint8_t sx, uint8_t sy, const char *s, uint16_t fg, uint16_t bg)
{
    static char XD part[ROW_COLS + 1];
    uint8_t i;
    for (i = d_first; i < d_last; i++) part[i - d_first] = s[i];
    part[d_last - d_first] = 0;
    lcd_text((uint8_t)(x + d_first * 6 * sx), y, part, sx, sy, fg, bg);
}

/* centre `text` on the 160 px wide screen at scale sx,sy */
static void centered(uint8_t y, const char *text, uint8_t sx, uint8_t sy, uint16_t fg, uint16_t bg)
{
    uint8_t w = (uint8_t)(slen(text) * 6 * sx);
    lcd_text(w >= LCD_PX_W ? 0 : (uint8_t)((LCD_PX_W - w) / 2), y, text, sx, sy, fg, bg);
}

#define STR_(x) #x
#define STR(x)  STR_(x)
#if FW_PRE
#define FW_STAGE "-BETA." STR(FW_PRE)
#else
#define FW_STAGE ""
#endif

void ui_splash(void)
{
    lcd_fill(0, 0, LCD_PX_W, LCD_PX_H, 0x0000u);
    lcd_bitmap((LCD_PX_W - INERTIA_LOGO_W) / 2, 6,
               INERTIA_LOGO_W, INERTIA_LOGO_H, INERTIA_LOGO_STRIDE,
               inertia_logo_bitmap, 0x07F1u);
    lcd_text(35, 68, "Firmware: V0.2.0", 1, 1, 0xFFFFu, 0x0000u);
}

static char XD mbig[8];                              /* the big line of the message on the screen, and its colour */
static uint16_t XD mbig_fg;

void ui_message(uint8_t role, const char *title, const char *line2, const char *big, const char *small)
{
    lcd_fill(0, 0, LCD_PX_W, LCD_PX_H, th(R_BG));
    centered(6, title, 1, 2, th(role), th(R_BG));
    centered(28, line2, 1, 1, th(R_TEXT), th(R_BG));
    if (big) { centered(42, big, 2, 2, th(R_WARN), th(R_BG)); scopy(mbig, big); mbig_fg = th(R_WARN); } else mbig[0] = 0;
    if (small) centered(60, small, 1, 1, th(R_DIM), th(R_BG));
}

/* The one rule for text: draw `s` (at most `max` characters) at x,y in fg on bg, only the characters that differ from `was`, the text
 * the screen shows in the colour *was_fg; a new colour redraws it all.  Then `was` holds `s`. */
static uint8_t show(char XD *was, uint16_t XD *was_fg, uint8_t max, uint8_t x, uint8_t y, uint8_t sx, uint8_t sy, uint16_t fg, uint16_t bg, const char *s)
{
    uint8_t i, n = slen(s);
    if (n > max) n = max;
    if (*was_fg != fg) { *was_fg = fg; was[0] = 0; }
    if (!diff(was, s, n)) return 0;
    draw_span(x, y, sx, sy, s, fg, bg);
    for (i = 0; i < n; i++) was[i] = s[i];
    was[n] = 0;
    return 1;
}

static uint8_t put(uint8_t e, uint8_t x, uint8_t y, uint8_t sy, uint16_t fg, uint16_t bg, const char *s)
{
    return show(shown[e], &shown_fg[e], 7, x, y, 1, sy, fg, bg, s);
}

/* The big line is drawn again in place, only the characters that changed: clearing it first would flash it. */
void ui_message_big(const char *big)
{
    uint8_t n = slen(big);
    if (n != slen(mbig)) { lcd_fill(0, 42, LCD_PX_W, 16, th(R_BG)); mbig[0] = 0; }     /* another length: all of it */
    show(mbig, &mbig_fg, 7, (uint8_t)((LCD_PX_W - n * 12) / 2), 42, 2, 2, th(R_WARN), th(R_BG), big);
}

/* the same for a coloured square (a dot, a frame): true when it has to be drawn, in colour c */
static uint8_t changed(uint8_t e, uint16_t c)
{
    if (shown[e][0] && shown_fg[e] == c) return 0;
    shown[e][0] = 1; shown_fg[e] = c;
    return 1;
}

/* Inertia WhoopStor: compact two-page display.  The charger/control path is unchanged. */
#define IW_PINK  0xF810u
#define IW_GREEN 0x07F1u
#define IW_BLACK 0x0000u
#define IW_WHITE 0xFFFFu

static uint8_t XD iw_page;
static uint8_t XD iw_settings_first;
static uint8_t XD iw_cur_step, iw_volt_step;
static uint32_t XD iw_cur_fade_at, iw_volt_fade_at;
static uint8_t XD iw_cur_draw, iw_volt_draw;
static uint8_t XD iw_cur, iw_volt;
static uint8_t XD iw_kind[NPORTS];
static uint8_t XD iw_idle;
static uint8_t XD iw_banner;
static uint32_t XD iw_anim_run_at;
static uint16_t XD iw_anim_color[NPORTS];
static uint8_t XD iw_anim_run;
static uint16_t XD iw_cell_anim[NPORTS];
static uint8_t XD iw_has_extra[NPORTS];
static char XD iw_text[NPORTS][10];
static char XD iw_extra[NPORTS][10];

#define IW_PANEL_GREY 0x1082u

static uint16_t iw_outline_color(uint8_t step)
{
    if (step == 0u) return IW_GREEN;
    if (step == 1u) return 0x04A3u;
    return IW_PANEL_GREY;
}

static void iw_settings_text(uint8_t right, const char *value)
{
    if (right) {
        lcd_text((uint8_t)(80 + (80 - slen(value) * 12) / 2),
                 26, value, 2, 2, IW_WHITE, IW_PANEL_GREY);
        lcd_text(99, 45, "Voltage", 1, 1, IW_WHITE, IW_PANEL_GREY);
    } else {
        lcd_text((uint8_t)((80 - slen(value) * 12) / 2),
                 26, value, 2, 2, IW_WHITE, IW_PANEL_GREY);
        lcd_text(19, 45, "Current", 1, 1, IW_WHITE, IW_PANEL_GREY);
    }
}

static void iw_settings_panel(uint8_t right, const char *value, uint16_t color)
{
    uint8_t x = right ? 81 : 1;

    iw_round_box(x, 1, 78, 78, color);
    iw_settings_text(right, value);
}

/* Four-panel Inertia settings menu.  The cache avoids repainting unchanged panels. */
static uint8_t XD iw_menu_selected;
static uint8_t XD iw_menu_values;

void ui_menu_init(void)
{
    iw_menu_selected = 0xFFu;
    iw_menu_values = 0xFFu;
    lcd_fill(0, 0, LCD_PX_W, LCD_PX_H, IW_BLACK);
}

void ui_menu_step(uint8_t selected, uint8_t values)
{
    static const CODE char *const LABELS[4] = {
        "BUTTON SOUND", "COMPLETION SOUND", "CHARGE PROGRESS", "CELL RESISTANCE"
    };
    uint8_t k;
    for (k = 0; k < 4; k++) {
        uint8_t on = (uint8_t)((values >> k) & 1u);
        uint8_t y = (uint8_t)(1u + 19u * k);
        uint8_t redraw = (uint8_t)(iw_menu_selected != selected || iw_menu_values == 0xFFu ||
                                   ((iw_menu_values ^ values) & (1u << k)));
        uint16_t bg, fg;
        if (!redraw) continue;
        bg = k == selected ? IW_GREEN : IW_PANEL_GREY;
        fg = k == selected ? IW_BLACK : IW_WHITE;
        iw_round_box(1, y, 158, 18, bg);
        lcd_text(10, (uint8_t)(y + 6), LABELS[k], 1, 1, fg, bg);
        {
            const char *state = on ? "ON" : "OFF";
            uint8_t state_w = (uint8_t)(slen(state) * 6u);
            lcd_text((uint8_t)(156u - state_w), (uint8_t)(y + 6), state, 1, 1, fg, bg);
        }
    }
    iw_menu_selected = selected;
    iw_menu_values = values;
}

static void iw_settings_outline(uint8_t right, uint16_t color)
{
    iw_round_outline(right ? 81u : 1u, 1u, 78u, 78u, color);
}

static const CODE uint8_t iw_anim_qoff[NPORTS] = { 0, 10, 21, 32, 42, 53 };
static const CODE uint8_t iw_anim_roff[NPORTS] = { 0, 17, 9, 1, 18, 10 };

static void iw_anim_update(uint8_t k, uint8_t base_step, uint8_t base_rem)
{
    uint8_t step = (uint8_t)((base_step - iw_anim_qoff[k] -
                              (base_rem < iw_anim_roff[k])) & 63u);
    uint8_t level, x, fade;

    if (step < 32u) {
        x = step;
    } else {
        x = (uint8_t)(step - 32u);
    }
    /* floor(x * 25 / 32) == x - ceil(x * 7 / 32). */
    fade = (uint8_t)(x - (uint8_t)(((uint8_t)(x << 3) - x + 31u) >> 5));
    level = step < 32u ? (uint8_t)(31u - fade) : (uint8_t)(6u + fade);

    iw_anim_color[k] = (uint16_t)(((uint16_t)level << 11) |
                                  ((uint16_t)(level * 16u + 15u) / 31u));
}

void ui_inertia_init(uint8_t page)
{
    uint8_t k;
    iw_page = page;
    iw_settings_first = (uint8_t)(page == 1);
    iw_cur_step = iw_volt_step = 3;
    iw_cur_draw = iw_volt_draw = 0;
    iw_cur_fade_at = iw_volt_fade_at = 0;
    iw_cur = iw_volt = 0xFF;
    iw_idle = 0xFF;
    iw_banner = 0;
    iw_anim_run = 0;
    iw_anim_run_at = 0;
    for (k = 0; k < NPORTS; k++) {
        iw_anim_color[k] = IW_PINK;
        iw_kind[k] = 0xFF;
        iw_cell_anim[k] = 0xFFFFu;
        iw_text[k][0] = 0;
        iw_extra[k][0] = 0;
        iw_has_extra[k] = 0xFFu;
    }
    lcd_fill(0, 0, LCD_PX_W, LCD_PX_H, 0x0000u);
}

void ui_inertia_step(const ui_state_t *s, uint8_t page)
{
    uint8_t k;
    static char XD t[8];
    if (iw_page != page) ui_inertia_init(page);
    if (page == 1) {
        static char XD a[8];
        uint32_t now = hal_ms();
        uint8_t cur_changed = (iw_cur != s->iset);
        uint8_t volt_changed = (iw_volt != s->volt);

        fmt_a1(a, cal_set_to_ma(s->iset));
        switch (s->volt < NVOLTS ? s->volt : VOLT_4_20) {
            case VOLT_4_35: scopy(t, "4.35V"); break;
            case VOLT_3_80: scopy(t, "3.80V"); break;
            case VOLT_3_85: scopy(t, "3.85V"); break;
            default:        scopy(t, "4.20V"); break;
        }

        if (iw_settings_first) {
            iw_cur = s->iset;
            iw_volt = s->volt;
            iw_settings_panel(0, a, IW_PANEL_GREY);
            iw_settings_panel(1, t, IW_PANEL_GREY);
            iw_settings_first = 0;
            return;
        }

        if (cur_changed) {
            iw_cur = s->iset;
            iw_settings_text(0, a);
            iw_cur_step = 0;
            iw_cur_fade_at = now;
            iw_cur_draw = 1;
        }
        if (volt_changed) {
            iw_volt = s->volt;
            iw_settings_text(1, t);
            iw_volt_step = 0;
            iw_volt_fade_at = now;
            iw_volt_draw = 1;
        }

        if (iw_cur_draw) {
            iw_settings_outline(0, iw_outline_color(iw_cur_step));
            iw_cur_draw = 0;
            iw_cur_fade_at = now;
            if (iw_cur_step == 2u) iw_cur_step = 3u;
        } else if (iw_cur_step < 2u &&
                   (uint32_t)(now - iw_cur_fade_at) >= 100u) {
            iw_cur_step++;
            iw_cur_draw = 1;
        }

        if (iw_volt_draw) {
            iw_settings_outline(1, iw_outline_color(iw_volt_step));
            iw_volt_draw = 0;
            iw_volt_fade_at = now;
            if (iw_volt_step == 2u) iw_volt_step = 3u;
        } else if (iw_volt_step < 2u &&
                   (uint32_t)(now - iw_volt_fade_at) >= 100u) {
            iw_volt_step++;
            iw_volt_draw = 1;
        }

        return;
    }
    if (iw_idle != (uint8_t)!s->run) {
        iw_idle = (uint8_t)!s->run;
        iw_banner = 0;
        for (k = 0; k < NPORTS; k++) iw_kind[k] = 0xFF;
        lcd_fill(0, 0, LCD_PX_W, LCD_PX_H, IW_BLACK);
    }

    if (s->run) {
        uint32_t now = hal_ms();

        if (!iw_anim_run) {
            iw_anim_run = 1;
            iw_anim_run_at = now;
        }

        {
            uint16_t elapsed_phase = (uint16_t)((now - iw_anim_run_at) % 1600u);
            uint8_t base_step = (uint8_t)(elapsed_phase / 25u);
            uint8_t base_rem = (uint8_t)(elapsed_phase - (uint16_t)base_step * 25u);
            for (k = 0; k < NPORTS; k++) {
                if (s->state[k] != PS_FULL &&
                    !(s->state[k] == PS_IDLE && s->v[k] < V_DEAD))
                    iw_anim_update(k, base_step, base_rem);
                else
                    iw_anim_color[k] = IW_PINK;
            }
        }
    } else {
        iw_anim_run = 0;
        for (k = 0; k < NPORTS; k++)
            iw_anim_color[k] = IW_PINK;
    }

    {
    uint32_t ticker_now = hal_ms();
    for (k = 0; k < NPORTS; k++) {
        uint8_t col = k % 3, row = k / 3;
        uint8_t x0 = col == 0 ? 0 : col == 1 ? 54 : 107;
        uint8_t y0 = row ? 40 : 0;
        uint8_t w = col == 0 ? 53 : col == 1 ? 52 : 53;
        uint8_t h = row ? 40 : 39;
        uint8_t kind;
        static char XD v[10];
        static char XD progress[10];
        static char XD ir_text[10];
        static char XD extra[10];
        uint8_t has_voltage, has_extra;
        uint16_t mv = cal_port_mv(s->v[k]);

        if (!s->run) kind = 3;
        else if (s->state[k] == PS_FULL) kind = 2;
        else if (s->state[k] == PS_IDLE && s->v[k] < V_DEAD) kind = 0;
        else kind = 1;

        v[0] = v[1] = v[2] = v[3] = v[4] = v[5] = v[6] = v[7] = v[8] = v[9] = 0;
        progress[0] = ir_text[0] = extra[0] = 0;
        if (kind == 1 || kind == 2 || (kind == 3 && s->v[k] >= V_DEAD))
            fmt_v2(v, mv);
        has_voltage = v[0] != 0;
        has_extra = (uint8_t)(has_voltage && (s->charge_progress || s->cell_resistance));
        if (has_extra) {
            uint8_t n;
            if (s->charge_progress) {
                n = fmt_u(progress, s->progress[k]);
                progress[n++] = '%'; progress[n] = 0;
            }
            if (s->cell_resistance) {
                n = 0;
                ir_text[n++] = 'I'; ir_text[n++] = 'R'; ir_text[n++] = ':';
                if (s->ir_mohm[k] == 0xFFFFu) {
                    ir_text[n++] = '-'; ir_text[n++] = '-'; ir_text[n++] = '-';
                } else n = (uint8_t)(fmt_u(ir_text + n, s->ir_mohm[k]) + n);
                ir_text[n] = 0;
            }
            if (s->charge_progress && s->cell_resistance)
                scopy(extra, ((ticker_now / 2000u) & 1u) ? ir_text : progress);
            else if (s->charge_progress) scopy(extra, progress);
            else scopy(extra, ir_text);
            extra[6] = 0;
        }

        if (iw_has_extra[k] != has_extra) {
            iw_text[k][0] = iw_extra[k][0] = (char)0xFF;
            iw_has_extra[k] = has_extra;
        }

        if (iw_kind[k] != kind) {
            uint16_t bg = kind == 1 ? iw_anim_color[k] : kind == 2 ? IW_GREEN : IW_BLACK;
            iw_round_box(x0, y0, w, h, bg);
            if (kind == 0 || (kind == 3 && s->v[k] < V_DEAD))
                iw_round_outline(x0, y0, w, h, IW_PANEL_GREY);
            iw_kind[k] = kind;
            iw_cell_anim[k] = kind == 1 ? iw_anim_color[k] : 0xFFFFu;
                iw_text[k][0] = (char)0xFF;
                iw_extra[k][0] = (char)0xFF;
        }

        if (kind == 1 && iw_cell_anim[k] != iw_anim_color[k]) {
            uint8_t ty = has_extra ? (uint8_t)(y0 + 6u) : (uint8_t)(y0 + (h - 16u) / 2u);
            uint8_t ey = (uint8_t)(y0 + 27u);
            uint16_t bg = iw_anim_color[k];

            /* Update the cell background while leaving every lit text pixel
             * untouched. Only the background pixels within the glyph cells
             * are repainted to prevent a colour patch behind the text. */
            iw_round_box_behind_text(x0, y0, w, h, bg, v, ty, extra, ey);
            iw_cell_anim[k] = bg;
        }

        {
            uint16_t bg = kind == 1 ? iw_anim_color[k] : kind == 2 ? IW_GREEN : IW_BLACK;
            uint16_t fg = kind == 3 ? 0x4A69u : kind == 2 ? IW_BLACK : IW_WHITE;
            uint8_t changed_v = 0, changed_extra = 0, j;
            for (j = 0; j < 10; j++) {
                if (iw_text[k][j] != v[j]) changed_v = 1;
                if (iw_extra[k][j] != extra[j]) changed_extra = 1;
            }
            if (changed_v) {
                if (v[0]) {
                    uint8_t tw = (uint8_t)(slen(v) * 6);
                    uint8_t ty = has_extra ? (uint8_t)(y0 + 6u) : (uint8_t)(y0 + (h - 16) / 2);
                    /* The idle banner owns y=27..51; do not draw the lower-row voltage over it. */
                    if (!(iw_idle && row && ty < 52u))
                        lcd_text((uint8_t)(x0 + (w - tw) / 2), ty, v, 1, 2, fg, bg);
                } else if (!(iw_idle && row)) {
                    lcd_fill((uint8_t)(x0 + 2), (uint8_t)(y0 + 3), (uint8_t)(w - 4), (uint8_t)(h - 6), bg);
                }
                { uint8_t z; for (z = 0; z < 10; z++) iw_text[k][z] = v[z]; }
            }
            if (changed_extra) {
                /* The ticker owns a fixed 10-pixel strip. Clear the whole strip
                 * before drawing, so old glyph pixels can never survive a change.
                 * The upper strip is part of the idle popup and must not be touched. */
                if (!(iw_idle && !row)) {
                    lcd_fill((uint8_t)(x0 + 2u), (uint8_t)(y0 + 26u),
                             (uint8_t)(w - 4u), 10u, bg);
                    if (extra[0]) {
                        uint8_t new_w = (uint8_t)(slen(extra) * 6u);
                        lcd_text((uint8_t)(x0 + (w - new_w) / 2u),
                                 (uint8_t)(y0 + 27u), extra, 1, 1, fg, bg);
                    }
                }
                { uint8_t z; for (z = 0; z < 10; z++) iw_extra[k][z] = extra[z]; }
            }
        }

    }
    }

    if (iw_idle) {
        uint8_t battery_mask = s->present;
        uint8_t any_battery = battery_mask != 0;

        /* The idle screen has no cell animation underneath the banner.
         * Draw it only when battery presence changes; repeated full text
         * redraws were making the popup appear to flicker. */
        if (iw_banner != (uint8_t)(battery_mask + 1)) {
            lcd_fill(0, 27, LCD_PX_W, 25, IW_BLACK);
            iw_banner = (uint8_t)(battery_mask + 1);

            if (any_battery) {
                iw_round_box(31, 27, 98, 25, IW_GREEN);
                lcd_text(35, 32, "HOLD START/STOP", 1, 1, IW_BLACK, IW_GREEN);
                lcd_text(53, 41, "TO CHARGE", 1, 1, IW_BLACK, IW_GREEN);
            } else {
                iw_round_box(31, 27, 98, 25, IW_PINK);
                lcd_text(44, 32, "NO BATTERIES", 1, 1, IW_WHITE, IW_PINK);
                lcd_text(56, 40, "DETECTED", 1, 1, IW_WHITE, IW_PINK);
            }
        }
    }
}


void ui_main_init(void)
{
    iw_page = 0xFF;
    lcd_fill(0, 0, LCD_PX_W, LCD_PX_H, 0x0000u);
}

static char XD dbg_shown[DBG_ROWS][DBG_COLS + 1];
static uint16_t XD dbg_col[DBG_ROWS];

void ui_text_enter(void)
{
    uint8_t r;
    lcd_fill(0, 0, LCD_PX_W, LCD_PX_H, th(R_BG));
    for (r = 0; r < DBG_ROWS; r++) dbg_shown[r][0] = 0;
}

void ui_text_row(uint8_t row, const char *text, uint16_t color)
{
    if (row >= DBG_ROWS) return;
    show(dbg_shown[row], &dbg_col[row], DBG_COLS, 0, (uint8_t)(row * 8), 1, 1, color, th(R_BG), text);
}
