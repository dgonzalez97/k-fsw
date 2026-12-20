#ifndef KFSW_APP_SHELL_COMMAND_H
#define KFSW_APP_SHELL_COMMAND_H

#include <stddef.h>
#include <stdint.h>

#include <zephyr/shell/shell.h>

#include "shell_remote.h"

/** Node meaning "run it here" for kfsw_shell_run_command(). */
#define KFSW_SHELL_THIS_NODE 0U

/**
 * Run a registered command here or on another node and print its reply, one
 * field per line. Arguments are text and converted to the command's types. On a
 * remote node a last argument "--retry" sends the request with a ticket.
 */
int kfsw_shell_run_command(const struct shell *sh, uint16_t node, const char *name, size_t argc,
			   char **argv);

/** Print "key=value ..." one field per line; anything else as one line. */
void kfsw_shell_print_fields(const struct shell *sh, const char *text);

/** Map a validated flash/golden invocation to [pin] target size crc32. */
static inline size_t kfsw_shell_activation_args(char **out, const char *target, size_t argc,
						char **argv)
{
	size_t n = 0U;

	if (argc == 5U) {
		out[n++] = argv[2];
	}
	out[n++] = (char *)target;
	out[n++] = argv[argc - 2U];
	out[n++] = argv[argc - 1U];
	return n;
}

#endif
