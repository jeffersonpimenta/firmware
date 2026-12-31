// Remote access rules of the irrigation gateway, everything that needs neither network nor hardware:
//   MqttPolicy::parse(), clientOfTopic(), allowed(), Gate and writeHead()  - src/modules/irrigation/MqttPolicy.cpp
//   BufferExchange                                                        - src/modules/irrigation/ApiExchange.h
//   MqttSummary and MqttSummarySchedule                                   - src/modules/irrigation/MqttSummary.cpp
//   MqttConfig                                                            - src/modules/irrigation/MqttConfig.cpp
//
// Why it is required: a request that arrives over MQTT ends in the same handlers as the local panel and moves water.
// The broker only proves who sent it. Whether it is well formed, recent, from this connection, not a repeat and on the
// list of what may be done from afar is decided here and nowhere else.
//
// Regressions guarded: a repeated, late, old-session or malformed message opening a valve; a route that can cut a station
// off or leak the radio key (export, stations/delete, pairing approval, node/*) answering from the internet; a refusal
// code out of order, which sends the app down the wrong recovery; a summary too big to publish or published on every
// tick; the stored password handed to a server typed by somebody else on the local network; a connection id that another
// farm could guess from the radio and use to keep the gateway disconnected.
#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/ApiExchange.h"
#include "modules/irrigation/IrrigationWebApi.h"
#include "modules/irrigation/MqttConfig.h"
#include "modules/irrigation/MqttPolicy.h"
#include "modules/irrigation/MqttSummary.h"
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unity.h>

using namespace MqttPolicy;

void setUp(void) {}
void tearDown(void) {}

static const char *const CID = "0123456789abcdef";
static const char *const SESSION = "9f3a01c7";
static constexpr uint32_t NOW = 1798540000;

// Parses from a heap block of the exact size, so that a sanitizer build sees any read past the end. The request points
// into the block, which therefore lives until the next call.
static bool parseText(const std::string &json, Request &out)
{
    static char *block = nullptr;
    free(block);
    block = (char *)malloc(json.size() ? json.size() : 1);
    memcpy(block, json.data(), json.size());
    return parse(block, json.size(), out);
}
static bool parses(const std::string &json)
{
    Request r;
    return parseText(json, r);
}
static std::string message(const char *method, const char *route, const char *body = nullptr)
{
    std::string s = std::string("{\"v\":1,\"id\":\"6b1f03aa\",\"s\":\"9f3a01c7\",\"t\":1798540000,\"m\":\"") + method +
                    "\",\"r\":\"/" + route + "\"";
    if (body)
        s += std::string(",\"b\":") + body;
    return s + "}";
}
static Request request(const char *method, const char *route, const char *body = nullptr)
{
    Request r;
    TEST_ASSERT_TRUE_MESSAGE(parseText(message(method, route, body), r), route);
    return r;
}
static Request numbered(const char *method, unsigned id)
{
    Request r = request(method, "zones", method[0] == 'P' ? "{}" : nullptr);
    snprintf(r.id, sizeof(r.id), "%08x", id);
    return r;
}

// A strict JSON reader of the suite's own: the documents checked here must not be judged by the code under test.
struct JsonCheck {
    const char *p;
    bool lit(const char *w)
    {
        const size_t n = strlen(w);
        if (strncmp(p, w, n) != 0)
            return false;
        p += n;
        return true;
    }
    bool str()
    {
        if (*p++ != '"')
            return false;
        for (; *p && *p != '"'; p++)
            if ((unsigned char)*p < 0x20 || (*p == '\\' && !strchr("\"\\/bfnrtu", *++p)))
                return false;
        return *p++ == '"';
    }
    bool value()
    {
        if (*p == '"')
            return str();
        if (*p == '{' || *p == '[') {
            const bool object = *p++ == '{';
            const char *close = object ? "}" : "]";
            if (lit(close))
                return true;
            do {
                if (object && (!str() || !lit(":")))
                    return false;
                if (!value())
                    return false;
            } while (lit(","));
            return lit(close);
        }
        if (lit("true") || lit("false") || lit("null"))
            return true;
        const char *s = p;
        while (*p == '-' || (*p >= '0' && *p <= '9'))
            p++;
        return p > s;
    }
};
static bool validJson(const char *s)
{
    JsonCheck c{s};
    return c.value() && !*c.p;
}

// --- parse ---

static void test_parse_example_of_the_specification()
{
    Request r;
    TEST_ASSERT_TRUE(
        parseText("{\"v\":1,\"id\":\"6b1f03aa\",\"s\":\"9f3a01c7\",\"t\":1798540000,\"m\":\"POST\",\"r\":\"/command\","
                  "\"b\":{\"kind\":\"open\",\"zoneId\":3,\"durationS\":1200}}",
                  r));
    TEST_ASSERT_EQUAL(1, r.version);
    TEST_ASSERT_EQUAL_STRING("6b1f03aa", r.id);
    TEST_ASSERT_EQUAL_STRING("9f3a01c7", r.session);
    TEST_ASSERT_TRUE(r.post);
    TEST_ASSERT_TRUE(r.hasTime);
    TEST_ASSERT_EQUAL_UINT32(1798540000, r.t);
    TEST_ASSERT_EQUAL_STRING("command", r.route);
    TEST_ASSERT_EQUAL_STRING("", r.query);
    TEST_ASSERT_EQUAL_STRING("{\"kind\":\"open\",\"zoneId\":3,\"durationS\":1200}", std::string(r.body, r.bodyLen).c_str());
}

static void test_parse_any_order_and_spaces()
{
    Request r;
    TEST_ASSERT_TRUE(parseText(" {\n\"b\" : { \"a\" : [ 1 , { } , [ ] ] } ,\t\"r\":\"/audit?fmt=json&n=250\",\"m\":\"GET\",\r\n"
                               "\"id\":\"00000001\",\"v\": 1 , \"extra\":[null,true,-1.5e+3]} \n",
                               r));
    TEST_ASSERT_FALSE(r.post);
    TEST_ASSERT_FALSE(r.hasTime);
    TEST_ASSERT_EQUAL_STRING("", r.session);
    TEST_ASSERT_EQUAL_STRING("audit", r.route);
    TEST_ASSERT_EQUAL_STRING("fmt=json&n=250", r.query);
    TEST_ASSERT_EQUAL_STRING("{ \"a\" : [ 1 , { } , [ ] ] }", std::string(r.body, r.bodyLen).c_str());
}

static void test_parse_every_truncation_is_refused()
{
    const std::string full = message("POST", "command", "{\"kind\":\"open\",\"x\":[1.5,\"a\\\"\\u00e9\",null]}");
    TEST_ASSERT_TRUE(parses(full));
    for (size_t n = 0; n < full.size(); n++)
        TEST_ASSERT_FALSE_MESSAGE(parses(full.substr(0, n)), full.substr(0, n).c_str());
}

static void test_parse_trash_after_the_end_is_refused()
{
    const std::string ok = message("GET", "zones");
    TEST_ASSERT_TRUE(parses(ok + " \r\n\t"));
    for (const char *tail : {"x", "{}", "}", ",", "\"", " 1", "//"})
        TEST_ASSERT_FALSE_MESSAGE(parses(ok + tail), tail);
    TEST_ASSERT_FALSE(parses("[" + ok + "]"));
}

static void test_parse_needs_version_id_method_and_route()
{
    TEST_ASSERT_TRUE(parses("{\"v\":1,\"id\":\"6b1f03aa\",\"m\":\"GET\",\"r\":\"/zones\"}"));
    TEST_ASSERT_FALSE(parses("{\"id\":\"6b1f03aa\",\"m\":\"GET\",\"r\":\"/zones\"}"));
    TEST_ASSERT_FALSE(parses("{\"v\":1,\"m\":\"GET\",\"r\":\"/zones\"}"));
    TEST_ASSERT_FALSE(parses("{\"v\":1,\"id\":\"6b1f03aa\",\"r\":\"/zones\"}"));
    TEST_ASSERT_FALSE(parses("{\"v\":1,\"id\":\"6b1f03aa\",\"m\":\"GET\"}"));
    TEST_ASSERT_FALSE(parses("{}"));
    // Only the top level counts: the same fields inside the body fill nothing.
    TEST_ASSERT_FALSE(parses("{\"b\":" + message("GET", "zones") + "}"));
}

static void test_parse_repeated_field_is_refused()
{
    const std::string base = message("POST", "command", "{}");
    for (const char *again : {"\"v\":1", "\"id\":\"6b1f03aa\"", "\"s\":\"9f3a01c7\"", "\"t\":1", "\"m\":\"POST\"",
                              "\"r\":\"/overview\"", "\"b\":{\"kind\":\"approve_pairing\"}"}) {
        TEST_ASSERT_FALSE_MESSAGE(parses(base.substr(0, base.size() - 1) + "," + again + "}"), again);
        TEST_ASSERT_FALSE_MESSAGE(parses(std::string("{") + again + "," + base.substr(1)), again);
    }
}

static void test_parse_wrong_field_values_are_refused()
{
    const auto with = [](const char *v, const char *id, const char *m, const char *r, const char *more) {
        return parses(std::string("{\"v\":") + v + ",\"id\":" + id + ",\"m\":" + m + ",\"r\":" + r + more + "}");
    };
    TEST_ASSERT_TRUE(with("1", "\"6b1f03aa\"", "\"GET\"", "\"/zones\"", ""));
    for (const char *v : {"\"1\"", "-1", "1.0", "true", "01", "99999999999"})
        TEST_ASSERT_FALSE_MESSAGE(with(v, "\"6b1f03aa\"", "\"GET\"", "\"/zones\"", ""), v);
    for (const char *id : {"\"6b1f03a\"", "\"6b1f03aaa\"", "\"6B1F03AA\"", "\"6b1f03ag\"", "\"\\u0061aa\"", "61103000", "\"\""})
        TEST_ASSERT_FALSE_MESSAGE(with("1", id, "\"GET\"", "\"/zones\"", ""), id);
    for (const char *m : {"\"get\"", "\"PUT\"", "\"DELETE\"", "\"\"", "\"POSTS\"", "null"})
        TEST_ASSERT_FALSE_MESSAGE(with("1", "\"6b1f03aa\"", m, "\"/zones\"", ""), m);
    for (const char *r : {"\"zones\"", "\"/\"", "\"\"", "\"/zo\\u006ees\"", "\"\\/zones\"", "7"})
        TEST_ASSERT_FALSE_MESSAGE(with("1", "\"6b1f03aa\"", "\"GET\"", r, ""), r);
    for (const char *more : {",\"s\":\"123456789\"", ",\"s\":1", ",\"t\":-5", ",\"t\":\"1798540000\"", ",\"t\":1.5",
                             ",\"t\":4294967296", ",\"t\":null", ",\"b\":[]", ",\"b\":\"x\"", ",\"b\":null", ",\"b\":1"})
        TEST_ASSERT_FALSE_MESSAGE(with("1", "\"6b1f03aa\"", "\"GET\"", "\"/zones\"", more), more);
    TEST_ASSERT_TRUE(with("1", "\"6b1f03aa\"", "\"GET\"", "\"/zones\"", ",\"t\":4294967295"));
}

static void test_parse_invalid_json_inside_the_body_is_refused()
{
    for (const char *b : {"{\"a\":}",       "{\"a\"}",          "{a:1}",           "{\"a\":1,}",          "{,}",
                          "{\"a\":[1,]}",   "{\"a\":[1 2]}",    "{\"a\":tru}",     "{\"a\":truex}",       "{\"a\":nullnull}",
                          "{\"a\":01}",     "{\"a\":-}",        "{\"a\":1.}",      "{\"a\":.5}",          "{\"a\":1e}",
                          "{\"a\":1-2}",    "{\"a\":+1}",       "{\"a\":\"\\x\"}", "{\"a\":\"\\u12g4\"}", "{\"a\":\"\\u12\"}",
                          "{\"a\":\"\n\"}", "{\"a\":\"\\\n\"}", "{\"a\":[1}]",     "{\"a\":'b'}",         "{\"a\":1;}"})
        TEST_ASSERT_FALSE_MESSAGE(parses(message("POST", "zones", b)), b);
    for (const char *b : {"{}", "{\"a\":0}", "{\"a\":-0.5E-7}", "{\"a\":\"\\\"\\\\\\/\\b\\f\\n\\r\\t\\u00Ff\"}", "{\"a\":\"}\"}",
                          "{\"\":{\"\":[[],{}]}}", "{\"a\":\"\xC3\xA9\"}"})
        TEST_ASSERT_TRUE_MESSAGE(parses(message("POST", "zones", b)), b);
}

static void test_parse_nul_anywhere_is_refused()
{
    const std::string ok = message("POST", "zones", "{\"name\":\"abc\"}");
    for (size_t i = 0; i <= ok.size(); i++) {
        std::string s = ok;
        s.insert(i, 1, '\0');
        TEST_ASSERT_FALSE(parses(s));
    }
}

// The scanner is recursive and runs on the loop's stack: depth is limited, whatever the message size allows.
static void test_parse_depth_is_limited()
{
    const auto nested = [](size_t n, const char *open, const char *middle, const char *close) {
        std::string s = "{\"a\":";
        for (size_t i = 0; i < n; i++)
            s += open;
        s += middle;
        for (size_t i = 0; i < n; i++)
            s += close;
        return parses(message("POST", "zones", (s + "}").c_str()));
    };
    TEST_ASSERT_TRUE(nested(11, "[", "", "]"));
    TEST_ASSERT_FALSE(nested(12, "[", "", "]"));
    TEST_ASSERT_FALSE(nested(2000, "[", "", "]"));
    TEST_ASSERT_FALSE(nested(700, "{\"a\":", "1", "}"));
    TEST_ASSERT_FALSE(parses(std::string(MESSAGE_MAX, '[')));
}

static void test_parse_size_limits_are_exact()
{
    const auto body = [](size_t n) { return "{\"a\":\"" + std::string(n - 8, 'x') + "\"}"; };
    Request r;
    TEST_ASSERT_TRUE(parseText(message("POST", "zones", body(BODY_MAX).c_str()), r));
    TEST_ASSERT_EQUAL(BODY_MAX, r.bodyLen);
    TEST_ASSERT_FALSE(parses(message("POST", "zones", body(BODY_MAX + 1).c_str())));

    const std::string ok = message("GET", "zones");
    TEST_ASSERT_TRUE(parses(ok + std::string(MESSAGE_MAX - ok.size(), ' ')));
    TEST_ASSERT_FALSE(parses(ok + std::string(MESSAGE_MAX - ok.size() + 1, ' ')));

    const auto route = [](size_t n, size_t q) {
        return parses(message("GET", (std::string(n, 'r') + (q ? "?" + std::string(q, 'q') : "")).c_str()));
    };
    TEST_ASSERT_TRUE(route(63, 0));
    TEST_ASSERT_FALSE(route(64, 0));
    TEST_ASSERT_TRUE(route(63, 47));
    TEST_ASSERT_FALSE(route(5, 48));
    TEST_ASSERT_FALSE(route(3000, 0));
}

// --- clientOfTopic ---

static void test_topic_gives_the_client()
{
    char cid[17];
    const auto ok = [&cid](const std::string &t, const char *user = "sitio_1") {
        memset(cid, 'z', sizeof(cid));
        return clientOfTopic(t.data(), t.size(), user, cid);
    };
    TEST_ASSERT_TRUE(ok("fazenda/sitio_1/app/0123456789abcdef/pedido"));
    TEST_ASSERT_EQUAL_STRING(CID, cid);
    const std::string longest(32, 'u');
    TEST_ASSERT_TRUE(ok("fazenda/" + longest + "/app/0123456789abcdef/pedido", longest.c_str()));

    TEST_ASSERT_FALSE(ok(""));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_2/app/0123456789abcdef/pedido"));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_1/app/0123456789abcde/pedido"));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_1/app/0123456789abcdef0/pedido"));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_1/app/0123456789ABCDEF/pedido"));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_1/app/01234567/9abcdef/pedido"));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_1/app/0123456789abcdef/pedidos"));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_1/app/0123456789abcdef/outros"));
    TEST_ASSERT_FALSE(ok("fazenda/sitio_1/gw/0123456789abcdef/pedido"));
    TEST_ASSERT_FALSE(ok("Fazenda/sitio_1/app/0123456789abcdef/pedido"));
    const std::string tooLong(60, 'u');
    TEST_ASSERT_FALSE(ok("fazenda/" + tooLong + "/app/0123456789abcdef/pedido", tooLong.c_str()));
}

// --- allowed ---

struct RouteRule {
    const char *route;
    bool get, post; // may be used from afar
};
// Every route of ROUTES[] in IrrigationWebEndpoints.cpp, with what section 7 of the specification says of it.
static const RouteRule RULES[] = {{"overview", true, false},
                                  {"alerts", true, false},
                                  {"stations", true, false},
                                  {"stations/config", false, false},
                                  {"stations/delete", false, false},
                                  {"stations/pulse", false, true},
                                  {"zones", true, true},
                                  {"zones/delete", false, true},
                                  {"programs", true, true},
                                  {"programs/toggle", false, true},
                                  {"programs/delete", false, true},
                                  {"command", false, true},
                                  {"interlocks", true, true},
                                  {"interlocks/delete", false, true},
                                  {"sensors", true, false},
                                  {"sensors/name", false, true},
                                  {"audit", true, false},
                                  {"maint", false, false},
                                  {"system/ble-window", false, false},
                                  {"groups", true, true},
                                  {"groups/status", true, false},
                                  {"groups/delete", false, true},
                                  {"groups/command", false, true},
                                  {"levels", true, true},
                                  {"levels/delete", false, true},
                                  {"remote", true, true},
                                  {"remote/delete", false, true},
                                  {"remote/command", false, true},
                                  {"import", false, false},
                                  {"export", false, false},
                                  {"survey", true, false},
                                  {"survey/clear", false, false},
                                  {"time", true, false},
                                  {"time/sync", false, false},
                                  {"timezone", false, true},
                                  {"weather", true, false},
                                  {"weather/config", false, true},
                                  {"weather/rule", false, true},
                                  {"weather/rule/delete", false, true},
                                  {"weather/refresh", false, true},
                                  {"acionamento", true, false},
                                  {"acionamento/entrada", false, true},
                                  {"acionamento/entrada/delete", false, true},
                                  {"mqtt", false, false}};

static void test_allowed_every_route_both_methods()
{
    for (const RouteRule &r : RULES) {
        TEST_ASSERT_EQUAL_MESSAGE(r.get, allowed(request("GET", r.route)), r.route);
        TEST_ASSERT_EQUAL_MESSAGE(r.post, allowed(request("POST", r.route, "{}")), r.route);
        TEST_ASSERT_EQUAL_MESSAGE(r.post, allowed(request("POST", r.route)), r.route); // no body at all
        TEST_ASSERT_EQUAL_MESSAGE(r.get, allowed(request("GET", (std::string(r.route) + "?x=1").c_str())), r.route);
    }
}

static void test_allowed_unknown_and_disguised_routes_are_blocked()
{
    for (const char *route : {"new",
                              "zones/",
                              "/zones",
                              "Zones",
                              "ZONES",
                              "zones ",
                              " zones",
                              "zone",
                              "zoness",
                              "../export",
                              "zones/../export",
                              "export?zones",
                              "zones%2Fdelete",
                              "node/wifi",
                              "node/reset",
                              "node/update",
                              "node/role",
                              "../node/reset",
                              "api/gateway/zones",
                              "?zones"}) {
        TEST_ASSERT_FALSE_MESSAGE(allowed(request("GET", route)), route);
        TEST_ASSERT_FALSE_MESSAGE(allowed(request("POST", route, "{}")), route);
    }
}

// What hCommand() would run: the body copied by readBody() into its 512 bytes, then parseCommand().
static IrrigationWeb::CmdKind handlerWouldRun(const Request &r)
{
    char out[8], body[512];
    BufferExchange x(r.body, r.bodyLen, r.query, out, sizeof(out));
    const size_t n = x.readBody(body, sizeof(body));
    IrrigationWeb::WebCommand c;
    return IrrigationWeb::parseCommand(body, n, c).ok ? c.kind : IrrigationWeb::CmdKind::NONE;
}

// The handler reads the first "kind" it finds, at any depth. A policy that read it differently would let one through.
static void test_allowed_never_disagrees_with_the_command_handler()
{
    static const struct {
        const char *body;
        bool approves;
    } CASES[] = {
        {"{\"kind\":\"approve_pairing\"}", true},
        {"{ \"kind\" \t: \t\"approve_pairing\" }", true},
        {"{\"zoneId\":1,\"kind\":\"approve_pairing\",\"node\":5}", true},
        {"{\"kind\":\"approve_pairing\",\"kind\":\"open\",\"zoneId\":1,\"durationS\":5}", true},
        {"{\"kind\":\"open\",\"kind\":\"approve_pairing\",\"zoneId\":1,\"durationS\":5}", false},
        {"{\"x\":{\"kind\":\"approve_pairing\"},\"kind\":\"close_all\"}", true},
        {"{\"x\":[{\"kind\":\"approve_pairing\"}],\"kind\":\"ack\"}", true},
        {"{\"x\":{\"kind\":\"ack\"},\"kind\":\"approve_pairing\"}", false},
        {"{\"x\":\"kind\",\"kind\":\"approve_pairing\"}", true},
        {"{\"kind\":\"approve\\_pairing\"}", true}, // the reader drops the bar; parse() refuses the escape first
        {"{\"kind\":\"approve_pairin\\g\"}", true},
        {"{\"kind\":\"\\u0061pprove_pairing\"}", false},
        {"{\"k\\u0069nd\":\"approve_pairing\"}", false},
        {"{\"kind\":\"APPROVE_PAIRING\"}", false},
        {"{\"kind\":\"approve_pairing \"}", false},
        {"{\"kind\"\n:\"approve_pairing\"}", false},
        {"{\"kind\":[\"approve_pairing\"]}", false},
        {"{\"kind\":\"open\",\"zoneId\":1,\"durationS\":600}", false},
        {"{\"kind\":\"close_all\"}", false},
        {"{}", false},
    };
    for (const auto &c : CASES) {
        Request r;
        const bool valid = parseText(message("POST", "command", c.body), r);
        if (!valid) { // refused before the policy: judge the body itself
            r.post = true;
            strcpy(r.route, "command");
            r.body = c.body;
            r.bodyLen = strlen(c.body);
        }
        TEST_ASSERT_EQUAL_MESSAGE(c.approves, handlerWouldRun(r) == IrrigationWeb::CmdKind::APPROVE_PAIRING, c.body);
        const bool names = strstr(c.body, "\"node\":5") != nullptr;
        TEST_ASSERT_EQUAL_MESSAGE(!c.approves || names, allowed(r), c.body);
    }
}

// Without the board, the window would hand the key of the farm to whoever calls first.
static void test_allowed_approval_must_name_the_board()
{
    const auto may = [](const char *body) { return allowed(request("POST", "command", body)); };
    TEST_ASSERT_TRUE(may("{\"kind\":\"approve_pairing\",\"node\":1040300280}"));
    TEST_ASSERT_FALSE(may("{\"kind\":\"approve_pairing\"}"));
    TEST_ASSERT_FALSE(may("{\"kind\":\"approve_pairing\",\"node\":0}"));
    TEST_ASSERT_FALSE(may("{\"kind\":\"approve_pairing\",\"node\":4294967296}")); // cut to 32 bits it is 0
}

static void test_allowed_approval_past_the_handler_buffer()
{
    // hCommand() refuses a body over 511 bytes; blocking it here too only changes the code from 400 to 403.
    const std::string body = "{\"x\":\"" + std::string(600, 'x') + "\",\"kind\":\"approve_pairing\"}";
    const Request r = request("POST", "command", body.c_str());
    TEST_ASSERT_TRUE(handlerWouldRun(r) == IrrigationWeb::CmdKind::NONE);
    TEST_ASSERT_FALSE(allowed(r));
}

// --- Gate ---

static int admitStatus(Gate &g, const Request &r, uint32_t epoch = NOW, uint32_t ms = 100000, uint8_t waiting = 0)
{
    return g.admit(r, CID, SESSION, epoch, ms, waiting).status;
}

// One request with every fault at once; mending them one by one must reveal the codes in the order of section 5.
static void test_gate_refusals_come_in_order()
{
    Gate g;
    uint32_t ms = 5000;
    Request first = request("POST", "command", "{\"kind\":\"close_all\"}");
    TEST_ASSERT_EQUAL(0, admitStatus(g, first, NOW, ms));
    g.finished(first, CID, 200);

    Request r = request("POST", "export", "{}");
    r.version = 2;
    strcpy(r.session, "00000000");
    r.t = NOW - 31;
    TEST_ASSERT_EQUAL(400, admitStatus(g, r, NOW, ms, Gate::QUEUE));
    r.version = 1;
    TEST_ASSERT_EQUAL(403, admitStatus(g, r, NOW, ms, Gate::QUEUE));
    strcpy(r.route, "command");
    TEST_ASSERT_EQUAL(409, admitStatus(g, r, NOW, ms, Gate::QUEUE));
    strcpy(r.session, SESSION);
    TEST_ASSERT_EQUAL(408, admitStatus(g, r, NOW, ms, Gate::QUEUE));
    r.t = NOW;
    const Verdict dup = g.admit(r, CID, SESSION, NOW, ms, Gate::QUEUE);
    TEST_ASSERT_TRUE(dup.duplicate);
    TEST_ASSERT_EQUAL(200, dup.status);
    strcpy(r.id, "00000001");
    TEST_ASSERT_EQUAL(429, admitStatus(g, r, NOW, ms, Gate::QUEUE));
    TEST_ASSERT_EQUAL(0, admitStatus(g, r, NOW, ms, Gate::QUEUE - 1));
}

static void test_gate_version()
{
    Gate g;
    for (const char *v : {"0", "2", "1001", "4294967295"}) {
        Request r;
        TEST_ASSERT_TRUE(parseText(std::string("{\"v\":") + v + ",\"id\":\"6b1f03aa\",\"m\":\"GET\",\"r\":\"/zones\"}", r));
        TEST_ASSERT_EQUAL_MESSAGE(400, admitStatus(g, r), v);
    }
}

static void test_gate_session()
{
    Gate g;
    Request r = request("GET", "zones");
    TEST_ASSERT_EQUAL(0, admitStatus(g, r));
    TEST_ASSERT_EQUAL(409, g.admit(r, CID, "9f3a01c8", NOW, 0, 0).status);
    r.session[0] = '\0'; // absent in the message
    TEST_ASSERT_EQUAL(409, admitStatus(g, r));
    TEST_ASSERT_EQUAL(409, g.admit(r, CID, "", NOW, 0, 0).status); // two empty sessions are not a match
}

static void test_gate_clock_tolerance_both_ways()
{
    static const struct {
        int32_t off;
        int status;
    } CASES[] = {{0, 0}, {30, 0}, {-30, 0}, {31, 408}, {-31, 408}, {86400, 408}, {-86400, 408}};
    for (const auto &c : CASES) {
        Gate g;
        Request r = request("POST", "zones", "{}");
        r.t = NOW + (uint32_t)c.off;
        TEST_ASSERT_EQUAL(c.status, admitStatus(g, r));
    }
    Gate g;
    Request r = request("POST", "zones", "{}");
    r.t = 0;
    TEST_ASSERT_EQUAL(408, admitStatus(g, r));
    r.t = UINT32_MAX;
    TEST_ASSERT_EQUAL(408, admitStatus(g, r));
    r.t = NOW;
    r.hasTime = false;
    TEST_ASSERT_EQUAL(408, admitStatus(g, r));
    // Reading does no harm late: only POST carries a time.
    Request get = request("GET", "zones");
    get.t = 1;
    TEST_ASSERT_EQUAL(0, admitStatus(g, get));
}

static void test_gate_without_a_clock_keeps_the_other_rules()
{
    Gate g;
    Request r = request("POST", "zones", "{}");
    r.t = 5;
    TEST_ASSERT_EQUAL(0, admitStatus(g, r, 0));
    TEST_ASSERT_TRUE(g.admit(r, CID, SESSION, 0, 100000, 1).duplicate);
    r.hasTime = false;
    strcpy(r.id, "00000001");
    TEST_ASSERT_EQUAL(0, admitStatus(g, r, 0));
    TEST_ASSERT_EQUAL(409, g.admit(r, CID, "00000000", 0, 100000, 0).status);
}

static void test_gate_repeated_while_the_first_waits_is_silent()
{
    Gate g;
    const Request r = request("POST", "command", "{\"kind\":\"open\",\"zoneId\":3,\"durationS\":60}");
    TEST_ASSERT_EQUAL(0, admitStatus(g, r));
    Verdict v = g.admit(r, CID, SESSION, NOW, 100001, 1);
    TEST_ASSERT_TRUE(v.duplicate);
    TEST_ASSERT_TRUE(v.silent);
    TEST_ASSERT_NOT_EQUAL(0, v.status); // 0 would run it again

    g.finished(r, CID, 400);
    v = g.admit(r, CID, SESSION, NOW, 100002, 0);
    TEST_ASSERT_TRUE(v.duplicate);
    TEST_ASSERT_FALSE(v.silent);
    TEST_ASSERT_EQUAL(400, v.status); // the code of the first run, not always 200
}

static void test_gate_only_post_is_remembered_and_per_client()
{
    Gate g;
    const Request get = request("GET", "zones");
    TEST_ASSERT_EQUAL(0, admitStatus(g, get, NOW, 0));
    TEST_ASSERT_EQUAL(0, admitStatus(g, get, NOW, 1000));

    const Request post = request("POST", "zones", "{}"); // same id as the GET above
    TEST_ASSERT_EQUAL(0, admitStatus(g, post, NOW, 2000));
    TEST_ASSERT_TRUE(g.admit(post, CID, SESSION, NOW, 2001, 0).duplicate);
    TEST_ASSERT_EQUAL(0, g.admit(post, "fedcba9876543210", SESSION, NOW, 3000, 0).status);
    g.finished(post, "fedcba9876543210", 507);
    TEST_ASSERT_TRUE(g.admit(post, CID, SESSION, NOW, 3001, 0).silent); // the other client's result stays its own
}

static void test_gate_remembers_the_last_32()
{
    Gate g;
    uint32_t ms = 0;
    TEST_ASSERT_EQUAL(32, Gate::REMEMBERED);
    for (unsigned i = 1; i <= Gate::REMEMBERED; i++, ms += 1000) {
        const Request r = numbered("POST", i);
        TEST_ASSERT_EQUAL(0, admitStatus(g, r, NOW, ms));
        g.finished(r, CID, 200);
    }
    for (unsigned i = 1; i <= Gate::REMEMBERED; i++)
        TEST_ASSERT_TRUE(g.admit(numbered("POST", i), CID, SESSION, NOW, ms, 0).duplicate);
    TEST_ASSERT_EQUAL(0, admitStatus(g, numbered("POST", 100), NOW, ms)); // pushes the oldest out
    TEST_ASSERT_TRUE(g.admit(numbered("POST", 2), CID, SESSION, NOW, ms, 0).duplicate);
    TEST_ASSERT_FALSE(g.admit(numbered("POST", 1), CID, SESSION, NOW, ms, 0).duplicate);
}

// A refused request was not run: remembering it would answer "done" to the next honest attempt.
static void test_gate_refused_request_is_not_remembered()
{
    Gate g;
    const Request r = request("POST", "zones", "{}");
    TEST_ASSERT_EQUAL(429, admitStatus(g, r, NOW, 0, Gate::QUEUE));
    TEST_ASSERT_EQUAL(408, admitStatus(g, r, NOW + 31, 0));
    TEST_ASSERT_EQUAL(409, g.admit(r, CID, "00000000", NOW, 0, 0).status);
    const Verdict v = g.admit(r, CID, SESSION, NOW, 0, 0);
    TEST_ASSERT_EQUAL(0, v.status);
    TEST_ASSERT_FALSE(v.duplicate);
}

static void test_gate_five_per_second_across_the_millis_wrap()
{
    for (const uint32_t start : {(uint32_t)0, (uint32_t)123456, UINT32_MAX - 700, UINT32_MAX - 400, UINT32_MAX}) {
        Gate g;
        for (unsigned i = 0; i < 5; i++)
            TEST_ASSERT_EQUAL(0, admitStatus(g, numbered("GET", i), NOW, start + i * 100));
        TEST_ASSERT_EQUAL(429, admitStatus(g, numbered("GET", 9), NOW, start + 500));
        TEST_ASSERT_EQUAL(429, admitStatus(g, numbered("POST", 9), NOW, start + 999)); // refusals do not push the window
        TEST_ASSERT_EQUAL(0, admitStatus(g, numbered("POST", 9), NOW, start + 1000));
        TEST_ASSERT_EQUAL(429, admitStatus(g, numbered("GET", 10), NOW, start + 1099));
        TEST_ASSERT_EQUAL(0, admitStatus(g, numbered("GET", 10), NOW, start + 1100));
    }
}

static void test_writeHead_makes_valid_answers()
{
    char buf[96];
    size_t n = writeHead(buf, sizeof(buf), "6b1f03aa", 200, false, true);
    TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"id\":\"6b1f03aa\",\"st\":200,\"b\":", buf);
    TEST_ASSERT_EQUAL(strlen(buf), n);
    strcpy(buf + n, "{\"ok\":true}}");
    TEST_ASSERT_TRUE(validJson(buf));
    n = writeHead(buf, sizeof(buf), "6b1f03aa", 200, true, false);
    strcpy(buf + n, "}");
    TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"id\":\"6b1f03aa\",\"st\":200,\"dup\":true}", buf);
    TEST_ASSERT_EQUAL(0, writeHead(buf, 20, "6b1f03aa", 200, false, false));
}

// --- BufferExchange ---

static void test_exchange_body()
{
    char out[4], buf[8];
    BufferExchange fits("abcdefg", 7, "", out, sizeof(out));
    TEST_ASSERT_EQUAL(7, fits.readBody(buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("abcdefg", buf);
    TEST_ASSERT_EQUAL(0, fits.bodyLeft());
    TEST_ASSERT_EQUAL(0, fits.readBody(buf, sizeof(buf)));

    BufferExchange big("abcdefgh", 8, "", out, sizeof(out));
    TEST_ASSERT_EQUAL(0, big.readBody(buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("", buf);
    TEST_ASSERT_EQUAL(8, big.bodyLeft());
    TEST_ASSERT_EQUAL(0, big.readBody(buf, 0));

    char answer[128];
    BufferExchange refused("abcdefgh", 8, "", answer, sizeof(answer));
    refused.readBody(buf, sizeof(buf));
    TEST_ASSERT_FALSE(IrrigationWeb::bodyOk(refused, sizeof(buf)));
    TEST_ASSERT_EQUAL(413, refused.code);
    BufferExchange empty("", 0, "", answer, sizeof(answer));
    TEST_ASSERT_EQUAL(0, empty.readBody(buf, sizeof(buf)));
    TEST_ASSERT_TRUE(IrrigationWeb::bodyOk(empty, sizeof(buf)));
}

static void test_exchange_query()
{
    char out[4], v[8];
    BufferExchange x("", 0, "fmt=json&n=250&xn=9&empty=&flag&n=7", out, sizeof(out));
    TEST_ASSERT_TRUE(x.query("fmt", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("json", v);
    TEST_ASSERT_TRUE(x.query("n", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("250", v);
    TEST_ASSERT_TRUE(x.query("empty", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("", v);
    TEST_ASSERT_FALSE(x.query("flag", v, sizeof(v)));
    TEST_ASSERT_FALSE(x.query("f", v, sizeof(v)));
    TEST_ASSERT_FALSE(x.query("fmt", v, 4)); // no room for the NUL
    TEST_ASSERT_TRUE(x.query("fmt", v, 5));
    BufferExchange none("", 0, "", out, sizeof(out));
    TEST_ASSERT_FALSE(none.query("n", v, sizeof(v)));
    BufferExchange odd("", 0, "&&n=1&", out, sizeof(out));
    TEST_ASSERT_TRUE(odd.query("n", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("1", v);
}

static void test_exchange_overflow_is_final()
{
    char out[8] = {0};
    BufferExchange x("", 0, "", out, 6);
    TEST_ASSERT_TRUE(x.write("abcd", 4));
    TEST_ASSERT_TRUE(x.write("ef", 2));
    TEST_ASSERT_FALSE(x.tooBig);
    TEST_ASSERT_FALSE(x.write("g", 1));
    TEST_ASSERT_TRUE(x.tooBig);
    TEST_ASSERT_FALSE(x.write("", 0)); // nothing more is accepted: the start alone is not an answer
    TEST_ASSERT_EQUAL(6, x.len);
    TEST_ASSERT_EQUAL_STRING("abcdef", out);
}

// --- MqttSummary ---

static void fillWorst(MqttSummary &s)
{
    s.session = "ffffffff";
    s.n = s.nowEpoch = 0xFFFFFFFF;
    IrrigationWeb::OverviewCtx &c = s.overview;
    c.hasRtc = c.pairingPending = false; // "false" is the longer literal
    c.stationCount = c.alertCount = c.pairingSecondsLeft = 0xFFFF;
    c.running = c.runningZoneId = c.openCount = 0xFF;
    c.pairingNodeId = c.runningRemainS = c.nowEpoch = c.selfNode = 0xFFFFFFFF;
    c.removedCount = 16;
    for (uint32_t &node : c.removedNodes)
        node = 0xFFFFFFFF;
    c.farmName = "\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\""; // 23 characters that need escaping
    c.self.outputCount = IrrigationWeb::BoardHardware::MAX_OUTPUTS;
    for (uint8_t i = 0; i < IrrigationWeb::BoardHardware::MAX_OUTPUTS; i++)
        c.self.outputs[i] = {(uint8_t)(i / 8), (uint8_t)(i % 8)};
    c.self.inputMask = c.self.sensorMask = 0x0F;
    s.zoneCount = ZoneTable::MAX;
    for (auto &z : s.zones) {
        z.id = 255;
        z.open = true;
        z.remainS = 0xFFFFFFFF;
    }
    s.stationCount = StationRegistry::MAX;
    for (auto &e : s.stations) {
        e.node = e.secs = 0xFFFFFFFF;
        e.heard = true;
        e.vbatCentiV = 0xFFFF;
    }
    for (uint16_t &r : s.rev)
        r = 0xFFFF;
}

static void test_summary_worst_case_fits_and_is_json()
{
    TEST_ASSERT_EQUAL(24, ZoneTable::MAX);
    TEST_ASSERT_EQUAL(16, StationRegistry::MAX);
    TEST_ASSERT_EQUAL(6144, MqttSummary::MAX_BYTES);
    MqttSummary s;
    fillWorst(s);
    static char buf[MqttSummary::MAX_BYTES];
    const size_t n = s.build(buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL(strlen(buf), n);
    TEST_ASSERT_TRUE(validJson(buf));
    TEST_ASSERT_EQUAL(n, s.build(buf, n + 1));
    TEST_ASSERT_EQUAL(0, s.build(buf, n)); // one byte short: nothing, never half a document
}

static void test_summary_fields()
{
    MqttSummary s;
    s.session = SESSION;
    s.n = 1042;
    s.nowEpoch = NOW;
    s.zoneCount = 1;
    s.zones[0].id = 3;
    s.zones[0].open = true;
    s.zones[0].remainS = 840;
    s.stationCount = 2;
    s.stations[0].node = 0x5266c75f;
    s.stations[0].heard = true;
    s.stations[0].secs = 12;
    s.stations[0].vbatCentiV = 1290;
    s.stations[1].node = 7;
    s.rev[MqttSummary::ZONAS] = 7;
    s.rev[MqttSummary::REGRAS] = 2;
    static char buf[MqttSummary::MAX_BYTES];
    TEST_ASSERT_GREATER_THAN(0, s.build(buf, sizeof(buf)));
    TEST_ASSERT_TRUE(validJson(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "{\"v\":1,\"sessao\":\"9f3a01c7\",\"n\":1042,\"hora\":1798540000,\"geral\":{\"hasRtc\":"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"zonas\":[{\"id\":3,\"a\":1,\"r\":840}]"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"est\":[{\"n\":\"!5266c75f\",\"s\":12,\"v\":1290},{\"n\":\"!00000007\",\"v\":0}]"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"rev\":{\"zonas\":7,\"prog\":0,\"grupos\":0,\"est\":0,\"regras\":2}}"));
}

static MqttSummary quietFarm()
{
    MqttSummary s;
    s.session = SESSION;
    s.overview.hasRtc = true;
    s.overview.nowEpoch = s.nowEpoch = NOW;
    s.zoneCount = 2;
    s.zones[0].id = 1;
    s.zones[1].id = 2;
    s.stationCount = 1;
    s.stations[0].node = 0x11;
    s.stations[0].heard = true;
    s.stations[0].vbatCentiV = 1290;
    return s;
}

static void test_summary_running_counts_are_not_a_change()
{
    MqttSummary s = quietFarm();
    s.overview.running = 1;
    s.overview.runningRemainS = 600;
    s.overview.pairingPending = true;
    s.overview.pairingSecondsLeft = 90;
    const uint32_t before = s.fingerprint();
    s.n++;
    s.nowEpoch += 61;
    s.overview.nowEpoch += 61;
    s.overview.runningRemainS -= 61;
    s.overview.pairingSecondsLeft -= 61;
    s.stations[0].secs += 61;
    s.zones[0].remainS = 77;
    TEST_ASSERT_EQUAL_HEX32(before, s.fingerprint());
}

static void test_summary_what_counts_as_a_change()
{
    using Edit = void (*)(MqttSummary &);
    static const struct {
        const char *what;
        Edit edit;
    } EDITS[] = {
        {"zone opened", [](MqttSummary &s) { s.zones[1].open = true; }},
        {"zone removed", [](MqttSummary &s) { s.zoneCount--; }},
        {"other zone", [](MqttSummary &s) { s.zones[0].id = 9; }},
        {"station lost", [](MqttSummary &s) { s.stations[0].heard = false; }},
        {"battery", [](MqttSummary &s) { s.stations[0].vbatCentiV--; }},
        {"other station", [](MqttSummary &s) { s.stations[0].node++; }},
        {"station added", [](MqttSummary &s) { s.stationCount++; }},
        {"alert", [](MqttSummary &s) { s.overview.alertCount++; }},
        {"open count", [](MqttSummary &s) { s.overview.openCount++; }},
        {"program", [](MqttSummary &s) { s.overview.running = 1; }},
        {"program zone", [](MqttSummary &s) { s.overview.runningZoneId = 2; }},
        {"pairing", [](MqttSummary &s) { s.overview.pairingPending = true; }},
        {"clock", [](MqttSummary &s) { s.overview.hasRtc = false; }},
        {"farm name", [](MqttSummary &s) { s.overview.farmName = "Nova"; }},
        {"removed list", [](MqttSummary &s) { s.overview.removedCount = 1; }},
        {"rev zonas", [](MqttSummary &s) { s.rev[MqttSummary::ZONAS]++; }},
        {"rev prog", [](MqttSummary &s) { s.rev[MqttSummary::PROG]++; }},
        {"rev grupos", [](MqttSummary &s) { s.rev[MqttSummary::GRUPOS]++; }},
        {"rev est", [](MqttSummary &s) { s.rev[MqttSummary::EST]++; }},
        {"rev regras", [](MqttSummary &s) { s.rev[MqttSummary::REGRAS]++; }},
    };
    const uint32_t before = quietFarm().fingerprint();
    for (const auto &e : EDITS) {
        MqttSummary s = quietFarm();
        e.edit(s);
        TEST_ASSERT_NOT_EQUAL_MESSAGE(before, s.fingerprint(), e.what);
    }
}

static void test_schedule_gap_and_idle_across_the_millis_wrap()
{
    for (const uint32_t start : {(uint32_t)0, (uint32_t)5000, UINT32_MAX - 1000, UINT32_MAX}) {
        MqttSummarySchedule sc;
        MqttSummary s = quietFarm();
        TEST_ASSERT_TRUE(sc.due(s, start)); // first of a connection
        sc.published(s, start);
        TEST_ASSERT_FALSE(sc.due(s, start + 2000));
        TEST_ASSERT_FALSE(sc.due(s, start + 59999));
        TEST_ASSERT_TRUE(sc.due(s, start + 60000));

        s.overview.alertCount++;
        TEST_ASSERT_FALSE(sc.gapOver(start + 1999));
        TEST_ASSERT_FALSE(sc.due(s, start + 1999));
        TEST_ASSERT_TRUE(sc.due(s, start + 2000));
        sc.published(s, start + 2000);
        TEST_ASSERT_FALSE(sc.due(s, start + 4000));

        sc.reset(); // new connection: at once, inside the gap and with nothing changed
        TEST_ASSERT_TRUE(sc.due(s, start + 2001));
    }
}

static void test_schedule_renewed_zone_is_a_change()
{
    MqttSummarySchedule sc;
    MqttSummary s = quietFarm();
    s.zones[1].open = true;
    s.zones[1].remainS = 600;
    sc.published(s, 0);
    s.zones[1].remainS = 590; // counted down as expected
    TEST_ASSERT_FALSE(sc.due(s, 10000));
    s.zones[1].remainS = 595; // rounding and radio delay
    TEST_ASSERT_FALSE(sc.due(s, 10000));
    s.zones[1].remainS = 585;
    TEST_ASSERT_FALSE(sc.due(s, 10000));
    s.zones[1].remainS = 596;
    TEST_ASSERT_TRUE(sc.due(s, 10000));
    s.zones[1].remainS = 584;
    TEST_ASSERT_TRUE(sc.due(s, 10000));
    s.zones[1].remainS = 1200;
    TEST_ASSERT_TRUE(sc.due(s, 10000));
    sc.published(s, 10000);
    s.zones[1].remainS = 1190;
    TEST_ASSERT_FALSE(sc.due(s, 20000));
    // Close to the end the forecast stops at zero instead of going round.
    s.zones[1].remainS = 3;
    sc.published(s, 20000);
    s.zones[1].remainS = 0;
    TEST_ASSERT_FALSE(sc.due(s, 40000));
}

// --- MqttConfig ---

static MqttConfig savedConfig()
{
    MqttConfig c;
    c.enabled = true;
    c.port = 8883;
    strcpy(c.host, "mqtt.exemplo.com.br");
    strcpy(c.user, "sitio_1");
    strcpy(c.pass, "S3nhaGuardada");
    return c;
}
static const char *applyForm(MqttConfig &c, const std::string &json)
{
    return c.applyJson(json.c_str(), json.size());
}
static std::string form(const char *host, const char *port, const char *user, const char *more = "", const char *on = "true")
{
    return std::string("{\"ativo\":") + on + ",\"servidor\":\"" + host + "\",\"porta\":" + port + ",\"usuario\":\"" + user +
           "\"" + more + "}";
}
static void assertSame(const MqttConfig &a, const MqttConfig &b)
{
    TEST_ASSERT_EQUAL(a.enabled, b.enabled);
    TEST_ASSERT_EQUAL(a.port, b.port);
    TEST_ASSERT_EQUAL_STRING(a.host, b.host);
    TEST_ASSERT_EQUAL_STRING(a.user, b.user);
    TEST_ASSERT_EQUAL_STRING(a.pass, b.pass);
}

static void test_config_round_trip()
{
    MqttConfig c = savedConfig();
    c.port = 65535;
    memset(c.host, 'h', sizeof(c.host) - 1);
    memset(c.user, 'u', sizeof(c.user) - 1);
    memset(c.pass, 'p', sizeof(c.pass) - 1);
    uint8_t buf[MqttConfig::SERIALIZED];
    TEST_ASSERT_EQUAL(MqttConfig::SERIALIZED, c.serialize(buf, sizeof(buf)));
    TEST_ASSERT_EQUAL(0, c.serialize(buf, sizeof(buf) - 1));
    MqttConfig back;
    TEST_ASSERT_TRUE(back.deserialize(buf, sizeof(buf)));
    assertSame(c, back);
}

static void test_config_damaged_file_changes_nothing()
{
    uint8_t good[MqttConfig::SERIALIZED], bad[MqttConfig::SERIALIZED + 1] = {0};
    savedConfig().serialize(good, sizeof(good));
    MqttConfig c;
    strcpy(c.host, "atual");
    const MqttConfig before = c;
    for (size_t i = 0; i < sizeof(good); i++)
        for (const uint8_t flip : {(uint8_t)0x01, (uint8_t)0x80, (uint8_t)0xFF}) {
            memcpy(bad, good, sizeof(good));
            bad[i] ^= flip;
            TEST_ASSERT_FALSE(c.deserialize(bad, sizeof(good)));
        }
    memcpy(bad, good, sizeof(good));
    TEST_ASSERT_FALSE(c.deserialize(bad, sizeof(bad)));
    for (size_t n = 0; n < sizeof(good); n++)
        TEST_ASSERT_FALSE(c.deserialize(bad, n));
    assertSame(before, c);
}

static void test_config_user_rules()
{
    for (const char *u : {"abc", "sitio_1", "___", "123", "abcdefghijklmnopqrstuvwxyz012345"})
        TEST_ASSERT_TRUE_MESSAGE(MqttConfig::validUser(u), u);
    // + # and / are wildcards and separators: such a name would reach the topics of another farm.
    for (const char *u :
         {"", "ab", "abcdefghijklmnopqrstuvwxyz0123456", "Sitio", "a/b", "+++", "a#b", "abc ", "s\xC3\xADtio", "a-b", "a.b"})
        TEST_ASSERT_FALSE_MESSAGE(MqttConfig::validUser(u), u);
}

static void test_config_server_is_a_name_or_an_ipv4()
{
    for (const char *h :
         {"mqtt.exemplo.com.br", "PC-casa", "x", "3com.net", "1.2.3.4.nip.io", "192.168.0.10", "0.0.0.0", "255.255.255.255"})
        TEST_ASSERT_TRUE_MESSAGE(MqttConfig::validHost(h), h);
    for (const char *h : {"999.1.1.1", "256.1.1.1", "1.2.3", "1.2.3.4.5", "1..2.3", "1.2.3.", ".1.2.3", "1.2.3.4.", "1234",
                          "1.2.3.0004", "192.168.010.1", "192.168.0.10:8883"})
        TEST_ASSERT_FALSE_MESSAGE(MqttConfig::validHost(h), h);
    for (const char *h : {"", ".a", "a.", "a..b", "-a", "https://a.com", "a.com/mqtt", "a.com:8883", "a b", "a@b", "a_b", "a%00",
                          "::1", "fe80::1", "[::1]"})
        TEST_ASSERT_FALSE_MESSAGE(MqttConfig::validHost(h), h);

    MqttConfig c;
    TEST_ASSERT_NULL(applyForm(c, form("192.168.0.10", "8883", "sitio_1", ",\"senha\":\"x\"")));
    TEST_ASSERT_EQUAL_STRING("192.168.0.10", c.host);
    const char *why = applyForm(c, form("999.1.1.1", "8883", "sitio_1", ",\"senha\":\"x\""));
    TEST_ASSERT_NOT_NULL(why);
    TEST_ASSERT_NOT_NULL(strstr(why, "nome ou IP"));
    TEST_ASSERT_EQUAL_STRING("192.168.0.10", c.host);
}

static void test_config_refusal_changes_nothing()
{
    const std::string longHost(64, 'h'), longPass = ",\"senha\":\"" + std::string(65, 'p') + "\"";
    const std::string bad[] = {
        "",
        "{}",
        "{\"servidor\":\"a.com\",\"porta\":1,\"usuario\":\"abc\",\"senha\":\"x\"}",
        "{\"ativo\":true,\"porta\":1,\"usuario\":\"abc\",\"senha\":\"x\"}",
        "{\"ativo\":true,\"servidor\":\"a.com\",\"usuario\":\"abc\",\"senha\":\"x\"}",
        "{\"ativo\":true,\"servidor\":\"a.com\",\"porta\":1,\"senha\":\"x\"}",
        form("a.com", "0", "abc", ",\"senha\":\"x\""),
        form("a.com", "65536", "abc", ",\"senha\":\"x\""),
        form("a.com", "-1", "abc", ",\"senha\":\"x\""),
        form("a.com", "\"8883\"", "abc", ",\"senha\":\"x\""),
        form("https://a.com", "8883", "abc", ",\"senha\":\"x\""),
        form(longHost.c_str(), "8883", "abc", ",\"senha\":\"x\""),
        form("", "8883", "abc", ",\"senha\":\"x\""),
        form("a.com", "8883", "a/b", ",\"senha\":\"x\""),
        form("a.com", "8883", "", ",\"senha\":\"x\""),
        form("a.com", "8883", "a#b", ",\"senha\":\"x\"", "false"), // switched off, but a bad name is not kept either
        form("a.com", "8883", "abc", longPass.c_str()),
        form("mqtt.exemplo.com.br", "8883", "sitio_1", ",\"senha\":123"),
        form("mqtt.exemplo.com.br", "8883", "sitio_1", ",\"senha\":null"),
        form("mqtt.exemplo.com.br", "8883", "sitio_1", ",\"senha\"\n:\"nova\""), // a layout the reader misses: say so
    };
    for (const std::string &json : bad) {
        MqttConfig c = savedConfig();
        TEST_ASSERT_NOT_NULL_MESSAGE(applyForm(c, json), json.c_str());
        assertSame(savedConfig(), c);
    }
}

static void test_config_password_kept_only_for_the_same_login()
{
    MqttConfig c = savedConfig();
    TEST_ASSERT_NULL(applyForm(c, form("mqtt.exemplo.com.br", "8883", "sitio_1", "", "false")));
    TEST_ASSERT_FALSE(c.enabled);
    TEST_ASSERT_EQUAL_STRING("S3nhaGuardada", c.pass);
    TEST_ASSERT_NULL(applyForm(c, form("mqtt.exemplo.com.br", "8883", "sitio_1", ",\"senha\":\"\"")));
    TEST_ASSERT_EQUAL_STRING("S3nhaGuardada", c.pass);

    for (const std::string &moved : {form("ladrao.com", "8883", "sitio_1"), form("mqtt.exemplo.com.br", "8884", "sitio_1"),
                                     form("mqtt.exemplo.com.br", "8883", "sitio_2")}) {
        c = savedConfig();
        TEST_ASSERT_EQUAL_STRING("digite a senha", applyForm(c, moved));
        assertSame(savedConfig(), c);
    }
    // In two steps, moving it while switched off: the password must not survive the first one.
    TEST_ASSERT_NULL(applyForm(c, form("ladrao.com", "8883", "sitio_1", "", "false")));
    TEST_ASSERT_EQUAL_STRING("", c.pass);
    TEST_ASSERT_NOT_NULL(applyForm(c, form("ladrao.com", "8883", "sitio_1")));
}

static void test_config_new_password_replaces_all_of_the_old()
{
    MqttConfig c = savedConfig();
    const std::string longest(64, 'p');
    TEST_ASSERT_NULL(applyForm(c, form("a.com", "1883", "abc", (",\"senha\":\"" + longest + "\"").c_str())));
    TEST_ASSERT_EQUAL_STRING(longest.c_str(), c.pass);
    TEST_ASSERT_NULL(applyForm(c, form("a.com", "1883", "abc", ",\"senha\":\"a\\\"b\\\\c\"")));
    TEST_ASSERT_EQUAL_STRING("a\"b\\c", c.pass);
    for (size_t i = strlen(c.pass); i < sizeof(c.pass); i++) // nor in the file, which stores the whole field
        TEST_ASSERT_EQUAL(0, c.pass[i]);
}

// "senha" is a valid user name and server name.
static void test_config_the_word_senha_as_another_value()
{
    MqttConfig c = savedConfig();
    TEST_ASSERT_NULL(applyForm(c, form("senha", "8883", "senha", ",\"senha\":\"senha\"")));
    TEST_ASSERT_EQUAL_STRING("senha", c.user);
    TEST_ASSERT_EQUAL_STRING("senha", c.pass);
    TEST_ASSERT_NULL(applyForm(c, form("senha", "8883", "senha")));
    TEST_ASSERT_EQUAL_STRING("senha", c.pass);
    TEST_ASSERT_EQUAL_STRING("digite a senha", applyForm(c, form("a.com", "8883", "senha")));
    TEST_ASSERT_NULL(applyForm(c, form("a.com", "8883", "abc", ",\"senha\":\"\\\"senha\\\":\\\"x\"")));
    TEST_ASSERT_EQUAL_STRING("\"senha\":\"x", c.pass);
}

static void test_config_blank_form_only_while_off()
{
    MqttConfig c;
    TEST_ASSERT_NULL(applyForm(c, form("", "8883", "", "", "false")));
    TEST_ASSERT_FALSE(c.enabled);
    TEST_ASSERT_NOT_NULL(applyForm(c, form("", "8883", "", ",\"senha\":\"x\"")));
}

static void test_config_client_id_is_stable_and_secret()
{
    const MqttConfig c = savedConfig();
    char id[20], other[20];
    c.clientId(0xa1b2c3d4, id);
    TEST_ASSERT_EQUAL(19, strlen(id));
    TEST_ASSERT_EQUAL_STRING_LEN("gw-", id, 3);
    TEST_ASSERT_EQUAL(16, strspn(id + 3, "0123456789abcdef"));
    TEST_ASSERT_NULL(strstr(id, "a1b2c3d4"));
    c.clientId(0xa1b2c3d4, other);
    TEST_ASSERT_EQUAL_STRING(id, other);

    c.clientId(0xa1b2c3d5, other);
    TEST_ASSERT_TRUE(strcmp(id, other) != 0);
    MqttConfig d = c;
    strcpy(d.pass, "S3nhaGuardadb");
    d.clientId(0xa1b2c3d4, other);
    TEST_ASSERT_TRUE(strcmp(id, other) != 0);
    // The same letters split elsewhere between user and password are another login.
    strcpy(d.user, "sitio_1S");
    strcpy(d.pass, "3nhaGuardada");
    d.clientId(0xa1b2c3d4, other);
    TEST_ASSERT_TRUE(strcmp(id, other) != 0);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_parse_example_of_the_specification);
    RUN_TEST(test_parse_any_order_and_spaces);
    RUN_TEST(test_parse_every_truncation_is_refused);
    RUN_TEST(test_parse_trash_after_the_end_is_refused);
    RUN_TEST(test_parse_needs_version_id_method_and_route);
    RUN_TEST(test_parse_repeated_field_is_refused);
    RUN_TEST(test_parse_wrong_field_values_are_refused);
    RUN_TEST(test_parse_invalid_json_inside_the_body_is_refused);
    RUN_TEST(test_parse_nul_anywhere_is_refused);
    RUN_TEST(test_parse_depth_is_limited);
    RUN_TEST(test_parse_size_limits_are_exact);
    RUN_TEST(test_topic_gives_the_client);
    RUN_TEST(test_allowed_every_route_both_methods);
    RUN_TEST(test_allowed_unknown_and_disguised_routes_are_blocked);
    RUN_TEST(test_allowed_never_disagrees_with_the_command_handler);
    RUN_TEST(test_allowed_approval_past_the_handler_buffer);
    RUN_TEST(test_allowed_approval_must_name_the_board);
    RUN_TEST(test_gate_refusals_come_in_order);
    RUN_TEST(test_gate_version);
    RUN_TEST(test_gate_session);
    RUN_TEST(test_gate_clock_tolerance_both_ways);
    RUN_TEST(test_gate_without_a_clock_keeps_the_other_rules);
    RUN_TEST(test_gate_repeated_while_the_first_waits_is_silent);
    RUN_TEST(test_gate_only_post_is_remembered_and_per_client);
    RUN_TEST(test_gate_remembers_the_last_32);
    RUN_TEST(test_gate_refused_request_is_not_remembered);
    RUN_TEST(test_gate_five_per_second_across_the_millis_wrap);
    RUN_TEST(test_writeHead_makes_valid_answers);
    RUN_TEST(test_exchange_body);
    RUN_TEST(test_exchange_query);
    RUN_TEST(test_exchange_overflow_is_final);
    RUN_TEST(test_summary_worst_case_fits_and_is_json);
    RUN_TEST(test_summary_fields);
    RUN_TEST(test_summary_running_counts_are_not_a_change);
    RUN_TEST(test_summary_what_counts_as_a_change);
    RUN_TEST(test_schedule_gap_and_idle_across_the_millis_wrap);
    RUN_TEST(test_schedule_renewed_zone_is_a_change);
    RUN_TEST(test_config_round_trip);
    RUN_TEST(test_config_damaged_file_changes_nothing);
    RUN_TEST(test_config_user_rules);
    RUN_TEST(test_config_server_is_a_name_or_an_ipv4);
    RUN_TEST(test_config_refusal_changes_nothing);
    RUN_TEST(test_config_password_kept_only_for_the_same_login);
    RUN_TEST(test_config_new_password_replaces_all_of_the_old);
    RUN_TEST(test_config_the_word_senha_as_another_value);
    RUN_TEST(test_config_blank_form_only_while_off);
    RUN_TEST(test_config_client_id_is_stable_and_secret);
    exit(UNITY_END());
}

void loop() {}
