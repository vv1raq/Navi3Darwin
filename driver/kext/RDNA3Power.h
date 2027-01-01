#pragma once

// Keep the confirmed state separate from IOKit's requested ordinal. A failed
// hardware sequence may have completed only some steps. Block new work then.
enum class RDNA3Power { Performance, Idle, GfxOff, Sleep, Baco, Failed };

static inline bool RDNA3PowerActive(RDNA3Power state)
{
    return state == RDNA3Power::Performance || state == RDNA3Power::Idle;
}

template<class Hardware>
static int RDNA3Transition(RDNA3Power& state, unsigned long ordinal, Hardware& hw)
{
    using P = RDNA3Power;
    if (ordinal > 3 || state == P::Failed) return -1;
    if (ordinal == 0 && (state == P::Baco || state == P::Sleep)) return 0;
    P target = ordinal == 0 ? (hw.canPowerOff() ? P::Baco : P::Sleep) :
               ordinal == 1 ? P::GfxOff : ordinal == 2 ? P::Idle : P::Performance;
    if (target == state) return 0;
    int rc = 0;
    if (state == P::Baco) {
        rc = hw.coldWake();
    } else if (state == P::Sleep || state == P::GfxOff) {
        if (target == P::Sleep || target == P::GfxOff) {
            state = target; // retained sleep uses the same hardware state
            return 0;
        }
        rc = hw.exitGfxOff();
    }
    if (!rc) {
        if (target == P::Baco) rc = hw.powerOff();
        else if (target == P::GfxOff || target == P::Sleep) rc = hw.enterGfxOff();
        else rc = hw.clocks(target == P::Performance);
    }
    state = rc ? P::Failed : target;
    return rc;
}
