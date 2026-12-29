/* The journal read by another node, over the CSP loopback. */
#include <errno.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/journal.h>
#include <kfsw/services/log_remote.h>

#define READ_COUNT 5U
#define TYPE_EVENT 3U

static bool add_while_sending;

struct collected {
	unsigned int records;
	uint16_t ids[CONFIG_KFSW_JOURNAL_CAPACITY];
};

void __real_csp_send(csp_conn_t *connection, csp_packet_t *packet);

/* Saves one more event as soon as the server has sent its second record. */
void __wrap_csp_send(csp_conn_t *connection, csp_packet_t *packet)
{
	static unsigned int sent;
	const bool record = (csp_conn_dport(connection) == CONFIG_KFSW_LOG_REMOTE_PORT) &&
			    (packet->data[1] == TYPE_EVENT);

	__real_csp_send(connection, packet);
	if (add_while_sending && record && (++sent == 2U)) {
		add_while_sending = false;
		kfsw_event_emit(KFSW_EVENT_SOURCE_APP, 900, KFSW_EVENT_ERROR, NULL, 0);
		zassert_ok(kfsw_journal_flush());
	}
}

static bool collect(const struct kfsw_journal_record *record, void *context)
{
	struct collected *collected = context;

	zassert_true(collected->records < ARRAY_SIZE(collected->ids));
	collected->ids[collected->records++] = record->event.id;
	return true;
}

ZTEST(journal_queue, test_remote_read_skips_nothing_while_events_are_saved)
{
	static const struct kfsw_log_remote_visitor visitor = {.event = collect};
	struct collected collected = {0};

	zassert_ok(kfsw_csp_init());
	zassert_ok(kfsw_csp_start());
	zassert_ok(kfsw_log_remote_server_start());
	for (uint16_t i = 0U; i < READ_COUNT; i++) {
		kfsw_event_emit(KFSW_EVENT_SOURCE_APP, 800U + i, KFSW_EVENT_ERROR, NULL, 0);
		zassert_ok(kfsw_journal_flush());
	}
	add_while_sending = true;
	zassert_ok(kfsw_log_remote_read(7U, KFSW_LOG_REMOTE_JOURNAL, READ_COUNT, 0U, &visitor,
					&collected));
	zassert_false(add_while_sending, "no event was added during the read");
	zassert_equal(collected.records, READ_COUNT);
	for (uint16_t i = 0U; i < READ_COUNT; i++) {
		zassert_equal(collected.ids[i], 800U + i, "record %u is event %u", i,
			      collected.ids[i]);
	}
}
