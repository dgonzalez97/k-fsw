#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <zephyr/sys/util.h>
#include <kfsw/services/authority.h>

ZTEST(authority_policy, test_local_action_is_for_the_debug_shell_only)
{
	struct kfsw_command_source source = {.shell = true};
	uint32_t before = kfsw_authority_refusals();

	zassert_ok(kfsw_authority_check_shell(KFSW_AUTHORITY_TABLE, 0U, &source));
	source = (struct kfsw_command_source){0}; /* A procedure or a capture shell. */
	zassert_equal(kfsw_authority_check_shell(KFSW_AUTHORITY_TABLE, 0U, &source), -EACCES);
	source = (struct kfsw_command_source){.node = 16U, .via_csp = true, .interface = "CAN"};
	zassert_equal(kfsw_authority_check_shell(KFSW_AUTHORITY_TABLE, 0U, &source), -EACCES);
	source.shell = true;
	zassert_equal(kfsw_authority_check_shell(KFSW_AUTHORITY_TABLE, 0U, &source), -EACCES);
	zassert_equal(kfsw_authority_check_shell(KFSW_AUTHORITY_TABLE, 0U, NULL), -EACCES);
	zassert_equal(kfsw_authority_refusals() - before, 4U);
}

/* The request has no field for a PIN, so not even node 16 may use it. */
ZTEST(authority_policy, test_standard_clock_write_is_always_refused)
{
	uint32_t before = kfsw_authority_refusals();

	zassert_false(kfsw_authority_clock_write(16U, "CAN", true));
	zassert_false(kfsw_authority_clock_write(1U, "CAN", false));
	zassert_equal(kfsw_authority_refusals() - before, 2U);
}

ZTEST(authority_policy, test_pin_works_from_any_link_and_only_from_a_link_or_the_shell)
{
	struct kfsw_command_source source = {.node = 99U, .via_csp = true, .interface = "ANY"};
	/* The last six are one digit, or one length, away from the PIN. */
	const char *const wrong[] = {"0000", "9000", "000",  "00000", "",      " 000",
				     "0234", "1034", "1204", "1230",  "12340", "123"};
	uint32_t before = kfsw_authority_refusals();

	zassert_ok(kfsw_authority_check_pin(KFSW_AUTHORITY_REBOOT, 1U, &source, "1234", 4U));
	source.interface = NULL;
	zassert_ok(kfsw_authority_check_pin(KFSW_AUTHORITY_REBOOT, 1U, &source, "1234", 4U));
	for (size_t i = 0U; i < ARRAY_SIZE(wrong); i++) {
		zassert_equal(kfsw_authority_check_pin(KFSW_AUTHORITY_REBOOT, 1U, &source, wrong[i],
						       strlen(wrong[i])),
			      -EACCES);
	}
	zassert_equal(kfsw_authority_check_pin(KFSW_AUTHORITY_REBOOT, 1U, &source, NULL, 4U),
		      -EACCES);
	zassert_equal(kfsw_authority_check_pin(KFSW_AUTHORITY_REBOOT, 1U, NULL, "1234", 4U),
		      -EACCES);
	source = (struct kfsw_command_source){0}; /* A local procedure. */
	zassert_equal(kfsw_authority_check_pin(KFSW_AUTHORITY_REBOOT, 1U, &source, "1234", 4U),
		      -EACCES);
	source.shell = true;
	zassert_ok(kfsw_authority_check_pin(KFSW_AUTHORITY_REBOOT, 1U, &source, "1234", 4U));
	zassert_equal(kfsw_authority_refusals() - before, ARRAY_SIZE(wrong) + 3U);
}

ZTEST_SUITE(authority_policy, NULL, NULL, NULL, NULL, NULL);
