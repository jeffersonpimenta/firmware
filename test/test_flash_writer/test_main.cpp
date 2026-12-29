// Gateway tables used to be written from the main loop, which then sat waiting for sector erases while the
// radio and valves needed it. FlashWriter moves the write to a low-priority task. These cases pin what makes
// that safe: the caller's buffer is copied, only the newest version of a table is written, nothing is lost on
// drain() (reboot/OTA), and a failed write is retried instead of silently vanishing.
#include "Arduino.h"
#include "FSCommon.h"
#include "SPILock.h"
#include "TestUtil.h"
#include "concurrency/LockGuard.h"
#include "modules/irrigation/FlashWriter.h"
#include "modules/irrigation/LittleFsSegmentStore.h"
#include "modules/irrigation/StagedFile.h"
#include <atomic>
#include <string.h>
#include <string>
#include <thread>
#include <unity.h>
#include <vector>

struct Written {
    std::string path, data;
};
static std::vector<Written> writes;
static int failNext = 0;

static bool fakeSave(const char *path, const char *tmp, const void *buf, size_t n)
{
    (void)tmp;
    if (failNext > 0) {
        failNext--;
        return false;
    }
    writes.push_back({path, std::string((const char *)buf, n)});
    return true;
}

static bool put(FlashWriter &w, const char *path, const char *text)
{
    return w.save(path, "/t", text, strlen(text));
}

void setUp(void)
{
    writes.clear();
    failNext = 0;
}
void tearDown(void) {}

static void test_queued_save_copies_and_writes_later()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    char buf[] = "abc";
    TEST_ASSERT_TRUE(w.save("/a", "/t", buf, 3));
    memcpy(buf, "xyz", 3); // caller reuses its buffer
    TEST_ASSERT_EQUAL_UINT32(0, writes.size());
    TEST_ASSERT_EQUAL_UINT32(3, w.pendingBytes());
    TEST_ASSERT_TRUE(w.step() == FlashWriter::Step::DONE);
    TEST_ASSERT_EQUAL_STRING("abc", writes[0].data.c_str());
    TEST_ASSERT_TRUE(w.step() == FlashWriter::Step::IDLE);
    TEST_ASSERT_EQUAL_UINT32(0, w.pendingBytes());
}

static void test_only_newest_version_of_a_table_is_written()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    put(w, "/a", "one");
    put(w, "/a", "two"); // same size
    put(w, "/a", "three");
    w.drain();
    TEST_ASSERT_EQUAL_UINT32(1, writes.size());
    TEST_ASSERT_EQUAL_STRING("three", writes[0].data.c_str());
}

static void test_tables_are_written_in_request_order()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    put(w, "/a", "1");
    put(w, "/b", "2");
    put(w, "/c", "3");
    w.step();
    put(w, "/a", "4"); // must not jump ahead of /b and /c
    w.drain();
    TEST_ASSERT_EQUAL_UINT32(4, writes.size());
    TEST_ASSERT_EQUAL_STRING("/b", writes[1].path.c_str());
    TEST_ASSERT_EQUAL_STRING("/c", writes[2].path.c_str());
    TEST_ASSERT_EQUAL_STRING("4", writes[3].data.c_str());
}

static void test_failed_write_is_retried()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    failNext = 1;
    put(w, "/a", "x");
    TEST_ASSERT_TRUE(w.step() == FlashWriter::Step::FAILED);
    TEST_ASSERT_TRUE(w.drain());
    TEST_ASSERT_EQUAL_UINT32(1, writes.size());
    TEST_ASSERT_EQUAL_UINT32(0, w.lostWrites());
}

// A dead flash must not keep the reboot path spinning forever.
static void test_drain_gives_up_on_dead_flash_and_counts_the_loss()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    failNext = 1000;
    put(w, "/a", "x");
    TEST_ASSERT_FALSE(w.drain());
    TEST_ASSERT_EQUAL_UINT32(1, w.lostWrites());
    TEST_ASSERT_EQUAL_UINT32(0, w.pendingBytes());
}

static void test_newer_version_replaces_one_waiting_for_retry()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    failNext = 1;
    put(w, "/a", "old");
    w.step();
    put(w, "/a", "new");
    w.drain();
    TEST_ASSERT_EQUAL_UINT32(1, writes.size());
    TEST_ASSERT_EQUAL_STRING("new", writes[0].data.c_str());
}

static void test_full_queue_falls_back_to_writing_now()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    static char paths[FlashWriter::SLOTS + 1][8];
    for (size_t i = 0; i <= FlashWriter::SLOTS; i++) {
        snprintf(paths[i], sizeof(paths[i]), "/%u", (unsigned)i);
        TEST_ASSERT_TRUE(put(w, paths[i], "x"));
    }
    TEST_ASSERT_EQUAL_UINT32(FlashWriter::SLOTS + 1, writes.size()); // nothing dropped, order kept
    TEST_ASSERT_EQUAL_STRING(paths[FlashWriter::SLOTS], writes.back().path.c_str());
}

// Same behaviour as before the task existed: native builds, or the task could not be created.
static void test_without_a_task_saves_are_immediate_and_report_failure()
{
    FlashWriter w(fakeSave);
    TEST_ASSERT_TRUE(put(w, "/a", "x"));
    TEST_ASSERT_EQUAL_UINT32(1, writes.size());
    failNext = 1000;
    TEST_ASSERT_FALSE(put(w, "/a", "y"));
    TEST_ASSERT_EQUAL_UINT32(1, w.lostWrites()); // becomes the alert on the panel
}

static void test_empty_save_is_rejected()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    TEST_ASSERT_FALSE(w.save("/a", "/t", "", 0));
}

static void test_audit_ring_is_flushed_by_the_writer()
{
    FSCom.mkdir("/prefs");
    LittleFsSegmentStore files("/prefs/test_fw_", 2);
    FlashAuditRing ring(files, 64);
    ring.begin();
    ring.clear();
    FlashWriter w(fakeSave);
    w.setQueued(true);
    w.attachRing(&ring);
    AuditRecord r;
    r.tsSecs = 5;
    ring.append(r, 0);
    w.requestRingFlush();
    TEST_ASSERT_EQUAL_UINT32(0, files.size(0));
    w.step();
    TEST_ASSERT_GREATER_THAN(FlashAuditRing::SEG_HEADER, files.size(0));
    ring.append(r, 0); // no request: drain() alone must still persist it before a reboot
    w.drain();
    FlashAuditRing again(files, 64);
    again.begin();
    TEST_ASSERT_EQUAL_UINT32(2, again.count());
    ring.clear();
}

// Producer and writer on different threads, real files: the last version saved is the one on flash.
static void test_concurrent_saves_end_with_the_newest_version()
{
    FSCom.mkdir("/prefs");
    FlashWriter w;
    w.setQueued(true);
    std::atomic<bool> stop{false};
    std::thread worker([&] {
        while (!stop)
            if (w.step() == FlashWriter::Step::IDLE)
                std::this_thread::yield();
    });
    uint8_t buf[900];
    for (int i = 1; i <= 200; i++) {
        memset(buf, i, sizeof(buf));
        TEST_ASSERT_TRUE(w.save("/prefs/test_fw_a.dat", "/prefs/test_fw_a.tmp", buf, 100 + i * 4));
        TEST_ASSERT_TRUE(w.save("/prefs/test_fw_b.dat", "/prefs/test_fw_b.tmp", buf, 10));
    }
    TEST_ASSERT_TRUE(w.drain());
    size_t n = stagedFileLoad("/prefs/test_fw_a.dat", "/prefs/test_fw_a.tmp", buf, sizeof(buf));
    stop = true;
    worker.join();
    TEST_ASSERT_EQUAL_UINT32(900, n);
    TEST_ASSERT_EQUAL_UINT8(200, buf[0]);
    TEST_ASSERT_EQUAL_UINT8(200, buf[899]);
    FSCom.remove("/prefs/test_fw_a.dat");
    FSCom.remove("/prefs/test_fw_b.dat");
}

// Factory reset: a table still in RAM, or a save asked before the reboot, must not bring back a file just erased.
static void test_closed_writer_writes_nothing_more()
{
    FlashWriter w(fakeSave);
    w.setQueued(true);
    put(w, "/a", "1");
    w.close();
    TEST_ASSERT_FALSE(put(w, "/b", "2"));
    w.requestRingFlush();
    TEST_ASSERT_TRUE(w.step() == FlashWriter::Step::IDLE);
    TEST_ASSERT_TRUE(w.drain()); // the reboot observer calls it
    TEST_ASSERT_EQUAL_UINT32(0, writes.size());
    TEST_ASSERT_EQUAL_size_t(0, w.pendingBytes()); // what was queued is dropped and freed
}

// The radio shares spiLock: file access must wait for it, and must not keep it afterwards.
static void test_staged_file_takes_and_releases_the_spi_lock()
{
    FSCom.mkdir("/prefs");
    std::atomic<bool> done{false};
    spiLock->lock();
    std::thread worker([&] {
        stagedFileSave("/prefs/test_fw_c.dat", "/prefs/test_fw_c.tmp", "hello", 5);
        done = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    bool finishedWhileHeld = done;
    spiLock->unlock();
    worker.join();
    TEST_ASSERT_FALSE(finishedWhileHeld);
    TEST_ASSERT_TRUE(spiLock->lock(100));
    spiLock->unlock();
    FSCom.remove("/prefs/test_fw_c.dat");
}

// Power loss while the staged copy is being written: the previous version stays valid.
static void test_torn_staged_copy_does_not_replace_the_good_file()
{
    FSCom.mkdir("/prefs");
    const char *path = "/prefs/test_fw_d.dat", *tmp = "/prefs/test_fw_d.tmp";
    TEST_ASSERT_TRUE(stagedFileSave(path, tmp, "good", 4));
    {
        auto f = FSCom.open(tmp, FILE_O_WRITE);
        f.write((const uint8_t *)"to", 2);
        f.close();
    }
    char buf[8] = {0};
    TEST_ASSERT_EQUAL_UINT32(4, stagedFileLoad(path, tmp, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("good", buf);
    FSCom.remove(path);
    FSCom.remove(tmp);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_queued_save_copies_and_writes_later);
    RUN_TEST(test_only_newest_version_of_a_table_is_written);
    RUN_TEST(test_tables_are_written_in_request_order);
    RUN_TEST(test_failed_write_is_retried);
    RUN_TEST(test_drain_gives_up_on_dead_flash_and_counts_the_loss);
    RUN_TEST(test_newer_version_replaces_one_waiting_for_retry);
    RUN_TEST(test_full_queue_falls_back_to_writing_now);
    RUN_TEST(test_without_a_task_saves_are_immediate_and_report_failure);
    RUN_TEST(test_empty_save_is_rejected);
    RUN_TEST(test_audit_ring_is_flushed_by_the_writer);
    RUN_TEST(test_concurrent_saves_end_with_the_newest_version);
    RUN_TEST(test_closed_writer_writes_nothing_more);
    RUN_TEST(test_staged_file_takes_and_releases_the_spi_lock);
    RUN_TEST(test_torn_staged_copy_does_not_replace_the_good_file);
    exit(UNITY_END());
}
void loop() {}
