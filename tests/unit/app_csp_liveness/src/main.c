#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <kfsw/comms/csp.h>
#include <kfsw/services/health.h>

#include "csp_liveness.h"

#define NODE_ADDRESS 7U
#define PROBE_WAIT_MS (3U * CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS)
#define OVERDUE_WAIT_MS                                                                            \
	(CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS + (2U * CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS))

/* What the router answers with, and what it was asked. */
static K_SEM_DEFINE(ping_entered, 0, 1);
static K_SEM_DEFINE(release_ping, 0, 1);
static K_SEM_DEFINE(work_ran, 0, 1);
static bool hold_first_ping = true;
static atomic_t ping_released;

static void signal_progress(struct k_work *work)
{
	ARG_UNUSED(work);
	k_sem_give(&work_ran);
}

static K_WORK_DEFINE(progress, signal_progress);
static int ping_result;
static uint16_t ping_node;
static uint32_t ping_timeout_ms;

int kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	*info = (struct kfsw_csp_info){
		.address = NODE_ADDRESS,
		.hostname = "test",
		.initialized = true,
		.router_running = true,
	};
	return 0;
}

int kfsw_csp_ping(uint16_t node, uint32_t timeout_ms, size_t payload_size, uint32_t *round_trip_us)
{
	ARG_UNUSED(payload_size);

	if (hold_first_ping) {
		hold_first_ping = false;
		k_sem_give(&ping_entered);
		atomic_set(&ping_released, k_sem_take(&release_ping, K_SECONDS(1)) == 0);
	}
	ping_node = node;
	ping_timeout_ms = timeout_ms;
	if (ping_result == 0 && round_trip_us != NULL) {
		*round_trip_us = 1U;
	}
	return ping_result;
}

/* The one component this suite watches, whatever index it landed on. */
static void read_probe_component(struct kfsw_health_component *component)
{
	struct kfsw_health_status status;

	zassert_ok(kfsw_health_get_status(&status));
	for (uint8_t index = 0U; index < status.count; index++) {
		zassert_ok(kfsw_health_get_component(index, component));
		if (strcmp(component->name, "csp") == 0) {
			return;
		}
	}
	zassert_unreachable("the probe did not register with health");
}

/* Health registration lasts for the image lifetime. Exercise failure and recovery in order. */
ZTEST(app_csp_liveness, test_the_probe_reports_only_while_the_router_answers)
{
	struct kfsw_health_component component;
	uint32_t probes;
	uint32_t failures;
	uint32_t reports;

	ping_result = 0;
	zassert_ok(kfsw_csp_liveness_start());
	zassert_equal(kfsw_csp_liveness_start(), -EALREADY,
		      "a second start registered the component twice");

	/* Registered and reported before the first period elapses, so a slow
	 * first probe cannot be read as a missed deadline.
	 */
	read_probe_component(&component);
	// NOLINTNEXTLINE(clang-analyzer-core.UndefinedBinaryOperatorResult) ztest aborts.
	zassert_equal(component.deadline_ms, CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS);
	zassert_true(component.reports > 0U, "the probe did not report at start");
	zassert_false(component.overdue);

	zassert_ok(k_sem_take(&ping_entered, K_MSEC(PROBE_WAIT_MS)));
	zassert_true(k_work_submit(&progress) >= 0);
	int progress_status = k_sem_take(&work_ran, K_MSEC(PROBE_WAIT_MS));

	k_sem_give(&release_ping);
	zassert_ok(progress_status, "a blocked ping stalled the system workqueue");
	k_sleep(K_MSEC(PROBE_WAIT_MS));

	kfsw_csp_liveness_get_counters(&probes, &failures);
	zassert_true(atomic_get(&ping_released), "the first ping timed out in the test stub");
	zassert_true(probes > 0U, "the probe never ran");
	zassert_equal(failures, 0U, "a probe the router answered was counted as a failure");
	zassert_equal(ping_node, NODE_ADDRESS, "the probe was not aimed at this node");
	zassert_equal(ping_timeout_ms, CONFIG_KFSW_CSP_LIVENESS_TIMEOUT_MS);

	read_probe_component(&component);
	zassert_true(component.reports > 1U, "a successful probe did not report");
	zassert_false(component.overdue);
	reports = component.reports;

	/* A router that no longer carries a packet to this node. Health must see
	 * a component that stopped reporting, which is what withholds the feed.
	 */
	ping_result = -ETIMEDOUT;
	k_sleep(K_MSEC(OVERDUE_WAIT_MS));

	kfsw_csp_liveness_get_counters(&probes, &failures);
	zassert_true(failures > 0U, "a failed probe was not counted");

	read_probe_component(&component);
	zassert_equal(component.reports, reports, "a failed probe still reported to health");
	zassert_true(component.overdue, "the deadline passed without the component going overdue");

	/* And it recovers, rather than latching a fault of its own. */
	ping_result = 0;
	k_sleep(K_MSEC(PROBE_WAIT_MS));

	read_probe_component(&component);
	zassert_true(component.reports > reports, "the probe did not resume reporting");
	zassert_false(component.overdue);
}

ZTEST_SUITE(app_csp_liveness, NULL, NULL, NULL, NULL, NULL);
