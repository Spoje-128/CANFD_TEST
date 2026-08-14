#pragma once

#include <stdint.h>

constexpr uint8_t kCanFdMaxPayloadLength = 64;

struct CanFrame {
    uint32_t id = 0;
    uint8_t len = 0;
    uint8_t data[kCanFdMaxPayloadLength] = {};
    uint64_t rxTimestampUs = 0;
};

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
