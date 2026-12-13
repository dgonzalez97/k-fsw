#include <zephyr/ztest.h>
#include <csp/interfaces/csp_if_kiss.h>

static size_t forwarded;
static void capture_csp(csp_iface_t *iface, const uint8_t *data, size_t length, void *woken)
{
	ARG_UNUSED(iface);
	ARG_UNUSED(data);
	ARG_UNUSED(woken);
	forwarded += length;
}
#define csp_kiss_rx capture_csp
#define kfsw_uart_open_all fixture_open_all
#define kfsw_uart_get_info fixture_get_info
#define kfsw_uart_visit fixture_visit
#define kfsw_uart_test_link fixture_test_link
#include "uart.c"

ZTEST(uart_disabled, test_default_off_refuses_and_preserves_csp)
{
	struct kfsw_uart_context *context = &uart_contexts[0];
	static csp_iface_t iface;
	struct kfsw_uart_test_result result;
	struct kfsw_uart_link_engine peer;
	const uint8_t ordinary[] = {0xC0, 0, 'X', 0xC0};

	zassert_false(IS_ENABLED(CONFIG_KFSW_CSP_UART_LINK_TEST));
	zassert_equal(fixture_test_link("missing", &result), -ENODEV);
	zassert_is_null(result.interface_name);
	zassert_equal(fixture_test_link("KISS", &result), -ENODEV);
	zassert_not_null(result.interface_name);
	context->config = &uart_configs[0];
	context->interface = &iface;
	context->receiver_opened = true;
	kfsw_uart_link_prepare(context);
	opened = true;
	zassert_equal(fixture_test_link(NULL, &result), -ENOTSUP);
	zassert_equal(strcmp(result.reason, "link test disabled"), 0);
	kfsw_uart_link_engine_init(&peer, 115200, 0, true, true);
	zassert_ok(kfsw_uart_link_engine_begin(&peer, 0, 42));
	kfsw_uart_ingest(context, peer.tx, peer.tx_len, 0, NULL);
	zassert_equal(context->engine.phase, KFSW_UART_LINK_PHASE_IDLE);
	zassert_false(context->engine.tx_kick);
	zassert_equal(atomic_get(&context->tx_owner), KFSW_UART_TX_FREE);
	zassert_equal(forwarded, 0);
	kfsw_uart_ingest(context, ordinary, sizeof(ordinary), 0, NULL);
	zassert_equal(forwarded, sizeof(ordinary));
	zassert_mem_equal(context->forward, ordinary, sizeof(ordinary));
}

ZTEST_SUITE(uart_disabled, NULL, NULL, NULL, NULL, NULL);
