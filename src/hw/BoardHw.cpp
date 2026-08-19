#include "BoardHw.h"

#include <Arduino.h>

#include "clock/Clock.h"

namespace {
constexpr byte kPinNode = 15;
// 高頻度イベントでUSB Serialを詰まらせないため、周期ログを1秒へ制限する。
constexpr uint64_t kLogPeriodUs = 1'000'000;
uint64_t gNextDataLogUs = 0;
uint64_t gNextInvalidLogUs = 0;
uint64_t gNextStatusLogUs = 0;
uint32_t gHeartbeatCount = 0;

/**
 * @brief 周期ログの出力期限を判定し、出力時だけ次回期限を更新。
 * @details 処理の流れ: 現在時刻と期限比較 --> 期限前ならfalse
 *          --> 次回期限設定 --> true返却。
 * @param[in,out] nextLogUs 次回出力してよい起動後時刻[us]。
 * @param[in] nowUs 判定に使う現在の起動後時刻[us]。
 * @return ログを出力してよい場合はtrue。
 * @par 正常系
 * 期限到達時に次回を1秒後へ更新し、呼出し側へ出力を許可する。
 * @par 異常系
 * 期限前は状態を変更せずfalseを返す。時刻巻戻しは再起動以外では想定しない。
 */
bool logDue(uint64_t* nextLogUs, uint64_t nowUs) {
    // 期限前なら次回期限を維持したままログを抑制。
    if (nowUs < *nextLogUs) return false;

    // 今回の出力を許可し、次回期限を現在時刻から1秒後へ更新。
    *nextLogUs = nowUs + kLogPeriodUs;
    return true;
}
}

NodeConfig board_hw_init() {
    // 基板状態と異常を報告できるよう、最初にUSB Serialを開始。
    Serial.begin(115200);
    delay(2000);

    // 起動、heartbeat、致命的異常を表示する内蔵LEDを消灯状態で初期化。
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    // 役割未指定ビルドのフォールバックに使うGP15を内部pull-up入力へ設定。
    pinMode(kPinNode, INPUT_PULLUP);

    // ビルドフラグを優先し、未指定時だけGP15 LOWをNode Bとして役割決定。
#ifdef CANFD_NODE_C
    constexpr bool isNodeC = true;
    constexpr bool isNodeB = false;
#elif defined(CANFD_NODE_B)
    // nodeA/nodeB環境では、書き込んだファームウェアで役割を確定する。
    constexpr bool isNodeC = false;
    constexpr bool isNodeB = CANFD_NODE_B != 0;
#else
    // 役割未指定のビルドでは、従来どおりGP15ストラップを使用する。
    constexpr bool isNodeC = false;
    const bool isNodeB = digitalRead(kPinNode) == LOW;
#endif

    // 決定した役割をCAN ID、時刻マスター、表示名のNodeConfigへまとめて返す。
    return {isNodeC ? kNodeCCanId
                    : (isNodeB ? kNodeBCanId : kNodeACanId),
            !isNodeB && !isNodeC,
            isNodeC ? 'C' : (isNodeB ? 'B' : 'A')};
}

void board_hw_log_ready(const NodeConfig& config) {
    // ノード名とstandard CAN IDを1行へ整形。
    Serial.printf("Node %c (id=0x%03lX)\n", config.name,
                  static_cast<unsigned long>(config.nodeId));

    // CAN初期化とCore 0実行準備が完了したことを出力。
    Serial.println("CAN ready (FreeRTOS, core 0)");
}

void board_hw_log_rx(const NodeState& state, const CanFrame& frame,
                     RxEvent event) {
    // 状態へ反映しないフレームはログ量削減のため出力対象から除外。
    if (event == RxEvent::Ignored) return;

    // デコード済みイベントをSYNC、Data、Invalidへ分類。
    if (event == RxEvent::Sync) {
        // SYNCは毎回、クロックoffsetと現在の同期時刻[us]を整形して出力。
        Serial.printf("SYNC offset=%lld us now=%llu us\n",
                      static_cast<long long>(state.clockOffsetUs),
                      static_cast<unsigned long long>(
                          can_test_node_synchronized_time_us(
                              state, clock_now_us())));
    } else if (event == RxEvent::Data
            && logDue(&gNextDataLogUs, clock_now_us())) {
        // Dataは1秒へ制限し、有効ペイロードと送受信カウンターを出力。
        Serial.printf("RX id=0x%03lX len=%u payload=%lu "
                      "(tx=%lu rx=%lu)\n",
                      static_cast<unsigned long>(frame.id), frame.len,
                      static_cast<unsigned long>(state.lastRxPayload),
                      static_cast<unsigned long>(state.txCount),
                      static_cast<unsigned long>(state.rxCount));
    } else if (event == RxEvent::Invalid
            && logDue(&gNextInvalidLogUs, clock_now_us())) {
        // Invalidは1秒へ制限し、拒否したIDと長さを出力。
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
    // 1秒の出力期限前ならLEDとSerialを更新せず終了。
    const uint64_t nowUs = clock_now_us();
    if (!logDue(&gNextStatusLogUs, nowUs)) return;

    // Aは1秒、B/Cは2秒ごとに状態を反転し、書込み済み役割をLEDで識別。
    ++gHeartbeatCount;
    const uint32_t heartbeatDivisor = state.config.name == 'A' ? 1u : 2u;
    digitalWrite(LED_BUILTIN,
                 ((gHeartbeatCount / heartbeatDivisor) & 1u) != 0);

    // NodeStateと主要なMCP状態bitを人が読みやすい1行へ整形して出力。
    Serial.printf("Node %c CAN tx=%lu rx=%lu busOff=%u busOffCount=%lu "
                  "rxOverflow=%lu txDrop=%lu dataValid=%u clockSynced=%u "
                  "invalidRx=%lu osc=0x%02X(OSCRDY=%u PLLRDY=%u) "
                  "int=0x%02X(RXIF=%u) fifo1=0x%02X(NEMPTY=%u) "
                  "mode=%u flt0=0x%02X trec=0x%08lX\n",
                  state.config.name,
                  static_cast<unsigned long>(state.txCount),
                  static_cast<unsigned long>(state.rxCount),
                  state.canStatus.busOff,
                  static_cast<unsigned long>(state.canStatus.busOffCount),
                  static_cast<unsigned long>(state.canStatus.rxOverflowCount),
                  static_cast<unsigned long>(state.canStatus.txDropCount),
                  state.dataValid, state.clockSynced,
                  static_cast<unsigned long>(state.invalidRxCount),
                  state.canStatus.oscillatorStatus,
                  (state.canStatus.oscillatorStatus >> 2) & 1u,
                  state.canStatus.oscillatorStatus & 1u,
                  state.canStatus.interruptFlags,
                  (state.canStatus.interruptFlags >> 1) & 1u,
                  state.canStatus.receiveFifoStatus,
                  state.canStatus.receiveFifoStatus & 1u,
                  (state.canStatus.controllerStatus >> 5) & 0x7u,
                  state.canStatus.filterControl,
                  static_cast<unsigned long>(state.canStatus.errorCounters));
    // FIFO、filter、bus diagnostic、device IDのレジスタ生値を2行目へ出力。
    Serial.printf("REG txreq=%08lX txsta=%02X rxcon=%08lX txcon=%08lX "
                  "obj0=%08lX mask0=%08lX bdiag0=%08lX bdiag1=%08lX "
                  "devid=%08lX\n",
                  static_cast<unsigned long>(state.canStatus.txRequest),
                  state.canStatus.transmitFifoStatus,
                  static_cast<unsigned long>(state.canStatus.receiveFifoControl),
                  static_cast<unsigned long>(state.canStatus.transmitFifoControl),
                  static_cast<unsigned long>(state.canStatus.filterObject),
                  static_cast<unsigned long>(state.canStatus.filterMask),
                  static_cast<unsigned long>(state.canStatus.busDiagnostic0),
                  static_cast<unsigned long>(state.canStatus.busDiagnostic1),
                  static_cast<unsigned long>(state.canStatus.deviceId));
}

[[noreturn]] void board_hw_fatal_can(uint32_t error) {
    // 接続が起動ログより遅れても診断できるよう、永久反復へ移行。
    for (;;) {
        // 1秒ごとにLEDを反転し、CAN初期化失敗を視覚表示。
        digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));

        // ACAN2517FDと基板診断を合成したエラーコードを反復出力。
        Serial.printf("CAN init failed: 0x%lX\n",
                      static_cast<unsigned long>(error));

        // SerialとLEDを観測できる1秒間隔で次の反復まで待機。
        delay(1000);
    }
}

[[noreturn]] void board_hw_fatal_task() {
    // すべての有効な処理を停止する前にタスク作成エラーを出力。
    Serial.println("CAN task creation failed");

    // CANタスクを開始せず、視認しやすい200 ms周期のLED点滅を永久反復。
    for (;;) {
        // タスク作成失敗をCAN初期化失敗より高速なLED反転で識別。
        digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));

        // Arduinoランタイムへ制御を返しながら200 ms待機。
        delay(200);
    }
}
