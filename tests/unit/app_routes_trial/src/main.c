#include <zephyr/ztest.h>
#include <csp/csp_iflist.h>

#include "csp_table.c"

/* Flash: what a reset keeps. */
static struct kfsw_boot_routes stored;
static int open_result;
static int read_result;
static size_t writes;
static size_t saves;
static size_t writes_at_save;
static int set_result;
static int write_result;
static int save_result;
/* What libcsp was told to use in this start; empty while the compiled table is. */
static char active[KFSW_BOOT_STORE_ROUTES_SIZE];
static int apply_result;
/* A link of the table did not open, so its routes were left out. */
static bool link_down;
/* Whether the parameter file held the route table. */
static bool restored;

int kfsw_boot_store_open(void)
{
	return open_result;
}

int kfsw_boot_store_read_routes(struct kfsw_boot_routes *routes)
{
	if (read_result == 0) {
		*routes = stored;
	}
	return read_result;
}

int kfsw_boot_store_write_routes(const struct kfsw_boot_routes *routes)
{
	writes++;
	if (write_result == 0) {
		stored = *routes;
		read_result = 0;
	}
	return write_result;
}

bool kfsw_param_persist_restored(const char *name)
{
	zassert_str_equal(name, "csp_route_table");
	return restored;
}

int kfsw_param_persist_save_one(const char *name)
{
	zassert_str_equal(name, "csp_route_table");
	saves++;
	writes_at_save = writes;
	return save_result;
}

int __real_kfsw_param_set_volatile(const char *name, const struct kfsw_param_value *value);

int __wrap_kfsw_param_set_volatile(const char *name, const struct kfsw_param_value *value)
{
	return set_result != 0 ? set_result : __real_kfsw_param_set_volatile(name, value);
}

int __real_kfsw_csp_get_info(struct kfsw_csp_info *info);

int __wrap_kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	int result = __real_kfsw_csp_get_info(info);

	info->skipped_routes = link_down && active[0] != '\0' ? 1U : 0U;
	return result;
}

int __real_kfsw_csp_route_table_apply(const char *table);

int __wrap_kfsw_csp_route_table_apply(const char *table)
{
	bool compiled = strcmp(table, CONFIG_KFSW_CSP_ROUTE_TABLE) == 0;
	int result = compiled ? CSP_ERR_NONE : apply_result;

	if (result == CSP_ERR_NONE) {
		result = __real_kfsw_csp_route_table_apply(table);
	}
	if (result == CSP_ERR_NONE) {
		strcpy(active, compiled ? "" : table);
	}
	return result;
}

/* Recreate the route table loaded by CSP init before each simulated start. */
static void start_node(void)
{
	zassert_ok(__real_kfsw_csp_route_table_apply(CONFIG_KFSW_CSP_ROUTE_TABLE));
	active[0] = '\0';
#if CONFIG_KFSW_GOLDEN_IMAGE
	strcpy(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
#else
	atomic_clear(&trial_pending);
#endif
	memset(&boot_routes, 0, sizeof(boot_routes));
	zassert_ok(kfsw_csp_parameters_apply_routes());
#if !CONFIG_KFSW_GOLDEN_IMAGE
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get("csp_routes_trial", &value));
	zassert_equal(value.scalar.u8, atomic_get(&trial_pending));
#endif
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&stored, 0, sizeof(stored));
	strcpy(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
	open_result = 0;
	read_result = -ENOENT;
	writes = 0U;
	saves = 0U;
	writes_at_save = 0U;
	set_result = 0;
	write_result = 0;
	save_result = 0;
	apply_result = CSP_ERR_NONE;
	link_down = false;
	restored = true;
#if !CONFIG_KFSW_GOLDEN_IMAGE
	no_snapshot = false;
#endif
}

#if CONFIG_KFSW_GOLDEN_IMAGE
static void expect_link(uint16_t node, const char *name)
{
	struct kfsw_csp_route_info path;

	zassert_ok(kfsw_csp_route_lookup(node, &path));
	zassert_str_equal(path.interface_name, name);
	zassert_false(path.has_via);
	zassert_false(path.multiple_interfaces);
}

ZTEST(routes_trial, test_golden_uses_the_kept_table_only)
{
	start_node();
	zassert_str_equal(active, "", "nothing kept: compiled routes");

	strcpy(stored.kept, "17 CAN,16 KISS,3 CAN,5 LOOP");
	strcpy(stored.tried, "6 LOOP");
	read_result = 0;
	start_node();
	zassert_str_equal(active, stored.kept);
	zassert_str_equal(csp_route_table, stored.kept);
	expect_link(5U, "LOOP");
	zassert_equal(writes, 0U);
	zassert_equal(saves, 0U);
}

ZTEST(routes_trial, test_golden_rejects_lost_ambiguous_and_redirected_recovery_paths)
{
	static const char *const unsafe[] = {
		"0/0 KISS",
		"3 CAN,17 KISS,0/0 KISS",
		"17 CAN,16 KISS",
		"3 CAN,17 CAN,16 KISS 7",
		"3 CAN,17 CAN,17 KISS,16 KISS",
		"3 CAN,17 CAN,16 KISS,5 NOPE",
	};

	read_result = 0;
	for (size_t i = 0U; i < ARRAY_SIZE(unsafe); i++) {
		strcpy(stored.kept, unsafe[i]);
		start_node();
		zassert_str_equal(active, "", "%s", unsafe[i]);
		zassert_str_equal(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
		expect_link(3U, "CAN");
		expect_link(17U, "CAN");
		expect_link(16U, "KISS");
	}
	zassert_equal(writes, 0U);
}

ZTEST(routes_trial, test_golden_falls_back_to_its_compiled_routes)
{
	strcpy(stored.kept, "3 CAN,17 CAN,16 KISS");
	read_result = 0;
	apply_result = CSP_ERR_DRIVER;
	start_node();
	zassert_str_equal(active, "");
	apply_result = CSP_ERR_NONE;
	link_down = true;
	start_node();
	zassert_str_equal(active, "", "a partial table cannot prove the recovery paths");
	link_down = false;
	read_result = -EBADMSG;
	start_node();
	zassert_str_equal(active, "");
	zassert_equal(writes, 0U);
}
#else
static void want(const char *table)
{
	zassert_ok(set_wanted_routes(table));
	zassert_str_equal(csp_route_table, table);
}

ZTEST(routes_trial, test_the_first_start_keeps_the_table_already_in_use)
{
	want("5 LOOP");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(stored.kept, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 0U);
}

ZTEST(routes_trial, test_a_table_nobody_confirms_lasts_one_start)
{
	want("5 LOOP");
	start_node();
	want("6 LOOP");
	start_node();
	zassert_str_equal(active, "6 LOOP");
	zassert_equal(atomic_get(&trial_pending), 1U);
	zassert_str_equal(stored.kept, "5 LOOP", "Golden still has the old one");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(csp_route_table, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 0U);
	/* The file has the kept table again, so the same one can be tried at once. */
	want("6 LOOP");
	start_node();
	zassert_str_equal(active, "6 LOOP");
}

ZTEST(routes_trial, test_a_refused_table_stays_out_while_the_file_still_asks_for_it)
{
	start_node();
	want("6 LOOP");
	start_node();
	save_result = -EIO;
	for (int i = 0; i < 3; i++) {
		want("6 LOOP");
		start_node();
		zassert_str_equal(active, "", "start %d", i);
	}
}

ZTEST(routes_trial, test_a_table_whose_link_did_not_open_can_be_tried_again)
{
	start_node();
	want("5 LOOP");
	apply_result = CSP_ERR_DRIVER;
	start_node();
	zassert_equal(atomic_get(&trial_pending), 0U);
	apply_result = CSP_ERR_NONE;
	want("5 LOOP");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 1U);
}

/* Compiled routes are kept as text: Golden and a later image have others. */
ZTEST(routes_trial, test_the_compiled_table_is_kept_by_its_text)
{
	start_node();
	zassert_str_equal(stored.kept, CONFIG_KFSW_CSP_ROUTE_TABLE);
	strcpy(stored.kept, "3 LOOP,0/0 LOOP");
	want("3 LOOP,0/0 LOOP");
	start_node();
	zassert_str_equal(active, "3 LOOP,0/0 LOOP", "the table of the image before");
	zassert_equal(atomic_get(&trial_pending), 0U);
}

ZTEST(routes_trial, test_a_lost_parameter_file_does_not_lose_the_kept_table)
{
	strcpy(stored.kept, "5 LOOP");
	read_result = 0;
	kfsw_csp_parameters_without_snapshot();
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(csp_route_table, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 0U);
}

/* A scoped save of another parameter leaves a file without the routes. */
ZTEST(routes_trial, test_a_file_without_the_routes_asks_for_nothing)
{
	strcpy(stored.kept, "5 LOOP");
	read_result = 0;
	restored = false;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 0U);
	zassert_equal(writes, 0U);
}

ZTEST(routes_trial, test_a_link_that_is_down_costs_only_its_own_routes)
{
	want("5 LOOP");
	start_node();
	link_down = true;
	start_node();
	zassert_str_equal(active, "5 LOOP", "the working links keep their routes");
	zassert_str_equal(stored.kept, "5 LOOP");
	/* Half a table says nothing about the whole one, so there is no trial. */
	want("6 LOOP");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(csp_route_table, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 0U);
}

ZTEST(routes_trial, test_a_link_down_on_the_first_upgrade_does_not_lose_the_table)
{
	want("5 LOOP");
	link_down = true;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(stored.kept, "5 LOOP");

	read_result = -ENOENT;
	link_down = false;
	apply_result = CSP_ERR_DRIVER;
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(stored.kept, "5 LOOP");
	apply_result = CSP_ERR_NONE;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 0U);
}

/* A damaged record costs one start on compiled routes, never the trials. */
ZTEST(routes_trial, test_a_damaged_record_is_replaced_without_a_trial)
{
	want("5 LOOP");
	read_result = -EBADMSG;
	write_result = -EIO;
	start_node();
	zassert_str_equal(active, "");
	zassert_equal(kfsw_csp_parameters_keep_routes(), -EBADMSG);
	write_result = 0;
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(stored.kept, CONFIG_KFSW_CSP_ROUTE_TABLE);
	zassert_str_equal(stored.tried, "5 LOOP");
	start_node();
	zassert_str_equal(active, "", "the old request got a trial");
	zassert_str_equal(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
	zassert_equal(atomic_get(&trial_pending), 0U);
	want("5 LOOP");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 1U);
}

ZTEST(routes_trial, test_unreadable_history_never_promotes_a_request)
{
	want("5 LOOP");
	read_result = -EIO;
	start_node();
	zassert_str_equal(active, "");
	zassert_equal(kfsw_csp_parameters_keep_routes(), -EIO);
	open_result = -ENOENT;
	start_node();
	zassert_str_equal(active, "", "an unavailable partition is not an empty record");
	zassert_equal(writes, 0U);
	zassert_equal(saves, 0U);
}

ZTEST(routes_trial, test_first_upgrade_requires_usable_routes_and_a_successful_save)
{
	want("5 NOPE");
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(stored.kept, CONFIG_KFSW_CSP_ROUTE_TABLE);
	want("5 LOOP");
	start_node();
	zassert_equal(atomic_get(&trial_pending), 1U);
}

ZTEST(routes_trial, test_failed_legacy_adoption_reloads_the_compiled_table)
{
	want("5 LOOP");
	write_result = -ENODEV;
	start_node();
	zassert_str_equal(active, "");
	zassert_equal(kfsw_csp_parameters_keep_routes(), -ENODEV);
}

ZTEST(routes_trial, test_failed_rollback_does_not_reactivate_a_spent_request)
{
	want("5 LOOP");
	start_node();
	want("6 LOOP");
	start_node();
	set_result = -EINVAL;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(csp_route_table, "6 LOOP");
	zassert_str_equal(stored.tried, "6 LOOP");
	zassert_equal(saves, 0U);
	set_result = 0;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(stored.tried, "");
	zassert_equal(saves, 1U);
}

ZTEST(routes_trial, test_unusable_kept_table_never_reactivates_a_spent_request)
{
	strcpy(stored.kept, "5 NOPE");
	strcpy(stored.tried, "6 LOOP");
	read_result = 0;
	want("6 LOOP");
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(stored.tried, "6 LOOP");
	zassert_equal(saves, 0U);
	zassert_equal(writes, 0U);
}

ZTEST(routes_trial, test_a_confirmed_table_stays)
{
	start_node();
	zassert_equal(kfsw_csp_parameters_keep_routes(), -ENOENT, "nothing on trial");
	want("6 LOOP");
	start_node();
	write_result = -EIO;
	zassert_equal(kfsw_csp_parameters_keep_routes(), -EIO);
	zassert_equal(atomic_get(&trial_pending), 1U, "it can be sent again");
	write_result = 0;
	/* A newer value waits for its own start and is not what gets confirmed. */
	want("7 LOOP");
	zassert_ok(kfsw_csp_parameters_keep_routes());
	zassert_str_equal(stored.kept, "6 LOOP");
	want("6 LOOP");
	for (int i = 0; i < 3; i++) {
		start_node();
		zassert_str_equal(active, "6 LOOP");
		zassert_equal(atomic_get(&trial_pending), 0U);
	}
}

ZTEST(routes_trial, test_going_back_to_the_compiled_table_is_a_trial_too)
{
	want("5 LOOP");
	start_node();
	want("");
	start_node();
	zassert_str_equal(active, "");
	zassert_equal(atomic_get(&trial_pending), 1U);
	zassert_str_equal(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
	zassert_equal(writes_at_save, 1U, "normalize before writing the trial marker");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	want("");
	start_node();
	zassert_ok(kfsw_csp_parameters_keep_routes());
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(stored.kept, CONFIG_KFSW_CSP_ROUTE_TABLE);
}

ZTEST(routes_trial, test_failed_default_normalization_does_not_consume_a_trial)
{
	want("5 LOOP");
	start_node();
	want("");
	save_result = -ENOSPC;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(writes, 1U);
	zassert_str_equal(stored.tried, "");
	zassert_equal(atomic_get(&trial_pending), 0U);
}

ZTEST(routes_trial, test_no_trial_without_a_note_of_it)
{
	want("5 LOOP");
	start_node();
	want("6 LOOP");
	write_result = -EIO;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(atomic_get(&trial_pending), 0U);
}

ZTEST(routes_trial, test_a_table_that_cannot_be_applied_gives_the_kept_one)
{
	start_node();
	want("5 NOPE");
	apply_result = CSP_ERR_INVAL;
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
	zassert_equal(atomic_get(&trial_pending), 0U);
	zassert_equal(kfsw_csp_parameters_keep_routes(), -ENOENT);
	/* The kept table waits for a link that did not open this time. */
	apply_result = CSP_ERR_NONE;
	strcpy(stored.kept, "5 LOOP");
	want("5 LOOP");
	apply_result = CSP_ERR_DRIVER;
	start_node();
	zassert_str_equal(csp_route_table, "5 LOOP");
	apply_result = CSP_ERR_NONE;
	start_node();
	zassert_str_equal(active, "5 LOOP");
}
#endif

static void *setup(void)
{
	static const struct kfsw_param_definition_set *const sets[] = {&kfsw_csp_param_definitions};

	static csp_iface_t can = {.name = "CAN"};
	static csp_iface_t kiss = {.name = "KISS"};

	csp_iflist_add(&can);
	csp_iflist_add(&kiss);
	zassert_ok(kfsw_csp_init());
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	return NULL;
}

ZTEST_SUITE(routes_trial, NULL, setup, before, NULL, NULL);
