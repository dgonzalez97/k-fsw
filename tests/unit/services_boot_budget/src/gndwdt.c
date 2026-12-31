#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/lastwords.h>
#include <kfsw/services/boot_budget.h>
#include <kfsw/services/command.h>
#include <kfsw/services/gndwdt.h>

#define WINDOW K_MSEC(CONFIG_KFSW_BOOT_BUDGET_STABLE_S * 1500)

static struct kfsw_lastwords note;

const struct kfsw_lastwords *__wrap_kfsw_boot_get_lastwords(void)
{
	return &note;
}

static uint8_t attempts_left(void)
{
	uint8_t left;
	uint8_t maximum;

	kfsw_boot_budget_get(&left, &maximum);
	return left;
}

static void feed(void)
{
	const struct kfsw_command_arg arg = {
		.type = KFSW_COMMAND_TYPE_TEXT,
		.value.text = "KFSWWSFK",
	};
	const struct kfsw_command_source source = {.node = 19U, .via_csp = true};
	struct kfsw_command_result result;

	(void)kfsw_command_invoke_id(KFSW_COMMAND_ID_GROUND_WTD, &arg, 1U, &source, &result);
	zassert_equal(result.status, KFSW_COMMAND_OK);
}

/* What MCUboot does at every start. */
static void spend_attempt(void)
{
	uint8_t left = attempts_left();

	zassert_true(left > 0U);
	zassert_ok(kfsw_boot_budget_set_left(left - 1U));
}

static void *setup(void)
{
	const struct kfsw_command_definition_set *sets[] = {&kfsw_gndwdt_command_definitions};

	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
	return NULL;
}

/* Every test is one start of the node, without contact. */
static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	note.reason = KFSW_LASTWORDS_GNDWDT;
	zassert_ok(kfsw_boot_budget_refill());
	kfsw_gndwdt_set_enabled(true);
	zassert_ok(kfsw_gndwdt_start());
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)kfsw_gndwdt_stop();
}

ZTEST(boot_budget_gndwdt, test_expiries_without_contact_use_up_the_budget)
{
	for (uint8_t left = CONFIG_KFSW_BOOT_ATTEMPTS_MAX; left > 0U; left--) {
		zassert_ok(kfsw_gndwdt_stop());
		spend_attempt();
		zassert_ok(kfsw_gndwdt_start());
		zassert_equal(kfsw_boot_budget_mark_stable(), -EAGAIN);
		zassert_equal(attempts_left(), left - 1U);
	}
}

/* Runs last, by name: contacts count from the start of the image. */
ZTEST(boot_budget_gndwdt, test_the_stable_check_waits_for_contact)
{
	spend_attempt();
	zassert_ok(kfsw_boot_budget_runtime_start());
	k_sleep(WINDOW);
	k_sleep(WINDOW);
	zassert_equal(attempts_left(), CONFIG_KFSW_BOOT_ATTEMPTS_MAX - 1U);
	feed();
	k_sleep(WINDOW);
	zassert_equal(attempts_left(), CONFIG_KFSW_BOOT_ATTEMPTS_MAX);
}

ZTEST(boot_budget_gndwdt, test_other_resets_count_without_contact_too)
{
	/* A power cut leaves no note. */
	static const enum kfsw_lastwords_reason reasons[] = {
		KFSW_LASTWORDS_NONE, KFSW_LASTWORDS_BROWNOUT, KFSW_LASTWORDS_COMMANDED};

	for (uint8_t i = 0U; i < ARRAY_SIZE(reasons); i++) {
		note.reason = reasons[i];
		spend_attempt();
		zassert_equal(kfsw_boot_budget_mark_stable(), -EAGAIN);
		zassert_equal(attempts_left(), CONFIG_KFSW_BOOT_ATTEMPTS_MAX - 1U - i);
	}
}

ZTEST(boot_budget_gndwdt, test_a_disabled_ground_watchdog_refills)
{
	kfsw_gndwdt_set_enabled(false);
	spend_attempt();
	zassert_ok(kfsw_boot_budget_mark_stable());
	zassert_equal(attempts_left(), CONFIG_KFSW_BOOT_ATTEMPTS_MAX);
}

ZTEST_SUITE(boot_budget_gndwdt, NULL, setup, before, after, NULL);
