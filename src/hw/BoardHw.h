#pragma once

#include <stdint.h>

#include "logic/CanTestNode.h"

/**
 * @brief 基板固有のI/Oを初期化し、ノードの役割を選択。
 * @details 処理の流れ: シリアル開始 --> ノードストラップ読み取り --> 設定返却。
 * @return ストラップ状態から決定したノード設定。
 */
NodeConfig board_hw_init();

/**
 * @brief 選択されたノードとCANの準備完了を報告。
 * @details 処理の流れ: ノード設定整形 --> シリアル状態出力。
 * @param[in] config 表示するノード設定。
 * @return なし。
 */
void board_hw_log_ready(const NodeConfig& config);

/**
 * @brief デコードしたイベントに応じて受信フレームを1つ報告。
 * @details 処理の流れ: RXイベント分類 --> イベント状態整形 --> シリアルログ出力。
 * @param[in] state ログへ出力する現在のノード状態。
 * @param[in] frame ログへ出力する受信フレーム。
 * @param[in] event フレームの処理結果。
 * @return なし。
 */
void board_hw_log_rx(const NodeState& state, const CanFrame& frame,
                     RxEvent event);

/**
 * @brief ブロックしないCAN送信の失敗を報告。
 * @details 処理の流れ: フレームID分類 --> 対応するシリアル警告出力。
 * @param[in] frame 送信できなかったフレーム。
 * @return なし。
 */
void board_hw_log_tx_failure(const CanFrame& frame);

/**
 * @brief CAN診断値と受信データ鮮度を周期サマリとして報告。
 * @details 処理の流れ: 1秒レート制限 --> NodeStateスナップショット整形
 *          --> CAN状態と鮮度を1行出力。
 * @param[in] state 読み取り専用のノード状態。
 * @return なし。
 */
void board_hw_log_status(const NodeState& state);

/**
 * @brief CAN初期化エラーを報告し、ノードを停止。
 * @details 処理の流れ: エラーコード出力 --> 永久待機。
 * @param[in] error ACAN2517FDが返したエラービットマスク。
 * @return 戻らない。
 */
[[noreturn]] void board_hw_fatal_can(uint32_t error);

/**
 * @brief タスク作成エラーを報告し、ノードを停止。
 * @details 処理の流れ: タスクエラー出力 --> 永久待機。
 * @return 戻らない。
 */
[[noreturn]] void board_hw_fatal_task();
