/* Exercise the transport composition with deterministic UART backpressure. */
#include <zephyr/drivers/uart.h>
#include <zephyr/ztest.h>

static int ready;
static int drained;
static void (*enable_hook)(void);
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
	return size;
}
static void fake_enable(const struct device *dev)
{
	ARG_UNUSED(dev);
	if (enable_hook != NULL) {
		enable_hook();
	}
}
static void fake_disable(const struct device *dev)
{
	ARG_UNUSED(dev);
}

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

static struct kfsw_uart_context *reset_context(void)
{
	struct kfsw_uart_context *context = &uart_contexts[0];

	k_timer_stop(&context->link_retry);
	(void)k_work_cancel_delayable(&context->link_work);
	memset(context, 0, sizeof(*context));
	context->config = &uart_configs[0];
	kfsw_uart_link_prepare(context);
	opened = true;
	enable_hook = NULL;
	ready = 0;
	drained = 0;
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
	try_clear_quarantine(context);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_QUARANTINE);
	drained = 1;
	try_clear_quarantine(context);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
}

/* A real timer expiry runs this service in interrupt context. No further
 * hardware interrupts arrive after one partial fill or while awaiting drain.
 */
static void service_on_enable(void)
{
	(void)kfsw_uart_link_service(&uart_contexts[0]);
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
		enable_hook = service_on_enable;
		k_msleep(10);
		enable_hook = NULL;
		zassert_true(context->wire_active);
		zassert_true(context->wire_off > 0);
		zassert_equal(context->wire_off == context->wire_len, waiting_drain);
		zassert_true(k_timer_remaining_get(&context->link_retry) > 0,
			     "responder lost its only deadline wakeup");
		k_msleep(100);
		zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_IDLE);
		zassert_false(context->timer_live);
		zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_QUARANTINE);
		drained = 1;
		try_clear_quarantine(context);
		zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
	}
}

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

static void after_test(void *fixture)
{
	ARG_UNUSED(fixture);
	k_timer_stop(&uart_contexts[0].link_retry);
	(void)k_work_cancel_delayable(&uart_contexts[0].link_work);
}

ZTEST_SUITE(uart_glue, NULL, NULL, NULL, after_test, NULL);
