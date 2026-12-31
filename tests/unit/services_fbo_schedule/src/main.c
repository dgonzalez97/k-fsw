/*
 * Copyright (c) 2026 K-FSW
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>

#if CONFIG_KFSW_COMMAND_CSP
#include <csp/csp.h>
#include <kfsw/comms/csp.h>
#endif
#include <kfsw/platform/storage.h>
#include <kfsw/services/command.h>
#include <kfsw/services/fbo.h>
#include <kfsw/services/ftp.h>
#include "fbo_internal.h"

/* Long enough for several ticks of the queue, so a sweep has certainly run. */
#define SWEEP_MS (4 * CONFIG_KFSW_FBO_SCHEDULE_TICK_MS)

static atomic_t handler_calls;
static int64_t utc_now;
static bool clock_set;
static int64_t mono_offset_ms;
static bool collide;
static bool advance_in_handler;
static atomic_t pause_selection;
static atomic_t pause_release;
static atomic_t pause_sweep;
static K_SEM_DEFINE(sweep_paused, 0, 1);
static K_SEM_DEFINE(resume_sweep, 0, 1);
static K_SEM_DEFINE(release_paused, 0, 1);
static K_SEM_DEFINE(resume_release, 0, 1);
extern const k_tid_t kfsw_fbo_schedule_thread;
static struct k_mutex *release_mutex;

/* Hold the command mutex while the scheduler tries to enter a handler. */
#define ADMISSION_WINDOW_MS 100
extern struct k_mutex command_lock;
static struct k_mutex *admission_mutex;
static K_SEM_DEFINE(waiting_for_handler, 0, 1);
static int64_t manual_ms;
static int32_t hold_ms;
static int32_t step_s;
static k_timeout_t admission_wait;
static atomic_t registry_pending;
static struct k_mutex *claim_mutex;
static k_tid_t identify_claim;
enum claim_point { FIRST_CLAIM, FINAL_CLAIM, AFTER_CLAIM };
static enum claim_point step_at;
static unsigned int claim_checks;
static int32_t claim_step_s;

bool __real_kfsw_command_is_initialized(void);

bool __wrap_kfsw_command_is_initialized(void)
{
	return !atomic_get(&registry_pending) && __real_kfsw_command_is_initialized();
}

#if CONFIG_KFSW_COMMAND_CSP
extern struct k_mutex command_client_lock;
static unsigned int connections;
static atomic_t router_pending;
static bool lose_utc_on_connect;

int __wrap_kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	*info = (struct kfsw_csp_info){
		.address = 1U,
		.initialized = true,
		.router_running = !atomic_get(&router_pending),
	};
	return 0;
}

csp_conn_t *__wrap_csp_connect(uint8_t priority, uint16_t node, uint8_t port, uint32_t timeout,
			       uint32_t options)
{
	ARG_UNUSED(priority);
	ARG_UNUSED(node);
	ARG_UNUSED(port);
	ARG_UNUSED(timeout);
	ARG_UNUSED(options);
	connections++;
	if (lose_utc_on_connect) {
		clock_set = false;
	}
	return NULL;
}
#endif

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
	if (k_current_get() == identify_claim) {
		claim_mutex = mutex;
		identify_claim = NULL;
	}
	if (k_current_get() == kfsw_fbo_schedule_thread && mutex == claim_mutex &&
	    claim_step_s != 0) {
		claim_checks++;
		if (step_at == FIRST_CLAIM || (step_at == FINAL_CLAIM && claim_checks == 2U)) {
			utc_now += claim_step_s;
			claim_step_s = 0;
		}
	}
	if ((k_current_get() == kfsw_fbo_schedule_thread) && (mutex == admission_mutex) &&
	    (manual_ms != 0)) {
		admission_wait = timeout;
		k_sem_give(&waiting_for_handler);
	}
	if ((k_current_get() == kfsw_fbo_schedule_thread) && atomic_cas(&pause_selection, 1, 0)) {
		k_sem_give(&release_paused);
		zassert_ok(k_sem_take(&resume_release, K_SECONDS(2)));
	}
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

	if (k_current_get() == kfsw_fbo_schedule_thread && mutex == claim_mutex &&
	    step_at == AFTER_CLAIM && claim_checks == 2U && claim_step_s != 0) {
		utc_now += claim_step_s;
		claim_step_s = 0;
	}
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
	if (manual_ms != 0) {
		return (uint64_t)manual_ms;
	}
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

static int blocking_handler(const struct kfsw_command_arg *args, size_t count,
			    const struct kfsw_command_source *source,
			    struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);

	manual_ms += (10 + kfsw_fbo_schedule_get_latency_s()) * MSEC_PER_SEC - ADMISSION_WINDOW_MS;
	utc_now += 10;
	zassert_ok(k_sem_take(&waiting_for_handler, K_SECONDS(2)));
	/* Let the scheduler pend on the real mutex before changing its clocks. */
	k_sleep(K_TICKS(1));
	manual_ms += hold_ms;
	utc_now += step_s;
	result->status = KFSW_COMMAND_OK;
	return 0;
}

static int late_handler(const struct kfsw_command_arg *args, size_t count,
			const struct kfsw_command_source *source,
			struct kfsw_command_result *result)
{
	(void)handler(args, count, source, result);
	return -ETIME;
}

static const enum kfsw_command_type pin_types[] = {KFSW_COMMAND_TYPE_TEXT};

static struct kfsw_event_record newest_in_handler;

/* A command that never returns leaves only what was recorded before it ran. */
static int witness_handler(const struct kfsw_command_arg *args, size_t count,
			   const struct kfsw_command_source *source,
			   struct kfsw_command_result *result)
{
	(void)kfsw_event_get(0U, &newest_in_handler);
	return handler(args, count, source, result);
}

static const struct kfsw_command_definition definitions[] = {
	{.id = 1, .name = "count", .handler = handler},
	{.id = 2, .name = "accept", .handler = accepting_handler},
	{.id = 3,
	 .name = "restart",
	 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE | KFSW_COMMAND_FLAG_PIN,
	 .arg_count = 1U,
	 .arg_types = pin_types,
	 .handler = handler},
	{.id = 4, .name = "block", .handler = blocking_handler},
	{.id = 5, .name = "late", .handler = late_handler},
	{.id = 6, .name = "witness", .handler = witness_handler},
};

static const struct kfsw_command_definition_set set = {
	.commands = definitions,
	.count = ARRAY_SIZE(definitions),
};

static void *setup(void)
{
	const struct kfsw_command_definition_set *sets[] = {&set, &kfsw_fbo_command_definitions};
	const struct flash_area *area;
	struct kfsw_command_claim_state state;

	zassert_ok(
		flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_storage_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
	/* Identify the private claim mutex through its public reader. */
	identify_claim = k_current_get();
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_not_null(claim_mutex);
	zassert_ok(kfsw_fbo_init());
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	collide = false;
	advance_in_handler = false;
	atomic_clear(&pause_selection);
	atomic_clear(&pause_release);
	(void)kfsw_fbo_schedule_clear();
	atomic_clear(&handler_calls);
	clock_set = false;
	utc_now = 0;
	mono_offset_ms = 0;
	manual_ms = 0;
	admission_mutex = &command_lock;
	k_sem_reset(&waiting_for_handler);
	claim_step_s = 0;
	step_at = FINAL_CLAIM;
	claim_checks = 0;
	atomic_clear(&registry_pending);
#if CONFIG_KFSW_COMMAND_CSP
	atomic_clear(&router_pending);
	connections = 0U;
	lose_utc_on_connect = false;
#endif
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

ZTEST(fbo_schedule, test_the_release_is_recorded_before_the_command_runs)
{
	struct kfsw_event_record event;
	unsigned int releases = 0U;
	uint16_t index = UINT16_MAX;

	kfsw_event_clear();
	memset(&newest_in_handler, 0, sizeof(newest_in_handler));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "witness", &index));
	advance_ms(10 * MSEC_PER_SEC);
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(newest_in_handler.source, KFSW_EVENT_SOURCE_FBO,
		      "nothing was recorded before the command");
	zassert_equal(newest_in_handler.id, KFSW_FBO_EVENT_RELEASED);
	for (uint16_t age = 0U; kfsw_event_get(age, &event) == 0; age++) {
		releases += (event.source == KFSW_EVENT_SOURCE_FBO) &&
			    (event.id == KFSW_FBO_EVENT_RELEASED);
	}
	zassert_equal(releases, 1U, "one release was recorded %u times", releases);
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
	uint32_t refusals = read_status().refusals;

	zassert_equal(
		kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, 1800000000, 0U, "count", &index),
		-ENODATA, "an absolute entry was accepted with no clock set");
	zassert_false(read_status().clock_set, "the queue claims a clock it does not have");
	zassert_equal(read_status().refusals, refusals + 1U);

	clock_set = true;
	utc_now = 1800000000;
	int64_t too_late = utc_now - kfsw_fbo_schedule_get_latency_s() - 1;

	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, too_late, 0U, "count", &index),
		      -ETIME);
	zassert_equal(read_status().refusals, refusals + 2U);
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now + 10, 0U, "count", &index),
		   "an absolute entry was refused with the clock set");
	zassert_true(read_status().clock_set, "the queue does not see the clock");

	utc_now += 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 1, "the absolute entry did not run when due");
}

ZTEST(fbo_schedule, test_absolute_command_rejects_overflow_without_clamping)
{
	struct kfsw_command_arg args[] = {
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "@9223372036854775808"},
		{.type = KFSW_COMMAND_TYPE_U32, .value.u32 = 0U},
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "count"},
	};
	struct kfsw_command_result result;

	clock_set = true;
	utc_now = 1800000000;
	zassert_equal(kfsw_command_invoke("fbo_sched_add", args, ARRAY_SIZE(args), &result),
		      -EINVAL);
	zassert_equal(result.status, KFSW_COMMAND_INVALID_ARGUMENT);
	zassert_equal(read_status().entries, 0U);
	args[0].value.text = "@9223372036854775807";
	zassert_ok(kfsw_command_invoke("fbo_sched_add", args, ARRAY_SIZE(args), &result));
	zassert_equal(read_status().next_due_utc, INT64_MAX);
}

ZTEST(fbo_schedule, test_a_distant_absolute_deadline_saturates_the_countdown)
{
	uint16_t index;

	clock_set = true;
	utc_now = 1800000000;
	int64_t due = utc_now + UINT32_MAX + 1;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, due, 0U, "count", &index));
	zassert_equal(read_entry(index).remaining_s, UINT32_MAX);
	utc_now += 2;
	zassert_equal(read_entry(index).remaining_s, UINT32_MAX - 1U);
	zassert_equal(read_status().next_due_utc, due);
}

ZTEST(fbo_schedule, test_a_clock_step_leaves_relative_entries_alone)
{
	uint16_t index = UINT16_MAX;
	uint32_t steps;

	clock_set = true;
	utc_now = 1800000000;
	k_sleep(K_MSEC(SWEEP_MS));
	steps = read_status().clock_steps;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &index),
		   "a relative entry was refused");

	utc_now += 86400;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 0, "a clock step released a relative entry");
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED,
		      "a clock step changed a relative entry");
	zassert_equal(read_status().clock_steps, steps + 1U, "the step was not counted once");
}

ZTEST(fbo_schedule, test_an_entry_later_than_the_buffer_reports_overdue)
{
	uint16_t index = UINT16_MAX;
	struct kfsw_fbo_schedule_entry entry;
	uint32_t overdues = read_status().overdues;

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 1, 0U, "count", &index),
		   "a relative entry was refused");
	advance_ms((int64_t)(kfsw_fbo_schedule_get_latency_s() + 10U) * MSEC_PER_SEC);

	entry = read_entry(index);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_OVERDUE, "a late entry did not report overdue");
	zassert_equal(entry.result, -ETIME, "an overdue entry did not carry -ETIME");
	zassert_equal(atomic_get(&handler_calls), 0, "an overdue entry still ran");
	zassert_equal(read_status().overdues, overdues + 1U, "the overdue was not counted");
}

/* Saving the queue can keep the scheduler waiting past both deadlines. */
ZTEST(fbo_schedule, test_selection_uses_clocks_after_waiting_for_the_queue)
{
	uint16_t relative;
	uint16_t absolute;
	uint16_t later;
	struct kfsw_fbo_schedule_status pending;
	uint32_t initial_latency = kfsw_fbo_schedule_get_latency_s();

	clock_set = true;
	utc_now = 1800000000;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "count", &relative));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now + 10, 0U, "accept",
					 &absolute));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 60, 0U, "count", &later));
	k_sleep(K_MSEC(SWEEP_MS));
	utc_now += 10;
	mono_offset_ms += 10 * MSEC_PER_SEC;
	atomic_set(&pause_selection, 1);
	zassert_ok(k_sem_take(&release_paused, K_SECONDS(2)));
	zassert_ok(kfsw_fbo_schedule_set_latency_s(1U));
	zassert_equal(kfsw_fbo_schedule_set_latency_s(0U), -ERANGE);
	pending = read_status();
	utc_now += 2;
	mono_offset_ms += 2 * MSEC_PER_SEC;
	k_sem_give(&resume_release);
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_ok(kfsw_fbo_schedule_set_latency_s(initial_latency));

	zassert_equal(pending.next_due_s, 0U, "a later entry hid an entry due now");
	zassert_equal(pending.latency_s, 1U);
	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(read_entry(relative).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(read_entry(absolute).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(read_entry(later).status, KFSW_FBO_ENTRY_SCHEDULED);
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

ZTEST(fbo_schedule, test_earliest_deadline_wins_within_one_second)
{
	uint16_t later;
	uint16_t earlier;

	manual_ms = 1000;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 11, 0U, "count", &later));
	manual_ms = 1001;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "accept", &earlier));
	release_mutex = NULL;
	atomic_set(&pause_release, 1);
	/* The first slot is 1 ms late. The second is 1000 ms late. */
	manual_ms = 12001;
	zassert_ok(k_sem_take(&release_paused, K_SECONDS(2)));
	struct kfsw_fbo_schedule_entry first = read_entry(earlier);
	struct kfsw_fbo_schedule_entry second = read_entry(later);

	k_sem_give(&resume_release);
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(first.status, KFSW_FBO_ENTRY_RUNNING);
	zassert_equal(second.status, KFSW_FBO_ENTRY_SCHEDULED);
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

ZTEST(fbo_schedule, test_expiry_after_unlock_prevents_dispatch)
{
	uint16_t index;
	uint32_t initial_latency = kfsw_fbo_schedule_get_latency_s();

	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 3600, 0U, "count", &index));
	mono_offset_ms += 3600 * MSEC_PER_SEC;
	release_mutex = NULL;
	atomic_set(&pause_release, 1);
	zassert_ok(k_sem_take(&release_paused, K_SECONDS(2)));
	zassert_ok(kfsw_fbo_schedule_set_latency_s(1U));
	mono_offset_ms += 2 * MSEC_PER_SEC;
	k_sem_give(&resume_release);
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_ok(kfsw_fbo_schedule_set_latency_s(initial_latency));
	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
}

static struct kfsw_fbo_schedule_entry blocked_release(enum kfsw_fbo_time_kind kind, uint16_t node,
						      int32_t elapsed_ms, int32_t utc_step)
{
	uint16_t index;
	struct kfsw_command_result result;

	manual_ms = 1000;
	hold_ms = elapsed_ms;
	step_s = utc_step;
	clock_set = true;
	utc_now = 1800000000;
	int64_t due = (kind == KFSW_FBO_TIME_RELATIVE) ? 10 : utc_now + 10;

	zassert_ok(kfsw_fbo_schedule_add(kind, due, node, "count", &index));
	if (admission_mutex != &command_lock) {
		zassert_ok(k_mutex_lock(admission_mutex, K_NO_WAIT));
	}
	zassert_ok(kfsw_command_invoke("block", NULL, 0U, &result));
	if (admission_mutex != &command_lock) {
		k_mutex_unlock(admission_mutex);
	}
	k_sleep(K_MSEC(SWEEP_MS));
	return read_entry(index);
}

ZTEST(fbo_schedule, test_blocked_admission_expires_one_ms_past_the_limit)
{
	uint32_t overdues = read_status().overdues;
	struct kfsw_event_record event;
	unsigned int expiry_events = 0U;

	kfsw_event_clear();
	struct kfsw_fbo_schedule_entry entry =
		blocked_release(KFSW_FBO_TIME_RELATIVE, 0U, ADMISSION_WINDOW_MS + 1, 0);

	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(entry.result, -ETIME);
	zassert_equal(entry.released_utc, 0);
	zassert_equal(read_status().overdues, overdues + 1U);
	zassert_equal(admission_wait.ticks, K_MSEC(ADMISSION_WINDOW_MS).ticks);
	for (uint16_t age = 0U; kfsw_event_get(age, &event) == 0; age++) {
		if (event.source == KFSW_EVENT_SOURCE_FBO) {
			/* Newest first: the overdue event has the last word. */
			zassert_true((event.id != KFSW_FBO_EVENT_RELEASED) ||
				     (expiry_events == 1U));
			expiry_events += event.id == KFSW_FBO_EVENT_OVERDUE;
		}
	}
	zassert_equal(expiry_events, 1U);
}

ZTEST(fbo_schedule, test_blocked_admission_at_the_limit_still_runs)
{
	struct kfsw_fbo_schedule_entry entry =
		blocked_release(KFSW_FBO_TIME_RELATIVE, 0U, ADMISSION_WINDOW_MS, 0);

	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_COMPLETED);
}

ZTEST(fbo_schedule, test_blocked_admission_just_inside_the_limit_ignores_utc_steps)
{
	struct kfsw_fbo_schedule_entry entry =
		blocked_release(KFSW_FBO_TIME_RELATIVE, 0U, ADMISSION_WINDOW_MS - 1, 3600);

	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(entry.released_utc, utc_now);
}

ZTEST(fbo_schedule, test_forward_step_during_admission_expires_absolute_release)
{
	int32_t step = (int32_t)kfsw_fbo_schedule_get_latency_s() + 1;
	struct kfsw_fbo_schedule_entry entry = blocked_release(KFSW_FBO_TIME_ABSOLUTE, 0U, 0, step);

	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(entry.released_utc, 0);
	zassert_equal(entry.result, -ETIME);
	zassert_equal(entry.command_status, KFSW_COMMAND_UNAVAILABLE);
#if CONFIG_KFSW_FBO_SCHEDULE_PERSIST
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_entry(entry.index).status, KFSW_FBO_ENTRY_OVERDUE);
#endif
}

ZTEST(fbo_schedule, test_backward_step_during_admission_defers_absolute_release)
{
	struct kfsw_fbo_schedule_entry entry = blocked_release(KFSW_FBO_TIME_ABSOLUTE, 0U, 0, -1);

	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_equal(entry.released_utc, 0);
#if CONFIG_KFSW_FBO_SCHEDULE_PERSIST
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_entry(entry.index).status, KFSW_FBO_ENTRY_SCHEDULED);
#endif
	utc_now++;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_entry(entry.index).status, KFSW_FBO_ENTRY_COMPLETED);
}

ZTEST(fbo_schedule, test_expiry_during_registry_startup)
{
	uint16_t index;

	clock_set = true;
	utc_now = 1800000000;
	zassert_ok(
		kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now + 10, 0U, "count", &index));
	atomic_set(&registry_pending, 1);
	utc_now += 10;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED);
	utc_now += kfsw_fbo_schedule_get_latency_s() + 1;
	k_sleep(K_MSEC(SWEEP_MS));
	atomic_clear(&registry_pending);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(atomic_get(&handler_calls), 0);
}

ZTEST(fbo_schedule, test_first_claim_wait_expires_before_exclusive_refusal)
{
	struct kfsw_command_claim_state state;
	uint16_t index;

	clock_set = true;
	utc_now = 1800000000;
	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"));
	step_at = FIRST_CLAIM;
	claim_step_s = kfsw_fbo_schedule_get_latency_s() + 1;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now, 0U, "count", &index));
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_ok(kfsw_command_claim_release());
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(state.refusals, 0U);
	zassert_equal(atomic_get(&handler_calls), 0);
}

ZTEST(fbo_schedule, test_shared_claim_counts_only_commands_that_enter_the_handler)
{
	struct kfsw_command_claim_state state;
	uint16_t index;
	int32_t latency = (int32_t)kfsw_fbo_schedule_get_latency_s();

	clock_set = true;
	utc_now = 1800000000;
	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_SHARED, "procedure"));

	claim_step_s = latency + 1;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now, 0U, "count", &index));
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_equal(state.intrusions, 0U);

	claim_checks = 0U;
	step_at = AFTER_CLAIM;
	claim_step_s = -1;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now, 0U, "count", &index));
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_equal(state.intrusions, 0U);
	zassert_equal(atomic_get(&handler_calls), 0);

	utc_now += latency + 1;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_ok(kfsw_command_claim_release());
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(state.intrusions, 1U);
	zassert_equal(atomic_get(&handler_calls), 1);
}

ZTEST(fbo_schedule, test_handler_time_error_is_a_failure_after_dispatch)
{
	uint16_t index;
	uint32_t overdues = read_status().overdues;

	advance_in_handler = true;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "late", &index));
	advance_ms(10 * MSEC_PER_SEC);
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_FAILED);
	zassert_equal(read_entry(index).command_status, KFSW_COMMAND_FAILED);
	zassert_equal(read_entry(index).result, -ETIME);
	zassert_equal(read_status().overdues, overdues);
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

	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 0U, "restart 1234", &index),
		      -EPERM, "authority would refuse this entry when it came due");
	zassert_equal(read_status().entries, 0U, "a refused entry took a slot");
}

#if CONFIG_KFSW_COMMAND_CSP
ZTEST(fbo_schedule, test_restored_remote_entries_wait_for_routing_and_still_expire)
{
	uint16_t earlier;
	uint16_t later;
	uint16_t local;
	uint32_t releases = read_status().releases;
	const int64_t due = 1800000010;

	atomic_set(&router_pending, 1);
	clock_set = true;
	utc_now = due - 10;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, due, 2U, "count", &earlier));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, due + 1, 2U, "count", &later));
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, due + 1, 1U, "count", &local));
#if CONFIG_KFSW_FBO_SCHEDULE_PERSIST
	zassert_ok(kfsw_fbo_schedule_reload());
#endif
	utc_now = due + 1;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(earlier).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_equal(read_entry(later).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_equal(read_entry(local).status, KFSW_FBO_ENTRY_COMPLETED);
	zassert_equal(atomic_get(&handler_calls), 1);
	zassert_equal(read_status().releases, releases + 1U);

	utc_now = due + kfsw_fbo_schedule_get_latency_s() + 1;
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(earlier).status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(read_entry(later).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_equal(connections, 0U);

	/* Only the later entry reaches the refusing connection stub. */
	atomic_clear(&router_pending);
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(read_entry(later).result, -ECONNREFUSED);
	zassert_equal(read_status().releases, releases + 2U);
	zassert_equal(connections, 1U);
}

ZTEST(fbo_schedule, test_lost_utc_during_failed_connect_defers_an_absolute_entry)
{
	uint16_t index;

	clock_set = true;
	utc_now = 1800000000;
	lose_utc_on_connect = true;
	zassert_ok(kfsw_fbo_schedule_add(KFSW_FBO_TIME_ABSOLUTE, utc_now, 2U, "count", &index));
	k_sleep(K_MSEC(SWEEP_MS));
	zassert_equal(connections, 1U);
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED);
	zassert_equal(read_entry(index).released_utc, 0);
#if CONFIG_KFSW_FBO_SCHEDULE_PERSIST
	zassert_ok(kfsw_fbo_schedule_reload());
	zassert_equal(read_entry(index).status, KFSW_FBO_ENTRY_SCHEDULED);
#endif
}

ZTEST(fbo_schedule, test_busy_remote_client_expires_without_opening_a_connection)
{
	admission_mutex = &command_client_lock;
	struct kfsw_fbo_schedule_entry entry =
		blocked_release(KFSW_FBO_TIME_RELATIVE, 2U, ADMISSION_WINDOW_MS + 1, 0);

	zassert_equal(admission_wait.ticks, K_MSEC(ADMISSION_WINDOW_MS).ticks);
	zassert_equal(connections, 0U);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_OVERDUE);
	zassert_equal(entry.result, -ETIME);
}

ZTEST(fbo_schedule, test_own_csp_address_uses_the_local_admission_window)
{
	struct kfsw_fbo_schedule_entry entry =
		blocked_release(KFSW_FBO_TIME_RELATIVE, 1U, ADMISSION_WINDOW_MS + 1, 0);

	zassert_equal(atomic_get(&handler_calls), 0);
	zassert_equal(entry.status, KFSW_FBO_ENTRY_OVERDUE);
}

ZTEST(fbo_schedule, test_only_unicast_destinations_can_be_scheduled)
{
	const uint16_t broadcast = KFSW_CSP_BROADCAST_ADDRESS;
	uint16_t index;

	zassert_ok(
		kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, broadcast - 1U, "count", &index));
	struct kfsw_fbo_schedule_status previous = read_status();

	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, broadcast, "count", &index),
		      -EINVAL);
	zassert_equal(
		kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, broadcast + 1U, "count", &index),
		-EINVAL);
	zassert_equal(read_status().entries, previous.entries);
	zassert_equal(read_status().hash, previous.hash);
}
#else
ZTEST(fbo_schedule, test_a_build_without_remote_commanding_refuses_another_node)
{
	uint16_t index = UINT16_MAX;

	zassert_equal(kfsw_fbo_schedule_add(KFSW_FBO_TIME_RELATIVE, 10, 1U, "count", &index),
		      -ENOTSUP, "a remote entry was accepted with no remote commanding");
	zassert_equal(read_status().entries, 0U, "a refused entry took a slot");
}
#endif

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
