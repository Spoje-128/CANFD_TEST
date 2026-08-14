#include "Clock.h"

#include <pico/time.h>

uint64_t clock_now_us() {
    // RP2040の64ビットハードウェアタイマーを読み取り、そのまま返す。
    return time_us_64();
}
