#include "CanBus.h"

#include <ACAN2517FD.h>
#include <Arduino.h>
#include <SPI.h>
#include <cstring>
#include <hardware/clocks.h>
#include <hardware/sync.h>

#include "clock/Clock.h"

namespace {
constexpr byte kPinSck = 2;
constexpr byte kPinMosi = 3;
constexpr byte kPinMiso = 4;
constexpr byte kPinCs = 5;
constexpr byte kPinInt = 6;
constexpr byte kPinClock = 21;

ACAN2517FD gCan(kPinCs, SPI, kPinInt);
volatile uint64_t gRxIsrUs = 0;
bool gBusOff = false;
uint32_t gBusOffCount = 0;
uint32_t gTxDropCount = 0;

CanFrameType toCanFrameType(CANFDMessage::Type type) {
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

CANFDMessage::Type toDriverFrameType(CanFrameType type) {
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
    gBusOff = false;
    gBusOffCount = 0;
    gTxDropCount = 0;

    // XOSCからMCPクロックを開始し、PLLが安定するまで待機。
    clock_gpio_init(kPinClock,
                    CLOCKS_CLK_GPOUT0_CTRL_AUXSRC_VALUE_XOSC_CLKSRC, 3);
    delay(5);

    // 周辺機器を開始する前に、固定のSPI0ピンを設定。
    SPI.setSCK(kPinSck);
    SPI.setTX(kPinMosi);
    SPI.setRX(kPinMiso);
    SPI.begin();

    // 同じ調停レートとデータレート、および有限長のソフトウェアFIFOを設定。
    ACAN2517FDSettings settings(ACAN2517FDSettings::OSC_4MHz10xPLL,
                                500UL * 1000, DataBitRateFactor::x1);
    settings.mDriverTransmitFIFOSize = 4;
    settings.mDriverReceiveFIFOSize = 16;

    // ドライバがSPI処理を行う前に、割り込み受付時刻を記録。
    return gCan.begin(settings, [] {
        gRxIsrUs = clock_now_us();
        gCan.isr();
    });
}

bool canbus_receive(CanFrame* frame) {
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
    const bool busOff = (gCan.errorCounters() & (1u << 21)) != 0;
    if (busOff && !gBusOff) ++gBusOffCount;
    gBusOff = busOff;

    // ponytail: 10 msポーリングで遷移を数える。より短い事象が問題ならCANエラー割り込みへ移す。
    return {gBusOff,
            gBusOffCount,
            gCan.hardwareReceiveBufferOverflowCount(),
            gTxDropCount};
}
