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
 * @par 正常系
 * Fake CANのリング/診断値とFake Clockを毎回同じ初期状態へ戻す。
 * @par 異常系
 * 初期化失敗のないFake実装だけを対象とし、実機初期化異常は扱わない。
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
 * @par 正常系
 * 動的資源を持たないため明示的な解放を行わない。
 * @par 異常系
 * 後処理失敗は発生しない。
 */
void tearDown() {
    // テスト終了時に共有フィクスチャの後片付けは不要。
}

/**
 * @brief マスターの初回データとSYNCの送信期限を検証。
 * @details 処理の流れ: マスター初期化 --> データ期限で収集
 *          --> SYNC期限で収集。
 * @return なし。失敗時はUnityが記録する。
 * @par 正常系
 * 起動直後はデータ1枚、250 ms後はSYNC 1枚が生成されることを確認する。
 * @par 異常系
 * 枚数、ID、長さが期待と異なればUnity assertionで失敗する。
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
 * @par 正常系
 * masterTxUs=1000、rxTimestampUs=900から+100 usのoffsetを適用することを確認する。
 * @par 異常系
 * イベント分類、同期状態、offset、同期時刻の不一致を個別assertionで検出する。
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
 * @par 正常系
 * 期待長未満の既知ノードフレームをInvalidとして1件記録する。
 * @par 異常系
 * Invalid以外の分類またはinvalidRxCount未更新をassertionで検出する。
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
 * @par 正常系
 * 未知IDはIgnored、属性不一致の既知SYNCはInvalidとして区別する。
 * @par 異常系
 * 未知IDによる状態更新、または不正SYNCによる同期成立をassertionで検出する。
 */
void test_unknown_and_wrong_type_frames_are_not_accepted() {
    // 未知IDと属性不一致を受信するNode Bを正常初期状態で準備。
    NodeState state;
    can_test_node_init(&state, {kNodeBCanId, false, 'B'}, 0);

    // 統一ファーム予約範囲にも属さない0x700を注入し、Ignoredを確認。
    CanFrame unknown;
    unknown.id = 0x700;
    unknown.len = kCanFdMaxPayloadLength;
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Ignored),
                      static_cast<int>(can_test_node_on_frame(&state,
                                                              unknown)));
    TEST_ASSERT_FALSE(state.dataValid);
    TEST_ASSERT_EQUAL_UINT32(0, state.invalidRxCount);

    // extended属性を付けたSYNCを注入し、Invalidで同期しないことを確認。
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
 * @brief Node AがNode B/Cを他ノードとして受理し、自己IDを無視することを検証。
 * @details 処理の流れ: Node A初期化 --> Node Bデータ適用
 *          --> Node Cデータ適用 --> Node A自己ID適用 --> 最終状態確認。
 * @return なし。失敗時はUnityが記録する。
 * @par 正常系
 * B/CはいずれもDataとして受理し、最後に受けたCのIDとpayloadを保持する。
 * @par 異常系
 * 自己IDはIgnoredとなり、最後の有効な他ノード状態を上書きしない。
 */
void test_three_node_peer_ids_are_accepted() {
    // Node B/Cの両方をpeerとして受信するNode Aを初期化。
    NodeState state;
    can_test_node_init(&state, {kNodeACanId, true, 'A'}, 0);

    // Node Bの有効な64 byte FDデータを適用し、Data分類を確認。
    CanFrame frame;
    frame.id = kNodeBCanId;
    frame.len = kCanFdMaxPayloadLength;
    frame.rxTimestampUs = 100;
    uint32_t payload = 20;
    std::memcpy(frame.data, &payload, sizeof(payload));
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Data),
                      static_cast<int>(can_test_node_on_frame(&state, frame)));

    // Node Cの有効な64 byte FDデータを適用し、最新peer状態への更新を確認。
    frame.id = kNodeCCanId;
    frame.rxTimestampUs = 200;
    payload = 30;
    std::memcpy(frame.data, &payload, sizeof(payload));
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Data),
                      static_cast<int>(can_test_node_on_frame(&state, frame)));

    // Node A自身のIDを適用し、loopback相当フレームがIgnoredになることを確認。
    frame.id = kNodeACanId;
    frame.rxTimestampUs = 300;
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Ignored),
                      static_cast<int>(can_test_node_on_frame(&state, frame)));

    // 自己ID受信後も、最後の有効なNode C情報が保持されることを確認。
    TEST_ASSERT_EQUAL_UINT32(kNodeCCanId, state.lastRxId);
    TEST_ASSERT_EQUAL_UINT32(30, state.lastRxPayload);
    TEST_ASSERT_EQUAL_UINT64(200, state.lastDataRxUs);
}

/**
 * @brief 統一ファームが固有IDを送信し、最小固有IDへマスターを集約することを検証。
 * @details 処理の流れ: 統一ノード初期化 --> 自ノードフレーム生成
 *          --> payload固有ID検証 --> 小さい固有IDのpeer受信
 *          --> マスター降格確認 --> 同一CAN ID衝突注入 --> 診断確認。
 * @return なし。失敗時はUnityが記録する。
 * @par 正常系
 * 同じbinary由来のpeerを動的IDで受理し、固有ID最小の1台だけをマスター候補へ残す。
 * @par 異常系
 * 自ノードと同じCAN IDから別固有IDを受信した場合、Invalidと衝突診断を記録する。
 */
void test_unified_nodes_elect_master_and_detect_id_collision() {
    // 動的CAN IDと固有IDを持ち、起動直後はマスター候補の統一ノードを初期化。
    constexpr uint64_t ownUniqueId = 0x2222;
    NodeState state;
    can_test_node_init(&state, {0x345, true, 'U', ownUniqueId}, 0);

    // 自ノードの初回データを生成し、payload byte 8〜15へ固有IDが入ることを確認。
    CanFrame outgoing[2];
    TEST_ASSERT_EQUAL_size_t(1,
        can_test_node_collect_tx(&state, outgoing, 2, 0));
    uint64_t encodedUniqueId = 0;
    std::memcpy(&encodedUniqueId,
                outgoing[0].data + kNodeUniqueIdPayloadOffset,
                sizeof(encodedUniqueId));
    TEST_ASSERT_EQUAL_UINT64(ownUniqueId, encodedUniqueId);

    // より小さい固有IDのpeerデータを受理し、自ノードがフォロワーへ降格することを確認。
    CanFrame peer;
    peer.id = 0x444;
    peer.len = kCanFdMaxPayloadLength;
    peer.rxTimestampUs = 100;
    constexpr uint64_t lowerUniqueId = 0x1111;
    std::memcpy(peer.data + kNodeUniqueIdPayloadOffset,
                &lowerUniqueId, sizeof(lowerUniqueId));
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Data),
                      static_cast<int>(can_test_node_on_frame(&state, peer)));
    TEST_ASSERT_FALSE(state.config.timeMaster);

    // 自ノードと同じCAN IDへ別固有IDを載せ、hash衝突として拒否することを確認。
    peer.id = state.config.nodeId;
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Invalid),
                      static_cast<int>(can_test_node_on_frame(&state, peer)));
    TEST_ASSERT_TRUE(state.nodeIdCollision);
    TEST_ASSERT_EQUAL_UINT32(1, state.invalidRxCount);
}

/**
 * @brief データとSYNCが最終成功時刻からの経過で無効化されることを検証。
 * @details 処理の流れ: 有効データ/SYNC適用 --> 期限内step --> 期限超過step
 *          --> validity解除確認。
 * @return なし。失敗時はUnityが記録する。
 * @par 正常系
 * 最終成功時刻から期限ちょうどまでは有効、1 us超過後は無効になることを確認する。
 * @par 異常系
 * 境界条件の早すぎる失効または期限超過後の残存をassertionで検出する。
 */
void test_data_and_sync_expire_from_last_success() {
    // データとSYNCの鮮度を独立に検証するNode Bを初期化。
    NodeState state;
    can_test_node_init(&state, {kNodeBCanId, false, 'B'}, 0);

    // 受信時刻1000 usの有効なNode Aデータを適用。
    CanFrame data;
    data.id = kNodeACanId;
    data.len = kCanFdMaxPayloadLength;
    data.rxTimestampUs = 1'000;
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Data),
                      static_cast<int>(can_test_node_on_frame(&state, data)));

    // 同じ受信時刻1000 usの有効なSYNCを適用。
    CanFrame sync;
    sync.id = kSyncCanId;
    sync.len = sizeof(uint64_t);
    sync.rxTimestampUs = 1'000;
    const uint64_t masterTxUs = 1'100;
    std::memcpy(sync.data, &masterTxUs, sizeof(masterTxUs));
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Sync),
                      static_cast<int>(can_test_node_on_frame(&state, sync)));

    // データ期限ちょうどでは比較条件が超過でないため、両状態が有効なことを確認。
    can_test_node_step(&state, {}, 1'000 + kDataTimeoutUs);
    TEST_ASSERT_TRUE(state.dataValid);
    TEST_ASSERT_TRUE(state.clockSynced);

    // 両期限を1 us超えた時点でデータとSYNCの有効状態が解除されることを確認。
    can_test_node_step(&state, {}, 1'001 + kSyncTimeoutUs);
    TEST_ASSERT_FALSE(state.dataValid);
    TEST_ASSERT_FALSE(state.clockSynced);
}

/**
 * @brief fake busと仮想時計でフレームinからフレームoutまでを検証。
 * @details 処理の流れ: RX注入 --> ノード状態更新 --> step/collect_tx
 *          --> fake TXリングから出力検査。
 * @return なし。失敗時はUnityが記録する。
 * @par 正常系
 * Fake RX注入から状態更新、周期TX生成、Fake TX回収まで1経路を通して確認する。
 * @par 異常系
 * 各境界の受理失敗、状態不一致、送信属性不一致をassertionで局所化する。
 */
void test_fake_bus_end_to_end() {
    // 決定論的な開始時刻とNode B状態を準備。
    fake_clock_set_us(1'000'000);
    NodeState state;
    can_test_node_init(&state, {kNodeBCanId, false, 'B'}, clock_now_us());

    // Node Aの有効な64 byteデータをFake RXリングへ注入。
    CanFrame injected;
    injected.id = kNodeACanId;
    injected.len = kCanFdMaxPayloadLength;
    injected.rxTimestampUs = clock_now_us();
    const uint32_t peerCount = 42;
    std::memcpy(injected.data, &peerCount, sizeof(peerCount));
    TEST_ASSERT_TRUE(fake_canbus_push_rx(injected));

    // CAN層から受信してノードロジックへ適用し、payloadと鮮度を確認。
    CanFrame received;
    TEST_ASSERT_TRUE(canbus_receive(&received));
    TEST_ASSERT_EQUAL(static_cast<int>(RxEvent::Data),
                      static_cast<int>(can_test_node_on_frame(&state,
                                                              received)));
    can_test_node_step(&state, canbus_status(), clock_now_us());
    TEST_ASSERT_TRUE(state.dataValid);
    TEST_ASSERT_EQUAL_UINT32(peerCount, state.lastRxPayload);

    // 同じ時刻で期限到達済みのNode B送信フレームを収集し、Fake TXへ送信。
    CanFrame outgoing[2];
    const size_t count = can_test_node_collect_tx(
        &state, outgoing, 2, clock_now_us());
    TEST_ASSERT_EQUAL_size_t(1, count);
    const bool sent = canbus_send(outgoing[0]);
    can_test_node_on_tx_result(&state, outgoing[0], sent);
    TEST_ASSERT_TRUE(sent);

    // Fake TXリングから送信結果を回収し、IDとFD属性を確認。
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
 * @par 正常系
 * bus-off現在値/遷移2回、RX overflow 1回、TX drop 2回を確認する。
 * @par 異常系
 * Fake CAN層の異常カウンターが欠落または過剰更新された場合にassertionで検出する。
 */
void test_fake_bus_reports_minimum_diagnostics() {
    // CAN FD DLCへ変換できない9 byteを送り、属性不正dropを1件生成。
    CanFrame frame;
    frame.id = kNodeACanId;
    frame.len = 9;
    TEST_ASSERT_FALSE(canbus_send(frame));

    // bus-offへ遷移して有効長を送信し、bus-off起因dropを1件生成。
    fake_canbus_set_bus_off(true);
    frame.len = kCanFdMaxPayloadLength;
    TEST_ASSERT_FALSE(canbus_send(frame));

    // bus-offを解除後に再発させ、立上り累積が2回になる状態を作る。
    fake_canbus_set_bus_off(false);
    fake_canbus_set_bus_off(true);
    // 16件のRX容量を満たして17件目を拒否させ、overflowを1件生成。
    for (size_t i = 0; i < 16; ++i) {
        TEST_ASSERT_TRUE(fake_canbus_push_rx(frame));
    }
    TEST_ASSERT_FALSE(fake_canbus_push_rx(frame));

    // 診断スナップショットを取得し、現在状態と全累積値を確認。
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
 * @par 正常系
 * 登録した全テストを実行し、すべて成功ならUnityの成功コードを返す。
 * @par 異常系
 * 1件以上のassertion失敗があればUnityの非0終了コードを返す。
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
    RUN_TEST(test_three_node_peer_ids_are_accepted);
    RUN_TEST(test_unified_nodes_elect_master_and_detect_id_collision);
    RUN_TEST(test_data_and_sync_expire_from_last_success);
    RUN_TEST(test_fake_bus_end_to_end);
    RUN_TEST(test_fake_bus_reports_minimum_diagnostics);
    // Unityの集約テスト結果を返す。
    return UNITY_END();
}
