#ifndef KFSW_APP_SHELL_SOURCE_H
#define KFSW_APP_SHELL_SOURCE_H

#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_uart.h>
#include <kfsw/services/authority.h>

/** Only the physical debug shell carries shell authority; capture shells do not. */
static inline struct kfsw_command_source kfsw_shell_source(const struct shell *sh)
{
	struct kfsw_command_source source = {0};
#if CONFIG_SHELL_BACKEND_SERIAL
	source.shell = sh != NULL && sh == shell_backend_uart_get_ptr();
#else
	ARG_UNUSED(sh);
#endif
	return source;
}

#endif
