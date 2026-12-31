#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <kfsw/comms/csp.h>
#include <kfsw/comms/uart.h>
#include <kfsw/services/event.h>
#include <kfsw/services/health.h>

#include "csp_liveness.h"

#define SAMPLE_WAIT_MS (3U * CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS)

#define OVERDUE_WAIT_MS (2U * CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS)

static int tx_error[2];

int __wrap_kfsw_platform_watchdog_release(void)
{
	return 0;
}

int __wrap_kfsw_platform_watchdog_feed(void)
{
	return 0;
}

void kfsw_uart_visit(kfsw_uart_visitor_t visitor, void *context)
{
	for (size_t i = 0U; i < ARRAY_SIZE(tx_error); i++) {
		struct kfsw_uart_info info = {
			.interface_name = i == 0U ? "KISS_1" : "KISS_2",
			.receiver_opened = true,
			.tx_last_error = tx_error[i],
		};

		if (!visitor(&info, context)) {
			break;
		}
	}
}

int kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	*info = (struct kfsw_csp_info){.address = 7U};
	return 0;
}

int kfsw_csp_ping(uint16_t node, uint32_t timeout, size_t size, uint32_t *rtt)
{
	ARG_UNUSED(node);
	ARG_UNUSED(timeout);
	ARG_UNUSED(size);
	*rtt = 1U;
	return 0;
}

static uint16_t held_events(void)
{
	struct kfsw_event_stats stats;

	zassert_ok(kfsw_event_get_stats(&stats));
	return stats.held;
}

static void expect_newest(const char *link)
{
	struct kfsw_event_record record;

	zassert_ok(kfsw_event_get(0U, &record));
	zassert_equal(record.source, KFSW_EVENT_SOURCE_HEALTH);
	zassert_equal(record.id, KFSW_EVENT_HEALTH_KISS_TX_STOPPED);
	zassert_equal(record.severity, KFSW_EVENT_ERROR);
	zassert_equal(record.payload_size, strlen(link));
	zassert_mem_equal(record.payload, link, strlen(link));
}

ZTEST(app_csp_kiss_tx, test_a_link_that_stops_sending_raises_one_event)
{
	struct kfsw_health_status status;

	kfsw_event_clear();
	zassert_ok(kfsw_csp_liveness_start());
	zassert_ok(kfsw_health_start());
	k_sleep(K_MSEC(SAMPLE_WAIT_MS));
	zassert_equal(held_events(), 0U);

	tx_error[1] = -ETIMEDOUT;
	k_sleep(K_MSEC(SAMPLE_WAIT_MS));
	zassert_equal(held_events(), 1U, "one event for one stopped link");
	expect_newest("KISS_2");

	tx_error[0] = -EIO;
	k_sleep(K_MSEC(SAMPLE_WAIT_MS));
	zassert_equal(held_events(), 2U, "each link has its own event");
	expect_newest("KISS_1");

	/* The default only reports: health keeps feeding the watchdog. */
	k_sleep(K_MSEC(OVERDUE_WAIT_MS));
	zassert_ok(kfsw_health_get_status(&status));
	zassert_equal(status.faults, 0U);
	zassert_true(status.feeding);

	kfsw_health_kiss_tx_action = KFSW_HEALTH_KISS_TX_STOP_FEED;
	k_sleep(K_MSEC(OVERDUE_WAIT_MS));
	zassert_ok(kfsw_health_get_status(&status));
	zassert_false(status.feeding);
	zassert_str_equal(status.faulted_by, "kiss");

	kfsw_health_kiss_tx_action = KFSW_HEALTH_KISS_TX_REPORT;
	k_sleep(K_MSEC(OVERDUE_WAIT_MS));
	zassert_ok(kfsw_health_get_status(&status));
	zassert_true(status.feeding);
}

ZTEST_SUITE(app_csp_kiss_tx, NULL, NULL, NULL, NULL, NULL);
