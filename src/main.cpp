#include <ACAN2517FD.h>
#include <Arduino.h>
#include <SPI.h>
#include <hardware/clocks.h>
#include <hardware/sync.h>
#include <pico/time.h>

static const byte PIN_SCK  = 2;   // -> MCP2518FD SCK
static const byte PIN_MOSI = 3;   // -> MCP2518FD SDI
static const byte PIN_MISO = 4;   // <- MCP2518FD SDO
static const byte PIN_CS   = 5;   // -> MCP2518FD nCS
static const byte PIN_INT  = 6;   // <- MCP2518FD INT
static const byte PIN_CLK  = 21;  // -> MCP2518FD OSC1（GPOUT0固定）
static const byte PIN_NODE = 15;  // GNDに落とした側がノードB

ACAN2517FD can(PIN_CS, SPI, PIN_INT);

static uint32_t gMyId, gNextSend = 0, gTx = 0, gRx = 0;
static bool gIsMaster = false;
static uint32_t gNextSync = 0;
static volatile uint64_t gRxIsrUs = 0;
static int64_t gClockOffsetUs = 0;

static constexpr uint32_t ID_SYNC = 0x100;
static constexpr int64_t SYNC_PATH_DELAY_US = 0;  // Calibrate if one-way accuracy matters.

static uint64_t synchronizedTimeUs() {
    return static_cast<uint64_t>(static_cast<int64_t>(time_us_64()) + gClockOffsetUs);
}

void setup() {
    Serial.begin(115200);
    delay(2000);  // USB CDC列挙待ち（while(!Serial)は使わない）

    pinMode(PIN_NODE, INPUT_PULLUP);
    const bool isB = (digitalRead(PIN_NODE) == LOW);
    gIsMaster      = !isB;
    gMyId          = isB ? 0x202 : 0x201;
    Serial.printf("Node %c (id=0x%03lX)\n", isB ? 'B' : 'A', gMyId);

    // (1) MCP2518FDへ4MHz供給: XOSC 12MHz / 3。必ずbeginより前。
    clock_gpio_init(PIN_CLK, CLOCKS_CLK_GPOUT0_CTRL_AUXSRC_VALUE_XOSC_CLKSRC, 3);
    delay(5);

    // (2) SPI0のピンを確定させてからbegin
    SPI.setSCK(PIN_SCK);
    SPI.setTX(PIN_MOSI);
    SPI.setRX(PIN_MISO);
    SPI.begin();

    // (3) 仲裁500k / データ500k（x1なのでBRSは実質無効）
    ACAN2517FDSettings settings(ACAN2517FDSettings::OSC_4MHz10xPLL, 500UL * 1000, DataBitRateFactor::x1);
    settings.mDriverTransmitFIFOSize = 4;
    settings.mDriverReceiveFIFOSize  = 16;
    // これを有効化するとループバックテスト
    // settings.mRequestedMode          = ACAN2517FDSettings::ExternalLoopBack;
    // mRequestedModeは既定でNormal CAN FD。触らない。

    const uint32_t err = can.begin(settings, [] {
        gRxIsrUs = time_us_64();
        can.isr();
    });
    if (err) {
        Serial.printf("CAN init failed: 0x%lX\n", err);
        while (true) delay(1000);  // 黙って進まない
    }
    Serial.println("CAN ready");
    gNextSync = millis() + 250;  // Keep SYNC out of the periodic data frame's TX queue.
}

void loop() {
    if (gIsMaster && millis() >= gNextSync) {
        gNextSync = millis() + 1000;

        CANFDMessage msg;
        msg.id   = ID_SYNC;
        msg.type = CANFDMessage::CANFD_NO_BIT_RATE_SWITCH;
        msg.len  = sizeof(uint64_t);
        const uint64_t t1 = time_us_64();
        memcpy(msg.data, &t1, sizeof(t1));

        if (!can.tryToSend(msg))
            Serial.println("SYNC TX FIFO full");
    }

    if (millis() >= gNextSend) {
        gNextSend = millis() + 500;

        CANFDMessage msg;
        msg.id   = gMyId;
        msg.type = CANFDMessage::CANFD_NO_BIT_RATE_SWITCH;
        msg.len  = 8;
        memcpy(msg.data, &gTx, sizeof(gTx));

        if (can.tryToSend(msg))
            gTx++;
        else
            Serial.println("TX FIFO full -- ACKが返っていない可能性");
    }

    CANFDMessage rx;
    if (can.receive(rx)) {
        gRx++;
        const uint32_t irqState = save_and_disable_interrupts();
        const uint64_t t3 = gRxIsrUs;
        restore_interrupts(irqState);

        if (!gIsMaster && rx.id == ID_SYNC && rx.len == sizeof(uint64_t)) {
            uint64_t t1;
            memcpy(&t1, rx.data, sizeof(t1));
            gClockOffsetUs = static_cast<int64_t>(t1) + SYNC_PATH_DELAY_US - static_cast<int64_t>(t3);
            Serial.printf("SYNC offset=%lld us now=%llu us\n", (long long)gClockOffsetUs, (unsigned long long)synchronizedTimeUs());
        } else {
            uint32_t v = 0;
            memcpy(&v, rx.data, sizeof(v));
            Serial.printf("RX id=0x%03lX len=%u payload=%lu (tx=%lu rx=%lu)\n", (unsigned long)rx.id, rx.len, (unsigned long)v, (unsigned long)gTx, (unsigned long)gRx);
        }
    }
}
