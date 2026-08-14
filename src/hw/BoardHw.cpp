#include "BoardHw.h"

#include <Arduino.h>

#include "clock/Clock.h"

namespace {
constexpr byte kPinNode = 15;
constexpr uint64_t kLogPeriodUs = 1'000'000;
uint64_t gNextDataLogUs = 0;
uint64_t gNextInvalidLogUs = 0;
uint64_t gNextStatusLogUs = 0;

bool logDue(uint64_t* nextLogUs, uint64_t nowUs) {
    if (nowUs < *nextLogUs) return false;
    *nextLogUs = nowUs + kLogPeriodUs;
    return true;
}
}

NodeConfig board_hw_init() {
    // 基板状態を読み取って報告する前に、シリアルアダプターを開始。
    Serial.begin(115200);
    delay(2000);

    // プルアップされたストラップを読み取る。Node BだけがGP15をGNDへ接続。
    pinMode(kPinNode, INPUT_PULLUP);
    const bool isNodeB = digitalRead(kPinNode) == LOW;

    // ノードID、クロック役割、表示名を1つの設定として返す。
    return {isNodeB ? 0x202u : 0x201u, !isNodeB,
            isNodeB ? 'B' : 'A'};
}

void board_hw_log_ready(const NodeConfig& config) {
    // ノード設定を整形し、準備完了を示す2行を出力。
    Serial.printf("Node %c (id=0x%03lX)\n", config.name,
                  static_cast<unsigned long>(config.nodeId));
    Serial.println("CAN ready (FreeRTOS, core 0)");
}

void board_hw_log_rx(const NodeState& state, const CanFrame& frame,
                     RxEvent event) {
    if (event == RxEvent::Ignored) return;

    // デコードしたイベントを分類してから、イベント固有の状態を整形。
    if (event == RxEvent::Sync) {
        // SYNCのクロックオフセットと現在の同期時刻を出力。
        Serial.printf("SYNC offset=%lld us now=%llu us\n",
                      static_cast<long long>(state.clockOffsetUs),
                      static_cast<unsigned long long>(
                          can_test_node_synchronized_time_us(
                              state, clock_now_us())));
    } else if (event == RxEvent::Data
            && logDue(&gNextDataLogUs, clock_now_us())) {
        // 有効なデータフレームのペイロードとカウンターを出力。
        Serial.printf("RX id=0x%03lX len=%u payload=%lu "
                      "(tx=%lu rx=%lu)\n",
                      static_cast<unsigned long>(frame.id), frame.len,
                      static_cast<unsigned long>(state.lastRxPayload),
                      static_cast<unsigned long>(state.txCount),
                      static_cast<unsigned long>(state.rxCount));
    } else if (event == RxEvent::Invalid
            && logDue(&gNextInvalidLogUs, clock_now_us())) {
        // 拒否したフレームのIDと長さを出力。
        Serial.printf("RX invalid id=0x%03lX len=%u\n",
                      static_cast<unsigned long>(frame.id), frame.len);
    }
}

void board_hw_log_tx_failure(const CanFrame& frame) {
    // フレームIDを分類し、対応するFIFO警告を出力。
    Serial.println(frame.id == kSyncCanId
                       ? "SYNC TX FIFO full"
                       : "TX FIFO full -- ACK may be missing");
}

void board_hw_log_status(const NodeState& state) {
    const uint64_t nowUs = clock_now_us();
    if (!logDue(&gNextStatusLogUs, nowUs)) return;

    // CAN層の4診断値と、値を保持したまま期限切れを識別する鮮度を出力。
    Serial.printf("CAN busOff=%u busOffCount=%lu rxOverflow=%lu txDrop=%lu "
                  "dataValid=%u clockSynced=%u invalidRx=%lu\n",
                  state.canStatus.busOff,
                  static_cast<unsigned long>(state.canStatus.busOffCount),
                  static_cast<unsigned long>(state.canStatus.rxOverflowCount),
                  static_cast<unsigned long>(state.canStatus.txDropCount),
                  state.dataValid, state.clockSynced,
                  static_cast<unsigned long>(state.invalidRxCount));
}

[[noreturn]] void board_hw_fatal_can(uint32_t error) {
    // すべての有効な処理を停止する前にCANエラーコードを出力。
    Serial.printf("CAN init failed: 0x%lX\n",
                  static_cast<unsigned long>(error));

    // ランタイムへ制御を譲りながら永久に待機。
    for (;;) delay(1000);
}

[[noreturn]] void board_hw_fatal_task() {
    // すべての有効な処理を停止する前にタスク作成エラーを出力。
    Serial.println("CAN task creation failed");

    // ランタイムへ制御を譲りながら永久に待機。
    for (;;) delay(1000);
}
