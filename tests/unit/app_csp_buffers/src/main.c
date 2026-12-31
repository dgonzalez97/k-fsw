#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/ztest.h>

#include <csp/csp_buffer.h>

#include <kfsw/comms/csp.h>
#include <kfsw/services/health.h>

#include "csp_liveness.h"

#define OVERDUE_WAIT_MS (2U * CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS)

static atomic_t feeds;

int __wrap_kfsw_platform_watchdog_release(void)
{
	return 0;
}

int __wrap_kfsw_platform_watchdog_feed(void)
{
	atomic_inc(&feeds);
	return 0;
}

/* A leak in any service ends here: no buffer is left for the whole node. */
ZTEST(app_csp_buffers, test_a_node_without_csp_buffers_stops_the_watchdog_feed)
{
	static csp_packet_t *taken[CONFIG_CSP_BUFFER_COUNT];
	struct kfsw_health_status status;
	atomic_val_t before;
	size_t count = 0U;

	zassert_ok(kfsw_csp_init());
	zassert_ok(kfsw_csp_start());
	zassert_ok(kfsw_csp_liveness_start());
	zassert_ok(kfsw_health_start());
	k_sleep(K_MSEC(OVERDUE_WAIT_MS));
	zassert_ok(kfsw_health_get_status(&status));
	zassert_true(status.feeding, "the node must be healthy first");
	zassert_true(atomic_get(&feeds) > 0);

	/* A probe in flight may hold a buffer, so ask again until none comes back. */
	for (int round = 0; round < 10; round++) {
		while (count < ARRAY_SIZE(taken) && (taken[count] = csp_buffer_get(0U)) != NULL) {
			count++;
		}
		k_sleep(K_MSEC(CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS));
	}
	/* libcsp keeps the last two for its own replies; no sender can have them. */
	zassert_equal(count, ARRAY_SIZE(taken) - CSP_BUFFER_RESERVED_COUNT);

	k_sleep(K_MSEC(OVERDUE_WAIT_MS));
	zassert_ok(kfsw_health_get_status(&status));
	zassert_false(status.feeding);
	zassert_str_equal(status.faulted_by, "csp");
	before = atomic_get(&feeds);
	k_sleep(K_MSEC(OVERDUE_WAIT_MS));
	zassert_equal(atomic_get(&feeds), before, "no feed may reach the watchdog");

	/* Buffers that come back before the reset bring the feed back. */
	while (count > 0U) {
		csp_buffer_free(taken[--count]);
	}
	k_sleep(K_MSEC(OVERDUE_WAIT_MS));
	zassert_ok(kfsw_health_get_status(&status));
	zassert_true(status.feeding);
	zassert_true(atomic_get(&feeds) > before);
}

ZTEST_SUITE(app_csp_buffers, NULL, NULL, NULL, NULL, NULL);
