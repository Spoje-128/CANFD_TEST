#include <unity.h>

#include <cstring>

#include "canlink/CanBus_fake.h"
#include "clock/Clock.h"
#include "clock/Clock_fake.h"
#include "logic/CanTestNode.h"

/**
 * @brief 共有フィクスチャなしでUnityテストを1つ準備。
 * @details 処理の流れ: テスト開始 --> フィクスチャ処理なし。
 * @return なし。
 */
void setUp() {
    // 各テストを空のfake busと時刻0から開始し、テスト間の過渡状態を分離。
    canbus_init();
    fake_clock_set_us(0);
}

/**
 * @brief 共有フィクスチャなしでUnityテストを1つ終了。
 * @details 処理の流れ: テスト終了 --> フィクスチャの後片付けなし。
 * @return なし。
 */
void tearDown() {
    // テスト終了時に共有フィクスチャの後片付けは不要。
}

/**
 * @brief マスターの初回データとSYNCの送信期限を検証。
 * @details 処理の流れ: マスター初期化 --> データ期限で収集
 *          --> SYNC期限で収集。
 * @return なし。失敗時はUnityが記録する。
 */
void test_master_schedules_data_and_sync() {
    // 既知のハードウェア時刻でタイムマスターノードを初期化。
    NodeState state;
    can_test_node_init(&state, {0x201, true, 'A'}, 1'000'000);

    // 初回データ期限で収集し、ノードフレームを検証。
    CanFrame frames[2];
    TEST_ASSERT_EQUAL_size_t(1,
        can_test_node_collect_tx(&state, frames, 2, 1'000'000));
    TEST_ASSERT_EQUAL_UINT32(0x201, frames[0].id);
    TEST_ASSERT_EQUAL_UINT8(kCanFdMaxPayloadLength, frames[0].len);

    // 初回SYNC期限で収集し、SYNCフレームを検証。
    TEST_ASSERT_EQUAL_size_t(1,
        can_test_node_collect_tx(&state, frames, 2, 1'250'000));
    TEST_ASSERT_EQUAL_UINT32(kSyncCanId, frames[0].id);
    TEST_ASSERT_EQUAL_UINT8(sizeof(uint64_t), frames[0].len);
}

/**
 * @brief フォロワーが受信したSYNCオフセットを適用することを検証。
 * @details 処理の流れ: フォロワー初期化 --> タイムスタンプ付きSYNC適用
 *          --> 同期時刻検証。
 * @return なし。失敗時はUnityが記録する。
 */
void test_follower_applies_sync_offset() {
    // クロック補正なしでフォロワーを初期化。
    NodeState state;
    can_test_node_init(&state, {0x202, false, 'B'}, 0);

    // 既知の正のオフセットを持つタイムスタンプ付きSYNCフレームを適用。
    CanFrame sync;
    sync.id = kSyncCanId;
    sync.len = sizeof(uint64_t);
    sync.rxTimestampUs = 900;
    const uint64_t masterTxUs = 1000;
    std::memcpy(sync.data, &masterTxUs, sizeof(masterTxUs));

    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Sync),
                      static_cast<int>(can_test_node_on_frame(&state, sync)));

    // 保存されたオフセットと、それを反映した同期時刻を検証。
    TEST_ASSERT_TRUE(state.clockSynced);
    TEST_ASSERT_EQUAL_INT64(100, state.clockOffsetUs);
    TEST_ASSERT_EQUAL_UINT64(1100,
        can_test_node_synchronized_time_us(state, 1000));
}

/**
 * @brief サイズ不足のデータペイロードが拒否されることを検証。
 * @details 処理の流れ: フォロワー初期化 --> 短いフレーム適用
 *          --> 無効フレーム数検証。
 * @return なし。失敗時はUnityが記録する。
 */
void test_short_frame_is_rejected() {
    // 受信診断値をゼロにしてフォロワーを初期化。
    NodeState state;
    can_test_node_init(&state, {0x202, false, 'B'}, 0);

    // uint32_tテストカウンターを格納できない短いフレームを適用。
    CanFrame frame;
    frame.id = 0x201;
    frame.len = 3;

    // 拒否されたことと、更新された無効フレーム数を検証。
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Invalid),
                      static_cast<int>(can_test_node_on_frame(&state, frame)));
    TEST_ASSERT_EQUAL_UINT32(1, state.invalidRxCount);
}

/**
 * @brief 未知IDと属性不一致フレームがノード状態を更新しないことを検証。
 * @details 処理の流れ: 未知ID注入 --> 無視確認 --> extended SYNC注入
 *          --> 無効判定と未同期状態確認。
 * @return なし。失敗時はUnityが記録する。
 */
void test_unknown_and_wrong_type_frames_are_not_accepted() {
    NodeState state;
    can_test_node_init(&state, {kNodeBCanId, false, 'B'}, 0);

    CanFrame unknown;
    unknown.id = 0x300;
    unknown.len = kCanFdMaxPayloadLength;
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Ignored),
                      static_cast<int>(can_test_node_on_frame(&state,
                                                              unknown)));
    TEST_ASSERT_FALSE(state.dataValid);
    TEST_ASSERT_EQUAL_UINT32(0, state.invalidRxCount);

    CanFrame sync;
    sync.id = kSyncCanId;
    sync.len = sizeof(uint64_t);
    sync.extended = true;
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Invalid),
                      static_cast<int>(can_test_node_on_frame(&state, sync)));
    TEST_ASSERT_FALSE(state.clockSynced);
    TEST_ASSERT_EQUAL_UINT32(1, state.invalidRxCount);
}

/**
 * @brief データとSYNCが最終成功時刻からの経過で無効化されることを検証。
 * @details 処理の流れ: 有効データ/SYNC適用 --> 期限内step --> 期限超過step
 *          --> validity解除確認。
 * @return なし。失敗時はUnityが記録する。
 */
void test_data_and_sync_expire_from_last_success() {
    NodeState state;
    can_test_node_init(&state, {kNodeBCanId, false, 'B'}, 0);

    CanFrame data;
    data.id = kNodeACanId;
    data.len = kCanFdMaxPayloadLength;
    data.rxTimestampUs = 1'000;
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Data),
                      static_cast<int>(can_test_node_on_frame(&state, data)));

    CanFrame sync;
    sync.id = kSyncCanId;
    sync.len = sizeof(uint64_t);
    sync.rxTimestampUs = 1'000;
    const uint64_t masterTxUs = 1'100;
    std::memcpy(sync.data, &masterTxUs, sizeof(masterTxUs));
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Sync),
                      static_cast<int>(can_test_node_on_frame(&state, sync)));

    can_test_node_step(&state, {}, 1'000 + kDataTimeoutUs);
    TEST_ASSERT_TRUE(state.dataValid);
    TEST_ASSERT_TRUE(state.clockSynced);

    can_test_node_step(&state, {}, 1'001 + kSyncTimeoutUs);
    TEST_ASSERT_FALSE(state.dataValid);
    TEST_ASSERT_FALSE(state.clockSynced);
}

/**
 * @brief fake busと仮想時計でフレームinからフレームoutまでを検証。
 * @details 処理の流れ: RX注入 --> ノード状態更新 --> step/collect_tx
 *          --> fake TXリングから出力検査。
 * @return なし。失敗時はUnityが記録する。
 */
void test_fake_bus_end_to_end() {
    fake_clock_set_us(1'000'000);
    NodeState state;
    can_test_node_init(&state, {kNodeBCanId, false, 'B'}, clock_now_us());

    CanFrame injected;
    injected.id = kNodeACanId;
    injected.len = kCanFdMaxPayloadLength;
    injected.rxTimestampUs = clock_now_us();
    const uint32_t peerCount = 42;
    std::memcpy(injected.data, &peerCount, sizeof(peerCount));
    TEST_ASSERT_TRUE(fake_canbus_push_rx(injected));

    CanFrame received;
    TEST_ASSERT_TRUE(canbus_receive(&received));
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Data),
                      static_cast<int>(can_test_node_on_frame(&state,
                                                              received)));
    can_test_node_step(&state, canbus_status(), clock_now_us());
    TEST_ASSERT_TRUE(state.dataValid);
    TEST_ASSERT_EQUAL_UINT32(peerCount, state.lastRxPayload);

    CanFrame outgoing[2];
    const size_t count = can_test_node_collect_tx(
        &state, outgoing, 2, clock_now_us());
    TEST_ASSERT_EQUAL_size_t(1, count);
    const bool sent = canbus_send(outgoing[0]);
    can_test_node_on_tx_result(&state, outgoing[0], sent);
    TEST_ASSERT_TRUE(sent);

    CanFrame captured;
    TEST_ASSERT_TRUE(fake_canbus_pop_tx(&captured));
    TEST_ASSERT_EQUAL_UINT32(kNodeBCanId, captured.id);
    TEST_ASSERT_FALSE(captured.extended);
    TEST_ASSERT_EQUAL(static_cast<int>(CanFrameType::FdNoBitRateSwitch),
                      static_cast<int>(captured.type));
}

/**
 * @brief fake CAN層が運用に必要な4診断値を更新することを検証。
 * @details 処理の流れ: bus-off遷移 --> 送信drop --> RX overflow
 *          --> statusスナップショット検査。
 * @return なし。失敗時はUnityが記録する。
 */
void test_fake_bus_reports_minimum_diagnostics() {
    CanFrame frame;
    frame.id = kNodeACanId;
    frame.len = 9;
    TEST_ASSERT_FALSE(canbus_send(frame));

    fake_canbus_set_bus_off(true);
    frame.len = kCanFdMaxPayloadLength;
    TEST_ASSERT_FALSE(canbus_send(frame));

    fake_canbus_set_bus_off(false);
    fake_canbus_set_bus_off(true);
    for (size_t i = 0; i < 16; ++i) {
        TEST_ASSERT_TRUE(fake_canbus_push_rx(frame));
    }
    TEST_ASSERT_FALSE(fake_canbus_push_rx(frame));

    const CanBusStatus status = canbus_status();
    TEST_ASSERT_TRUE(status.busOff);
    TEST_ASSERT_EQUAL_UINT32(2, status.busOffCount);
    TEST_ASSERT_EQUAL_UINT32(1, status.rxOverflowCount);
    TEST_ASSERT_EQUAL_UINT32(2, status.txDropCount);
}

/**
 * @brief ネイティブのノードロジックテストスイートを実行。
 * @details 処理の流れ: Unity初期化 --> テスト実行 --> テスト結果返却。
 * @param[in] argc コマンドライン引数の個数。テストでは未使用。
 * @param[in] argv コマンドライン引数の配列。テストでは未使用。
 * @return Unityが集約したテスト終了コード。
 */
int main(int argc, char** argv) {
    // このテスト実行ファイルではコマンドライン引数を使用しない。
    (void)argc;
    (void)argv;

    // Unityランナーを初期化。
    UNITY_BEGIN();

    // この実行ファイル内のノードロジックテストをすべて実行。
    RUN_TEST(test_master_schedules_data_and_sync);
    RUN_TEST(test_follower_applies_sync_offset);
    RUN_TEST(test_short_frame_is_rejected);
    RUN_TEST(test_unknown_and_wrong_type_frames_are_not_accepted);
    RUN_TEST(test_data_and_sync_expire_from_last_success);
    RUN_TEST(test_fake_bus_end_to_end);
    RUN_TEST(test_fake_bus_reports_minimum_diagnostics);
    // Unityの集約テスト結果を返す。
    return UNITY_END();
}
