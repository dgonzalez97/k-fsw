#include <errno.h>
#include <inttypes.h>

#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include <kfsw/comms/uart.h>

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
	shell_print(sh, "raw_rx: %u", info->raw_rx_bytes);
	if (info->hw_errors_available) {
		shell_print(sh, "hw_framing: %u", info->hw_framing);
		shell_print(sh, "hw_parity: %u", info->hw_parity);
		shell_print(sh, "hw_overrun: %u", info->hw_overrun);
	} else {
		shell_print(sh, "hw_framing: unavailable");
		shell_print(sh, "hw_parity: unavailable");
		shell_print(sh, "hw_overrun: unavailable");
	}
	shell_print(sh, "link_test attempts=%u passes=%u failures=%u malformed=%u drops=%u",
		    info->link_attempts, info->link_passes, info->link_failures,
		    info->link_malformed, info->link_drops);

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

static const char *verdict_name(enum kfsw_uart_test_verdict verdict)
{
	switch (verdict) {
	case KFSW_UART_TEST_PASS:
		return "PASS";
	case KFSW_UART_TEST_BAUD_MISMATCH:
		return "BAUD_MISMATCH";
	case KFSW_UART_TEST_RX_CORRUPT:
		return "RX_CORRUPT";
	case KFSW_UART_TEST_NO_RESPONSE:
		return "NO_RESPONSE";
	case KFSW_UART_TEST_SELF_ECHO:
		return "SELF_ECHO";
	default:
		return "FAIL";
	}
}

static const char *cause_name(enum kfsw_uart_test_cause cause)
{
	switch (cause) {
	case KFSW_UART_TEST_CAUSE_SUSPECTED:
		return "suspected";
	case KFSW_UART_TEST_CAUSE_UNDETERMINED:
		return "undetermined";
	default:
		return "definitive";
	}
}

static bool print_interface_name(const struct kfsw_uart_info *info, void *context)
{
	shell_print(context, "interface: %s", info->interface_name);
	return true;
}

static void print_link_result(const struct shell *sh, const struct kfsw_uart_test_result *result)
{
	shell_print(sh,
		    "UART link test: %s interface=%s baud=%u remote_baud=%u evidence=%s "
		    "baud_verification=%s",
		    verdict_name(result->verdict),
		    result->interface_name != NULL ? result->interface_name : "",
		    result->local_baud, result->remote_baud,
		    result->evidence != NULL ? result->evidence : "",
		    result->baud_verification != NULL ? result->baud_verification : "");
	shell_print(sh, "token: 0x%016" PRIx64, result->token);
	shell_print(sh, "device: %s", result->device_name != NULL ? result->device_name : "");
	shell_print(sh, "configuration_source: %s",
		    result->configuration_source != NULL ? result->configuration_source : "");
	shell_print(sh, "cause: %s", cause_name(result->cause));
	shell_print(sh, "reason: %s", result->reason != NULL ? result->reason : "");
	shell_print(sh, "tx_bytes: %u", result->tx_bytes);
	shell_print(sh, "rx_bytes: %u", result->rx_bytes);
	shell_print(sh, "delta malformed=%u drops=%u", result->delta_malformed,
		    result->delta_drops);
	if (result->hw_errors_available) {
		shell_print(sh, "hw_framing: %u", result->delta_framing);
		shell_print(sh, "hw_parity: %u", result->delta_parity);
		shell_print(sh, "hw_overrun: %u", result->delta_overrun);
	} else {
		shell_print(sh, "hw_framing: unavailable");
		shell_print(sh, "hw_parity: unavailable");
		shell_print(sh, "hw_overrun: unavailable");
	}
	shell_print(sh, "CSP/KISS delta tx=%u rx=%u txerr=%u rxerr=%u drop=%u frame=%u",
		    result->delta_tx_packets, result->delta_rx_packets, result->delta_tx_errors,
		    result->delta_rx_errors, result->delta_dropped_packets,
		    result->delta_frame_errors);
}

static int cmd_uart_test(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_uart_test_result test_result;
	const char *interface_name = argc > 1 ? argv[1] : NULL;
	int result = kfsw_uart_test_link(interface_name, &test_result);

	if (result == -EINVAL) {
		shell_error(sh, "UART link test: interface name required");
		kfsw_uart_visit(print_interface_name, (void *)sh);
		return result;
	}
	if (result == -ENODEV && test_result.verdict == KFSW_UART_TEST_NONE &&
	    interface_name != NULL && test_result.interface_name == NULL) {
		shell_error(sh, "UART link test: no interface '%s'", interface_name);
		return result;
	}
	if (result == -ENODEV && test_result.interface_name != NULL) {
		shell_error(sh, "UART link test: interface '%s' has no open UART",
			    test_result.interface_name);
		return result;
	}
	print_link_result(sh, &test_result);
	return result;
}

SHELL_STATIC_SUBCMD_SET_CREATE(uart_commands,
	SHELL_CMD_ARG(info, NULL, "Show each dedicated CSP UART status", cmd_uart_info, 1, 0),
	SHELL_CMD_ARG(test, NULL, "Test one UART link: test [interface]", cmd_uart_test, 1, 1),
	SHELL_SUBCMD_SET_END);

SHELL_SUBCMD_ADD((comms), uart, &uart_commands, "CSP over UART, KISS framed.", NULL, 1, 0);
