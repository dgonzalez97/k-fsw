/* The start-up report after a bad previous run: no reset cause, a watchdog
 * reset, a lastwords note and, once, no hardware ID.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/hardware.h>
#include <kfsw/platform/lastwords.h>
#include <kfsw/services/boot.h>
#include <kfsw/services/boot_budget.h>
#include <kfsw/services/event.h>
#include <kfsw/services/log.h>
#include <kfsw/services/log_history.h>

static bool fail_hardware_id;
static bool watchdog_reset;

bool __wrap_kfsw_lastwords_take(struct kfsw_lastwords *record)
{
	*record = (struct kfsw_lastwords){
		.reason = KFSW_LASTWORDS_STARVED,
		.detail = 7U,
		.uptime_ms = 1234U,
		.boot_count = 9U,
	};
	return true;
}

int __wrap_kfsw_platform_get_reset_cause(uint32_t *cause)
{
	*cause = 0U;
	return -EIO;
}

bool __wrap_kfsw_platform_reset_cause_is_watchdog(uint32_t cause)
{
	ARG_UNUSED(cause);
	return watchdog_reset;
}

int __real_kfsw_platform_get_hardware_id(char *text, size_t size);
int __wrap_kfsw_platform_get_hardware_id(char *text, size_t size)
{
	if (fail_hardware_id) {
		/* A partial answer must not survive the failure. */
		text[0] = 'x';
		return -EIO;
	}
	return __real_kfsw_platform_get_hardware_id(text, size);
}

static bool logged(const char *needle)
{
	struct kfsw_log_history_window window;
	struct kfsw_log_record record;

	zassert_ok(kfsw_log_history_window(KFSW_LOG_HISTORY_MAX_READ, &window));
	for (uint16_t i = 0U; i < window.count; i++) {
		zassert_ok(kfsw_log_history_get(window.sequences[i], &record));
		if (strstr(record.text, needle) != NULL) {
			return true;
		}
	}
	return false;
}

static bool find_event(uint16_t id, struct kfsw_event_record *record)
{
	struct kfsw_event_stats stats;

	zassert_ok(kfsw_event_get_stats(&stats));
	for (uint16_t age = 0U; age < stats.held; age++) {
		zassert_ok(kfsw_event_get(age, record));
		if ((record->source == KFSW_EVENT_SOURCE_BOOT) && (record->id == id)) {
			return true;
		}
	}
	return false;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	fail_hardware_id = false;
	watchdog_reset = false;
	kfsw_event_clear();
}

ZTEST(boot_injected, test_report_without_reset_cause_or_hardware_id)
{
	struct kfsw_event_record record = {0};

	fail_hardware_id = true;
	kfsw_boot_service_start();

	zassert_str_equal(kfsw_boot_get_hardware_id(), "");
	zassert_true(logged("unit=unknown"));
	zassert_true(logged("Reset cause unavailable: -5"));
	zassert_true(find_event(KFSW_EVENT_BOOT_READY, &record));
	zassert_equal(record.severity, KFSW_EVENT_WARNING);
	zassert_equal(record.payload_size, 5U);
	zassert_equal(record.payload[4], 1U, "the reset cause is marked unavailable");
}

ZTEST(boot_injected, test_report_after_a_watchdog_reset_with_a_note)
{
	const struct kfsw_lastwords *note = kfsw_boot_get_lastwords();
	struct kfsw_event_record record = {0};
	uint8_t left, maximum;
	char expected[64];

	watchdog_reset = true;
	kfsw_boot_service_start();

	zassert_true(logged("Previous run was ended by the watchdog"));
	kfsw_boot_budget_get(&left, &maximum);
	snprintk(expected, sizeof(expected), "Boot budget: left=%u max=%u", left, maximum);
	zassert_true(logged(expected));
	zassert_equal(note->reason, KFSW_LASTWORDS_STARVED);
	zassert_true(logged("Previous run said: starved (detail 7) after 1234 ms"));
	zassert_true(find_event(KFSW_EVENT_BOOT_LASTWORDS, &record));
	zassert_equal(record.severity, KFSW_EVENT_WARNING);
	zassert_equal(record.payload_size, 13U);
	zassert_equal(record.payload[0], KFSW_LASTWORDS_STARVED);
	zassert_equal(sys_get_be32(&record.payload[1]), 7U);
	zassert_equal(sys_get_be32(&record.payload[5]), 1234U);
	zassert_equal(sys_get_be32(&record.payload[9]), 9U);
}

ZTEST_SUITE(boot_injected, NULL, NULL, before, NULL, NULL);
