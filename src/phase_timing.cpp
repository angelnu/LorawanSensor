#include "phase_timing.h"

#ifdef PHASE_TIMING

#include "config.h"

uint32_t ph_t0, ph_res, ph_setupo, ph_li0, ph_li1, ph_lp0, ph_lp1,
         ph_lr1, ph_c0, ph_c1, ph_sl0, ph_sl1, ph_tx0, ph_tx1, ph_end;
uint16_t ph_vit;

void ph_report() {
    uint32_t wake  = ph_res   - ph_t0;
    uint32_t setup = ph_setupo - ph_res;
    uint32_t linit = ph_li1   - ph_li0;
    uint32_t poll  = ph_lp1   - ph_lp0;
    uint32_t lread = ph_lr1   - ph_lp1;
    uint32_t comb  = ph_c1    - ph_c0;
    uint32_t sleepr = ph_sl1  - ph_sl0;
    uint32_t tx    = ph_tx0 ? (ph_tx1 - ph_tx0) : 0;
    uint32_t tot   = ph_end   - ph_t0;
    // whatever is not covered by an explicit phase (prints, threshold math, ...)
    uint32_t used  = wake + setup + poll + lread + comb + sleepr + tx;
    uint32_t resid = (tot > used) ? (tot - used) : 0;

    log_info(F("PHA wake="));
    log_info(wake);
    log_info(F(" setup="));
    log_info(setup);
    log_info(F(" lidar_init="));
    log_info(linit);         // subset of setup
    log_info(F(" lidar_poll="));
    log_info(poll);
    log_info(F(" lidar_read="));
    log_info(lread);
    log_info(F(" common="));
    log_info(comb);
    log_info(F(" vref_n="));
    log_info(ph_vit);
    log_info(F(" sleeper="));
    log_info(sleepr);
    log_info(F(" tx="));
    log_info(tx);
    log_info(F(" resid="));
    log_info(resid);
    log_info(F(" tot="));
    log_info_ln(tot);
    log_flush();
}

#endif /* PHASE_TIMING */
