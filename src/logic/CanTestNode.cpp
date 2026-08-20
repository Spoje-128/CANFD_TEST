#include "CanTestNode.h"

#include <cstring>

namespace {
constexpr uint64_t kDataPeriodUs = 500'000;
constexpr uint64_t kSyncPeriodUs = 1'000'000;
// 起動直後のデータフレームとSYNCが同時に送信FIFOへ集中しないよう250 msずらす。
constexpr uint64_t kInitialSyncDelayUs = 250'000;

/**
 * @brief 現在のビルドモードで受理するstandardデータフレームか判定。
 * @details 処理の流れ: extended属性確認 --> ビルドモード別種別確認。
 * @param[in] frame 検証する受信フレーム。
 * @return standardかつ期待するClassic/FD種別ならtrue。
 * @par 正常系
 * Classic診断ではClassicData、通常時はFD BRSなしを受理する。
 * @par 異常系
 * extendedまたはビルドモードと異なる種別はfalseを返す。
 */
bool isExpectedFrameType(const CanFrame& frame) {
    // extendedフレームを除外し、ビルドモードに対応するデータ種別だけを許可。
#ifdef CANFD_CLASSIC_DIAGNOSTIC
    return !frame.extended
        && frame.type == CanFrameType::ClassicData;
#else
    return !frame.extended
        && frame.type == CanFrameType::FdNoBitRateSwitch;
#endif
}

/**
 * @brief CAN IDが固定ノードまたは統一ファームのデータID範囲か判定。
 * @details 処理の流れ: A/B/C固定ID確認 --> 統一ファームID範囲確認。
 * @param[in] id 判定するstandard CAN ID。
 * @return ノードデータ用として予約したIDならtrue。
 * @par 正常系
 * 従来のA/B/C固定IDと0x200〜0x5FFの自動生成IDを受理する。
 * @par 異常系
 * SYNC、RTT、診断用を含む予約範囲外IDはfalseを返す。
 */
bool isNodeDataId(uint32_t id) {
    // 従来のA/B/C固定IDは統一ファーム範囲内だが、仕様を明示して受理する。
    if (id == kNodeACanId || id == kNodeBCanId || id == kNodeCCanId) {
        return true;
    }

    // Pico固有IDから生成する連続1024 IDの範囲に含まれるか確認する。
    return id >= kUnifiedNodeCanIdBase
        && id <= kUnifiedNodeCanIdBase + kUnifiedNodeCanIdMask;
}

/**
 * @brief 指定長の空アプリケーションフレームを作成。
 * @details 処理の流れ: ゼロ初期化 --> CAN ID設定 --> ペイロード長設定。
 * @param[in] id フレームへ設定するCAN ID。
 * @param[in] length フレームのペイロード長。
 * @return IDと長さを設定したフレーム。
 * @par 正常系
 * 通常時はFD BRSなし、Classic診断時はClassicDataとして作成する。
 * @par 異常系
 * Classic診断で8 byteを超える指定長は8 byteへ切り詰める。
 */
CanFrame makeFrame(uint32_t id, uint8_t length) {
    // 未使用のペイロードバイトを含むフレーム全体をゼロ初期化。
    CanFrame frame;

    // 指定されたCAN IDとペイロード長を設定。
    frame.id = id;
#ifdef CANFD_CLASSIC_DIAGNOSTIC
    frame.len = length > 8 ? 8 : length;
    frame.type = CanFrameType::ClassicData;
#else
    frame.len = length;
#endif
    return frame;
}
}

void can_test_node_init(NodeState* state, NodeConfig config, uint64_t nowUs) {
    // 前回状態を引き継がないよう、すべての永続値をクリア。
    *state = {};

    // 基板またはビルド環境から決定したノード設定を保存。
    state->config = config;

    // 初回データを直ちに送信できる期限へ設定。
    state->nextDataTxUs = nowUs;

    // 初回SYNCをデータ送信から250 msずらしてFIFO集中を避ける。
    state->nextSyncTxUs = nowUs + kInitialSyncDelayUs;
}

RxEvent can_test_node_on_frame(NodeState* state, const CanFrame& frame) {
    // 内容を分類する前に、受信したすべてのフレームを数える。
    ++state->rxCount;

    // SYNC IDを時刻フォロワーだけの処理へ分類し、マスター自身は補正しない。
    if (frame.id == kSyncCanId) {
        if (state->config.timeMaster) return RxEvent::Ignored;

        // SYNCをデコードする前に、フレーム種別とuint64_t長を検証。
        if (!isExpectedFrameType(frame)
                || frame.len != sizeof(uint64_t)) {
            ++state->invalidRxCount;
            return RxEvent::Invalid;
        }

        // マスター時刻と受信時刻の差からoffsetを計算し、SYNC状態を更新。
        uint64_t masterTxUs;
        std::memcpy(&masterTxUs, frame.data, sizeof(masterTxUs));
        state->clockOffsetUs = static_cast<int64_t>(masterTxUs)
                             + kSyncPathDelayUs
                             - static_cast<int64_t>(frame.rxTimestampUs);
        state->lastSyncRxUs = frame.rxTimestampUs;
        state->clockSynced = true;
        return RxEvent::Sync;
    }

    // 固定ノードと統一ファームのデータID範囲外を、データ検証前に除外。
    if (!isNodeDataId(frame.id)) return RxEvent::Ignored;

    // ビルドモード別のデータ種別と期待ペイロード長を検証。
    constexpr uint8_t expectedDataLength =
#ifdef CANFD_CLASSIC_DIAGNOSTIC
        8;
#else
        kCanFdMaxPayloadLength;
#endif
    if (!isExpectedFrameType(frame)
            || frame.len != expectedDataLength) {
        ++state->invalidRxCount;
        return RxEvent::Invalid;
    }

    // 送信元のPico固有IDを読み出し、同一CAN IDが自己loopbackかhash衝突か分類。
    uint64_t peerUniqueId = 0;
    std::memcpy(&peerUniqueId,
                frame.data + kNodeUniqueIdPayloadOffset,
                sizeof(peerUniqueId));
    if (frame.id == state->config.nodeId) {
        if (state->config.uniqueId != 0 && peerUniqueId != 0
                && peerUniqueId != state->config.uniqueId) {
            ++state->invalidRxCount;
            state->nodeIdCollision = true;
            return RxEvent::Invalid;
        }
        return RxEvent::Ignored;
    }

    // 統一ファーム同士では、観測した最小Pico固有IDだけを時刻マスターとして残す。
    if (state->config.uniqueId != 0 && peerUniqueId != 0
            && peerUniqueId < state->config.uniqueId) {
        state->config.timeMaster = false;
    }

    // 最新の有効なデータID、カウンター、受付時刻、鮮度をNodeStateへ保存。
    state->lastRxId = frame.id;
    std::memcpy(&state->lastRxPayload, frame.data,
                sizeof(state->lastRxPayload));
    state->lastDataRxUs = frame.rxTimestampUs;
    state->dataValid = true;
    return RxEvent::Data;
}

void can_test_node_step(NodeState* state, CanBusStatus canStatus,
                        uint64_t nowUs) {
    // CAN層から受け取った最新の診断スナップショットを保存。
    state->canStatus = canStatus;

    // 最終データ成功から1.5秒を超えた場合だけデータ鮮度を無効化。
    if (state->dataValid
            && nowUs - state->lastDataRxUs > kDataTimeoutUs) {
        state->dataValid = false;
    }
    // 最終SYNC成功から3秒を超えた場合だけ同期状態を無効化。
    if (state->clockSynced
            && nowUs - state->lastSyncRxUs > kSyncTimeoutUs) {
        state->clockSynced = false;
    }
}

size_t can_test_node_collect_tx(NodeState* state, CanFrame* framesToSend,
                                size_t frameCapacity, uint64_t nowUs) {
    // 呼び出し元が指定した出力領域を空の状態から開始。
    size_t frameCount = 0;

    // まずマスターの周期SYNCフレームの期限を確認して作成。
    if (state->config.timeMaster && nowUs >= state->nextSyncTxUs
            && frameCount < frameCapacity) {
        state->nextSyncTxUs = nowUs + kSyncPeriodUs;
        framesToSend[frameCount] = makeFrame(kSyncCanId, sizeof(uint64_t));
        std::memcpy(framesToSend[frameCount].data, &nowUs, sizeof(nowUs));
        ++frameCount;
    }

    // 残り容量を使って、周期ノードデータフレームの期限を確認して作成。
    if (nowUs >= state->nextDataTxUs && frameCount < frameCapacity) {
        state->nextDataTxUs = nowUs + kDataPeriodUs;
        framesToSend[frameCount] = makeFrame(
            state->config.nodeId, kCanFdMaxPayloadLength);
        std::memcpy(framesToSend[frameCount].data, &state->txCount,
                    sizeof(state->txCount));
        std::memcpy(framesToSend[frameCount].data
                        + kNodeUniqueIdPayloadOffset,
                    &state->config.uniqueId,
                    sizeof(state->config.uniqueId));
        ++frameCount;
    }

    // 呼び出し側が実際に送信すべき生成済みフレーム数を返す。
    return frameCount;
}

void can_test_node_on_tx_result(NodeState* state, const CanFrame& frame,
                                bool sent) {
    // 送信結果とIDを確認し、失敗、SYNC、他IDではカウンターを変更しない。
    if (sent && frame.id == state->config.nodeId) {
        // 成功した自ノードデータだけを数え、drop数はCAN層で一元管理。
        ++state->txCount;
    }
}

uint64_t can_test_node_synchronized_time_us(const NodeState& state,
                                             uint64_t localUs) {
    // 符号付きの計測オフセットを加算してから、uint64_tの時刻基準を返す。
    return static_cast<uint64_t>(static_cast<int64_t>(localUs)
                                 + state.clockOffsetUs);
}
