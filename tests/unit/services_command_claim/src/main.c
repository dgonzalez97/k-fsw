/*
 * Copyright (c) 2026 K-FSW
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <kfsw/services/command.h>

#define OTHER_STACK_SIZE 2048
#define OTHER_PRIORITY 5

enum {
	ID_OPEN = 1,
	ID_BLOCK,
	ID_NESTED,
	ID_PIN,
	ID_NO_WAIT,
};

#define PIN_FLAGS (KFSW_COMMAND_FLAG_IRREVERSIBLE | KFSW_COMMAND_FLAG_PIN)

static atomic_t open_calls;
static K_SEM_DEFINE(handler_entered, 0, 1);
static K_SEM_DEFINE(handler_release, 0, 1);
static k_timeout_t handler_wait;
static atomic_t pause_admission;
static K_SEM_DEFINE(admission_paused, 0, 1);
static K_SEM_DEFINE(resume_admission, 0, 1);
extern struct k_mutex command_lock;

int __real_z_impl_k_mutex_lock(struct k_mutex *mutex, k_timeout_t timeout);

int __wrap_z_impl_k_mutex_lock(struct k_mutex *mutex, k_timeout_t timeout)
{
	if ((mutex == &command_lock) && atomic_cas(&pause_admission, 1, 0)) {
		k_sem_give(&admission_paused);
		zassert_ok(k_sem_take(&resume_admission, K_SECONDS(2)));
	}
	return __real_z_impl_k_mutex_lock(mutex, timeout);
}

static int handler_open(const struct kfsw_command_arg *args, size_t arg_count,
			const struct kfsw_command_source *source,
			struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

	atomic_inc(&open_calls);
	result->status = KFSW_COMMAND_OK;
	return 0;
}

static int handler_block(const struct kfsw_command_arg *args, size_t arg_count,
			 const struct kfsw_command_source *source,
			 struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

	k_sem_give(&handler_entered);
	(void)k_sem_take(&handler_release, handler_wait);
	result->status = KFSW_COMMAND_OK;
	return 0;
}

static int handler_nested(const struct kfsw_command_arg *args, size_t arg_count,
			  const struct kfsw_command_source *source,
			  struct kfsw_command_result *result)
{
	int outcome = kfsw_command_invoke("open_cmd", NULL, 0U, result);

	if (outcome != 0) {
		return outcome;
	}
	return handler_block(args, arg_count, source, result);
}

static const enum kfsw_command_type pin_types[] = {KFSW_COMMAND_TYPE_TEXT};

static const struct kfsw_command_definition commands[] = {
	{
		.id = ID_OPEN,
		.name = "open_cmd",
		.help = "Reachable from anywhere.",
		.handler = handler_open,
	},
	{
		.id = ID_BLOCK,
		.name = "block_cmd",
		.handler = handler_block,
	},
	{
		.id = ID_NESTED,
		.name = "nested_cmd",
		.handler = handler_nested,
	},
	{
		.id = ID_PIN,
		.name = "pin_cmd",
		.flags = PIN_FLAGS,
		.arg_count = 1U,
		.arg_types = pin_types,
		.handler = handler_open,
	},
	{
		.id = ID_NO_WAIT,
		.name = "no_wait_cmd",
		.flags = PIN_FLAGS | KFSW_COMMAND_FLAG_NO_WAIT,
		.arg_count = 1U,
		.arg_types = pin_types,
		.handler = handler_open,
	},
};

static const struct kfsw_command_definition_set definitions = {
	.commands = commands,
	.count = ARRAY_SIZE(commands),
};

static void *suite_setup(void)
{
	const struct kfsw_command_definition_set *const sets[] = {&definitions};
	static const struct kfsw_command_definition no_pin = {
		.id = 1U,
		.name = "no_pin_cmd",
		.flags = KFSW_COMMAND_FLAG_NO_WAIT,
		.handler = handler_open,
	};
	static const struct kfsw_command_definition_set refused = {.commands = &no_pin,
								   .count = 1U};
	const struct kfsw_command_definition_set *const refused_sets[] = {&refused};

	zassert_equal(kfsw_command_init(refused_sets, 1U), -EINVAL,
		      "a command without a PIN may skip the wait");
	zassert_equal(kfsw_command_init(sets, ARRAY_SIZE(sets)), 0, "registry did not freeze");
	return NULL;
}

static void suite_before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)kfsw_command_claim_release();
	atomic_clear(&open_calls);
	k_sem_reset(&handler_entered);
	k_sem_reset(&handler_release);
	handler_wait = K_SECONDS(2);
}

static int invoke(uint16_t id, const struct kfsw_command_source *source,
		  struct kfsw_command_result *result)
{
	memset(result, 0, sizeof(*result));
	return kfsw_command_invoke_id(id, NULL, 0U, source, result);
}

ZTEST(command_claim, test_a_command_from_another_node_reaches_its_handler)
{
	const struct kfsw_command_source remote = {.node = 7U, .via_csp = true};
	struct kfsw_command_result result;

	zassert_equal(invoke(ID_OPEN, &remote, &result), 0,
		      "a request from another node was refused");
	zassert_equal(atomic_get(&open_calls), 1, "the handler did not run");
}

static K_THREAD_STACK_DEFINE(other_stack, OTHER_STACK_SIZE);
static struct k_thread other_thread;
static int other_outcome;
static struct kfsw_command_result other_result;

static void other_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	other_outcome = invoke((uint16_t)POINTER_TO_UINT(a), NULL, &other_result);
}

static k_tid_t start_other_command(uint16_t id)
{
	return k_thread_create(&other_thread, other_stack, OTHER_STACK_SIZE, other_entry,
			       UINT_TO_POINTER(id), NULL, NULL, OTHER_PRIORITY, 0, K_NO_WAIT);
}

static void run_other_thread(void)
{
	k_tid_t tid = start_other_command(ID_OPEN);

	zassert_equal(k_thread_join(tid, K_SECONDS(5)), 0, "the second thread did not finish");
}

ZTEST(command_claim, test_shared_claim_serves_another_thread_and_counts_it)
{
	struct kfsw_command_claim_state state;

	zassert_equal(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_SHARED, "procedure"), 0,
		      "the claim was refused");
	run_other_thread();
	zassert_equal(other_outcome, 0, "a shared claim refused another thread");
	zassert_equal(atomic_get(&open_calls), 1, "the handler did not run for the other thread");

	zassert_equal(kfsw_command_claim_get(&state), 0, "the claim could not be read");
	zassert_true(state.held, "the claim was not reported as held");
	zassert_equal(state.mode, KFSW_COMMAND_CLAIM_SHARED, "the mode was not reported");
	zassert_equal(state.intrusions, 1U, "the intrusion was not counted");
	zassert_equal(state.refusals, 0U, "a shared claim counted a refusal");
	zassert_equal(strcmp(state.owner, "procedure"), 0, "the owner was not reported: %s",
		      state.owner);
}

ZTEST(command_claim, test_exclusive_claim_refuses_another_thread_and_names_the_holder)
{
	struct kfsw_command_claim_state state;

	zassert_equal(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"), 0,
		      "the claim was refused");
	run_other_thread();
	zassert_equal(other_outcome, -EBUSY, "an exclusive claim served another thread");
	zassert_equal(other_result.status, KFSW_COMMAND_BUSY, "the refusal did not report BUSY");
	zassert_not_null(strstr(other_result.detail, "procedure"),
			 "the refusal does not name the holder: %s", other_result.detail);
	zassert_equal(atomic_get(&open_calls), 0, "the handler ran despite the refusal");

	zassert_equal(kfsw_command_claim_get(&state), 0, "the claim could not be read");
	zassert_equal(state.refusals, 1U, "the refusal was not counted");
	zassert_equal(state.intrusions, 0U, "an exclusive claim counted an intrusion");
}

ZTEST(command_claim, test_holder_is_unaffected_by_its_own_claim)
{
	struct kfsw_command_result result;

	zassert_equal(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"), 0,
		      "the claim was refused");
	zassert_equal(invoke(ID_OPEN, NULL, &result), 0, "the holder refused itself");
	zassert_equal(atomic_get(&open_calls), 1, "the holder's invocation did not run");
}

ZTEST(command_claim, test_release_reopens_the_path)
{
	struct kfsw_command_claim_state state;

	zassert_equal(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"), 0,
		      "the claim was refused");
	zassert_equal(kfsw_command_claim_release(), 0, "the holder could not release");
	zassert_equal(kfsw_command_claim_get(&state), 0, "the claim could not be read");
	zassert_false(state.held, "the claim is still held after release");

	run_other_thread();
	zassert_equal(other_outcome, 0, "a released claim still refused another thread");
}

ZTEST(command_claim, test_a_second_thread_cannot_take_a_held_claim)
{
	zassert_equal(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_SHARED, "procedure"), 0,
		      "the claim was refused");
	zassert_equal(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"), 0,
		      "the holder could not change the mode");
	zassert_equal(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_SHARED, ""), -EINVAL,
		      "an empty owner was accepted");
}

ZTEST(command_claim, test_blocked_handler_bounds_admission_and_recovers)
{
	struct kfsw_command_result result;
	struct kfsw_command_stats before;
	struct kfsw_command_stats after;
	k_tid_t tid = start_other_command(ID_BLOCK);

	zassert_equal(k_sem_take(&handler_entered, K_SECONDS(1)), 0,
		      "blocking handler did not start");
	zassert_equal(kfsw_command_get_stats(&before), 0);
	int64_t started = k_uptime_get();
	int outcome = kfsw_command_invoke("open_cmd", NULL, 0U, &result);
	int64_t elapsed = k_uptime_get() - started;

	zassert_equal(kfsw_command_get_stats(&after), 0);
	k_sem_give(&handler_release);
	zassert_equal(k_thread_join(tid, K_SECONDS(5)), 0);
	zassert_equal(outcome, -EBUSY, "a blocked handler did not refuse admission");
	zassert_equal(result.status, KFSW_COMMAND_BUSY);
	zassert_equal(strcmp(result.detail, "open_cmd refused while block_cmd runs"), 0);
	zassert_true(elapsed >= CONFIG_KFSW_COMMAND_ADMISSION_MS, "admission refused too soon");
	zassert_true(elapsed <= CONFIG_KFSW_COMMAND_ADMISSION_MS + k_ticks_to_ms_ceil64(1),
		     "admission took %lld ms", elapsed);
	zassert_equal(atomic_get(&open_calls), 0, "refused handler ran");
	zassert_equal(after.invoked, before.invoked + 1U);
	zassert_equal(after.failed, before.failed + 1U);
	zassert_equal(other_outcome, 0);
	zassert_equal(other_result.status, KFSW_COMMAND_OK);
	zassert_equal(invoke(ID_OPEN, NULL, &result), 0);
	zassert_equal(result.status, KFSW_COMMAND_OK);
	zassert_equal(atomic_get(&open_calls), 1, "handler did not recover");
}

ZTEST(command_claim, test_handler_released_within_budget_allows_admission)
{
	struct kfsw_command_result result;

	handler_wait = K_MSEC(CONFIG_KFSW_COMMAND_ADMISSION_MS / 4);
	k_tid_t tid = start_other_command(ID_BLOCK);

	zassert_equal(k_sem_take(&handler_entered, K_SECONDS(1)), 0);
	int64_t started = k_uptime_get();
	int outcome = invoke(ID_OPEN, NULL, &result);
	int64_t elapsed = k_uptime_get() - started;

	zassert_equal(k_thread_join(tid, K_SECONDS(5)), 0);
	zassert_equal(outcome, 0, "admission did not wait for the short handler");
	zassert_equal(result.status, KFSW_COMMAND_OK);
	zassert_equal(other_outcome, 0);
	zassert_equal(atomic_get(&open_calls), 1);
	zassert_true(elapsed >= CONFIG_KFSW_COMMAND_ADMISSION_MS / 4);
	zassert_true(elapsed <= CONFIG_KFSW_COMMAND_ADMISSION_MS + k_ticks_to_ms_ceil64(1));
}

ZTEST(command_claim, test_nested_invocation_restores_running_command)
{
	struct kfsw_command_result result;
	k_tid_t tid = start_other_command(ID_NESTED);

	zassert_equal(k_sem_take(&handler_entered, K_SECONDS(1)), 0,
		      "nested invocation did not return");
	int outcome = invoke(ID_OPEN, NULL, &result);

	k_sem_give(&handler_release);
	zassert_equal(k_thread_join(tid, K_SECONDS(5)), 0);
	zassert_equal(other_outcome, 0, "nested invocation was refused");
	zassert_equal(atomic_get(&open_calls), 1);
	zassert_equal(outcome, -EBUSY);
	zassert_equal(result.status, KFSW_COMMAND_BUSY);
	zassert_equal(strcmp(result.detail, "open_cmd refused while nested_cmd runs"), 0);
}

ZTEST(command_claim, test_claim_change_while_invocation_waits_refuses_handler)
{
	struct kfsw_command_claim_state state;
	struct kfsw_command_stats before;
	struct kfsw_command_stats after;

	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_SHARED, "procedure"));
	zassert_ok(kfsw_command_get_stats(&before));
	zassert_ok(k_mutex_lock(&command_lock, K_NO_WAIT));
	atomic_set(&pause_admission, 1);
	k_tid_t tid = start_other_command(ID_OPEN);

	zassert_ok(k_sem_take(&admission_paused, K_SECONDS(1)));
	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"));
	k_mutex_unlock(&command_lock);
	k_sem_give(&resume_admission);
	zassert_ok(k_thread_join(tid, K_SECONDS(2)));
	zassert_equal(other_outcome, -EBUSY);
	zassert_equal(other_result.status, KFSW_COMMAND_BUSY);
	zassert_not_null(strstr(other_result.detail, "procedure"));
	zassert_equal(atomic_get(&open_calls), 0);
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_equal(state.refusals, 1U);
	zassert_equal(state.intrusions, 0U);
	zassert_ok(kfsw_command_get_stats(&after));
	zassert_equal(after.failed, before.failed + 1U);
	zassert_equal(after.invoked, before.invoked + 1U);
}

ZTEST(command_claim, test_claim_wait_is_bounded_by_running_handler)
{
	struct kfsw_command_claim_state state;
	k_tid_t tid = start_other_command(ID_BLOCK);

	zassert_ok(k_sem_take(&handler_entered, K_SECONDS(1)));
	int64_t started = k_uptime_get();
	int outcome = kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure");
	int64_t elapsed = k_uptime_get() - started;

	k_sem_give(&handler_release);
	zassert_ok(k_thread_join(tid, K_SECONDS(2)));
	zassert_equal(outcome, -EBUSY);
	zassert_true(elapsed >= CONFIG_KFSW_COMMAND_ADMISSION_MS);
	zassert_true(elapsed <= CONFIG_KFSW_COMMAND_ADMISSION_MS + k_ticks_to_ms_ceil64(1));
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_false(state.held);
}

static int invoke_pin(uint16_t id, const char *pin, struct kfsw_command_result *result)
{
	const struct kfsw_command_source remote = {.node = 7U, .via_csp = true};
	const struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = pin};

	return kfsw_command_invoke_id(id, &arg, 1U, &remote, result);
}

static void pin_entry(void *id, void *pin, void *unused)
{
	ARG_UNUSED(unused);

	other_outcome = invoke_pin((uint16_t)POINTER_TO_UINT(id), pin, &other_result);
}

/* The test thread holds the claim, so the sender is another thread. */
static void send_pin_from_other_thread(uint16_t id, const char *pin)
{
	k_tid_t tid = k_thread_create(&other_thread, other_stack, OTHER_STACK_SIZE, pin_entry,
				      UINT_TO_POINTER(id), (void *)pin, NULL, OTHER_PRIORITY, 0,
				      K_NO_WAIT);

	zassert_ok(k_thread_join(tid, K_SECONDS(5)));
}

ZTEST(command_claim, test_the_pin_passes_an_exclusive_claim)
{
	struct kfsw_command_claim_state state;

	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"));
	send_pin_from_other_thread(ID_PIN, "1234");
	zassert_ok(other_outcome, "refused: %s", other_result.detail);
	send_pin_from_other_thread(ID_NO_WAIT, "1234");
	zassert_ok(other_outcome, "refused: %s", other_result.detail);
	zassert_equal(atomic_get(&open_calls), 2);
	run_other_thread();
	zassert_equal(other_outcome, -EBUSY, "a command without a PIN passed the claim");

	zassert_ok(kfsw_command_claim_get(&state));
	zassert_true(state.held);
	zassert_equal(state.mode, KFSW_COMMAND_CLAIM_EXCLUSIVE);
	zassert_equal(state.intrusions, 2U, "%u intrusions", state.intrusions);
	zassert_equal(state.refusals, 1U);
}

ZTEST(command_claim, test_a_wrong_pin_does_not_pass_an_exclusive_claim)
{
	static const char *const pins[] = {"4321", "", "123", "12345"};
	struct kfsw_command_claim_state state;

	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_EXCLUSIVE, "procedure"));
	for (size_t i = 0U; i < ARRAY_SIZE(pins); i++) {
		send_pin_from_other_thread(ID_PIN, pins[i]);
		zassert_equal(other_outcome, -EACCES);
		send_pin_from_other_thread(ID_NO_WAIT, pins[i]);
		zassert_equal(other_outcome, -EACCES);
		zassert_equal(other_result.status, KFSW_COMMAND_DENIED);
	}
	zassert_equal(atomic_get(&open_calls), 0);
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_equal(state.intrusions, 0U);
}

ZTEST(command_claim, test_a_stuck_handler_does_not_hold_back_a_no_wait_command)
{
	struct kfsw_command_result result;
	k_tid_t tid = start_other_command(ID_BLOCK);

	zassert_ok(k_sem_take(&handler_entered, K_SECONDS(1)));
	int64_t started = k_uptime_get();
	int outcome = invoke_pin(ID_NO_WAIT, "1234", &result);
	int64_t elapsed = k_uptime_get() - started;
	int wrong = invoke_pin(ID_NO_WAIT, "4321", &result);
	/* The PIN alone does not skip the wait, and the busy handler is still named. */
	int waiting = invoke_pin(ID_PIN, "1234", &result);

	k_sem_give(&handler_release);
	zassert_ok(k_thread_join(tid, K_SECONDS(5)));
	zassert_ok(outcome, "the command waited for the stuck handler");
	zassert_true(elapsed < CONFIG_KFSW_COMMAND_ADMISSION_MS, "took %lld ms", elapsed);
	zassert_equal(wrong, -EACCES);
	zassert_equal(waiting, -EBUSY);
	zassert_equal(strcmp(result.detail, "pin_cmd refused while block_cmd runs"), 0, "%s",
		      result.detail);
	zassert_equal(atomic_get(&open_calls), 1);
	zassert_ok(other_outcome);
	zassert_equal(other_result.status, KFSW_COMMAND_OK);
}

ZTEST_SUITE(command_claim, NULL, suite_setup, suite_before, NULL, NULL);
