#pragma once

#include <stdint.h>

/**
 * @brief nativeテストの仮想時計を指定時刻へ設定。
 * @param[in] nowUs 設定する起動後時刻[us]。
 * @return なし。
 */
void fake_clock_set_us(uint64_t nowUs);

/**
 * @brief nativeテストの仮想時計を指定量だけ進める。
 * @param[in] deltaUs 進める時間[us]。
 * @return なし。
 */
void fake_clock_advance_us(uint64_t deltaUs);
