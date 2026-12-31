#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <csp/csp.h>
#include <csp/csp_iflist.h>
#include <csp/drivers/can_zephyr.h>
#include <csp/drivers/usart.h>
#include <kfsw/comms/csp.h>

static unsigned int can_opens;

int __real_csp_usart_open(const csp_usart_conf_t *conf, csp_usart_callback_t callback,
			  void *user_data, csp_usart_fd_t *fd);

int __wrap_csp_usart_open(const csp_usart_conf_t *conf, csp_usart_callback_t callback,
			  void *user_data, csp_usart_fd_t *fd)
{
	return KISS_FAILS ? CSP_ERR_DRIVER : __real_csp_usart_open(conf, callback, user_data, fd);
}

int __real_csp_can_open_and_add_interface(const struct device *device, const char *ifname,
					  uint16_t node_id, uint32_t bitrate, uint16_t filter_addr,
					  uint16_t filter_mask, csp_iface_t **return_iface);

int __wrap_csp_can_open_and_add_interface(const struct device *device, const char *ifname,
					  uint16_t node_id, uint32_t bitrate, uint16_t filter_addr,
					  uint16_t filter_mask, csp_iface_t **return_iface)
{
	can_opens++;
	return CAN_FAILS ? CSP_ERR_DRIVER
			 : __real_csp_can_open_and_add_interface(device, ifname, node_id, bitrate,
								 filter_addr, filter_mask,
								 return_iface);
}

static void check_link(uint16_t node, const char *expected)
{
	struct kfsw_csp_route_info route;

	if (expected == NULL) {
		zassert_equal(kfsw_csp_route_lookup(node, &route), -ENOENT);
		return;
	}
	zassert_ok(kfsw_csp_route_lookup(node, &route));
	zassert_str_equal(route.interface_name, expected);
}

static void check_counts(unsigned int failed_links, unsigned int skipped_routes)
{
	struct kfsw_csp_info info;

	zassert_ok(kfsw_csp_get_info(&info));
	zassert_equal(info.failed_links, failed_links);
	zassert_equal(info.skipped_routes, skipped_routes);
}

ZTEST(comms_links, test_one_failed_link_leaves_the_other_working)
{
	int result = kfsw_csp_init();

	zassert_equal(can_opens, 1U, "CAN was not tried");
	zassert_equal(csp_iflist_get_by_name("KISS") != NULL, !KISS_FAILS);
	zassert_equal(csp_iflist_get_by_name("CAN") != NULL, !CAN_FAILS);

	if (KISS_FAILS && CAN_FAILS) {
		zassert_equal(result, CSP_ERR_DRIVER);
		check_counts(2U, 0U);
		zassert_equal(kfsw_csp_init(), CSP_ERR_DRIVER);
		check_counts(2U, 0U);
		zassert_equal(kfsw_csp_start(), CSP_ERR_INVAL);
		return;
	}

	zassert_ok(result);
	if (KISS_FAILS) {
		check_counts(1U, 2U);
		check_link(17U, "CAN");
		check_link(16U, NULL);

		/* Nothing usable is left of this table: the one in effect stays. */
		zassert_equal(kfsw_csp_route_table_apply("0/0 KISS"), CSP_ERR_DRIVER);
		check_link(17U, "CAN");
		check_counts(1U, 2U);

		zassert_ok(kfsw_csp_route_table_apply("16 KISS,18 CAN 9,0/0 CAN"));
		check_counts(1U, 1U);
		check_link(16U, "CAN");
		zassert_equal(kfsw_csp_route_table_apply("16 KISS,,0/0 CAN"), CSP_ERR_INVAL);
	} else if (CAN_FAILS) {
		check_counts(1U, 1U);
		check_link(16U, "KISS");
		check_link(17U, "KISS");
	} else {
		check_counts(0U, 0U);
		check_link(16U, "KISS");
		check_link(17U, "CAN");
		/* With every link open, an unknown name is a mistake in the table. */
		zassert_equal(kfsw_csp_route_table_apply("5 NOPE,0/0 KISS"), CSP_ERR_INVAL);
		check_link(17U, "CAN");
	}
	zassert_ok(kfsw_csp_init());
	zassert_equal(can_opens, 1U);
	zassert_ok(kfsw_csp_start());
}

ZTEST_SUITE(comms_links, NULL, NULL, NULL, NULL, NULL);
