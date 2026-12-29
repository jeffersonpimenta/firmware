#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/IrrigationWebApi.h"
#include "modules/irrigation/ZoneUsage.h"
#include <initializer_list>
#include <string.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static constexpr uint32_t DAY = 86400, NOON = 20000 * DAY + 43200;

struct Bench {
    ZoneTable zones;
    ZoneUsage use;
    ZoneLive live[ZoneTable::MAX];
    uint32_t ms = 5000, secs = NOON;
    Bench()
    {
        for (uint8_t id : {1, 2}) {
            Zone z;
            z.id = id;
            z.index = id - 1;
            TEST_ASSERT_TRUE(zones.upsert(z));
        }
        run(1);
    }
    void run(uint32_t s, uint32_t step = 1000)
    {
        for (uint32_t t = 0; t < s * 1000; t += step) {
            ms += step;
            if (secs)
                secs = NOON + (ms - 5000) / 1000;
            use.tick(zones, live, ms, secs);
        }
    }
};

static void test_counts_open_time_and_starts()
{
    Bench b;
    b.live[0].open = true;
    b.run(1); // the opening is seen here
    b.run(600);
    b.live[0].open = false;
    b.run(100);
    const ZoneUse *u = b.use.byId(1);
    TEST_ASSERT_NOT_NULL(u);
    TEST_ASSERT_UINT32_WITHIN(1, 601, u->totalS);
    TEST_ASSERT_EQUAL_UINT32(u->totalS, u->partS);
    TEST_ASSERT_EQUAL_UINT32(u->totalS, u->days[0]);
    TEST_ASSERT_EQUAL_UINT32(1, u->starts);
    TEST_ASSERT_NULL(b.use.byId(2)); // never opened
}

// The loop does not run at exact seconds, and hours of small errors would add up.
static void test_fractions_are_not_lost()
{
    Bench b;
    b.live[0].open = true;
    b.run(1);
    const uint32_t from = b.use.byId(1)->totalS;
    b.run(3600, 1300);
    TEST_ASSERT_UINT32_WITHIN(2, 3600, b.use.byId(1)->totalS - from);
}

static void test_days_roll_at_local_midnight()
{
    Bench b;
    b.live[0].open = true;
    b.run(DAY, 60000); // noon to noon; the edges fall within a step of 1 min
    const ZoneUse *u = b.use.byId(1);
    TEST_ASSERT_UINT32_WITHIN(121, DAY / 2, u->days[0]);
    TEST_ASSERT_UINT32_WITHIN(121, DAY / 2, u->days[1]);
    b.live[0].open = false;
    b.run(60, 60000);
    b.use.tick(b.zones, b.live, b.ms + 1000, NOON + 7 * DAY);
    TEST_ASSERT_EQUAL_UINT32(0, u->days[0]);
    TEST_ASSERT_UINT32_WITHIN(121, DAY / 2, u->days[6]);
    b.use.tick(b.zones, b.live, b.ms + 2000, NOON + 30 * DAY);
    for (uint32_t d : u->days)
        TEST_ASSERT_EQUAL_UINT32(0, d);
    TEST_ASSERT_UINT32_WITHIN(121, DAY, u->totalS);
}

static void test_without_a_clock_only_totals_count()
{
    Bench b;
    b.secs = 0;
    b.live[0].open = true;
    b.run(100);
    TEST_ASSERT_UINT32_WITHIN(1, 99, b.use.byId(1)->totalS);
    TEST_ASSERT_EQUAL_UINT32(0, b.use.byId(1)->days[0]);
}

static void test_reset_clears_only_the_partial()
{
    Bench b;
    b.live[0].open = true;
    b.run(300);
    const uint32_t total = b.use.byId(1)->totalS;
    TEST_ASSERT_TRUE(b.use.reset(1, 777));
    TEST_ASSERT_FALSE(b.use.reset(2, 777));
    TEST_ASSERT_FALSE(b.use.reset(0, 777));
    const ZoneUse *u = b.use.byId(1);
    TEST_ASSERT_EQUAL_UINT32(0, u->partS);
    TEST_ASSERT_EQUAL_UINT32(0, u->partStarts);
    TEST_ASSERT_EQUAL_UINT32(777, u->sinceSecs);
    TEST_ASSERT_EQUAL_UINT32(total, u->totalS);
    TEST_ASSERT_EQUAL_UINT32(1, u->starts);
}

static void test_survives_a_reboot_and_refuses_a_damaged_file()
{
    Bench b;
    b.live[1].open = true;
    b.run(500);
    uint8_t buf[ZoneUsage::SERIALIZED_MAX];
    const size_t n = b.use.serialize(buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    const uint32_t total = b.use.byId(2)->totalS;
    ZoneUsage again;
    TEST_ASSERT_TRUE(again.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT32(total, again.byId(2)->totalS);
    again.tick(b.zones, b.live, 100, b.secs); // still open after the reboot: the same start
    again.tick(b.zones, b.live, 10100, b.secs + 10);
    TEST_ASSERT_EQUAL_UINT32(1, again.byId(2)->starts);
    TEST_ASSERT_EQUAL_UINT32(total + 10, again.byId(2)->totalS);
    buf[12] ^= 1;
    TEST_ASSERT_FALSE(again.deserialize(buf, n));
    TEST_ASSERT_NULL(again.byId(2));
    TEST_ASSERT_FALSE(again.deserialize(buf, 0));
}

static void test_saves_are_rare()
{
    Bench b;
    uint32_t saves = 0;
    const auto run = [&](uint32_t s) {
        for (uint32_t i = 0; i < s; i++) {
            b.run(1);
            if (b.use.saveDue(b.ms)) {
                b.use.saved(b.ms);
                saves++;
            }
        }
    };
    run(7200);
    TEST_ASSERT_EQUAL_UINT32(0, saves); // idle: nothing to write
    b.live[0].open = true;
    run(3600);
    TEST_ASSERT_UINT32_WITHIN(1, 4, saves);
    saves = 0;
    for (int i = 0; i < 60; i++) { // a float that bounces: 10 min
        b.live[0].open = !b.live[0].open;
        run(10);
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(11, saves);
}

static void test_deleted_zone_leaves_nothing_for_the_next()
{
    Bench b;
    b.live[0].open = b.live[1].open = true;
    b.run(50);
    b.zones.removeById(1);
    b.use.keepOnly(b.zones);
    TEST_ASSERT_NULL(b.use.byId(1));
    TEST_ASSERT_NOT_NULL(b.use.byId(2));
    b.use.forget(2);
    TEST_ASSERT_NULL(b.use.byId(2));
}

static void test_json_lists_every_zone()
{
    Bench b;
    b.live[0].open = true;
    b.run(100);
    char out[1024];
    TEST_ASSERT_GREATER_THAN(0, IrrigationWeb::buildUsage(b.zones, b.use, out, sizeof(out)));
    TEST_ASSERT_NOT_NULL(strstr(out, "\"id\":1,\"totalS\":99,\"partidas\":1,\"parcialS\":99,\"parcialPartidas\":1,\"desde\":0,"
                                     "\"dias\":[99,0,0,0,0,0,0]"));
    TEST_ASSERT_NOT_NULL(strstr(out, "\"id\":2,\"totalS\":0,"));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_counts_open_time_and_starts);
    RUN_TEST(test_fractions_are_not_lost);
    RUN_TEST(test_days_roll_at_local_midnight);
    RUN_TEST(test_without_a_clock_only_totals_count);
    RUN_TEST(test_reset_clears_only_the_partial);
    RUN_TEST(test_survives_a_reboot_and_refuses_a_damaged_file);
    RUN_TEST(test_saves_are_rare);
    RUN_TEST(test_deleted_zone_leaves_nothing_for_the_next);
    RUN_TEST(test_json_lists_every_zone);
    exit(UNITY_END());
}

void loop() {}
