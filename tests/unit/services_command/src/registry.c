#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <kfsw/services/command.h>

static int handler(const struct kfsw_command_arg *args, size_t arg_count,
		   const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	struct kfsw_command_info info;

	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);
	ARG_UNUSED(result);

	/* A handler can look up another command in the published registry. */
	return kfsw_command_find("takes_text", &info);
}

static void check_invalid_definitions(void)
{
	static const struct kfsw_command_definition duplicate_id[] = {
		{.id = 1U, .name = "a", .handler = handler},
		{.id = 1U, .name = "b", .handler = handler},
	};
	static const struct kfsw_command_definition duplicate_name[] = {
		{.id = 1U, .name = "a", .handler = handler},
		{.id = 2U, .name = "a", .handler = handler},
	};
	static const struct kfsw_command_definition no_handler[] = {
		{.id = 1U, .name = "a"},
	};
	static const struct kfsw_command_definition too_many_args[] = {
		{.id = 1U,
		 .name = "a",
		 .arg_count = KFSW_COMMAND_MAX_ARGS + 1U,
		 .handler = handler},
	};
	static const struct kfsw_command_definition missing_types[] = {
		{.id = 1U, .name = "a", .arg_count = 1U, .handler = handler},
	};
	static const enum kfsw_command_type unknown_kind[] = {KFSW_COMMAND_TYPE_TEXT, 0};
	static const struct kfsw_command_definition bad_type[] = {
		{.id = 1U,
		 .name = "a",
		 .arg_count = 2U,
		 .arg_types = unknown_kind,
		 .handler = handler},
	};
	const struct kfsw_command_definition_set sets[] = {
		{.commands = duplicate_id, .count = ARRAY_SIZE(duplicate_id)},
		{.commands = duplicate_name, .count = ARRAY_SIZE(duplicate_name)},
		{.commands = no_handler, .count = ARRAY_SIZE(no_handler)},
		{.commands = too_many_args, .count = ARRAY_SIZE(too_many_args)},
		{.commands = missing_types, .count = ARRAY_SIZE(missing_types)},
		{.commands = bad_type, .count = ARRAY_SIZE(bad_type)},
	};
	const int expected[] = {-EEXIST, -EEXIST, -EINVAL, -E2BIG, -EINVAL, -EINVAL};

	for (size_t index = 0U; index < ARRAY_SIZE(sets); index++) {
		const struct kfsw_command_definition_set *const one[] = {&sets[index]};

		zassert_equal(kfsw_command_init(one, 1U), expected[index],
			      "set %zu was not rejected as expected", index);
		zassert_false(kfsw_command_is_initialized(),
			      "a rejected set must not leave the registry usable");
	}
}

static bool count_command(const struct kfsw_command_info *info, void *context)
{
	ARG_UNUSED(info);
	(*(size_t *)context)++;
	return true;
}

static void check_unpublished(void)
{
	struct kfsw_command_stats stats;
	struct kfsw_command_info info;
	struct kfsw_command_result result;
	size_t seen = 0U;

	zassert_false(kfsw_command_is_initialized());
	zassert_ok(kfsw_command_get_stats(&stats));
	zassert_equal(stats.registered, 0U);
	kfsw_command_visit(count_command, &seen);
	zassert_equal(seen, 0U);
	zassert_equal(kfsw_command_find("noop", &info), -EACCES);
	zassert_equal(kfsw_command_invoke("noop", NULL, 0U, &result), -EACCES);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
	zassert_equal(kfsw_command_invoke_id(1U, NULL, 0U, NULL, &result), -EACCES);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
	zassert_equal(kfsw_command_log_length("takes_text secret"), strlen("takes_text"));
}

static const char second_name[] = "takes_text";
static const struct kfsw_command_definition commands[] = {
	{.id = 1U, .name = "noop", .handler = handler},
	{.id = 2U, .name = second_name, .handler = handler},
};
static const struct kfsw_command_definition_set valid_set = {
	.commands = commands,
	.count = ARRAY_SIZE(commands),
};

static K_SEM_DEFINE(validation_paused, 0, 1);
static K_SEM_DEFINE(resume_validation, 0, 1);
static K_THREAD_STACK_DEFINE(builder_stack, 2048);
static struct k_thread builder;
static int build_result;

void *__real_memchr(const void *buffer, int value, size_t size);

void *__wrap_memchr(const void *buffer, int value, size_t size)
{
	/* Pause the builder after one command, even on a single simulated CPU. */
	if ((buffer == second_name) && (k_current_get() == &builder)) {
		k_sem_give(&validation_paused);
		if (k_sem_take(&resume_validation, K_SECONDS(2)) != 0) {
			return NULL;
		}
	}
	return __real_memchr(buffer, value, size);
}

static void build_registry(void *a, void *b, void *c)
{
	const struct kfsw_command_definition_set *const sets[] = {&valid_set};

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	build_result = kfsw_command_init(sets, ARRAY_SIZE(sets));
}

ZTEST(command_registry, test_failed_attempts_allow_one_complete_publication)
{
	const struct kfsw_command_definition_set *const partial[] = {&valid_set, NULL};
	struct kfsw_command_stats stats;
	struct kfsw_command_info info;
	struct kfsw_command_result result;
	size_t seen = 0U;

	check_invalid_definitions();
	zassert_equal(kfsw_command_init(partial, ARRAY_SIZE(partial)), -EINVAL);
	check_unpublished();

	k_tid_t tid = k_thread_create(&builder, builder_stack, K_THREAD_STACK_SIZEOF(builder_stack),
				      build_registry, NULL, NULL, NULL, 5, 0, K_NO_WAIT);

	zassert_ok(k_sem_take(&validation_paused, K_SECONDS(1)));
	zassert_equal(kfsw_command_init(NULL, 0U), -EBUSY);
	check_unpublished();
	k_sem_give(&resume_validation);
	zassert_ok(k_thread_join(tid, K_SECONDS(2)));
	zassert_ok(build_result);

	zassert_true(kfsw_command_is_initialized());
	zassert_ok(kfsw_command_get_stats(&stats));
	zassert_equal(stats.registered, ARRAY_SIZE(commands));
	zassert_ok(kfsw_command_find("takes_text", &info));
	zassert_equal(info.id, 2U);
	kfsw_command_visit(count_command, &seen);
	zassert_equal(seen, ARRAY_SIZE(commands));
	zassert_ok(kfsw_command_invoke("noop", NULL, 0U, &result));
	zassert_equal(result.status, KFSW_COMMAND_OK);
}

ZTEST_SUITE(command_registry, NULL, NULL, NULL, NULL, NULL);
