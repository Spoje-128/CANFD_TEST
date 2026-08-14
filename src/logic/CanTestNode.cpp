#include "CanTestNode.h"

#include <cstring>

namespace {
constexpr uint64_t kDataPeriodUs = 500'000;
constexpr uint64_t kSyncPeriodUs = 1'000'000;
constexpr uint64_t kInitialSyncDelayUs = 250'000;

bool isExpectedFrameType(const CanFrame& frame) {
    return !frame.extended
        && frame.type == CanFrameType::FdNoBitRateSwitch;
}

uint32_t peerCanId(const NodeState& state) {
    return state.config.nodeId == kNodeACanId ? kNodeBCanId : kNodeACanId;
}

/**
 * @brief 指定長の空アプリケーションフレームを作成。
 * @details 処理の流れ: ゼロ初期化 --> CAN ID設定 --> ペイロード長設定。
 * @param[in] id フレームへ設定するCAN ID。
 * @param[in] length フレームのペイロード長。
 * @return IDと長さを設定したフレーム。
 */
CanFrame makeFrame(uint32_t id, uint8_t length) {
    // 未使用のペイロードバイトを含むフレーム全体をゼロ初期化。
    CanFrame frame;

    // 指定されたCAN IDとペイロード長を設定。
    frame.id = id;
    frame.len = length;
    return frame;
}
}

void can_test_node_init(NodeState* state, NodeConfig config, uint64_t nowUs) {
    // 基板設定を反映する前に、すべての永続値をクリア。
    *state = {};
    state->config = config;

    // データを直ちに送信するよう設定し、最初のSYNCをデータ送信からずらす。
    state->nextDataTxUs = nowUs;
    state->nextSyncTxUs = nowUs + kInitialSyncDelayUs;
}

RxEvent can_test_node_on_frame(NodeState* state, const CanFrame& frame) {
    // 内容を分類する前に、受信したすべてのフレームを数える。
    ++state->rxCount;

    // SYNCはフォロワーでのみ分類し、マスター自身は補正しない。
    if (frame.id == kSyncCanId) {
        if (state->config.timeMaster) return RxEvent::Ignored;

        // デコードする前に、uint64_tタイムスタンプのペイロード全体を検証。
        if (!isExpectedFrameType(frame)
                || frame.len != sizeof(uint64_t)) {
            ++state->invalidRxCount;
            return RxEvent::Invalid;
        }

        // マスターのタイムスタンプをデコードし、フォロワーのクロック状態を更新。
        uint64_t masterTxUs;
        std::memcpy(&masterTxUs, frame.data, sizeof(masterTxUs));
        state->clockOffsetUs = static_cast<int64_t>(masterTxUs)
                             + kSyncPathDelayUs
                             - static_cast<int64_t>(frame.rxTimestampUs);
        state->lastSyncRxUs = frame.rxTimestampUs;
        state->clockSynced = true;
        return RxEvent::Sync;
    }

    // この2ノード試験でproducerにならないCAN IDは状態へ反映しない。
    if (frame.id != peerCanId(*state)) return RxEvent::Ignored;

    // 通常のデータフレームに含まれるuint32_tテストカウンターを検証。
    if (!isExpectedFrameType(frame)
            || frame.len != kCanFdMaxPayloadLength) {
        ++state->invalidRxCount;
        return RxEvent::Invalid;
    }

    // 最新の有効なデータフレームの情報を一元管理しているNodeStateへ保存。
    state->lastRxId = frame.id;
    std::memcpy(&state->lastRxPayload, frame.data,
                sizeof(state->lastRxPayload));
    state->lastDataRxUs = frame.rxTimestampUs;
    state->dataValid = true;
    return RxEvent::Data;
}

void can_test_node_step(NodeState* state, CanBusStatus canStatus,
                        uint64_t nowUs) {
    state->canStatus = canStatus;

    if (state->dataValid
            && nowUs - state->lastDataRxUs > kDataTimeoutUs) {
        state->dataValid = false;
    }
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
        ++frameCount;
    }

    return frameCount;
}

void can_test_node_on_tx_result(NodeState* state, const CanFrame& frame,
                                bool sent) {
    // 成功したデータフレームだけを数え、drop数はCAN層で一元管理。
    if (sent && frame.id == state->config.nodeId) {
        // 成功したデータフレームだけをカウント。SYNCにはペイロードカウンターがない。
        ++state->txCount;
    }
}

uint64_t can_test_node_synchronized_time_us(const NodeState& state,
                                             uint64_t localUs) {
    // 符号付きの計測オフセットを加算してから、uint64_tの時刻基準を返す。
    return static_cast<uint64_t>(static_cast<int64_t>(localUs)
                                 + state.clockOffsetUs);
}
