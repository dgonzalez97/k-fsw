#include <errno.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>
#include <kfsw/platform/storage.h>
#include <kfsw/services/command.h>
#include <kfsw/services/event.h>
#include <kfsw/services/fbo.h>
#include <kfsw/services/limits.h>
#include <kfsw/services/parameter.h>

#define RULE_FILE "t.txt"
#define RULE_PATH "/kfsw/ftp/limits/" RULE_FILE

/* Time for a rule to be allowed another release. */
#define REPEAT K_SECONDS(CONFIG_KFSW_LIMITS_REPEAT_S)

static uint32_t counter;
static int16_t temperature;
static float ratio;
static char label[8];
static atomic_t commands;

static const struct kfsw_param_definition test_definitions[] = {
	{
		.offset = 0x00U,
		.type = KFSW_PARAM_U32,
		.name = "t_counter",
		.value = &counter,
	},
	{
		.offset = 0x04U,
		.type = KFSW_PARAM_I16,
		.name = "t_temp",
		.value = &temperature,
	},
	{
		.offset = 0x08U,
		.type = KFSW_PARAM_FLOAT,
		.name = "t_ratio",
		.value = &ratio,
	},
	{
		.offset = 0x10U,
		.type = KFSW_PARAM_STRING,
		.capacity = sizeof(label),
		.name = "t_label",
		.value = label,
	},
};

static const struct kfsw_param_definition_set test_set = {
	.table = 45U,
	.name = "limtest",
	.definitions = test_definitions,
	.count = ARRAY_SIZE(test_definitions),
};

static int handler(const struct kfsw_command_arg *args, size_t count,
		   const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	atomic_inc(&commands);
	result->status = KFSW_COMMAND_OK;
	return 0;
}

static void write_rules(const char *text)
{
	struct fs_file_t file;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, RULE_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, text, strlen(text)), strlen(text));
	zassert_ok(fs_close(&file));
}

static int load(const char *text)
{
	write_rules(text);
	return kfsw_limits_load(RULE_FILE);
}

static struct kfsw_limits_status status(void)
{
	struct kfsw_limits_status current;

	zassert_equal(kfsw_limits_get_status(NULL), -EINVAL);
	zassert_ok(kfsw_limits_get_status(&current));
	return current;
}

static uint16_t queued(void)
{
	struct kfsw_fbo_schedule_status schedule;

	zassert_ok(kfsw_fbo_schedule_get_status(&schedule));
	return schedule.entries;
}

static bool capture(const struct kfsw_limits_rule *rule, void *context)
{
	memcpy(context, rule, sizeof(*rule));
	return false;
}

static struct kfsw_limits_rule first_rule(void)
{
	struct kfsw_limits_rule rule = {0};

	kfsw_limits_visit_rules(capture, &rule);
	return rule;
}

static void expect_refused(const char *text, uint16_t line, const char *reason)
{
	struct kfsw_limits_status before = status();
	struct kfsw_limits_status after;

	zassert_equal(load(text), -EINVAL);
	after = status();
	zassert_equal(after.error_line, line, "line %u", after.error_line);
	zassert_str_equal(after.error, reason);
	zassert_equal(after.parse_errors, before.parse_errors + 1U);
	zassert_equal(after.rules, before.rules, "the previous set must stay in force");
}

static void *setup(void)
{
	static const enum kfsw_command_type level_args[] = {KFSW_COMMAND_TYPE_U32};
	static const enum kfsw_command_type pin_args[] = {KFSW_COMMAND_TYPE_TEXT};
	static const struct kfsw_command_definition definitions[] = {
		{.id = 1, .name = "count", .handler = handler},
		{
			.id = 2,
			.name = "level",
			.arg_count = 1,
			.arg_types = level_args,
			.handler = handler,
		},
		{.id = 3,
		 .name = "restart",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE | KFSW_COMMAND_FLAG_PIN,
		 .arg_count = 1,
		 .arg_types = pin_args,
		 .handler = handler},
	};
	static const struct kfsw_command_definition_set commands_set = {
		.commands = definitions,
		.count = ARRAY_SIZE(definitions),
	};
	static const struct kfsw_param_definition_set *const parameter_sets[] = {
		&test_set, &kfsw_limits_param_definitions};
	const struct kfsw_command_definition_set *command_sets[] = {
		&commands_set, &kfsw_limits_command_definitions};
	const struct flash_area *area;

	zassert_ok(
		flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_storage_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(fs_mkdir("/kfsw/ftp"));
	zassert_ok(fs_mkdir("/kfsw/ftp/limits"));
	zassert_ok(kfsw_param_init(parameter_sets, ARRAY_SIZE(parameter_sets)));
	zassert_ok(kfsw_command_init(command_sets, ARRAY_SIZE(command_sets)));
	zassert_ok(kfsw_fbo_init());
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	counter = 0U;
	temperature = 0;
	ratio = 0.0f;
	kfsw_limits_enabled = 1U;
	(void)kfsw_fbo_schedule_clear();
	zassert_ok(load("# nothing\n"));
}

ZTEST_SUITE(limits, NULL, setup, before, NULL, NULL);

ZTEST(limits, test_init_without_a_file_is_not_a_failure)
{
	zassert_ok(kfsw_limits_init());
	zassert_equal(status().rules, 0U);
	zassert_false(status().running, "an interval of zero schedules no sweep");
}

ZTEST(limits, test_a_valid_file_loads_one_rule)
{
	struct kfsw_limits_rule rule;

	zassert_ok(load("# parameter cmp bound dwell node action\n"
			"t_counter > 10 2 0 count\n"));
	zassert_equal(status().rules, 1U);
	zassert_equal(status().error_line, 0U);

	rule = first_rule();
	zassert_str_equal(rule.parameter, "t_counter");
	zassert_equal(rule.cmp, KFSW_LIMITS_GT);
	zassert_equal(rule.bound.u32, 10U);
	zassert_equal(rule.dwell, 2U);
	zassert_equal(rule.node, 0U);
}

ZTEST(limits, test_the_action_keeps_its_arguments_and_spaces)
{
	zassert_ok(load("t_counter >= 5 1 0   level   7  \n"));
	zassert_str_equal(first_rule().action, "level   7");
}

ZTEST(limits, test_a_missing_file_or_a_path_is_refused)
{
	zassert_equal(kfsw_limits_load("absent.txt"), -ENOENT);
	zassert_equal(kfsw_limits_load("../t.txt"), -EINVAL);
	zassert_equal(kfsw_limits_load(NULL), -EINVAL);
}

ZTEST(limits, test_an_unknown_parameter_leaves_the_previous_set_in_force)
{
	zassert_ok(load("t_counter > 10 1 0 count\n"));
	expect_refused("t_counter > 10 1 0 count\n"
		       "# second line is fine\n"
		       "nosuch > 1 1 0 count\n",
		       3U, "unknown parameter");
	zassert_str_equal(first_rule().parameter, "t_counter");
}

ZTEST(limits, test_a_malformed_comparison_names_its_line)
{
	expect_refused("# header\n\nt_counter >> 3 1 0 count\n", 3U, "unknown comparison");
}

ZTEST(limits, test_an_action_that_is_not_a_command_is_a_parse_error)
{
	expect_refused("t_counter > 1 1 0 selfdestruct\n", 1U,
		       "action is not a registered command");
	expect_refused("t_counter > 1 1 0 restart 1234\n", 1U,
		       "a rule cannot release that command on this node");
	expect_refused("t_counter > 1 1 0 level\n", 1U,
		       "action argument is missing or of the wrong type");
	expect_refused("t_counter > 1 1 0 level seven\n", 1U,
		       "action argument is missing or of the wrong type");
	expect_refused("t_counter > 1 1 0 level 1 2\n", 1U,
		       "action has more arguments than the command takes");
}

ZTEST(limits, test_fields_are_checked_against_the_parameter)
{
	expect_refused("t_label > 1 1 0 count\n", 1U, "parameter is not a number");
	expect_refused("t_ratio == 1.0 1 0 count\n", 1U,
		       "equality is refused for a float parameter");
	/* Nothing compares with a NaN, so such a rule could never fire. */
	expect_refused("t_ratio > nan 1 0 count\n", 1U,
		       "bound does not fit the type of the parameter");
	expect_refused("t_counter > 1.5 1 0 count\n", 1U,
		       "bound does not fit the type of the parameter");
	expect_refused("t_counter > -1 1 0 count\n", 1U,
		       "bound does not fit the type of the parameter");
	expect_refused("t_counter > 1 0 0 count\n", 1U, "dwell must be 1 to 255");
	expect_refused("t_counter > 1 256 0 count\n", 1U, "dwell must be 1 to 255");
	expect_refused("t_counter > 1 1 x count\n", 1U, "node is not an address");
	expect_refused("t_counter > 1 1 0\n", 1U,
		       "expected parameter, comparison, bound, dwell, node and an action");
	zassert_ok(load("t_temp < -5 1 0 count\nt_ratio > 0.5 1 0 count\n"));
	zassert_equal(status().rules, 2U);
}

ZTEST(limits, test_more_rules_than_the_build_holds_is_refused)
{
	expect_refused("t_counter > 1 1 0 count\nt_counter > 2 1 0 count\n"
		       "t_counter > 3 1 0 count\nt_counter > 4 1 0 count\n"
		       "t_counter > 5 1 0 count\n",
		       5U, "more rules than this build holds");
}

ZTEST(limits, test_a_crossing_fires_once_until_the_comparison_goes_false)
{
	uint32_t fires;

	zassert_ok(load("t_counter > 10 1 0 count\n"));
	fires = status().fires;

	counter = 5U;
	zassert_equal(kfsw_limits_sweep(), 1);
	zassert_equal(status().fires, fires);

	counter = 11U;
	zassert_equal(kfsw_limits_sweep(), 1);
	zassert_equal(status().fires, fires + 1U);
	zassert_equal(status().last_fired_index, 0U);
	zassert_equal(queued(), 1U);
	zassert_true(first_rule().latched);

	zassert_equal(kfsw_limits_sweep(), 1);
	zassert_equal(kfsw_limits_sweep(), 1);
	zassert_equal(status().fires, fires + 1U, "latched, so it must not fire again");

	counter = 3U;
	(void)kfsw_limits_sweep();
	zassert_false(first_rule().latched);
	(void)kfsw_fbo_schedule_clear();

	k_sleep(REPEAT);
	counter = 12U;
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 2U);
}

/* The scheduler keeps finished entries, so a rule that fires more often than the
 * queue has slots must still get its action through with nobody clearing it.
 */
ZTEST(limits, test_a_rule_keeps_firing_when_nobody_clears_the_queue)
{
	uint32_t fires;
	uint32_t failures;

	zassert_ok(load("t_counter > 10 1 0 count\n"));
	fires = status().fires;
	failures = status().failures;
	for (unsigned int crossing = 1U; crossing <= CONFIG_KFSW_FBO_SCHEDULE_ENTRIES + 1U;
	     crossing++) {
		counter = 11U;
		(void)kfsw_limits_sweep();
		zassert_equal(status().fires, fires + crossing, "crossing %u did nothing",
			      crossing);
		zassert_equal(status().failures, failures);
		for (uint16_t index = 0U; index < CONFIG_KFSW_FBO_SCHEDULE_ENTRIES; index++) {
			(void)kfsw_fbo_schedule_cancel(index);
		}
		counter = 0U;
		(void)kfsw_limits_sweep();
		k_sleep(REPEAT);
	}
}

/* A value that sits on its bound crosses it on every other sweep. */
ZTEST(limits, test_a_flapping_value_does_not_release_on_every_crossing)
{
	uint32_t fires;

	zassert_ok(load("t_counter > 10 1 0 count\n"));
	fires = status().fires;
	for (unsigned int second = 0U; second < CONFIG_KFSW_LIMITS_REPEAT_S; second++) {
		counter = ((second % 2U) == 0U) ? 11U : 10U;
		(void)kfsw_limits_sweep();
		zassert_equal(status().fires, fires + 1U, "released again after %u s", second);
		k_sleep(K_SECONDS(1));
	}
	counter = 11U;
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 2U, "the wait never ended");
}

/* The wait delays a crossing that lasts; it does not lose it. */
ZTEST(limits, test_a_crossing_that_outlasts_the_wait_is_released)
{
	uint32_t fires;

	zassert_ok(load("t_counter > 10 1 0 count\n"));
	fires = status().fires;
	counter = 11U;
	(void)kfsw_limits_sweep();
	counter = 0U;
	(void)kfsw_limits_sweep();
	counter = 11U;
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 1U);
	zassert_false(first_rule().latched, "a rule still waiting must show as armed");
	k_sleep(REPEAT);
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 2U);
	zassert_true(first_rule().latched);
}

/* Each rule waits for itself, and a new file starts every wait again. */
ZTEST(limits, test_the_wait_belongs_to_one_rule_of_one_file)
{
	uint32_t fires;

	zassert_ok(load("t_counter > 10 1 0 count\nt_temp > 10 1 0 level 1\n"));
	fires = status().fires;
	counter = 11U;
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 1U);
	temperature = 11;
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 2U, "one rule held back another");

	(void)kfsw_fbo_schedule_clear();
	zassert_ok(load("t_counter > 10 1 0 count\n"));
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 3U);
}

/* As another node sends it, on any link. */
static const struct kfsw_command_source ground = {
	.node = 19U, .via_csp = true, .interface = "KISS"};

static int load_by_command(const struct kfsw_command_source *source, const char *pin,
			   const char *name, struct kfsw_command_result *result)
{
	const struct kfsw_command_arg args[] = {
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = pin},
		{.type = KFSW_COMMAND_TYPE_TEXT, .value.text = name},
	};

	return kfsw_command_invoke_id(KFSW_COMMAND_ID_LIMITS_LOAD, args, (name != NULL) ? 2U : 1U,
				      source, result);
}

/* The ground replaces the rules of a flying node without restarting it. */
ZTEST(limits, test_the_command_loads_a_file_and_says_what_it_found)
{
	struct kfsw_command_result result;

	write_rules("t_counter > 10 1 0 count\nt_temp < -5 1 0 count\n");
	zassert_ok(load_by_command(&ground, CONFIG_KFSW_NODE_PIN, RULE_FILE, &result));
	zassert_equal(result.status, KFSW_COMMAND_OK);
	zassert_str_equal(result.detail, "rules=2");
	zassert_equal(status().rules, 2U);

	write_rules("t_counter > 10 1 0 count\n\nnosuch > 1 1 0 count\n");
	zassert_equal(load_by_command(&ground, CONFIG_KFSW_NODE_PIN, RULE_FILE, &result), -EINVAL);
	zassert_equal(result.status, KFSW_COMMAND_FAILED);
	zassert_str_equal(result.detail, "line 3: unknown parameter");
	zassert_equal(status().rules, 2U, "the previous set must stay in force");

	zassert_equal(load_by_command(&ground, CONFIG_KFSW_NODE_PIN, "absent.txt", &result),
		      -ENOENT);
	zassert_equal(result.status, KFSW_COMMAND_INVALID_ARGUMENT);
	zassert_str_equal(result.detail, "no such file");
	/* The line above belongs to the refused file, not to this name. */
	zassert_equal(load_by_command(&ground, CONFIG_KFSW_NODE_PIN, "../t.txt", &result), -EINVAL);
	zassert_equal(result.status, KFSW_COMMAND_INVALID_ARGUMENT);
	zassert_str_equal(result.detail, "the name must be a file without a path");
	zassert_equal(status().rules, 2U);
}

static void expect_no_digits(const char *digits)
{
	struct kfsw_event_record event;

	for (uint16_t age = 0U; kfsw_event_get(age, &event) == 0; age++) {
		for (size_t at = 0U; at + 4U <= sizeof(event.payload); at++) {
			zassert_true(memcmp(&event.payload[at], digits, 4U) != 0,
				     "event %u of source %u holds a pin", event.id, event.source);
		}
	}
}

/* A file can remove every rule, so nothing is loaded without the PIN. */
ZTEST(limits, test_the_command_loads_nothing_without_the_pin)
{
	static const char *const wrong[] = {"4321", "", "123", "12345", RULE_FILE};
	struct kfsw_command_result result;

	zassert_ok(load("t_counter > 10 1 0 count\n"));
	write_rules("# no rules\n");
	kfsw_event_clear();
	for (size_t index = 0U; index < ARRAY_SIZE(wrong); index++) {
		zassert_equal(load_by_command(&ground, wrong[index], RULE_FILE, &result), -EACCES);
		zassert_equal(result.status, KFSW_COMMAND_DENIED);
		zassert_str_equal(result.detail, "wrong pin");
	}
	/* The file alone: one argument, as the command took before it had a PIN. */
	zassert_equal(load_by_command(&ground, RULE_FILE, NULL, &result), -EINVAL);
	zassert_equal(result.status, KFSW_COMMAND_INVALID_ARGUMENT);
	zassert_equal(status().rules, 1U, "a refused command changed the rules");
	expect_no_digits("4321");

	zassert_ok(load_by_command(&ground, CONFIG_KFSW_NODE_PIN, RULE_FILE, &result));
	zassert_equal(status().rules, 0U);
	expect_no_digits(CONFIG_KFSW_NODE_PIN);
}

/* No person is there to quote the PIN, so a procedure is refused with the right one. */
ZTEST(limits, test_a_procedure_cannot_load_rules)
{
	const struct kfsw_command_source procedure = {0};
	struct kfsw_command_result result;

	zassert_ok(load("t_counter > 10 1 0 count\n"));
	write_rules("# no rules\n");
	zassert_equal(load_by_command(&procedure, CONFIG_KFSW_NODE_PIN, RULE_FILE, &result),
		      -EACCES);
	zassert_equal(result.status, KFSW_COMMAND_DENIED);
	zassert_equal(status().rules, 1U);
}

ZTEST(limits, test_a_rule_cannot_load_rules)
{
	expect_refused("t_counter > 1 1 0 limits_load " CONFIG_KFSW_NODE_PIN " " RULE_FILE "\n", 1U,
		       "a rule cannot release that command on this node");
}

ZTEST(limits, test_a_dwell_of_three_fires_on_the_third_sweep)
{
	uint32_t fires;

	zassert_ok(load("t_counter > 10 3 0 count\n"));
	fires = status().fires;

	counter = 20U;
	(void)kfsw_limits_sweep();
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires, "two sweeps are not three");

	counter = 0U;
	(void)kfsw_limits_sweep();
	zassert_equal(first_rule().streak, 0U, "a sweep inside the bound breaks the run");

	counter = 20U;
	(void)kfsw_limits_sweep();
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires);
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 1U);
}

ZTEST(limits, test_signed_and_float_parameters_compare_in_their_own_type)
{
	uint32_t fires;

	zassert_ok(load("t_temp < -5 1 0 count\nt_ratio >= 0.5 1 0 level 3\n"));
	fires = status().fires;

	temperature = 0;
	ratio = 0.25f;
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires);

	temperature = -6;
	ratio = 0.5f;
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, fires + 2U);
}

ZTEST(limits, test_disabling_stops_the_sweeps_and_keeps_the_rules)
{
	struct kfsw_limits_status before;

	zassert_ok(load("t_counter > 10 2 0 count\n"));
	counter = 20U;
	(void)kfsw_limits_sweep();
	before = status();

	kfsw_limits_enabled = 0U;
	zassert_equal(kfsw_limits_sweep(), -EACCES);
	zassert_equal(status().sweeps, before.sweeps);
	zassert_equal(status().rules, 1U, "disabling must not unload the rules");
	zassert_equal(first_rule().streak, 0U, "a disabled sweep breaks the run");

	kfsw_limits_enabled = 1U;
	zassert_equal(kfsw_limits_sweep(), 1);
	zassert_equal(status().fires, before.fires, "dwell starts again after enabling");
	(void)kfsw_limits_sweep();
	zassert_equal(status().fires, before.fires + 1U);
}

ZTEST(limits, test_the_table_reports_what_the_service_counted)
{
	struct kfsw_param_value value;

	struct kfsw_param_info info;
	zassert_ok(kfsw_param_get_info("limits_enabled", &info));
	zassert_true(info.flags & KFSW_PARAM_FLAG_ACTIVATION);
	/* An interval of 0 stops the sweeps too, so it takes the PIN as well. */
	zassert_ok(kfsw_param_get_info("limits_interval_ms", &info));
	zassert_true(info.flags & KFSW_PARAM_FLAG_ACTIVATION);
	zassert_ok(load("t_counter > 10 1 0 count\n"));
	zassert_ok(kfsw_param_get("limits_rules", &value));
	zassert_equal(value.scalar.u8, 1U);

	counter = 11U;
	(void)kfsw_limits_sweep();
	zassert_ok(kfsw_param_get("limits_fires", &value));
	zassert_equal(value.scalar.u32, status().fires);
	zassert_ok(kfsw_param_get("limits_last_fired", &value));
	zassert_equal(value.scalar.u8, 0U);
}

ZTEST(limits, test_zero_prefix_reads_the_local_parameter)
{
	zassert_ok(load("0:t_counter > 10 1 0 count\n"));
	zassert_equal(first_rule().read_node, 0U);
	zassert_str_equal(first_rule().parameter, "t_counter");
	counter = 11U;
	uint32_t fires = status().fires;
	zassert_equal(kfsw_limits_sweep(), 1);
	zassert_equal(status().fires, fires + 1U);
}

ZTEST(limits, test_remote_prefix_without_csp_is_refused)
{
	zassert_ok(load("t_counter > 10 1 0 count\n"));
	expect_refused("12:t_counter > 10 1 0 count\n", 1U, "this build has no remote parameters");
	zassert_str_equal(first_rule().parameter, "t_counter");
}
