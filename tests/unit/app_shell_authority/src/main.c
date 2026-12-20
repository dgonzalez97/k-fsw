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
	zassert_ok(kfsw_authority_check(KFSW_AUTHORITY_TABLE, 1U, &source));
	source = kfsw_shell_source(&capture_shell);
	zassert_false(source.shell);
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_TABLE, 1U, &source), -EACCES);
	source = kfsw_shell_source(NULL);
	zassert_false(source.shell);
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_TABLE, 0U, &source), -EACCES);
}

ZTEST_SUITE(shell_authority, NULL, NULL, NULL, NULL, NULL);

#include "shell_command.h"
#include <kfsw/services/command.h>
static int protected_handler(const struct kfsw_command_arg *args, size_t count,
			     const struct kfsw_command_source *source,
			     struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	result->status = KFSW_COMMAND_OK;
	return 0;
}
ZTEST(shell_authority, test_programmatic_and_capture_shells_never_prompt)
{
	static const enum kfsw_command_type types[] = {KFSW_COMMAND_TYPE_TEXT};
	static const struct kfsw_command_definition definition = {.id = 1U,
								  .name = "protected",
								  .flags = KFSW_COMMAND_FLAG_PIN,
								  .arg_count = 1U,
								  .arg_types = types,
								  .handler = protected_handler};
	static const struct kfsw_command_definition_set set = {&definition, 1U};
	const struct kfsw_command_definition_set *sets[] = {&set};
	zassert_ok(kfsw_command_init(sets, 1U));
	const struct shell *uart = shell_backend_uart_get_ptr();
	zassert_equal(kfsw_shell_run_command(uart, 0U, "protected", 0U, NULL), -EINVAL);
	char *arguments[] = {CONFIG_KFSW_NODE_PIN};
	zassert_ok(kfsw_shell_run_command(uart, 0U, "protected", 1U, arguments));
}

ZTEST(shell_authority, test_activation_arguments_preserve_size_and_crc_with_or_without_pin)
{
	char *prompt[] = {"flash", "2", "512", "12345678"};
	char *script[] = {"golden", "2", "0123", "512", "12345678"};
	char *args[4];

	zassert_equal(kfsw_shell_activation_args(args, "application", ARRAY_SIZE(prompt), prompt),
		      3U);
	zassert_str_equal(args[0], "application");
	zassert_equal(args[1], prompt[2]);
	zassert_equal(args[2], prompt[3]);
	zassert_equal(kfsw_shell_activation_args(args, "Golden", ARRAY_SIZE(script), script), 4U);
	zassert_equal(args[0], script[2]);
	zassert_str_equal(args[1], "Golden");
	zassert_equal(args[2], script[3]);
	zassert_equal(args[3], script[4]);
}
