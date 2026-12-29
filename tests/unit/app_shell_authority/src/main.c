#include <errno.h>
#include <zephyr/ztest.h>
#include "shell_source.h"

ZTEST(shell_authority, test_only_debug_uart_shell_has_local_authority)
{
	static struct shell capture_shell;
	struct kfsw_command_source source = kfsw_shell_source(shell_backend_uart_get_ptr());
	zassert_true(source.shell);
	zassert_false(source.via_csp);
	zassert_false(source.authenticated);
	zassert_ok(kfsw_authority_check(KFSW_AUTHORITY_IRREVERSIBLE, 1U, &source));
	source = kfsw_shell_source(&capture_shell);
	zassert_false(source.shell);
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_IRREVERSIBLE, 1U, &source), -EACCES);
	source = kfsw_shell_source(NULL);
	zassert_false(source.shell);
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_ACTIVATION, 0U, &source), -EACCES);
}

ZTEST_SUITE(shell_authority, NULL, NULL, NULL, NULL, NULL);
