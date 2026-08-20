#pragma once

#include <stddef.h>
#include <stdint.h>

#include "canlink/CanBus.h"

constexpr uint32_t kSyncCanId = 0x100;
// 伝送路遅延の実測補正値[us]。現在は未校正のため0とする。
constexpr int64_t kSyncPathDelayUs = 0;  // 組み立てたバス上で校正。
constexpr uint32_t kNodeACanId = 0x201;
constexpr uint32_t kNodeBCanId = 0x202;
constexpr uint32_t kNodeCCanId = 0x203;
// 統一ファームは0x200〜0x5FFの1024 IDからPico固有IDのhashで1つを選ぶ。
constexpr uint32_t kUnifiedNodeCanIdBase = 0x200;
constexpr uint32_t kUnifiedNodeCanIdMask = 0x3FF;
constexpr size_t kNodeUniqueIdPayloadOffset = 8;
// 3周期欠落で無効化し、一時的な1〜2フレーム欠落では表示を凍結させない。
constexpr uint64_t kDataTimeoutUs = 1'500'000;
constexpr uint64_t kSyncTimeoutUs = 3'000'000;

/** @brief 1台のPicoへ割り当てるCAN ID、時刻同期役割、表示名、固有ID。 */
struct NodeConfig {
    uint32_t nodeId = 0;
    bool timeMaster = false;
    char name = '?';
    uint64_t uniqueId = 0;
};

/** @brief ノードロジックが周期をまたいで保持する通信状態とID衝突診断。 */
struct NodeState {
    NodeConfig config;
    uint64_t nextDataTxUs = 0;
    uint64_t nextSyncTxUs = 0;
    uint32_t txCount = 0;
    uint32_t rxCount = 0;
    uint32_t invalidRxCount = 0;
    uint32_t lastRxId = 0;
    uint32_t lastRxPayload = 0;
    uint64_t lastDataRxUs = 0;
    uint64_t lastSyncRxUs = 0;
    int64_t clockOffsetUs = 0;
    CanBusStatus canStatus;
    bool dataValid = false;
    bool clockSynced = false;
    bool nodeIdCollision = false;
};

/** @brief 受信フレームをノードロジックへ適用した結果。 */
enum class RxEvent {
    Data,
    Sync,
    Invalid,
    Ignored,
};

/**
 * @brief ノード状態をリセットし、ランタイム設定を反映。
 * @details 処理の流れ: 状態クリア --> 設定保存 --> データTXスケジュール
 *          --> 初回SYNC TXスケジュール。
 * @param[out] state 初期化するノード状態。
 * @param[in] config 適用するノードID、時刻同期役割、表示名、Pico固有ID。
 * @param[in] nowUs 初期送信期限の基準となるローカル時刻[us]。
 * @return なし。
 * @par 正常系
 * 全カウンターと有効状態を初期値へ戻し、データを即時送信可能にする。
 * @par 異常系
 * stateはnullptrでないことを呼び出し側の事前条件とし、config値の範囲検証は行わない。
 */
void can_test_node_init(NodeState* state, NodeConfig config, uint64_t nowUs);

/**
 * @brief 受信したCANフレームを1つNodeStateへ適用。
 * @details 処理の流れ: RXカウント --> SYNC役割分類 --> SYNC属性検証
 *          --> SYNC状態更新 --> データID分類 --> データ属性検証
 *          --> 固有ID抽出 --> ID衝突判定 --> 時刻マスター選出
 *          --> データ状態更新。
 * @param[in,out] state 更新対象のノード状態。
 * @param[in] frame 適用する受信フレーム。
 * @return フレームの処理結果。
 * @par 正常系
 * 有効なSYNCまたは他ノードのデータを状態へ反映する。統一ファームでは観測した
 * 最小Pico固有IDだけが時刻マスター候補として残る。
 * @par 異常系
 * 未知IDと正しい自己IDはIgnored、属性、長さ、またはCAN ID hash衝突はInvalidを返す。
 */
RxEvent can_test_node_on_frame(NodeState* state, const CanFrame& frame);

/**
 * @brief 実測時刻とCAN診断値からノードの鮮度状態を更新。
 * @details 処理の流れ: CAN診断保存 --> データ最終成功時刻の期限確認
 *          --> SYNC最終成功時刻の期限確認。
 * @param[in,out] state 更新対象のノード状態。
 * @param[in] canStatus CAN層から取得した現在の診断スナップショット。
 * @param[in] nowUs 鮮度判定に使用するローカル時刻[us]。
 * @return なし。
 * @par 正常系
 * 最新のCAN診断を保存し、成功受信から期限内の状態を維持する。
 * @par 異常系
 * データまたはSYNCの最終成功から期限を超えた場合だけ対応する有効状態を解除する。
 */
void can_test_node_step(NodeState* state, CanBusStatus canStatus,
                        uint64_t nowUs);

/**
 * @brief 送信期限を迎えたフレームを収集。
 * @details 処理の流れ: SYNC期限確認 --> SYNC作成 --> データ期限確認
 *          --> データフレーム作成 --> Pico固有ID格納。
 * @param[in,out] state 送信期限とカウンターを保持するノード状態。
 * @param[out] framesToSend 生成した送信フレームの格納先。
 * @param[in] frameCapacity framesToSendへ格納できる最大フレーム数。
 * @param[in] nowUs 送信期限の判定に使うローカル時刻[us]。
 * @return framesToSendへ格納したフレーム数。
 * @par 正常系
 * 期限到達済みフレームをSYNC優先で最大frameCapacity件生成し、データpayloadへ
 * Pico固有IDを格納する。
 * @par 異常系
 * 出力容量不足時は生成を保留し、次回呼出しで同じ期限を再評価する。
 */
size_t can_test_node_collect_tx(NodeState* state, CanFrame* framesToSend,
                                size_t frameCapacity, uint64_t nowUs);

/**
 * @brief 送信試行1回分の結果を記録。
 * @details 処理の流れ: 結果確認 --> ドロップまたは成功したデータTXをカウント。
 * @param[in,out] state 診断カウンターを更新するノード状態。
 * @param[in] frame 送信を試行したフレーム。
 * @param[in] sent CANドライバがフレームを受理した場合はtrue。
 * @return なし。
 * @par 正常系
 * 自ノードのデータフレームが送信FIFOへ受理された場合だけtxCountを増やす。
 * @par 異常系
 * 送信失敗、SYNC、他IDの結果ではtxCountを変更せず、dropはCAN層へ任せる。
 */
void can_test_node_on_tx_result(NodeState* state, const CanFrame& frame,
                                bool sent);

/**
 * @brief ローカルハードウェア時刻を同期ノード時刻へ変換。
 * @details 処理の流れ: ローカル時刻 --> 計測オフセット加算 --> 同期時刻。
 * @param[in] state 適用する時刻オフセットを保持するノード状態。
 * @param[in] localUs 変換元のローカル時刻[us]。
 * @return オフセット適用後の同期時刻[us]。
 * @par 正常系
 * 保存済みの符号付きオフセットをローカル時刻へ加算する。
 * @par 異常系
 * clockSyncedの真偽は検証しないため、未同期時に呼ぶと未校正値を返す。
 */
uint64_t can_test_node_synchronized_time_us(const NodeState& state,
                                             uint64_t localUs);
