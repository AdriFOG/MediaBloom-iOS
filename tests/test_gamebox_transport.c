#include "../controls/GameBoxTransport.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    // First valid sample issues exactly one player call, later samples only observe.
    assert(MBDecideTransport(true, 1, true, false, false) == MBApply);
    assert(MBDecideTransport(true, 3, true, true, false) == MBWait);
    assert(MBDecideTransport(true, 5, true, true, true) == MBConfirmed);
    assert(MBDecideTransport(false, 5, true, false, false) == MBIgnore);
    assert(MBDecideTransport(true, 8, true, false, false) == MBExpired);
    assert(MBDecideTransport(true, 9, true, true, true) == MBExpired);
    assert(MBDecideTransport(true, -1, true, false, false) == MBExpired);
    assert(MBDecideTransport(true, 1, false, true, true) == MBUnsupported);
    puts("PASS: request, wait, confirmation, duplicate, expiration and player loss");
}
