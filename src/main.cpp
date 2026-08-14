#include <Arduino.h>
#include <FreeRTOS.h>
#include <task.h>

#include "canlink/CanBus.h"
#include "clock/Clock.h"
#include "hw/BoardHw.h"
#include "logic/CanTestNode.h"

namespace {
NodeState gNode;

/**
 * @brief CAN入出力とノードロジックを1回実行。
 * @details 処理の流れ: 現在時刻取得 --> RX排出 --> 状態更新・記録
 *          --> TX収集 --> 送信・結果報告。
 * @param[in,out] node 更新対象のノード状態。
 * @return なし。
 */
void processNodeCycle(NodeState* node) {
    // 周期送信処理の前に、キューにあるすべてのRXフレームを排出。
    CanFrame rx;
    while (canbus_receive(&rx)) {
        // 一元管理しているNodeStateへフレームを適用し、結果を記録。
        const RxEvent event = can_test_node_on_frame(node, rx);
        board_hw_log_rx(*node, rx, event);
    }

    // RX排出後の実時刻とCAN診断値から、鮮度と通信状態を更新。
    const uint64_t nowUs = clock_now_us();
    can_test_node_step(node, canbus_status(), nowUs);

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

    // 高頻度RAW出力を避け、CAN診断と鮮度を周期サマリとして報告。
    board_hw_log_status(*node);
}

/**
 * @brief Core 0でノード処理を一定周期に実行。
 * @details 処理の流れ: 周期待機 --> ノード処理1周期を実行 --> 周期待機。
 * @param[in] unusedContext FreeRTOSから渡される未使用のタスク引数。
 * @return なし。このタスクは終了しない。
 */
void taskNode(void* unusedContext) {
    // このタスクではFreeRTOSのタスク引数を使用しない。
    (void)unusedContext;

    // 周期待機に使うRTOSの絶対ウェイク基準を設定。
    TickType_t lastWake = xTaskGetTickCount();

    for (;;) {
        // 絶対時刻基準の10 ms周期で待機。
        vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(10));

        // 待機後に、CAN入出力とノードロジックを1回実行。
        processNodeCycle(&gNode);
    }
}
}

/**
 * @brief 基板、CANバス、ノード状態、CANタスクを初期化。
 * @details 処理の流れ: 基板設定 --> CAN初期化 --> 状態初期化 --> タスク作成
 *          --> Core 0アフィニティ設定。
 * @return なし。
 */
void setup() {
    // 基板のストラップを読み取り、シリアル出力アダプターを初期化。
    const NodeConfig config = board_hw_init();

    // いずれかのタスクがバスへアクセスする前にMCP2518FDを初期化。
    const uint32_t canError = canbus_init();
    if (canError != 0) board_hw_fatal_can(canError);

    // バスの準備完了後に、永続状態を一元管理する領域を初期化。
    can_test_node_init(&gNode, config, clock_now_us());
    board_hw_log_ready(config);

    // 唯一のCAN管理タスクを作成してからCore 0へのアフィニティを設定。
    TaskHandle_t task = nullptr;
    if (xTaskCreate(taskNode, "Node", 1024, nullptr,
                    tskIDLE_PRIORITY + 2, &task) != pdPASS) {
        board_hw_fatal_task();
    }
    vTaskCoreAffinitySet(task, 1u << 0);
}

/**
 * @brief 起動後はArduinoのloopタスクを待機。
 * @details 処理の流れ: Arduino loop --> RTOS遅延 --> Arduino loop。
 * @return なし。
 */
void loop() {
    // 未使用のArduino loopタスクをRTOSスケジューラーへ譲る。
    vTaskDelay(pdMS_TO_TICKS(1000));
}
