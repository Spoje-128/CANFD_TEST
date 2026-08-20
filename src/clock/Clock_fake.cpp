#include "Clock_fake.h"

#include "Clock.h"

namespace {
uint64_t gNowUs = 0;
}

uint64_t clock_now_us() {
    // nativeテストが設定した起動後時刻[us]をそのまま返す。
    return gNowUs;
}

void fake_clock_set_us(uint64_t nowUs) {
    // 時刻の巻戻しを含め、テストで指定された値へ上書きする。
    gNowUs = nowUs;
}

void fake_clock_advance_us(uint64_t deltaUs) {
    // 決定論的に経過させる時間[us]を現在値へ加算する。
    gNowUs += deltaUs;
}
