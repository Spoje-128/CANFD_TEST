#pragma once

#include <stdint.h>

/**
 * @brief nativeテストの仮想時計を指定時刻へ設定。
 * @details 処理の流れ: 指定時刻受取り --> Fake Clock状態上書き。
 * @param[in] nowUs 設定する起動後時刻[us]。
 * @return なし。
 * @par 正常系
 * 次回のclock_now_us()から指定値を返す。
 * @par 異常系
 * 単調増加性は強制せず、過去時刻の設定もテスト入力として許可する。
 */
void fake_clock_set_us(uint64_t nowUs);

/**
 * @brief nativeテストの仮想時計を指定量だけ進める。
 * @details 処理の流れ: 現在値読取り --> 経過時間加算 --> 状態保存。
 * @param[in] deltaUs 進める時間[us]。
 * @return なし。
 * @par 正常系
 * 指定した経過時間[us]を現在値へ加算する。
 * @par 異常系
 * uint64_tの上限を超える加算は周回するため、テスト側で避ける。
 */
void fake_clock_advance_us(uint64_t deltaUs);
