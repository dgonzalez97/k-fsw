/*
 * Startup supervision and the supervisor outside the system workqueue.
 *
 * One scenario per image (SCENARIO, from testcase.yaml): a latched startup
 * failure and a started supervisor never walk back, so scenarios cannot share
 * an image.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/watchdog.h>
#include <kfsw/platform/time.h>
#include <kfsw/services/health.h>

static atomic_t feeds;
static atomic_t feed_fails;

static int fake_setup(const struct device *device, uint8_t options)
{
	ARG_UNUSED(device);
	ARG_UNUSED(options);
	return 0;
}

static int fake_install(const struct device *device, const struct wdt_timeout_cfg *timeout)
{
	ARG_UNUSED(device);
	ARG_UNUSED(timeout);
	return 0;
}

static int fake_feed(const struct device *device, int channel)
{
	ARG_UNUSED(device);
	ARG_UNUSED(channel);
	if (atomic_get(&feed_fails) != 0) {
		return -EIO;
	}
	atomic_inc(&feeds);
	return 0;
}

static DEVICE_API(wdt, test_api) = {
	.setup = fake_setup,
	.install_timeout = fake_install,
	.feed = fake_feed,
};

DEVICE_DT_DEFINE(DT_NODELABEL(test_watchdog), NULL, NULL, NULL, NULL, PRE_KERNEL_1,
		 CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &test_api);

#if SCENARIO == 5
/* The takeover itself fails. */
int __real_kfsw_platform_watchdog_release(void);
int __wrap_kfsw_platform_watchdog_release(void)
{
	return -EIO;
}
#endif

static void *arm_watchdog(void)
{
	zassert_ok(kfsw_platform_watchdog_init());
	zassert_ok(kfsw_platform_watchdog_start());
	return NULL;
}

static __maybe_unused struct kfsw_health_startup_status startup_status(void)
{
	struct kfsw_health_startup_status status;

	zassert_ok(kfsw_health_get_startup_status(&status));
	return status;
}

static __maybe_unused struct kfsw_health_status health_status(void)
{
	struct kfsw_health_status status;

	zassert_ok(kfsw_health_get_status(&status));
	return status;
}

static __maybe_unused enum kfsw_platform_watchdog_state watchdog_state(void)
{
	struct kfsw_platform_watchdog_info info;

	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	return info.state;
}

/* Feeds stop for good: none over several watchdog feed intervals. */
static __maybe_unused void assert_no_more_feeds(void)
{
	atomic_val_t before = atomic_get(&feeds);

	k_sleep(K_MSEC(400));
	zassert_equal(atomic_get(&feeds), before, "the watchdog was fed after starvation");
}

#if SCENARIO == 1
ZTEST(startup_supervision, test_healthy_stages_reach_runtime)
{
	struct kfsw_health_timing timing;
	struct kfsw_health_stage_sample sample;
	struct kfsw_health_component component;
	atomic_val_t before;
	uint8_t queue = UINT8_MAX;
	uint8_t early;

	/* Arguments are checked before anything starts. */
	zassert_equal(kfsw_health_startup_begin(1U, NULL, 100U), -EINVAL);
	zassert_equal(kfsw_health_startup_begin(1U, "", 100U), -EINVAL);
	zassert_equal(kfsw_health_startup_begin(1U, "a-name-far-too-long", 100U), -EINVAL);
	zassert_equal(kfsw_health_startup_begin(1U, "identity", 0U), -EINVAL);
	zassert_equal(kfsw_health_startup_next(2U, "storage", 100U), -EPERM, "not started");

	/* Silent for the 350 ms of startup: only runtime may hold it to its deadline. */
	zassert_ok(kfsw_health_register("early", 330U, &early));
	zassert_ok(kfsw_health_startup_begin(1U, "identity", 300U));
	zassert_equal(kfsw_health_startup_begin(1U, "identity", 300U), -EALREADY);
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_STARTUP);
	zassert_equal(watchdog_state(), KFSW_PLATFORM_WATCHDOG_RUNNING);

	/* The supervisor feeds through a stage that stays within its budget. */
	before = atomic_get(&feeds);
	k_sleep(K_MSEC(250));
	zassert_true(atomic_get(&feeds) > before, "nothing fed during a healthy stage");
	zassert_true(health_status().feeding);

	/* IDs only move forward; skipped IDs are disabled stages. */
	zassert_ok(kfsw_health_startup_next(4U, "params", 300U));
	zassert_equal(kfsw_health_startup_next(4U, "params", 300U), -EPERM, "repeat renews");
	zassert_equal(kfsw_health_startup_next(3U, "storage", 300U), -EPERM, "backward");
	/* The largest restored boot delay plus its allowance fits a budget. */
	zassert_ok(kfsw_health_startup_next(5U, "boot_delay", 65535U + 1000U));
	zassert_equal(startup_status().budget_ms, 66535U);
	k_sleep(K_MSEC(100));
	zassert_ok(kfsw_health_startup_next(9U, "ready", 300U));
	zassert_ok(kfsw_health_start());
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_RUNTIME);
	zassert_equal(kfsw_health_start(), -EALREADY);
	zassert_equal(kfsw_health_startup_next(10U, "late", 300U), -EPERM);

	/* The queue heartbeat is the service's own: nobody else reports for it. */
	for (uint8_t index = 0U; index < KFSW_HEALTH_MAX_COMPONENTS; index++) {
		if ((kfsw_health_get_component(index, &component) == 0) &&
		    (strcmp(component.name, KFSW_HEALTH_QUEUE_COMPONENT) == 0)) {
			queue = index;
		}
	}
	zassert_not_equal(queue, UINT8_MAX, "no system workqueue heartbeat");
	zassert_equal(kfsw_health_report(queue), -EPERM);
	zassert_equal(kfsw_health_unregister(queue), -EPERM);
	k_sleep(K_MSEC(300));
	zassert_ok(kfsw_health_get_component(queue, &component));
	zassert_true(component.reports > 3U, "the heartbeat does not run");
	zassert_false(component.overdue);
	zassert_equal(health_status().state, KFSW_HEALTH_OK);
	zassert_equal(health_status().faults, 0U, "startup time counted against a component");

	/* Timing: four stages completed, three kept, one counted as overflow. */
	zassert_ok(kfsw_health_get_timing(&timing));
	zassert_equal(timing.samples, 3U);
	zassert_equal(timing.overflow, 1U);
	zassert_true(timing.takeover_ms < CONFIG_KFSW_HEALTH_TAKEOVER_TIMEOUT_MS);
	zassert_true(timing.evaluations > 0U);
	zassert_true(timing.queue_gap_max_ms < CONFIG_KFSW_HEALTH_QUEUE_DEADLINE_MS);
	zassert_ok(kfsw_health_get_stage_sample(0U, &sample));
	zassert_equal(sample.stage_id, 1U);
	zassert_str_equal(sample.stage, "identity");
	zassert_true(sample.duration_ms >= 250U);
	zassert_ok(kfsw_health_get_stage_sample(2U, &sample));
	zassert_str_equal(sample.stage, "boot_delay");
	zassert_equal(kfsw_health_get_stage_sample(3U, &sample), -ENOENT);
}
#endif

#if SCENARIO == 2
ZTEST(startup_supervision, test_an_expired_stage_latches_and_starves)
{
	struct kfsw_health_startup_status status;

	zassert_ok(kfsw_health_startup_begin(1U, "identity", 300U));
	zassert_ok(kfsw_health_startup_next(2U, "storage", 100U));

	/* The supervisor finds the stage expired on its own. */
	k_sleep(K_MSEC(250));
	status = startup_status();
	zassert_equal(status.phase, KFSW_HEALTH_PHASE_FAILED);
	zassert_equal(status.failure, KFSW_HEALTH_STARTUP_BUDGET);
	zassert_equal(status.stage_id, 2U);
	zassert_str_equal(status.stage, "storage");
	zassert_true(status.elapsed_ms > 100U);
	zassert_equal(health_status().state, KFSW_HEALTH_FAULTED);
	zassert_false(health_status().feeding);
	zassert_str_equal(health_status().faulted_by, "storage");
	zassert_equal(watchdog_state(), KFSW_PLATFORM_WATCHDOG_STARVED);

	/* Late progress cannot clear the latch. */
	zassert_equal(kfsw_health_startup_next(3U, "params", 300U), -ETIMEDOUT);
	zassert_equal(kfsw_health_start(), -ETIMEDOUT);
	zassert_equal(kfsw_health_evaluate(), -ETIMEDOUT);
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_FAILED);
	assert_no_more_feeds();
}
#endif

#if SCENARIO == 3 || SCENARIO == 4
static K_SEM_DEFINE(unblock, 0, 1);
static struct kfsw_health_status seen_inside;

static void blocking_work(struct k_work *work)
{
	ARG_UNUSED(work);
#if SCENARIO == 3
	(void)k_sem_take(&unblock, K_FOREVER);
#else
	/* Spins without yielding: only a preemptible queue below the
	 * supervisor lets the supervisor run and see it. */
	k_busy_wait(500U * USEC_PER_MSEC);
#endif
	seen_inside = health_status();
}
static K_WORK_DEFINE(blocker, blocking_work);

static void run_queue_stall(void)
{
	zassert_ok(kfsw_health_startup_begin(1U, "identity", 5000U));
	zassert_ok(kfsw_health_start());
	k_sleep(K_MSEC(100));
	zassert_true(health_status().feeding);

	zassert_true(k_work_submit(&blocker) >= 0);
	k_sleep(K_MSEC(400));
#if SCENARIO == 3
	/* Diagnosed by name, without the queue doing anything. */
	zassert_equal(health_status().state, KFSW_HEALTH_FAULTED);
	zassert_false(health_status().feeding);
	zassert_str_equal(health_status().faulted_by, KFSW_HEALTH_QUEUE_COMPONENT);
	k_sem_give(&unblock);
#endif
	k_sleep(K_MSEC(300));
	/* Seen from inside the stalled work item, before it returned. */
	zassert_equal(seen_inside.state, KFSW_HEALTH_FAULTED);
	zassert_str_equal(seen_inside.faulted_by, KFSW_HEALTH_QUEUE_COMPONENT);
	zassert_false(seen_inside.feeding);

	/* A runtime fault recovers when the queue runs again. */
	zassert_equal(health_status().state, KFSW_HEALTH_OK);
	zassert_true(health_status().feeding);
	zassert_equal(health_status().faults, 1U);
}

ZTEST(startup_supervision, test_a_stalled_system_workqueue_is_diagnosed)
{
	run_queue_stall();
}
#endif

#if SCENARIO == 5
ZTEST(startup_supervision, test_a_failed_takeover_latches_and_starves)
{
	struct kfsw_health_startup_status status;

	zassert_equal(kfsw_health_startup_begin(1U, "identity", 1000U), -EIO);
	status = startup_status();
	zassert_equal(status.phase, KFSW_HEALTH_PHASE_FAILED);
	zassert_equal(status.failure, KFSW_HEALTH_STARTUP_TAKEOVER);
	/* No fallback feeder: the platform keep-alive is stopped as well. */
	zassert_equal(watchdog_state(), KFSW_PLATFORM_WATCHDOG_STARVED);
	zassert_equal(kfsw_health_start(), -ETIMEDOUT);
	assert_no_more_feeds();
}
#endif

#if SCENARIO == 6
ZTEST(startup_supervision, test_a_failed_feed_is_reported)
{
	struct kfsw_health_status status;
	uint32_t frozen;

	zassert_ok(kfsw_health_start());
	k_sleep(K_MSEC(100));
	status = health_status();
	zassert_true(status.feeding);

	/* The driver refuses: the error is returned, the feed is not counted and
	 * "feeding" no longer claims otherwise. */
	atomic_set(&feed_fails, 1);
	k_sleep(K_MSEC(100));
	zassert_equal(kfsw_health_evaluate(), -EIO);
	zassert_false(health_status().feeding);
	frozen = health_status().feeds;

	k_sleep(K_MSEC(150));
	zassert_equal(health_status().feeds, frozen, "a refused feed was counted");

	atomic_set(&feed_fails, 0);
	k_sleep(K_MSEC(150));
	zassert_true(health_status().feeding);
	zassert_true(health_status().feeds > frozen);
}
#endif

#if SCENARIO == 11 || SCENARIO == 12
static bool schedule_fails = true;
int __real_k_work_schedule(struct k_work_delayable *work, k_timeout_t delay);
int __wrap_k_work_schedule(struct k_work_delayable *work, k_timeout_t delay)
{
	return schedule_fails ? -EIO : __real_k_work_schedule(work, delay);
}
#endif

#if SCENARIO >= 7 && SCENARIO <= 12
ZTEST(startup_supervision, test_heartbeat_start_is_required)
{
	uint8_t handles[KFSW_HEALTH_MAX_COMPONENTS] __maybe_unused;
	uint8_t count __maybe_unused = 0U;
	int expected;

#if SCENARIO == 7 || SCENARIO == 8
	for (; count < KFSW_HEALTH_MAX_COMPONENTS; count++) {
		char name[8];

		snprintk(name, sizeof(name), "item%u", count);
		zassert_ok(kfsw_health_register(name, 10000U, &handles[count]));
	}
	expected = -ENOSPC;
#elif SCENARIO == 9 || SCENARIO == 10
	zassert_ok(kfsw_health_register(KFSW_HEALTH_QUEUE_COMPONENT, 10000U, &handles[0]));
	count = 1U;
	expected = -EEXIST;
#else
	expected = -EIO;
#endif
#if SCENARIO % 2 == 1
	zassert_equal(kfsw_health_startup_begin(1U, "identity", 1000U), expected);
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_FAILED);
	zassert_equal(startup_status().failure, KFSW_HEALTH_STARTUP_HEARTBEAT);
	zassert_equal(watchdog_state(), KFSW_PLATFORM_WATCHDOG_STARVED);
	zassert_equal(kfsw_health_start(), -ETIMEDOUT);
	assert_no_more_feeds();
#else
	zassert_equal(kfsw_health_start(), expected);
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_NONE);
	atomic_val_t before = atomic_get(&feeds);

	k_sleep(K_MSEC(150));
	zassert_true(atomic_get(&feeds) > before, "platform keep-alive was released");
	for (uint8_t index = 0U; index < count; index++) {
		zassert_ok(kfsw_health_unregister(handles[index]));
	}
#if SCENARIO == 12
	schedule_fails = false;
#endif
	zassert_ok(kfsw_health_start());
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_RUNTIME);
	zassert_equal(health_status().count, 1U, "partial heartbeat leaked");
#endif
}
#endif

#if SCENARIO == 13
ZTEST(startup_supervision, test_heartbeat_disabled)
{
	zassert_ok(kfsw_health_startup_begin(1U, "identity", 1000U));
	zassert_ok(kfsw_health_start());
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_RUNTIME);
	zassert_equal(health_status().count, 0U);
}
#endif

#if SCENARIO == 14
static struct k_work_delayable *heartbeat_work;
static atomic_t pause_heartbeat;
static K_SEM_DEFINE(heartbeat_entered, 0, 1);
static K_SEM_DEFINE(heartbeat_release, 0, 1);
static bool fail_takeover = true;
int __real_k_work_schedule(struct k_work_delayable *work, k_timeout_t delay);
int __wrap_k_work_schedule(struct k_work_delayable *work, k_timeout_t delay)
{
	if (K_TIMEOUT_EQ(delay, K_NO_WAIT)) {
		heartbeat_work = work;
		atomic_set(&pause_heartbeat, fail_takeover);
	}
	return __real_k_work_schedule(work, delay);
}
uint64_t __real_kfsw_time_monotonic_ms(void);
uint64_t __wrap_kfsw_time_monotonic_ms(void)
{
	if (heartbeat_work != NULL && k_current_get() == k_work_queue_thread_get(&k_sys_work_q) &&
	    (k_work_busy_get(&heartbeat_work->work) & K_WORK_RUNNING) != 0U &&
	    atomic_cas(&pause_heartbeat, 1, 0)) {
		k_sem_give(&heartbeat_entered);
		(void)k_sem_take(&heartbeat_release, K_FOREVER);
	}
	return __real_kfsw_time_monotonic_ms();
}
int __real_kfsw_platform_watchdog_release(void);
int __wrap_kfsw_platform_watchdog_release(void)
{
	if (fail_takeover) {
		zassert_ok(k_sem_take(&heartbeat_entered, K_SECONDS(1)));
		return -EIO;
	}
	return __real_kfsw_platform_watchdog_release();
}
ZTEST(startup_supervision, test_retry_waits_for_heartbeat_cancellation)
{
	zassert_equal(kfsw_health_start(), -EIO);
	zassert_equal(health_status().count, 0U);
	zassert_equal(kfsw_health_start(), -EBUSY);
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_NONE);
	k_sem_give(&heartbeat_release);
	for (unsigned int attempt = 0U;
	     attempt < 100U && k_work_delayable_busy_get(heartbeat_work) != 0; attempt++) {
		k_sleep(K_MSEC(1));
	}
	zassert_equal(k_work_delayable_busy_get(heartbeat_work), 0);
	fail_takeover = false;
	zassert_ok(kfsw_health_start());
	zassert_equal(startup_status().phase, KFSW_HEALTH_PHASE_RUNTIME);
	k_sleep(K_MSEC(100));
	struct kfsw_health_component component;

	zassert_ok(kfsw_health_get_component(0U, &component));
	zassert_true(component.reports > 0U);
}
#endif

ZTEST_SUITE(startup_supervision, NULL, arm_watchdog, NULL, NULL, NULL);
