#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_string_conv.h>
#include <zephyr/sys/printk.h>

#include <kfsw/services/resmon.h>
#include "shell_source.h"

#define THREAD_PAGE_SIZE 4U
#define STACK_SCAN_LIMIT 4096U

struct thread_row {
	char name[32];
	char state[24];
	int priority;
#if !CONFIG_ARCH_POSIX
	size_t stack_bytes;
	size_t unused;
	bool measured;
#endif
#if CONFIG_SCHED_THREAD_USAGE
	uint64_t cycles;
	bool counted;
#endif
};

struct thread_page {
	unsigned int offset;
	unsigned int total;
	unsigned int count;
	struct thread_row rows[THREAD_PAGE_SIZE];
};

static void collect_thread(const struct k_thread *thread, void *data)
{
	struct thread_page *page = data;
	k_tid_t id = (k_tid_t)thread;

	if (page->total++ < page->offset || page->count == THREAD_PAGE_SIZE) {
		return;
	}
	struct thread_row *row = &page->rows[page->count++];

	/* Copy only values. Thread objects and their names can change after the walk. */
	(void)k_thread_name_copy(id, row->name, sizeof(row->name) - 1U);
	row->priority = k_thread_priority_get(id);
	(void)k_thread_state_str(id, row->state, sizeof(row->state));
#if !CONFIG_ARCH_POSIX
	row->stack_bytes = thread->stack_info.size;
	if (row->stack_bytes >= CONFIG_KFSW_RESMON_MIN_STACK_BYTES &&
	    row->stack_bytes <= STACK_SCAN_LIMIT) {
		row->measured = k_thread_stack_space_get(thread, &row->unused) == 0;
	}
#endif
#if CONFIG_SCHED_THREAD_USAGE
	k_thread_runtime_stats_t stats;

	if (k_thread_runtime_stats_get(id, &stats) == 0) {
		row->cycles = stats.execution_cycles;
		row->counted = true;
	}
#endif
}

static void print_thread(const struct shell *sh, unsigned int index, const struct thread_row *row)
{
#if CONFIG_ARCH_POSIX
	const char *margin = "host";
#else
	char margin[32];

	if (row->measured) {
		(void)snprintk(margin, sizeof(margin), "%zu/%zu", row->unused, row->stack_bytes);
	} else {
		(void)snprintk(margin, sizeof(margin), "n/a/%zu", row->stack_bytes);
	}
#endif
#if CONFIG_SCHED_THREAD_USAGE
	char cycles[21] = "n/a";

	if (row->counted) {
		(void)snprintk(cycles, sizeof(cycles), "%llu", (unsigned long long)row->cycles);
	}
#else
	const char *cycles = "n/a";
#endif
	shell_print(sh, "thread[%u] %s prio=%d state=%s free_B=%s cycles=%s", index,
		    row->name[0] ? row->name : "unnamed", row->priority,
		    row->state[0] ? row->state : "ready", margin, cycles);
}

static int cmd_resmon_threads(const struct shell *sh, size_t argc, char **argv)
{
	struct thread_page page = {0};

	if (!kfsw_shell_source(sh).shell) {
		shell_error(sh, "Thread details require the local debug shell");
		return -EACCES;
	}
	if (argc == 2U) {
		int error = 0;
		unsigned long offset = shell_strtoul(argv[1], 10, &error);

		if (argv[1][0] < '0' || argv[1][0] > '9' || error != 0 || offset > UINT16_MAX) {
			shell_error(sh, "Invalid thread offset");
			return -EINVAL;
		}
		page.offset = (unsigned int)offset;
	}
	/* Keep thread storage from being recycled during the unlocked iteration.
	 * Scheduler locking only excludes ordinary threads on this CPU. Leave
	 * interrupts enabled for the stack scans and unlock before console I/O.
	 */
	if (IS_ENABLED(CONFIG_SMP) || CONFIG_NUM_METAIRQ_PRIORITIES > 0) {
		shell_error(sh, "Thread snapshots require one CPU without MetaIRQ threads");
		return -ENOTSUP;
	}
	k_sched_lock();
	k_thread_foreach_unlocked(collect_thread, &page);
	k_sched_unlock();
	if (page.count == 0U) {
		shell_error(sh, "No thread at offset %u", page.offset);
		return -ENOENT;
	}
	for (unsigned int i = 0U; i < page.count; i++) {
		print_thread(sh, page.offset + i, &page.rows[i]);
	}
	if (page.offset + page.count < page.total) {
		shell_print(sh, "next: resmon threads %u", page.offset + page.count);
	}
	return 0;
}

static void print_status(const struct shell *sh, const struct kfsw_resmon_status *status)
{
	shell_print(sh, "state: %s", status->running ? "sweeping" : "stopped");
	shell_print(sh, "threads: %u read, %u unmeasured", status->threads, status->unmeasured);
	shell_print(sh, "last_used: %u%%", status->last_used_percent);
	shell_print(sh, "worst_used: %u%% on %s", status->worst_used_percent, status->worst_thread);
	shell_print(sh, "worst_free: %u of %u bytes", status->worst_unused_bytes,
		    status->worst_stack_bytes);
	shell_print(sh, "tightest: %u of %u bytes on %s", status->tightest_unused_bytes,
		    status->tightest_stack_bytes, status->tightest_thread);
	shell_print(sh, "alert_at: %u%%", status->alert_percent);
	shell_print(sh, "sweeps: %u alerts: %u", status->sweeps, status->alerts);
}

static int cmd_resmon_show(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_resmon_status status;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	(void)kfsw_resmon_get_status(&status);
	print_status(sh, &status);
	return 0;
}

static int cmd_resmon_sample(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_resmon_status status;
	int threads;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	threads = kfsw_resmon_sample();
	if (threads < 0) {
		shell_error(sh, "Sweep failed: %d", threads);
		return threads;
	}

	(void)kfsw_resmon_get_status(&status);
	print_status(sh, &status);
	return 0;
}

static int cmd_resmon_alert(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long percent;
	int parse_error = 0;
	int result;

	ARG_UNUSED(argc);

	percent = shell_strtoul(argv[1], 0, &parse_error);
	if ((parse_error != 0) || (percent > UINT32_MAX)) {
		shell_error(sh, "Invalid percentage: %s", argv[1]);
		return -EINVAL;
	}

	result = kfsw_resmon_set_alert_percent((uint32_t)percent);
	if (result != 0) {
		shell_error(sh, "Percentage refused: %d", result);
		return result;
	}

	shell_print(sh, "Resource monitor alert: %lu%%", percent);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(resmon_commands,
	SHELL_CMD_ARG(alert, NULL, "Set the stack use that raises an event: alert <percent>",
		      cmd_resmon_alert, 2, 0),
	SHELL_CMD_ARG(sample, NULL, "Sweep the threads now", cmd_resmon_sample, 1, 0),
	SHELL_CMD_ARG(show, NULL, "Show what the last sweep found", cmd_resmon_show, 1, 0),
	SHELL_CMD_ARG(threads, NULL, "List four local threads at a time: threads [offset]",
		      cmd_resmon_threads, 1, 1),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(resmon, &resmon_commands, "Resource monitor.", NULL);
