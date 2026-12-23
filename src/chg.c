#include "chg.h"
#include "ctl.h"

/* ---- thresholds relative to the target voltage T, in vu (adc.h: 1.0986 mV) -------------------------------------------- */
#define WIN_LO          20      /* probe / rest: the FULL window is [T-20, T+10) */
#define WIN_HI          10
#define V_OVER          45      /* charging, above the rail and above T+45 (~50 mV): over-voltage fault */
#define HOLD_LO         30      /* FULL holds while T-30 <= V <= T+45: wider than the window that leads into it, so it does not */
#define HOLD_HI         45      /* bounce between FULL and BLEED */
#define RAIL_MARGIN     30      /* "V <= rail+30" = the port is not above the supply */
#define RAMP_END_MARGIN 30      /* soft ramp ends when V > S-30 */

/* ---- timers, in control passes (4.5 ms) ------------------------------------------------------------------------- */
#define T_PROBE         4       /* settle with the output off before classifying  */
#define T_TAIL          8000    /* V>=T-20 and I<=5 for this long -> rest test (36 s) */
#define T_OPEN          450     /* CHARGE, past the soft ramp, no current at all for this long -> rest test (2 s) */
#define T_REST          230     /* output off while resting */
#define REST_DROP       250     /* a pin that fell this far (0.27 V) while resting is not holding a cell: it stays off until it is gone */
#define T_RAMP_STEP     100     /* soft start: a step every this many passes ... */
#define RAMP_GROW       8       /* ... of 1 + duty / 8 counts: a cell close to the rail needs many counts per amp, so the step follows the duty */
#define T_OC            200     /* over-current persistence */
#define T_OVER          100     /* over-voltage persistence */
#define T_FULL_OUT      500     /* FULL: outside the hold window this long -> test again (below) or bleed (above) */
#define T_BLEED_SETTLE  8       /* BLEED: the reading has settled under the bleed load after this many passes */
#define T_REMOVED       6       /* V < 1.00 V this long = cell removed */
#define I_OPEN          2       /* "no current": 29 mA, the offset of the sense input */
#define T_HELD          222     /* the limits held the port within this many passes (1 s): its current says nothing about the cell */
#define DUTY_MIN        2       /* the lowest duty while charging (1 is not used) */

/* A full cell far above the rail (a storage target: 4.3 V against 3.8 V) holds the rail up through the port path while a port charges, to
   about its own voltage less 0.45 V, and the regulator cannot pull it down.  The rail is the charging cells' voltage limit, so while such
   a cell (a feeder) is there no port charges: they WAIT, and the feeder bleeds down. */
#define FEED_ON         420     /* a cell more than this above the rail setpoint (0.46 V) is a feeder ... */
#define FEED_OFF        365     /* ... until it is back under this (0.40 V): the gap is the bleed's sag and rebound */
/* the net charge counts in 1/16 iu (a shift: no multiply routines, they cost stack), so the bleed's small steps are not lost to rounding; the
   bleed load takes vu x 1.0986 mV / 18 ohm = vu / 240 iu = vu x 273 / 4096 of those per pass, and 273 = 256 + 16 + 1 */

typedef struct {
    uint8_t  st;                 /* PS_* */
    uint16_t duty;               /* PWM compare, 0..PWM_PERIOD */
    uint8_t  sw;                 /* switch pin: 0 = charge path, 1 = bleed path */
    uint16_t v, i;               /* filtered readings: port voltage (vu), current (iu) */
    uint16_t v_rest, v_sum;      /* REST / BLEED: resting voltage and measurement accumulator */
    uint8_t  t_bleed;             /* BLEED: passes so far */
    uint16_t drop;              /* BLEED: voltage drop under load (vu) */
    uint16_t ir_mohm;           /* last bleed-load resistance estimate; 0xFFFF until measured */
    uint16_t ir_sum, ir_base;   /* independent IR test accumulators */
    uint16_t ir_dbg_base, ir_dbg_loaded, ir_dbg_drop;
    uint8_t  ir_phase, ir_count;
    uint8_t  iset;               /* working current setting */
    uint8_t  ramp, ramp_div;     /* soft start: in the ramp, and passes until its next step */
    uint16_t t_tail, t_open, t_rest, t_full, t_probe, t_gone;    /* passes each condition has held, see the T_* defines */
    uint8_t  t_over, oc;         /* passes over the rail / over the current */
    uint8_t  announced;          /* the FULL beep was given for this fill */
    int32_t  net;                /* chg_out_t: what the cell has had */
    uint8_t  est;
    uint16_t v_start;
    uint8_t  want, up, t_held;   /* for the limits: working current, chg_out_t.up, passes left of "held by the limits" */
} port_t;

static port_t XD P[NPORTS], W;

/* the pass inputs, for the state functions below (limits.h style: shared globals, no parameters, direct RAM is full) */
static const chg_in_t XD *IN;
static uint8_t XD K;
static uint8_t XD *EV;
static uint8_t XD feeder;      /* a cell is far above the rail setpoint */
static uint8_t XD ir_active;

static void p_reset(port_t XD *p, uint8_t iset)
{
    p->st = PS_IDLE; p->duty = 0; p->sw = 0;
    p->want = p->up = p->t_held = 0;
    p->iset = iset; p->ramp = 0; p->ramp_div = 0;
    p->t_tail = p->t_open = p->t_rest = p->t_full = p->t_probe = 0;
    p->t_over = p->oc = 0;
    p->t_gone = 0;               /* a removed cell is noticed afresh next time */
    p->announced = 0;
}

void chg_init(void)
{
    uint8_t k;
    chg_abort();                                       /* everything to the idle state */
    for (k = 0; k < NPORTS; k++) {
        P[k].v = P[k].i = 0; P[k].net = 0; P[k].est = 0; P[k].v_start = 0;
        P[k].ir_mohm = 0xFFFFu;                       /* power-on: every connected cell gets a fresh test */
        P[k].ir_dbg_base = P[k].ir_dbg_loaded = P[k].ir_dbg_drop = 0xFFFFu;
    }
}

void chg_start(void)
{
    uint8_t k;
    chg_abort();
    for (k = 0; k < NPORTS; k++) {
        P[k].v = P[k].i = 0;
        P[k].net = 0; P[k].est = 0; P[k].v_start = 0;
    }                                               /* reset run counters, retain each cell's IR */
}

void chg_abort(void)
{
    uint8_t k;
    for (k = 0; k < NPORTS; k++) {
        p_reset(&P[k], 0);                             /* keeps the filtered v, i and last IR */
        P[k].ir_phase = P[k].ir_count = 0;
        P[k].ir_sum = P[k].ir_base = 0;
    }
    ir_active = 0xFFu;
    feeder = 0;
}

void chg_cut(void)
{
    uint8_t k;
    for (k = 0; k < NPORTS; k++) { P[k].duty = 0; P[k].ramp = 1; P[k].ramp_div = 0; }
}

/* per-port constant-current regulator: soft ramp (about 1/8 of the way to the setting per step, whatever the cell), then duty += (Iset - I) / 2 */
static void cc(void)
{
    if (W.duty == 0 && !W.t_held) W.ramp = 1;          /* held by the limits: no soft start, the gate paces the rise */
    if (W.ramp) {
        if (W.duty == 0) W.duty = DUTY_MIN;
        if (++W.ramp_div >= T_RAMP_STEP) { W.ramp_div = 0; W.duty += 1 + W.duty / RAMP_GROW; }
        if (W.duty >= PWM_PERIOD) { W.duty = PWM_PERIOD; W.ramp = 0; }
        if (W.i >= W.iset) W.ramp = 0;
        if (W.v > IN->setpoint - RAMP_END_MARGIN) W.ramp = 0;
    } else {
        W.duty = (uint16_t)ctl_port_step((int16_t)W.duty, (int16_t)W.iset, (int16_t)W.i);
    }
    if (W.duty == 1) W.duty = DUTY_MIN;
}

/* the limits' gate on what cc() wants: a rise only when the port is let, one count at most (from off: to DUTY_MIN); the port named
   comes down by about the excess (as if the current were proportional to the duty: a duty wound up in a taper comes down fast), from
   DUTY_MIN to off */
static void gate(uint16_t d0)
{
    uint16_t c;
    if (W.t_held) W.t_held--;
    if (W.duty > d0) {
        if (!(IN->rise & (1u << K))) { W.duty = d0; W.t_held = T_HELD; W.ramp = 0; }
        else if (W.duty > (d0 ? d0 + 1 : DUTY_MIN)) W.duty = d0 ? d0 + 1 : DUTY_MIN;
    }
    if (K == IN->cut && W.duty) {
        c = W.i ? (uint16_t)((uint32_t)W.duty * IN->excess / (2u * W.i)) + 1 : W.duty;     /* half per pass: the reading lags */
        if (W.duty > c + DUTY_MIN) W.duty = (uint16_t)(W.duty - c);
        else if (W.duty > DUTY_MIN) W.duty = DUTY_MIN;
        else W.duty = 0;
        W.t_held = T_HELD; W.ramp = 0;
    }
}

/* ---- the state transitions: one function per transition, and the states they lead to ---- */
static uint8_t to_probe(void) { p_reset(&W, IN->iset[K]); return PS_PROBE; }
static uint8_t to_rest(void)  { W.t_rest = 0; W.duty = 0; W.v_rest = W.v; return PS_REST; }
static uint8_t to_wait(void)  { W.duty = 0; return PS_WAIT; }
static uint8_t to_bleed(void) { W.duty = 0; W.v_rest = W.v; W.v_sum = 0; W.t_bleed = W.drop = 0; return PS_BLEED; }

/* returns 1 if the cell is inside the FULL window used at probe/rest time */
static uint8_t in_full_window(void) { return W.v >= IN->tgt - WIN_LO && W.v < IN->tgt + WIN_HI; }
static uint8_t above_window(void)   { return W.v >= IN->tgt + WIN_HI; }

static uint8_t go_full(void)
{
    W.t_full = 0;
    if (!W.announced) { *EV = CE_FULL; W.announced = 1; }
    return PS_FULL;
}

static uint8_t go_fault(void)
{
    W.duty = 0; W.sw = 0;
    *EV = CE_FAULT;
    return PS_FAULT;
}

/* probe and rest: where the resting cell is decides */
static uint8_t classify(void)
{
    if (in_full_window()) return go_full();
    if (above_window()) return to_bleed();
    if (feeder) return to_wait();
    W.ramp = 1; W.ramp_div = 0;
    return PS_CHARGE;
}

/* ---- one function per state: what the port does this pass, and where it goes next.
   IDLE -> PROBE (cell present, running); PROBE/REST -> CHARGE/FULL/BLEED (classify); CHARGE -> REST (tail / no current)
   or FAULT (over-current / over-voltage); FULL -> PROBE or BLEED (left the hold window); BLEED -> REST (down to the target)
   or FAULT (over 4.40 V); FAULT -> IDLE (cell removed); any -> IDLE (stop, run off, port disabled). ---- */

static uint8_t st_probe(void)
{
    W.duty = 0;
    if (++W.t_probe < T_PROBE) return PS_PROBE;
    return classify();
}

static uint8_t st_charge(void) REENT
{
    uint16_t d0 = W.duty;
    if (feeder) return to_wait();
    W.want = W.iset;
    /* current limit supervision: 2*Iset + 7 for 200 passes */
    if (W.i >= (uint16_t)(2u * IN->iset[K] + 7u)) {
        if (++W.oc >= T_OC) { W.oc = 0; return go_fault(); }
    } else if (W.oc) W.oc--;

    /* a cell pulled while charging: the loop winds the duty up, the pin follows the rail and nothing flows, which looks like the end
       of a taper.  A real cell past its soft ramp always draws something; look at the pin with the output off (the rest test).  A port
       the limits hold down may draw nothing at all */
    if (!W.t_held && !W.ramp && W.i <= I_OPEN) {
        if (++W.t_open >= T_OPEN) { W.t_open = 0; return to_rest(); }
    } else W.t_open = 0;

    if (W.v > IN->rail + RAIL_MARGIN) {
        if (++W.t_over >= T_OVER && W.v > IN->tgt + V_OVER) { W.t_over = 0; return go_fault(); }
    } else {
        if (W.t_held) {
            /* held by the limits: the current says nothing about the cell, so the tail timer stands still */
        } else if (W.v < IN->tgt - WIN_LO) W.t_tail = 0;
        else if (W.i > I_TAIL) { if (W.t_tail) W.t_tail--; }
        else if (++W.t_tail >= T_TAIL) { W.t_tail = 0; return to_rest(); }
        if (W.t_over) W.t_over--;
    }
    cc();
    if (IN->lim) gate(d0); else W.t_held = 0;
    if (W.i + 2 >= W.iset || W.duty >= PWM_PERIOD) W.up = 0;           /* within a reading's noise of the setting: it has what it wants */
    else if (!W.duty) W.up = DUTY_MIN;                                  /* off: unknown, the start is small */
    else { uint16_t n = 1 + (W.i + W.duty / 2) / W.duty; W.up = n > 60 ? 60 : (uint8_t)n; }
    return PS_CHARGE;
}

static uint8_t st_rest(void)
{
    W.duty = 0;
    if (++W.t_rest < T_REST) return PS_REST;
    if (W.v + REST_DROP < W.v_rest) return PS_REST;      /* still falling like a pin with no cell: wait for it to read gone */
    W.t_rest = 0;
    return classify();
}

static uint8_t st_wait(void)
{
    W.duty = 0;
    if (W.v >= V_FAULT) return go_fault();           /* a cell this high is a fault, not a wait (as in BLEED) */
    return feeder ? PS_WAIT : to_rest();             /* the feeder is down: the rest voltage decides again */
}

static uint8_t st_full(void)
{
    W.duty = 0;
    if (W.v >= IN->tgt - HOLD_LO && W.v <= IN->tgt + HOLD_HI) {
        if (W.t_full) W.t_full--;
        return PS_FULL;
    }
    if (++W.t_full >= T_FULL_OUT) {
        return W.v < IN->tgt ? to_probe() : to_bleed();
    }
    return PS_FULL;
}

static uint8_t st_bleed(void)
{
    uint16_t v_loaded, delta;
    uint32_t r;
    W.duty = 0;
    if (W.v >= V_FAULT) return go_fault();

    /* Measure in three stages: average the unloaded voltage, let the bleed load settle,
       then average the loaded voltage. This avoids deriving IR from a single transition
       sample. Eight control passes per stage are about 36 ms each. */
    if (W.t_bleed < T_BLEED_SETTLE) {
        W.v_sum += W.v;
        if (++W.t_bleed == T_BLEED_SETTLE) {
            W.v_rest = W.v_sum >> 3;
            W.v_sum = 0;
        }
        return PS_BLEED;                            /* baseline stage: bleed switch remains off */
    }

    W.sw = 1;                                       /* bleeding: switch high, PWM off */
    if (W.t_bleed < 2u * T_BLEED_SETTLE) {
        W.t_bleed++;                                /* allow the loaded reading to settle */
        return PS_BLEED;
    }
    if (W.t_bleed < 3u * T_BLEED_SETTLE) {
        W.v_sum += W.v;
        if (++W.t_bleed == 3u * T_BLEED_SETTLE) {
            v_loaded = W.v_sum >> 3;
            delta = W.v_rest > v_loaded ? (uint16_t)(W.v_rest - v_loaded) : 0u;
            W.drop = delta;
            r = v_loaded ? ((18000UL * W.drop) / v_loaded > 75UL ? (18000UL * W.drop) / v_loaded - 75UL : 0UL) : 0UL;
            W.ir_mohm = r > 999u ? 999u : (uint16_t)r;
        }
        return PS_BLEED;
    }

    /* The cell springs back when the load ends: stop when its estimated resting voltage
       is at the target, so the following rest test does not start another bleed. */
    if (W.v + W.drop <= IN->tgt) return to_rest();
    return PS_BLEED;
}

static uint8_t st_fault(void)
{
    W.duty = 0; W.sw = 0;
    return PS_FAULT;
}

/* works on W, a copy of the port: fixed addresses are much cheaper on the 8051 than access through a pointer */
static void one_port(const chg_in_t XD *in, uint8_t k, uint8_t XD *ev)
{
    IN = in; K = k; EV = ev;

    /* measurement filters: V = (V + 3*adc)/4 twice per pass, I = (I + adc)/2 */
    W.v = (uint16_t)((W.v + 3u * in->v_now[k]) >> 2);
    W.v = (uint16_t)((W.v + 3u * in->v_now[k]) >> 2);
    W.i = (uint16_t)((W.i + (uint32_t)in->i_now[k]) >> 1);

    if (!in->run) {
        W.v = in->v_now[k];  /* idle display and battery detection use the latest ADC reading */
        p_reset(&W, in->iset[k]);
        if (W.v < V_DEAD) { W.drop = W.t_bleed = 0; W.ir_mohm = 0xFFFFu;
        W.ir_dbg_base = W.ir_dbg_loaded = W.ir_dbg_drop = 0xFFFFu; W.v_start = 0; }
        return;
    }
    if (!in->en[k]) {
        p_reset(&W, in->iset[k]);
        if (in->v_now[k] < V_DEAD) { W.drop = W.t_bleed = 0; W.ir_mohm = 0xFFFFu;
        W.ir_dbg_base = W.ir_dbg_loaded = W.ir_dbg_drop = 0xFFFFu; W.v_start = 0; }
        return;
    }

    /* cell present? (1.00 V).  Removal clears everything including a latched fault. */
    if (W.v < V_DEAD) {
        if (W.st != PS_IDLE && ++W.t_gone >= T_REMOVED) { p_reset(&W, in->iset[k]); W.drop = W.t_bleed = 0; W.ir_mohm = 0xFFFFu;
        W.ir_dbg_base = W.ir_dbg_loaded = W.ir_dbg_drop = 0xFFFFu; W.v_start = 0; }
        else if (W.st == PS_IDLE) { W.iset = in->iset[k]; W.drop = W.t_bleed = 0; W.ir_mohm = 0xFFFFu;
        W.ir_dbg_base = W.ir_dbg_loaded = W.ir_dbg_drop = 0xFFFFu; W.v_start = 0; }
        W.duty = 0; W.sw = 0;
        return;
    }
    W.t_gone = 0;
    if (W.st == PS_IDLE) W.st = to_probe();

    W.iset = in->iset[k];                                      /* working current: the setting */
    W.sw = 0;
    W.want = 0; W.up = 0;
    switch (W.st) {
    case PS_PROBE:  W.st = st_probe();  break;
    case PS_CHARGE: W.st = st_charge(); break;
    case PS_REST:   W.st = st_rest();   break;
    case PS_FULL:   W.st = st_full();   break;
    case PS_BLEED:  W.st = st_bleed();  break;
    case PS_FAULT:  W.st = st_fault();  break;
    case PS_WAIT:   W.st = st_wait();   break;
    default: break;                                            /* PS_IDLE: no cell, or not running */
    }
}

/* Independent IR check. Only one port is tested at a time. Its PWM is held at zero while the
   18 ohm bleed is applied; the other ports and the shared charge enable are left alone. */
static void ir_measure_pass(const chg_in_t XD *in, uint8_t k)
{
    uint16_t loaded, delta;
    uint32_t r;

    if (in->v_now[k] < V_DEAD) {
        p_reset(&W, in->iset[k]);
        W.ir_mohm = 0xFFFFu;
        W.ir_dbg_base = W.ir_dbg_loaded = W.ir_dbg_drop = 0xFFFFu;
        W.ir_phase = W.ir_count = 0;
        W.ir_sum = W.ir_base = 0;
        ir_active = 0xFFu;
        return;
    }

    /* Keep the same filtered voltage/current streams as the charge controller. */
    W.v = (uint16_t)((W.v + 3u * in->v_now[k]) >> 2);
    W.v = (uint16_t)((W.v + 3u * in->v_now[k]) >> 2);
    W.i = (uint16_t)((W.i + (uint32_t)in->i_now[k]) >> 1);
    W.want = W.up = 0;
    W.sw = 0;

    if (W.ir_phase == 0) {                            /* allow a newly inserted cell to settle */
        if (++W.ir_count >= T_BLEED_SETTLE) {
            W.ir_count = 0;
            W.ir_phase = 1;
        }
    } else if (W.ir_phase == 1) {                     /* unloaded baseline: 8 x 4.5 ms */
        W.ir_sum += W.v;
        if (++W.ir_count >= T_BLEED_SETTLE) {
            W.ir_base = W.ir_sum >> 3;
            W.ir_sum = 0;
            W.ir_count = 0;
            W.ir_phase = 2;
        }
    } else if (W.ir_phase == 2) {                     /* apply load and allow it to settle */
        W.sw = 1;
        if (++W.ir_count >= T_BLEED_SETTLE) {
            W.ir_count = 0;
            W.ir_sum = 0;
            W.ir_phase = 3;
        }
    } else if (W.ir_phase == 3) {                     /* loaded average */
        W.sw = 1;
        W.ir_sum += W.v;
        if (++W.ir_count >= T_BLEED_SETTLE) {
            loaded = W.ir_sum >> 3;
            delta = W.ir_base > loaded ? (uint16_t)(W.ir_base - loaded) : 0u;
            r = loaded ? ((18000UL * delta) / loaded > 75UL ? (18000UL * delta) / loaded - 75UL : 0UL) : 0UL;
            W.ir_mohm = r > 999u ? 999u : (uint16_t)r;
            W.ir_dbg_base = W.ir_base;
            W.ir_dbg_loaded = loaded;
            W.ir_dbg_drop = delta;
            W.ir_phase = W.ir_count = 0;
            W.ir_sum = W.ir_base = 0;
            W.sw = 0;
            ir_active = 0xFFu;
        }
    }
}

/* the counters of chg_out_t, once a pass while running: a port with no cell starts again */
static void tally(void) REENT
{
    if (W.st == PS_IDLE) { W.net = 0; W.est = 0; W.v_start = 0; return; }
    if (W.st == PS_CHARGE) W.net += (int32_t)IN->i_now[K] << 4;                       /* the raw reading: the filtered one rounds down */
    else if (W.st == PS_BLEED) { W.net -= (int32_t)(((uint32_t)W.v + ((uint32_t)W.v << 4) + ((uint32_t)W.v << 8)) >> 12); W.est = 1; }
    if (W.net > CHG_NET_MAX) W.net = CHG_NET_MAX; else if (W.net < -CHG_NET_MAX) W.net = -CHG_NET_MAX;
    if (!W.v_start && W.st != PS_PROBE) W.v_start = W.v;             /* the first classification: the probe has settled the reading */
}

static void publish(chg_out_t XD *out, uint8_t k) REENT
{
    out->net[k] = W.net; out->est[k] = W.est; out->v_start[k] = W.v_start;
    out->ir_mohm[k] = W.ir_mohm;
    out->ir_dbg_base[k] = W.ir_dbg_base;
    out->ir_dbg_loaded[k] = W.ir_dbg_loaded;
    out->ir_dbg_drop[k] = W.ir_dbg_drop;
}

/* a feeder is the highest port voltage; every port counts, a disabled one too: its cell is connected all the same */
static void watch_feeders(const chg_in_t XD *in)
{
    static uint8_t XD k;
    static uint16_t XD top;
    for (top = k = 0; k < NPORTS; k++) if (P[k].v > top) top = P[k].v;
    if (top > in->setpoint + FEED_ON) feeder = 1;
    else if (top <= in->setpoint + FEED_OFF) feeder = 0;
}

void chg_pass(const chg_in_t XD *in, chg_out_t XD *out)
{
    uint8_t k;
    watch_feeders(in);
    out->any_active = 0;
    for (k = 0; k < NPORTS; k++) {
        out->event[k] = CE_NONE;
        W = P[k];
        {
            uint8_t ir_override = 0;
            if (ir_active == k) {
                ir_measure_pass(in, k);
                ir_override = 1;
            } else {
                one_port(in, k, &out->event[k]);
                if (in->ir_enable && ir_active == 0xFFu &&
                    W.ir_mohm == 0xFFFFu &&
                    in->v_now[k] >= V_DEAD && in->v_now[k] < V_FAULT &&
                    W.st != PS_BLEED && W.st != PS_FAULT) {
                    ir_active = k;
                    W.ir_phase = 0;
                    W.ir_count = 0;
                    W.ir_sum = W.ir_base = 0;
                    W.ir_dbg_base = W.ir_dbg_loaded = W.ir_dbg_drop = 0xFFFFu;
                    ir_measure_pass(in, k);
                    ir_override = 1;
                }
            }
            if (in->run && !ir_override) tally();
            P[k] = W;
            out->duty[k] = ir_override ? 0 : W.duty;
        }
        out->sw[k] = W.sw;
        out->state[k] = W.st;
        out->want[k] = W.want;
        out->up[k] = W.st == PS_CHARGE ? W.up : 0;
        out->held[k] = W.st != PS_CHARGE || !W.t_held ? 0 : W.i <= I_OPEN ? 2 : 1;
        out->v[k] = W.v;
        out->i[k] = W.i;
        publish(out, k);
        if (W.st == PS_CHARGE || W.st == PS_BLEED) out->any_active = 1;
    }
}

/* by shifts and subtraction: the 32-bit divide of the compiler needs more direct RAM than is left */
int16_t chg_mah(int32_t net)
{
    static uint32_t XD n, d;
    static uint16_t XD q;
    static uint8_t XD b;
    n = (uint32_t)(net < 0 ? -net : net) >> 7;
    d = CHG_NET_PER_MAH >> 7;                                /* 873600 = 128 x 6825 */
    for (q = 0, b = 12; b;) {
        b--;
        if (n >= d << b) { n -= d << b; q |= (uint16_t)(1u << b); }
    }
    return net < 0 ? -(int16_t)q : (int16_t)q;
}
