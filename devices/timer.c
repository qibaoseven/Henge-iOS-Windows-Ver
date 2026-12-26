#include "timer.h"

#include <stdio.h>
#include <stdlib.h>

#include "sysreg.h"

static int timer_log(void) {
    static int v = -1;
    if (v < 0) v = getenv("HV_TIMER_LOG") != NULL;
    return v;
}

static uint64_t one(HvGic *g, int c, int ppi, uint64_t ctl, uint64_t cval, uint64_t now, uint64_t offset) {
    int enabled = (ctl & 1) && !(ctl & 2);
    int fired = enabled && now - offset >= cval;
    /* HV_TIMER_LOG: a timer that fires more than 100 ms after its compare value says the
       guest asked to sleep and nobody woke the CPU when it should have. */
    if (fired && timer_log()) {
        static int n;
        int64_t late = (int64_t)(now - offset - cval);
        if (late > 2400000 && n < 400) {
            n++;
            fprintf(stderr, "hengevm: timer-fire %.3fs c%d %s late=%.3fs cval=%llx now=%llx\n", now / 24000000.0, c,
                    ppi == HV_PPI_VTIMER ? "vt" : "pt", (double)late / 24000000.0, (unsigned long long)cval,
                    (unsigned long long)(now - offset));
        }
    }
    hv_gicv3_set_ppi(g, c, ppi, fired);
    /* Deadline in host counter units; nothing to wait for if off or already firing. */
    return enabled && !fired ? cval + offset : 0;
}

uint64_t hv_timer_update(HvGic *g, HvCpu *cpu) {
    uint64_t now = hv_counter();
    uint64_t v = one(g, (int)cpu->index, HV_PPI_VTIMER, cpu->cntv_ctl, cpu->cntv_cval, now, cpu->cntvoff);
    uint64_t p = one(g, (int)cpu->index, HV_PPI_PTIMER, cpu->cntp_ctl, cpu->cntp_cval, now, 0);
    if (!v) return p;
    if (!p) return v;
    return v < p ? v : p;
}