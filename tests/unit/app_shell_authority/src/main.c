#include <errno.h>
#include <zephyr/ztest.h>
#include <string.h>
#include <zephyr/shell/shell_history.h>
#include "shell_pin.h"
#include "shell_source.h"

ZTEST(shell_authority, test_only_debug_uart_shell_has_local_authority)
{
	static struct shell capture_shell;
	struct kfsw_command_source source = kfsw_shell_source(shell_backend_uart_get_ptr());
	zassert_true(source.shell);
	zassert_false(source.via_csp);
	zassert_false(source.authenticated);
	zassert_ok(kfsw_authority_check_shell(KFSW_AUTHORITY_IRREVERSIBLE, 1U, &source));
	source = kfsw_shell_source(&capture_shell);
	zassert_false(source.shell);
	zassert_equal(kfsw_authority_check_shell(KFSW_AUTHORITY_IRREVERSIBLE, 1U, &source),
		      -EACCES);
	source = kfsw_shell_source(NULL);
	zassert_false(source.shell);
	zassert_equal(kfsw_authority_check_shell(KFSW_AUTHORITY_ACTIVATION, 0U, &source), -EACCES);
}

static void newest_line(const struct shell *sh, char *line)
{
	uint16_t size = 0U;

	z_shell_history_mode_exit(sh->history);
	zassert_true(z_shell_history_get(sh->history, true, (uint8_t *)line, &size));
	z_shell_history_mode_exit(sh->history);
}

ZTEST(shell_authority, test_a_typed_pin_is_not_kept_in_the_history)
{
	const struct shell *sh = shell_backend_uart_get_ptr();
	char older[] = "param set 2 port 1234";
	char newest[] = "csp reboot 2 1234 --retry";
	char line[CONFIG_SHELL_CMD_BUFF_SIZE];

	z_shell_history_purge(sh->history);
	kfsw_shell_forget_pin(sh, "1234");
	z_shell_history_put(sh->history, (uint8_t *)older, strlen(older));
	z_shell_history_put(sh->history, (uint8_t *)newest, strlen(newest));
	kfsw_shell_forget_pin(sh, "1234");
	newest_line(sh, line);
	zassert_str_equal(line, "csp reboot 2 **** --retry");
	/* Refused ones may be a slip of the right one. */
	z_shell_history_put(sh->history, (uint8_t *)"ftp put 2 a b 987", 17U);
	zassert_equal(kfsw_shell_take_pin(sh, KFSW_AUTHORITY_ACTIVATION, "987"), -EINVAL);
	newest_line(sh, line);
	zassert_str_equal(line, "ftp put 2 a b ***");
	zassert_equal(kfsw_shell_take_pin(sh, KFSW_AUTHORITY_ACTIVATION, "12a4"), -EINVAL);
	zassert_equal(kfsw_shell_take_pin(sh, KFSW_AUTHORITY_ACTIVATION, "12345"), -EINVAL);
	zassert_ok(kfsw_shell_take_pin(sh, KFSW_AUTHORITY_ACTIVATION, "1234"));
}

ZTEST_SUITE(shell_authority, NULL, NULL, NULL, NULL, NULL);
