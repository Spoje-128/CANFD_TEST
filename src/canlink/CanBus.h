#pragma once

#include <stdint.h>

// CAN FD規格で1フレームに格納できる最大ペイロード長[byte]。
constexpr uint8_t kCanFdMaxPayloadLength = 64;
// 以下の上位ビットはACAN2517FDのエラー領域と重ならない基板診断値。
constexpr uint32_t kCanBusErrorSpiPinConfiguration = 1u << 31;
constexpr uint32_t kCanBusErrorClockOutputInactive = 1u << 30;
constexpr uint32_t kCanBusErrorRawSpiDiagnostic = 1u << 29;
constexpr uint32_t kCanBusDiagnosticClockActive = 1u << 23;

enum class CanFrameType : uint8_t {
    ClassicData,
    Remote,
    FdNoBitRateSwitch,
    FdBitRateSwitch,
};

/** @brief 実機CAN層とFake CAN層が共有する1フレームの表現。 */
struct CanFrame {
    uint32_t id = 0;
    uint8_t len = 0;
    uint8_t data[kCanFdMaxPayloadLength] = {};
    uint64_t rxTimestampUs = 0;
    bool extended = false;
    CanFrameType type = CanFrameType::FdNoBitRateSwitch;
};

/** @brief CANコントローラ、FIFO、送受信処理の診断スナップショット。 */
struct CanBusStatus {
    bool busOff = false;
    uint32_t busOffCount = 0;
    uint32_t rxOverflowCount = 0;
    uint32_t txDropCount = 0;
    uint8_t oscillatorStatus = 0;
    uint8_t interruptFlags = 0;
    uint8_t receiveFifoStatus = 0;
    uint8_t controllerStatus = 0;
    uint8_t filterControl = 0;
    uint32_t errorCounters = 0;
    uint32_t txRequest = 0;
    uint32_t receiveFifoControl = 0;
    uint32_t transmitFifoControl = 0;
    uint8_t transmitFifoStatus = 0;
    uint32_t filterObject = 0;
    uint32_t filterMask = 0;
    uint32_t busDiagnostic0 = 0;
    uint32_t busDiagnostic1 = 0;
    uint32_t deviceId = 0;
};

/**
 * @brief CAN ID、フレーム種別、ペイロード長が送信可能か判定。
 * @param[in] frame 検証するアプリケーションフレーム。
 * @return 送信可能な組み合わせならtrue、それ以外はfalse。
 * @details 処理の流れ: CAN ID範囲検証 --> Classic CAN長検証
 *          --> CAN FD DLC対応長検証。
 * @par 正常系
 * standard/extended IDが範囲内で、フレーム種別に対応する長さならtrueを返す。
 * @par 異常系
 * ID範囲外、Classic CANの8 byte超過、CAN FDのDLCへ変換できない長さはfalseを返す。
 */
inline bool can_frame_is_valid_for_send(const CanFrame& frame) {
    // standardは11 bit、extendedは29 bitのCAN ID範囲内か検証。
    if (frame.id > (frame.extended ? 0x1FFFFFFFu : 0x7FFu)) return false;

    // Classic CANのデータ/リモートフレームは最大8 byteに制限。
    if (frame.type == CanFrameType::ClassicData
            || frame.type == CanFrameType::Remote) {
        return frame.len <= 8;
    }

    // CAN FDはDLCで表現できる離散的なペイロード長だけを許可。
    return frame.len <= 8 || frame.len == 12 || frame.len == 16
        || frame.len == 20 || frame.len == 24 || frame.len == 32
        || frame.len == 48 || frame.len == 64;
}

/**
 * @brief MCP2518FDを使用するCAN FDバスを初期化。
 * @details 処理の流れ: 診断状態初期化 --> nCS非選択化 --> XOSC由来4 MHzクロック開始
 *          --> SPI設定 --> MCP2518FD設定 --> ISRまたはポーリング設定
 *          --> 初期化結果診断。
 * @return 成功時は0、異常時はACAN2517FDと基板診断を合成したビットマスク。
 * @par 正常系
 * MCP2518FDの内部PLLで4 MHz入力を40 MHzへ逓倍し、Normal、loopback、
 * または診断用Classic CANモードで起動する。
 * @par 異常系
 * SPIピン設定、クロック出力、MCP初期化の失敗を個別の診断ビットで返す。
 */
uint32_t canbus_init();

/**
 * @brief CANドライバのキューから受信フレームを1つ取り出す。
 * @details 処理の流れ: ドライバフレーム受信 --> 長さ検証 --> ISR時刻取得
 *          --> CanFrameへ変換。
 * @param[out] frame 取り出したフレームの格納先。
 * @return 有効なフレームを返せた場合はtrue。
 * @par 正常系
 * 受信キュー先頭をCanFrameへ変換し、受付時刻[us]とともに返す。
 * @par 異常系
 * キューが空、または受信長が64 byteを超える場合はfalseを返す。
 * frameはnullptrでないことを呼び出し側の事前条件とする。
 */
bool canbus_receive(CanFrame* frame);

/**
 * @brief アプリケーションフレームをCAN FD送信用に1つキューへ追加。
 * @details 処理の流れ: 長さ検証 --> ドライバフレームへ変換 --> キュー追加。
 * @param[in] frame 送信するフレーム。
 * @return ドライバがフレームを受理した場合はtrue。
 * @par 正常系
 * 検証済みフレームをブロックせず送信FIFOへ追加する。
 * @par 異常系
 * フレーム属性が不正、bus-off、またはFIFO満杯の場合はdrop数を増やしてfalseを返す。
 */
bool canbus_send(const CanFrame& frame);

/**
 * @brief CANコントローラ、FIFO、送受信処理の診断値を取得。
 * @details 処理の流れ: bus-off状態確認 --> 遷移回数更新
 *          --> 診断レジスタ排他読出し --> ソフトウェア診断値合成
 *          --> スナップショット返却。
 * @return 現在状態と起動後の累積診断値。
 * @par 正常系
 * MCP2518FDの主要レジスタとドライバの累積カウンターを同一スナップショットで返す。
 * @par 異常系
 * SPI読出し値自体の妥当性は判定せず、生値を呼び出し側の診断用として返す。
 */
CanBusStatus canbus_status();
