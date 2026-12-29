#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <kfsw/services/authority.h>

ZTEST(authority_policy, test_profile_override_is_bounded_and_replaces_defaults)
{
	struct kfsw_command_source source = {.node = 30U, .via_csp = true, .interface = "LOOP"};
	bool bench = strcmp(CONFIG_KFSW_AUTHORITY_REBOOT, "30@LOOP") == 0;
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_REBOOT, 1U, &source),
		      bench ? 0 : -EACCES);
	source = (struct kfsw_command_source){.shell = true};
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_REBOOT, 1U, &source), -EACCES);
	source = (struct kfsw_command_source){.node = 16U, .via_csp = true, .interface = "KISS"};
	zassert_equal(kfsw_authority_check(KFSW_AUTHORITY_REBOOT, 1U, &source), -EACCES);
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

ZTEST_SUITE(authority_policy, NULL, NULL, NULL, NULL, NULL);
