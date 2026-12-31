#include <string.h>

#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <kfsw/comms/csp.h>
#include <kfsw/comms/uart.h>

#include "uart_link.h"

void fixture_engine_init(struct kfsw_uart_link_engine *engine, uint32_t baud, uint8_t flags,
			 bool enabled, bool settings_ok);
size_t fixture_feed(struct kfsw_uart_link_engine *engine, const uint8_t *data, size_t length,
		    int64_t now, int hw, uint8_t *csp, size_t capacity);

static void init_pair(struct kfsw_uart_link_engine *local, struct kfsw_uart_link_engine *remote,
		      uint32_t local_baud, uint32_t remote_baud)
{
	fixture_engine_init(local, local_baud, KFSW_UART_LINK_FLAG_SOFTWARE, true, true);
	fixture_engine_init(remote, remote_baud, KFSW_UART_LINK_FLAG_SOFTWARE, true, true);
}

static void complete_tx(struct kfsw_uart_link_engine *engine, int64_t now)
{
	kfsw_uart_link_engine_tx_progress(engine, engine->tx_len, true, 0, now);
}

static size_t feed(struct kfsw_uart_link_engine *engine, const uint8_t *data, size_t length,
		   int64_t now, int hw, uint8_t *csp, size_t csp_capacity)
{
	return fixture_feed(engine, data, length, now, hw, csp, csp_capacity);
}

static void exchange(struct kfsw_uart_link_engine *local, struct kfsw_uart_link_engine *remote,
		     int64_t now, uint64_t token)
{
	uint8_t csp[16];

	zassert_ok(kfsw_uart_link_engine_begin(local, now, token));
	complete_tx(local, now);
	zassert_equal(local->phase, KFSW_UART_LINK_PHASE_INIT_WAIT);
	zassert_equal(feed(remote, local->tx, local->tx_len, now, 0, csp, sizeof(csp)), 0U);
	zassert_equal(remote->phase, KFSW_UART_LINK_PHASE_RESP_ARM);
	kfsw_uart_link_engine_tx_committed(remote, now);
	complete_tx(remote, now);
	zassert_equal(feed(local, remote->tx, remote->tx_len, now, 0, csp, sizeof(csp)), 0U);
}

ZTEST(uart_link, test_request_and_response_round_trip)
{
	struct kfsw_uart_link_fields fields = {0};
	struct kfsw_uart_link_fields parsed;
	uint8_t body[KFSW_UART_LINK_BODY_SIZE];
	uint8_t wire[KFSW_UART_LINK_WIRE_MAX];
	uint8_t pattern[32];
	size_t length;

	fields.version = KFSW_UART_LINK_VERSION;
	fields.type = KFSW_UART_LINK_REQUEST;
	fields.status = KFSW_UART_LINK_STATUS_AGREE;
	fields.token = 0x0102030405060708ULL;
	fields.initiator_baud = 115200U;
	kfsw_uart_link_pattern(fields.pattern, false);
	kfsw_uart_link_fill(body, &fields);
	zassert_true(kfsw_uart_link_parse(body, &parsed));
	zassert_equal(parsed.token, fields.token);
	zassert_equal(parsed.initiator_baud, 115200U);
	zassert_equal(parsed.responder_baud, 0U);
	kfsw_uart_link_pattern(pattern, false);
	zassert_mem_equal(parsed.pattern, pattern, sizeof(pattern));

	body[56] ^= 0x01U;
	zassert_false(kfsw_uart_link_parse(body, &parsed));
	body[56] ^= 0x01U;
	body[0] = 'X';
	kfsw_uart_link_seal(body);
	zassert_false(kfsw_uart_link_parse(body, &parsed));

	fields.type = KFSW_UART_LINK_RESPONSE;
	fields.responder_baud = 115200U;
	kfsw_uart_link_pattern(fields.pattern, true);
	kfsw_uart_link_fill(body, &fields);
	length = kfsw_uart_link_encode(body, wire, sizeof(wire));
	zassert_true(length >= KFSW_UART_LINK_BODY_SIZE + 3U);
	zassert_equal(wire[0], KFSW_KISS_FEND);
	zassert_equal(wire[1], KFSW_UART_LINK_CMD);
	zassert_equal(wire[length - 1U], KFSW_KISS_FEND);
	zassert_equal(kfsw_uart_link_encode(body, wire, 4U), 0U);
}

ZTEST(uart_link, test_kiss_fragment_escape_and_shared_delimiter)
{
	struct kfsw_uart_kiss_parser parser;
	uint8_t csp[32];
	size_t csp_len = 0U;
	const uint8_t bytes[] = {
		0x11U,          KFSW_KISS_FEND,  KFSW_KISS_FEND, KFSW_KISS_TNC_DATA,
		KFSW_KISS_FESC, KFSW_KISS_TFEND, KFSW_KISS_FEND, KFSW_UART_LINK_CMD,
	};

	kfsw_uart_kiss_reset(&parser);
	for (size_t i = 0U; i < sizeof(bytes); i++) {
		kfsw_uart_kiss_feed(&parser, &bytes[i], 1U, csp, sizeof(csp), &csp_len, NULL, NULL);
	}
	zassert_equal(csp_len, 5U);
	zassert_equal(csp[0], KFSW_KISS_FEND);
	zassert_equal(csp[1], KFSW_KISS_TNC_DATA);
	zassert_equal(csp[2], KFSW_KISS_FESC);
	zassert_equal(csp[3], KFSW_KISS_TFEND);
	zassert_equal(csp[4], KFSW_KISS_FEND);
	zassert_equal(parser.state, KFSW_KISS_LINK);
	zassert_equal(parser.malformed, 0U);
}

ZTEST(uart_link, test_shared_delimiter_batch)
{
	struct kfsw_uart_kiss_parser parser = {0};
	const uint8_t input[] = {0xC0, 0, 'X', 0xC0, 0, 'Y', 0xC0, 0, 'Z', 0xC0};
	const uint8_t expected[] = {0xC0, 0, 'X', 0xC0, 0xC0, 0, 'Y', 0xC0, 0xC0, 0, 'Z', 0xC0};
	uint8_t output[2 * sizeof(input)];
	size_t copied = 0U;

	kfsw_uart_kiss_feed(&parser, input, sizeof(input), output, sizeof(output), &copied, NULL,
			    NULL);
	zassert_equal(copied, sizeof(expected));
	zassert_mem_equal(output, expected, sizeof(expected));
	copied = 0U;
	kfsw_uart_kiss_feed(&parser, input, sizeof(input), output, 1U, &copied, NULL, NULL);
	zassert_equal(copied, 1U);
	zassert_equal(parser.dropped, sizeof(expected) - 1U);
}

ZTEST(uart_link, test_cut_escape_keeps_the_next_shared_frame)
{
	const uint8_t next[] = {0xc0, 0, 'Y', 0xdb, 0xdc, 0xdb, 0xdd, 0xc0};
	const uint8_t commands[] = {KFSW_KISS_TNC_DATA, KFSW_UART_LINK_CMD, 0x77};

	for (size_t i = 0; i < ARRAY_SIZE(commands); i++) {
		struct kfsw_uart_kiss_parser parser = {0};
		uint8_t prefix[] = {0xc0, commands[i], 'X', 0xdb};
		uint8_t output[sizeof(prefix) + 1U + sizeof(next)];
		size_t copied = 0;
		size_t offset = commands[i] == KFSW_KISS_TNC_DATA ? sizeof(prefix) + 1U : 0U;

		kfsw_uart_kiss_feed(&parser, prefix, sizeof(prefix), output, sizeof(output),
				    &copied, NULL, NULL);
		for (size_t j = 0; j < sizeof(next); j++) {
			kfsw_uart_kiss_feed(&parser, &next[j], 1, output, sizeof(output), &copied,
					    NULL, NULL);
		}
		zassert_equal(copied, offset + sizeof(next), "command %u", commands[i]);
		zassert_mem_equal(output + offset, next, sizeof(next));
		zassert_equal(parser.malformed, offset == 0U ? 1U : 0U);
		zassert_equal(parser.dropped, 0U);
		zassert_equal(parser.state, KFSW_KISS_CMD);
	}
}

ZTEST(uart_link, test_malformed_kiss_is_dropped)
{
	struct kfsw_uart_kiss_parser parser;
	uint8_t csp[8];
	size_t csp_len = 0U;
	uint8_t oversized[KFSW_UART_LINK_BODY_SIZE + 4U];
	const uint8_t bad_escape[] = {KFSW_KISS_FEND, KFSW_UART_LINK_CMD, KFSW_KISS_FESC, 0x00U,
				      KFSW_KISS_FEND};
	const uint8_t unsupported[] = {KFSW_KISS_FEND, 0x11U, 0x22U, KFSW_KISS_FEND};

	memset(oversized, 0x55, sizeof(oversized));
	oversized[0] = KFSW_KISS_FEND;
	oversized[sizeof(oversized) - 1U] = KFSW_KISS_FEND;
	oversized[1] = KFSW_UART_LINK_CMD;
	kfsw_uart_kiss_reset(&parser);
	kfsw_uart_kiss_feed(&parser, oversized, sizeof(oversized) - 1U, csp, sizeof(csp), &csp_len,
			    NULL, NULL);
	zassert_true(parser.overflow);
	zassert_equal(parser.body_len, KFSW_UART_LINK_BODY_SIZE);
	kfsw_uart_kiss_feed(&parser, &oversized[sizeof(oversized) - 1U], 1U, csp, sizeof(csp),
			    &csp_len, NULL, NULL);
	zassert_equal(csp_len, 0U);
	zassert_equal(parser.malformed, 1U);

	kfsw_uart_kiss_reset(&parser);
	csp_len = 0U;
	kfsw_uart_kiss_feed(&parser, bad_escape, sizeof(bad_escape), csp, sizeof(csp), &csp_len,
			    NULL, NULL);
	zassert_equal(parser.malformed, 1U);

	kfsw_uart_kiss_reset(&parser);
	kfsw_uart_kiss_feed(&parser, unsupported, sizeof(unsupported), csp, sizeof(csp), &csp_len,
			    NULL, NULL);
	zassert_equal(csp_len, 0U);
	zassert_equal(parser.malformed, 1U);
}

ZTEST(uart_link, test_matching_exchange_passes)
{
	struct kfsw_uart_link_engine local;
	struct kfsw_uart_link_engine remote;

	init_pair(&local, &remote, 115200U, 115200U);
	exchange(&local, &remote, 1000, 0xAABBCCDDEEFF0011ULL);
	zassert_equal(local.result.error, 0);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_PASS);
	zassert_equal(local.result.cause, KFSW_UART_TEST_CAUSE_DEFINITIVE);
	zassert_equal(local.result.remote_baud, 115200U);
	zassert_equal(local.result.token, 0xAABBCCDDEEFF0011ULL);
	zassert_equal(local.passes, 1U);
	zassert_equal(local.phase, KFSW_UART_LINK_PHASE_IDLE);
	zassert_equal(remote.phase, KFSW_UART_LINK_PHASE_IDLE);
}

ZTEST(uart_link, test_finished_initiator_answers_peer_request)
{
	struct kfsw_uart_link_engine local;
	struct kfsw_uart_link_engine remote;
	uint8_t csp[8];

	init_pair(&local, &remote, 115200U, 115200U);
	exchange(&local, &remote, 1000, 0x11ULL);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_PASS);
	zassert_true(local.finished);

	zassert_ok(kfsw_uart_link_engine_begin(&remote, 2000, 0x22ULL));
	complete_tx(&remote, 2000);
	zassert_equal(feed(&local, remote.tx, remote.tx_len, 2000, 0, csp, sizeof(csp)), 0U);
	zassert_equal(local.phase, KFSW_UART_LINK_PHASE_RESP_ARM);
	zassert_false(local.finished);
	zassert_true(local.tx_kick);
	kfsw_uart_link_engine_tx_committed(&local, 2000);
	complete_tx(&local, 2000);
	zassert_equal(feed(&remote, local.tx, local.tx_len, 2000, 0, csp, sizeof(csp)), 0U);
	zassert_equal(remote.result.error, 0);
	zassert_equal(remote.result.verdict, KFSW_UART_TEST_PASS);
	zassert_equal(remote.result.remote_baud, 115200U);
	zassert_equal(remote.result.token, 0x22ULL);
}

ZTEST(uart_link, test_baud_mismatch_is_definitive)
{
	struct kfsw_uart_link_engine local;
	struct kfsw_uart_link_engine remote;
	uint8_t csp[8];
	const uint8_t junk[] = {KFSW_KISS_FEND, KFSW_UART_LINK_CMD, 0x01U, KFSW_KISS_FEND};

	init_pair(&local, &remote, 115200U, 57600U);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 1000, 7U));
	complete_tx(&local, 1000);
	zassert_equal(feed(&local, junk, sizeof(junk), 1000, 0, csp, sizeof(csp)), 0U);
	zassert_false(local.finished);
	zassert_equal(feed(&remote, local.tx, local.tx_len, 1000, 0, csp, sizeof(csp)), 0U);
	kfsw_uart_link_engine_tx_committed(&remote, 1000);
	complete_tx(&remote, 1000);
	zassert_equal(feed(&local, remote.tx, remote.tx_len, 1000, 0, csp, sizeof(csp)), 0U);
	zassert_equal(local.result.error, -ERANGE);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_BAUD_MISMATCH);
	zassert_equal(local.result.cause, KFSW_UART_TEST_CAUSE_DEFINITIVE);
	zassert_equal(local.result.remote_baud, 57600U);
}

ZTEST(uart_link, test_self_echo_and_wrong_token)
{
	struct kfsw_uart_link_engine local;
	uint8_t csp[8];
	struct kfsw_uart_link_fields fields = {0};
	uint8_t body[KFSW_UART_LINK_BODY_SIZE];
	uint8_t wire[KFSW_UART_LINK_WIRE_MAX];
	size_t wire_len;
	uint32_t drops;

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 10, 42U));
	complete_tx(&local, 10);
	zassert_equal(feed(&local, local.tx, local.tx_len, 10, 0, csp, sizeof(csp)), 0U);
	zassert_equal(local.result.error, -EBADMSG);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_SELF_ECHO);

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 10, 42U));
	complete_tx(&local, 10);
	fields.version = KFSW_UART_LINK_VERSION;
	fields.type = KFSW_UART_LINK_RESPONSE;
	fields.token = 99U;
	fields.initiator_baud = 115200U;
	fields.responder_baud = 115200U;
	kfsw_uart_link_pattern(fields.pattern, true);
	kfsw_uart_link_fill(body, &fields);
	wire_len = kfsw_uart_link_encode(body, wire, sizeof(wire));
	zassert_true(wire_len > 0U);
	drops = local.drops;
	zassert_equal(feed(&local, wire, wire_len, 10, 0, csp, sizeof(csp)), 0U);
	zassert_true(local.drops > drops);
	zassert_false(local.finished);
	kfsw_uart_link_engine_tick(&local, 1010);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
	zassert_equal(local.result.cause, KFSW_UART_TEST_CAUSE_UNDETERMINED);
	zassert_equal(feed(&local, wire, wire_len, 1010, 0, csp, sizeof(csp)), 0U);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
}

ZTEST(uart_link, test_corrupt_hardware_and_silence)
{
	struct kfsw_uart_link_engine local;
	uint8_t csp[8];
	const uint8_t garbage[] = {'n', 'o', 't', ' ', 'k', 'i', 's', 's'};
	const uint8_t csp_frame[] = {KFSW_KISS_FEND, KFSW_KISS_TNC_DATA, 0x01U, KFSW_KISS_FEND};
	const uint8_t bad[] = {KFSW_KISS_FEND, KFSW_UART_LINK_CMD, 0x01U, KFSW_KISS_FEND};

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 50, 3U));
	complete_tx(&local, 50);
	zassert_true(feed(&local, csp_frame, sizeof(csp_frame), 50, 0, csp, sizeof(csp)) > 0U);
	zassert_equal(feed(&local, garbage, sizeof(garbage), 50, 0, csp, sizeof(csp)), 0U);
	kfsw_uart_link_engine_tick(&local, 1050);
	zassert_equal(local.result.error, -ETIMEDOUT);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
	zassert_equal(local.result.cause, KFSW_UART_TEST_CAUSE_UNDETERMINED);

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 50, 3U));
	complete_tx(&local, 50);
	zassert_equal(feed(&local, bad, sizeof(bad), 50, 0, csp, sizeof(csp)), 0U);
	kfsw_uart_link_engine_tick(&local, 1050);
	zassert_equal(local.result.error, -EBADMSG);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_RX_CORRUPT);
	zassert_equal(local.result.cause, KFSW_UART_TEST_CAUSE_SUSPECTED);
	zassert_true(local.result.delta_malformed > 0U);

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 50, 3U));
	complete_tx(&local, 50);
	zassert_equal(feed(&local, garbage, sizeof(garbage), 50, UART_ERROR_FRAMING | UART_BREAK,
			   csp, sizeof(csp)),
		      0U);
	kfsw_uart_link_engine_tick(&local, 1050);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_RX_CORRUPT);
	zassert_true(local.result.hw_errors_available);
	zassert_equal(local.result.delta_framing, 1U);
	zassert_equal(local.result.delta_parity, 0U);

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_equal(feed(&local, garbage, sizeof(garbage), 1, -ENOSYS, csp, sizeof(csp)), 0U);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 50, 3U));
	complete_tx(&local, 50);
	kfsw_uart_link_engine_tick(&local, 1050);
	zassert_false(local.result.hw_errors_available);
	zassert_equal(local.result.delta_framing, 0U);
	zassert_equal(local.result.delta_overrun, 0U);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
}

ZTEST(uart_link, test_initiator_deadline_after_fifo_acceptance_without_wire_idle)
{
	struct kfsw_uart_link_engine local;

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 20, 8U));
	kfsw_uart_link_engine_tx_progress(&local, local.tx_len, false, 0, 30);
	zassert_equal(local.phase, KFSW_UART_LINK_PHASE_INIT_TX);
	kfsw_uart_link_engine_tick(&local, local.deadline_ms);
	zassert_true(local.finished);
	zassert_true(local.quarantine);
	zassert_equal(local.result.error, -EIO);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NONE);
	zassert_equal(local.result.tx_bytes, local.tx_len);
}

ZTEST(uart_link, test_reply_cannot_win_a_race_with_the_deadline)
{
	struct kfsw_uart_link_engine local;
	struct kfsw_uart_link_engine remote;
	uint8_t csp[8];

	for (int idle = 0; idle <= 1; idle++) {
		init_pair(&local, &remote, 115200U, 115200U);
		zassert_ok(kfsw_uart_link_engine_begin(&local, 20, 8U));
		kfsw_uart_link_engine_tx_progress(&local, local.tx_len, idle != 0, 0, 30);
		zassert_equal(feed(&remote, local.tx, local.tx_len, 30, 0, csp, sizeof(csp)), 0U);
		zassert_equal(feed(&local, remote.tx, remote.tx_len, local.deadline_ms, 0, csp,
				   sizeof(csp)),
			      0U);
		zassert_true(local.finished);
		zassert_equal(local.quarantine, idle == 0);
		zassert_equal(local.result.verdict,
			      idle ? KFSW_UART_TEST_NO_RESPONSE : KFSW_UART_TEST_NONE);
	}
}

ZTEST(uart_link, test_timeouts_partial_tx_and_late_response)
{
	struct kfsw_uart_link_engine local;
	struct kfsw_uart_link_engine remote;
	uint8_t saved[KFSW_UART_LINK_WIRE_MAX];
	size_t saved_len;
	uint8_t csp[8];

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 20, 8U));
	kfsw_uart_link_engine_tx_progress(&local, 4U, false, 0, 20);
	zassert_equal(local.phase, KFSW_UART_LINK_PHASE_INIT_TX);
	kfsw_uart_link_engine_tick(&local, 1020);
	zassert_equal(local.result.error, -EIO);
	zassert_true(local.quarantine);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NONE);

	init_pair(&local, &remote, 115200U, 115200U);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 20, 8U));
	kfsw_uart_link_engine_tx_progress(&local, 4U, false, 0, 20);
	complete_tx(&local, 30);
	zassert_equal(feed(&remote, local.tx, local.tx_len, 30, 0, csp, sizeof(csp)), 0U);
	kfsw_uart_link_engine_tx_committed(&remote, 30);
	complete_tx(&remote, 30);
	saved_len = remote.tx_len;
	memcpy(saved, remote.tx, saved_len);
	zassert_equal(feed(&local, saved, saved_len, 30, 0, csp, sizeof(csp)), 0U);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_PASS);

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 20, 8U));
	complete_tx(&local, 20);
	kfsw_uart_link_engine_tick(&local, 1020);
	zassert_false(local.quarantine);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
	zassert_equal(feed(&local, saved, saved_len, 1021, 0, csp, sizeof(csp)), 0U);
	zassert_equal(local.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
	zassert_equal(local.result.error, -ETIMEDOUT);
}

ZTEST(uart_link, test_busy_rate_limit_and_rejected_requests)
{
	struct kfsw_uart_link_engine local;
	struct kfsw_uart_link_engine remote;
	struct kfsw_uart_link_fields fields = {0};
	uint8_t body[KFSW_UART_LINK_BODY_SIZE];
	uint8_t wire[KFSW_UART_LINK_WIRE_MAX];
	uint8_t csp[8];
	size_t wire_len;
	uint32_t drops;

	fixture_engine_init(&local, 115200U, 0U, false, true);
	zassert_equal(kfsw_uart_link_engine_begin(&local, 1, 1U), -ENOTSUP);
	fixture_engine_init(&local, 115200U, 0U, true, false);
	zassert_equal(kfsw_uart_link_engine_begin(&local, 1, 1U), -ENOTSUP);
	fixture_engine_init(&local, 4800U, 0U, true, true);
	zassert_equal(kfsw_uart_link_engine_begin(&local, 1, 1U), -ENOTSUP);

	fixture_engine_init(&local, 115200U, 0U, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 5, 1U));
	zassert_equal(kfsw_uart_link_engine_begin(&local, 6, 2U), -EBUSY);

	init_pair(&local, &remote, 115200U, 115200U);
	zassert_ok(kfsw_uart_link_engine_begin(&local, 10, 4U));
	complete_tx(&local, 10);
	zassert_equal(feed(&remote, local.tx, local.tx_len, 10, 0, csp, sizeof(csp)), 0U);
	drops = remote.drops;
	zassert_equal(feed(&remote, local.tx, local.tx_len, 11, 0, csp, sizeof(csp)), 0U);
	zassert_true(remote.drops > drops);
	zassert_equal(remote.phase, KFSW_UART_LINK_PHASE_RESP_ARM);
	kfsw_uart_link_engine_tx_committed(&remote, 11);
	complete_tx(&remote, 11);
	drops = remote.drops;
	zassert_equal(feed(&remote, local.tx, local.tx_len, 100, 0, csp, sizeof(csp)), 0U);
	zassert_true(remote.drops > drops);
	zassert_equal(remote.phase, KFSW_UART_LINK_PHASE_IDLE);
	zassert_equal(feed(&remote, local.tx, local.tx_len, 1011, 0, csp, sizeof(csp)), 0U);
	zassert_equal(remote.phase, KFSW_UART_LINK_PHASE_RESP_ARM);

	fields.version = KFSW_UART_LINK_VERSION;
	fields.type = KFSW_UART_LINK_REQUEST;
	fields.responder_baud = 115200U;
	fields.initiator_baud = 115200U;
	fields.token = 5U;
	kfsw_uart_link_pattern(fields.pattern, false);
	kfsw_uart_link_fill(body, &fields);
	wire_len = kfsw_uart_link_encode(body, wire, sizeof(wire));
	zassert_true(wire_len > 0U);
	fixture_engine_init(&remote, 115200U, 0U, true, true);
	zassert_equal(feed(&remote, wire, wire_len, 50, 0, csp, sizeof(csp)), 0U);
	zassert_equal(remote.phase, KFSW_UART_LINK_PHASE_IDLE);
	zassert_false(remote.tx_kick);
}

#if !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
static struct k_thread live_thread;
K_THREAD_STACK_DEFINE(live_stack, 4096);
static struct kfsw_uart_test_result live_result;
static int live_rc;

static void live_worker(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	live_rc = kfsw_uart_test_link(NULL, &live_result);
}

ZTEST(uart_link, test_live_timeout_and_second_caller_is_busy)
{
	struct kfsw_uart_test_result missing;

	zassert_equal(kfsw_uart_test_link(NULL, NULL), -EINVAL);
	zassert_ok(kfsw_csp_init());
	zassert_equal(kfsw_uart_test_link("missing", &missing), -ENODEV);
	k_thread_create(&live_thread, live_stack, K_THREAD_STACK_SIZEOF(live_stack), live_worker,
			NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	k_msleep(100);
	zassert_equal(kfsw_uart_test_link("KISS", &missing), -EBUSY);
	zassert_ok(k_thread_join(&live_thread, K_SECONDS(5)));
	zassert_equal(live_rc, -ETIMEDOUT);
	zassert_equal(live_result.verdict, KFSW_UART_TEST_NO_RESPONSE);
	zassert_equal(live_result.cause, KFSW_UART_TEST_CAUSE_UNDETERMINED);
	zassert_mem_equal(live_result.evidence, "software", strlen("software"));
	zassert_mem_equal(live_result.baud_verification, "configured-only",
			  strlen("configured-only"));
	zassert_true(live_result.tx_bytes > 0U);
}

#endif

ZTEST_SUITE(uart_link, NULL, NULL, NULL, NULL, NULL);
