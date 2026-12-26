// Stations silently drop any command whose sequence is not above the last one they saw. The counter restarted
// at 0 with the gateway, so after a power cut every command, CLOSE included, was ignored until it caught up.
// These cases pin the fix: numbers are reserved on flash in blocks, and a reboot resumes above the reservation.
#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/SeqTable.h"
#include "modules/irrigation/TxSequence.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_station_accepts_the_first_command_after_a_gateway_reboot()
{
    SeqTable station;
    uint32_t flash = 0;
    uint32_t last = 0;
    for (int boot = 0; boot < 5; boot++) {
        TxSequence tx;
        tx.begin(flash);
        tx.takeReservation(flash);
        for (int i = 0; i < 300; i++) {
            uint32_t seq = ++tx;
            TEST_ASSERT_TRUE(station.checkAndUpdate(1, seq));
            TEST_ASSERT_GREATER_THAN_UINT32(last, seq);
            last = seq;
            tx.takeReservation(flash);
        } // power lost here: nothing else is saved
    }
}

// The flash write is asynchronous, so the next block is requested well before the current one runs out.
static void test_reservation_is_renewed_ahead_and_not_on_every_send()
{
    TxSequence tx;
    uint32_t limit = 0;
    tx.begin(0);
    TEST_ASSERT_TRUE(tx.takeReservation(limit));
    TEST_ASSERT_FALSE(tx.takeReservation(limit));
    int writes = 0;
    for (uint32_t i = 0; i < 10 * TxSequence::BLOCK; i++) {
        uint32_t before = limit;
        uint32_t seq = ++tx;
        if (tx.takeReservation(limit)) {
            writes++;
            TEST_ASSERT_GREATER_OR_EQUAL_UINT32(TxSequence::BLOCK / 4, before - seq);
        }
    }
    TEST_ASSERT_LESS_OR_EQUAL_INT(20, writes);
}

// First boot with this firmware: stations still remember numbers from the old counter, which began at 0.
static void test_without_a_saved_value_starts_above_old_counters()
{
    TxSequence tx;
    tx.begin(0);
    TEST_ASSERT_GREATER_THAN_UINT32(500000, ++tx);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_station_accepts_the_first_command_after_a_gateway_reboot);
    RUN_TEST(test_reservation_is_renewed_ahead_and_not_on_every_send);
    RUN_TEST(test_without_a_saved_value_starts_above_old_counters);
    exit(UNITY_END());
}
void loop() {}
