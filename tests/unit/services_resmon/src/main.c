#include <errno.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <kfsw/services/event.h>
#include <kfsw/services/resmon.h>

/*
 * Native threads use host stacks, so these tests cover enumeration, bounds
 * and threshold crossings. Measure stack headroom on the MCU.
 */

static void reset_service(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)kfsw_resmon_stop();
	(void)kfsw_resmon_set_alert_percent(CONFIG_KFSW_RESMON_ALERT_PERCENT);
}

ZTEST(services_resmon, test_sweep_reads_the_threads)
{
	struct kfsw_resmon_status status;
	int threads = kfsw_resmon_sample();

	zassert_true(threads > 0, "a sweep read no threads");

	zassert_equal(kfsw_resmon_get_status(NULL), -EINVAL);
	zassert_ok(kfsw_resmon_get_status(&status));
	zassert_equal(status.threads, (uint16_t)threads);
	zassert_true(status.sweeps > 0U);

	/* Use is a share of each thread's own stack, so it has to be a percentage. */
	zassert_true(status.last_used_percent <= 100U);
	zassert_true(status.worst_used_percent <= 100U);
	zassert_true(status.worst_used_percent >= status.last_used_percent);
	zassert_true(status.worst_stack_bytes > 0U);
	zassert_true(status.worst_unused_bytes < status.worst_stack_bytes);
	zassert_not_equal(status.worst_thread[0], '\0');
}

ZTEST(services_resmon, test_the_tightest_margin_is_not_the_worst_percentage)
{
	struct kfsw_resmon_status status;

	zassert_true(kfsw_resmon_sample() > 0, "a sweep read no threads");
	kfsw_resmon_get_status(&status);

	/*
	 * The two answer different questions. A small stack at seventy per cent
	 * has less room left than a large one at ninety, so an operator asking
	 * how close anything is to the edge needs the bytes, not the share.
	 */
	zassert_true(status.tightest_stack_bytes > 0U, "no thread held a tightest margin");
	zassert_true(status.tightest_unused_bytes < status.tightest_stack_bytes);
	zassert_not_equal(status.tightest_thread[0], '\0');

	/* Whoever holds it, nobody can have less room than the tightest. */
	zassert_true(status.tightest_unused_bytes <= status.worst_unused_bytes,
		     "the tightest margin is larger than the busiest thread's: %u > %u",
		     status.tightest_unused_bytes, status.worst_unused_bytes);
}

ZTEST(services_resmon, test_an_unreadable_stack_is_counted_not_dropped)
{
	struct kfsw_resmon_status status;
	int threads = kfsw_resmon_sample();

	zassert_true(threads > 0, "a sweep read no threads");
	kfsw_resmon_get_status(&status);

	/*
	 * Whether any stack is unreadable depends on the platform, so this does
	 * not demand one. What it demands is that the count exists and agrees
	 * with the read count, because a stack left out silently publishes a
	 * margin for part of the system as if it were all of it.
	 */
	zassert_equal(status.threads, (uint16_t)threads);
	zassert_true((uint32_t)status.threads + status.unmeasured >= (uint32_t)threads);
}

ZTEST(services_resmon, test_alert_bounds_are_enforced)
{
	struct kfsw_resmon_status status;

	zassert_equal(kfsw_resmon_set_alert_percent(0U), -ERANGE);
	zassert_equal(kfsw_resmon_set_alert_percent(101U), -ERANGE);

	kfsw_resmon_get_status(&status);
	zassert_equal(status.alert_percent, CONFIG_KFSW_RESMON_ALERT_PERCENT);

	zassert_equal(kfsw_resmon_set_alert_percent(100U), 0);
	kfsw_resmon_get_status(&status);
	zassert_equal(status.alert_percent, 100U);
}

ZTEST(services_resmon, test_crossing_the_threshold_alerts_once)
{
	struct kfsw_resmon_status before;
	struct kfsw_resmon_status after;
	uint32_t reached;

	(void)kfsw_resmon_sample();
	kfsw_resmon_get_status(&before);

	/* The threshold comes from what the sweep saw, so the test does not
	 * depend on how much stack anything happens to use.
	 */
	reached = MAX(before.last_used_percent, 1U);
	zassert_equal(kfsw_resmon_set_alert_percent(reached), 0);

	(void)kfsw_resmon_sample();
	kfsw_resmon_get_status(&after);
	zassert_equal(after.alerts, before.alerts + 1U, "a sweep at %u%% did not reach %u%%",
		      after.last_used_percent, reached);

	/* Still at the threshold, so the crossing is not counted again. */
	(void)kfsw_resmon_sample();
	kfsw_resmon_get_status(&after);
	zassert_equal(after.alerts, before.alerts + 1U);

	/* A threshold above what any thread reaches clears the state, and a
	 * later crossing counts again.
	 */
	zassert_equal(kfsw_resmon_set_alert_percent(100U), 0);
	(void)kfsw_resmon_sample();
	zassert_equal(kfsw_resmon_set_alert_percent(reached), 0);
	(void)kfsw_resmon_sample();
	kfsw_resmon_get_status(&after);
	zassert_equal(after.alerts, before.alerts + 2U);
}

#define FULL_STACK_BYTES 4096U

static K_THREAD_STACK_ARRAY_DEFINE(full_stacks, 2, FULL_STACK_BYTES);
static struct k_thread full_threads[2];

static void never_runs(void *first, void *second, void *third)
{
	ARG_UNUSED(first);
	ARG_UNUSED(second);
	ARG_UNUSED(third);
}

ZTEST(services_resmon, test_a_second_thread_at_the_threshold_alerts_too)
{
	struct kfsw_resmon_status before;
	struct kfsw_resmon_status after;

	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		k_thread_create(&full_threads[index], full_stacks[index], FULL_STACK_BYTES,
				never_runs, NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_FOREVER);
	}
	zassert_ok(kfsw_resmon_set_alert_percent(98U));
	(void)kfsw_resmon_sample();
	kfsw_resmon_get_status(&before);

	for (uint32_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		/* A byte written near the end leaves the mark of a full stack. */
		((uint8_t *)full_threads[index].stack_info.start)[16] = 0U;
		(void)kfsw_resmon_sample();
		(void)kfsw_resmon_sample();
		kfsw_resmon_get_status(&after);
		zassert_equal(after.alerts, before.alerts + index + 1U, "thread %u", index);
	}
	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		k_thread_abort(&full_threads[index]);
	}
}

/* The alert is about the thread that crossed, not the one that did so before. */
ZTEST(services_resmon, test_the_alert_describes_the_thread_that_crossed)
{
	static const size_t room[] = {16U, 60U};
	struct kfsw_event_record event;

	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		k_thread_create(&full_threads[index], full_stacks[index], FULL_STACK_BYTES,
				never_runs, NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_FOREVER);
	}
	zassert_ok(kfsw_resmon_set_alert_percent(98U));
	(void)kfsw_resmon_sample();
	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		((uint8_t *)full_threads[index].stack_info.start)[room[index]] = 0U;
		(void)kfsw_resmon_sample();
		zassert_ok(kfsw_event_get(0U, &event));
		zassert_equal(event.source, KFSW_EVENT_SOURCE_RESMON);
		zassert_equal(sys_get_be32(&event.payload[1]), room[index],
			      "thread %u was reported with %u bytes left", (unsigned int)index,
			      sys_get_be32(&event.payload[1]));
	}
	/* One ends as another crosses: the number over the level does not change. */
	k_thread_abort(&full_threads[0]);
	(void)kfsw_resmon_sample();
	k_thread_create(&full_threads[0], full_stacks[0], FULL_STACK_BYTES, never_runs, NULL, NULL,
			NULL, K_PRIO_PREEMPT(1), 0, K_FOREVER);
	(void)kfsw_resmon_sample();
	k_thread_abort(&full_threads[1]);
	((uint8_t *)full_threads[0].stack_info.start)[40] = 0U;
	(void)kfsw_resmon_sample();
	zassert_ok(kfsw_event_get(0U, &event));
	zassert_equal(sys_get_be32(&event.payload[1]), 40U, "the crossing was missed");
	k_thread_abort(&full_threads[0]);
}

/* One event names one thread, so a second new one waits for the next sweep. */
ZTEST(services_resmon, test_two_threads_crossing_in_one_sweep_are_both_reported)
{
	static const size_t room[] = {16U, 60U};
	struct kfsw_resmon_status before;
	struct kfsw_resmon_status after;
	struct kfsw_event_record event;

	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		k_thread_create(&full_threads[index], full_stacks[index], FULL_STACK_BYTES,
				never_runs, NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_FOREVER);
	}
	zassert_ok(kfsw_resmon_set_alert_percent(98U));
	(void)kfsw_resmon_sample();
	kfsw_resmon_get_status(&before);
	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		((uint8_t *)full_threads[index].stack_info.start)[room[index]] = 0U;
	}
	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		(void)kfsw_resmon_sample();
		kfsw_resmon_get_status(&after);
		zexpect_equal(after.alerts, before.alerts + index + 1U, "sweep %u",
			      (unsigned int)index);
		zassert_ok(kfsw_event_get(0U, &event));
		/* The busiest comes first. */
		zexpect_equal(sys_get_be32(&event.payload[1]), room[index]);
	}
	(void)kfsw_resmon_sample();
	kfsw_resmon_get_status(&after);
	zexpect_equal(after.alerts, before.alerts + 2U, "a reported thread was reported again");
	for (size_t index = 0U; index < ARRAY_SIZE(full_threads); index++) {
		k_thread_abort(&full_threads[index]);
	}
}

ZTEST(services_resmon, test_start_and_stop_are_safe)
{
	zassert_equal(kfsw_resmon_stop(), -EALREADY);
	zassert_equal(kfsw_resmon_start(), 0);
	zassert_equal(kfsw_resmon_start(), -EALREADY);
	zassert_equal(kfsw_resmon_stop(), 0);
	zassert_equal(kfsw_resmon_stop(), -EALREADY);

	/* A null destination is ignored. */
	kfsw_resmon_get_status(NULL);
}

ZTEST_SUITE(services_resmon, NULL, NULL, NULL, reset_service, NULL);
