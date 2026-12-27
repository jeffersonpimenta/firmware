#include "Arduino.h"
#include "FSCommon.h"
#include "TestUtil.h"
#include "modules/irrigation/LittleFsProfileStore.h"
#include "modules/irrigation/ScratchBuffer.h"
#include "modules/irrigation/ServiceBackup.h"
#include "modules/irrigation/ServiceVault.h"
#include "support/RamProfileStore.h"
#include <cstring>
#include <string>
#include <unity.h>
#include <vector>

using namespace IrrigationService;

void setUp(void) {}
void tearDown(void) {}

static const char *kEnv2 =
    "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":["
    "{\"id\":\"f1\",\"nome\":\"A\",\"canal\":{\"nome\":\"c1\",\"psk_b64\":\"1PG7Og==\",\"modem_preset\":\"LONG_FAST\"},\"gateway\":\"!a1b2c3d4\",\"estacoes\":[]},"
    "{\"id\":\"f2\",\"nome\":\"B\",\"canal\":{\"nome\":\"c2\",\"psk_b64\":\"1PG7Og==\",\"modem_preset\":\"LONG_FAST\"},\"gateway\":\"!ffffffff\",\"estacoes\":[]}"
    "]}";

static void test_ramstore_write_read_list()
{
    RamProfileStore s;
    TEST_ASSERT_TRUE(s.writeProfile("f1", "{\"id\":\"f1\"}", 11));
    char buf[64];
    size_t n = 0;
    TEST_ASSERT_TRUE(s.readProfile("f1", buf, sizeof buf, n));
    TEST_ASSERT_EQUAL_size_t(11, n);
    char ids[8][32];
    TEST_ASSERT_EQUAL_size_t(1, s.listIds(ids, 8));
    TEST_ASSERT_EQUAL_STRING("f1", ids[0]);
}

static void test_ramstore_active_roundtrip()
{
    RamProfileStore s;
    TEST_ASSERT_TRUE(s.setActive("f2"));
    char a[32];
    TEST_ASSERT_TRUE(s.getActive(a, sizeof a));
    TEST_ASSERT_EQUAL_STRING("f2", a);
}

static void test_vault_import_lists_two()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    TEST_ASSERT_TRUE(v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err));
    LightProfile lp[8];
    TEST_ASSERT_EQUAL_size_t(2, v.listClients(lp, 8));
}

static void test_vault_select_sets_active()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    TEST_ASSERT_TRUE(v.select("f2"));
    char a[32];
    TEST_ASSERT_TRUE(v.activeId(a, sizeof a));
    TEST_ASSERT_EQUAL_STRING("f2", a);
    TEST_ASSERT_FALSE(v.select("nope"));
}

static void test_vault_seq_unknown_then_set()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    TEST_ASSERT_FALSE(v.hasSeq("f1", 0xe5f6a7b8));
    TEST_ASSERT_EQUAL_UINT32(0, v.seqFor("f1", 0xe5f6a7b8));
    v.setSeq("f1", 0xe5f6a7b8, 4213);
    TEST_ASSERT_TRUE(v.hasSeq("f1", 0xe5f6a7b8));
    TEST_ASSERT_EQUAL_UINT32(4213, v.seqFor("f1", 0xe5f6a7b8));
}

static void test_vault_seq_two_nodes_independent()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    v.setSeq("f1", 0x11, 10);
    v.setSeq("f1", 0x22, 20);
    TEST_ASSERT_EQUAL_UINT32(10, v.seqFor("f1", 0x11));
    TEST_ASSERT_EQUAL_UINT32(20, v.seqFor("f1", 0x22));
}

static void test_vault_export_roundtrips_import()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    char out[4096];
    size_t n = v.exportEnvelope(out, sizeof out);
    TEST_ASSERT_TRUE(n > 0);
    RamProfileStore s2;
    ServiceVault v2(s2);
    TEST_ASSERT_TRUE(v2.importEnvelope(out, n, false, err, sizeof err));
    LightProfile lp[8];
    TEST_ASSERT_EQUAL_size_t(2, v2.listClients(lp, 8));
}

struct SinkLog {
    std::string out;
    int calls = 0;
    int failAt = 0; // 0 = never
};
static bool logSink(void *ctx, const char *data, size_t n)
{
    auto *l = (SinkLog *)ctx;
    if (++l->calls == l->failAt)
        return false;
    l->out.append(data, n);
    return true;
}

static std::string clientOfSize(const char *id, size_t size)
{
    std::string c = std::string("{\"id\":\"") + id +
                    "\",\"canal\":{\"nome\":\"c\",\"psk_b64\":\"1PG7Og==\"},\"gateway\":\"!1\",\"config\":\"";
    c.append(size - c.size() - 2, 'x');
    return c + "\"}";
}
static std::string envelopeOf(const std::string &clients)
{
    return "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[" + clients + "]}";
}

static void test_vault_streamed_export_equals_buffer_export()
{
    RamProfileStore s;
    ServiceVault v(s);
    SinkLog empty;
    TEST_ASSERT_TRUE(v.exportEnvelope(&empty, logSink));
    TEST_ASSERT_EQUAL_STRING(envelopeOf("").c_str(), empty.out.c_str());

    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    SinkLog l;
    TEST_ASSERT_TRUE(v.exportEnvelope(&l, logSink));
    TEST_ASSERT_EQUAL_STRING(kEnv2, l.out.c_str());

    std::vector<char> out(l.out.size() + 1);
    TEST_ASSERT_EQUAL_size_t(l.out.size(), v.exportEnvelope(out.data(), out.size()));
    TEST_ASSERT_EQUAL_STRING(kEnv2, out.data());
    TEST_ASSERT_EQUAL_size_t(0, v.exportEnvelope(out.data(), out.size() - 1)); // no room for the NUL
}

// The HTTP client may hang up at any point: no further chunk may be sent after the sink refuses one.
static void test_vault_export_stops_when_sink_fails()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    SinkLog whole;
    v.exportEnvelope(&whole, logSink);
    for (int at = 1; at <= whole.calls; at++) {
        SinkLog l;
        l.failAt = at;
        TEST_ASSERT_FALSE(v.exportEnvelope(&l, logSink));
        TEST_ASSERT_EQUAL_INT(at, l.calls);
    }
}

// Profiles over the old 4 KB limit were cut in the middle and exported as corrupt JSON.
static void test_vault_profile_at_the_limit_roundtrips()
{
    RamProfileStore s;
    ServiceVault v(s);
    std::string env = envelopeOf(clientOfSize("big", ServiceVault::PROFILE_MAX));
    char err[48];
    TEST_ASSERT_TRUE(v.importEnvelope(env.c_str(), env.size(), false, err, sizeof err));
    SinkLog l;
    TEST_ASSERT_TRUE(v.exportEnvelope(&l, logSink));
    TEST_ASSERT_TRUE(env == l.out);
}

static void test_vault_oversized_client_is_refused_without_wiping()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    std::string env = envelopeOf(clientOfSize("big", ServiceVault::PROFILE_MAX + 1));
    TEST_ASSERT_FALSE(v.importEnvelope(env.c_str(), env.size(), true, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("client too large", err);
    LightProfile lp[4];
    TEST_ASSERT_EQUAL_size_t(2, v.listClients(lp, 4)); // replace=true kept the old vault
}

// Left on flash by firmware that did not check the size: hidden from the list, and the export says it failed.
static void test_vault_oversized_stored_profile_fails_export()
{
    RamProfileStore s;
    ServiceVault v(s);
    char err[48];
    v.importEnvelope(kEnv2, strlen(kEnv2), false, err, sizeof err);
    std::string big = clientOfSize("big", ServiceVault::PROFILE_MAX + 1);
    s.writeProfile("big", big.c_str(), big.size());
    LightProfile lp[4];
    TEST_ASSERT_EQUAL_size_t(2, v.listClients(lp, 4));
    SinkLog l;
    TEST_ASSERT_FALSE(v.exportEnvelope(&l, logSink));
    std::vector<char> out(32768);
    TEST_ASSERT_EQUAL_size_t(0, v.exportEnvelope(out.data(), out.size()));
}

static void test_vault_full_seq_table_drops_the_oldest_node()
{
    RamProfileStore s;
    ServiceVault v(s);
    for (uint32_t node = 1; node <= 65; node++)
        v.setSeq("f1", node, node + 100);
    TEST_ASSERT_FALSE(v.hasSeq("f1", 1));
    TEST_ASSERT_EQUAL_UINT32(102, v.seqFor("f1", 2));
    TEST_ASSERT_EQUAL_UINT32(165, v.seqFor("f1", 65));
}

// ── LittleFsProfileStore on the real (sandboxed) filesystem ──────────────────

static const char *const BASE = "/prefs/test_vault";
static const char *const LOG_FILE = "/prefs/test_vault/servico.jsonl";
static const char *const LOG_OLD = "/prefs/test_vault/servico.jsonl.old";

static void openCleanStore(LittleFsProfileStore &s)
{
    FSCom.mkdir("/prefs");
    s.ensureDir();
    char ids[16][32];
    size_t k = s.listIds(ids, 16);
    for (size_t i = 0; i < k; i++)
        s.removeProfile(ids[i]);
    FSCom.remove(LOG_FILE);
    FSCom.remove(LOG_OLD);
}

static size_t fileSize(const char *path)
{
    if (!FSCom.exists(path))
        return 0;
    auto f = FSCom.open(path, FILE_O_READ);
    size_t n = f.size();
    f.close();
    return n;
}

static void collectLine(void *ctx, const char *line)
{
    ((std::vector<std::string> *)ctx)->push_back(line);
}

// servico.jsonl grew until the flash was full and configuration saves failed.
static void test_store_log_rotates_and_keeps_recent_lines()
{
    LittleFsProfileStore s(BASE);
    openCleanStore(s);
    char line[64];
    int i = 0;
    for (int rotations = 0; rotations < 2;) {
        snprintf(line, sizeof line, "{\"up\":%06d,\"ev\":\"0123456789012345678901234567\"}", i++);
        TEST_ASSERT_TRUE(s.appendLog(line));
        if (!FSCom.exists(LOG_FILE))
            rotations++;
        TEST_ASSERT_TRUE(i < 5000);
    }
    TEST_ASSERT_TRUE(fileSize(LOG_OLD) >= LittleFsProfileStore::LOG_MAX);
    TEST_ASSERT_TRUE(fileSize(LOG_OLD) < LittleFsProfileStore::LOG_MAX + 256);
    TEST_ASSERT_TRUE(s.appendLog("{\"ev\":\"last\"}"));

    std::vector<std::string> got;
    s.logReader().forEachLine(100, &got, collectLine);
    TEST_ASSERT_EQUAL_size_t(100, got.size());
    TEST_ASSERT_EQUAL_STRING("{\"ev\":\"last\"}", got[99].c_str());
    TEST_ASSERT_EQUAL_STRING(line, got[98].c_str()); // newest line of the rotated file
    openCleanStore(s);
}

static void test_store_log_reader_yields_nothing_while_buffer_is_busy()
{
    LittleFsProfileStore s(BASE);
    openCleanStore(s);
    s.appendLog("{\"ev\":\"x\"}");
    std::vector<std::string> got;
    {
        ScratchBuffer busy;
        s.logReader().forEachLine(10, &got, collectLine);
        TEST_ASSERT_EQUAL_size_t(0, got.size());
    }
    s.logReader().forEachLine(10, &got, collectLine);
    TEST_ASSERT_EQUAL_size_t(1, got.size());
    openCleanStore(s);
}

// A staged copy left by a power loss was "recovered" as the counters of a client removed and imported again.
static void test_store_remove_leaves_no_staged_counters()
{
    LittleFsProfileStore s(BASE);
    openCleanStore(s);
    TEST_ASSERT_TRUE(s.writeProfile("f1", "{}", 2));
    {
        auto f = FSCom.open("/prefs/test_vault/f1.seq.tmp", FILE_O_WRITE);
        f.write((const uint8_t *)"12345678", 8);
        f.close();
    }
    TEST_ASSERT_TRUE(s.removeProfile("f1"));
    uint8_t buf[16];
    size_t n = 0;
    TEST_ASSERT_FALSE(s.readSeq("f1", buf, sizeof buf, n));
}

// The index holds 16 ids: a 17th client used to leave a file on flash that nothing listed or removed.
static void test_store_refuses_a_17th_client_without_orphan_file()
{
    LittleFsProfileStore s(BASE);
    openCleanStore(s);
    char id[32], ids[16][32];
    for (int i = 0; i < 16; i++) {
        snprintf(id, sizeof id, "client-with-a-31-char-name-%04d", i); // longest id: index at its largest
        TEST_ASSERT_TRUE(s.writeProfile(id, "{}", 2));
    }
    TEST_ASSERT_FALSE(s.writeProfile("extra", "{}", 2));
    TEST_ASSERT_FALSE(FSCom.exists("/prefs/test_vault/extra.json"));
    TEST_ASSERT_TRUE(s.writeProfile(id, "{\"a\":1}", 7)); // updating an existing one still works

    TEST_ASSERT_TRUE(s.removeProfile("client-with-a-31-char-name-0003"));
    TEST_ASSERT_EQUAL_size_t(15, s.listIds(ids, 16));
    TEST_ASSERT_EQUAL_STRING("client-with-a-31-char-name-0002", ids[2]);
    TEST_ASSERT_EQUAL_STRING("client-with-a-31-char-name-0004", ids[3]);
    TEST_ASSERT_EQUAL_STRING(id, ids[14]);
    openCleanStore(s);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_ramstore_write_read_list);
    RUN_TEST(test_ramstore_active_roundtrip);
    RUN_TEST(test_vault_import_lists_two);
    RUN_TEST(test_vault_select_sets_active);
    RUN_TEST(test_vault_seq_unknown_then_set);
    RUN_TEST(test_vault_seq_two_nodes_independent);
    RUN_TEST(test_vault_export_roundtrips_import);
    RUN_TEST(test_vault_streamed_export_equals_buffer_export);
    RUN_TEST(test_vault_export_stops_when_sink_fails);
    RUN_TEST(test_vault_profile_at_the_limit_roundtrips);
    RUN_TEST(test_vault_oversized_client_is_refused_without_wiping);
    RUN_TEST(test_vault_oversized_stored_profile_fails_export);
    RUN_TEST(test_vault_full_seq_table_drops_the_oldest_node);
    RUN_TEST(test_store_log_rotates_and_keeps_recent_lines);
    RUN_TEST(test_store_log_reader_yields_nothing_while_buffer_is_busy);
    RUN_TEST(test_store_remove_leaves_no_staged_counters);
    RUN_TEST(test_store_refuses_a_17th_client_without_orphan_file);
    exit(UNITY_END());
}
void loop() {}
