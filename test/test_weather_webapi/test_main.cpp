#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/IrrigationWebApi.h"
#include "modules/irrigation/WeatherEngine.h"
#include <string.h>
#include <unity.h>

using namespace IrrigationWeb;

void setUp(void) {}
void tearDown(void) {}

static void test_build_status_has_fields()
{
    WeatherConfig cfg;
    cfg.enabled = 1;
    cfg.latE7 = -235000000;
    cfg.lonE7 = -466000000;
    WeatherCache cache;
    cache.valid = true;
    cache.fetchEpoch = 1000;
    cache.chuvaPrevista12hCenti = 850;
    cache.probChuvaPct = 62;
    WeatherRuleTable rules;
    WeatherRule r;
    r.id = 1;
    r.enabled = 1;
    r.limiarMmCenti = 500;
    r.limiarPct = 60;
    r.grupoIds[0] = 1;
    strncpy(r.nome, "Chuva forte", 31);
    rules.upsert(r);
    WeatherStatusCtx ctx;
    ctx.cfg = &cfg;
    ctx.cache = &cache;
    ctx.rules = &rules;
    ctx.nowEpoch = 1000 + 3600;
    ctx.staUp = true;
    ctx.location = "Casa";
    char buf[2048];
    size_t n = buildWeatherStatus(ctx, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"enabled\":true"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"probChuva\":62"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"triggered\":true")); // 8.5 > 5 e 62 > 60
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"nome\":\"Chuva forte\""));
}

static void test_parse_rule_ok()
{
    const char *body = "{\"nome\":\"Horta\",\"limiarMm\":3,\"limiarPct\":50,"
                       "\"zonaIds\":[1,2],\"grupoIds\":[],\"enabled\":true,"
                       "\"mensagem\":\"dispensa horta\"}";
    WeatherRuleParse p = parseWeatherRule(body, strlen(body));
    TEST_ASSERT_TRUE(p.ok);
    TEST_ASSERT_EQUAL(300, p.rule.limiarMmCenti); // 3.0mm → 300 centi
    TEST_ASSERT_EQUAL(50, p.rule.limiarPct);
    TEST_ASSERT_EQUAL(1, p.rule.zonaIds[0]);
    TEST_ASSERT_EQUAL(2, p.rule.zonaIds[1]);
    TEST_ASSERT_EQUAL_STRING("Horta", p.rule.nome);
}

static void test_parse_rule_requires_target()
{
    const char *body = "{\"nome\":\"X\",\"limiarMm\":3,\"limiarPct\":50,"
                       "\"zonaIds\":[],\"grupoIds\":[]}";
    WeatherRuleParse p = parseWeatherRule(body, strlen(body));
    TEST_ASSERT_FALSE(p.ok);
}

static void test_parse_rule_requires_name()
{
    const char *body = "{\"nome\":\"\",\"limiarMm\":3,\"limiarPct\":50,\"zonaIds\":[1]}";
    WeatherRuleParse p = parseWeatherRule(body, strlen(body));
    TEST_ASSERT_FALSE(p.ok);
}

static void test_parse_config_ok()
{
    const char *body = "{\"enabled\":true,\"lat\":-23.5,\"lon\":-46.6}";
    WeatherConfigParse p = parseWeatherConfig(body, strlen(body));
    TEST_ASSERT_TRUE(p.ok);
    TEST_ASSERT_EQUAL(1, p.enabled);
    TEST_ASSERT_EQUAL_INT32(-235000000, p.latE7);
    TEST_ASSERT_EQUAL_INT32(-466000000, p.lonE7);
}

static WeatherConfigParse parseCfg(const char *body)
{
    return parseWeatherConfig(body, strlen(body));
}

static void test_parse_config_requires_location_when_enabled()
{
    WeatherConfigParse p = parseCfg("{\"enabled\":true,\"lat\":0,\"lon\":0}");
    TEST_ASSERT_FALSE(p.ok);
    TEST_ASSERT_EQUAL_STRING("informe a localização", p.err);
    TEST_ASSERT_TRUE(parseCfg("{\"enabled\":false,\"lat\":0,\"lon\":0}").ok);
    TEST_ASSERT_TRUE(parseCfg("{\"enabled\":true,\"lat\":0,\"lon\":-46.6}").ok); // on the equator
    TEST_ASSERT_EQUAL_STRING("enabled ausente", parseCfg("{\"lat\":1,\"lon\":1}").err);
    TEST_ASSERT_EQUAL_STRING("lat/lon ausentes", parseCfg("{\"enabled\":true,\"lat\":1}").err);
}

static void test_parse_config_out_of_range_does_not_wrap()
{
    // 430 * 1e7 wraps an int32 to a latitude that looks valid
    TEST_ASSERT_EQUAL_STRING("lat fora de -90..90", parseCfg("{\"enabled\":true,\"lat\":430,\"lon\":1}").err);
    TEST_ASSERT_EQUAL_STRING("lat fora de -90..90", parseCfg("{\"enabled\":true,\"lat\":-90.1,\"lon\":1}").err);
    TEST_ASSERT_EQUAL_STRING("lon fora de -180..180", parseCfg("{\"enabled\":true,\"lat\":1,\"lon\":180.5}").err);
}

// Between -1 and 0 degrees the integer part is 0 and the sign was lost on the way out.
static void test_negative_fraction_survives_the_round_trip()
{
    WeatherConfigParse p = parseCfg("{\"enabled\":true,\"lat\":-0.5,\"lon\":-0.0000001}");
    TEST_ASSERT_TRUE(p.ok);
    TEST_ASSERT_EQUAL_INT32(-5000000, p.latE7);
    TEST_ASSERT_EQUAL_INT32(-1, p.lonE7);
    WeatherConfig cfg;
    cfg.latE7 = p.latE7;
    cfg.lonE7 = p.lonE7;
    WeatherCache cache;
    WeatherRuleTable rules;
    WeatherStatusCtx ctx;
    ctx.cfg = &cfg;
    ctx.cache = &cache;
    ctx.rules = &rules;
    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, buildWeatherStatus(ctx, buf, sizeof(buf)));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"lat\":-0.5000000,\"lon\":-0.0000001,"));
    cfg.latE7 = 5000000;
    cfg.lonE7 = -1800000000;
    TEST_ASSERT_GREATER_THAN(0, buildWeatherStatus(ctx, buf, sizeof(buf)));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"lat\":0.5000000,\"lon\":-180.0000000,"));
}

// From the two panel forms to the verdict used by the scheduler, for a zone rule and a group rule.
static void test_rule_from_panel_suppresses_with_fresh_cache()
{
    const char *body =
        "{\"nome\":\"Previsão de chuva forte à tarde\",\"limiarMm\":5,\"limiarPct\":60,\"zonaIds\":[3],\"grupoIds\":[2]}";
    WeatherRuleParse p = parseWeatherRule(body, strlen(body));
    TEST_ASSERT_TRUE(p.ok);
    TEST_ASSERT_EQUAL_STRING("Previsão de chuva forte à tar", p.rule.nome);
    p.rule.id = 1;
    WeatherRuleTable rules;
    TEST_ASSERT_TRUE(rules.upsert(p.rule));
    WeatherCache cache;
    cache.valid = true;
    cache.fetchEpoch = 1000000;
    cache.chuvaPrevista12hCenti = 850;
    cache.probChuvaPct = 80;
    TEST_ASSERT_TRUE(WeatherEngine::zoneVerdict(3, cache, rules, 1000060, 24).suppress);
    TEST_ASSERT_TRUE(WeatherEngine::groupVerdict(2, cache, rules, 1000060, 24).suppress);
    TEST_ASSERT_FALSE(WeatherEngine::zoneVerdict(4, cache, rules, 1000060, 24).suppress);
    TEST_ASSERT_FALSE(WeatherEngine::zoneVerdict(3, WeatherCache{}, rules, 1000060, 24).suppress); // cache of the old place
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_build_status_has_fields);
    RUN_TEST(test_parse_rule_ok);
    RUN_TEST(test_parse_rule_requires_target);
    RUN_TEST(test_parse_rule_requires_name);
    RUN_TEST(test_parse_config_ok);
    RUN_TEST(test_parse_config_requires_location_when_enabled);
    RUN_TEST(test_parse_config_out_of_range_does_not_wrap);
    RUN_TEST(test_negative_fraction_survives_the_round_trip);
    RUN_TEST(test_rule_from_panel_suppresses_with_fresh_cache);
    exit(UNITY_END());
}
void loop() {}
