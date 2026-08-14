#pragma once

#include <stdint.h>

/**
 * @brief 起動後の単調増加時刻をマイクロ秒単位で取得。
 * @details 処理の流れ: ハードウェア時刻読み取り --> 64ビット値で返却。
 * @return 起動後の単調増加時刻[us]。
 */
uint64_t clock_now_us();
