#include <errno.h>

#include <zephyr/ztest.h>

#include <csp/csp.h>
#include <csp/csp_iflist.h>
#include <csp/drivers/usart.h>

#include <kfsw/comms/csp.h>
#include <kfsw/comms/uart.h>

static unsigned int open_calls;
static unsigned int attach_calls;
static bool inject_failure = true;

int __real_csp_usart_open(const csp_usart_conf_t *conf, csp_usart_callback_t callback,
			  void *user_data, csp_usart_fd_t *fd);

int __wrap_csp_usart_open(const csp_usart_conf_t *conf, csp_usart_callback_t callback,
			  void *user_data, csp_usart_fd_t *fd)
{
	open_calls++;
	if (inject_failure && ((UART_OPEN_FAILURE == 1 && open_calls == 1U) ||
			       (UART_OPEN_FAILURE == 2 && open_calls == 2U))) {
		return CSP_ERR_DRIVER;
	}
	return __real_csp_usart_open(conf, callback, user_data, fd);
}

#if CONFIG_KFSW_CSP_UART_CODEC
int __wrap_kfsw_uart_codec_attach(csp_iface_t *iface)
{
	zassert_not_null(iface);
	attach_calls++;
	return inject_failure && UART_OPEN_FAILURE == 3 && attach_calls == 2U ? -EIO : 0;
}

bool __wrap_kfsw_uart_codec_selects(const char *name)
{
	ARG_UNUSED(name);
	return UART_OPEN_FAILURE != 4;
}
#endif

static bool check_context(const struct kfsw_uart_info *info, void *context)
{
	bool is_open = csp_iflist_get_by_name(info->interface_name) != NULL;
	unsigned int *count = context;

	zassert_equal(info->interface_started, is_open);
	zassert_equal(info->receiver_opened, is_open);
	zassert_equal(info->rx_passes > 0U, is_open);
	*count += is_open ? 1U : 0U;
	return true;
}

ZTEST(comms_uart_validation, test_open_result_is_stable)
{
	/* A codec for a link that does not exist refuses all, before any is open. */
	const bool refused = UART_OPEN_FAILURE == 4;
	const bool first_open = !refused && UART_OPEN_FAILURE != 1;
	const bool second_open = !refused && UART_OPEN_FAILURE != 2 && UART_OPEN_FAILURE != 3;
	const unsigned int links = (first_open ? 1U : 0U) + (second_open ? 1U : 0U);
	const int expected = refused ? -ENODEV : CSP_ERR_NONE;
	struct kfsw_csp_route_info route;
	struct kfsw_csp_info info;
	unsigned int contexts = 0U;

	zassert_equal(kfsw_csp_init(), expected);
	zassert_ok(kfsw_csp_get_info(&info));
	zassert_equal(info.initialized, !refused);
	zassert_equal(info.failed_links, 2U - links);
	if (UART_OPEN_FAILURE == 1 || UART_OPEN_FAILURE == 2) {
		const char *failed = UART_OPEN_FAILURE == 1 ? "KISS_1" : "KISS_2";
		struct kfsw_uart_test_result result;

		zassert_equal(kfsw_uart_test_link(failed, &result), -ENODEV);
		zassert_not_null(result.interface_name);
		zassert_str_equal(result.interface_name, failed);
		zassert_equal(kfsw_uart_test_link("missing", &result), -ENODEV);
		zassert_is_null(result.interface_name);
	}
	zassert_equal(csp_usart_rx_passes(NULL), 0U);
	k_sleep(K_MSEC(20));
	zassert_equal(open_calls, refused ? 0U : 2U);

	csp_iface_t *first = csp_iflist_get_by_name("KISS_1");
	csp_iface_t *second = csp_iflist_get_by_name("KISS_2");
	unsigned int initial_attach_calls = attach_calls;

	zassert_equal(first != NULL, first_open);
	zassert_equal(second != NULL, second_open);
	kfsw_uart_visit(check_context, &contexts);
	zassert_equal(contexts, links);
	if (!refused) {
		/* The compiled table is "0/0 KISS_1". */
		zassert_equal(kfsw_csp_route_lookup(9U, &route), first_open ? 0 : -ENOENT);
		zassert_equal(info.skipped_routes, first_open ? 0U : 1U);
	}

	inject_failure = false;
	for (unsigned int retry = 0U; retry < 2U; retry++) {
		zassert_equal(kfsw_csp_init(), expected);
		zassert_equal(open_calls, refused ? 0U : 2U);
		zassert_equal(attach_calls, initial_attach_calls);
		zassert_equal_ptr(csp_iflist_get_by_name("KISS_1"), first);
		zassert_equal_ptr(csp_iflist_get_by_name("KISS_2"), second);
	}
}

ZTEST_SUITE(comms_uart_validation, NULL, NULL, NULL, NULL, NULL);
