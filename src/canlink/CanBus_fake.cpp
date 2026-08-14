#include "CanBus_fake.h"

#include <stddef.h>

namespace {
constexpr size_t kRxCapacity = 16;
constexpr size_t kTxCapacity = 4;

CanFrame gRxFrames[kRxCapacity];
CanFrame gTxFrames[kTxCapacity];
size_t gRxRead = 0;
size_t gRxCount = 0;
size_t gTxRead = 0;
size_t gTxCount = 0;
CanBusStatus gStatus;
}

uint32_t canbus_init() {
    gRxRead = 0;
    gRxCount = 0;
    gTxRead = 0;
    gTxCount = 0;
    gStatus = {};
    return 0;
}

bool canbus_receive(CanFrame* frame) {
    if (gRxCount == 0) return false;
    *frame = gRxFrames[gRxRead];
    gRxRead = (gRxRead + 1) % kRxCapacity;
    --gRxCount;
    return true;
}

bool canbus_send(const CanFrame& frame) {
    if (gStatus.busOff || !can_frame_is_valid_for_send(frame)
            || gTxCount == kTxCapacity) {
        ++gStatus.txDropCount;
        return false;
    }

    const size_t write = (gTxRead + gTxCount) % kTxCapacity;
    gTxFrames[write] = frame;
    ++gTxCount;
    return true;
}

CanBusStatus canbus_status() {
    return gStatus;
}

bool fake_canbus_push_rx(const CanFrame& frame) {
    if (gRxCount == kRxCapacity) {
        ++gStatus.rxOverflowCount;
        return false;
    }

    const size_t write = (gRxRead + gRxCount) % kRxCapacity;
    gRxFrames[write] = frame;
    ++gRxCount;
    return true;
}

bool fake_canbus_pop_tx(CanFrame* frame) {
    if (gTxCount == 0) return false;
    *frame = gTxFrames[gTxRead];
    gTxRead = (gTxRead + 1) % kTxCapacity;
    --gTxCount;
    return true;
}

void fake_canbus_set_bus_off(bool busOff) {
    if (busOff && !gStatus.busOff) ++gStatus.busOffCount;
    gStatus.busOff = busOff;
}
