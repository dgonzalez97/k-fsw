#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>
#include <zephyr/irq_offload.h>

#include <kfsw/services/event.h>
#include <kfsw/services/health.h>

/* The ring is sized to 8 by this test configuration, so wrap behaviour is
 * reachable without emitting an unreasonable number of records.
 */
#define TEST_RING_DEPTH 8U

static void *event_setup(void)
{
	kfsw_event_clear();
	return NULL;
}

static void emit_numbered(uint16_t id)
{
	const uint8_t payload[2] = {(uint8_t)(id >> 8), (uint8_t)id};

	kfsw_event_emit(KFSW_EVENT_SOURCE_APP, id, KFSW_EVENT_INFO, payload, sizeof(payload));
}

ZTEST(services_event, test_record_and_read_back_by_age)
{
	struct kfsw_event_record record;
	struct kfsw_event_stats stats;

	kfsw_event_clear();
	emit_numbered(10U);
	emit_numbered(11U);
	emit_numbered(12U);

	zassert_equal(kfsw_event_get_stats(NULL), -EINVAL);
	zassert_ok(kfsw_event_get_stats(&stats));
	zassert_equal(stats.held, 3U);
	zassert_equal(stats.capacity, TEST_RING_DEPTH + 2U + CONFIG_KFSW_EVENT_EVIDENCE_DEPTH);

	/* Age 0 is the newest. */
	zassert_ok(kfsw_event_get(0U, &record));
	zassert_equal(record.id, 12U);
	zassert_equal(record.source, KFSW_EVENT_SOURCE_APP);
	zassert_equal(record.payload_size, 2U);
	zassert_equal(record.payload[1], 12U);

	zassert_ok(kfsw_event_get(2U, &record));
	zassert_equal(record.id, 10U);

	zassert_equal(kfsw_event_get(3U, &record), -ENOENT);
	zassert_equal(kfsw_event_get(0U, NULL), -EINVAL);
}

ZTEST(services_event, test_sequence_is_monotonic_across_clear)
{
	struct kfsw_event_record first;
	struct kfsw_event_record second;

	kfsw_event_clear();
	emit_numbered(1U);
	zassert_ok(kfsw_event_get(0U, &first));

	/* Clearing discards records but must not restart the sequence, or a
	 * reader could not tell a clear from a loss. */
	kfsw_event_clear();
	emit_numbered(2U);
	zassert_ok(kfsw_event_get(0U, &second));

	zassert_true(second.sequence > first.sequence, "sequence must keep increasing");
}

ZTEST(services_event, test_wrap_overwrites_oldest_and_counts_the_loss)
{
	struct kfsw_event_record record;
	struct kfsw_event_stats before;
	struct kfsw_event_stats after;

	kfsw_event_clear();
	kfsw_event_get_stats(&before);

	for (uint16_t id = 0U; id < (TEST_RING_DEPTH + 3U); id++) {
		emit_numbered(id);
	}

	kfsw_event_get_stats(&after);
	zassert_equal(after.held, TEST_RING_DEPTH, "the ring must stay bounded");
	zassert_equal(after.overwritten - before.overwritten, 3U,
		      "losing history must be counted, not silent");

	/* The newest is kept and the three oldest are gone. */
	zassert_ok(kfsw_event_get(0U, &record));
	zassert_equal(record.id, TEST_RING_DEPTH + 2U);
	zassert_ok(kfsw_event_get(TEST_RING_DEPTH - 1U, &record));
	zassert_equal(record.id, 3U);
}

ZTEST(services_event, test_invalid_input_is_rejected_and_counted)
{
	static const uint8_t oversized[KFSW_EVENT_MAX_PAYLOAD_SIZE + 1U] = {0};
	static const enum kfsw_event_source invalid_sources[] = {0, 13, 200, 999};
	struct kfsw_event_stats before;
	struct kfsw_event_stats after;

	kfsw_event_clear();
	kfsw_event_get_stats(&before);

	kfsw_event_emit(KFSW_EVENT_SOURCE_APP, 1U, KFSW_EVENT_INFO, oversized, sizeof(oversized));
	for (size_t i = 0U; i < ARRAY_SIZE(invalid_sources); i++) {
		kfsw_event_emit(invalid_sources[i], 1U, KFSW_EVENT_INFO, NULL, 0U);
	}
	kfsw_event_emit(KFSW_EVENT_SOURCE_APP, 1U, KFSW_EVENT_INFO, NULL, 4U);

	kfsw_event_get_stats(&after);
	zassert_equal(after.held, 0U, "no invalid record may be stored");
	zassert_equal(after.rejected - before.rejected, ARRAY_SIZE(invalid_sources) + 2U);
	zassert_equal(after.recorded, before.recorded, "a rejection is not a record");
}

ZTEST(services_event, test_table_scrub_and_limits_sources_are_recorded_and_named)
{
	static const enum kfsw_event_source sources[] = {
		KFSW_EVENT_SOURCE_TABLE, KFSW_EVENT_SOURCE_SCRUB, KFSW_EVENT_SOURCE_LIMITS};
	static const char *const names[] = {"table", "scrub", "limits"};
	struct kfsw_event_record record;
	struct kfsw_event_stats before;
	struct kfsw_event_stats after;

	kfsw_event_clear();
	kfsw_event_get_stats(&before);
	for (size_t i = 0U; i < ARRAY_SIZE(sources); i++) {
		kfsw_event_emit(sources[i], (uint16_t)i, KFSW_EVENT_WARNING, NULL, 0U);
	}
	kfsw_event_get_stats(&after);
	zassert_equal(after.recorded - before.recorded, ARRAY_SIZE(sources));
	zassert_equal(after.rejected, before.rejected);
	for (size_t i = 0U; i < ARRAY_SIZE(sources); i++) {
		zassert_ok(kfsw_event_get((uint16_t)(ARRAY_SIZE(sources) - i - 1U), &record));
		zassert_equal(record.source, sources[i]);
		zassert_equal(record.id, i);
		zassert_equal(strcmp(kfsw_event_source_name(sources[i]), names[i]), 0);
	}
}

/* Health faults have their own source and are kept as fault evidence. */
ZTEST(services_event, test_health_source_is_named_and_a_fault_is_evidence)
{
	struct kfsw_event_record record;

	kfsw_event_clear();
	kfsw_event_emit(KFSW_EVENT_SOURCE_HEALTH, KFSW_EVENT_HEALTH_FAULT, KFSW_EVENT_CRITICAL,
			"app", 3U);
	zassert_ok(kfsw_event_get(0U, &record));
	zassert_equal(record.source, KFSW_EVENT_SOURCE_HEALTH);
	zassert_equal(strcmp(kfsw_event_source_name(KFSW_EVENT_SOURCE_HEALTH), "health"), 0);
	zassert_equal(kfsw_event_retention(KFSW_EVENT_SOURCE_HEALTH, KFSW_EVENT_HEALTH_FAULT),
		      KFSW_EVENT_FAULT);
	zassert_equal(
		kfsw_event_retention(KFSW_EVENT_SOURCE_HEALTH, KFSW_EVENT_HEALTH_KISS_TX_STOPPED),
		KFSW_EVENT_FAULT);
	/* The same ID from the shared app source stays ordinary. */
	zassert_equal(kfsw_event_retention(KFSW_EVENT_SOURCE_APP, KFSW_EVENT_HEALTH_FAULT),
		      KFSW_EVENT_ROUTINE);
}

ZTEST(services_event, test_empty_payload_is_valid)
{
	struct kfsw_event_record record;

	kfsw_event_clear();
	kfsw_event_emit(KFSW_EVENT_SOURCE_BOOT, 7U, KFSW_EVENT_CRITICAL, NULL, 0U);

	zassert_ok(kfsw_event_get(0U, &record));
	zassert_equal(record.payload_size, 0U);
	zassert_equal(record.severity, KFSW_EVENT_CRITICAL);
	zassert_equal(record.source, KFSW_EVENT_SOURCE_BOOT);
}

static bool count_events(const struct kfsw_event_record *record, void *context)
{
	ARG_UNUSED(record);
	(*(uint32_t *)context)++;
	return true;
}

static bool stop_after_first(const struct kfsw_event_record *record, void *context)
{
	ARG_UNUSED(record);
	(*(uint32_t *)context)++;
	return false;
}

ZTEST(services_event, test_visit_walks_oldest_first_and_honours_early_stop)
{
	struct kfsw_event_record oldest;
	uint32_t seen = 0U;

	kfsw_event_clear();
	emit_numbered(100U);
	emit_numbered(101U);
	emit_numbered(102U);

	kfsw_event_visit(count_events, &seen);
	zassert_equal(seen, 3U);

	seen = 0U;
	kfsw_event_visit(stop_after_first, &seen);
	zassert_equal(seen, 1U, "a visitor returning false must stop the walk");

	/* Oldest first: the last held record is the newest. */
	zassert_ok(kfsw_event_get(2U, &oldest));
	zassert_equal(oldest.id, 100U);

	kfsw_event_visit(NULL, &seen);
}

struct busy_visit {
	uint32_t seen;
	uint32_t last;
	bool skipped;
};

/* The first two visits record an event each, as a busy node does while its list prints. */
static bool emit_while_visiting(const struct kfsw_event_record *record, void *context)
{
	struct busy_visit *visit = context;

	if ((visit->seen != 0U) && (record->id != visit->last + 1U)) {
		visit->skipped = true;
	}
	visit->last = record->id;
	visit->seen++;
	if (visit->seen <= 2U) {
		emit_numbered((uint16_t)(999U + visit->seen));
	}
	return true;
}

ZTEST(services_event, test_an_event_during_a_visit_hides_no_other)
{
	struct busy_visit visit = {0};

	kfsw_event_clear();
	for (uint16_t index = 0U; index < CONFIG_KFSW_EVENT_RING_DEPTH; index++) {
		emit_numbered(1000U - CONFIG_KFSW_EVENT_RING_DEPTH + index);
	}
	kfsw_event_visit(emit_while_visiting, &visit);
	zassert_false(visit.skipped, "a held event was skipped before %u", visit.last);
	zassert_true(visit.seen >= CONFIG_KFSW_EVENT_RING_DEPTH, "saw %u", visit.seen);
}

ZTEST(services_event, test_names_are_reported_for_shell_output)
{
	zassert_equal(strcmp(kfsw_event_source_name(KFSW_EVENT_SOURCE_FTP), "ftp"), 0);
	zassert_equal(strcmp(kfsw_event_source_name((enum kfsw_event_source)200), "unknown"), 0);
	zassert_equal(strcmp(kfsw_event_severity_name(KFSW_EVENT_ERROR), "error"), 0);
	zassert_equal(strcmp(kfsw_event_severity_name((enum kfsw_event_severity)9), "unknown"), 0);
}

ZTEST(services_event, test_service_sources_and_severity_bounds)
{
	struct kfsw_event_record record;
	struct kfsw_event_stats before;
	struct kfsw_event_stats after;

	kfsw_event_get_stats(&before);
	for (unsigned int source = KFSW_EVENT_SOURCE_FBO; source <= KFSW_EVENT_SOURCE_RESMON;
	     source++) {
		kfsw_event_emit(source, 1, KFSW_EVENT_WARNING, NULL, 0);
		zassert_ok(kfsw_event_get(0, &record));
		zassert_equal(record.source, source);
		zassert_not_equal(strcmp(kfsw_event_source_name(source), "unknown"), 0);
	}
	kfsw_event_emit(KFSW_EVENT_SOURCE_APP, 1, 255, NULL, 0);
	kfsw_event_get_stats(&after);
	zassert_equal(after.recorded - before.recorded, 3);
	zassert_equal(after.rejected - before.rejected, 1);
}

static bool check_order(const struct kfsw_event_record *record, void *context)
{
	uint32_t *sequence = context;
	zassert_true(record->sequence > *sequence);
	*sequence = record->sequence;
	return true;
}

ZTEST(services_event, test_reset_and_lastwords_survive_routine_and_fault_floods)
{
	const uint8_t payload[] = {0xaa, 0x55, 0x12, 0x34, 0};
	struct kfsw_event_record record;
	struct kfsw_event_stats before, after;
	uint32_t sequence = 0;
	kfsw_event_clear();
	kfsw_event_get_stats(&before);
	kfsw_event_emit(KFSW_EVENT_SOURCE_BOOT, 1, KFSW_EVENT_INFO, payload, sizeof(payload));
	kfsw_event_emit(KFSW_EVENT_SOURCE_BOOT, 2, KFSW_EVENT_WARNING, payload, sizeof(payload));
	for (uint16_t i = 0; i < 40; i++) {
		emit_numbered(i);
		kfsw_event_emit(KFSW_EVENT_SOURCE_SCRUB, 1, KFSW_EVENT_ERROR, &i, sizeof(i));
	}
	kfsw_event_get_stats(&after);
	zassert_equal(after.held, after.capacity);
	zassert_equal(after.overwritten - before.overwritten, 40U - TEST_RING_DEPTH);
	zassert_equal(after.protected_overwritten - before.protected_overwritten,
		      40U - CONFIG_KFSW_EVENT_EVIDENCE_DEPTH);
	zassert_ok(kfsw_event_get(after.held - 1U, &record));
	zassert_equal(record.source, KFSW_EVENT_SOURCE_BOOT);
	zassert_equal(record.id, 1);
	zassert_mem_equal(record.payload, payload, sizeof(payload));
	zassert_ok(kfsw_event_get(after.held - 2U, &record));
	zassert_equal(record.id, 2);
	zassert_mem_equal(record.payload, payload, sizeof(payload));
	kfsw_event_visit(check_order, &sequence);
	/* A new reset replaces only the previous reset, not lastwords. */
	kfsw_event_emit(KFSW_EVENT_SOURCE_BOOT, 1, KFSW_EVENT_INFO, NULL, 0);
	zassert_ok(kfsw_event_get(after.held - 1U, &record));
	zassert_equal(record.id, 2);
}

static K_THREAD_STACK_DEFINE(event_writer_stack, 1024);
static struct k_thread event_writer_thread;
static void concurrent_emit(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (uint16_t i = 0; i < 80; i++) {
		emit_numbered(i);
		k_yield();
	}
}
static void isr_emit(const void *unused)
{
	ARG_UNUSED(unused);
	emit_numbered(0x55aa);
}
ZTEST(services_event, test_concurrent_and_isr_producers_keep_payloads_coherent)
{
	struct kfsw_event_record record;
	kfsw_event_clear();
	k_thread_create(&event_writer_thread, event_writer_stack,
			K_THREAD_STACK_SIZEOF(event_writer_stack), concurrent_emit, NULL, NULL,
			NULL, 5, 0, K_NO_WAIT);
	for (uint16_t i = 0; i < 80; i++) {
		irq_offload(isr_emit, NULL);
		zassert_ok(kfsw_event_get(0, &record));
		zassert_equal(record.payload_size, 2);
		zassert_equal(record.payload[0], record.id >> 8);
		zassert_equal(record.payload[1], record.id & 0xff);
		k_yield();
	}
	zassert_ok(k_thread_join(&event_writer_thread, K_SECONDS(1)));
}

ZTEST_SUITE(services_event, NULL, event_setup, NULL, NULL, NULL);
