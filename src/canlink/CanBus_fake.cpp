#include "CanBus_fake.h"

#include <stddef.h>

namespace {
// 実機ドライバと同じ有限長を再現し、満杯時の異常系をnativeで検証する。
constexpr size_t kRxCapacity = 16;
constexpr size_t kTxCapacity = 4;

CanFrame gRxFrames[kRxCapacity];
CanFrame gTxFrames[kTxCapacity];
size_t gRxRead = 0;
size_t gRxCount = 0;
size_t gTxRead = 0;
size_t gTxCount = 0;
CanBusStatus gStatus;
}

uint32_t canbus_init() {
    // 前回テストのリング位置と件数を破棄。
    gRxRead = 0;
    gRxCount = 0;
    gTxRead = 0;
    gTxCount = 0;
    // CAN診断値を正常な初期状態へ戻す。
    gStatus = {};

    // Fake実装には失敗するハードウェア初期化がないため成功を返す。
    return 0;
}

bool canbus_receive(CanFrame* frame) {
    // RXリングが空なら出力先を変更せず終了。
    if (gRxCount == 0) return false;

    // RXリング先頭のフレームを呼び出し側へコピー。
    *frame = gRxFrames[gRxRead];

    // 読出し位置をリング末尾で周回させる。
    gRxRead = (gRxRead + 1) % kRxCapacity;

    // 取り出した1件をRX残件数から減算。
    --gRxCount;
    return true;
}

bool canbus_send(const CanFrame& frame) {
    // 実機と同じ送信不能条件をまとめて検証し、失敗を累積。
    if (gStatus.busOff || !can_frame_is_valid_for_send(frame)
            || gTxCount == kTxCapacity) {
        ++gStatus.txDropCount;
        return false;
    }

    // 現在の読出し位置と残件数から次の書込み位置を計算。
    const size_t write = (gTxRead + gTxCount) % kTxCapacity;

    // 送信フレームを格納し、TX残件数を更新。
    gTxFrames[write] = frame;
    ++gTxCount;
    return true;
}

CanBusStatus canbus_status() {
    // Fake CAN層で保持している診断スナップショットを値で返す。
    return gStatus;
}

bool fake_canbus_push_rx(const CanFrame& frame) {
    // RXリング満杯時は上書きせずoverflowとして記録。
    if (gRxCount == kRxCapacity) {
        ++gStatus.rxOverflowCount;
        return false;
    }

    // 現在の読出し位置と残件数から次の書込み位置を計算。
    const size_t write = (gRxRead + gRxCount) % kRxCapacity;

    // 注入フレームを格納し、RX残件数を更新。
    gRxFrames[write] = frame;
    ++gRxCount;
    return true;
}

bool fake_canbus_pop_tx(CanFrame* frame) {
    // TXリングが空なら出力先を変更せず終了。
    if (gTxCount == 0) return false;

    // TXリング先頭のフレームを呼び出し側へコピー。
    *frame = gTxFrames[gTxRead];

    // 読出し位置をリング末尾で周回させる。
    gTxRead = (gTxRead + 1) % kTxCapacity;

    // 取り出した1件をTX残件数から減算。
    --gTxCount;
    return true;
}

void fake_canbus_set_bus_off(bool busOff) {
    // 非bus-offからbus-offへの立上りだけを障害1回として記録。
    if (busOff && !gStatus.busOff) ++gStatus.busOffCount;

    // 呼び出し側が指定した現在状態を保存。
    gStatus.busOff = busOff;
}
