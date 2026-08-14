#include "Clock_fake.h"

#include "Clock.h"

namespace {
uint64_t gNowUs = 0;
}

uint64_t clock_now_us() {
    return gNowUs;
}

void fake_clock_set_us(uint64_t nowUs) {
    gNowUs = nowUs;
}

void fake_clock_advance_us(uint64_t deltaUs) {
    gNowUs += deltaUs;
}
