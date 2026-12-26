#include "ValvePulseQueue.h"

bool ValvePulseQueue::request(uint8_t valve, bool open)
{
    if (valve >= MAX)
        return false;
    want[valve] = open ? Want::OPEN : Want::CLOSE;
    if (state != State::IDLE)
        return false;
    state = State::READY;
    return true;
}

bool ValvePulseQueue::startNext(Want w)
{
    for (uint8_t i = 0; i < MAX; i++) {
        if (want[i] != w)
            continue;
        want[i] = Want::NONE;
        curValve = i;
        curOpen = (w == Want::OPEN);
        state = State::PULSE;
        coils.drive(curValve, curOpen, true);
        return true;
    }
    return false;
}

uint32_t ValvePulseQueue::step()
{
    if (state == State::PULSE) {
        coils.drive(curValve, curOpen, false);
        state = State::GAP;
        return GAP_MS;
    }
    if (state != State::IDLE && (startNext(Want::CLOSE) || startNext(Want::OPEN)))
        return pulseMs;
    state = State::IDLE;
    return 0;
}
