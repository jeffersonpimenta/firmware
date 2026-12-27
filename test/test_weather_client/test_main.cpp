// Open-Meteo client. The parser wrote a terminator one byte past a 512-byte stack buffer when the "current"
// object was long (a forged or grown reply), and a failed poll was not retried until the next scheduled hour,
// so rain suppression silently stayed off. Run under ASan these cases catch the overflow; the poll cases pin
// the retry schedule.
#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/WeatherParse.h"
#include "modules/irrigation/WeatherPollSchedule.h"
#include <string>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static std::string reply(const std::string &extraInCurrent = "")
{
    return "{\"current\":{" + extraInCurrent +
           "\"time\":\"2025-08-07T01:00\",\"temperature_2m\":21.5,\"relative_humidity_2m\":60},"
           "\"hourly\":{\"time\":[\"2025-08-07T00:00\",\"2025-08-07T01:00\",\"2025-08-07T02:00\"],"
           "\"precipitation\":[1.0,0.5,2.25],\"precipitation_probability\":[10,20,80],"
           "\"soil_moisture_0_to_1cm\":[0.1,0.2,0.3]},"
           "\"daily\":{\"time\":[\"2025-08-07\"],\"temperature_2m_max\":[30.0],\"temperature_2m_min\":[12.0],"
           "\"wind_gusts_10m_max\":[15.0],\"et0_fao_evapotranspiration\":[4.0]}}";
}

static void test_parses_decision_and_display_fields()
{
    WeatherCache c;
    TEST_ASSERT_TRUE(parseWeather(reply().c_str(), c));
    TEST_ASSERT_EQUAL_UINT16(225, c.chuvaPrevista12hCenti);
    TEST_ASSERT_EQUAL_UINT8(80, c.probChuvaPct);
    TEST_ASSERT_EQUAL_UINT16(150, c.chuvaAcum24hCenti);
    TEST_ASSERT_EQUAL_INT16(2150, c.tempAtualCenti);
    TEST_ASSERT_EQUAL_INT16(1200, c.tempMinCenti);
}

static void test_oversized_current_block_does_not_overflow()
{
    WeatherCache c;
    std::string pad = "\"x\":\"" + std::string(700, 'a') + "\",";
    TEST_ASSERT_FALSE(parseWeather(reply(pad).c_str(), c)); // required fields fall outside the window
}

static void test_truncated_reply_rejected()
{
    WeatherCache c;
    std::string s = reply();
    TEST_ASSERT_FALSE(parseWeather(s.substr(0, s.size() / 2).c_str(), c));
    TEST_ASSERT_FALSE(parseWeather("", c));
}

static constexpr uint32_t DAY = 20000u * 86400u;

static void test_polls_once_after_boot_then_at_configured_hours()
{
    WeatherPollSchedule s;
    TEST_ASSERT_TRUE(s.due(DAY + 9 * 3600, 1000, 4, 16));
    s.onResult(true, 2000);
    TEST_ASSERT_FALSE(s.due(DAY + 10 * 3600, 3000, 4, 16));
    TEST_ASSERT_TRUE(s.due(DAY + 16 * 3600, 4000, 4, 16));
    s.onResult(true, 5000);
    TEST_ASSERT_FALSE(s.due(DAY + 16 * 3600 + 60, 6000, 4, 16));
}

static void test_failure_is_retried_with_growing_wait()
{
    WeatherPollSchedule s;
    uint32_t t = 1000;
    TEST_ASSERT_TRUE(s.due(DAY + 9 * 3600, t, 4, 16));
    s.onResult(false, t);
    TEST_ASSERT_FALSE(s.due(DAY + 9 * 3600, t + WeatherPollSchedule::RETRY_MIN_MS - 1, 4, 16));
    t += WeatherPollSchedule::RETRY_MIN_MS;
    TEST_ASSERT_TRUE(s.due(DAY + 9 * 3600, t, 4, 16));
    s.onResult(false, t);
    TEST_ASSERT_FALSE(s.due(DAY + 9 * 3600, t + WeatherPollSchedule::RETRY_MIN_MS, 4, 16));
    TEST_ASSERT_TRUE(s.due(DAY + 9 * 3600, t + 2 * WeatherPollSchedule::RETRY_MIN_MS, 4, 16));
}

static void test_retry_wait_is_capped()
{
    WeatherPollSchedule s;
    for (int i = 0; i < 40; i++)
        s.onResult(false, 0);
    TEST_ASSERT_TRUE(s.due(DAY + 9 * 3600, WeatherPollSchedule::RETRY_MAX_MS, 4, 16));
}

// Open-Meteo stamps "current" every 15 min and "hourly" every hour. Matching the full text only worked at hh:00; at
// any other time the last hour was used, the 12 h rain sum came out 0 and nothing was ever suppressed.
static void test_current_time_between_hours_uses_its_hour()
{
    std::string s = reply();
    const std::string at = "\"time\":\"2025-08-07T01:00\",\"temp";
    s.replace(s.find(at), at.size(), "\"time\":\"2025-08-07T01:45\",\"temp");
    WeatherCache c;
    TEST_ASSERT_TRUE(parseWeather(s.c_str(), c));
    TEST_ASSERT_EQUAL_UINT16(225, c.chuvaPrevista12hCenti);
    TEST_ASSERT_EQUAL_UINT16(150, c.chuvaAcum24hCenti);
}

// Enabling the feature or moving the farm must not wait for the next scheduled hour nor for a retry delay.
static void test_request_polls_now()
{
    WeatherPollSchedule s;
    s.due(DAY + 9 * 3600, 1000, 4, 16);
    s.onResult(true, 2000);
    TEST_ASSERT_FALSE(s.due(DAY + 9 * 3600, 3000, 4, 16));
    s.request();
    TEST_ASSERT_TRUE(s.due(DAY + 9 * 3600, 3000, 4, 16));
    s.onResult(false, 4000);
    TEST_ASSERT_FALSE(s.due(DAY + 9 * 3600, 5000, 4, 16));
    s.request();
    TEST_ASSERT_TRUE(s.due(DAY + 9 * 3600, 5000, 4, 16));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_parses_decision_and_display_fields);
    RUN_TEST(test_oversized_current_block_does_not_overflow);
    RUN_TEST(test_truncated_reply_rejected);
    RUN_TEST(test_polls_once_after_boot_then_at_configured_hours);
    RUN_TEST(test_failure_is_retried_with_growing_wait);
    RUN_TEST(test_retry_wait_is_capped);
    RUN_TEST(test_current_time_between_hours_uses_its_hour);
    RUN_TEST(test_request_polls_now);
    exit(UNITY_END());
}
void loop() {}
