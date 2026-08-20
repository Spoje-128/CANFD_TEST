#include "BoardHw.h"

#include <Arduino.h>
#include <pico/unique_id.h>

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

/**
 * @brief Pico固有IDから統一ファーム用standard CAN IDを生成。
 * @details 処理の流れ: FNV-1a初期化 --> 固有ID 8 byte混合
 *          --> 10 bit化 --> 0x200基点ID返却。
 * @param[in] boardId Pico SDKから取得した64 bit固有ID。
 * @return 0x200〜0x5FFに収まるstandard CAN ID。
 * @par 正常系
 * 同じPicoでは再起動や再書込み後も同じCAN IDを返す。
 * @par 異常系
 * 10 bitへ縮約するため別Picoが同じIDになる可能性は残し、通信時に別途検出する。
 */
uint32_t unifiedCanId(const pico_unique_board_id_t& boardId) {
    // 32 bit FNV-1aのoffset basisから8 byteの固有IDを順番に混合。
    uint32_t hash = 2'166'136'261u;
    for (uint8_t value : boardId.id) {
        hash ^= value;
        hash *= 16'777'619u;
    }

    // standard CAN IDの専用範囲へ10 bit hashを配置して返す。
    return kUnifiedNodeCanIdBase + (hash & kUnifiedNodeCanIdMask);
}

/**
 * @brief Pico固有ID 8 byteをログとCAN payload用uint64_tへ変換。
 * @details 処理の流れ: 結果初期化 --> byte 0からlittle-endian配置
 *          --> 64 bit値返却。
 * @param[in] boardId Pico SDKから取得した64 bit固有ID。
 * @return 固有IDをlittle-endianで格納した64 bit値。
 * @par 正常系
 * 同じPicoでは一意性を維持した同じ値を返す。
 * @par 異常系
 * byte順は本プロジェクト内の識別用であり、Pico SDKの文字列表現順とは異なり得る。
 */
uint64_t packedUniqueId(const pico_unique_board_id_t& boardId) {
    // 受信側と同じlittle-endian規則で固有ID 8 byteをuint64_tへ配置。
    uint64_t value = 0;
    for (size_t i = 0; i < sizeof(boardId.id); ++i) {
        value |= static_cast<uint64_t>(boardId.id[i]) << (i * 8);
    }
    return value;
}
}

NodeConfig board_hw_init() {
    // 基板状態と異常を報告できるよう、最初にUSB Serialを開始。
    Serial.begin(115200);
    delay(2000);

    // 起動、heartbeat、致命的異常を表示する内蔵LEDを消灯状態で初期化。
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    // 役割未指定の従来ビルドだけが使うGP15を内部pull-up入力へ設定。
    pinMode(kPinNode, INPUT_PULLUP);

    // 統一ファームではPico固有IDだけからCAN IDを決定し、全台を同一binaryにする。
#ifdef CANFD_UNIFIED
    pico_unique_board_id_t boardId;
    pico_get_unique_board_id(&boardId);
    return {unifiedCanId(boardId), true, 'U', packedUniqueId(boardId)};
#else
#if defined(CANFD_NODE_C)
    constexpr bool isNodeC = true;
    constexpr bool isNodeB = false;
#elif defined(CANFD_NODE_B)
    // nodeA/nodeB環境では、書き込んだファームウェアで役割を確定する。
    constexpr bool isNodeC = false;
    constexpr bool isNodeB = CANFD_NODE_B != 0;
#else
    // 役割未指定の従来ビルドでは、従来どおりGP15ストラップを使用する。
    constexpr bool isNodeC = false;
    const bool isNodeB = digitalRead(kPinNode) == LOW;
#endif

    // 決定した役割をCAN ID、時刻マスター、表示名のNodeConfigへまとめて返す。
    return {isNodeC ? kNodeCCanId
                    : (isNodeB ? kNodeBCanId : kNodeACanId),
            !isNodeB && !isNodeC,
            isNodeC ? 'C' : (isNodeB ? 'B' : 'A'), 0};
#endif
}

void board_hw_log_ready(const NodeConfig& config) {
    // ノード名とstandard CAN IDを1行へ整形。
    Serial.printf("Node %c (id=0x%03lX)\n", config.name,
                  static_cast<unsigned long>(config.nodeId));

    // 統一ファームでは自動選出の根拠となるPico固有IDも起動時に表示。
    if (config.uniqueId != 0) {
        Serial.printf("Unified UID=0x%016llX, initial master candidate\n",
                      static_cast<unsigned long long>(config.uniqueId));
    }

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
                  "invalidRx=%lu idCollision=%u osc=0x%02X(OSCRDY=%u PLLRDY=%u) "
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
                  state.nodeIdCollision,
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
