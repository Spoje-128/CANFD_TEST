#include <Arduino.h>
#ifndef CANFD_SIMPLE_LOOP
#include <FreeRTOS.h>
#include <task.h>
#endif

#include <cstring>

#include "canlink/CanBus.h"
#include "clock/Clock.h"
#include "hw/BoardHw.h"
#include "logic/CanTestNode.h"

namespace {
NodeState gNode;

#ifdef CANFD_LATENCY_TEST
// RTT試験専用のstandard CAN ID。通常データID 0x201～0x203とは分離する。
constexpr uint32_t kLatencyRequestCanId = 0x110;
constexpr uint32_t kLatencyResponseBCanId = 0x111;
constexpr uint32_t kLatencyResponseCCanId = 0x112;
// 100 ms周期なら1秒ログ区間に約10要求となり、Serial負荷を抑えて連続測定できる。
constexpr uint64_t kLatencyRequestPeriodUs = 100'000;
// 統計出力によるUSB SerialとCAN処理への影響を抑えるため1秒ごとに集約する。
constexpr uint64_t kLatencyLogPeriodUs = 1'000'000;

/** @brief 1ノード分のRTT[us]について最新値、最小値、平均用合計、最大値を保持。 */
struct LatencyStats {
    uint32_t samples = 0;
    uint64_t totalUs = 0;
    uint64_t minimumUs = UINT64_MAX;
    uint64_t maximumUs = 0;
    uint64_t lastUs = 0;
};

LatencyStats gLatencyB;
LatencyStats gLatencyC;
uint64_t gNextLatencyRequestUs = 0;
uint64_t gNextLatencyLogUs = 0;
uint32_t gLatencySequence = 0;
uint32_t gLatencyRequestCount = 0;
uint32_t gLatencyResponseCount = 0;
uint32_t gLatencyDropCount = 0;

/**
 * @brief 受信したRTTサンプルを1ノード分の統計へ反映。
 * @details 処理の流れ: サンプル数更新 --> 合計更新 --> 最新値保存
 *          --> 最小値更新 --> 最大値更新。
 * @param[in,out] stats 更新するRTT統計。
 * @param[in] latencyUs 今回観測した往復時間[us]。
 * @return なし。
 * @par 正常系
 * 1サンプルを最新、最小、平均用合計、最大へ重複なく反映する。
 * @par 異常系
 * totalUsのuint64_t overflowは長期連続運転時の既知制限とし、自動飽和は行わない。
 */
void recordLatency(LatencyStats* stats, uint64_t latencyUs) {
    // 平均の分母となる有効サンプル数を1増やす。
    ++stats->samples;

    // 平均の分子となるRTT合計[us]へ今回値を加算。
    stats->totalUs += latencyUs;

    // 周期ログへ表示する直近RTT[us]を保存。
    stats->lastUs = latencyUs;

    // 初回を含め、保存済み最小値より小さい場合だけ更新。
    if (latencyUs < stats->minimumUs) stats->minimumUs = latencyUs;

    // 保存済み最大値より大きい場合だけ更新。
    if (latencyUs > stats->maximumUs) stats->maximumUs = latencyUs;
}

/**
 * @brief 未取得状態を0としてRTT最小値を返す。
 * @details 処理の流れ: サンプル有無確認 --> 0または最小値返却。
 * @param[in] stats 参照するRTT統計。
 * @return 未取得なら0、取得済みなら最小RTT[us]。
 * @par 正常系
 * 1件以上のサンプルがあればminimumUsを返す。
 * @par 異常系
 * UINT64_MAXで初期化された未取得値をログへ出さず、0へ置換する。
 */
uint64_t minimumOrZero(const LatencyStats& stats) {
    // 未取得時の番兵値UINT64_MAXを0へ置き換え、取得済みなら実測最小値を返す。
    return stats.samples == 0 ? 0 : stats.minimumUs;
}

/**
 * @brief 未取得状態と0除算を処理してRTT算術平均を返す。
 * @details 処理の流れ: サンプル有無確認 --> 0または整数平均返却。
 * @param[in] stats 参照するRTT統計。
 * @return 未取得なら0、取得済みならRTT算術平均[us]。
 * @par 正常系
 * totalUsをsamplesで整数除算し、1 us単位の平均を返す。
 * @par 異常系
 * samplesが0なら除算せず0を返す。
 */
uint64_t averageOrZero(const LatencyStats& stats) {
    // サンプル0件では0除算を避け、取得済みの場合だけ整数平均を計算。
    return stats.samples == 0 ? 0 : stats.totalUs / stats.samples;
}

/**
 * @brief 64 byte、500 kbps、BRSなしの要求/応答RTT試験を1周期実行。
 * @details 処理の流れ: RXキュー排出 --> 共通属性検証
 *          --> Node A応答集計またはNode B/C応答送信 --> 現在時刻取得
 *          --> Node A周期要求送信 --> ログ期限確認 --> 統計/診断出力。
 * @return なし。
 * @par 正常系
 * Node Aは100 msごとに要求し、B/C応答の受付時刻と要求格納時刻との差をRTT集計する。
 * Node B/Cは有効な要求の64 byte payloadを保持して対応IDで即時応答する。
 * @par 異常系
 * 属性不一致、未知ID、受信時刻が要求時刻より前の応答は無視し、送信FIFO拒否はdropへ数える。
 * シーケンス別timeoutと重複排除は未実装のため、resp数だけでは欠落ゼロを保証しない。
 * @note 開始時刻はcanbus_send()直前のclock_now_us()、終了時刻はNode AのINT受付時刻である。
 *       したがってRTTには送信FIFO待ち、B/Cの最大約1 msポーリング待ち、応答処理を含む。
 */
void processLatencyCycle() {
    // RXキューに蓄積した要求または応答を空になるまで取り出す。
    CanFrame received;
    while (canbus_receive(&received)) {
        // 全ノード共通でstandard、FD BRSなし、64 byteの属性を検証。
        const bool validFrame = !received.extended
            && received.type == CanFrameType::FdNoBitRateSwitch
            && received.len == kCanFdMaxPayloadLength;

        if (gNode.config.timeMaster) {
            // Node Aでは有効なB/C応答IDだけをRTT集計対象へ分類。
            if (!validFrame
                    || (received.id != kLatencyResponseBCanId
                        && received.id != kLatencyResponseCCanId)) {
                continue;
            }

            // payload byte 8～15からNode A自身が格納した要求時刻[us]を復元。
            uint64_t requestTxUs = 0;
            std::memcpy(&requestTxUs, received.data + 8,
                        sizeof(requestTxUs));
            if (received.rxTimestampUs < requestTxUs) continue;

            // 応答ID別の統計へRTTを記録し、Aが処理した応答総数を更新。
            LatencyStats* stats = received.id == kLatencyResponseBCanId
                ? &gLatencyB : &gLatencyC;
            recordLatency(stats, received.rxTimestampUs - requestTxUs);
            ++gLatencyResponseCount;
        } else if (validFrame && received.id == kLatencyRequestCanId) {
            // Node B/Cでは要求payload全体を保持し、ノード別応答IDを設定。
            CanFrame response;
            response.id = gNode.config.name == 'B'
                ? kLatencyResponseBCanId : kLatencyResponseCCanId;
            response.len = kCanFdMaxPayloadLength;
            std::memcpy(response.data, received.data,
                        kCanFdMaxPayloadLength);

            // 応答を非ブロッキング送信し、受理数またはローカルdrop数を更新。
            if (canbus_send(response)) {
                ++gLatencyResponseCount;
            } else {
                ++gLatencyDropCount;
            }
        }
    }

    // RX処理後のNode Aローカル時刻を、要求期限とpayload timestampに共用。
    const uint64_t nowUs = clock_now_us();

    // Node Aだけが100 ms期限到達時に次の要求フレームを生成して送信。
    if (gNode.config.timeMaster && nowUs >= gNextLatencyRequestUs) {
        gNextLatencyRequestUs = nowUs + kLatencyRequestPeriodUs;
        CanFrame request;
        request.id = kLatencyRequestCanId;
        request.len = kCanFdMaxPayloadLength;

        // byte 0～3へ追跡用sequence、byte 8～15へ送信関数直前の時刻[us]を格納。
        std::memcpy(request.data, &gLatencySequence,
                    sizeof(gLatencySequence));
        std::memcpy(request.data + 8, &nowUs, sizeof(nowUs));
        if (canbus_send(request)) {
            ++gLatencyRequestCount;
            ++gLatencySequence;
        } else {
            ++gLatencyDropCount;
        }
    }

    // Serial負荷を1秒周期へ制限し、期限前は統計を保持したまま終了。
    if (nowUs < gNextLatencyLogUs) return;
    gNextLatencyLogUs = nowUs + kLatencyLogPeriodUs;
    const CanBusStatus status = canbus_status();

    // Node AはB/C別RTT統計、要求/応答/drop、bus-off診断を出力。
    if (gNode.config.timeMaster) {
        Serial.printf(
            "FD64 500k RTT B last/min/avg/max=%llu/%llu/%llu/%llu us n=%lu "
            "C=%llu/%llu/%llu/%llu us n=%lu req=%lu resp=%lu drop=%lu "
            "busOff=%u bdiag0=%08lX\n",
            static_cast<unsigned long long>(gLatencyB.lastUs),
            static_cast<unsigned long long>(minimumOrZero(gLatencyB)),
            static_cast<unsigned long long>(averageOrZero(gLatencyB)),
            static_cast<unsigned long long>(gLatencyB.maximumUs),
            static_cast<unsigned long>(gLatencyB.samples),
            static_cast<unsigned long long>(gLatencyC.lastUs),
            static_cast<unsigned long long>(minimumOrZero(gLatencyC)),
            static_cast<unsigned long long>(averageOrZero(gLatencyC)),
            static_cast<unsigned long long>(gLatencyC.maximumUs),
            static_cast<unsigned long>(gLatencyC.samples),
            static_cast<unsigned long>(gLatencyRequestCount),
            static_cast<unsigned long>(gLatencyResponseCount),
            static_cast<unsigned long>(gLatencyDropCount), status.busOff,
            static_cast<unsigned long>(status.busDiagnostic0));
    } else {
        // Node B/Cは応答FIFO受理数、drop、bus-off診断を出力。
        Serial.printf(
            "FD64 500k Node %c responses=%lu drop=%lu busOff=%u "
            "bdiag0=%08lX\n",
            gNode.config.name,
            static_cast<unsigned long>(gLatencyResponseCount),
            static_cast<unsigned long>(gLatencyDropCount), status.busOff,
            static_cast<unsigned long>(status.busDiagnostic0));
    }
}
#endif

#ifdef CANFD_LOOPBACK_TEST
// 配線診断専用ID。通常通信およびRTT試験IDと重ならないstandard IDを使う。
constexpr uint32_t kLoopbackCanId = 0x555;
// 100 ms周期で送信し、波形観測と目視ログの両方に十分な頻度とする。
constexpr uint64_t kLoopbackTxPeriodUs = 100'000;
// Serial出力がloopback送受信を妨げないよう1秒ごとに集約する。
constexpr uint64_t kLoopbackLogPeriodUs = 1'000'000;
uint64_t gNextLoopbackTxUs = 0;
uint64_t gNextLoopbackLogUs = 0;
uint32_t gLoopbackSequence = 0;
uint32_t gLoopbackTxCount = 0;
uint32_t gLoopbackRxCount = 0;
uint32_t gLoopbackMismatchCount = 0;

/**
 * @brief MCP2518FDのinternal/external loopback送受信を1周期実行。
 * @details 処理の流れ: RXキュー排出 --> sequence復元 --> 属性/順序検証
 *          --> RX/mismatch集計 --> 現在時刻取得 --> 周期フレーム送信
 *          --> ログ期限確認 --> 診断出力。
 * @return なし。
 * @par 正常系
 * 100 msごとに64 byteのFD BRSなしフレームを送り、戻った既送信sequenceをRXへ数える。
 * @par 異常系
 * ID、属性、長さ、sequenceが不一致ならmismatchへ数え、送信拒否はCAN層のdropへ残す。
 */
void processLoopbackCycle() {
    // loopbackで戻ったフレームをRXキューが空になるまで取り出す。
    CanFrame received;
    while (canbus_receive(&received)) {
        // payloadが4 byte以上なら先頭のsequenceを復元し、不足時は0のまま検証。
        uint32_t sequence = 0;
        if (received.len >= sizeof(sequence)) {
            std::memcpy(&sequence, received.data, sizeof(sequence));
        }

        // 診断ID、standard、FD BRSなし、64 byte、送信済みsequenceをまとめて検証。
        const bool valid = received.id == kLoopbackCanId
            && !received.extended
            && received.type == CanFrameType::FdNoBitRateSwitch
            && received.len == kCanFdMaxPayloadLength
            && sequence < gLoopbackSequence;

        // 有効受信と属性/順序不一致を別々の累積カウンターへ記録。
        if (valid) {
            ++gLoopbackRxCount;
        } else {
            ++gLoopbackMismatchCount;
        }
    }

    // RX処理後のローカル時刻を送信期限とログ期限の両方に使用。
    const uint64_t nowUs = clock_now_us();

    // 100 ms期限到達時に現在sequence入りの64 byteフレームを1枚生成。
    if (nowUs >= gNextLoopbackTxUs) {
        gNextLoopbackTxUs = nowUs + kLoopbackTxPeriodUs;
        CanFrame outgoing;
        outgoing.id = kLoopbackCanId;
        outgoing.len = kCanFdMaxPayloadLength;
        std::memcpy(outgoing.data, &gLoopbackSequence,
                    sizeof(gLoopbackSequence));

        // 送信FIFOが受理した場合だけTX件数と次sequenceを進める。
        if (canbus_send(outgoing)) {
            ++gLoopbackTxCount;
            ++gLoopbackSequence;
        }
    }

    // 1秒期限到達時だけ、送受信件数、不一致、drop、bus-offを出力。
    if (nowUs >= gNextLoopbackLogUs) {
        gNextLoopbackLogUs = nowUs + kLoopbackLogPeriodUs;
        const CanBusStatus status = canbus_status();
        Serial.printf("LOOPBACK tx=%lu rx=%lu mismatch=%lu drop=%lu "
                      "busOff=%u\n",
                      static_cast<unsigned long>(gLoopbackTxCount),
                      static_cast<unsigned long>(gLoopbackRxCount),
                      static_cast<unsigned long>(gLoopbackMismatchCount),
                      static_cast<unsigned long>(status.txDropCount),
                      status.busOff);
    }
}
#endif

/**
 * @brief CAN入出力とノードロジックを1回実行。
 * @details 処理の流れ: RX排出 --> 状態更新・記録 --> 現在時刻/診断取得
 *          --> RX-only判定 --> TX収集 --> 送信・結果報告 --> 周期診断出力。
 * @param[in,out] node 更新対象のノード状態。
 * @return なし。
 * @par 正常系
 * 受信をすべて処理し、鮮度を更新して、期限到達済みフレームを最大2枚送信する。
 * @par 異常系
 * 不正受信は状態へInvalidとして記録し、送信拒否は警告とCAN層dropへ残す。
 * RX-only環境では受信と診断だけを行い送信しない。
 */
void processNodeCycle(NodeState* node) {
    // 周期送信処理の前に、キューにあるすべてのRXフレームを排出。
    CanFrame rx;
    while (canbus_receive(&rx)) {
        // 一元管理しているNodeStateへフレームを適用し、結果を記録。
        const RxEvent event = can_test_node_on_frame(node, rx);
        board_hw_log_rx(*node, rx, event);
    }

    // RX排出後の実時刻とCAN診断値を取得し、キュー滞留を含めて鮮度を更新。
    const uint64_t nowUs = clock_now_us();
    can_test_node_step(node, canbus_status(), nowUs);

    // 受信専用診断では送信経路を止め、相手ノードのフレームだけを観測する。
#ifndef CANFD_RX_ONLY
    // 取得済みの現在時刻で送信期限を迎えたフレームを収集。
    CanFrame framesToSend[2];
    const size_t frameCount = can_test_node_collect_tx(
        node, framesToSend, 2, nowUs);
    for (size_t i = 0; i < frameCount; ++i) {
        // 各フレームを送信し、結果をNodeStateの診断情報へ反映。
        const bool sent = canbus_send(framesToSend[i]);
        can_test_node_on_tx_result(node, framesToSend[i], sent);
        if (!sent) board_hw_log_tx_failure(framesToSend[i]);
    }
#endif

    // 高頻度RAW出力を避け、CAN診断と鮮度を周期サマリとして報告。
    board_hw_log_status(*node);
}

/**
 * @brief Core 0でノード処理を一定周期に実行。
 * @details 処理の流れ: 未使用引数破棄 --> 初回ウェイク基準取得
 *          --> モード別周期待機 --> モード別処理1周期実行 --> 永久反復。
 * @param[in] unusedContext FreeRTOSから渡される未使用のタスク引数。
 * @return なし。このタスクは終了しない。
 * @par 正常系
 * RTT試験は1 ms、その他は10 msの絶対周期で選択中の処理を実行する。
 * @par 異常系
 * タスク内部では停止条件を持たず、致命的CAN異常は初期化段階で処理する。
 */
#ifndef CANFD_SIMPLE_LOOP
void taskNode(void* unusedContext) {
    // このタスクではFreeRTOSのタスク引数を使用しない。
    (void)unusedContext;

    // 周期待機に使うRTOSの絶対ウェイク基準を設定。
    TickType_t lastWake = xTaskGetTickCount();

    for (;;) {
        // 遅延試験では応答処理の量子化を抑えるため1 ms周期で待機。
        vTaskDelayUntil(&lastWake,
#ifdef CANFD_LATENCY_TEST
                        pdMS_TO_TICKS(1));
#else
                        pdMS_TO_TICKS(10));
#endif

        // 待機後に、ビルドモードで選択したloopback、RTT、通常処理を1回実行。
#ifdef CANFD_LOOPBACK_TEST
        processLoopbackCycle();
#elif defined(CANFD_LATENCY_TEST)
        processLatencyCycle();
#else
        processNodeCycle(&gNode);
#endif
    }
}
#endif
}

/**
 * @brief 基板、CANバス、ノード状態、CANタスクを初期化。
 * @details 処理の流れ: 基板設定 --> CAN初期化 --> 異常時停止
 *          --> モード別状態初期化 --> simple loop判定 --> タスク作成
 *          --> Core 0アフィニティ設定。
 * @return なし。
 * @par 正常系
 * 選択したモードの状態を初期化し、通常はCAN管理タスクをCore 0で開始する。
 * @par 異常系
 * CAN初期化またはタスク作成に失敗した場合は対応するfatal関数へ移行し戻らない。
 */
void setup() {
    // 基板のストラップを読み取り、シリアル出力アダプターを初期化。
    const NodeConfig config = board_hw_init();

    // いずれかのタスクがバスへアクセスする前にMCP2518FDを初期化。
    const uint32_t canError = canbus_init();

    // 初期化エラーが1 bitでもあれば、コードを反復表示する停止モードへ移行。
    if (canError != 0) board_hw_fatal_can(canError);

    // バス準備後、loopbackは選択モードを表示し、その他はノード状態を初期化。
#ifdef CANFD_LOOPBACK_TEST
#ifdef CANFD_EXTERNAL_LOOPBACK
    Serial.println("CAN FD external loopback ready");
#else
    Serial.println("CAN FD internal loopback ready");
#endif
#else
    can_test_node_init(&gNode, config, clock_now_us());
    board_hw_log_ready(config);
#endif

    // simple loop以外では唯一のCAN管理タスクを作成し、失敗時は停止モードへ移行。
#ifndef CANFD_SIMPLE_LOOP
    TaskHandle_t task = nullptr;
    if (xTaskCreate(taskNode, "Node", 1024, nullptr,
                    tskIDLE_PRIORITY + 2, &task) != pdPASS) {
        board_hw_fatal_task();
    }

    // SPIとCAN状態へのアクセス元を一意にするため、作成済みタスクをCore 0へ固定。
    vTaskCoreAffinitySet(task, 1u << 0);
#endif
}

/**
 * @brief ビルドモードに応じてArduino loopで通常処理または待機を実行。
 * @details 処理の流れ: simple loop判定 --> 通常ノード処理と10 ms待機
 *          またはRTOSへ1秒間委譲 --> 次周期。
 * @return なし。
 * @par 正常系
 * simple loopではFreeRTOS専用タスクを使わず通常処理し、それ以外ではCAN管理タスクへ委ねる。
 * @par 異常系
 * 実行中異常による終了条件は持たず、診断カウンターと周期ログで状態を報告する。
 */
void loop() {
#ifdef CANFD_SIMPLE_LOOP
    // simple loop診断ではArduino loopから通常ノード処理を直接1回実行。
    processNodeCycle(&gNode);

    // 過剰なSPI/Serial負荷を避け、通常タスクと同じ10 ms間隔を確保。
    delay(10);
#else
    // 未使用のArduino loopタスクをRTOSスケジューラーへ譲る。
    vTaskDelay(pdMS_TO_TICKS(1000));
#endif
}
