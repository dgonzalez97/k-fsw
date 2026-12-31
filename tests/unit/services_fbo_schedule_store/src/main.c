/*
 * Copyright (c) 2026 K-FSW
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/command.h>
#include <kfsw/services/fbo.h>

/*
 * The time-tagged queue across a reset. A reset is simulated by putting the
 * saved record back and reloading it, which is what the service does at boot.
 */

#define SWEEP_MS (4 * CONFIG_KFSW_FBO_SCHEDULE_TICK_MS)
#define RECORD_PATH KFSW_STORAGE_MOUNT_POINT KFSW_FBO_SCHEDULE_FILE
#define RECORD_MAX 1024U
#define START_UTC 1800000000LL

/* Internal: empty the queue and load the saved record, as at boot. */
int kfsw_fbo_schedule_reload(void);

static atomic_t handler_calls;
static int64_t utc_now;
static bool clock_set;
static int64_t mono_offset_ms;

/* What the record held while the accepting handler ran. */
static uint8_t record_during_release[RECORD_MAX];
static size_t record_during_release_size;

/* Fail writes after this many more bytes; negative never fails. */
static ssize_t write_budget = -1;
static bool rename_fails;
static int32_t step_utc_s;
static int64_t advance_mono_ms;
static bool lose_clock;
static bool fail_next_save;

uint64_t __real_kfsw_time_monotonic_ms(void);
ssize_t __real_fs_write(struct fs_file_t *file, const void *data, size_t size);
int __real_fs_rename(const char *from, const char *to);

uint64_t __wrap_kfsw_time_monotonic_ms(void)
{
	return __real_kfsw_time_monotonic_ms() + (uint64_t)mono_offset_ms;
}

int __wrap_kfsw_fbo_schedule_clock_seconds(int64_t *seconds)
{
	if (!clock_set) {
		return -ENODATA;
	}
	*seconds = utc_now;
	return 0;
}

/* A power cut part way through a write: some bytes land, then nothing. */
ssize_t __wrap_fs_write(struct fs_file_t *file, const void *data, size_t size)
{
	if (write_budget < 0) {
		return __real_fs_write(file, data, size);
	}
	if (write_budget == 0) {
		return -EIO;
	}
	size = MIN(size, (size_t)write_budget);
	write_budget -= (ssize_t)size;
	return __real_fs_write(file, data, size);
}

/* A power cut after the new copy is complete but before it replaces the old. */
int __wrap_fs_rename(const char *from, const char *to)
{
	if (rename_fails) {
		return -EIO;
	}
	/* Move the clocks once, as the RUNNING record reaches storage. */
	if (strcmp(to, RECORD_PATH) == 0) {
		utc_now += step_utc_s;
		mono_offset_ms += advance_mono_ms;
		if (lose_clock) {
			clock_set = false;
		}
		rename_fails = fail_next_save;
		step_utc_s = 0;
		advance_mono_ms = 0;
		lose_clock = false;
		fail_next_save = false;
	}
	return __real_fs_rename(from, to);
}

static size_t read_record(uint8_t *buffer, size_t size)
{
	struct fs_file_t file;
	ssize_t read;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, RECORD_PATH, FS_O_READ), "the record would not open");
	read = fs_read(&file, buffer, size);
	(void)fs_close(&file);
	zassert_true(read > 0, "the record was empty");
	return (size_t)read;
}

static void write_record(const uint8_t *buffer, size_t size)
{
	struct fs_file_t file;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, RECORD_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(__real_fs_write(&file, buffer, size), (ssize_t)size);
	zassert_ok(fs_close(&file));
}

static int handler(const struct kfsw_command_arg *args, size_t count,
		   const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);

	atomic_inc(&handler_calls);
	result->status = KFSW_COMMAND_OK;
	return 0;
}

/* Reports success the way reboot does, and keeps what was saved before it ran. */
static int accepting_handler(const struct kfsw_command_arg *args, size_t count,
			     const struct kfsw_command_source *source,
			     struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);

	atomic_inc(&handler_calls);
	record_during_release_size =
		read_record(record_during_release, sizeof(record_during_release));
	result->status = KFSW_COMMAND_ACCEPTED;
	return 0;
}

static const struct kfsw_command_definition definitions[] = {
	{.id = 1, .name = "count", .handler = handler},
	{.id = 2, .name = "accept", .handler = accepting_handler},
};

static const struct kfsw_command_definition_set set = {
	.commands = definitions,
	.count = ARRAY_SIZE(definitions),
};

static void *setup(void)
{
	const struct kfsw_command_definition_set *sets[] = {&set, &kfsw_fbo_command_definitions};
	const struct flash_area *area;

	zassert_ok(
		flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_storage_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
	zassert_ok(kfsw_fbo_init());
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	write_budget = -1;
	rename_fails = false;
	step_utc_s = 0;
	advance_mono_ms = 0;
	lose_clock = false;
	fail_next_save = false;
	(void)kfsw_fbo_schedule_clear();
	atomic_clear(&handler_calls);
	record_during_release_size = 0U;
	clock_set = true;
	utc_now = START_UTC;
	mono_offset_ms = 0;
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);

	write_budget = -1;
	rename_fails = false;
}

static struct kfsw_fbo_schedule_entry read_entry(uint16_t index)
{
	struct kfsw_fbo_schedule_entry entry;

	zassert_ok(kfsw_fbo_schedule_get_entry(index, &entry), "slot %u is empty",
		   (unsigned int)index);
	return entry;
}

static struct kfsw_fbo_schedule_status read_status(void)
{
	struct kfsw_fbo_schedule_status status;

	zassert_ok(kfsw_fbo_schedule_get_status(&status));
	return status;
}

static uint16_t add_absolute(int64_t due, const char *line)
{
	uint16_t index = UINT16_MAX;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, due, 0U, line, &index),
		   "an absolute entry was refused");
	return index;
}

ZTEST(fbo_schedule_store, test_a_scheduled_absolute_entry_comes_back_as_it_was)
{
	struct kfsw_fbo_schedule_entry saved;
	struct kfsw_fbo_schedule_entry loaded;
	uint16_t index = add_absolute(START_UTC + 3600, "count");
	uint32_t hash = read_status().hash;

	saved = read_entry(index);
	zassert_ok(kfsw_fbo_schedule_reload(), "the saved queue was not loaded");

	loaded = read_entry(index);
	zassert_equal(loaded.status, KFSW_FBO_ENTRY_SCHEDULED, "the entry changed state");
	zassert_equal(loaded.due_utc, saved.due_utc, "the entry moved in time");
	zassert_equal(loaded.content_hash, saved.content_hash, "the entry changed content");
	zassert_equal(loaded.command_id, saved.command_id);
	zassert_str_equal(loaded.line, "count");
	zassert_equal(read_status().hash, hash, "the queue no longer matches the upload");
	zassert_equal(read_status().entries, 1U);
}

ZTEST(fbo_schedule_store, test_an_empty_store_loads_an_empty_queue)
{
	(void)fs_unlink(RECORD_PATH);
	zassert_ok(kfsw_fbo_schedule_reload(), "a missing record was treated as an error");
	zassert_equal(read_status().entries, 0U);
}

static uint16_t add_relative(int64_t delay_s)
{
	uint16_t index = UINT16_MAX;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, delay_s, 0U, "count", &index),
		   "a relative entry was refused");
	return index;
}

/* A reset ends a relative entry, so nothing about one is worth a flash write. */
ZTEST(fbo_schedule_store, test_a_relative_entry_never_writes_the_record)
{
	struct fs_dirent found;
	uint16_t index;

	(void)fs_unlink(RECORD_PATH);
	index = add_relative(10);
	mono_offset_ms += 10 * MSEC_PER_SEC;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_ok(kfsw_fbo_schedule_cancel(add_relative(3600)));
	mono_offset_ms += 10 * MSEC_PER_SEC;
	index = add_relative(5);
	mono_offset_ms += (int64_t)(5U + kfsw_fbo_schedule_get_latency_s() + 1U) * MSEC_PER_SEC;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_true(kfsw_fbo_schedule_clear() > 0);
	zassert_equal(fs_stat(RECORD_PATH, &found), -ENOENT, "the record was written");

	(void)add_relative(10);
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_status().entries, 0U, "a relative entry outlived the reset");
}

/* The record holds the absolute entries and no trace of the relative ones. */
ZTEST(fbo_schedule_store, test_the_record_leaves_relative_entries_out)
{
	uint16_t relative = add_relative(3600);
	uint16_t absolute = add_absolute(START_UTC + 3600, "count");

	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_status().entries, 1U);
	zassert_equal(read_entry(absolute).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_not_equal(relative, absolute);
}

/* A finished result that gave its slot to a relative entry must not come back. */
ZTEST(fbo_schedule_store, test_a_result_replaced_by_a_relative_entry_stays_gone)
{
	uint16_t index;

	for (uint16_t entry = 0U; entry < CONFIG_KFSW_FBO_SCHEDULE_ENTRIES; entry++) {
		(void)add_absolute(START_UTC + 3600 + entry, "count");
	}
	zassert_ok(kfsw_fbo_schedule_cancel(1U));
	index = add_relative(3600);
	zassert_equal(index, 1U);
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_status().entries, CONFIG_KFSW_FBO_SCHEDULE_ENTRIES - 1U);
}

/* One pass can report an absolute entry overdue and release a relative one. */
ZTEST(fbo_schedule_store, test_an_overdue_mark_is_saved_beside_a_relative_release)
{
	uint16_t absolute = add_absolute(START_UTC + 10, "count");
	uint16_t relative = add_relative(10);

	k_sched_lock();
	utc_now = START_UTC + 10 + kfsw_fbo_schedule_get_latency_s() + 1;
	mono_offset_ms += 10 * MSEC_PER_SEC;
	k_sched_unlock();
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(relative).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(read_entry(absolute).status, KFSW_FBO_ENTRY_OVERDUE);

	/* Without a clock the pass cannot mark it again. */
	clock_set = false;
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_entry(absolute).status, KFSW_FBO_ENTRY_OVERDUE,
		      "the overdue mark was not saved");
}

/* Firmware before this one saved relative entries too. */
ZTEST(fbo_schedule_store, test_a_relative_entry_in_an_older_record_is_dropped_and_reported)
{
	uint8_t record[RECORD_MAX];
	uint16_t index = add_absolute(START_UTC + 10, "count");
	size_t size = read_record(record, sizeof(record));

	/* The kind is the second byte of the first entry, after an 8 byte header. */
	record[9] = KFSW_FBO_TIME_RELATIVE;
	sys_put_be32(crc32_ieee(record, size - sizeof(uint32_t)), &record[size - sizeof(uint32_t)]);
	write_record(record, size);
	zassert_ok(kfsw_fbo_schedule_reload());

	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_DROPPED,
		      "a relative entry outlived the reset");
	zassert_equal(read_status().dropped, 1U, "the drop was not reported");
	mono_offset_ms += 60 * MSEC_PER_SEC;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0, "a dropped entry ran");
}

ZTEST(fbo_schedule_store, test_an_absolute_entry_due_within_the_buffer_runs_once)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");

	/* Down across the deadline, back up inside the latency buffer. */
	clock_set = false;
	zassert_ok(kfsw_fbo_schedule_reload());
	utc_now = START_UTC + 10 + (kfsw_fbo_schedule_get_latency_s() / 2U);
	clock_set = true;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 1, "an entry due while down did not run");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED);

	zassert_ok(kfsw_fbo_schedule_reload());
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED,
		      "a completed entry came back as something else");
	zassert_equal(atomic_get(&handler_calls), 1, "a completed entry ran again after a reset");
}

ZTEST(fbo_schedule_store, test_an_absolute_entry_missed_beyond_the_buffer_reports_overdue)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");

	clock_set = false;
	zassert_ok(kfsw_fbo_schedule_reload());
	utc_now = START_UTC + 10 + kfsw_fbo_schedule_get_latency_s() + 100;
	clock_set = true;
	k_sleep(K_MSEC(SWEEP_MS));

	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE,
		      "a missed entry was not reported");
	zassert_equal(read_entry(index).result, -ETIME);
	zassert_equal(atomic_get(&handler_calls), 0, "a missed entry ran late");
}

ZTEST(fbo_schedule_store, test_absolute_release_expires_while_saving)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");
	uint32_t overdues = read_status().overdues;

	step_utc_s = (int32_t)kfsw_fbo_schedule_get_latency_s() + 1;
	utc_now += 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(read_status().overdues, overdues + 1U);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(read_entry(index).released_utc, 0);
	zassert_equal(read_entry(index).result, -ETIME);
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
}

ZTEST(fbo_schedule_store, test_relative_release_expires_while_saving)
{
	uint16_t index = add_relative(10);

	/* The overdue absolute entry is what this pass has to save. */
	(void)add_absolute(START_UTC + 10, "count");
	advance_mono_ms = (int64_t)kfsw_fbo_schedule_get_latency_s() * MSEC_PER_SEC + 1;
	k_sched_lock();
	utc_now = START_UTC + 10 + kfsw_fbo_schedule_get_latency_s() + 1;
	mono_offset_ms += 10 * MSEC_PER_SEC;
	k_sched_unlock();
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(read_entry(index).result, -ETIME);
}

ZTEST(fbo_schedule_store, test_release_at_latency_limit_uses_current_utc)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");

	step_utc_s = (int32_t)kfsw_fbo_schedule_get_latency_s();
	utc_now += 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(read_entry(index).released_utc, utc_now);
}

ZTEST(fbo_schedule_store, test_absolute_release_waits_again_after_clock_step_back)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");

	step_utc_s = -5;
	utc_now += 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_equal(read_entry(index).released_utc, 0);
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_entry(index).remaining_s, 5U);
	utc_now += 5;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED);
}

ZTEST(fbo_schedule_store, test_failed_deferral_cannot_replay_a_running_entry)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");

	lose_clock = true;
	fail_next_save = true;
	utc_now += 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_FAILED);
	zassert_equal(read_entry(index).result, -EIO);
	zassert_equal(read_entry(index).command_status, KFSW_COMMAND_UNAVAILABLE);
	zassert_equal(read_entry(index).released_utc, 0);
	zassert_equal(read_status().last_error, -EIO);

	rename_fails = false;
	zassert_ok(kfsw_fbo_schedule_reload());
	clock_set = true;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_FAILED);
	zassert_equal(read_entry(index).command_status, KFSW_COMMAND_OUTCOME_UNKNOWN);
	zassert_equal(atomic_get(&handler_calls), 0);
}

ZTEST(fbo_schedule_store, test_clock_loss_defers_only_the_absolute_release)
{
	uint16_t absolute = add_absolute(START_UTC + 10, "count");
	uint16_t relative;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "accept", &relative));
	lose_clock = true;
	utc_now += 11;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_false(read_status().clock_set);
	zassert_equal(read_entry(absolute).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_equal(atomic_get(&handler_calls), 0);

	mono_offset_ms += 10 * MSEC_PER_SEC;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(relative).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(read_entry(relative).released_utc, 0);
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_ok(kfsw_fbo_schedule_reload());
	clock_set = true;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(absolute).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(atomic_get(&handler_calls), 2);
}

/*
 * The reset comes while the released command is running. Its effect may have
 * happened, so after the reset it must never be released again.
 */
ZTEST(fbo_schedule_store, test_a_release_cut_by_a_reset_is_not_repeated)
{
	struct kfsw_fbo_schedule_entry entry;
	uint16_t index = add_absolute(START_UTC + 10, "accept");

	utc_now = START_UTC + 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 1, "the entry did not run");
	zassert_true(record_during_release_size > 0U, "nothing was saved before the release");

	write_record(record_during_release, record_during_release_size);
	zassert_ok(kfsw_fbo_schedule_reload());
	k_sleep(K_MSEC(SWEEP_MS));

	entry = read_entry(index);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_FAILED,
		      "a release cut by a reset was not closed");
	zassert_equal(entry.command_status, KFSW_COMMAND_OUTCOME_UNKNOWN,
		      "the outcome was claimed rather than reported unknown");
	zassert_equal(atomic_get(&handler_calls), 1, "the command was released twice");
}

/* Without a saved RUNNING state a reset could release it again, so it does not run. */
ZTEST(fbo_schedule_store, test_a_release_that_cannot_be_saved_does_not_run)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");

	write_budget = 0;
	utc_now = START_UTC + 10;
	k_sleep(K_MSEC(SWEEP_MS));
	write_budget = -1;

	zassert_equal(atomic_get(&handler_calls), 0, "a release ran with nothing saved first");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_FAILED);
	zassert_equal(read_entry(index).result, -EIO);
	zassert_equal(read_entry(index).command_status, KFSW_COMMAND_UNAVAILABLE);
	zassert_equal(read_entry(index).released_utc, 0);
}

/* A relative entry is never released from the record, so it does not need it. */
ZTEST(fbo_schedule_store, test_a_relative_entry_runs_without_storage)
{
	uint32_t failures = read_status().save_failures;
	uint16_t index = UINT16_MAX;

	write_budget = 0;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "count", &index),
		   "a relative entry needed storage");
	mono_offset_ms += 10 * MSEC_PER_SEC;
	k_sleep(K_MSEC(SWEEP_MS));
	write_budget = -1;

	zassert_equal(atomic_get(&handler_calls), 1, "a relative entry did not run");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(read_status().save_failures, failures, "a relative entry was saved");
}

/* The ground must not be told the queue is empty while the entries still wait. */
ZTEST(fbo_schedule_store, test_an_unsaved_clear_reports_failure)
{
	struct kfsw_command_result result;
	uint16_t index = add_absolute(START_UTC + 3600, "count");

	write_budget = 0;
	zassert_equal(kfsw_command_invoke("fbo_sched_clear", NULL, 0U, &result), -EIO);
	zassert_equal(result.status, KFSW_COMMAND_FAILED);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED);

	write_budget = -1;
	zassert_ok(kfsw_command_invoke("fbo_sched_clear", NULL, 0U, &result));
	zassert_equal(result.status, KFSW_COMMAND_OK);
	zassert_equal(read_status().entries, 0U);
}

/* An add that cannot be saved changes nothing, the result it would replace included. */
ZTEST(fbo_schedule_store, test_an_unsaved_add_keeps_the_old_result)
{
	uint16_t index = UINT16_MAX;

	for (uint16_t entry = 0U; entry < CONFIG_KFSW_FBO_SCHEDULE_ENTRIES; entry++) {
		(void)add_absolute(START_UTC + 3600 + entry, "count");
	}
	zassert_ok(kfsw_fbo_schedule_cancel(1U));
	write_budget = 0;
	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, START_UTC + 7200, 0U, "count",
					    &index),
		      -EIO);
	zassert_equal(read_entry(1U).status, KFSW_FBO_ENTRY_CANCELLED);
	zassert_equal(read_entry(1U).due_utc, START_UTC + 3601);

	write_budget = -1;
	zassert_equal(add_absolute(START_UTC + 7200, "count"), 1U);
}

ZTEST(fbo_schedule_store, test_a_cancel_survives_a_reset)
{
	uint16_t index = add_absolute(START_UTC + 10, "count");

	zassert_ok(kfsw_fbo_schedule_cancel(index));
	zassert_ok(kfsw_fbo_schedule_reload());
	utc_now = START_UTC + 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_CANCELLED);
	zassert_equal(atomic_get(&handler_calls), 0, "a cancelled entry ran after a reset");
}

/* A cut part way through the write leaves the old schedule, whole. */
ZTEST(fbo_schedule_store, test_a_cut_during_the_write_leaves_the_old_schedule)
{
	uint16_t first = add_absolute(START_UTC + 3600, "count");
	uint16_t second = UINT16_MAX;
	uint32_t hash = read_status().hash;

	write_budget = 20;
	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, START_UTC + 7200, 0U, "count",
					    &second),
		      -EIO, "an add that was not saved reported success");
	write_budget = -1;
	zassert_equal(read_status().entries, 1U, "an unsaved add stayed in the queue");

	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_status().entries, 1U, "the torn write reached the record");
	zassert_equal(read_status().hash, hash, "the old schedule did not come back whole");
	zassert_equal(read_entry(first).status, KFSW_FBO_ENTRY_SCHEDULED);
}

/* A cut after the new copy is written but before it replaces the old one. */
ZTEST(fbo_schedule_store, test_a_cut_before_the_replace_leaves_the_old_schedule)
{
	uint16_t index = add_absolute(START_UTC + 3600, "count");

	rename_fails = true;
	zassert_equal(kfsw_fbo_schedule_cancel(index), -EIO,
		      "a cancel that was not saved reported success");
	rename_fails = false;
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED,
		      "an unsaved cancel changed the queue");

	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED,
		      "the old schedule did not come back");
}

ZTEST(fbo_schedule_store, test_a_damaged_record_is_ignored)
{
	uint8_t record[RECORD_MAX];
	size_t size;

	(void)add_absolute(START_UTC + 10, "count");
	size = read_record(record, sizeof(record));
	record[size / 2U] ^= 0x01U;
	write_record(record, size);

	zassert_equal(kfsw_fbo_schedule_reload(), -EBADMSG, "a damaged record was accepted");
	zassert_equal(read_status().entries, 0U, "part of a damaged record was applied");
	utc_now = START_UTC + 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0);
}

ZTEST(fbo_schedule_store, test_a_truncated_record_is_ignored)
{
	uint8_t record[RECORD_MAX];
	size_t size;

	(void)add_absolute(START_UTC + 10, "count");
	size = read_record(record, sizeof(record));
	write_record(record, size - 1U);

	zassert_equal(kfsw_fbo_schedule_reload(), -EBADMSG, "a truncated record was accepted");
	zassert_equal(read_status().entries, 0U);
}

ZTEST(fbo_schedule_store, test_a_record_of_another_version_is_ignored)
{
	uint8_t record[RECORD_MAX];
	size_t size;

	(void)add_absolute(START_UTC + 10, "count");
	size = read_record(record, sizeof(record));
	/* The version follows the four magic bytes. The CRC is made good again,
	 * so it is the version that is refused. */
	record[4]++;
	sys_put_be32(crc32_ieee(record, size - sizeof(uint32_t)), &record[size - sizeof(uint32_t)]);
	write_record(record, size);

	zassert_equal(kfsw_fbo_schedule_reload(), -EBADMSG, "another version was guessed at");
	zassert_equal(read_status().entries, 0U);
}

static int add_by_command(const char *when)
{
	struct kfsw_command_result result;
	const struct kfsw_command_arg args[] = {
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = when},
		{.type = KFSW_COMMAND_TYPE_U32, .value.u32 = 0U},
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "count"},
	};

	(void)kfsw_command_invoke("fbo_sched_add", args, ARRAY_SIZE(args), &result);
	return result.status;
}

/* One sign and then digits: ++5 is a typing error, not 5. */
ZTEST(fbo_schedule_store, test_a_malformed_release_time_is_refused)
{
	const char *const malformed[] = {"++5", "@+5", "+ 5", "@-5", "+", "+5s"};

	for (size_t index = 0U; index < ARRAY_SIZE(malformed); index++) {
		zexpect_equal(add_by_command(malformed[index]), KFSW_COMMAND_INVALID_ARGUMENT,
			      "'%s' was accepted", malformed[index]);
	}
	zassert_equal(read_status().entries, 0U);
	zassert_equal(add_by_command("+5"), KFSW_COMMAND_OK);
}

ZTEST_SUITE(fbo_schedule_store, NULL, setup, before, after, NULL);
