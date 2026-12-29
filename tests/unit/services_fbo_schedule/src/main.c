/*
 * Copyright (c) 2026 K-FSW
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/command.h>
#include <kfsw/services/fbo.h>
#include <kfsw/services/ftp.h>

/* Long enough for several ticks of the queue, so a sweep has certainly run. */
#define SWEEP_MS (4 * CONFIG_KFSW_FBO_SCHEDULE_TICK_MS)

static atomic_t handler_calls;
static int64_t utc_now;
static bool clock_set;
static int64_t mono_offset_ms;
static bool collide;
static bool advance_in_handler;
static atomic_t pause_release;
static atomic_t pause_sweep;
static K_SEM_DEFINE(sweep_paused, 0, 1);
static K_SEM_DEFINE(resume_sweep, 0, 1);
static K_SEM_DEFINE(release_paused, 0, 1);
static K_SEM_DEFINE(resume_release, 0, 1);
extern const k_tid_t kfsw_fbo_schedule_thread;
static struct k_mutex *release_mutex;

int __real_z_impl_k_sem_take(struct k_sem *sem, k_timeout_t timeout);

int __wrap_z_impl_k_sem_take(struct k_sem *sem, k_timeout_t timeout)
{
	if (k_current_get() == kfsw_fbo_schedule_thread &&
	    timeout.ticks == K_MSEC(CONFIG_KFSW_FBO_SCHEDULE_TICK_MS).ticks &&
	    atomic_cas(&pause_sweep, 1, 0)) {
		k_sem_give(&sweep_paused);
		(void)__real_z_impl_k_sem_take(&resume_sweep, K_FOREVER);
	}
	return __real_z_impl_k_sem_take(sem, timeout);
}

int __real_z_impl_k_mutex_lock(struct k_mutex *mutex, k_timeout_t timeout);

int __wrap_z_impl_k_mutex_lock(struct k_mutex *mutex, k_timeout_t timeout)
{
	if ((k_current_get() == kfsw_fbo_schedule_thread) && atomic_get(&pause_release) &&
	    (release_mutex == NULL)) {
		release_mutex = mutex;
	}
	return __real_z_impl_k_mutex_lock(mutex, timeout);
}

int __real_z_impl_k_mutex_unlock(struct k_mutex *mutex);
uint32_t __real_crc32_ieee_update(uint32_t crc, const uint8_t *data, size_t size);

int __wrap_z_impl_k_mutex_unlock(struct k_mutex *mutex)
{
	int result = __real_z_impl_k_mutex_unlock(mutex);

	if ((k_current_get() == kfsw_fbo_schedule_thread) && (mutex == release_mutex) &&
	    atomic_cas(&pause_release, 1, 0)) {
		k_sem_give(&release_paused);
		zassert_ok(k_sem_take(&resume_release, K_SECONDS(2)));
	}
	return result;
}

uint32_t __wrap_crc32_ieee_update(uint32_t crc, const uint8_t *data, size_t size)
{
	if (collide && (((size == 5U) && (memcmp(data, "count", size) == 0)) ||
			((size == 6U) && (memcmp(data, "accept", size) == 0)))) {
		return 0x12345678U;
	}
	return __real_crc32_ieee_update(crc, data, size);
}

uint64_t __real_kfsw_time_monotonic_ms(void);

uint64_t __wrap_kfsw_time_monotonic_ms(void)
{
	return __real_kfsw_time_monotonic_ms() + (uint64_t)mono_offset_ms;
}

/*
 * The queue reads the clock through this seam, not through
 * kfsw_fbo_clock_seconds: that call is made inside the same file and the
 * linker's --wrap never sees it.
 */
int __wrap_kfsw_fbo_schedule_clock_seconds(int64_t *seconds)
{
	if (!clock_set) {
		return -ENODATA;
	}
	*seconds = utc_now;
	return 0;
}

static int handler(const struct kfsw_command_arg *args, size_t count,
		   const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);

	atomic_inc(&handler_calls);
	if (advance_in_handler) {
		int64_t elapsed = kfsw_fbo_schedule_get_latency_s() + 100;

		mono_offset_ms += elapsed * MSEC_PER_SEC;
		utc_now += elapsed;
	}
	result->status = KFSW_COMMAND_OK;
	return 0;
}

/* Reports success the way reboot and golden_enter do: scheduled. */
static int accepting_handler(const struct kfsw_command_arg *args, size_t count,
			     const struct kfsw_command_source *source,
			     struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);

	atomic_inc(&handler_calls);
	result->status = KFSW_COMMAND_ACCEPTED;
	return 0;
}

static const struct kfsw_command_definition definitions[] = {
	{.id = 1, .name = "count", .handler = handler},
	{.id = 2, .name = "accept", .handler = accepting_handler},
	{.id = 3, .name = "restart", .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE, .handler = handler},
};

static const struct kfsw_command_definition_set set = {
	.commands = definitions,
	.count = ARRAY_SIZE(definitions),
};

static void *setup(void)
{
	const struct kfsw_command_definition_set *sets[] = {&set};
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

	collide = false;
	advance_in_handler = false;
	atomic_clear(&pause_release);
	(void)kfsw_fbo_schedule_clear();
	atomic_clear(&handler_calls);
	clock_set = false;
	utc_now = 0;
	mono_offset_ms = 0;
}

static void advance_ms(int64_t milliseconds)
{
	mono_offset_ms += milliseconds;
	k_sleep(K_MSEC(SWEEP_MS));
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

	zassert_ok(kfsw_fbo_schedule_get_status(&status), "the queue state could not be read");
	return status;
}

ZTEST(fbo_schedule, test_relative_entry_runs_once_its_deadline_passes)
{
	uint16_t index = UINT16_MAX;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "count", &index),
		   "a relative entry was refused");
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0, "the entry ran before its deadline");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED,
		      "the entry left the queue early");

	advance_ms(10 * MSEC_PER_SEC);
	zassert_equal(atomic_get(&handler_calls), 1, "the entry did not run after its deadline");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED,
		      "the entry did not report completion");
}

/* An accepted release is a success: marking it failed would invite the
 * operator to add it again and run the effect twice. */
ZTEST(fbo_schedule, test_an_accepted_release_completes)
{
	uint16_t index = UINT16_MAX;
	struct kfsw_fbo_schedule_status before_release = read_status();

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "accept", &index));
	advance_ms(10 * MSEC_PER_SEC);
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED,
		      "an accepted command was recorded as failed");
	zassert_equal(read_entry(index).command_status, KFSW_COMMAND_ACCEPTED);
	zassert_equal(read_status().failed, before_release.failed);
}

ZTEST(fbo_schedule, test_absolute_entry_waits_for_a_clock)
{
	uint16_t index = UINT16_MAX;

	zassert_equal(
		kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, 1800000000, 0U, "count", &index),
		-ENODATA, "an absolute entry was accepted with no clock set");
	zassert_false(read_status().clock_set, "the queue claims a clock it does not have");

	clock_set = true;
	utc_now = 1800000000;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now + 10, 0U, "count", &index),
		   "an absolute entry was refused with the clock set");
	zassert_true(read_status().clock_set, "the queue does not see the clock");

	utc_now += 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 1, "the absolute entry did not run when due");
}

ZTEST(fbo_schedule, test_a_clock_step_leaves_relative_entries_alone)
{
	uint16_t index = UINT16_MAX;

	clock_set = true;
	utc_now = 1800000000;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &index),
		   "a relative entry was refused");

	utc_now += 86400;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0, "a clock step released a relative entry");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED,
		      "a clock step changed a relative entry");
	zassert_true(read_status().clock_steps > 0U, "the step was not noticed");
}

ZTEST(fbo_schedule, test_an_entry_later_than_the_buffer_reports_overdue)
{
	uint16_t index = UINT16_MAX;
	struct kfsw_fbo_schedule_entry entry;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 1, 0U, "count", &index),
		   "a relative entry was refused");
	advance_ms((int64_t)(kfsw_fbo_schedule_get_latency_s() + 10U) * MSEC_PER_SEC);

	entry = read_entry(index);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_OVERDUE, "a late entry did not report overdue");
	zassert_equal(entry.result, -ETIME, "an overdue entry did not carry -ETIME");
	zassert_equal(atomic_get(&handler_calls), 0, "an overdue entry still ran");
	zassert_equal(read_status().overdues, 1U, "the overdue was not counted");
}

ZTEST(fbo_schedule, test_one_sweep_releases_no_more_than_the_burst)
{
	uint16_t index;

	for (unsigned int entry = 0U; entry < CONFIG_KFSW_FBO_SCHEDULE_ENTRIES; entry++) {
		zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600 + entry, 0U, "count",
						 &index));
	}
	atomic_set(&pause_sweep, 1);
	zassert_ok(k_sem_take(&sweep_paused, K_SECONDS(2)));
	zassert_equal(atomic_get(&handler_calls), 0);
	mono_offset_ms += 3605 * MSEC_PER_SEC;
	atomic_set(&pause_sweep, 1);
	k_sem_give(&resume_sweep);
	zassert_ok(k_sem_take(&sweep_paused, K_SECONDS(2)));
	int calls = atomic_get(&handler_calls);

	k_sem_give(&resume_sweep);
	zassert_equal(calls, CONFIG_KFSW_FBO_SCHEDULE_BURST);
	k_sleep(K_MSEC(10 * CONFIG_KFSW_FBO_SCHEDULE_TICK_MS));
	zassert_equal(atomic_get(&handler_calls), CONFIG_KFSW_FBO_SCHEDULE_ENTRIES);
}

ZTEST(fbo_schedule, test_selected_entry_is_running_before_unlock)
{
	uint16_t index;
	uint16_t replacement;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &index));
	mono_offset_ms += 3600 * MSEC_PER_SEC;
	release_mutex = NULL;
	atomic_set(&pause_release, 1);
	zassert_ok(k_sem_take(&release_paused, K_SECONDS(2)));
	struct kfsw_fbo_schedule_entry entry = read_entry(index);
	int cancelled = kfsw_fbo_schedule_cancel(index);
	int cleared = kfsw_fbo_schedule_clear();
	int added = kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 7200, 0U, "accept", &replacement);

	k_sem_give(&resume_release);
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(entry.status, KFSW_FBO_ENTRY_RUNNING);
	zassert_equal(cancelled, -EALREADY);
	zassert_equal(cleared, 0);
	zassert_ok(added);
	zassert_not_equal(index, replacement);
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(read_entry(replacement).status, KFSW_FBO_ENTRY_SCHEDULED);
}

ZTEST(fbo_schedule, test_hash_match_requires_matching_contents)
{
	uint16_t first;
	uint16_t second;
	uint16_t third;
	uint16_t again;

	collide = true;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &first));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "accept", &second));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 7200, 0U, "count", &third));
	zassert_equal(read_entry(first).content_hash, read_entry(second).content_hash);
	zassert_equal(read_entry(first).content_hash, read_entry(third).content_hash);
	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &again),
		      -EEXIST);
	zassert_equal(first, again);
	zassert_equal(read_status().entries, 3);
}

ZTEST(fbo_schedule, test_burst_refreshes_both_clocks_after_handler)
{
	uint16_t first;
	uint16_t relative;
	uint16_t absolute;

	if (CONFIG_KFSW_FBO_SCHEDULE_BURST < 2) {
		ztest_test_skip();
	}
	clock_set = true;
	utc_now = 1800000000LL;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &first));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3601, 0U, "accept", &relative));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now + 3601, 0U, "accept",
					 &absolute));
	advance_in_handler = true;
	utc_now += 3601;
	advance_ms(3601 * MSEC_PER_SEC);
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_entry(first).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(read_entry(relative).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(read_entry(absolute).status, KFSW_FBO_ENTRY_OVERDUE);
}

ZTEST(fbo_schedule, test_a_full_queue_changes_nothing)
{
	uint16_t index = UINT16_MAX;
	uint32_t refusals;

	for (unsigned int entry = 0U; entry < CONFIG_KFSW_FBO_SCHEDULE_ENTRIES; entry++) {
		zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600 + entry, 0U, "count",
						 &index),
			   "entry %u was refused", entry);
	}
	refusals = read_status().refusals;
	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 7200, 0U, "count", &index),
		      -ENOSPC, "the queue accepted more than its capacity");
	zassert_equal(read_status().entries, CONFIG_KFSW_FBO_SCHEDULE_ENTRIES,
		      "a refused entry changed the queue");
	zassert_equal(read_status().refusals, refusals + 1U, "the refusal was not counted");
}

/* A result nobody cleared must not stop the node from acting. */
ZTEST(fbo_schedule, test_a_full_queue_gives_up_its_oldest_result)
{
	const uint16_t last = CONFIG_KFSW_FBO_SCHEDULE_ENTRIES - 1U;
	uint16_t index;
	uint16_t taken;

	for (uint16_t entry = 0U; entry <= last; entry++) {
		zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600 + entry, 0U, "count",
						 &index));
		zassert_equal(index, entry);
	}
	/* The last slot finishes first, so it is the oldest result. */
	zassert_ok(kfsw_fbo_schedule_cancel(last));
	zassert_ok(kfsw_fbo_schedule_cancel(0U));

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 7200, 0U, "count", &taken));
	zassert_equal(taken, last, "slot %u gave way, not the oldest result", taken);
	zassert_equal(read_entry(0U).status, KFSW_FBO_ENTRY_CANCELLED);
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 7201, 0U, "count", &taken));
	zassert_equal(taken, 0U);

	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 7202, 0U, "count", &taken),
		      -ENOSPC, "an entry still waiting gave way");
	zassert_equal(read_status().scheduled, CONFIG_KFSW_FBO_SCHEDULE_ENTRIES);
}

ZTEST(fbo_schedule, test_the_same_content_re_adopts_its_slot)
{
	uint16_t first = UINT16_MAX;
	uint16_t again = UINT16_MAX;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &first),
		   "the first entry was refused");
	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &again),
		      -EEXIST, "the same content took a second slot");
	zassert_equal(again, first, "the refusal did not name the slot already holding it");
	zassert_equal(read_status().entries, 1U, "a repeated upload grew the queue");
}

ZTEST(fbo_schedule, test_cancel_never_claims_to_have_stopped_a_finished_entry)
{
	uint16_t index = UINT16_MAX;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &index),
		   "a relative entry was refused");
	zassert_ok(kfsw_fbo_schedule_cancel(index), "a scheduled entry could not be cancelled");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_CANCELLED,
		      "the entry was not marked cancelled");
	zassert_equal(kfsw_fbo_schedule_cancel(index), -EALREADY,
		      "cancelling a finished entry reported success");

	advance_ms(3600 * MSEC_PER_SEC);
	zassert_equal(atomic_get(&handler_calls), 0, "a cancelled entry still ran");
}

ZTEST(fbo_schedule, test_cancel_rejects_a_slot_that_holds_nothing)
{
	zassert_equal(kfsw_fbo_schedule_cancel(CONFIG_KFSW_FBO_SCHEDULE_ENTRIES), -ENOENT,
		      "a slot outside the queue was cancelled");
	zassert_equal(kfsw_fbo_schedule_cancel(0U), -ENOENT, "an empty slot was cancelled");
}

ZTEST(fbo_schedule, test_an_unknown_command_is_refused_while_an_operator_is_listening)
{
	uint16_t index = UINT16_MAX;

	zassert_equal(
		kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "no_such_command", &index),
		-ENOENT, "an unregistered command was scheduled");
	zassert_equal(read_status().entries, 0U, "a refused entry took a slot");
}

ZTEST(fbo_schedule, test_an_irreversible_command_for_this_node_is_refused_when_added)
{
	uint16_t index = UINT16_MAX;

	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "restart", &index),
		      -EPERM, "authority would refuse this entry when it came due");
	zassert_equal(read_status().entries, 0U, "a refused entry took a slot");
}

ZTEST(fbo_schedule, test_a_build_without_remote_commanding_refuses_another_node)
{
	uint16_t index = UINT16_MAX;

	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 1U, "count", &index),
		      -ENOTSUP, "a remote entry was accepted with no remote commanding");
	zassert_equal(read_status().entries, 0U, "a refused entry took a slot");
}

ZTEST(fbo_schedule, test_clear_empties_the_queue)
{
	uint16_t index = UINT16_MAX;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &index),
		   "a relative entry was refused");
	zassert_equal(kfsw_fbo_schedule_clear(), 1, "clear did not report the slot it dropped");
	zassert_equal(read_status().entries, 0U, "the queue still holds an entry");
}

ZTEST(fbo_schedule, test_procedure_refuses_to_run_without_initial_claim)
{
	const char *path = KFSW_FTP_STORAGE_ROOT "/" KFSW_FBO_FTP_PATH "/claim.txt";
	struct fs_file_t file;
	struct kfsw_fbo_status status;
	struct kfsw_command_claim_state state;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, "count\n", 6), 6);
	zassert_ok(fs_close(&file));
	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "other"));
	zassert_ok(kfsw_fbo_get_status(&status));
	uint32_t lines = status.lines_run;

	zassert_ok(kfsw_fbo_run("claim.txt"));
	for (unsigned int attempt = 0U; attempt < 100U; attempt++) {
		zassert_ok(kfsw_fbo_get_status(&status));
		if (!status.running) {
			break;
		}
		k_sleep(K_MSEC(10));
	}
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_ok(kfsw_command_claim_release());
	zassert_ok(fs_unlink(path));
	zassert_false(status.running);
	zassert_equal(status.last_result, -EBUSY);
	zassert_equal(status.lines_run, lines);
	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_true(state.held);
	zassert_str_equal(state.owner, "other");
	zassert_equal(state.refusals, 0U);
}

ZTEST_SUITE(fbo_schedule, NULL, setup, before, NULL, NULL);
