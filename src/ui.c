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

#define NELEM (3 + NPORTS * 3)           /* 3 header boxes, then per port: voltage, status text, dot */
#define NBOX  (3 + NPORTS)               /* the 3 header boxes, then the port cells */

/* What the screen shows, so that only changes are drawn.  An element is its text and colour (a dot or frame has no text: it is
 * its colour and a mark that it is drawn); a box is its colour.  Repainting a box wipes its elements, which box_draw() marks as
 * not drawn.  Marking an element not drawn (shown[e][0] = 0) is how anything is made to repaint. */
static char    XD shown[NELEM][8];
static uint16_t XD shown_fg[NELEM];
static uint16_t XD box_bg[NBOX];
static uint8_t XD next_el;

static uint8_t box_x(uint8_t i)  { return UI_BOX_X0 + i * UI_BOX_PITCH; }
static uint8_t cell_y(uint8_t p) { return UI_CELL_Y0 + (p / 3) * UI_CELL_PITCH_Y; }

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

/* box b (a header box, or port b - 3) painted in bg, its elements marked as wiped */
static void box_draw(uint8_t b, uint16_t bg)
{
    uint8_t p, x, y, k;
    static char XD d[2];
    box_bg[b] = bg;
    if (b < 3) {
        lcd_fill(box_x(b), UI_HDR_Y, UI_BOX_W, UI_HDR_H, bg);
        shown[b][0] = 0;
        return;
    }
    p = b - 3; x = box_x(p % 3); y = cell_y(p);
    lcd_fill(x, y, UI_BOX_W, UI_CELL_H, bg);
    lcd_fill(x + UI_BADGE_X, y + 2, UI_BADGE_W, UI_CELL_H - 4, th(R_BADGE0 + p));
    d[0] = (char)('1' + p); d[1] = 0;
    lcd_text(x + UI_BADGE_X + 2, y + 6, d, 1, 2, th(R_BG), th(R_BADGE0 + p));
    for (k = 0; k < 3; k++) shown[3 + p * 3 + k][0] = 0;
}

static void box(uint8_t b, uint16_t bg) { if (box_bg[b] != bg) box_draw(b, bg); }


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
    uint8_t level, x;

    if (step < 32u) {
        x = step;
        level = 31u;
    } else {
        x = (uint8_t)(step - 32u);
        level = 6u;
    }
    /* floor(x * 25 / 32) == x - ceil(x * 7 / 32). */
    level = (uint8_t)(level + (level == 6u ? 1u : 0u) *
                      (x - (uint8_t)(((uint8_t)(x << 3) - x + 31u) >> 5)));
    if (step < 32u)
        level = (uint8_t)(31u - (x - (uint8_t)(((uint8_t)(x << 3) - x + 31u) >> 5)));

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
    next_el = 0;
}

/* pad with spaces to n characters, so a shorter text overwrites the previous one */
static void pad(char XD *t, uint8_t n) { uint8_t i = slen(t); while (i < n) t[i++] = ' '; t[i] = 0; }

/* a count in mAh (three digits at most, chg.h) with its sign: "+35", "-123".  Its unit is drawn after it by element() */
static void count_text(char XD *t, int16_t mah)
{
    t[0] = mah < 0 ? '-' : '+';
    fmt_u(t + 1, mah < 0 ? (uint16_t)-mah : (uint16_t)mah);
}

static void frame(uint8_t x, uint8_t y, uint16_t c)
{
    lcd_fill(x, y, UI_BOX_W, UI_FRAME, c);
    lcd_fill(x, (uint8_t)(y + UI_CELL_H - UI_FRAME), UI_BOX_W, UI_FRAME, c);
    lcd_fill(x, y, UI_FRAME, UI_CELL_H, c);
    lcd_fill((uint8_t)(x + UI_BOX_W - UI_FRAME), y, UI_FRAME, UI_CELL_H, c);
}

static uint16_t status_color(uint8_t state)
{
    switch (state) {
    case PS_CHARGE: return th(R_VOLT);
    case PS_FULL:   return th(R_FULLTX);
    case PS_FAULT:  return th(R_BAD);
    case PS_BLEED:  return th(R_INFO);
    case PS_WAIT:   return th(R_WAIT);
    default:        return th(R_WARN);
    }
}

/* some port has its own value or is off: the current box gets a marker */
static uint8_t mixed(const ui_state_t *s)
{
    uint8_t k;
    for (k = 0; k < NPORTS; k++) if (s->set[k] != PV_AUTO) return 1;
    return 0;
}

static void header(const ui_state_t *s, uint8_t e, char XD *t) REENT
{
    static const CODE char *const ALARM[] = { "", "VIN!", "VCC!", "RAIL!", "", "V LIMIT" };   /* by STOP_* */
    uint16_t col = th(R_TEXT), bg = s->run ? th(R_RUN) : th(R_BOX);
    if (s->ps) {                                     /* port settings: what this is, the port, what the keys do */
        if (e == 0) scopy(t, "PORTS");
        else if (e == 1) {
            if (s->locked) { scopy(t, "LOCKED"); col = th(R_WARN); }
            else { scopy(t, "PORT "); t[5] = (char)('1' + s->sel); t[6] = 0; }
        } else scopy(t, s->ps == 2 ? "- + OK" : "< > OK");
    } else if (e == 0) {
        fmt_a1(t, cal_set_to_ma(s->iset));
        if (mixed(s)) { uint8_t n = slen(t); t[n] = '*'; t[n + 1] = 0; }
    } else if (e == 1) {
        if (s->alarm) { scopy(t, ALARM[s->alarm]); col = th(R_WARN); }
        else if (s->usb_off && s->tphase) { scopy(t, "USB OFF"); col = th(R_GOOD); }   /* 1 s in 4 */
        else { fmt_vin(t, cal_vin_mv(s->vin)); col = s->usb_off ? th(R_GOOD) : th(R_VIN); }
    } else fmt_v2(t, cal_port_mv(s->tgt));
    pad(t, 7);
    box(e, bg);
    put(e, box_x(e) + UI_HDR_TX, UI_HDR_Y + UI_HDR_TY, 2, col, bg, t);
}

/* "0.5A", the current a port charges at */
static void amps1(char XD *t, uint8_t iu) { fmt_a1(t, cal_set_to_ma(iu)); }

/* where the two text fields of a port cell sit, by part: the voltage (1x2), the line under it (1x1) */
static const CODE struct { uint8_t dx, dy, sy; } FLD[2] = { { UI_CELL_VX, UI_CELL_VY, 2 }, { UI_CELL_IX, UI_CELL_IY, 1 } };

/* One element of the screen: each branch decides the text t, its colour fg and the box colour bg, and the one put() at the end
 * draws it.  A dot or frame is not text: it is drawn by its branch, which returns. */
static void element(const ui_state_t *s, uint8_t e) REENT
{
    static char XD t[10];                      /* external RAM: direct RAM is full */
    static uint8_t XD pick, count, ux;         /* the item of the port cell shown now; t holds a count, which takes its unit after it, there */
    uint8_t k, p, part, x, y, st, off, full;
    uint16_t fg, bg;
    if (e < 3) { header(s, e, t); return; }
    k = e - 3; p = k / 3; part = k % 3;
    x = box_x(p % 3); y = cell_y(p);
    st = s->state[p]; off = s->set[p] == PV_OFF;
    full = !s->ps && st == PS_FULL;                  /* a full port's cell is tinted, so it shows from across the room */
    bg = full ? th(R_FULL) : th(R_BOX);
    box(3 + p, bg);
    if (s->ps) {                                     /* port settings: the value big, what kind of value small, a frame round the selection */
        uint8_t edit = s->ps == 2 && p == s->sel;
        if (part == 0) {
            if (off) scopy(t + edit, "OFF"); else amps1(t + edit, s->want[p]);
            if (edit) { uint8_t n; t[0] = '<'; n = slen(t); t[n] = '>'; t[n + 1] = 0; }
            pad(t, 6);
            fg = edit ? th(R_WARN) : off ? th(R_DIM) : th(R_TEXT);
        } else if (part == 1) {
            scopy(t, off ? "OFF" : s->set[p] == PV_AUTO ? "AUTO" : "SET");
            pad(t, 5);
            fg = off || s->set[p] == PV_AUTO ? th(R_DIM) : th(R_INFO);
        } else {
            uint8_t f = p != s->sel ? 0 : !edit ? 1 : s->blink ? 2 : 3;      /* none, selected, editing (blinks) */
            uint16_t fc = f == 1 ? th(R_INFO) : f == 2 ? th(R_WARN) : th(R_BOX);
            if (changed(e, fc)) frame(x, y, fc);
            return;
        }
    } else if (part == 0) {
        fmt_v2(t, cal_port_mv(s->v[p]));
        fg = off ? th(R_DIM) : full ? th(R_FULLTX) : th(R_VOLT);
    } else if (part == 1) {
        /* the items of a port take turns, one second each: charging: the measured current, the target; any other state its name; an idle
           port only the target, an OFF one OFF; and last the net count when there is one;
           a tap on the right button while charging fixes one item for all ports (ui.h view): each shows its own unit */
        static const CODE char *const NAME[] = { "", "TEST", "", "REST", "DONE", "BLEED", "ERR", "WAIT" };   /* by PS_* */
        fg = status_color(st);
        if (!s->view) pick = s->slot % ((st == PS_CHARGE) + 1 + (s->mah[p] != 0));
        else if (s->view == 3) pick = s->mah[p] || st == PS_CHARGE ? (st == PS_CHARGE) + 1 : 0;   /* a charging port shows its count even when 0 */
        else pick = st == PS_CHARGE ? s->view - 1 : 0;
        count = pick == (st == PS_CHARGE) + 1;
        if (st == PS_IDLE && off) { scopy(t, "OFF"); fg = th(R_DIM); }
        else if (count) count_text(t, s->mah[p]);
        else if ((st == PS_CHARGE && pick == 1) || st == PS_IDLE) { t[0] = '>'; amps1(t + 1, s->want[p]); fg = th(R_INFO); }
        else if (st == PS_CHARGE && s->parked[p]) { scopy(t, "LIMIT"); fg = th(R_WARN); }      /* waiting for room under a user limit */
        else if (st == PS_CHARGE) fmt_a2(t, cal_port_ma(s->i[p]));
        else scopy(t, NAME[st]);
        if (!count) pad(t, 6);                  /* wide enough to cover the unit of a count that was there */
    } else {
        st &= 7;
        fg = th(R_DOT0 + st);
        if (st == PS_FAULT && !s->blink) fg = bg;              /* errors blink */
        if (changed(e, fg)) lcd_fill(x + UI_DOT_X, y + UI_DOT_Y, UI_DOT_S, UI_DOT_S, fg);
        return;
    }
    if (put(e, x + FLD[part].dx, y + FLD[part].dy, FLD[part].sy, fg, bg, t) && part == 1 && count) {
        ux = (uint8_t)(x + FLD[1].dx + slen(t) * 6);                       /* the unit follows the number, then background to the end of the cell */
        lcd_text(ux, y + FLD[1].dy, "MAH", 0, 1, fg, bg);
        ux = (uint8_t)(ux + 12);
        if (ux < x + UI_BOX_W) lcd_fill(ux, y + FLD[1].dy, (uint8_t)(x + UI_BOX_W - ux), 8, bg);
    }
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

/* Every REFRESH_EVERY-th step the element is redrawn even if it did not change: a glitch that corrupted a few pixels would
 * otherwise stay on screen forever (only changes are drawn). */
#define REFRESH_EVERY 64         /* must not share a factor with NELEM (21 = 3 x 7), or only some elements would ever be refreshed */
static uint8_t XD refresh_div;

void ui_main_step(const ui_state_t *s)
{
    uint8_t e = next_el;
    if (++next_el == NELEM) next_el = 0;
    if (++refresh_div >= REFRESH_EVERY) {
        refresh_div = 0;
        shown[e][0] = 0;
    }
    element(s, e);
}
