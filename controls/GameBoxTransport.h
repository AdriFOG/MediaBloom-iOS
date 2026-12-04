// The guest samples these inputs on the main thread. Only an outstanding
// one-use ticket for this player/item can reach the actuator.
#pragma once
#include <stdbool.h>
#include <math.h>

typedef enum { MBIgnore, MBExpired, MBUnsupported, MBApply, MBWait, MBConfirmed } MBTransportDecision;

static inline MBTransportDecision MBDecideTransport(bool matchesTicket, double age,
    bool samePlayer, bool awaitingObservation, bool desiredStateObserved) {
    if (!matchesTicket) return MBIgnore;
    if (!isfinite(age) || age < 0 || age >= 8) return MBExpired;
    if (!samePlayer) return MBUnsupported;
    if (desiredStateObserved) return MBConfirmed;
    return awaitingObservation ? MBWait : MBApply;
}
