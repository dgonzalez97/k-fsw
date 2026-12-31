#include <string.h>

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <kfsw/comms/csp.h>
#include <kfsw/services/fbo.h>
#include <kfsw/services/hk.h>
#include <kfsw/services/limits.h>
#include <kfsw/services/parameter.h>
#include <kfsw/services/snapshot.h>
#include <kfsw/services/table.h>

#include "fbo/fbo_internal.h"
#include "fuzz.h"
#include "hk/hk_internal.h"
#include "journal/journal_store.h"

/* Files the node reads back, damaged and given to the code that loads them. */

#define CRC_NONE UINT32_MAX
#define CRC_LAST (UINT32_MAX - 1U)

static uint8_t original[4096];
static uint8_t damaged[4096];

static size_t read_file(const char *path)
{
	struct fs_file_t file;
	ssize_t size;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, path, FS_O_READ), "%s", path);
	size = fs_read(&file, original, sizeof(original));
	(void)fs_close(&file);
	zassert_true(size > 0, "%s: %d", path, (int)size);
	return (size_t)size;
}

/* A checksum that fits, or the loader would stop at it every time. */
static void repair(size_t size, uint32_t crc)
{
	if (crc == CRC_LAST && size >= 4U) {
		sys_put_be32(crc32_ieee(damaged, size - 4U), &damaged[size - 4U]);
	} else if (crc < CRC_LAST && size >= crc + 4U) {
		sys_put_be32(0U, &damaged[crc]);
		sys_put_be32(crc32_ieee(damaged, size), &damaged[crc]);
	}
}

static void damage(const char *path, size_t size, uint32_t crc, int (*load)(void))
{
	char temporary[64];
	uint32_t accepted = 0U;

	(void)snprintf(temporary, sizeof(temporary), "%s~", path);
	for (uint32_t round = 0U; round < CONFIG_KFSW_FUZZ_FILES * fuzz_scale; round++) {
		size_t changed;

		memcpy(damaged, original, size);
		changed = fuzz_mutate(damaged, size, MIN(size + 200U, sizeof(damaged)));
		if (!fuzz_one_in(8U)) {
			repair(changed, crc);
		}
		fuzz_note(path, damaged, changed);
		zassert_ok(kfsw_snapshot_write(path, temporary, damaged, changed));
		if (load() == 0) {
			accepted++;
		}
	}
	/* The original still loads after all of that. */
	zassert_ok(kfsw_snapshot_write(path, temporary, original, size));
	zassert_ok(load(), "%s no longer loads", path);
	TC_PRINT("%s: %u of %u damaged files accepted\n", path, accepted,
		 (uint32_t)CONFIG_KFSW_FUZZ_FILES * fuzz_scale);
}

static int load_table(void)
{
	struct kfsw_table_report report;
	int result = kfsw_table_load("/kfsw/ftp/probe.tbl", &report);

	if (result == 0) {
		(void)kfsw_table_revert();
	}
	return result;
}

ZTEST(app_fuzz, test_table)
{
	for (uint8_t table = 1U; table < 40U; table++) {
		uint16_t entries = 0U;

		if (kfsw_table_dump(table, "/kfsw/ftp/probe.tbl", &entries) != 0 || entries == 0U) {
			continue;
		}
		damage("/kfsw/ftp/probe.tbl", read_file("/kfsw/ftp/probe.tbl"), 16U, load_table);
	}
	(void)kfsw_param_restore_defaults();
}

ZTEST(app_fuzz, test_parameter_snapshot)
{
	zassert_ok(kfsw_param_persist_save());
	damage("/kfsw/params/parameters.dat", read_file("/kfsw/params/parameters.dat"), 16U,
	       kfsw_param_persist_load);
	(void)kfsw_param_restore_defaults();
}

ZTEST(app_fuzz, test_housekeeping_reports)
{
	const struct kfsw_hk_entry entries[] = {
		{.param_id = fuzz_parameter_id()}, {.param_id = 0x0100U}, {.param_id = 0x0300U}};

	zassert_ok(kfsw_hk_define(0U, entries, ARRAY_SIZE(entries)));
	zassert_ok(kfsw_hk_define(1U, &entries[1], 2U));
	zassert_ok(kfsw_hk_save());
	damage("/kfsw/hk/reports.dat", read_file("/kfsw/hk/reports.dat"), 8U, kfsw_hk_persist_load);
}

ZTEST(app_fuzz, test_schedule)
{
	const struct kfsw_csp_clock now = {.seconds = 1800000000};
	uint16_t index;

	/* The requests before this may have changed the time. */
	zassert_ok(kfsw_csp_clock_set(&now));
	(void)kfsw_fbo_schedule_clear();
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, 4000000000LL, 0U, "noop", &index));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, 4000000100LL, 5U, "event_tail 1",
					 &index));
	damage("/kfsw" KFSW_FBO_SCHEDULE_FILE, read_file("/kfsw" KFSW_FBO_SCHEDULE_FILE), CRC_LAST,
	       kfsw_fbo_schedule_reload);
	(void)kfsw_fbo_schedule_clear();
}

static int load_journal(void)
{
	static struct kfsw_journal_store store;

	return kfsw_journal_store_open(&store);
}

ZTEST(app_fuzz, test_journal)
{
	size_t size = read_file(KFSW_JOURNAL_PATH);

	damage(KFSW_JOURNAL_PATH, size, CRC_NONE, load_journal);
}

static int load_limits(void)
{
	int result = kfsw_limits_load("probe.txt");

	/* A sweep reads whatever rules came out of it. */
	(void)kfsw_limits_sweep();
	return result;
}

ZTEST(app_fuzz, test_limits)
{
	static const char text[] = "# comment\n"
				   "tm_uptime_s > 4000000000 3 0 noop\n"
				   "board_node_id == 99 1 0 event_tail 1\n"
				   "csp_tx_packets != 7 2 7 fbo_run probe.txt\n";

	(void)fs_mkdir("/kfsw/ftp/limits");
	memcpy(original, text, sizeof(text) - 1U);
	damage("/kfsw/ftp/limits/probe.txt", sizeof(text) - 1U, CRC_NONE, load_limits);
}

static int run_procedure(void)
{
	struct kfsw_fbo_status status;
	int result = kfsw_fbo_run("probe.txt");

	for (int wait = 0; wait < 400; wait++) {
		k_sleep(K_MSEC(10));
		zassert_ok(kfsw_fbo_get_status(&status));
		if (!status.running) {
			break;
		}
		if (wait == 20) {
			(void)kfsw_fbo_stop();
		}
	}
	zassert_false(status.running, "the procedure did not stop");
	return result;
}

ZTEST(app_fuzz, test_procedure)
{
	static const char text[] = "# comment\n"
				   "on-error continue\n"
				   "noop\n"
				   "if-event 1 2 skip\n"
				   "event_tail 1\n"
				   "hk_define 1 1:0\n"
				   "concurrency exclusive\n"
				   "wait 0\n"
				   "wait-until 1000 1\n";

	(void)fs_mkdir("/kfsw/ftp/procedures");
	memcpy(original, text, sizeof(text) - 1U);
	damage("/kfsw/ftp/procedures/probe.txt", sizeof(text) - 1U, CRC_NONE, run_procedure);
}
