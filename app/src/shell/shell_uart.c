#include <errno.h>

#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include <csp/csp_error.h>

#include <kfsw/comms/csp.h>
#include <kfsw/comms/uart.h>

#include "shell_remote.h"

#define KFSW_UART_TEST_TIMEOUT_MS 1000U

static bool print_uart_info(const struct kfsw_uart_info *info, void *context)
{
	const struct shell *sh = context;

	shell_print(sh, "UART transport: %s", info->interface_name);
	shell_print(sh, "device: %s", info->device_name);
	shell_print(sh, "baudrate: %u", info->baudrate);
	shell_print(sh, "configuration: 8N1, flow control none");
	shell_print(sh, "ready: %s", info->ready ? "yes" : "no");
	shell_print(sh, "receiver_opened: %s", info->receiver_opened ? "yes" : "no");
	shell_print(sh, "rx_passes: %u", info->rx_passes);
	shell_print(sh, "CSP interface: %s", info->interface_name);
	shell_print(sh, "CSP node: %u/%u", info->node, info->prefix_length);
	shell_print(sh, "KISS tx=%u rx=%u txerr=%u rxerr=%u drop=%u frame=%u", info->tx_packets,
		    info->rx_packets, info->tx_errors, info->rx_errors, info->dropped_packets,
		    info->frame_errors);

#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
	shell_print(sh, "UART TX admitted=%u completed=%u rejected=%u failed=%u last_error=%d",
		    info->tx_admitted, info->tx_completed, info->tx_rejected, info->tx_failed,
		    info->tx_last_error);
	shell_print(sh, "UART RX last_error=%d irq_max_us=%u irq_over_budget=%u",
		    info->rx_last_error, info->rx_irq_max_us, info->rx_irq_over_budget);
#endif

	return true;
}

static int cmd_uart_info(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	kfsw_uart_visit(print_uart_info, (void *)sh);
	return 0;
}

static int cmd_uart_test(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_uart_test_result test_result;
	uint16_t node;
	int result;

	ARG_UNUSED(argc);
	result = kfsw_shell_parse_node(sh, argv[1], &node);
	if (result != 0) {
		return result;
	}

	result = kfsw_uart_test_peer(node, KFSW_UART_TEST_TIMEOUT_MS, &test_result);
	if (result == CSP_ERR_NOTSUP) {
		shell_error(sh, "UART CSP test: node %u is not reached through a UART", node);
		return -ENOTSUP;
	}
	if (result == CSP_ERR_TIMEDOUT) {
		return kfsw_shell_remote_failed(sh, "comms uart test", node, -ETIMEDOUT);
	}
	if (result != 0) {
		shell_error(sh, "UART CSP test: FAIL (%d)", result);
		return result;
	}

	shell_print(sh, "UART CSP test: PASS");
	shell_print(sh, "peer: %u", test_result.peer);
	shell_print(sh, "interface: %s", test_result.interface_name);
	shell_print(sh, "rtt_ms: %u.%03u", test_result.round_trip_us / 1000U,
		    test_result.round_trip_us % 1000U);

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(uart_commands,
	SHELL_CMD_ARG(info, NULL, "Show each dedicated CSP UART status", cmd_uart_info, 1, 0),
	SHELL_CMD_ARG(test, NULL, "Ping a node through a UART: test <node>", cmd_uart_test, 2, 0),
	SHELL_SUBCMD_SET_END);

SHELL_SUBCMD_ADD((comms), uart, &uart_commands, "CSP over UART, KISS framed.", NULL, 1, 0);
