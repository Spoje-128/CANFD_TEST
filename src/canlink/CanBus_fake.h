#pragma once

#include "CanBus.h"

/**
 * @brief nativeテストの受信側へ実バスと同じCanFrameを注入。
 * @details 処理の流れ: RX容量確認 --> 書込み位置計算 --> フレーム格納
 *          --> RX件数更新。
 * @param[in] frame 注入するフレーム。
 * @return RXリングへ格納できた場合はtrue。
 * @par 正常系
 * 空きがあれば入力順を維持してRXリングへ格納する。
 * @par 異常系
 * RXリング満杯時はoverflow数を増やし、格納せずfalseを返す。
 */
bool fake_canbus_push_rx(const CanFrame& frame);

/**
 * @brief nativeテストでノードが送信したフレームを1枚取得。
 * @details 処理の流れ: TX件数確認 --> 先頭フレーム取出し
 *          --> 読出し位置更新 --> TX件数更新。
 * @param[out] frame 取り出した送信フレームの格納先。
 * @return 送信フレームが存在した場合はtrue。
 * @par 正常系
 * TXリング先頭を取り出し、残件数を1減らす。
 * @par 異常系
 * TXリングが空なら出力先を変更せずfalseを返す。
 */
bool fake_canbus_pop_tx(CanFrame* frame);

/**
 * @brief nativeテスト用にbus-off状態を切り替え。
 * @details 処理の流れ: 立上り判定 --> 累積回数更新 --> 現在状態保存。
 * @param[in] busOff 設定するbus-off状態。
 * @return なし。
 * @par 正常系
 * 指定状態を保存し、falseからtrueへの遷移だけを1回と数える。
 * @par 異常系
 * 同じ状態の再設定では累積回数を変更しない。
 */
void fake_canbus_set_bus_off(bool busOff);
