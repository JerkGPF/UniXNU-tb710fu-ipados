// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Single writer: the touch thread. Advance the nominal deadline on successful
// delivery, not on every poll. Bound late-sample credit to half a period.
struct TbTouchPacing {
    uint64_t last, credit, period;

    bool due(uint64_t now, uint64_t step) const {
        return !last || now < last || step != period || now - last >= step - credit;
    }
    void sent(uint64_t now, uint64_t step, bool transition) {
        const uint64_t dt = now >= last ? now - last : 0;
        if (transition || !last || period != step || dt >= step + step / 2 || dt < step - credit)
            credit = 0;
        else
            credit = dt - (step - credit);
        if (credit > step / 2) credit = step / 2;
        last = now;
        period = step;
    }
};
