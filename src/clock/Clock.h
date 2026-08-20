#pragma once

#include <stdint.h>

/**
 * @brief 起動後の単調増加時刻をマイクロ秒単位で取得。
 * @details 処理の流れ: ハードウェア時刻読み取り --> 64ビット値で返却。
 * @return 起動後の単調増加時刻[us]。
 * @par 正常系
 * 実機ではRP2040タイマー、nativeでは制御可能なFake Clockの値を返す。
 * @par 異常系
 * 再起動すると0へ戻るため、UTCや再起動をまたぐ時刻としては使用しない。
 */
uint64_t clock_now_us();
