#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_string_conv.h>
#include <zephyr/sys/util.h>

#include <kfsw/services/health.h>

static int cmd_health_status(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_health_status status;
	int result;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	result = kfsw_health_get_status(&status);
	if (result != 0) {
		shell_error(sh, "health status unavailable (%d)", result);
		return result;
	}

	shell_print(sh, "K-FSW health");
	shell_print(sh, "state: %s", kfsw_health_state_name((enum kfsw_health_state)status.state));
	shell_print(sh, "feeding: %s", status.feeding ? "yes" : "no");
	shell_print(sh, "components: %u", status.count);
	shell_print(sh, "faults: %" PRIu32, status.faults);
	shell_print(sh, "feeds: %" PRIu32, status.feeds);
	if (status.faulted_by[0] != '\0') {
		shell_print(sh, "faulted_by: %s", status.faulted_by);
	}
	return 0;
}

static const char *const failure_names[] = {"none", "budget", "takeover", "no_watchdog"};

static int cmd_health_startup(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_health_startup_status status;
	int result;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	result = kfsw_health_get_startup_status(&status);
	if (result != 0) {
		shell_error(sh, "startup status unavailable (%d)", result);
		return result;
	}
	shell_print(sh, "phase: %s", kfsw_health_phase_name((enum kfsw_health_phase)status.phase));
	shell_print(sh, "stage: %u %s", status.stage_id, status.stage);
	shell_print(sh, "budget_ms: %" PRIu32, status.budget_ms);
	shell_print(sh, "elapsed_ms: %" PRIu32, status.elapsed_ms);
	shell_print(sh, "total_ms: %" PRIu32, status.total_ms);
	shell_print(sh, "failure: %s",
		    (status.failure < ARRAY_SIZE(failure_names)) ? failure_names[status.failure]
								 : "unknown");
	return 0;
}

#if CONFIG_KFSW_HEALTH_TIMING
/*
 * Read outside evaluation. The line format is parsed by
 * tools/startup-supervision-timing.py; keep the two in step.
 */
static int cmd_health_timing(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_health_timing timing;
	struct kfsw_health_stage_sample sample;
	int result;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	result = kfsw_health_get_timing(&timing);
	if (result != 0) {
		shell_error(sh, "timing unavailable (%d)", result);
		return result;
	}
	shell_print(sh, "@TIMING begin samples=%u overflow=%" PRIu32, timing.samples,
		    timing.overflow);
	for (uint8_t index = 0U; kfsw_health_get_stage_sample(index, &sample) == 0; index++) {
		shell_print(sh,
			    "@TIMING stage id=%u name=%s budget_ms=%" PRIu32
			    " duration_ms=%" PRIu32,
			    sample.stage_id, sample.stage, sample.budget_ms, sample.duration_ms);
	}
	shell_print(sh, "@TIMING takeover_ms=%" PRIu32, timing.takeover_ms);
	shell_print(sh,
		    "@TIMING evaluations=%" PRIu32 " late_max_ms=%" PRIu32
		    " duration_max_us=%" PRIu32,
		    timing.evaluations, timing.evaluation_late_max_ms, timing.evaluation_max_us);
	shell_print(sh, "@TIMING queue_gap_max_ms=%" PRIu32, timing.queue_gap_max_ms);
	shell_print(sh, "@TIMING end");
	return 0;
}
#endif

#if CONFIG_KFSW_HEALTH_QUEUE_HEARTBEAT
static K_SEM_DEFINE(never_given, 0, 1);

static void block_forever(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)k_sem_take(&never_given, K_FOREVER);
}
static K_WORK_DEFINE(block_work, block_forever);

/* Blocks the system workqueue for good: the board resets once health starves
 * the watchdog. Used to show the diagnosis comes from outside the queue. */
static int cmd_health_block_workqueue(const struct shell *sh, size_t argc, char **argv)
{
	if ((argc != 2U) || (strcmp(argv[1], "confirm") != 0)) {
		shell_error(sh, "This blocks the system workqueue until the board resets.");
		shell_error(sh, "Run: health block-workqueue confirm");
		return -EINVAL;
	}
	(void)k_work_submit(&block_work);
	shell_print(sh, "System workqueue blocked; expect faulted_by: %s, then a reset",
		    KFSW_HEALTH_QUEUE_COMPONENT);
	return 0;
}
#endif

static int cmd_health_list(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_health_component component;
	uint8_t shown = 0U;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "%-16s %10s %10s %8s %s", "NAME", "DEADLINE", "SINCE", "REPORTS", "STATE");

	for (uint8_t index = 0U; index < KFSW_HEALTH_MAX_COMPONENTS; index++) {
		if (kfsw_health_get_component(index, &component) != 0) {
			continue;
		}
		shell_print(sh, "%-16s %10" PRIu32 " %10" PRIu32 " %8" PRIu32 " %s", component.name,
			    component.deadline_ms, component.since_report_ms, component.reports,
			    component.overdue ? "overdue" : "ok");
		shown++;
	}

	shell_print(sh, "Components listed: %u", shown);
	return 0;
}

static int cmd_health_watch(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t handle = 0U;
	unsigned long deadline;
	int parse_error = 0;
	int result;

	/* Watching a component that never reports resets the board, so ask for confirm. */
	if ((argc != 4U) || (strcmp(argv[3], "confirm") != 0)) {
		shell_error(sh, "This registers a component that nothing reports.");
		shell_error(sh, "The board will reset once its deadline passes.");
		shell_error(sh, "Run: health watch <name> <deadline_ms> confirm");
		return -EINVAL;
	}

	deadline = shell_strtoul(argv[2], 0, &parse_error);
	if ((parse_error != 0) || (deadline == 0UL) || (deadline > UINT32_MAX)) {
		shell_error(sh, "Invalid deadline: %s", argv[2]);
		return -EINVAL;
	}

	result = kfsw_health_register(argv[1], (uint32_t)deadline, &handle);
	if (result != 0) {
		shell_error(sh, "could not watch %s (%d)", argv[1], result);
		return result;
	}

	shell_print(sh, "Watching %s with a %lu ms deadline; nothing is reporting it", argv[1],
		    deadline);
	shell_print(sh, "Report it with: health report %u", handle);
	return 0;
}

static int cmd_health_report(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long handle;
	int parse_error = 0;
	int result;

	ARG_UNUSED(argc);

	handle = shell_strtoul(argv[1], 0, &parse_error);
	if ((parse_error != 0) || (handle > UINT8_MAX)) {
		shell_error(sh, "Invalid handle: %s", argv[1]);
		return -EINVAL;
	}

	result = kfsw_health_report((uint8_t)handle);
	if (result != 0) {
		shell_error(sh, "could not report handle %lu (%d)", handle, result);
		return result;
	}

	shell_print(sh, "Reported");
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	health_commands,
#if CONFIG_KFSW_HEALTH_QUEUE_HEARTBEAT
	SHELL_CMD_ARG(block-workqueue, NULL,
		      "Block the system workqueue until reset: block-workqueue confirm",
		      cmd_health_block_workqueue, 1, 1),
#endif
	SHELL_CMD_ARG(list, NULL, "Show each watched component and its deadline",
		      cmd_health_list, 1, 0),
	SHELL_CMD_ARG(report, NULL, "Report a component alive: report <handle>",
		      cmd_health_report, 2, 0),
	SHELL_CMD_ARG(startup, NULL, "Show the startup phase and current stage",
		      cmd_health_startup, 1, 0),
	SHELL_CMD_ARG(status, NULL, "Show whether the watchdog is being fed, and why",
		      cmd_health_status, 1, 0),
#if CONFIG_KFSW_HEALTH_TIMING
	SHELL_CMD_ARG(timing, NULL, "Print startup and supervision timing samples",
		      cmd_health_timing, 1, 0),
#endif
	SHELL_CMD_ARG(watch, NULL,
		      "Watch a component nothing reports: watch <name> <ms> confirm",
		      cmd_health_watch, 1, 3),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(health, &health_commands, "Health monitoring.", NULL);
