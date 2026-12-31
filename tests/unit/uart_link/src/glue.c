/* Exercise the transport composition with deterministic UART backpressure. */
#include <zephyr/drivers/uart.h>
#include <zephyr/ztest.h>
#include <zephyr/irq_offload.h>
#include <csp/interfaces/csp_if_kiss.h>

static int64_t fixture_now = -1;
static bool deterministic_receive;
static uint64_t fixture_clock(void)
{
	return fixture_now >= 0 ? (uint64_t)fixture_now : (uint64_t)k_uptime_get();
}
static int fixture_schedule(struct k_work_delayable *work, k_timeout_t delay)
{
	return deterministic_receive ? 0 : k_work_reschedule(work, delay);
}
static int ready;
static int drained;
static int fill_override;
static void (*enable_hook)(void);
/* STM32 raises one TX interrupt per enable; PL011 calls back until TX is disabled. */
static bool single_tx_callback;
static bool tx_enabled;
static int fake_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	return ready;
}
static int fake_complete(const struct device *dev)
{
	ARG_UNUSED(dev);
	return drained;
}
static int fake_fill(const struct device *dev, const uint8_t *data, int size)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(data);
	return fill_override != 0 ? fill_override : size;
}
static void fake_enable(const struct device *dev)
{
	ARG_UNUSED(dev);
	tx_enabled = true;
	if (enable_hook != NULL && single_tx_callback) {
		enable_hook();
	} else if (enable_hook != NULL) {
		unsigned int calls = 0U;

		while (tx_enabled) {
			zassert_true(++calls <= 16U,
				     "synchronous TX callback failed to disable TX");
			enable_hook();
		}
	}
}
static void fake_disable(const struct device *dev)
{
	ARG_UNUSED(dev);
	tx_enabled = false;
}

static size_t forwarded_length;
static void capture_csp(csp_iface_t *iface, const uint8_t *data, size_t length, void *woken)
{
	ARG_UNUSED(iface);
	ARG_UNUSED(data);
	ARG_UNUSED(woken);
	forwarded_length += length;
}
#define csp_kiss_rx capture_csp

#define kfsw_time_monotonic_ms fixture_clock
#define k_work_reschedule fixture_schedule
#define uart_irq_update(device) 1
#define uart_irq_tx_ready fake_ready
#define uart_irq_tx_complete fake_complete
#define uart_fifo_fill fake_fill
#define uart_irq_tx_enable fake_enable
#define uart_irq_tx_disable fake_disable
#define kfsw_uart_open_all fixture_open_all
#define kfsw_uart_get_info fixture_get_info
#define kfsw_uart_visit fixture_visit
#define kfsw_uart_test_link fixture_test_link
#include "uart.c"
#undef kfsw_time_monotonic_ms
#undef k_work_reschedule

static struct kfsw_uart_context *reset_context(void)
{
	struct kfsw_uart_context *context = &uart_contexts[0];

	k_timer_stop(&context->link_retry);
	(void)k_work_cancel_delayable(&context->link_work);
	memset(context, 0, sizeof(*context));
	context->config = &uart_configs[0];
	kfsw_uart_link_prepare(context);
	opened = true;
	context->receiver_opened = true;
	fixture_now = -1;
	enable_hook = NULL;
	single_tx_callback = false;
	ready = 0;
	drained = 0;
	fill_override = 0;
	tx_enabled = false;
	return context;
}

static void start_local(struct kfsw_uart_context *context, uint64_t token)
{
	atomic_set(&context->tx_owner, KFSW_UART_TX_LINK);
	zassert_ok(kfsw_uart_link_engine_begin(&context->engine, k_uptime_get(), token));
	load_wire(context);
	arm_link_tx(context);
}

static void peer_request(struct kfsw_uart_context *context)
{
	struct kfsw_uart_link_engine peer;

	kfsw_uart_link_engine_init(&peer, 115200, 0, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&peer, k_uptime_get(), 99));
	kfsw_uart_ingest(context, peer.tx, peer.tx_len, 0, NULL);
}

ZTEST(uart_glue, test_shared_delimiter_forwarding_capacity)
{
	struct kfsw_uart_context *context = reset_context();
	const uint8_t input[] = {0xC0, 0, 'X', 0xC0, 0, 'Y', 0xC0, 0, 'Z', 0xC0};
	const uint8_t expected[] = {0xC0, 0, 'X', 0xC0, 0xC0, 0, 'Y', 0xC0, 0xC0, 0, 'Z', 0xC0};

	memset(context->forward, 0xAA, sizeof(context->forward));
	kfsw_uart_ingest(context, input, sizeof(input), 0, NULL);
	zassert_mem_equal(context->forward, expected, sizeof(expected));
	zassert_equal(context->engine.drops, 0);
}

ZTEST(uart_glue, test_pending_caller_result_cannot_be_replaced)
{
	struct kfsw_uart_context *context = reset_context();
	struct kfsw_uart_test_result result;

	context->caller_active = true;
	context->engine.finished = true;
	zassert_equal(fixture_test_link(NULL, &result), -EBUSY);
	zassert_true(context->engine.finished);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
}

ZTEST(uart_glue, test_stale_finished_does_not_release_owner)
{
	struct kfsw_uart_context *context = reset_context();
	const uint8_t ordinary[] = {0xC0, 0, 1, 0xC0};

	context->engine.finished = true;
	atomic_set(&context->tx_owner, KFSW_UART_TX_LINK);
	context->wire_active = true;
	kfsw_uart_ingest(context, ordinary, sizeof(ordinary), 0, NULL);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_LINK);
	zassert_true(context->wire_active);
	zassert_equal(k_sem_count_get(&context->link_done), 0);
}

ZTEST(uart_glue, test_busy_caller_keeps_retry_timer)
{
	struct kfsw_uart_context *context = reset_context();
	struct kfsw_uart_test_result result;

	start_local(context, 42);
	/* Blocked before the first byte: the retry timer is the only wakeup. */
	k_timer_start(&context->link_retry, K_MSEC(500), K_NO_WAIT);
	zassert_equal(fixture_test_link(NULL, &result), -EBUSY);
	zassert_true(k_timer_remaining_get(&context->link_retry) > 0);
	zassert_true(context->wire_active);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_INIT_TX);
}

ZTEST(uart_glue, test_initiator_cleanup_preserves_responder)
{
	struct kfsw_uart_context *context = reset_context();

	context->engine.finished = true;
	peer_request(context);
	(void)k_work_cancel_delayable(&context->link_work);
	link_respond(&context->link_work.work);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_RESP_TX);
	finish_initiator(context);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_LINK);
	zassert_true(context->wire_active);
	zassert_true(context->timer_live);
	ready = 1;
	drained = 1;
	while (context->wire_active) {
		kfsw_uart_link_service(context);
	}
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_IDLE);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
}

#if !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
ZTEST(uart_glue, test_start_while_responding_and_csp_rejection)
{
	struct kfsw_uart_context *context = reset_context();
	struct kfsw_uart_test_result result;
	csp_iface_t iface = {.driver_data = context};

	peer_request(context);
	(void)k_work_cancel_delayable(&context->link_work);
	link_respond(&context->link_work.work);
	zassert_equal(fixture_test_link(NULL, &result), -EBUSY);
	zassert_equal(owned_kiss_tx(&iface, 0, NULL, 0), CSP_ERR_BUSY);
	zassert_equal(atomic_get(&context->poll_rejected), 1);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_RESP_TX);
	zassert_true(context->timer_live);
}

#endif

static void check_quarantine(struct kfsw_uart_context *context)
{
	const struct device *device = context->config->device;

	drained = 1;
	try_clear_quarantine(context);
	zassert_true(tx_enabled);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_QUARANTINE);
#if !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
	drained = -ENOTSUP;
	polling_uart_irq(device, context);
	zassert_false(tx_enabled);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_QUARANTINE);
	drained = 1;
	try_clear_quarantine(context);
	polling_uart_irq(device, context);
	zassert_false(tx_enabled);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
#else
	/* comms_uart_irq exercises the interrupt transport's callback. */
	fake_disable(device);
#endif
}

ZTEST(uart_glue, test_responder_waits_for_csp_and_expires)
{
	struct kfsw_uart_context *context = reset_context();

	atomic_set(&context->tx_owner, KFSW_UART_TX_CSP);
	peer_request(context);
	(void)k_work_cancel_delayable(&context->link_work);
	link_respond(&context->link_work.work);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_RESP_ARM);
	atomic_set(&context->tx_owner, KFSW_UART_TX_FREE);
	(void)k_work_cancel_delayable(&context->link_work);
	link_respond(&context->link_work.work);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_RESP_TX);
	/* A responder must also recover if the transmitter never drains. */
	context->engine.deadline_ms = k_uptime_get();
	link_retry(&context->link_retry);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_IDLE);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_QUARANTINE);
	check_quarantine(context);
}

/* A real timer expiry runs this service in interrupt context. No further
 * hardware interrupts arrive after one partial fill or while awaiting drain.
 */
static void service_on_enable(void)
{
	(void)kfsw_uart_link_service(&uart_contexts[0]);
}

ZTEST(uart_glue, test_invalid_fifo_results_stop_link_tx_immediately)
{
	const int invalid[] = {-ENOSYS, -ETIMEDOUT, KFSW_UART_LINK_TX_CHUNK + 1};

	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		struct kfsw_uart_context *context = reset_context();

		ready = 1;
		fill_override = invalid[i];
		enable_hook = service_on_enable;
		start_local(context, 42);
		zassert_true(context->engine.finished);
		zassert_equal(context->engine.result.error, -EIO);
		zassert_equal(context->wire_off, 0U);
		zassert_equal(context->engine.tx_sent, 0U);
		zassert_false(tx_enabled);
		zassert_false(context->timer_live);
		zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_QUARANTINE);
	}
}

ZTEST(uart_glue, test_responder_deadline_without_tx_interrupts)
{
	for (int waiting_drain = 0; waiting_drain < 2; waiting_drain++) {
		struct kfsw_uart_context *context = reset_context();
		int64_t start;

		peer_request(context);
		(void)k_work_cancel_delayable(&context->link_work);
		link_respond(&context->link_work.work);
		start = k_uptime_get();
		context->engine.deadline_ms = start + 80;
		context->wire_deadline_ms = start + 80;
		if (waiting_drain) {
			context->wire_off = context->wire_len;
		}
		ready = 1;
		single_tx_callback = true;
		enable_hook = service_on_enable;
		k_msleep(10);
		enable_hook = NULL;
		zassert_true(context->wire_active);
		zassert_true(context->wire_off > 0);
		if (waiting_drain) {
			zassert_equal(context->wire_off, context->wire_len);
		}
		zassert_true(k_timer_remaining_get(&context->link_retry) > 0,
			     "responder lost its only deadline wakeup");
		k_msleep(100);
		zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_IDLE);
		zassert_false(context->timer_live);
		zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_QUARANTINE);
		check_quarantine(context);
	}
}

#if !CONFIG_KFSW_CSP_UART_INTERRUPT_DRIVEN
static struct k_thread sender_threads[2];
K_THREAD_STACK_ARRAY_DEFINE(sender_stacks, 2, 2048);
static K_SEM_DEFINE(sender_entered, 0, 1);
static K_SEM_DEFINE(sender_release, 0, 1);
static K_SEM_DEFINE(sender_started, 0, 2);
static K_SEM_DEFINE(sender_done, 0, 2);
static atomic_t sender_calls;
static int sender_results[2];
static csp_iface_t sender_iface;

static int blocked_tx(void *driver, const uint8_t *data, size_t length)
{
	ARG_UNUSED(driver);
	ARG_UNUSED(data);
	ARG_UNUSED(length);
	if (atomic_inc(&sender_calls) == 0) {
		k_sem_give(&sender_entered);
		(void)k_sem_take(&sender_release, K_FOREVER);
	}
	return CSP_ERR_NONE;
}

static void send_packet(void *index, void *b, void *c)
{
	int i = POINTER_TO_INT(index);
	csp_packet_t *packet = csp_buffer_get(1);

	ARG_UNUSED(b);
	ARG_UNUSED(c);
	zassert_not_null(packet);
	packet->length = 1;
	packet->data[0] = (uint8_t)i;
	k_sem_give(&sender_started);
	sender_results[i] = owned_kiss_tx(&sender_iface, 0, packet, 0);
	if (sender_results[i] != CSP_ERR_NONE) {
		csp_buffer_free(packet);
	}
	k_sem_give(&sender_done);
}

ZTEST(uart_glue, test_two_csp_senders_wait_and_both_send)
{
	struct kfsw_uart_context *context = reset_context();
	csp_kiss_interface_data_t kiss = {.tx_func = blocked_tx};

	zassert_ok(kfsw_csp_init());
	sender_iface = (csp_iface_t){.driver_data = context, .interface_data = &kiss};
	atomic_set(&sender_calls, 0);
	for (int i = 0; i < 2; i++) {
		k_thread_create(&sender_threads[i], sender_stacks[i],
				K_THREAD_STACK_SIZEOF(sender_stacks[i]), send_packet,
				INT_TO_POINTER(i), NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
		zassert_ok(k_sem_take(&sender_started, K_MSEC(100)));
		if (i == 0) {
			zassert_ok(k_sem_take(&sender_entered, K_MSEC(100)));
		}
	}
	/* Both senders have run; the first holds the actual KISS transmit path. */
	zassert_equal(k_sem_take(&sender_done, K_MSEC(20)), -EAGAIN,
		      "overlapping sender returned instead of waiting");
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_CSP);
	k_sem_give(&sender_release);
	for (int i = 0; i < 2; i++) {
		zassert_ok(k_thread_join(&sender_threads[i], K_MSEC(100)));
		zassert_equal(sender_results[i], CSP_ERR_NONE);
		zassert_ok(k_sem_take(&sender_done, K_NO_WAIT));
	}
	zassert_true(atomic_get(&sender_calls) >= 6);
	zassert_equal(atomic_get(&context->poll_rejected), 0);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
}

#endif

ZTEST(uart_glue, test_simultaneous_tests_and_repeat)
{
	struct kfsw_uart_context *context = reset_context();
	static struct kfsw_uart_context peer;

	memset(&peer, 0, sizeof(peer));
	peer.config = &uart_configs[0];
	kfsw_uart_link_prepare(&peer);
	for (int i = 0; i < 2; i++) {
		start_local(context, 42);
		start_local(&peer, 99);
		kfsw_uart_ingest(context, peer.wire, peer.wire_len, 0, NULL);
		kfsw_uart_ingest(&peer, context->wire, context->wire_len, 0, NULL);
		zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_INIT_TX);
		zassert_equal(peer.engine.phase, KFSW_UART_LINK_PHASE_INIT_TX);
		zassert_false(context->engine.saw_drop);
		zassert_false(peer.engine.saw_drop);
		zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_LINK);
		ready = 1;
		drained = 1;
		while (context->wire_active || peer.wire_active) {
			kfsw_uart_link_service(context);
			kfsw_uart_link_service(&peer);
		}
		finish_initiator(context);
		finish_initiator(&peer);
		zassert_true(context->engine.finished);
		zassert_true(peer.engine.finished);
		zassert_equal(context->engine.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
		zassert_equal(peer.engine.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
		zassert_equal(context->engine.result.cause, KFSW_UART_TEST_CAUSE_UNDETERMINED);
		zassert_equal(peer.engine.result.cause, KFSW_UART_TEST_CAUSE_UNDETERMINED);
		zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
		zassert_equal(atomic_get(&peer.tx_owner), KFSW_UART_TX_FREE);
	}
	k_timer_stop(&peer.link_retry);
}

static struct k_thread caller_thread;
K_THREAD_STACK_DEFINE(caller_stack, 4096);
static int caller_rc;
static struct kfsw_uart_test_result caller_result;

static void run_caller(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	caller_rc = fixture_test_link(NULL, &caller_result);
}

ZTEST(uart_glue, test_early_wake_finishes_and_repeats)
{
	struct kfsw_uart_context *context = reset_context();

	for (int i = 0; i < 3; i++) {
		k_thread_create(&caller_thread, caller_stack, K_THREAD_STACK_SIZEOF(caller_stack),
				run_caller, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
		int64_t deadline = k_uptime_get() + 100;
		while (!context->caller_active && k_uptime_get() < deadline) {
			k_msleep(1);
		}
		zassert_true(context->caller_active);
		ready = 1;
		drained = 1;
		while (context->wire_active) {
			kfsw_uart_link_service(context);
		}
		if (i == 2) {
			/* A missing verdict must never become API success. */
			k_spinlock_key_t key = k_spin_lock(&context->link_lock);
			context->engine.phase = KFSW_UART_LINK_PHASE_IDLE;
			context->engine.finished = true;
			context->engine.reserved = false;
			context->engine.token_valid = false;
			context->engine.result.error = 0;
			context->engine.result.verdict = KFSW_UART_TEST_NONE;
			context->timer_live = false;
			release_link_owner(context);
			k_spin_unlock(&context->link_lock, key);
		}
		k_sem_give(&context->link_done);
		zassert_ok(k_thread_join(&caller_thread, K_MSEC(100)));
		zassert_equal(caller_rc, -ETIMEDOUT);
		zassert_equal(caller_result.verdict,
			      i == 2 ? KFSW_UART_TEST_NONE : KFSW_UART_TEST_NO_RESPONSE);
		zassert_false(context->engine.reserved);
		zassert_false(context->caller_active);
		zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_IDLE);
		zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
	}
}

/* State-machine scenarios use production ingest, including its counter ordering. */
static struct kfsw_uart_context receive_contexts[2];
static struct kfsw_uart_link_engine *receive_engines[2];

void fixture_engine_init(struct kfsw_uart_link_engine *engine, uint32_t baud, uint8_t flags,
			 bool enabled, bool settings_ok)
{
	static size_t next;
	size_t slot;

	for (slot = 0U; slot < ARRAY_SIZE(receive_engines); slot++) {
		if (receive_engines[slot] == engine) {
			break;
		}
	}
	if (slot == ARRAY_SIZE(receive_engines)) {
		slot = next++ % ARRAY_SIZE(receive_engines);
	}
	receive_engines[slot] = engine;
	memset(&receive_contexts[slot], 0, sizeof(receive_contexts[slot]));
	k_sem_init(&receive_contexts[slot].link_done, 0, 1);
	kfsw_uart_link_engine_init(engine, baud, flags, enabled, settings_ok);
}

size_t fixture_feed(struct kfsw_uart_link_engine *engine, const uint8_t *data, size_t length,
		    int64_t now, int hw, uint8_t *csp, size_t capacity)
{
	struct kfsw_uart_context *context = NULL;

	for (size_t i = 0U; i < ARRAY_SIZE(receive_engines); i++) {
		if (receive_engines[i] == engine) {
			context = &receive_contexts[i];
			break;
		}
	}
	zassert_not_null(context);
	if (context == NULL) {
		return 0U;
	}
	static csp_iface_t iface;

	context->interface = &iface;
	context->engine = *engine;
	forwarded_length = 0U;
	fixture_now = now;
	deterministic_receive = true;
	memset(context->forward, 0xAA, sizeof(context->forward));
	kfsw_uart_ingest(context, data, length, hw, NULL);
	deterministic_receive = false;
	fixture_now = -1;
	*engine = context->engine;
	size_t copied = forwarded_length;

	zassert_true(copied <= capacity);
	if (copied > 0U) {
		memcpy(csp, context->forward, copied);
	}
	return copied;
}

ZTEST(uart_glue, test_framing_error_at_deadline_belongs_to_next_interval)
{
	struct kfsw_uart_context *context = reset_context();
	const uint8_t input[] = {0xC0};

	start_local(context, 42);
	k_timer_stop(&context->link_retry);
	context->wire_off = context->wire_len;
	drained = 1;
	zassert_true(kfsw_uart_link_service(context));
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_INIT_WAIT);
	fixture_now = context->engine.deadline_ms;
	kfsw_uart_ingest(context, input, sizeof(input), UART_ERROR_FRAMING, NULL);
	fixture_now = -1;
	zassert_equal(context->engine.result.verdict, KFSW_UART_TEST_NO_RESPONSE);
	zassert_equal(context->engine.result.delta_framing, 0U);
	zassert_equal(context->engine.hw_framing, 1U);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
	zassert_ok(k_sem_take(&context->link_done, K_NO_WAIT));
}

ZTEST(uart_glue, test_malformed_then_matching_response_cannot_pass)
{
	for (int fragmented = 0; fragmented < 2; fragmented++) {
		struct kfsw_uart_context *context = reset_context();
		struct kfsw_uart_link_fields fields = {
			.version = KFSW_UART_LINK_VERSION,
			.type = KFSW_UART_LINK_RESPONSE,
			.token = 42,
			.initiator_baud = 115200,
			.responder_baud = 115200,
		};
		uint8_t body[KFSW_UART_LINK_BODY_SIZE];
		uint8_t batch[4 + KFSW_UART_LINK_WIRE_MAX] = {0xC0, 0x0E, 1, 0xC0};

		start_local(context, 42);
		ready = drained = 1;
		while (context->wire_active) {
			kfsw_uart_link_service(context);
		}
		kfsw_uart_link_pattern(fields.pattern, true);
		kfsw_uart_link_fill(body, &fields);
		size_t length = 4 + kfsw_uart_link_encode(body, batch + 4, sizeof(batch) - 4);

		for (size_t offset = 0U; offset < length;) {
			size_t chunk = fragmented ? 1U : length;

			kfsw_uart_ingest(context, batch + offset, chunk, 0, NULL);
			offset += chunk;
		}
		zassert_false(context->engine.finished);
		kfsw_uart_link_engine_tick(&context->engine, context->engine.deadline_ms - 1);
		zassert_false(context->engine.finished);
		kfsw_uart_link_engine_tick(&context->engine, context->engine.deadline_ms);
		zassert_equal(context->engine.result.verdict, KFSW_UART_TEST_RX_CORRUPT);
		zassert_equal(context->engine.result.delta_malformed, 1);
		zassert_equal(context->engine.result.rx_bytes, length);
	}
}

ZTEST(uart_glue, test_synchronous_transmit_progresses_from_timer_and_completes)
{
	struct kfsw_uart_context *context = reset_context();

	ready = 1;
	enable_hook = service_on_enable;
	start_local(context, 42);
	zassert_true(context->wire_off > 0U);
	for (int i = 0; i < 200 && context->wire_off < context->wire_len; i++) {
		k_msleep(1);
	}
	zassert_equal(context->wire_off, context->wire_len);
	zassert_true(context->wire_active);
	drained = 1;
	for (int i = 0; i < 200 && context->wire_active; i++) {
		k_msleep(1);
	}
	zassert_false(context->wire_active);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_INIT_WAIT);
	zassert_false(context->engine.quarantine);
	/* A delayed enable can arrive after the link has entered its reply wait. */
	fake_enable(context->config->device);
	zassert_false(tx_enabled);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_INIT_WAIT);
	enable_hook = NULL;
}

ZTEST(uart_glue, test_api_success_and_begin_clears_only_admitted_attempt)
{
	struct kfsw_uart_context *context = reset_context();
	struct kfsw_uart_test_result busy;
	struct kfsw_uart_link_fields fields = {
		.version = KFSW_UART_LINK_VERSION,
		.type = KFSW_UART_LINK_RESPONSE,
		.initiator_baud = 115200,
		.responder_baud = 115200,
	};
	uint8_t body[KFSW_UART_LINK_BODY_SIZE];
	uint8_t response[KFSW_UART_LINK_WIRE_MAX];

#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
	atomic_set(&context->transport.link_hw, UART_ERROR_PARITY);
#endif
	ready = drained = 1;
	enable_hook = service_on_enable;
	k_thread_create(&caller_thread, caller_stack, K_THREAD_STACK_SIZEOF(caller_stack),
			run_caller, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	for (int i = 0; i < 200 && !context->caller_active; i++) {
		k_msleep(1);
	}
	zassert_true(context->caller_active);
#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
	zassert_equal(atomic_get(&context->transport.link_hw), 0);
	atomic_set(&context->transport.link_hw, UART_ERROR_OVERRUN);
#endif
	zassert_equal(fixture_test_link(NULL, &busy), -EBUSY);
#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
	zassert_equal(atomic_get(&context->transport.link_hw), UART_ERROR_OVERRUN);
#endif
	for (int i = 0; i < 200 && context->wire_active; i++) {
		k_msleep(1);
	}
	zassert_false(context->wire_active);
	fields.token = context->engine.token;
	kfsw_uart_link_pattern(fields.pattern, true);
	kfsw_uart_link_fill(body, &fields);
	size_t length = kfsw_uart_link_encode(body, response, sizeof(response));

	kfsw_uart_ingest(context, response, length, 0, NULL);
	zassert_ok(k_thread_join(&caller_thread, K_SECONDS(5)));
	zassert_ok(caller_rc);
	zassert_equal(caller_result.verdict, KFSW_UART_TEST_PASS);
	zassert_equal(caller_result.rx_bytes, length);
	zassert_equal(caller_result.delta_parity, 0);
	enable_hook = NULL;
}

static void after_test(void *fixture)
{
	ARG_UNUSED(fixture);
	k_timer_stop(&uart_contexts[0].link_retry);
	(void)k_work_cancel_delayable(&uart_contexts[0].link_work);
}

ZTEST_SUITE(uart_glue, NULL, NULL, NULL, after_test, NULL);
