#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <zephyr/sys/util.h>
#include <kfsw/services/authority.h>

ZTEST(authority_policy, test_profile_override_is_bounded_and_replaces_defaults)
{
	struct kfsw_command_source source = {.node = 30U, .via_csp = true, .interface = "LOOP"};
	bool bench = strcmp(CONFIG_KFSW_AUTHORITY_IRREVERSIBLE, "30@LOOP") == 0;
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_IRREVERSIBLE, 1U, &source),
		      bench ? 0 : -EACCES);
	source = (struct kfsw_command_source){.shell = true};
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_IRREVERSIBLE, 1U, &source), -EACCES);
	source = (struct kfsw_command_source){.node = 16U, .via_csp = true, .interface = "KISS"};
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_IRREVERSIBLE, 1U, &source), -EACCES);
	zassert_ok(kfsw_authority_check(KFSW_AUTHORITY_ACTIVATION, 0U, &source));
	zassert_equal(kfsw_authority_check((enum kfsw_authority_class)99, 0U, &source), -EACCES);
}

ZTEST(authority_policy, test_can_bench_activation)
{
	struct kfsw_command_source source = {.node = 17U, .via_csp = true, .interface = "CAN"};
	bool bench = IS_ENABLED(KFSW_TEST_CAN_AUTHORITY);
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_ACTIVATION, 0U, &source),
		      bench ? 0 : -EACCES);
	source.interface = "KISS";
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_ACTIVATION, 0U, &source), -EACCES);
	source.interface = "CAN";
	source.node = 16U;
	zassert_ok(kfsw_authority_check(KFSW_AUTHORITY_ACTIVATION, 0U, &source));
}

/* No list matters here: each build of this suite has a different one. */
ZTEST(authority_policy, test_pin_works_from_any_link_and_only_from_a_link_or_the_shell)
{
	struct kfsw_command_source source = {.node = 99U, .via_csp = true, .interface = "ANY"};
	const char *const wrong[] = {"0000", "9000", "000", "00000", "", " 000"};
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
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_REBOOT, 1U, &source), -EACCES,
		      "reboot has no list");
}

ZTEST_SUITE(authority_policy, NULL, NULL, NULL, NULL, NULL);
