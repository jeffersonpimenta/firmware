// Gateway audit log on flash. LittleFS copies a file from the first changed byte to its end, so the
// previous layout (one 256 KB file with a header rewritten at offset 0) erased 66-130 sectors per event
// and stalled the main loop for seconds. These cases pin the replacement: fixed-size segments that are
// only ever appended to, records batched in RAM, and the newest history surviving rotation and reboot.
#include "Arduino.h"
#include "FSCommon.h"
#include "TestUtil.h"
#include "modules/irrigation/FlashAuditRing.h"
#include "modules/irrigation/LittleFsSegmentStore.h"
#include <functional>
#include <string.h>
#include <unity.h>
#include <vector>

struct MemSegments : IAuditSegmentStore {
    std::vector<std::vector<uint8_t>> segs;
    int appends = 0;
    int resets = 0;
    bool failAppend = false;
    std::function<void()> duringAppend; // runs while the "flash" is busy
    explicit MemSegments(size_t n) : segs(n) {}
    size_t segments() const override { return segs.size(); }
    size_t size(size_t seg) const override { return segs[seg].size(); }
    bool read(size_t seg, size_t off, void *dst, size_t n) const override
    {
        if (off + n > segs[seg].size())
            return false;
        memcpy(dst, segs[seg].data() + off, n);
        return true;
    }
    bool append(size_t seg, const void *src, size_t n) override
    {
        if (failAppend)
            return false;
        appends++;
        if (duringAppend)
            duringAppend();
        const uint8_t *p = (const uint8_t *)src;
        segs[seg].insert(segs[seg].end(), p, p + n);
        return true;
    }
    bool reset(size_t seg) override
    {
        resets++;
        segs[seg].clear();
        return true;
    }
};

static AuditRecord rec(uint32_t ts)
{
    AuditRecord r;
    r.tsSecs = ts;
    r.action = 1;
    return r;
}

void setUp(void) {}
void tearDown(void) {}

static void test_newest_first_before_and_after_flush()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 4);
    ring.begin();
    ring.append(rec(10), 0);
    ring.append(rec(20), 0);
    ring.flush();
    ring.append(rec(30), 0); // still in RAM
    AuditRecord g;
    TEST_ASSERT_EQUAL_UINT32(3, ring.count());
    TEST_ASSERT_TRUE(ring.at(0, g));
    TEST_ASSERT_EQUAL_UINT32(30, g.tsSecs);
    TEST_ASSERT_TRUE(ring.at(1, g));
    TEST_ASSERT_EQUAL_UINT32(20, g.tsSecs);
    TEST_ASSERT_TRUE(ring.at(2, g));
    TEST_ASSERT_EQUAL_UINT32(10, g.tsSecs);
    TEST_ASSERT_FALSE(ring.at(3, g));
}

static void test_append_does_not_touch_flash_until_flush()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 64);
    ring.begin();
    ring.append(rec(99), 0);
    ring.flush(); // segment already open: the header write is not part of the per-event cost
    int base = s.appends;
    for (uint32_t i = 0; i < 5; i++)
        ring.append(rec(i + 1), 1000);
    TEST_ASSERT_EQUAL_INT(base, s.appends);
    TEST_ASSERT_FALSE(ring.takeDue(1000 + FlashAuditRing::FLUSH_MS - 1));
    TEST_ASSERT_TRUE(ring.takeDue(1000 + FlashAuditRing::FLUSH_MS));
    TEST_ASSERT_FALSE(ring.takeDue(1000 + FlashAuditRing::FLUSH_MS + 1)); // already handed over
    TEST_ASSERT_EQUAL_INT(base, s.appends);
    ring.flush();
    TEST_ASSERT_EQUAL_INT(base + 1, s.appends); // five events, one write
}

// The main loop appends; it must never be the one waiting for the flash, however many events arrive.
static void test_full_batch_is_due_at_once_but_not_written_by_append()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 64);
    ring.begin();
    for (uint32_t i = 0; i < FlashAuditRing::BATCH; i++)
        ring.append(rec(i + 1), 0);
    TEST_ASSERT_TRUE(ring.takeDue(0));
    for (uint32_t i = 0; i < FlashAuditRing::PENDING_MAX; i++)
        ring.append(rec(i + 1), 0);
    TEST_ASSERT_EQUAL_INT(0, s.appends);
    TEST_ASSERT_EQUAL_UINT32(FlashAuditRing::PENDING_MAX, ring.count());
}

// The writer task is in the middle of a flash write when the loop logs an event and the panel reads the log.
static void test_append_and_read_while_a_write_is_in_progress()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 64);
    ring.begin();
    ring.append(rec(1), 0);
    ring.append(rec(2), 0);
    int calls = 0;
    size_t seen = 0;
    AuditRecord newest, oldest;
    s.duringAppend = [&] {
        if (++calls != 2) // 1 = segment header, 2 = the records
            return;
        ring.append(rec(3), 0);
        seen = ring.count();
        ring.at(0, newest);
        ring.at(2, oldest);
    };
    TEST_ASSERT_TRUE(ring.flush());
    TEST_ASSERT_EQUAL_UINT32(3, seen); // neither missing nor counted twice
    TEST_ASSERT_EQUAL_UINT32(3, newest.tsSecs);
    TEST_ASSERT_EQUAL_UINT32(1, oldest.tsSecs);
    AuditRecord g;
    TEST_ASSERT_EQUAL_UINT32(3, ring.count());
    for (uint32_t i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(ring.at(i, g));
        TEST_ASSERT_EQUAL_UINT32(3 - i, g.tsSecs);
    }
}

// Overflow during a write drops the oldest record that is not being written, so the commit stays aligned.
static void test_overflow_during_a_write_keeps_the_newest()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 256);
    ring.begin();
    ring.append(rec(1), 0);
    bool once = false;
    s.duringAppend = [&] {
        if (s.appends != 2 || once)
            return;
        once = true;
        for (uint32_t i = 0; i < FlashAuditRing::PENDING_MAX; i++)
            ring.append(rec(100 + i), 0);
    };
    TEST_ASSERT_TRUE(ring.flush());
    AuditRecord g;
    TEST_ASSERT_EQUAL_UINT32(FlashAuditRing::PENDING_MAX, ring.count());
    TEST_ASSERT_TRUE(ring.at(0, g));
    TEST_ASSERT_EQUAL_UINT32(100 + FlashAuditRing::PENDING_MAX - 1, g.tsSecs);
    TEST_ASSERT_TRUE(ring.at(ring.count() - 1, g));
    TEST_ASSERT_EQUAL_UINT32(1, g.tsSecs);
}

static void test_rotation_drops_only_the_oldest_segment()
{
    MemSegments s(3);
    FlashAuditRing ring(s, 4); // 3 x 4
    ring.begin();
    for (uint32_t i = 1; i <= 13; i++) {
        ring.append(rec(i), 0);
        ring.flush();
    }
    TEST_ASSERT_EQUAL_UINT32(9, ring.count()); // 5..13
    AuditRecord g;
    ring.at(0, g);
    TEST_ASSERT_EQUAL_UINT32(13, g.tsSecs);
    ring.at(8, g);
    TEST_ASSERT_EQUAL_UINT32(5, g.tsSecs);
}

static void test_batch_larger_than_segment_room_is_split()
{
    MemSegments s(3);
    FlashAuditRing ring(s, 4);
    ring.begin();
    for (uint32_t i = 1; i <= 6; i++)
        ring.append(rec(i), 0);
    ring.flush();
    AuditRecord g;
    for (uint32_t i = 0; i < 6; i++) {
        TEST_ASSERT_TRUE(ring.at(i, g));
        TEST_ASSERT_EQUAL_UINT32(6 - i, g.tsSecs);
    }
}

static void test_history_survives_reopen_after_rotation()
{
    MemSegments s(3);
    {
        FlashAuditRing ring(s, 4);
        ring.begin();
        for (uint32_t i = 1; i <= 14; i++)
            ring.append(rec(i), 0);
        ring.flush();
    }
    FlashAuditRing ring2(s, 4);
    ring2.begin();
    TEST_ASSERT_EQUAL_UINT32(10, ring2.count()); // 5..14
    AuditRecord g;
    ring2.at(0, g);
    TEST_ASSERT_EQUAL_UINT32(14, g.tsSecs);
    ring2.at(9, g);
    TEST_ASSERT_EQUAL_UINT32(5, g.tsSecs);
    ring2.append(rec(15), 0);
    ring2.flush();
    ring2.at(0, g);
    TEST_ASSERT_EQUAL_UINT32(15, g.tsSecs);
}

// Power loss can leave a segment that ends in the middle of a record.
static void test_torn_tail_is_ignored_and_not_appended_to()
{
    MemSegments s(3);
    {
        FlashAuditRing ring(s, 4);
        ring.begin();
        ring.append(rec(1), 0);
        ring.append(rec(2), 0);
        ring.flush();
    }
    s.segs[0].resize(s.segs[0].size() - 5);
    FlashAuditRing ring2(s, 4);
    ring2.begin();
    TEST_ASSERT_EQUAL_UINT32(1, ring2.count());
    ring2.append(rec(3), 0);
    ring2.flush();
    AuditRecord g;
    ring2.at(0, g);
    TEST_ASSERT_EQUAL_UINT32(3, g.tsSecs);
    ring2.at(1, g);
    TEST_ASSERT_EQUAL_UINT32(1, g.tsSecs);
}

static void test_garbage_segment_is_discarded()
{
    MemSegments s(2);
    s.segs[0].assign(40, 0xA5);
    FlashAuditRing ring(s, 4);
    ring.begin();
    TEST_ASSERT_EQUAL_UINT32(0, ring.count());
    ring.append(rec(7), 0);
    ring.flush();
    FlashAuditRing ring2(s, 4);
    ring2.begin();
    TEST_ASSERT_EQUAL_UINT32(1, ring2.count());
}

static void test_flash_failure_keeps_newest_records_in_ram()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 64);
    ring.begin();
    s.failAppend = true;
    for (uint32_t i = 1; i <= FlashAuditRing::PENDING_MAX + 3; i++)
        ring.append(rec(i), 0);
    TEST_ASSERT_FALSE(ring.flush());
    TEST_ASSERT_EQUAL_UINT32(FlashAuditRing::PENDING_MAX, ring.count());
    AuditRecord g;
    ring.at(0, g);
    TEST_ASSERT_EQUAL_UINT32(FlashAuditRing::PENDING_MAX + 3, g.tsSecs);
}

static void test_clear_empties_ram_and_flash()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 4);
    ring.begin();
    ring.append(rec(1), 0);
    ring.flush();
    ring.append(rec(2), 0);
    ring.clear();
    TEST_ASSERT_EQUAL_UINT32(0, ring.count());
    FlashAuditRing ring2(s, 4);
    ring2.begin();
    TEST_ASSERT_EQUAL_UINT32(0, ring2.count());
}

static void test_csv_header_and_rows()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 4);
    ring.begin();
    AuditRecord r;
    r.tsSecs = 100;
    r.origin = 1;
    r.target = 3;
    r.node = 0xABCD;
    r.seq = 9;
    ring.append(r, 0);
    char out[512];
    size_t n = ring.toCsv(out, sizeof(out) - 1, 50);
    out[n] = 0;
    TEST_ASSERT_NOT_NULL(strstr(out, "ts,origem,acao,alvo,resultado,node,seq"));
    TEST_ASSERT_NOT_NULL(strstr(out, "100,"));
    TEST_ASSERT_EQUAL_UINT32(0, ring.toCsv(out, 10, 50)); // header does not fit
}

static void test_json_empty_and_truncated_stay_valid()
{
    MemSegments s(2);
    FlashAuditRing ring(s, 4);
    ring.begin();
    char out[64];
    size_t n = ring.toJson(out, sizeof(out) - 1, 50);
    out[n] = 0;
    TEST_ASSERT_EQUAL_STRING("[]", out);
    ring.append(rec(11), 0);
    ring.append(rec(22), 0);
    n = ring.toJson(out, sizeof(out) - 1, 50);
    out[n] = 0;
    TEST_ASSERT_EQUAL_CHAR('[', out[0]);
    TEST_ASSERT_EQUAL_CHAR(']', out[n - 1]);
}

// The cases above use RAM segments; this one goes through real files, where append mode must create the file.
static void test_history_survives_reopen_on_the_filesystem()
{
    FSCom.mkdir("/prefs");
    LittleFsSegmentStore files("/prefs/test_audit_", 3);
    FlashAuditRing ring(files, 4);
    ring.begin();
    ring.clear();
    for (uint32_t i = 1; i <= 14; i++)
        ring.append(rec(i), 0);
    TEST_ASSERT_TRUE(ring.flush());

    FlashAuditRing ring2(files, 4);
    ring2.begin();
    TEST_ASSERT_EQUAL_UINT32(10, ring2.count()); // 5..14
    AuditRecord g;
    TEST_ASSERT_TRUE(ring2.at(0, g));
    TEST_ASSERT_EQUAL_UINT32(14, g.tsSecs);
    TEST_ASSERT_TRUE(ring2.at(9, g));
    TEST_ASSERT_EQUAL_UINT32(5, g.tsSecs);
    ring2.clear();
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_newest_first_before_and_after_flush);
    RUN_TEST(test_append_does_not_touch_flash_until_flush);
    RUN_TEST(test_full_batch_is_due_at_once_but_not_written_by_append);
    RUN_TEST(test_append_and_read_while_a_write_is_in_progress);
    RUN_TEST(test_overflow_during_a_write_keeps_the_newest);
    RUN_TEST(test_rotation_drops_only_the_oldest_segment);
    RUN_TEST(test_batch_larger_than_segment_room_is_split);
    RUN_TEST(test_history_survives_reopen_after_rotation);
    RUN_TEST(test_torn_tail_is_ignored_and_not_appended_to);
    RUN_TEST(test_garbage_segment_is_discarded);
    RUN_TEST(test_flash_failure_keeps_newest_records_in_ram);
    RUN_TEST(test_clear_empties_ram_and_flash);
    RUN_TEST(test_csv_header_and_rows);
    RUN_TEST(test_json_empty_and_truncated_stay_valid);
    RUN_TEST(test_history_survives_reopen_on_the_filesystem);
    exit(UNITY_END());
}
void loop() {}
