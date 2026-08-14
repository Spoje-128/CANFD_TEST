#pragma once

#include "CanBus.h"

/**
 * @brief nativeテストの受信側へ実バスと同じCanFrameを注入。
 * @param[in] frame 注入するフレーム。
 * @return RXリングへ格納できた場合はtrue。
 */
bool fake_canbus_push_rx(const CanFrame& frame);

/**
 * @brief nativeテストでノードが送信したフレームを1枚取得。
 * @param[out] frame 取り出した送信フレームの格納先。
 * @return 送信フレームが存在した場合はtrue。
 */
bool fake_canbus_pop_tx(CanFrame* frame);

/**
 * @brief nativeテスト用にbus-off状態を切り替え。
 * @param[in] busOff 設定するbus-off状態。
 * @return なし。
 */
void fake_canbus_set_bus_off(bool busOff);
