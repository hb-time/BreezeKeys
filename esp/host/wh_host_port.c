/* Host (Android test/simulator) implementation of the monotonic clock. */
#include <time.h>

#include "wh_client.h"

uint64_t wh_port_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}
