#include "CanBus.h"

#include <ACAN2517FD.h>
#include <Arduino.h>
#include <SPI.h>
#include <cstring>
#include <hardware/clocks.h>
#include <hardware/gpio.h>
#include <hardware/pwm.h>
#include <hardware/sync.h>

#include "clock/Clock.h"

namespace {
// SPI0とMCP2518FDの接続ピン。SDI/SDO反転は配線診断時だけ有効化する。
constexpr byte kPinSck = 2;
#ifdef CANFD_SWAP_SPI_DATA_PINS
constexpr byte kPinMosi = 4;
constexpr byte kPinMiso = 3;
#else
constexpr byte kPinMosi = 3;
constexpr byte kPinMiso = 4;
#endif
constexpr byte kPinCs = 5;
constexpr byte kPinInt = 6;
constexpr byte kPinClock = 7;
// MCP2518FDをPLLなしで動かすため、OSC1へ実測確認済みの4 MHzを供給する。
constexpr uint32_t kMcpClockHz = 4'000'000;
// 以下はMCP2518FDデータシート記載の診断対象レジスタのbyte address。
constexpr uint16_t kRegisterControllerStatus = 0x002;
constexpr uint16_t kRegisterInterrupt = 0x01C;
constexpr uint16_t kRegisterTxRequest = 0x030;
constexpr uint16_t kRegisterBusDiagnostic0 = 0x038;
constexpr uint16_t kRegisterBusDiagnostic1 = 0x03C;
constexpr uint16_t kRegisterReceiveFifoControl = 0x05C;
constexpr uint16_t kRegisterReceiveFifoStatus = 0x060;
constexpr uint16_t kRegisterTransmitFifoControl = 0x068;
constexpr uint16_t kRegisterTransmitFifoStatus = 0x06C;
constexpr uint16_t kRegisterFilterControl = 0x1D0;
constexpr uint16_t kRegisterFilterObject = 0x1F0;
constexpr uint16_t kRegisterFilterMask = 0x1F4;
constexpr uint16_t kRegisterOscillatorStatus = 0xE01;
constexpr uint16_t kRegisterDeviceId = 0xE14;

#ifdef CANFD_POLLING
ACAN2517FD gCan(kPinCs, SPI, 255);
#else
ACAN2517FD gCan(kPinCs, SPI, kPinInt);
#endif
volatile uint64_t gRxIsrUs = 0;
bool gBusOff = false;
uint32_t gBusOffCount = 0;
uint32_t gTxDropCount = 0;

/**
 * @brief GP7のMCP入力クロックに十分な論理遷移があるか簡易確認。
 * @details 処理の流れ: 初期レベル取得 --> 500 us間の遷移回数計測
 *          --> 最低遷移回数判定。
 * @return 500 us内に10回以上の遷移を観測した場合はtrue。
 * @par 正常系
 * 4 MHz PWMが動作していれば、ソフトウェアループで観測できた遷移からtrueを返す。
 * @par 異常系
 * GP7が固定レベル、未設定、または観測回数不足ならfalseを返す。
 */
bool clockOutputIsActive() {
    // 遷移検出の基準となる現在のGPIOレベルを取得。
    bool previous = gpio_get(kPinClock);
    uint32_t transitions = 0;

    // 起動処理を長時間止めない500 usの診断窓でレベル変化を数える。
    const uint64_t deadlineUs = clock_now_us() + 500;
    while (clock_now_us() < deadlineUs) {
        const bool current = gpio_get(kPinClock);
        if (current != previous) ++transitions;
        previous = current;
    }

    // CPUサンプリングは4 MHz全エッジを捕捉できないため、存在確認用の低い閾値で判定。
    return transitions >= 10;
}

/**
 * @brief MCP2518FDレジスタをSPIで1 byte直接読み出す。
 * @details 処理の流れ: READ命令生成 --> SPIトランザクション開始
 *          --> nCS選択 --> 命令/アドレス送信 --> 1 byte受信
 *          --> nCS解除 --> SPIトランザクション終了。
 * @param[in] address 読み出すMCP2518FDレジスタのbyte address。
 * @return 読み出した8 bitのレジスタ生値。
 * @par 正常系
 * MCPが応答すれば指定アドレスの下位1 byteを返す。
 * @par 異常系
 * SPI応答異常をこの関数単独では判定せず、受信した生値を診断側へ返す。
 */
uint8_t readMcpRegister8(uint16_t address) {
    // 12 bitアドレスへMCP2518FDのREAD命令コードを合成。
    const uint16_t command = (address & 0x0FFFu) | (0b0011u << 12);

    // 起動失敗時にも読める保守的な800 kHz、SPI mode 0で通信を開始。
    SPI.beginTransaction(SPISettings(800'000, MSBFIRST, SPI_MODE0));

    // nCSをLOWにしてREAD命令とアドレスを上位byteから送信。
    digitalWrite(kPinCs, LOW);
    SPI.transfer(static_cast<uint8_t>(command >> 8));
    SPI.transfer(static_cast<uint8_t>(command));

    // ダミーbyte送信と同時にレジスタ値を受信。
    const uint8_t value = SPI.transfer(static_cast<uint8_t>(0));

    // nCSをHIGHへ戻し、他のSPI利用へトランザクションを解放。
    digitalWrite(kPinCs, HIGH);
    SPI.endTransaction();
    return value;
}

/**
 * @brief MCP2518FDレジスタをSPIで4 byte直接読み出す。
 * @details 処理の流れ: READ命令生成 --> SPIトランザクション開始
 *          --> nCS選択 --> 命令/アドレス送信 --> little-endian 4 byte受信
 *          --> nCS解除 --> SPIトランザクション終了。
 * @param[in] address 読み出すMCP2518FDレジスタのbyte address。
 * @return 読み出した32 bitのレジスタ生値。
 * @par 正常系
 * MCPが応答すれば連続4 byteをlittle-endianのuint32_tへ復元して返す。
 * @par 異常系
 * SPI応答異常をこの関数単独では判定せず、受信した生値を診断側へ返す。
 */
uint32_t readMcpRegister32(uint16_t address) {
    // 12 bitアドレスへMCP2518FDのREAD命令コードを合成。
    const uint16_t command = (address & 0x0FFFu) | (0b0011u << 12);

    // 起動失敗時にも読める保守的な800 kHz、SPI mode 0で通信を開始。
    SPI.beginTransaction(SPISettings(800'000, MSBFIRST, SPI_MODE0));

    // nCSをLOWにしてREAD命令とアドレスを上位byteから送信。
    digitalWrite(kPinCs, LOW);
    SPI.transfer(static_cast<uint8_t>(command >> 8));
    SPI.transfer(static_cast<uint8_t>(command));

    // MCPのlittle-endian連続4 byteをuint32_tへ復元。
    uint32_t value = SPI.transfer(static_cast<uint8_t>(0));
    value |= static_cast<uint32_t>(SPI.transfer(static_cast<uint8_t>(0))) << 8;
    value |= static_cast<uint32_t>(SPI.transfer(static_cast<uint8_t>(0))) << 16;
    value |= static_cast<uint32_t>(SPI.transfer(static_cast<uint8_t>(0))) << 24;

    // nCSをHIGHへ戻し、他のSPI利用へトランザクションを解放。
    digitalWrite(kPinCs, HIGH);
    SPI.endTransaction();
    return value;
}

/**
 * @brief ACAN2517FDの受信種別をアプリケーション種別へ変換。
 * @details 処理の流れ: ドライバ種別分類 --> 対応するCanFrameType返却。
 * @param[in] type ACAN2517FDが返したフレーム種別。
 * @return 対応するCanFrameType。
 * @par 正常系
 * Remote、Classic、FD BRSあり/なしを1対1で変換する。
 * @par 異常系
 * 未知の列挙値は安全側のFD BRSなしとして扱う。
 */
CanFrameType toCanFrameType(CANFDMessage::Type type) {
    // ドライバ列挙値をアプリケーション共通の列挙値へ分類。
    switch (type) {
        case CANFDMessage::CAN_REMOTE:
            return CanFrameType::Remote;
        case CANFDMessage::CAN_DATA:
            return CanFrameType::ClassicData;
        case CANFDMessage::CANFD_WITH_BIT_RATE_SWITCH:
            return CanFrameType::FdBitRateSwitch;
        case CANFDMessage::CANFD_NO_BIT_RATE_SWITCH:
        default:
            return CanFrameType::FdNoBitRateSwitch;
    }
}

/**
 * @brief アプリケーション種別をACAN2517FDの送信種別へ変換。
 * @details 処理の流れ: CanFrameType分類 --> 対応するドライバ種別返却。
 * @param[in] type 送信するアプリケーションフレーム種別。
 * @return 対応するACAN2517FDのフレーム種別。
 * @par 正常系
 * Remote、Classic、FD BRSあり/なしを1対1で変換する。
 * @par 異常系
 * 未知の列挙値は安全側のFD BRSなしとして扱う。
 */
CANFDMessage::Type toDriverFrameType(CanFrameType type) {
    // アプリケーション共通の列挙値をドライバ列挙値へ分類。
    switch (type) {
        case CanFrameType::Remote:
            return CANFDMessage::CAN_REMOTE;
        case CanFrameType::ClassicData:
            return CANFDMessage::CAN_DATA;
        case CanFrameType::FdBitRateSwitch:
            return CANFDMessage::CANFD_WITH_BIT_RATE_SWITCH;
        case CanFrameType::FdNoBitRateSwitch:
        default:
            return CANFDMessage::CANFD_NO_BIT_RATE_SWITCH;
    }
}
}

uint32_t canbus_init() {
    // 前回起動のbus-off、遷移回数、送信drop診断を初期化。
    gBusOff = false;
    gBusOffCount = 0;
    gTxDropCount = 0;

    // クロックやSCKが動き始める前に、MCPを必ず非選択状態へ置く。
    digitalWrite(kPinCs, HIGH);
    pinMode(kPinCs, OUTPUT);

    // PWMからMCPクロックを開始し、発振入力が安定するまで待機。
    // GP7のPWMを50%デューティで駆動し、MCPへ4 MHzを供給する。
    // wrap=1ではPWM周期が2カウントなので、PWMカウンタを8 MHzにする。
    const uint clockSlice = pwm_gpio_to_slice_num(kPinClock);
    const uint clockChannel = pwm_gpio_to_channel(kPinClock);
    const float clockDivider =
        static_cast<float>(clock_get_hz(clk_sys)) /
        static_cast<float>(kMcpClockHz * 2U);
    pwm_set_enabled(clockSlice, false);
    gpio_set_function(kPinClock, GPIO_FUNC_PWM);
    pwm_set_clkdiv(clockSlice, clockDivider);
    pwm_set_wrap(clockSlice, 1);
    pwm_set_chan_level(clockSlice, clockChannel, 1);
    pwm_set_counter(clockSlice, 0);
    pwm_set_enabled(clockSlice, true);
    delay(20);
#ifdef CANFD_LOOPBACK_TEST
    if (!clockOutputIsActive()) {
        return kCanBusErrorClockOutputInactive;
    }
#endif

    // 周辺機器を開始する前に、固定のSPI0ピンを設定。
    const bool sckConfigured = SPI.setSCK(kPinSck);
    const bool mosiConfigured = SPI.setTX(kPinMosi);
    const bool misoConfigured = SPI.setRX(kPinMiso);
    if (!sckConfigured || !mosiConfigured || !misoConfigured) {
        return kCanBusErrorSpiPinConfiguration;
    }
    // ループバック時は、応答のないSDOが浮いているかLOW固定かを区別する。
#ifdef CANFD_LOOPBACK_TEST
    pinMode(kPinMiso, INPUT_PULLUP);
#endif
    SPI.begin();

    // 同じ調停レートとデータレート、および有限長のソフトウェアFIFOを設定。
    constexpr uint32_t arbitrationBitRate =
#ifdef CANFD_CLASSIC_DIAGNOSTIC
        125UL * 1000;
#else
        500UL * 1000;
#endif
    ACAN2517FDSettings settings(ACAN2517FDSettings::OSC_4MHz,
                                arbitrationBitRate,
                                DataBitRateFactor::x1);
    settings.mDriverTransmitFIFOSize = 4;
    settings.mDriverReceiveFIFOSize = 16;
#if defined(CANFD_INTERNAL_LOOPBACK)
    settings.mRequestedMode = ACAN2517FDSettings::InternalLoopBack;
#elif defined(CANFD_EXTERNAL_LOOPBACK)
    settings.mRequestedMode = ACAN2517FDSettings::ExternalLoopBack;
#endif

    // 設定済みのSPI、クロック、FIFO、動作モードでMCP2518FDを初期化。
    uint32_t error = 0;
#ifdef CANFD_POLLING
    // ポーリング環境ではINTピンを使わず、canbus_receive()からisr()を呼ぶ。
    error = gCan.begin(settings, nullptr);
#else
    error = gCan.begin(settings, [] {
        // ISRでは受付時刻[us]の記録とドライバ処理だけを行い、ログや集計は行わない。
        gRxIsrUs = clock_now_us();
        gCan.isr();
    });
#endif

    // 初期化失敗時は発振状態とクロック遷移を合成し、配線切り分け情報を返す。
    if (error != 0) {
        const uint8_t oscillatorStatus = readMcpRegister8(
            kRegisterOscillatorStatus);
        const bool clockActive = clockOutputIsActive();
        error |= static_cast<uint32_t>(oscillatorStatus) << 24;
        if (clockActive) error |= kCanBusDiagnosticClockActive;
#ifdef CANFD_LOOPBACK_TEST
        // CiCON+2の生値をbit 8～15へ格納し、MISO応答の切り分けに使う。
        const uint8_t con2 = readMcpRegister8(0x002);
        return error | kCanBusErrorRawSpiDiagnostic
            | (static_cast<uint32_t>(con2) << 8);
#else
        return error;
#endif
    }

    // すべての初期化と診断を通過した場合だけ成功を返す。
    return 0;
}

bool canbus_receive(CanFrame* frame) {
#ifdef CANFD_POLLING
    // INT配線を使わず、呼出し時刻を記録してからMCP2518FDの割り込み要因を処理。
    gRxIsrUs = clock_now_us();
    gCan.isr();
#endif
    // ドライバの受信キューからフレームを1つ取り出す。
    CANFDMessage message;
    if (!gCan.receive(message)) return false;

    // CanFrameへコピーする前に、あり得ないペイロード長を拒否。
    if (message.len > sizeof(frame->data)) return false;

    // 分割読み出しを防ぎながら、64ビットのISRタイムスタンプを取得。
    const uint32_t savedInterruptState = save_and_disable_interrupts();
    const uint64_t rxTimestampUs = gRxIsrUs;
    restore_interrupts(savedInterruptState);

    // ドライバ固有のメッセージをアプリケーションフレーム型へ変換。
    frame->id = message.id;
    frame->len = message.len;
    std::memcpy(frame->data, message.data, message.len);
    frame->rxTimestampUs = rxTimestampUs;
    frame->extended = message.ext;
    frame->type = toCanFrameType(message.type);
    return true;
}

bool canbus_send(const CanFrame& frame) {
    // バス境界でCAN ID、フレーム種別、DLCにできない長さを拒否。
    if (!can_frame_is_valid_for_send(frame)) {
        ++gTxDropCount;
        return false;
    }

    // アプリケーションフレームをACAN2517FDの送信用表現へ変換。
    CANFDMessage message;
    message.id = frame.id;
    message.ext = frame.extended;
    message.type = toDriverFrameType(frame.type);
    message.len = frame.len;
    std::memcpy(message.data, frame.data, frame.len);

    // CAN管理タスクをブロックせずにキューへ追加。
    const bool sent = gCan.tryToSend(message);
    if (!sent) ++gTxDropCount;
    return sent;
}

CanBusStatus canbus_status() {
    // MCP2518FD CiTREC.TXBO(bit 21)から現在のbus-off状態を取得。
    const uint32_t errorCounters = gCan.errorCounters();
    const bool busOff = (errorCounters & (1u << 21)) != 0;
    if (busOff && !gBusOff) ++gBusOffCount;
    gBusOff = busOff;

    // ISRのSPIアクセスと競合しないよう、全診断レジスタの読出し中は割り込みを排他。
    // この処理は複数回の800 kHz SPI転送を含むため、遅延試験では1秒ログ時だけ呼ぶ。
    const uint32_t savedInterruptState = save_and_disable_interrupts();
    const uint8_t oscillatorStatus = readMcpRegister8(
        kRegisterOscillatorStatus);
    const uint8_t interruptFlags = readMcpRegister8(kRegisterInterrupt);
    const uint8_t receiveFifoStatus = readMcpRegister8(
        kRegisterReceiveFifoStatus);
    const uint8_t controllerStatus = readMcpRegister8(
        kRegisterControllerStatus);
    const uint8_t filterControl = readMcpRegister8(kRegisterFilterControl);
    const uint32_t txRequest = readMcpRegister32(kRegisterTxRequest);
    const uint32_t receiveFifoControl = readMcpRegister32(
        kRegisterReceiveFifoControl);
    const uint32_t transmitFifoControl = readMcpRegister32(
        kRegisterTransmitFifoControl);
    const uint8_t transmitFifoStatus = readMcpRegister8(
        kRegisterTransmitFifoStatus);
    const uint32_t filterObject = readMcpRegister32(kRegisterFilterObject);
    const uint32_t filterMask = readMcpRegister32(kRegisterFilterMask);
    const uint32_t busDiagnostic0 = readMcpRegister32(
        kRegisterBusDiagnostic0);
    const uint32_t busDiagnostic1 = readMcpRegister32(
        kRegisterBusDiagnostic1);
    const uint32_t deviceId = readMcpRegister32(kRegisterDeviceId);
    // 診断スナップショットを揃えてから、保存していた割り込み状態を復元。
    restore_interrupts(savedInterruptState);

    // 現在状態、累積カウンター、MCPレジスタ生値を1つのスナップショットへ合成。
    // ponytail: bus-off遷移は呼出し周期で数える。短い事象が問題ならCANエラー割り込みへ移す。
    return {gBusOff,
            gBusOffCount,
            gCan.hardwareReceiveBufferOverflowCount(),
            gTxDropCount,
            oscillatorStatus,
            interruptFlags,
            receiveFifoStatus,
            controllerStatus,
            filterControl,
            errorCounters,
            txRequest,
            receiveFifoControl,
            transmitFifoControl,
            transmitFifoStatus,
            filterObject,
            filterMask,
            busDiagnostic0,
            busDiagnostic1,
            deviceId};
}
