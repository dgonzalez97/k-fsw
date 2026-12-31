#include <zephyr/ztest.h>

#include "csp_table.c"

/* Flash: what a reset keeps. */
static struct kfsw_boot_routes stored;
static int read_result;
static int write_result;
static int save_result;
/* What libcsp was told to use in this start; empty while the compiled table is. */
static char active[KFSW_BOOT_STORE_ROUTES_SIZE];
static int apply_result;

int kfsw_boot_store_open(void)
{
	return 0;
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
	if (write_result == 0) {
		stored = *routes;
		read_result = 0;
	}
	return write_result;
}

int kfsw_param_persist_save(void)
{
	return save_result;
}

int __wrap_kfsw_csp_route_table_apply(const char *table)
{
	if (strcmp(table, CONFIG_KFSW_CSP_ROUTE_TABLE) == 0) {
		active[0] = '\0';
		return CSP_ERR_NONE;
	}
	if (apply_result == CSP_ERR_NONE) {
		strcpy(active, table);
	}
	return apply_result;
}

/* A reset: RAM starts again, the parameter file gives the wanted table back. */
static void start_node(void)
{
	active[0] = '\0';
#if !CONFIG_KFSW_GOLDEN_IMAGE
	csp_routes_trial = 0U;
#endif
	memset(&boot_routes, 0, sizeof(boot_routes));
	zassert_ok(kfsw_csp_parameters_apply_routes());
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&stored, 0, sizeof(stored));
	strcpy(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
	read_result = -ENOENT;
	write_result = 0;
	save_result = 0;
	apply_result = CSP_ERR_NONE;
#if !CONFIG_KFSW_GOLDEN_IMAGE
	no_snapshot = false;
#endif
}

#if CONFIG_KFSW_GOLDEN_IMAGE
ZTEST(routes_trial, test_golden_uses_the_kept_table_only)
{
	start_node();
	zassert_str_equal(active, "", "nothing kept: compiled routes");

	strcpy(stored.kept, "5 LOOP");
	strcpy(stored.tried, "6 LOOP");
	read_result = 0;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(csp_route_table, "5 LOOP");
	zassert_str_equal(stored.tried, "6 LOOP", "Golden writes nothing");
}

ZTEST(routes_trial, test_golden_falls_back_to_its_compiled_routes)
{
	strcpy(stored.kept, "5 LOOP");
	read_result = 0;
	apply_result = CSP_ERR_DRIVER;
	start_node();
	zassert_str_equal(active, "");
	read_result = -EBADMSG;
	apply_result = CSP_ERR_NONE;
	start_node();
	zassert_str_equal(active, "");
}
#else
static void want(const char *table)
{
	set_wanted_routes(table);
	zassert_str_equal(csp_route_table, table);
}

ZTEST(routes_trial, test_the_first_start_keeps_the_table_already_in_use)
{
	want("5 LOOP");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(stored.kept, "5 LOOP");
	zassert_equal(csp_routes_trial, 0U);
}

ZTEST(routes_trial, test_a_table_nobody_confirms_lasts_one_start)
{
	want("5 LOOP");
	start_node();
	want("6 LOOP");
	start_node();
	zassert_str_equal(active, "6 LOOP");
	zassert_equal(csp_routes_trial, 1U);
	zassert_str_equal(stored.kept, "5 LOOP", "Golden still has the old one");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(csp_route_table, "5 LOOP");
	zassert_equal(csp_routes_trial, 0U);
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
	zassert_equal(csp_routes_trial, 0U);
	apply_result = CSP_ERR_NONE;
	want("5 LOOP");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(csp_routes_trial, 1U);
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
	zassert_equal(csp_routes_trial, 0U);
}

ZTEST(routes_trial, test_a_lost_parameter_file_does_not_lose_the_kept_table)
{
	strcpy(stored.kept, "5 LOOP");
	read_result = 0;
	kfsw_csp_parameters_without_snapshot();
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_str_equal(csp_route_table, "5 LOOP");
	zassert_equal(csp_routes_trial, 0U);
}

ZTEST(routes_trial, test_keep_reports_a_store_that_failed_at_start)
{
	read_result = -EIO;
	want("5 LOOP");
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(kfsw_csp_parameters_keep_routes(), -EIO);
}

ZTEST(routes_trial, test_a_confirmed_table_stays)
{
	start_node();
	zassert_equal(kfsw_csp_parameters_keep_routes(), -ENOENT, "nothing on trial");
	want("6 LOOP");
	start_node();
	write_result = -EIO;
	zassert_equal(kfsw_csp_parameters_keep_routes(), -EIO);
	zassert_equal(csp_routes_trial, 1U, "it can be sent again");
	write_result = 0;
	/* A newer value waits for its own start and is not what gets confirmed. */
	want("7 LOOP");
	zassert_ok(kfsw_csp_parameters_keep_routes());
	zassert_str_equal(stored.kept, "6 LOOP");
	want("6 LOOP");
	for (int i = 0; i < 3; i++) {
		start_node();
		zassert_str_equal(active, "6 LOOP");
		zassert_equal(csp_routes_trial, 0U);
	}
}

ZTEST(routes_trial, test_going_back_to_the_compiled_table_is_a_trial_too)
{
	want("5 LOOP");
	start_node();
	want("");
	start_node();
	zassert_str_equal(active, "");
	zassert_equal(csp_routes_trial, 1U);
	start_node();
	zassert_str_equal(active, "5 LOOP");
	want("");
	start_node();
	zassert_ok(kfsw_csp_parameters_keep_routes());
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(stored.kept, CONFIG_KFSW_CSP_ROUTE_TABLE);
}

ZTEST(routes_trial, test_no_trial_without_a_note_of_it)
{
	want("5 LOOP");
	start_node();
	want("6 LOOP");
	write_result = -EIO;
	start_node();
	zassert_str_equal(active, "5 LOOP");
	zassert_equal(csp_routes_trial, 0U);
}

ZTEST(routes_trial, test_a_table_that_cannot_be_applied_gives_the_kept_one)
{
	start_node();
	want("5 NOPE");
	apply_result = CSP_ERR_INVAL;
	start_node();
	zassert_str_equal(active, "");
	zassert_str_equal(csp_route_table, CONFIG_KFSW_CSP_ROUTE_TABLE);
	zassert_equal(csp_routes_trial, 0U);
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

	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	return NULL;
}

ZTEST_SUITE(routes_trial, NULL, setup, before, NULL, NULL);
