#pragma once

#include <stdint.h>

constexpr uint8_t kCanFdMaxPayloadLength = 64;

enum class CanFrameType : uint8_t {
    ClassicData,
    Remote,
    FdNoBitRateSwitch,
    FdBitRateSwitch,
};

struct CanFrame {
    uint32_t id = 0;
    uint8_t len = 0;
    uint8_t data[kCanFdMaxPayloadLength] = {};
    uint64_t rxTimestampUs = 0;
    bool extended = false;
    CanFrameType type = CanFrameType::FdNoBitRateSwitch;
};

struct CanBusStatus {
    bool busOff = false;
    uint32_t busOffCount = 0;
    uint32_t rxOverflowCount = 0;
    uint32_t txDropCount = 0;
};

inline bool can_frame_is_valid_for_send(const CanFrame& frame) {
    if (frame.id > (frame.extended ? 0x1FFFFFFFu : 0x7FFu)) return false;
    if (frame.type == CanFrameType::ClassicData
            || frame.type == CanFrameType::Remote) {
        return frame.len <= 8;
    }
    return frame.len <= 8 || frame.len == 12 || frame.len == 16
        || frame.len == 20 || frame.len == 24 || frame.len == 32
        || frame.len == 48 || frame.len == 64;
}

/**
 * @brief MCP2518FDを使用するCAN FDバスを初期化。
 * @details 処理の流れ: 4 MHzクロック開始 --> SPI設定 --> MCP2518FD設定
 *          --> タイムスタンプ付きISR接続。
 * @return 成功時は0、それ以外はACAN2517FDのエラービットマスク。
 */
uint32_t canbus_init();

/**
 * @brief CANドライバのキューから受信フレームを1つ取り出す。
 * @details 処理の流れ: ドライバフレーム受信 --> 長さ検証 --> ISR時刻取得
 *          --> CanFrameへ変換。
 * @param[out] frame 取り出したフレームの格納先。
 * @return 有効なフレームを返せた場合はtrue。
 */
bool canbus_receive(CanFrame* frame);

/**
 * @brief アプリケーションフレームをCAN FD送信用に1つキューへ追加。
 * @details 処理の流れ: 長さ検証 --> ドライバフレームへ変換 --> キュー追加。
 * @param[in] frame 送信するフレーム。
 * @return ドライバがフレームを受理した場合はtrue。
 */
bool canbus_send(const CanFrame& frame);

/**
 * @brief CANコントローラと有限長キューの最小診断値を取得。
 * @details 処理の流れ: bus-off状態確認 --> 遷移回数更新 --> RX overflow取得
 *          --> TX drop数とともにスナップショット返却。
 * @return 現在状態と起動後の累積診断値。
 */
CanBusStatus canbus_status();
