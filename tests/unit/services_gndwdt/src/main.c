#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/ztest.h>

#include <kfsw/services/gndwdt.h>
#include <kfsw/platform/lastwords.h>
#include <kfsw/services/boot_budget.h>
#include <kfsw/services/log.h>
#if CONFIG_KFSW_EVENT
#include <kfsw/services/event.h>
#endif

#define TIMEOUT_MS (CONFIG_KFSW_GNDWDT_TIMEOUT_S * 1000ULL)
static uint64_t now_ms;
static struct k_thread contact_thread;
static struct k_thread snapshot_thread;
K_THREAD_STACK_DEFINE(contact_stack, 2048);
K_THREAD_STACK_DEFINE(snapshot_stack, 2048);
K_SEM_DEFINE(clock_entered, 0, 1);
K_SEM_DEFINE(clock_release, 0, 1);
K_SEM_DEFINE(snapshot_entered, 0, 1);
K_SEM_DEFINE(snapshot_done, 0, 1);
static atomic_t pause_contact;

static atomic_t pause_log;
static atomic_t pause_event;
static atomic_t expiry_logs;
static atomic_t expiry_events;
static K_SEM_DEFINE(diagnostic_entered, 0, 1);
static K_SEM_DEFINE(diagnostic_release, 0, 1);

static void pause_diagnostic(atomic_t *pause)
{
	if (atomic_cas(pause, 1, 0)) {
		k_sem_give(&diagnostic_entered);
		(void)k_sem_take(&diagnostic_release, K_FOREVER);
	}
}

void __real_kfsw_log_write_evidence(uint8_t module, uint8_t severity,
				    enum kfsw_log_evidence evidence, const char *format, ...);
void __wrap_kfsw_log_write_evidence(uint8_t module, uint8_t severity,
				    enum kfsw_log_evidence evidence, const char *format, ...)
{
	char text[192];
	va_list args;

	va_start(args, format);
	vsnprintk(text, sizeof(text), format, args);
	va_end(args);
	if (module == KFSW_LOG_MODULE_GNDWDT && evidence == KFSW_LOG_FAULT) {
		atomic_inc(&expiry_logs);
		pause_diagnostic(&pause_log);
	}
	__real_kfsw_log_write_evidence(module, severity, evidence, "%s", text);
}

#if CONFIG_KFSW_EVENT
static uint32_t reported_timeout;

void __real_kfsw_event_emit(enum kfsw_event_source source, uint16_t id,
			    enum kfsw_event_severity severity, const void *payload, size_t size);
void __wrap_kfsw_event_emit(enum kfsw_event_source source, uint16_t id,
			    enum kfsw_event_severity severity, const void *payload, size_t size)
{
	if (source == KFSW_EVENT_SOURCE_GNDWDT && id == KFSW_EVENT_GNDWDT_EXPIRED) {
		atomic_inc(&expiry_events);
		zassert_equal(size, 4U);
		reported_timeout = sys_get_be32(payload);
		pause_diagnostic(&pause_event);
	}
	__real_kfsw_event_emit(source, id, severity, payload, size);
}
#endif

uint64_t __wrap_kfsw_time_monotonic_ms(void)
{
	if ((k_current_get() == &contact_thread) && atomic_cas(&pause_contact, 1, 0)) {
		k_sem_give(&clock_entered);
		(void)k_sem_take(&clock_release, K_FOREVER);
	}
	return now_ms;
}

static bool store_fails;
static unsigned int store_writes;

ssize_t __real_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size);
ssize_t __wrap_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size)
{
	store_writes++;
	return store_fails ? -EIO : __real_nvs_write(fs, id, data, size);
}

/* The service exists to notice a lost link, so a check it could not schedule
 * has to be visible rather than discarded.
 */
static bool reschedule_fails;

static struct k_work_delayable *check_work;
static bool hold_reset;
static bool fail_reset;
static bool pause_reset_schedule;
static bool pause_cancel;
static K_SEM_DEFINE(reset_scheduled, 0, 1);
static K_SEM_DEFINE(schedule_entered, 0, 1);
static K_SEM_DEFINE(schedule_release, 0, 1);
static K_SEM_DEFINE(cancel_entered, 0, 1);
static K_SEM_DEFINE(cancel_release, 0, 1);
static K_SEM_DEFINE(stop_entered, 0, 1);
static struct k_thread stop_thread;
static K_THREAD_STACK_DEFINE(stop_stack, 2048);
static int stop_result;

bool __real_k_work_cancel_delayable_sync(struct k_work_delayable *work, struct k_work_sync *sync);
bool __wrap_k_work_cancel_delayable_sync(struct k_work_delayable *work, struct k_work_sync *sync)
{
	if (pause_cancel) {
		pause_cancel = false;
		k_sem_give(&cancel_entered);
		(void)k_sem_take(&cancel_release, K_FOREVER);
	}
	return __real_k_work_cancel_delayable_sync(work, sync);
}
int __real_k_work_reschedule(struct k_work_delayable *dwork, k_timeout_t delay);
int __wrap_k_work_reschedule(struct k_work_delayable *dwork, k_timeout_t delay)
{
	if (delay.ticks == K_MSEC(CONFIG_KFSW_GNDWDT_CHECK_MS).ticks) {
		check_work = dwork;
	}
	if (dwork != check_work) {
		if (pause_reset_schedule) {
			pause_reset_schedule = false;
			k_sem_give(&schedule_entered);
			(void)k_sem_take(&schedule_release, K_FOREVER);
		}
		k_sem_give(&reset_scheduled);
		if (fail_reset) {
			return -EIO;
		}
		if (hold_reset) {
			delay = K_SECONDS(5);
		}
	}
	return reschedule_fails ? -EBUSY : __real_k_work_reschedule(dwork, delay);
}
static void stop_service(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_give(&stop_entered);
	stop_result = kfsw_gndwdt_stop();
}
static void start_stop_thread(void)
{
	k_sem_reset(&stop_entered);
	k_thread_create(&stop_thread, stop_stack, K_THREAD_STACK_SIZEOF(stop_stack), stop_service,
			NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&stop_entered, K_SECONDS(1)));
}

static atomic_t reboots;
static int reboot_type = -1;
K_SEM_DEFINE(reboot_seen, 0, 1);

/* The real call never returns, so this one parks the thread it runs on instead
 * of returning into a caller that has no code after the call. Only the reset
 * work uses that queue here, and the tests that run after it call the service
 * directly.
 */
FUNC_NORETURN void __wrap_sys_reboot(int type)
{
	reboot_type = type;
	atomic_inc(&reboots);
	k_sem_give(&reboot_seen);
	k_sleep(K_FOREVER);
	CODE_UNREACHABLE;
}

static void *setup(void)
{
	const struct kfsw_command_definition_set *sets[] = {&kfsw_gndwdt_command_definitions};

	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
#if CONFIG_KFSW_PARAM
	const struct kfsw_param_definition_set *params[] = {&kfsw_gndwdt_param_definitions};

	zassert_ok(kfsw_param_init(params, ARRAY_SIZE(params)));
#endif
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_ok(kfsw_gndwdt_set_timeout_s(CONFIG_KFSW_GNDWDT_TIMEOUT_S));
	kfsw_gndwdt_set_enabled(true);
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)kfsw_gndwdt_stop();
}

static void feed(uint16_t node, const char *word, bool via_csp, enum kfsw_command_status expected)
{
	const struct kfsw_command_arg arg = {
		.type = KFSW_COMMAND_TYPE_TEXT,
		.value.text = word,
	};
	const struct kfsw_command_source source = {.node = node, .via_csp = via_csp};
	struct kfsw_command_result result;

	(void)kfsw_command_invoke_id(KFSW_COMMAND_ID_GROUND_WTD, &arg, 1U, &source, &result);
	zassert_equal(result.status, expected);
	if (expected == KFSW_COMMAND_OK) {
		struct kfsw_gndwdt_status status;
		char reply[KFSW_COMMAND_MAX_DETAIL_SIZE];

		zassert_equal(kfsw_gndwdt_get_status(NULL), -EINVAL);
		zassert_ok(kfsw_gndwdt_get_status(&status));
		(void)snprintf(reply, sizeof(reply), "ground_wtd_cnt=%u ground_wtd_timeout=%u",
			       status.remaining_s, status.timeout_s);
		zassert_equal(strcmp(result.detail, reply), 0);
	}
}

ZTEST(services_gndwdt, test_stopped_service_rejects_feed)
{
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;

	kfsw_gndwdt_get_status(&before);
	feed(9U, "KFSWWSFK", true, KFSW_COMMAND_UNAVAILABLE);
	now_ms += TIMEOUT_MS;
	zassert_ok(kfsw_gndwdt_evaluate());
	kfsw_gndwdt_get_status(&after);
	zassert_equal(after.contacts, before.contacts);
}

ZTEST(services_gndwdt, test_command_from_any_subsystem_feeds)
{
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;
	const uint16_t nodes[] = {2U, 16U, 16383U};

	zassert_ok(kfsw_gndwdt_start());
	zassert_equal(kfsw_gndwdt_start(), -EALREADY);
	kfsw_gndwdt_get_status(&before);
	for (size_t i = 0; i < ARRAY_SIZE(nodes); i++) {
		now_ms += TIMEOUT_MS / 2U;
		feed(nodes[i], "KFSWWSFK", true, KFSW_COMMAND_OK);
		zassert_ok(kfsw_gndwdt_evaluate());
	}
	kfsw_gndwdt_get_status(&after);
	zassert_equal(after.contacts, before.contacts + ARRAY_SIZE(nodes));
	zassert_equal(after.last_node, 16383U);
	zassert_equal(after.since_contact_s, 0U);
}

ZTEST(services_gndwdt, test_wrong_word_and_local_calls_do_not_feed)
{
	const char *invalid[] = {"", "kfswwsfk", "KFSWWSF", "KFSWWSFKx", " KFSWWSFK"};
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;

	zassert_ok(kfsw_gndwdt_start());
	kfsw_gndwdt_get_status(&before);
	now_ms += TIMEOUT_MS - 1000U;
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		feed(7U, invalid[i], true, KFSW_COMMAND_DENIED);
	}
	feed(0U, "KFSWWSFK", false, KFSW_COMMAND_DENIED);
	feed(7U, "KFSWWSFK", false, KFSW_COMMAND_DENIED);
	kfsw_gndwdt_get_status(&after);
	zassert_equal(after.contacts, before.contacts);
	zassert_equal(after.last_node, before.last_node);
	zassert_equal(after.since_contact_s, CONFIG_KFSW_GNDWDT_TIMEOUT_S - 1U);
	now_ms += 1000U;
	zassert_equal(kfsw_gndwdt_evaluate(), -ETIMEDOUT);
}

ZTEST(services_gndwdt, test_wrong_id_count_and_type_do_not_feed)
{
	const struct kfsw_command_source source = {.node = 7U, .via_csp = true};
	struct kfsw_command_arg args[2] = {
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "KFSWWSFK"},
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "KFSWWSFK"},
	};
	struct kfsw_command_result result;

	zassert_ok(kfsw_gndwdt_start());
	now_ms += TIMEOUT_MS;
	zassert_equal(kfsw_command_invoke_id(999U, args, 1U, &source, &result), -ENOENT);
	zassert_equal(result.status, KFSW_COMMAND_UNKNOWN);
	for (size_t count = 0; count <= 2; count += 2) {
		zassert_equal(kfsw_command_invoke_id(KFSW_COMMAND_ID_GROUND_WTD, args, count,
						     &source, &result),
			      -EINVAL);
		zassert_equal(result.status, KFSW_COMMAND_INVALID_ARGUMENT);
	}
	args[0].type = KFSW_COMMAND_TYPE_U32;
	zassert_equal(
		kfsw_command_invoke_id(KFSW_COMMAND_ID_GROUND_WTD, args, 1U, &source, &result),
		-EINVAL);
	zassert_equal(kfsw_gndwdt_evaluate(), -ETIMEDOUT);
}

ZTEST(services_gndwdt, test_weekend_contact_gap)
{
	struct kfsw_gndwdt_status status;

	zassert_ok(kfsw_gndwdt_set_timeout_s(96U * 3600U));
	zassert_ok(kfsw_gndwdt_start());
	now_ms += 72ULL * 3600000ULL;
	zassert_ok(kfsw_gndwdt_evaluate());
	zassert_ok(kfsw_gndwdt_get_status(&status));
	zassert_equal(status.remaining_s, 24U * 3600U);
	now_ms += 24ULL * 3600000ULL - 1U;
	zassert_ok(kfsw_gndwdt_evaluate());
	now_ms++;
	zassert_equal(kfsw_gndwdt_evaluate(), -ETIMEDOUT);
}

ZTEST(services_gndwdt, test_disarming_and_configuration_do_not_feed)
{
	struct kfsw_gndwdt_status status;

	zassert_ok(kfsw_gndwdt_start());
	kfsw_gndwdt_set_enabled(false);
	now_ms += TIMEOUT_MS;
	zassert_ok(kfsw_gndwdt_evaluate());
	zassert_ok(kfsw_gndwdt_set_timeout_s(CONFIG_KFSW_GNDWDT_TIMEOUT_S));
	kfsw_gndwdt_set_enabled(true);
	kfsw_gndwdt_get_status(&status);
	zassert_equal(status.since_contact_s, CONFIG_KFSW_GNDWDT_TIMEOUT_S);
	zassert_equal(kfsw_gndwdt_evaluate(), -ETIMEDOUT);
}

ZTEST(services_gndwdt, test_timeout_bounds_are_enforced)
{
	zassert_ok(kfsw_gndwdt_start());
	zassert_equal(kfsw_gndwdt_set_timeout_s(7200U - 1U), -ERANGE);
	zassert_equal(kfsw_gndwdt_set_timeout_s(CONFIG_KFSW_GNDWDT_TIMEOUT_MIN_S - 1U), -ERANGE);
	zassert_equal(kfsw_gndwdt_set_timeout_s(CONFIG_KFSW_GNDWDT_TIMEOUT_MAX_S + 1U), -ERANGE);
	zassert_ok(kfsw_gndwdt_set_timeout_s(7200U));
	zassert_ok(kfsw_gndwdt_set_timeout_s(432000U));
	zassert_equal(kfsw_gndwdt_set_timeout_s(432001U), -ERANGE);
}

ZTEST(services_gndwdt, test_elapsed_time_survives_32_bit_wrap)
{
	struct kfsw_gndwdt_status status;

	now_ms = UINT32_MAX - 1000ULL;
	zassert_ok(kfsw_gndwdt_start());
	now_ms += TIMEOUT_MS - 1U;
	zassert_ok(kfsw_gndwdt_evaluate());
	now_ms++;
	zassert_equal(kfsw_gndwdt_evaluate(), -ETIMEDOUT);
	feed(7U, "KFSWWSFK", true, KFSW_COMMAND_UNAVAILABLE);
	now_ms += UINT32_MAX + 1ULL;
	kfsw_gndwdt_get_status(&status);
	zassert_equal(status.since_contact_s, (TIMEOUT_MS + UINT32_MAX + 1ULL) / 1000U);
	zassert_ok(kfsw_gndwdt_evaluate());
}

static void contact_writer(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	feed(7U, KFSW_GNDWDT_FEED_WORD, true, KFSW_COMMAND_OK);
}

static void status_reader(void *a, void *b, void *c)
{
	struct kfsw_gndwdt_status *status = a;

	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_give(&snapshot_entered);
	zassert_ok(kfsw_gndwdt_get_status(status));
	k_sem_give(&snapshot_done);
}

ZTEST(services_gndwdt, test_contact_and_status_share_timestamp_lock)
{
	struct kfsw_gndwdt_status status;

	now_ms = UINT64_C(0x12345678ffffffff);
	zassert_ok(kfsw_gndwdt_start());
	now_ms += 1000U;
	atomic_set(&pause_contact, 1);
	k_thread_create(&contact_thread, contact_stack, K_THREAD_STACK_SIZEOF(contact_stack),
			contact_writer, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&clock_entered, K_SECONDS(1)));
	k_thread_create(&snapshot_thread, snapshot_stack, K_THREAD_STACK_SIZEOF(snapshot_stack),
			status_reader, &status, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&snapshot_entered, K_SECONDS(1)));
	int outcome = k_sem_take(&snapshot_done, K_MSEC(20));

	/* Finish both threads before reporting a failed exclusion check. */
	k_sem_give(&clock_release);
	zassert_ok(k_thread_join(&contact_thread, K_SECONDS(1)));
	zassert_ok(k_thread_join(&snapshot_thread, K_SECONDS(1)));
	zassert_equal(outcome, -EAGAIN, "status escaped an unfinished timestamp update");
	zassert_equal(status.since_contact_s, 0U);
	zassert_equal(status.remaining_s, CONFIG_KFSW_GNDWDT_TIMEOUT_S);
	zassert_equal(status.last_node, 7U);
}

static int evaluation_result;
static void evaluate_expiry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_give(&snapshot_entered);
	evaluation_result = kfsw_gndwdt_evaluate();
	k_sem_give(&snapshot_done);
}
static void late_feed(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_give(&snapshot_entered);
	feed(7U, KFSW_GNDWDT_FEED_WORD, true, KFSW_COMMAND_UNAVAILABLE);
	k_sem_give(&snapshot_done);
}
static void check_unlocked_diagnostic(bool event)
{
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;
	int logs = atomic_get(&expiry_logs);
	int events = atomic_get(&expiry_events);

	zassert_ok(kfsw_gndwdt_start());
	zassert_ok(kfsw_gndwdt_get_status(&before));
	now_ms += TIMEOUT_MS;
	k_sem_reset(&snapshot_entered);
	k_sem_reset(&snapshot_done);
	atomic_set(event ? &pause_event : &pause_log, 1);
	k_thread_create(&contact_thread, contact_stack, K_THREAD_STACK_SIZEOF(contact_stack),
			evaluate_expiry, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&diagnostic_entered, K_SECONDS(1)));
	/* Discard evaluate_expiry's entry notification before starting the reader. */
	k_sem_reset(&snapshot_entered);
	k_thread_create(&snapshot_thread, snapshot_stack, K_THREAD_STACK_SIZEOF(snapshot_stack),
			status_reader, &after, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&snapshot_entered, K_SECONDS(1)));
	int result = k_sem_take(&snapshot_done, K_MSEC(20));

	k_sem_give(&diagnostic_release);
	zassert_ok(k_thread_join(&contact_thread, K_SECONDS(1)));
	zassert_ok(k_thread_join(&snapshot_thread, K_SECONDS(1)));
	k_sem_reset(&snapshot_done);
	zassert_ok(result, "diagnostic calls held the watchdog lock");
	zassert_equal(evaluation_result, -ETIMEDOUT);
	zassert_equal(after.expiries, before.expiries + 1U);
	zassert_equal(after.remaining_s, 0U);
	feed(7U, KFSW_GNDWDT_FEED_WORD, true, KFSW_COMMAND_UNAVAILABLE);
	zassert_ok(kfsw_gndwdt_evaluate());
	zassert_equal(atomic_get(&expiry_logs), logs + 1);
#if CONFIG_KFSW_EVENT
	zassert_equal(atomic_get(&expiry_events), events + 1);
	zassert_equal(reported_timeout, before.timeout_s);
#else
	ARG_UNUSED(events);
#endif
	zassert_ok(kfsw_gndwdt_stop());
}

ZTEST(services_gndwdt, test_expiry_diagnostics_leave_status_accessible)
{
	check_unlocked_diagnostic(false);
#if CONFIG_KFSW_EVENT
	check_unlocked_diagnostic(true);
#endif
}

ZTEST(services_gndwdt, test_feed_wins_before_expiry)
{
	zassert_ok(kfsw_gndwdt_start());
	now_ms += TIMEOUT_MS;
	k_sem_reset(&snapshot_entered);
	k_sem_reset(&snapshot_done);
	atomic_set(&pause_contact, 1);
	k_thread_create(&contact_thread, contact_stack, K_THREAD_STACK_SIZEOF(contact_stack),
			contact_writer, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&clock_entered, K_SECONDS(1)));
	k_thread_create(&snapshot_thread, snapshot_stack, K_THREAD_STACK_SIZEOF(snapshot_stack),
			evaluate_expiry, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&snapshot_entered, K_SECONDS(1)));
	int pending = k_sem_take(&snapshot_done, K_MSEC(20));

	k_sem_give(&clock_release);
	zassert_ok(k_thread_join(&contact_thread, K_SECONDS(1)));
	zassert_ok(k_thread_join(&snapshot_thread, K_SECONDS(1)));
	zassert_equal(pending, -EAGAIN);
	zassert_ok(evaluation_result);
}
ZTEST(services_gndwdt, test_expiry_wins_before_feed)
{
	zassert_ok(kfsw_gndwdt_start());
	now_ms += TIMEOUT_MS;
	k_sem_reset(&snapshot_entered);
	k_sem_reset(&snapshot_done);
	atomic_set(&pause_contact, 1);
	k_thread_create(&contact_thread, contact_stack, K_THREAD_STACK_SIZEOF(contact_stack),
			evaluate_expiry, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&clock_entered, K_SECONDS(1)));
	k_sem_reset(&snapshot_entered);
	k_thread_create(&snapshot_thread, snapshot_stack, K_THREAD_STACK_SIZEOF(snapshot_stack),
			late_feed, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&snapshot_entered, K_SECONDS(1)));
	int pending = k_sem_take(&snapshot_done, K_MSEC(20));

	k_sem_give(&clock_release);
	zassert_ok(k_thread_join(&contact_thread, K_SECONDS(1)));
	zassert_ok(k_thread_join(&snapshot_thread, K_SECONDS(1)));
	zassert_equal(pending, -EAGAIN);
	zassert_equal(evaluation_result, -ETIMEDOUT);
	zassert_ok(kfsw_gndwdt_evaluate());
}

ZTEST(services_gndwdt, test_stop_and_status_are_safe)
{
	zassert_equal(kfsw_gndwdt_stop(), -EALREADY);
	zassert_ok(kfsw_gndwdt_start());
	zassert_ok(kfsw_gndwdt_stop());
	zassert_equal(kfsw_gndwdt_stop(), -EALREADY);
	kfsw_gndwdt_get_status(NULL);
}

ZTEST(services_gndwdt, test_get_counts_down_without_feeding)
{
	const struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "get"};
	const struct kfsw_command_source source = {.node = 16U, .via_csp = true};
	struct kfsw_command_result result;
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;

	zassert_ok(kfsw_gndwdt_set_timeout_s(7200U));
	zassert_ok(kfsw_gndwdt_start());
	kfsw_gndwdt_get_status(&before);
	now_ms += 1000U;
	zassert_ok(kfsw_command_invoke("ground_wtd", &arg, 1U, &result));
	zassert_equal(strcmp(result.detail, "ground_wtd_cnt=7199 ground_wtd_timeout=7200"), 0);
	now_ms += 7199U * 1000U;
	zassert_ok(kfsw_command_invoke_id(KFSW_COMMAND_ID_GROUND_WTD, &arg, 1U, &source, &result));
	zassert_equal(strcmp(result.detail, "ground_wtd_cnt=0 ground_wtd_timeout=7200"), 0);
	kfsw_gndwdt_get_status(&after);
	zassert_equal(after.contacts, before.contacts);
	zassert_equal(after.last_node, before.last_node);
	zassert_equal(kfsw_gndwdt_evaluate(), -ETIMEDOUT);
}

#if CONFIG_KFSW_PARAM
ZTEST(services_gndwdt, test_parameters_match_reply_and_validate_writes)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_U32, .size = sizeof(uint32_t)};
	const uint32_t invalid[] = {0U, 7199U, 432001U, UINT32_MAX};
	struct kfsw_param_info info;
	zassert_ok(kfsw_param_get_info("gndwdt_enabled", &info));
	zassert_true(info.flags & KFSW_PARAM_FLAG_ACTIVATION);
	zassert_ok(kfsw_param_get_info("ground_wtd_timeout", &info));
	zassert_true(info.flags & KFSW_PARAM_FLAG_ACTIVATION);

	zassert_ok(kfsw_gndwdt_start());
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		value.scalar.u32 = invalid[i];
		zassert_equal(kfsw_param_set("ground_wtd_timeout", &value), -ERANGE);
	}
	value.scalar.u32 = 7200U;
	zassert_ok(kfsw_param_set("ground_wtd_timeout", &value));
	feed(2U, "KFSWWSFK", true, KFSW_COMMAND_OK);
	zassert_ok(kfsw_param_get("ground_wtd_timeout", &value));
	zassert_equal(value.scalar.u32, 7200U);
	zassert_ok(kfsw_param_get("ground_wtd_cnt", &value));
	zassert_equal(value.scalar.u32, 7200U);
	zassert_equal(kfsw_param_set("ground_wtd_cnt", &value), -EACCES);
	now_ms += 123000U;
	zassert_ok(kfsw_param_get("ground_wtd_cnt", &value));
	zassert_equal(value.scalar.u32, 7077U);
	value.scalar.u32 = 432000U;
	zassert_ok(kfsw_param_set("ground_wtd_timeout", &value));
	zassert_ok(kfsw_param_get_by_id((35U << 8) | 0x04U, &value));
	zassert_equal(value.scalar.u32, 432000U);
	zassert_ok(kfsw_param_get_by_id((35U << 8) | 0x18U, &value));
	zassert_equal(value.scalar.u32, 432000U - 123U);
}
#endif

ZTEST(services_gndwdt, test_a_check_that_cannot_be_scheduled_is_counted)
{
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;

	(void)kfsw_gndwdt_stop();
	kfsw_gndwdt_get_status(&before);

	reschedule_fails = true;
	zassert_equal(kfsw_gndwdt_start(), -EBUSY);
	reschedule_fails = false;

	kfsw_gndwdt_get_status(&after);
	zassert_equal(after.reschedule_failures, before.reschedule_failures + 1U,
		      "a check that could not be scheduled must be counted, not dropped");
	zassert_false(after.running);
	zassert_ok(kfsw_gndwdt_start());
	zassert_ok(kfsw_gndwdt_stop());
}

ZTEST(services_gndwdt, test_reset_schedule_failure_is_retried_once)
{
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;

	zassert_ok(kfsw_gndwdt_start());
	zassert_ok(kfsw_gndwdt_get_status(&before));
	k_sem_reset(&reset_scheduled);
	fail_reset = true;
	now_ms += TIMEOUT_MS;
	zassert_true(__real_k_work_reschedule(check_work, K_NO_WAIT) >= 0);
	zassert_ok(k_sem_take(&reset_scheduled, K_SECONDS(1)));
	zassert_ok(kfsw_gndwdt_get_status(&after));
	zassert_equal(after.expiries, before.expiries + 1U);
	zassert_equal(after.reschedule_failures, before.reschedule_failures + 1U);
	feed(7U, KFSW_GNDWDT_FEED_WORD, true, KFSW_COMMAND_UNAVAILABLE);
	fail_reset = false;
	hold_reset = true;
	/* The service's own next check must retry, with no help from here. */
	zassert_ok(k_sem_take(&reset_scheduled, K_MSEC(CONFIG_KFSW_GNDWDT_CHECK_MS + 1000)));
	zassert_ok(kfsw_gndwdt_get_status(&after));
	zassert_equal(after.expiries, before.expiries + 1U);
	zassert_ok(kfsw_gndwdt_stop());
	hold_reset = false;
}

ZTEST(services_gndwdt, test_restart_waits_for_synchronous_cancellation)
{
	zassert_ok(kfsw_gndwdt_start());
	pause_cancel = true;
	start_stop_thread();
	zassert_ok(k_sem_take(&cancel_entered, K_SECONDS(1)));
	int restart = kfsw_gndwdt_start();

	k_sem_give(&cancel_release);
	zassert_ok(k_thread_join(&stop_thread, K_SECONDS(1)));
	zassert_equal(restart, -EBUSY);
	zassert_ok(stop_result);
	zassert_ok(kfsw_gndwdt_start());
}

ZTEST(services_gndwdt, test_stop_serializes_with_reset_scheduling)
{
	zassert_ok(kfsw_gndwdt_start());
	pause_reset_schedule = true;
	hold_reset = true;
	now_ms += TIMEOUT_MS;
	zassert_true(__real_k_work_reschedule(check_work, K_NO_WAIT) >= 0);
	zassert_ok(k_sem_take(&schedule_entered, K_SECONDS(1)));
	start_stop_thread();
	k_sem_give(&schedule_release);
	zassert_ok(k_thread_join(&stop_thread, K_SECONDS(1)));
	zassert_ok(stop_result);
	hold_reset = false;
	zassert_equal(atomic_get(&reboots), 0);
	zassert_ok(kfsw_gndwdt_start());
}

static K_SEM_DEFINE(queue_stop_done, 0, 1);
static int queue_stop_result;
static void stop_from_queue(struct k_work *work)
{
	ARG_UNUSED(work);
	queue_stop_result = kfsw_gndwdt_stop();
	k_sem_give(&queue_stop_done);
}
static K_WORK_DEFINE(queue_stop, stop_from_queue);
ZTEST(services_gndwdt, test_stop_from_system_queue_is_refused)
{
	zassert_ok(kfsw_gndwdt_start());
	zassert_true(k_work_submit(&queue_stop) >= 0);
	zassert_ok(k_sem_take(&queue_stop_done, K_SECONDS(1)));
	zassert_equal(queue_stop_result, -EDEADLK);
	zassert_ok(kfsw_gndwdt_stop());
}

ZTEST(services_gndwdt, test_expiry_resets_the_node_once)
{
	struct kfsw_gndwdt_status before;
	struct kfsw_gndwdt_status after;

	zassert_ok(kfsw_boot_budget_refill());
	store_fails = true;
	zassert_equal(kfsw_boot_budget_set_left(0U), -EIO);
	unsigned int writes_before_reset = store_writes;

	zassert_ok(kfsw_gndwdt_start());
	kfsw_gndwdt_get_status(&before);
	now_ms += TIMEOUT_MS;

	/* The service's own worker reaches the decision. Nothing else in the
	 * suite runs it, so the whole reset path hangs off this sleep.
	 */
	k_sleep(K_MSEC(CONFIG_KFSW_GNDWDT_CHECK_MS + CONFIG_KFSW_GNDWDT_RESET_DELAY_MS));
	kfsw_gndwdt_get_status(&after);
	zassert_equal(after.expiries, before.expiries + 1U);
	zassert_equal(after.remaining_s, 0U);

#if CONFIG_KFSW_EVENT
	{
		struct kfsw_event_record record;

		/* The operator learns the reason from the ring, not the console. */
		zassert_ok(kfsw_event_get(0U, &record));
		zassert_equal(record.source, KFSW_EVENT_SOURCE_GNDWDT);
		zassert_equal(record.id, KFSW_EVENT_GNDWDT_EXPIRED);
		zassert_equal(record.severity, KFSW_EVENT_CRITICAL);
		zassert_equal(record.payload_size, 4U);
		zassert_equal(sys_get_be32(record.payload), CONFIG_KFSW_GNDWDT_TIMEOUT_S);
	}
#endif

	/* A feed arriving after the decision does not call it off, and the
	 * decision is not counted a second time.
	 */
	feed(16U, "KFSWWSFK", true, KFSW_COMMAND_UNAVAILABLE);
	zassert_ok(kfsw_gndwdt_evaluate());
	kfsw_gndwdt_get_status(&after);
	zassert_equal(after.expiries, before.expiries + 1U);
	zassert_equal(after.contacts, before.contacts);

	zassert_ok(k_sem_take(&reboot_seen, K_SECONDS(5)));
	zassert_equal(kfsw_gndwdt_stop(), -EBUSY);
	zassert_equal(reboot_type, SYS_REBOOT_COLD);
	zassert_equal(atomic_get(&reboots), 1);
	zassert_equal(store_writes, writes_before_reset, "reset path must not write flash");
	store_fails = false;
	struct kfsw_lastwords note;

	zassert_true(kfsw_lastwords_take(&note), "expiry must leave a note");
	zassert_equal(note.reason, KFSW_LASTWORDS_GNDWDT);
	zassert_equal(note.detail, CONFIG_KFSW_GNDWDT_TIMEOUT_S);
}

static void select_reset_image(const struct ztest_unit_test *test, void *data)
{
	ARG_UNUSED(data);
	bool reset_test = strcmp(test->name, "test_expiry_resets_the_node_once") == 0;

	if (reset_test != IS_ENABLED(RESET_ONLY)) {
		ztest_test_skip();
	}
}
ZTEST_RULE(reset_image, select_reset_image, NULL);

ZTEST_SUITE(services_gndwdt, NULL, setup, before, after, NULL);
