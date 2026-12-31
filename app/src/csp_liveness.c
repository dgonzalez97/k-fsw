#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <kfsw/platform/time.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/health.h>
#define KFSW_LOG_MODULE KFSW_LOG_MODULE_HEALTH
#include <kfsw/services/log.h>

#include "csp_liveness.h"

#if CONFIG_KFSW_CSP_KISS_UART && !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
#include <kfsw/comms/uart.h>

static struct {
	const char *name;
	uint32_t passes;
	uint32_t last_progress_ms;
	bool advanced;
	bool stalled;
} kiss_receivers[CONFIG_CSP_UART_RX_THREAD_NUM];
static size_t kiss_count;
static uint8_t kiss_handle;

static bool watch_kiss(const struct kfsw_uart_info *info, void *context)
{
	int *result = context;

	if (!info->receiver_opened) {
		return true;
	}
	if (kiss_count == ARRAY_SIZE(kiss_receivers)) {
		*result = -ENOSPC;
		return false;
	}
	kiss_receivers[kiss_count].name = info->interface_name;
	kiss_receivers[kiss_count].passes = info->rx_passes;
	kiss_receivers[kiss_count].last_progress_ms = (uint32_t)kfsw_time_monotonic_ms();
	kiss_count++;
	return true;
}

static bool sample_kiss(const struct kfsw_uart_info *info, void *context)
{
	ARG_UNUSED(context);

	for (size_t i = 0U; i < kiss_count; i++) {
		if (strcmp(kiss_receivers[i].name, info->interface_name) != 0) {
			continue;
		}
		kiss_receivers[i].advanced =
			info->receiver_opened && info->rx_passes != kiss_receivers[i].passes;
		kiss_receivers[i].passes = info->rx_passes;
	}
	return true;
}

static void report_kiss(void)
{
	bool advanced = true;

	if (kiss_count == 0U) {
		return;
	}
	for (size_t i = 0U; i < kiss_count; i++) {
		kiss_receivers[i].advanced = false;
	}
	kfsw_uart_visit(sample_kiss, NULL);
	for (size_t i = 0U; i < kiss_count; i++) {
		if (kiss_receivers[i].advanced) {
			kiss_receivers[i].last_progress_ms = (uint32_t)kfsw_time_monotonic_ms();
			kiss_receivers[i].stalled = false;
		} else {
			advanced = false;
			if (!kiss_receivers[i].stalled &&
			    (uint32_t)((uint32_t)kfsw_time_monotonic_ms() -
				       kiss_receivers[i].last_progress_ms) >
				    CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS) {
				kfsw_log_warning("CSP receiver %s stopped advancing",
						 kiss_receivers[i].name);
				kiss_receivers[i].stalled = true;
			}
		}
	}
	if (advanced) {
		(void)kfsw_health_report(kiss_handle);
	}
}
#endif

#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
#include <kfsw/comms/uart.h>
#if CONFIG_KFSW_EVENT
#include <kfsw/services/event.h>
#endif

/* One bit for each link that was already reported. */
static uint32_t kiss_tx_reported;
static uint8_t kiss_handle;

static bool report_stopped_tx(const struct kfsw_uart_info *info, void *context)
{
	uint32_t *link = context;

	if (info->tx_last_error != 0 && (kiss_tx_reported & *link) == 0U) {
		kiss_tx_reported |= *link;
		kfsw_log_error("%s stopped sending (%d) until reboot", info->interface_name,
			       info->tx_last_error);
#if CONFIG_KFSW_EVENT
		kfsw_event_emit(KFSW_EVENT_SOURCE_HEALTH, KFSW_EVENT_HEALTH_KISS_TX_STOPPED,
				KFSW_EVENT_ERROR, info->interface_name,
				MIN(strlen(info->interface_name), KFSW_EVENT_MAX_PAYLOAD_SIZE));
#endif
	}
	*link <<= 1;
	return true;
}

static void report_kiss_tx(void)
{
	uint32_t link = 1U;

	kfsw_uart_visit(report_stopped_tx, &link);
	if (kiss_tx_reported == 0U || kfsw_health_kiss_tx_action == KFSW_HEALTH_KISS_TX_REPORT) {
		(void)kfsw_health_report(kiss_handle);
	}
}
#endif

#if CONFIG_KFSW_CSP_CAN
#include <kfsw/comms/can.h>
#if !CONFIG_ZTEST
#include <csp/drivers/can_zephyr.h>
BUILD_ASSERT(CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS > CSP_CAN_RX_IDLE_WAKE_MS +
							    CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS +
							    CONFIG_KFSW_CSP_LIVENESS_TIMEOUT_MS,
	     "CAN health deadline must cover an idle wake and a full probe cycle");
#endif

static uint8_t can_handle;
static uint32_t can_passes;
static uint32_t can_last_progress_ms;
static bool can_watched;
static bool can_stalled;
static char can_name[KFSW_CAN_INTERFACE_NAME_SIZE];

static void report_can(void)
{
	struct kfsw_can_info info;
	bool advanced;

	if (!can_watched) {
		return;
	}
	(void)kfsw_can_get_info(&info);
	advanced = info.ready && strcmp(info.interface_name, can_name) == 0 &&
		   info.rx_passes != can_passes;
	can_passes = info.rx_passes;
	if (advanced) {
		can_last_progress_ms = (uint32_t)kfsw_time_monotonic_ms();
		can_stalled = false;
		(void)kfsw_health_report(can_handle);
	} else if (!can_stalled &&
		   (uint32_t)((uint32_t)kfsw_time_monotonic_ms() - can_last_progress_ms) >
			   CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS) {
		/* Samples can be faster than CAN's idle wake. */
		kfsw_log_warning("CSP receiver %s stopped advancing", can_name);
		can_stalled = true;
	}
}
#endif

/* A loopback reply exercises the router and connection pool even on a quiet bus. */
BUILD_ASSERT(IS_ENABLED(CONFIG_KFSW_CSP) || IS_ENABLED(CONFIG_ZTEST),
	     "KFSW_CSP_LIVENESS needs KFSW_CSP");

#define LIVENESS_PAYLOAD_SIZE 1U

static uint8_t liveness_handle;
static bool registered;
static uint32_t probes;
static uint32_t failures;

static struct k_spinlock counters_lock;

static void probe_router(void)
{
	struct kfsw_csp_info info;
	uint32_t round_trip_us;
	int result;

#if CONFIG_KFSW_CSP_KISS_UART && !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
	report_kiss();
#endif
#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
	report_kiss_tx();
#endif
#if CONFIG_KFSW_CSP_CAN
	report_can();
#endif

	(void)kfsw_csp_get_info(&info);
	result = kfsw_csp_ping(info.address, CONFIG_KFSW_CSP_LIVENESS_TIMEOUT_MS,
			       LIVENESS_PAYLOAD_SIZE, &round_trip_us);
	k_spinlock_key_t key = k_spin_lock(&counters_lock);

	if (probes < UINT32_MAX) {
		probes++;
	}
	if ((result != 0) && (failures < UINT32_MAX)) {
		failures++;
	}
	k_spin_unlock(&counters_lock, key);

	if (result == 0) {
		(void)kfsw_health_report(liveness_handle);
	} else {
		kfsw_log_warning("CSP liveness probe failed (%d)", result);
	}
}

/* UART RX and the queue heartbeat must run while the ping waits for a reply. */
static void liveness_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (;;) {
		k_sleep(K_MSEC(CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS));
		probe_router();
	}
}

BUILD_ASSERT(CONFIG_KFSW_CSP_LIVENESS_PRIORITY <= K_LOWEST_APPLICATION_THREAD_PRIO,
	     "CSP liveness needs an application priority");
BUILD_ASSERT(CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS >
		     CONFIG_KFSW_CSP_LIVENESS_PERIOD_MS + CONFIG_KFSW_CSP_LIVENESS_TIMEOUT_MS,
	     "CSP liveness deadline must allow a full probe cycle");
K_THREAD_DEFINE(kfsw_liveness_thread, CONFIG_KFSW_CSP_LIVENESS_STACK_SIZE, liveness_thread, NULL,
		NULL, NULL, CONFIG_KFSW_CSP_LIVENESS_PRIORITY, 0, SYS_FOREVER_MS);

int kfsw_csp_liveness_start(void)
{
	int result;

	if (registered) {
		return -EALREADY;
	}
	result =
		kfsw_health_register("csp", CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS, &liveness_handle);
	if (result != 0) {
		return result;
	}

#if CONFIG_KFSW_CSP_KISS_UART && !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
	kiss_count = 0U;
	memset(kiss_receivers, 0, sizeof(kiss_receivers));
	kfsw_uart_visit(watch_kiss, &result);
	if (result != 0) {
		(void)kfsw_health_unregister(liveness_handle);
		return result;
	}
	if (kiss_count > 0U) {
		result = kfsw_health_register("kiss", CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS,
					      &kiss_handle);
		if (result != 0) {
			(void)kfsw_health_unregister(liveness_handle);
			return result;
		}
	}
#endif
#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
	result = kfsw_health_register("kiss", CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS, &kiss_handle);
	if (result != 0) {
		(void)kfsw_health_unregister(liveness_handle);
		return result;
	}
#endif
#if CONFIG_KFSW_CSP_CAN
	struct kfsw_can_info can_info;

	(void)kfsw_can_get_info(&can_info);
	can_watched = can_info.ready;
	can_stalled = false;
	can_passes = can_info.rx_passes;
	can_last_progress_ms = (uint32_t)kfsw_time_monotonic_ms();
	memcpy(can_name, can_info.interface_name, sizeof(can_name));
	if (can_watched) {
		result = kfsw_health_register("can", CONFIG_KFSW_CSP_LIVENESS_DEADLINE_MS,
					      &can_handle);
		if (result != 0) {
#if CONFIG_KFSW_CSP_KISS_UART && !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
			if (kiss_count > 0U) {
				(void)kfsw_health_unregister(kiss_handle);
			}
#endif
#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
			(void)kfsw_health_unregister(kiss_handle);
#endif
			(void)kfsw_health_unregister(liveness_handle);
			return result;
		}
	}
#endif
	registered = true;

	/* Reported once up front, so the first period cannot miss the deadline. */
	(void)kfsw_health_report(liveness_handle);
	k_thread_start(kfsw_liveness_thread);
	return 0;
}

void kfsw_csp_liveness_get_counters(uint32_t *probe_count, uint32_t *failure_count)
{
	k_spinlock_key_t key = k_spin_lock(&counters_lock);

	if (probe_count != NULL) {
		*probe_count = probes;
	}
	if (failure_count != NULL) {
		*failure_count = failures;
	}
	k_spin_unlock(&counters_lock, key);
}
