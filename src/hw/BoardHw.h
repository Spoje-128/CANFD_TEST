#pragma once

#include <stdint.h>

#include "logic/CanTestNode.h"

/**
 * @brief 基板固有のI/Oを初期化し、ノードの役割を選択。
 * @details 処理の流れ: シリアル開始 --> LED初期化 --> GP15入力設定
 *          --> 統一/固定/ストラップ設定の分類 --> Pico固有IDまたは役割決定
 *          --> NodeConfig返却。
 * @return Pico固有IDまたはビルド設定から決定したノード設定。
 * @par 正常系
 * unified環境ではPico固有IDからCAN IDを自動生成し、全Picoで同一binaryを使用する。
 * nodeA/nodeB/nodeC環境では従来どおり役割をビルド時固定する。
 * @par 異常系
 * 固有IDを10 bitへ縮約したCAN IDの衝突は初期化時に判定できず、受信処理で検出する。
 */
NodeConfig board_hw_init();

/**
 * @brief 選択されたノードとCANの準備完了を報告。
 * @details 処理の流れ: ノード設定整形 --> シリアル状態出力。
 * @param[in] config 表示するノード設定。
 * @return なし。
 * @par 正常系
 * ノード名、standard CAN ID、FreeRTOS実行条件を起動ログへ出力する。
 * @par 異常系
 * Serial未接続時もブロックせず、ログは接続後の出力から確認する。
 */
void board_hw_log_ready(const NodeConfig& config);

/**
 * @brief デコードしたイベントに応じて受信フレームを1つ報告。
 * @details 処理の流れ: Ignored除外 --> RXイベント分類 --> レート制限
 *          --> イベント状態整形 --> シリアルログ出力。
 * @param[in] state ログへ出力する現在のノード状態。
 * @param[in] frame ログへ出力する受信フレーム。
 * @param[in] event フレームの処理結果。
 * @return なし。
 * @par 正常系
 * SYNCは毎回、DataとInvalidは1秒以下へ制限して関連状態を出力する。
 * @par 異常系
 * Ignoredは出力せず、レート制限中のData/Invalidも状態更新を妨げない。
 */
void board_hw_log_rx(const NodeState& state, const CanFrame& frame,
                     RxEvent event);

/**
 * @brief ブロックしないCAN送信の失敗を報告。
 * @details 処理の流れ: フレームID分類 --> 対応するシリアル警告出力。
 * @param[in] frame 送信できなかったフレーム。
 * @return なし。
 * @par 正常系
 * SYNC IDは専用警告、それ以外はACKまたはFIFOを確認する警告を出力する。
 * @par 異常系
 * 失敗原因の確定は行わず、詳細はcanbus_status()の診断値へ委ねる。
 */
void board_hw_log_tx_failure(const CanFrame& frame);

/**
 * @brief CAN診断値と受信データ鮮度を周期サマリとして報告。
 * @details 処理の流れ: 1秒レート制限 --> heartbeat更新
 *          --> NodeState診断整形 --> MCPレジスタ診断整形 --> 2行出力。
 * @param[in] state 読み取り専用のノード状態。
 * @return なし。
 * @par 正常系
 * ノード状態、FIFO、エラーカウンター、主要MCPレジスタを周期表示する。
 * @par 異常系
 * レート制限期限前は何も出力せず、レジスタ値の解釈不能時も生値を残す。
 */
void board_hw_log_status(const NodeState& state);

/**
 * @brief CAN初期化エラーを報告し、ノードを停止。
 * @details 処理の流れ: LED反転 --> エラーコード出力 --> 1秒待機
 *          --> 永久反復。
 * @param[in] error ACAN2517FDが返したエラービットマスク。
 * @return 戻らない。
 * @par 正常系
 * この関数へは到達しない。
 * @par 異常系
 * CAN初期化失敗をLEDとSerialで反復報告し、CAN処理を開始しない。
 */
[[noreturn]] void board_hw_fatal_can(uint32_t error);

/**
 * @brief タスク作成エラーを報告し、ノードを停止。
 * @details 処理の流れ: タスクエラー出力 --> LED反転 --> 200 ms待機
 *          --> 永久反復。
 * @return 戻らない。
 * @par 正常系
 * この関数へは到達しない。
 * @par 異常系
 * FreeRTOSタスク作成失敗をSerialと高速LED点滅で報告し、処理を停止する。
 */
[[noreturn]] void board_hw_fatal_task();
