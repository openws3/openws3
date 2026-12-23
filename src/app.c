#include "app.h"
#include "usb.h"
#include "dbgscr.h"
#include "board.h"
#include "hal.h"
#include "adc.h"
#include "lcd.h"
#include "ui.h"
#include "theme.h"
#include "cfg.h"
#include "cal.h"
#include "ctl.h"
#include "chg.h"
#include "sup.h"
#include "fmt.h"
#include "input.h"
#include "buzz.h"
#include "ports.h"
#include "layout.h"
#include "menu.h"
#include "limits.h"
#include "dev.h"
#include "portset.h"
#include "tele.h"
#include "cond.h"

#define BOOT_RAIL_PASSES 150      /* the rail is brought up under the regulator for this many 2 ms steps before the display starts */
#define TEST_TRIES       3        /* the rail self-test: failed this many times with the rail up, it is fatal */
#define SELFTEST_TOL1    70       /* phase 1 (servo to the 3.80 V target) must land within this many counts of it ... */
#define SELFTEST_TOL2    80       /* ... phase 2 (servo to the 4.35 V target) within this many */
#define BG_GLITCH        15       /* bandgap counts (~1.4 % of VCC) off the baseline: treat as a supply glitch */
#define LCD_RECONFIG_PASSES 222   /* ~1 s */

static uint8_t  XD rail_hold, run, strap, stop_reason, alarm_ui;   /* alarm_ui: the STOP_* reason the display shows, 0 = none */
static uint8_t  XD view;                         /* the small line of the port cells while charging (ui.h): 0 = the items take turns */
static uint32_t XD view_at;                      /* ms: a tap picked it; it goes back to 0 after VIEW_MS */
static uint32_t XD save_at;                      /* ms: a main-screen change is saved then (0 = nothing to save) */
#define SAVE_DELAY_MS 1500                       /* after the last tap: stepping through values writes the flash once */
#define VIEW_MS 15000                            /* after the last tap on the right button while charging, the cells go back to showing all items in turn */
static int16_t  XD rail_duty;
static uint16_t XD bg_ref;                     /* slow baseline of the bandgap count: a jump away from it = a supply glitch */
static uint8_t  XD lcd_cnt, bg_quiet;
static uint8_t  XD stack_free, stack_div;     /* the stack's never-used bytes, read about once a second */
static uint8_t  XD screen, text_row;
static uint8_t  XD iw_page;             /* 1 = settings, 2 = six-port dashboard */          /* text_row: the row of the menu / diagnostics drawn next */
static uint8_t  XD fatal_code, cond;          /* sup.h SF_* latched until the power is cycled; the condition now (SF_* or STOP_*), 0 = none */
static uint8_t  XD test_ok, test_tries;       /* the rail self-test: passed, failed so far */
static uint32_t XD test_at;                   /* ms: the next try */
static uint32_t XD t_next;
static chg_in_t  XD cin;
static chg_out_t XD cout;
static ui_state_t XD ui;
static sup_in_t  XD sin;
static sup_out_t XD sout;
static tele_ctx_t XD tctx;                    /* what the telemetry reads (tele.h): pointers into the state above */

/* ------------------------------------------------------------------------------------------------------------- */

static void apply_limits(void) { lim_cfg.ilim = settings.ilim; lim_cfg.vmin = settings.vmin; lim_cfg.vcut = settings.vcut; lim_cfg.mode = settings.lmode; }

static void outputs_off(void)
{
    uint8_t k;
    for (k = 0; k < NPORTS; k++) { hal_pwm(k, 0); hal_sw(k, 0); }
    hal_global(0);
}

/* one step of the rail regulator towards a setpoint (vu) */
static void rail_servo(uint16_t setpoint)
{
    rail_duty = ctl_rail_step((int16_t)adc_get(ADC_RAIL), (int16_t)setpoint);
    hal_rail((uint16_t)rail_duty);
}

/* Staggered shut-down: ports 1+4, 2+5, 3+6, 75 ms apart, so the supply never sees all six
 * loads drop at once.  Blocks ~0.23 s; the rail regulator is not serviced meanwhile. */
static void soft_stop(void)
{
    uint8_t s;
    for (s = 0; s < 3; s++) {
        hal_pwm(s, 0); hal_sw(s, 0);
        hal_pwm((uint8_t)(s + 3), 0); hal_sw((uint8_t)(s + 3), 0);
        hal_delay_ms(75);
    }
}

static void stop_run(uint8_t why)
{
    run = 0; stop_reason = why;
    tele_event(EV_STOPPED, why);
    chg_abort();
    soft_stop();
    hal_global(0);
}

/* A fatal condition: everything off, and it stays so until the power is cycled.  The loop goes on (fatal_pass): the host can still read
 * the unit, stop it, or flash it. */
static void go_fatal(uint8_t code)
{
    run = 0; chg_abort();
    hal_all_off();
    screen = 0; fatal_code = code;
    buzz_play(PAT_ERROR);
}

/* ------------------------------------------------------------------------------------------------------------- */
static uint8_t within(uint16_t r, uint16_t t, uint16_t tol) { return r + tol >= t && r < t + tol; }

static uint8_t selftest(void)
{
    uint8_t ph, n;
    uint16_t r[2];
    ctl_rail_reset(rail_duty);
    for (ph = 0; ph < 2; ph++) {
        for (n = 0; n < 100; n++) {
            adc_scan();
            rail_servo(sup_target(ph ? VOLT_4_35 : VOLT_3_80));
            hal_delay_ms(2);
        }
        r[ph] = adc_get(ADC_RAIL);
    }
    cond_test_readings(r[0], r[1]);
    return within(r[0], sup_target(VOLT_3_80), SELFTEST_TOL1) && within(r[1], sup_target(VOLT_4_35), SELFTEST_TOL2);
}

void app_boot(void)
{
    uint8_t n;
    iw_page = 1;

    cfg_load();                                      /* flash reads are safe before anything is powered */
    th_set(settings.theme); apply_limits();
    input_reset(); buzz_reset(); buzz_sounds(settings.button_sound, settings.complete_sound);

    tctx.out = &cout; tctx.in = &cin; tctx.sup = &sout; tctx.rail_duty = &rail_duty;
    tctx.screen = &screen; tctx.run = &run; tctx.rail_hold = &rail_hold; tctx.strap = &strap;
    tctx.stop = &stop_reason; tctx.alarm = &alarm_ui; tctx.stack = &stack_free;
    tele_init(&tctx);

    hal_power(1);                                    /* main power enable, first on */
    strap = hal_strap();
    if (!strap) hal_profile(1);                      /* P5.3 set when the strap is low */
    rail_duty = 100; hal_rail(100);                  /* rail PWM starts at 100/400 */
    ctl_rail_reset(rail_duty);
    hal_irq_on();

    adc_prime();
    for (n = 0; n < BOOT_RAIL_PASSES; n++) {         /* the rail comes up under the regulator; what is wrong with the supply or the rail is the main loop's */
        adc_scan(); rail_servo(sup_setpoint(settings.volt));
        tele_pass(PH_RAIL_WAIT);
        hal_delay_ms(2);
    }
    lcd_init();                                      /* may be lost, see the logo */

    /* the logo waits until the rail has settled: an init made while the rail is being brought up
       can leave the panel black (cold starts), one made after it always worked */
    tele_pass(PH_SPLASH);
    lcd_init();
    ui_splash();
    buzz_play(PAT_BOOT);
    hal_delay_ms(2000);

    sup_reset();

    ui_main_init();
    adc_prime();
    bg_ref = adc_get(ADC_BANDGAP); lcd_cnt = 0; bg_quiet = 0;
    t_next = hal_ticks();
    run = 0; stop_reason = 0; alarm_ui = 0; screen = 0;
    fatal_code = cond = 0; cond_forget(); test_ok = test_tries = 0; test_at = 0;
    lim_reset();
    chg_init();
    stack_free = hal_stack_free();                   /* after the boot, which may go deepest; then about once a second */
}

/* ------------------------------------------------------------------------------------------------------------- */
/* main-screen changes: written once, a while after the last tap or when charging starts */
static void save_main(void) { save_at = 0; cfg_save(); }
static void save_later(void) { save_at = hal_ms() + SAVE_DELAY_MS; if (!save_at) save_at = 1; }

static uint8_t start_run(void)
{
    uint8_t k, any_battery = 0;

    if (save_at) save_main();
    if (run || sout.stop != STOP_NONE || fatal_code || !test_ok) return 0;

    for (k = 0; k < NPORTS; k++) {
        if (cout.v[k] >= V_DEAD) {
            any_battery = 1;
            break;
        }
    }

    if (!any_battery) return 0;

    run = 1; stop_reason = 0; chg_start(); lim_reset();
    return 1;
}

/* ---- screens: the menu, the diagnostics pages it leads to, developer mode ---- */
static void show(uint8_t s)
{
    screen = s; text_row = 0;
    if (s == SCR_DEV) ui_message(R_BAD, "DEV MODE", "HOLD BOTH KEYS TO EXIT", 0, 0);
    else if (s == SCR_MENU) ui_menu_init();
    else ui_text_enter();
}

/* developer mode (dev.h): every output off first, the rail stays regulated where it is */
static void dev_enter(uint8_t session)
{
    if (screen && screen != SCR_DEV) cfg_save();     /* the menu may have been open: its values are applied, keep them */
    outputs_off();
    dev_reset(sup_setpoint(settings.volt), rail_duty, strap || settings.usb_off ? 0 : DF_PROFILE, session);     /* the profile pin as at boot */
    if (screen != SCR_DEV) show(SCR_DEV);
}

static void dev_leave(void)
{
    outputs_off();
    hal_profile(!strap);
    ctl_rail_reset(rail_duty);
    chg_init(); lim_reset();
    screen = 0;
    ui_main_init();
    buzz_play(PAT_KEY);
}

/* one menu item set by the host (USB.md, command 11): a value the menu would not offer is refused; it applies at once, as in the menu */
static uint8_t set_item(uint8_t item, uint8_t v)
{
    switch (item) {
    case 0: if (cfg_valid_ilim(v) != v) return 0; settings.ilim = v; break;
    case 1: if (cfg_valid_vmin(v) != v) return 0; settings.vmin = v; break;
    case 2: if (v > 1) return 0; settings.vcut = v; break;
    case 3: if (cfg_valid_lmode(v) != v) return 0; settings.lmode = v; break;
    case 4: if (v > 1) return 0; settings.button_sound = settings.complete_sound = v; break;
    case 5: if (cfg_valid_theme(v) != v) return 0; settings.theme = v; break;
    case 6: if (v > 1) return 0; settings.usb_off = v; break;
    default: return 0;
    }
    buzz_sounds(settings.button_sound, settings.complete_sound);
    if (settings.usb_off) hal_profile(0);
    if (settings.theme != th_get()) { th_set(settings.theme); ui_main_init(); }
    apply_limits();
    cfg_save();
    return 1;
}

/* host commands (USB.md): executed here, in the main loop, with the same rules as the buttons */
static void usb_service(void)
{
    uint8_t c[USB_CMD], res = 0;
    if (!usb_cmd_get(c)) return;
    switch (c[0]) {
    case CMD_STOP: if (run) stop_run(STOP_USER); break;                                       /* stop (always allowed) */
    case CMD_START: res = screen != SCR_DEV && start_run() ? 0 : 1; break;                    /* start (not in developer mode) */
    case CMD_SET_CURRENT:                                                                            /* set current (units), not while running */
        if (run || !cal_cur_valid(c[1])) { res = 1; break; }
        settings.cur = c[1]; cfg_save();
        break;
    case CMD_SET_VOLTAGE:                                                                            /* set the target voltage, not while running */
        if (run || c[1] >= NVOLTS) { res = 1; break; }
        settings.volt = c[1]; cfg_save();
        break;
    case CMD_PING: break;                                                                     /* ping */
    case CMD_ISP: if (run) { res = 1; break; } hal_reboot_isp(); break;                      /* reboot into the USB ISP loader (not while charging) */
    case CMD_DEV_ENTER:                                                                            /* developer mode, byte 1 = session (not while charging, */
        if (run || fatal_code || (screen == SCR_DEV && dev_taken(c[1]))) { res = 1; break; }   /* nor while another host drives it) */
        dev_enter(c[1]);
        break;
    case CMD_DEV_SET: if (screen != SCR_DEV || !dev_set(c)) res = 1; break;                     /* developer mode: the outputs (the owner only) */
    case CMD_DEV_LEAVE: if (screen == SCR_DEV) dev_leave(); break;                                 /* leave developer mode */
    case CMD_PORT_VALUE:                                                                           /* one port's value (portset.h): byte 1 = port, */
        if (run || c[1] >= NPORTS || !portset_valid(c[3]) || (screen == SCR_PORTS && portset_editing())) { res = 1; break; }   /* byte 3 */
        portset_put(c[1], c[3]); cfg_save();
        break;
    case CMD_SET_ITEM: res = screen || !set_item(c[1], c[3]); break;                              /* a menu item: byte 1 = item, byte 3 = value; main screen only */
    default: res = 2; break;
    }
    tele_cmd(c[2], res);
}

static void menu_enter(void)
{
    menu_open();
    ui_menu_init();
    show(SCR_MENU);
}

/* close: the values were applied live, now they are saved (the page is written only when something changed) */
static void menu_leave(void)
{
    cfg_save();
    screen = 0;
    ui_main_init();
}

/* shared result handling for the per-port settings mode */
static void mode_result(uint8_t a, void (*leave)(void))
{
    if (a == MA_LOCKED) buzz_play(PAT_ERROR);
    else if (a == MA_EXIT) { leave(); buzz_play(PAT_KEY); }
    else if (a) buzz_play(PAT_KEY);
}

static void menu_key(uint8_t ev)
{
    uint8_t result = menu_event(ev);
    buzz_sounds(settings.button_sound, settings.complete_sound);
    if (result == MA_EXIT) menu_leave();
    if (result == MA_EXIT || result == MA_CHANGED) buzz_play(PAT_KEY);
}

/* the port settings mode on the main screen: drawn over it, saved when it closes */
static void ports_enter(void) { portset_open(run); screen = SCR_PORTS; ui_main_init(); }
static void ports_leave(void) { cfg_save(); screen = 0; ui_main_init(); }

static void ports_key(uint8_t ev) { mode_result(portset_event(ev), ports_leave); }

static void handle_buttons(void)
{
    uint8_t ev;
    input_style(screen == SCR_MENU ? IS_MAIN : screen ? IS_NAV : IS_MAIN);
    while ((ev = input_get()) != EV_NONE) {
        if (screen == SCR_DEV) { if (ev == EV_BACK) dev_leave(); continue; }     /* the buttons are only watched (page 3) */
        if (screen == SCR_MENU) { menu_key(ev); continue; }
        if (screen == SCR_PORTS) { ports_key(ev); continue; }
        if (screen) {                                    /* diagnostics: right = next page, left = previous, BACK = the menu */
            if (ev == EV_B2) show((uint8_t)(screen % DBG_PAGES + 1));
            else if (ev == EV_B1) show((uint8_t)(screen == 1 ? DBG_PAGES : screen - 1));
            else if (ev == EV_BACK) { show(SCR_MENU); buzz_play(PAT_KEY); }
            continue;
        }
        if (cond) {                                      /* a condition is on the screen: the menu is the way out (DISABLE USB POWER) */
            if (ev == EV_OK) { menu_enter(); buzz_play(PAT_KEY); }
            continue;
        }
        /* Inertia controls: short chord opens per-port settings; long chord opens the four-option menu. */
        switch (ev) {
        case EV_B1:
            if (!run) { settings.cur = cal_ma_step_up(settings.cur); buzz_play(PAT_KEY); save_later(); }
            break;
        case EV_B1_LONG:
            if (run) stop_run(STOP_USER); else start_run();
            buzz_play(PAT_KEY);
            break;
        case EV_B2:
            if (!run) { settings.volt = (uint8_t)((settings.volt + 1) % NVOLTS); save_later(); }
            buzz_play(PAT_KEY);
            break;
        case EV_B2_LONG:
            if (iw_page == 2 && run) stop_run(STOP_USER);
            iw_page = iw_page == 1 ? 2 : 1;
            ui_inertia_init(iw_page);
            buzz_play(PAT_KEY);
            break;
        case EV_OK: ports_enter(); buzz_play(PAT_KEY); break;
        case EV_BACK: menu_enter(); buzz_play(PAT_KEY); break;
        }
        continue;
    }
}

/* The rail self-test (rail authority: it must servo to the 3.80 V and 4.35 V levels), once, as soon as nothing waits and the rail is up.  A
 * low input is not a failure of it: that waits first.  Starting a run needs it passed. */
static void test_step(void)
{
    if (selftest()) test_ok = 1;
    else if (++test_tries >= TEST_TRIES) go_fatal(SF_TEST);
    else test_at = hal_ms() + 1000;
    sup_reset();                                     /* the rail went through two levels: its counters start again */
}

/* A fatal condition: nothing is driven, nothing but the host link works. */
static void fatal_pass(void)
{
    hal_all_off();
    while (input_get() != EV_NONE) ;
    usb_service();
    cond_show(fatal_code);
    tele_pass(PH_FATAL);
}

/* one control pass takes PASS_TICKS: wait for its start */
static void pace(void)
{
    while ((int32_t)(hal_ticks() - t_next) < 0) ;
    t_next += PASS_TICKS;
    if ((int32_t)(hal_ticks() - t_next) > 4 * PASS_TICKS) t_next = hal_ticks();       /* fell behind: do not burst */
}

/* Supervision (sup.h): the input, VCC and the rail.  A condition that waits to clear (cond) shows on the screen; a fatal one ends the
   pass (returns 0).  The rail self-test runs here once nothing waits. */
static uint8_t supervise(void)
{
    sin.vin = adc_get(ADC_VIN); sin.rail = adc_get(ADC_RAIL); sin.rail_sat = adc_saturated(ADC_RAIL); sin.bandgap = adc_get(ADC_BANDGAP); sin.adc0 = adc_get(0);
    sin.setpoint = screen == SCR_DEV ? dev_setpoint() : sup_setpoint(settings.volt);
    sup_pass(&sin, &sout);
    if (sout.fatal) { go_fatal(sout.fatal); return 0; }
    cond = sout.stop;                                /* STOP_VIN, STOP_VCC, STOP_RAIL: waiting, on the screen */
    if (!test_ok && screen != SCR_DEV && !run && !cond && sout.rail_up && (int32_t)(hal_ms() - test_at) >= 0) test_step();
    if (!cond && !test_ok && test_tries) cond = C_TESTING;
    return 1;
}

/* What the open screen needs every pass: the port settings close after 10 s without a key; the menu's values apply while they are
   edited and are saved when it closes */
static void mode_pass(void)
{
    if (screen == SCR_PORTS) {
        portset_context(run);
        if (portset_pass() == MA_EXIT) ports_leave();
    } else if (screen && screen != SCR_DEV) {
        buzz_sounds(settings.button_sound, settings.complete_sound);
        if (settings.usb_off) hal_profile(0);        /* DISABLE USB POWER takes effect at once; turning it off again waits for the next start */
        if (settings.theme != th_get()) { th_set(settings.theme); show(screen); }   /* repaint the menu in the new colours */
        apply_limits();

    }
}

/* Display self-healing: re-send the panel settings about once a second; after a sudden VCC dip (bandgap count jumps off its baseline)
   also repaint everything, since a glitch can scramble the panel's rotation, colours and picture */
static void lcd_watch(void)
{
    int16_t d = (int16_t)sin.bandgap - (int16_t)bg_ref;
    bg_ref = (uint16_t)((int16_t)bg_ref + (d >> 5));
    if (bg_quiet) bg_quiet--;
    if ((d > BG_GLITCH || d < -BG_GLITCH) && !bg_quiet) {         /* at most once a second: a supply falling over many steps would repaint all the way */
        bg_ref = sin.bandgap; bg_quiet = LCD_RECONFIG_PASSES;
        lcd_wake(); hal_delay_ms(5); lcd_reconfig();
        if (screen) show(screen); else if (!cond) ui_main_init();
        cond_forget();                               /* a condition on the screen is drawn again */
    } else if (++lcd_cnt == LCD_RECONFIG_PASSES - 2) {
        lcd_wake();                                  /* the settings follow two passes (9 ms) later: no busy wait */
    } else if (lcd_cnt >= LCD_RECONFIG_PASSES) {
        lcd_cnt = 0;
        lcd_reconfig();
    }
}

/* The user limits (limits.h): the gate on the port duties, or a stop when a STOP-mode limit is exceeded */
static void limit_pass(void)
{
    uint8_t k;
    if (run && !rail_hold) {
        for (k = 0; k < NPORTS; k++) {
            lim_in.charging[k] = cout.state[k] == PS_CHARGE; lim_in.want[k] = cout.want[k];
            lim_in.v[k] = cout.v[k]; lim_in.i[k] = cout.i[k]; lim_in.up[k] = cout.up[k];
        }
        lim_in.rail = adc_get(ADC_RAIL); lim_in.vin = adc_get(ADC_VIN);
        lim_pass();
        if (lim_out.trip) { stop_run(STOP_VLIM); buzz_play(PAT_ERROR); }
    } else {
        lim_reset();
    }
    cin.lim = lim_out.on; cin.rise = lim_out.rise; cin.cut = lim_out.cut; cin.excess = lim_out.excess;
}

/* The charger: the readings and settings in, the duties and switch pins out (not while the rail is paused: nothing is driven then) */
static void charge_pass(void)
{
    static uint8_t XD on;
    uint8_t k;
    for (k = 0; k < NPORTS; k++) { cin.v_now[k] = adc_now(port_v_ch(k)); cin.i_now[k] = adc_now(port_i_ch(k)); }
    cin.rail = adc_get(ADC_RAIL);
    cin.tgt = sup_target(settings.volt); cin.setpoint = sup_setpoint(settings.volt); cin.run = run; cin.ir_enable = 1;
    for (k = 0; k < NPORTS; k++) { cin.iset[k] = portset_current(k); cin.en[k] = portset_on(k); }
    if (rail_hold) { outputs_off(); chg_cut(); return; }
    chg_pass(&cin, &cout);

    if (!run) {
        for (k = 0; k < NPORTS; k++) { hal_pwm(k, 0); hal_sw(k, cout.sw[k]); }
        hal_global(0);                              /* independent IR test only uses the per-port bleed switch */
        return;
    }
    for (on = k = 0; k < NPORTS; k++) on |= cout.state[k] == PS_CHARGE;
    hal_global(on);                                  /* the port path is connected only while a port charges: a cell above the rail would feed it */
    for (k = 0; k < NPORTS; k++) {
        hal_pwm(k, cout.duty[k]);
        hal_sw(k, cout.sw[k]);
        if (cout.event[k] == CE_FULL) { buzz_play(PAT_DONE); tele_event(EV_PORT_FULL, k); }
        if (cout.event[k] == CE_FAULT) { buzz_play(PAT_ERROR); tele_event(EV_PORT_FAULT, k); }
    }
}

/* what the main screen shows (ui.h) */
static void ui_fill(void)
{
    uint8_t k;
    static uint32_t XD progress_at;
    static uint8_t XD progress_cache[NPORTS], progress_valid;
    uint32_t now_ms;
    ui.run = run; ui.volt = settings.volt; ui.iset = settings.cur; ui.vin = sin.vin; ui.tgt = cin.tgt; ui.alarm = alarm_ui == STOP_VLIM ? STOP_VLIM : STOP_NONE;      /* the others are screens of their own */
    ui.blink = (uint8_t)((hal_ms() >> 9) & 1);
    ui.tphase = (uint8_t)(((hal_ms() >> 10) & 3) == 3);
    if (!run || (int32_t)(hal_ms() - view_at) >= VIEW_MS) view = 0;
    ui.view = view;
    ui.slot = (uint8_t)((uint16_t)(hal_ms() >> 10) % 12);            /* 12 = 2 x 3 x 2: a tile with 2, 3 or 4 items gives each the same turns */
    ui.usb_off = settings.usb_off;
    ui.charge_progress = settings.charge_progress;
    ui.cell_resistance = settings.cell_resistance;
    ui.ps = screen != SCR_PORTS ? 0 : portset_editing() ? 2 : 1; ui.sel = portset_port(); ui.locked = portset_locked();
    {
        static uint16_t XD peak[NPORTS];
        static uint8_t XD low_count[NPORTS], removed;
        ui.present = 0;
        for (k = 0; k < NPORTS; k++) {
            uint16_t raw = adc_now(port_v_ch(k));
            uint8_t bit = (uint8_t)(1u << k);

            if (raw < V_DEAD) {
                peak[k] = 0;
                low_count[k] = 0;
                removed &= (uint8_t)~bit;
            } else if (removed & bit) {
                if ((uint32_t)raw * 100u > (uint32_t)peak[k] * 85u) {
                    removed &= (uint8_t)~bit;
                    peak[k] = raw;
                }
            } else if (raw > peak[k]) {
                peak[k] = raw;
                low_count[k] = 0;
            } else if (peak[k] && (uint32_t)raw * 100u < (uint32_t)peak[k] * 70u) {
                if (++low_count[k] >= 3) removed |= bit;
            } else {
                low_count[k] = 0;
            }

            if (raw >= V_DEAD && !(removed & bit))
                ui.present |= bit;
        }
    }
    {
        now_ms = hal_ms();
        if (!progress_valid || (uint32_t)(now_ms - progress_at) >= 250u) {
            progress_at = now_ms;
            progress_valid = 1;
            for (k = 0; k < NPORTS; k++) {
                uint16_t now_v = cout.v[k], target = cin.tgt;
                uint16_t low = (uint16_t)(3000UL * 4096UL / 4500UL);
                uint16_t high = sup_target(VOLT_4_35);
                uint16_t n, d;

                /* Use fixed voltage references, not the voltage seen when this cell was inserted.
                   That makes the percentage comparable between cells and avoids tiny start-to-target
                   spans exaggerating normal ADC noise. It is voltage progress, not state of charge. */
                /* 100% is reserved for the controller's actual FULL state.
                   Voltage progress can reach the target before the rest/bleed
                   checks have accepted the cell, so cap every active state at 99%. */
                if (cout.state[k] == PS_FULL) {
                    progress_cache[k] = 100;
                } else if (settings.volt == VOLT_3_80 || settings.volt == VOLT_3_85) {
                    if (now_v >= high) progress_cache[k] = 0;
                    else if (now_v <= target) progress_cache[k] = 99;
                    else {
                        n = (uint16_t)(high - now_v) * 25u;
                        d = (uint16_t)((high - target) >> 2);
                        progress_cache[k] = (uint8_t)(n / d);
                        if (progress_cache[k] > 99u) progress_cache[k] = 99u;
                    }
                } else {
                    if (now_v <= low) progress_cache[k] = 0;
                    else if (now_v >= target) progress_cache[k] = 99;
                    else {
                        n = (uint16_t)(now_v - low) * 25u;
                        d = (uint16_t)((target - low) >> 2);
                        progress_cache[k] = (uint8_t)(n / d);
                        if (progress_cache[k] > 99u) progress_cache[k] = 99u;
                    }
                }
            }
        }
    }
    for (k = 0; k < NPORTS; k++) {
        ui.state[k] = cout.state[k]; ui.v[k] = cout.v[k]; ui.i[k] = cout.i[k]; ui.parked[k] = (uint8_t)(cout.held[k] == 2);
        ui.ir_mohm[k] = cout.ir_mohm[k];
        ui.progress[k] = progress_cache[k];
        ui.set[k] = portset_get(k); ui.want[k] = cin.iset[k];
        ui.mah[k] = chg_mah(cout.net[k]);
    }
}

/* what the diagnostics pages show (dbgscr.h) */
static void dbg_fill(void)
{
    uint8_t n;
    dbg_view.ms = hal_ms();
    for (n = 0; n < NADC; n++) dbg_view.adc[n] = adc_raw(n);
    for (n = 0; n < NPORTS; n++) {
        dbg_view.v[n] = cout.v[n]; dbg_view.i[n] = cout.i[n]; dbg_view.duty[n] = cout.duty[n];
        dbg_view.state[n] = cout.state[n]; dbg_view.sw[n] = cout.sw[n]; dbg_view.held[n] = cout.held[n];
        dbg_view.ir_mohm[n] = cout.ir_mohm[n];
        dbg_view.ir_base[n] = cout.ir_dbg_base[n];
        dbg_view.ir_loaded[n] = cout.ir_dbg_loaded[n];
        dbg_view.ir_drop[n] = cout.ir_dbg_drop[n];
    }
    dbg_view.rail = cin.rail; dbg_view.rail_duty = (uint16_t)rail_duty; dbg_view.vin = sin.vin; dbg_view.bandgap = sin.bandgap;
    dbg_view.run = run; dbg_view.stop = stop_reason; dbg_view.alarm = alarm_ui;
    dbg_view.strap = strap; dbg_view.stack = stack_free; dbg_view.rail_hold = rail_hold; dbg_view.fan = sout.fan; dbg_view.usb = usb_configured();
}

/* One piece of the display per pass (the bus is slow): a row of the menu or of a diagnostics page, the screen of a condition, or one
   element of the main screen. */
static void display_pass(void)
{
    ui_fill();
    if (run && ui.present == 0) {
        stop_run(STOP_USER);
        ui.run = 0;
    }
    if (screen && screen != SCR_MENU && screen != SCR_PORTS) {
        dbg_fill();
        ui_text_row(text_row, dbg_text(screen, text_row), text_row == 0 ? th(R_INFO) : th(R_TEXT));
        if (++text_row == DBG_ROWS) text_row = 0;
        cond_forget();
    } else if (screen == SCR_MENU) {
        ui_menu_step(menu_selected(), menu_values());
        cond_forget();
    } else if (cond && screen == 0) {
        cond_show(cond);                             /* the screen of the condition replaces the main screen */
    } else {
        if (cond_shown()) { cond_forget(); ui_main_init(); }              /* the condition is over: the main screen again */
        ui_inertia_step(&ui, iw_page);                    /* compact settings or six-port dashboard */
    }
}

void app_pass(void)
{
    pace();
    adc_scan();
    if (!++stack_div) stack_free = hal_stack_free();
    if (fatal_code) { fatal_pass(); return; }
    handle_buttons();
    usb_service();
    if (save_at && (int32_t)(hal_ms() - save_at) >= 0) save_main();
    mode_pass();
    if (screen != SCR_DEV) rail_servo(sup_setpoint(settings.volt));              /* developer mode runs the rail itself */

    if (!supervise()) return;
    lcd_watch();

    alarm_ui = sout.stop ? sout.stop : !run && stop_reason == STOP_VLIM ? STOP_VLIM : STOP_NONE;
    if (run && sout.stop != STOP_NONE && sout.stop != STOP_RAIL) stop_run(sout.stop);
    /* the rail out of band for long is a pause, not a stop: nothing is driven, charging resumes by itself with a fresh soft ramp */
    rail_hold = (uint8_t)(run && sout.stop == STOP_RAIL);
    if (screen == SCR_DEV) {                         /* developer mode: the host drives the outputs, the guards in dev.c */
        rail_duty = dev_pass(sout.stop == STOP_VIN || sout.stop == STOP_VCC, sout.fan);
        tele_pass(PH_RUN);
        return;
    }
    hal_fan(sout.fan);
    if (sout.stop == STOP_RAIL && !buzz_busy()) buzz_play(PAT_RAIL_ALARM);

    limit_pass();
    charge_pass();

    display_pass();
    tele_pass(PH_RUN);
}
