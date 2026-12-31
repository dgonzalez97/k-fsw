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

/** Run a PIN-only command. A NULL target means this node, a NULL PIN is missing. */
int kfsw_shell_run_pin_command(const struct shell *sh, const char *name, const char *target,
			       char *pin);

/** Print "key=value ..." one field per line; anything else as one line. */
void kfsw_shell_print_fields(const struct shell *sh, const char *text);

#endif
