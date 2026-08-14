#include <unity.h>

#include <cstring>

#include "logic/CanTestNode.h"

/**
 * @brief 共有フィクスチャなしでUnityテストを1つ準備。
 * @details 処理の流れ: テスト開始 --> フィクスチャ処理なし。
 * @return なし。
 */
void setUp() {
    // テスト開始時に共有フィクスチャの処理は不要。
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
    // Unityの集約テスト結果を返す。
    return UNITY_END();
}
