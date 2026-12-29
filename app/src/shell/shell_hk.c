#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_string_conv.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <kfsw/services/hk.h>
#include <kfsw/services/parameter.h>

#include "hk_entries.h"
#if CONFIG_KFSW_COMMAND_CSP
#include <kfsw/services/command.h>

#include "shell_command.h"
#endif

static int setting_result(const struct shell *sh, int result)
{
	if (result == KFSW_HK_APPLIED_UNSAVED) {
		struct kfsw_hk_stats stats;

		(void)kfsw_hk_get_stats(&stats);
		shell_error(sh, "Applied in RAM; save failed: %d", stats.last_save_error);
	}
	return result;
}

/* A value above the limit is refused: cut down to size it would name another report. */
static int parse_max(const struct shell *sh, const char *text, uint32_t *out, uint32_t maximum,
		     const char *what)
{
	int parse_error = 0;
	unsigned long parsed = shell_strtoul(text, 0, &parse_error);

	if ((parse_error != 0) || (parsed > maximum)) {
		shell_error(sh, "Invalid %s: %s", what, text);
		return -EINVAL;
	}
	*out = (uint32_t)parsed;
	return 0;
}

static int parse_u32(const struct shell *sh, const char *text, uint32_t *out, const char *what)
{
	return parse_max(sh, text, out, UINT32_MAX, what);
}

static int parse_report(const struct shell *sh, const char *text, uint32_t *report)
{
	return parse_max(sh, text, report, CONFIG_KFSW_HK_REPORTS - 1U, "report");
}

/* Parsing is shared with the command service in hk_entries.c. */
static int parse_entry(const struct shell *sh, const char *text, struct kfsw_hk_entry *entry)
{
	if (kfsw_app_hk_parse_entry(text, entry) != 0) {
		shell_error(sh, "Invalid entry '%s': use [node:]table:offset", text);
		return -EINVAL;
	}
	return 0;
}

#if CONFIG_KFSW_COMMAND_CSP
/*
 * A leading node sends the setting to that node, as in "param set [node]".
 * With --retry last, the request carries a ticket.
 */
static bool names_node(size_t argc, char **argv, size_t local_argc)
{
	if ((argc > 1U) && (strcmp(argv[argc - 1U], "--retry") == 0)) {
		argc--;
	}
	return argc > local_argc;
}

static int run_remote(const struct shell *sh, const char *command, size_t argc, char **argv)
{
	uint16_t node;
	int result = kfsw_shell_parse_node(sh, argv[1], &node);

	return (result != 0) ? result
			     : kfsw_shell_run_command(sh, node, command, argc - 2U, &argv[2]);
}

/* hk_define carries the entries as one text argument. */
static int define_remote(const struct shell *sh, size_t argc, char **argv)
{
	static char entries[KFSW_COMMAND_MAX_TEXT_SIZE + 1U];
	char *args[3] = {argv[2], entries, "--retry"};
	size_t last = argc;
	size_t used = 0U;
	uint16_t node;
	int result;

	result = kfsw_shell_parse_node(sh, argv[1], &node);
	if (result != 0) {
		return result;
	}
	if (strcmp(argv[argc - 1U], "--retry") == 0) {
		last--;
	}
	entries[0] = '\0';
	for (size_t index = 3U; index < last; index++) {
		int written = snprintf(&entries[used], sizeof(entries) - used, "%s%s",
				       (used == 0U) ? "" : " ", argv[index]);

		if ((written < 0) || ((size_t)written >= (sizeof(entries) - used))) {
			shell_error(sh, "Entries are longer than %u bytes",
				    KFSW_COMMAND_MAX_TEXT_SIZE);
			return -E2BIG;
		}
		used += (size_t)written;
	}
	return kfsw_shell_run_command(sh, node, "hk_define", (last < argc) ? 3U : 2U, args);
}
#endif

static int cmd_hk_define(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_hk_entry entries[CONFIG_KFSW_HK_ENTRIES];
	uint32_t report;
	uint8_t retrieval_class = KFSW_HK_CLASS_DEFAULT;
	size_t first_entry = 2U;
	size_t count;
	int result;

#if CONFIG_KFSW_COMMAND_CSP
	/* Entries hold a ':', so a plain number after the report names a node. */
	if ((argc > 3U) && (strchr(argv[2], ':') == NULL) &&
	    (strncmp(argv[2], "class=", 6U) != 0)) {
		return define_remote(sh, argc, argv);
	}
#endif

	result = parse_report(sh, argv[1], &report);
	if (result != 0) {
		return result;
	}
	if (strncmp(argv[2], "class=", 6U) == 0) {
		const char *text = argv[2];
		result = kfsw_app_hk_parse_class(&text, &retrieval_class);
		if (result != 0 || *text != '\0') {
			shell_error(sh, "Class must be 0..7");
			return result != 0 ? result : -EINVAL;
		}
		first_entry++;
	}
	if (argc <= first_entry) {
		return -EINVAL;
	}
	count = argc - first_entry;
	if (count > ARRAY_SIZE(entries)) {
		shell_error(sh, "A report holds at most %u values",
			    (unsigned int)ARRAY_SIZE(entries));
		return -E2BIG;
	}

	for (size_t index = 0U; index < count; index++) {
		result = parse_entry(sh, argv[index + first_entry], &entries[index]);
		if (result != 0) {
			return result;
		}
	}

	result = kfsw_hk_define_class((uint8_t)report, entries, count, retrieval_class);
	if (setting_result(sh, result) == KFSW_HK_APPLIED_UNSAVED) {
		return result;
	}
	if (result != 0) {
		shell_error(sh, "define report %u: %d", report, result);
		return result;
	}
	shell_print(sh, "report %u defines %u values", report, (unsigned int)count);
	return 0;
}

static int cmd_hk_clear(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t report;
	int result;

#if CONFIG_KFSW_COMMAND_CSP
	if (names_node(argc, argv, 2U)) {
		return run_remote(sh, "hk_clear", argc, argv);
	}
#else
	ARG_UNUSED(argc);
#endif
	result = parse_report(sh, argv[1], &report);
	if (result != 0) {
		return result;
	}
	result = kfsw_hk_clear((uint8_t)report);
	if (setting_result(sh, result) == KFSW_HK_APPLIED_UNSAVED) {
		return result;
	}
	if (result != 0) {
		shell_error(sh, "clear report %u: %d", report, result);
		return result;
	}
	shell_print(sh, "report %u cleared", report);
	return 0;
}

static int cmd_hk_show(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_hk_stats stats;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	(void)kfsw_hk_get_stats(&stats);
	shell_print(sh, "reports defined: %u", stats.reports);
	shell_print(sh, "collections: %u", stats.collections);
	shell_print(sh, "scheduled attempts: %u, missed slots: %u", stats.scheduled_attempts,
		    stats.missed_slots);
#if CONFIG_KFSW_HK_PERSISTENCE
	shell_print(sh, "settings: %s, save error: %d, load error: %d",
		    stats.settings_dirty ? "unsaved" : "saved", stats.last_save_error,
		    stats.last_load_error);
#endif
	shell_print(sh, "failed collections: %u", stats.failures);
	shell_print(sh, "absent values: %u", stats.entries_failed);
	shell_print(sh, "samples overwritten: %u", stats.overwritten);
	shell_print(sh, "last collection: %u", stats.last_seconds);
#if CONFIG_KFSW_HK_BEACON
	shell_print(sh, "beacons sent: %u", stats.beacons_sent);
	shell_print(sh, "beacons skipped: %u", stats.beacons_skipped);
#endif

	for (uint8_t report = 0U; report < CONFIG_KFSW_HK_REPORTS; report++) {
		struct kfsw_hk_entry entries[CONFIG_KFSW_HK_ENTRIES];
		size_t count = ARRAY_SIZE(entries);
		uint32_t period = 0U;
		uint16_t depth = 0U;
		uint8_t retrieval_class = KFSW_HK_CLASS_DEFAULT;

		if (kfsw_hk_get_definition(report, entries, &count) != 0) {
			continue;
		}
		(void)kfsw_hk_get_period(report, &period);
		(void)kfsw_hk_depth(report, &depth);
		(void)kfsw_hk_get_class(report, &retrieval_class);
		shell_print(sh, "report %u class %u", report, retrieval_class);
		shell_print(sh, "report %u: %u values, period %u ms, %u samples held", report,
			    (unsigned int)count, period, depth);
#if CONFIG_KFSW_HK_BEACON
		/* Only printed when beaconing is on. */
		{
			uint16_t beacon_node = 0U;
			uint32_t beacon_ms = 0U;

			if ((kfsw_hk_get_beacon(report, &beacon_node, &beacon_ms) == 0) &&
			    (beacon_ms != 0U)) {
				shell_print(sh, "  beacons to node %u every %u ms", beacon_node,
					    beacon_ms);
			}
		}
#endif
		for (size_t index = 0U; index < count; index++) {
			shell_print(sh, "  node %u  table %u  offset 0x%02x", entries[index].node,
				    (unsigned int)(entries[index].param_id >> 8),
				    (unsigned int)(entries[index].param_id & 0xFFU));
		}
	}
	return 0;
}

static int cmd_hk_collect(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t report;
	int result;

	ARG_UNUSED(argc);
	result = parse_report(sh, argv[1], &report);
	if (result != 0) {
		return result;
	}
	result = kfsw_hk_collect((uint8_t)report);
	if (result != 0) {
		shell_error(sh, "collect report %u: %d", report, result);
		return result;
	}
	shell_print(sh, "report %u collected", report);
	return 0;
}

/* One sample, live or read back from the file, printed the same way. */
static void print_sample(const struct shell *sh, const struct kfsw_hk_sample *sample)
{
	char line[3 * 32 + 1];
	size_t used = 0U;

	/* Name the flags instead of printing the hex byte. */
	shell_print(sh, "seq %u  at %u%s  %u values%s  %u bytes", sample->sequence, sample->seconds,
		    ((sample->flags & KFSW_HK_FLAG_CLOCK_UNSET) != 0U) ? " (no clock)" : "",
		    sample->entry_count,
		    ((sample->flags & KFSW_HK_FLAG_INCOMPLETE) != 0U) ? " (incomplete)" : "",
		    sample->length);

	/* The values as they go out, so a bench can compare a frame against the
	 * parameters it was built from.
	 */
	for (size_t index = KFSW_HK_HEADER_SIZE; index < sample->length; index++) {
		if ((used + 3U) >= sizeof(line)) {
			break;
		}
		used += (size_t)snprintk(&line[used], sizeof(line) - used, "%02x",
					 sample->data[index]);
	}
	line[used] = '\0';
	shell_print(sh, "  %s", line);
}

static int cmd_hk_get(const struct shell *sh, size_t argc, char **argv)
{
	static struct kfsw_hk_sample sample;
	uint32_t report;
	uint32_t wanted = 1U;
	int result;

	result = parse_report(sh, argv[1], &report);
	if (result != 0) {
		return result;
	}
	if (argc > 2U) {
		result = parse_u32(sh, argv[2], &wanted, "count");
		if (result != 0) {
			return result;
		}
	}

	for (uint32_t age = 0U; age < wanted; age++) {
		result = kfsw_hk_get((uint8_t)report, (uint16_t)age, &sample);
		if (result != 0) {
			if (age == 0U) {
				shell_error(sh, "report %u has nothing at age %u", report, age);
			}
			break;
		}
		print_sample(sh, &sample);
	}
	return 0;
}

static int cmd_hk_period(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t report;
	uint32_t period;
	int result;

#if CONFIG_KFSW_COMMAND_CSP
	if (names_node(argc, argv, 3U)) {
		return run_remote(sh, "hk_period", argc, argv);
	}
#else
	ARG_UNUSED(argc);
#endif
	result = parse_report(sh, argv[1], &report);
	if (result != 0) {
		return result;
	}
	result = parse_u32(sh, argv[2], &period, "period");
	if (result != 0) {
		return result;
	}
	result = kfsw_hk_set_period((uint8_t)report, period);
	if (setting_result(sh, result) == KFSW_HK_APPLIED_UNSAVED) {
		return result;
	}
	if (result != 0) {
		shell_error(sh, "period for report %u: %d", report, result);
		return result;
	}
	shell_print(sh, "report %u every %u ms", report, period);
	return 0;
}

#if CONFIG_KFSW_HK_STORE
static int cmd_hk_store(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t report;
	uint32_t interval;
	int result;

	ARG_UNUSED(argc);

	if ((parse_report(sh, argv[1], &report) != 0) ||
	    (parse_u32(sh, argv[2], &interval, "interval") != 0)) {
		return -EINVAL;
	}
	result = kfsw_hk_set_store((uint8_t)report, interval);
	if (setting_result(sh, result) == KFSW_HK_APPLIED_UNSAVED) {
		return result;
	}
	if (result != 0) {
		shell_error(sh, "store for report %u: %d", report, result);
		return result;
	}
	if (interval == 0U) {
		shell_print(sh, "report %u keeps samples in RAM only; the file it wrote stays",
			    report);
	} else {
		shell_print(sh, "report %u stores every %u ms", report, interval);
	}
	return 0;
}

static int cmd_hk_store_clear(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t report;
	int result;

	ARG_UNUSED(argc);

	if (parse_report(sh, argv[1], &report) != 0) {
		return -EINVAL;
	}
	result = kfsw_hk_clear_store((uint8_t)report);
	if (setting_result(sh, result) == KFSW_HK_APPLIED_UNSAVED) {
		return result;
	}
	if (result != 0) {
		shell_error(sh, "store_clear for report %u: %d", report, result);
		return result;
	}
	shell_print(sh, "report %u stops storing and its file is removed", report);
	return 0;
}
#endif

#if CONFIG_KFSW_HK_BEACON
static int cmd_hk_beacon(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t report;
	uint32_t node;
	uint32_t interval;
	int result;

	ARG_UNUSED(argc);

	if ((parse_report(sh, argv[1], &report) != 0) ||
	    (parse_max(sh, argv[2], &node, UINT16_MAX, "node") != 0) ||
	    (parse_u32(sh, argv[3], &interval, "interval") != 0)) {
		return -EINVAL;
	}
	result = kfsw_hk_set_beacon((uint8_t)report, (uint16_t)node, interval);
	if (setting_result(sh, result) == KFSW_HK_APPLIED_UNSAVED) {
		return result;
	}
	if (result == -ERANGE) {
		shell_error(sh, "beacon interval must be 0 or at least %u ms",
			    CONFIG_KFSW_HK_BEACON_FLOOR_MS);
		return result;
	}
	if (result != 0) {
		shell_error(sh, "beacon for report %u: %d", report, result);
		return result;
	}
	if (interval == 0U) {
		shell_print(sh, "report %u stops beaconing", report);
	} else {
		shell_print(sh, "report %u beacons to node %u every %u ms", report, node, interval);
	}
	return 0;
}
#endif

#if CONFIG_KFSW_HK_PERSISTENCE
static int cmd_hk_save(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	int result = kfsw_hk_save();

	if (result != 0) {
		shell_error(sh, "Save failed: %d", result);
	} else {
		shell_print(sh, "Settings saved");
	}
	return result;
}
#endif

#if CONFIG_KFSW_HK_STORE
/*
 * A filter from optional arguments, so the common case is one word. Each
 * argument is name=value, because an operator during a pass is not going to
 * remember a positional order.
 */
static int parse_filter(const struct shell *sh, size_t argc, char **argv,
			struct kfsw_hk_store_filter *filter)
{
	uint32_t report;
	int result = parse_report(sh, argv[1], &report);

	if (result != 0) {
		return result;
	}
	*filter = (struct kfsw_hk_store_filter){.report = (uint8_t)report};

	for (size_t index = 2U; index < argc; index++) {
		const char *argument = argv[index];
		const char *value = strchr(argument, '=');
		uint32_t limit = UINT32_MAX;
		uint32_t parsed;

		if ((strncmp(argument, "from=", 5U) == 0) || (strncmp(argument, "to=", 3U) == 0)) {
			limit = UINT16_MAX;
		} else if (strncmp(argument, "skip=", 5U) == 0) {
			limit = UINT8_MAX;
		}
		if (value == NULL) {
			shell_error(sh, "Expected name=value, got %s", argument);
			return -EINVAL;
		}
		value++;
		result = parse_max(sh, value, &parsed, limit, "value");
		if (result != 0) {
			return result;
		}

		if (strncmp(argument, "from=", 5U) == 0) {
			filter->from_sequence = (uint16_t)parsed;
		} else if (strncmp(argument, "to=", 3U) == 0) {
			filter->to_sequence = (uint16_t)parsed;
		} else if (strncmp(argument, "since=", 6U) == 0) {
			filter->from_seconds = parsed;
		} else if (strncmp(argument, "until=", 6U) == 0) {
			filter->to_seconds = parsed;
		} else if (strncmp(argument, "skip=", 5U) == 0) {
			filter->without_flags = (uint8_t)parsed;
		} else {
			shell_error(sh, "Unknown filter: %s", argument);
			return -EINVAL;
		}
	}
	return 0;
}

static int cmd_hk_stored(const struct shell *sh, size_t argc, char **argv)
{
	static struct kfsw_hk_sample sample;
	struct kfsw_hk_store_filter filter;
	struct kfsw_hk_store_info info;
	uint16_t matching = 0U;
	int result = parse_filter(sh, argc, argv, &filter);

	if (result != 0) {
		return result;
	}

	result = kfsw_hk_store_query(filter.report, &info);
	if (result != 0) {
		shell_error(sh, "report %u has no stored history: %d", filter.report, result);
		return result;
	}
	shell_print(sh, "file: %u of %u slots, %u bytes each, every %u ms", info.records,
		    info.capacity, info.record_size, info.interval_ms);
	if (info.records != 0U) {
		shell_print(sh, "held: seq %u..%u", info.oldest, info.newest);
	}

	result = kfsw_hk_store_count(&filter, &matching);
	if (result != 0) {
		shell_error(sh, "count failed: %d", result);
		return result;
	}
	shell_print(sh, "selected: %u", matching);

	for (uint16_t index = 0U; index < matching; index++) {
		if (kfsw_hk_store_read(&filter, index, &sample) != 0) {
			break;
		}
		print_sample(sh, &sample);
	}
	return 0;
}

static int cmd_hk_extract(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_hk_store_filter filter;
	uint16_t records = 0U;
	int result;

	/* The path is the second argument; the filter starts after it, so it is
	 * parsed from a list with the path taken out.
	 */
	char *filter_argv[CONFIG_KFSW_HK_ENTRIES + 2U];
	size_t filter_argc = 1U;

	if (argc > ARRAY_SIZE(filter_argv)) {
		shell_error(sh, "Too many filters");
		return -EINVAL;
	}
	filter_argv[0] = argv[0];
	filter_argv[filter_argc] = argv[1];
	filter_argc++;
	for (size_t index = 3U; index < argc; index++) {
		filter_argv[filter_argc] = argv[index];
		filter_argc++;
	}

	result = parse_filter(sh, filter_argc, filter_argv, &filter);
	if (result != 0) {
		return result;
	}

	result = kfsw_hk_store_extract(&filter, argv[2], &records);
	if (result != 0) {
		shell_error(sh, "extract failed: %d", result);
		return result;
	}

	shell_print(sh, "Extracted %u records to %s", records, argv[2]);
	return 0;
}
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(
	hk_commands,
#if CONFIG_KFSW_HK_PERSISTENCE
	SHELL_CMD_ARG(save, NULL, "Save settings; replace a rejected snapshot", cmd_hk_save, 1, 0),
#endif
#if CONFIG_KFSW_COMMAND_CSP
	SHELL_CMD_ARG(define, NULL,
		      "Name a report: define [node] <report> [class=N] <[node:]table:offset> ... [--retry]",
		      cmd_hk_define, 3, CONFIG_KFSW_HK_ENTRIES + 3),
	SHELL_CMD_ARG(clear, NULL, "Forget a report: clear [node] <report> [--retry]", cmd_hk_clear, 2, 2),
#else
	SHELL_CMD_ARG(define, NULL, "Name a report: define <report> [class=N] <[node:]table:offset> ...",
		      cmd_hk_define, 3, CONFIG_KFSW_HK_ENTRIES + 1),
	SHELL_CMD_ARG(clear, NULL, "Forget a report: clear <report>", cmd_hk_clear, 2, 0),
#endif
	SHELL_CMD_ARG(show, NULL, "Show the reports and the counters", cmd_hk_show, 1, 0),
	SHELL_CMD_ARG(collect, NULL, "Collect now: collect <report>", cmd_hk_collect, 2, 0),
	SHELL_CMD_ARG(get, NULL, "Read samples back: get <report> [count]", cmd_hk_get, 2, 1),
#if CONFIG_KFSW_COMMAND_CSP
	SHELL_CMD_ARG(period, NULL, "Collect repeatedly; 0 to stop: period [node] <report> <ms> [--retry]",
		      cmd_hk_period, 3, 2),
#else
	SHELL_CMD_ARG(period, NULL, "Collect repeatedly; 0 to stop: period <report> <ms>",
		      cmd_hk_period, 3, 0),
#endif
#if CONFIG_KFSW_HK_STORE
	SHELL_CMD_ARG(store, NULL, "Keep samples in a file; 0 to stop: store <report> <ms>",
		      cmd_hk_store, 3, 0),
	SHELL_CMD_ARG(store_clear, NULL, "Stop storing and delete the file: store_clear <report>",
		      cmd_hk_store_clear, 2, 0),
	SHELL_CMD_ARG(stored, NULL,
		      "Read stored samples: stored <report> [from=<sequence>] [to=<sequence>] "
		      "[since=<seconds>] [until=<seconds>] [skip=<flags>]",
		      cmd_hk_stored, 2, CONFIG_KFSW_HK_ENTRIES),
	SHELL_CMD_ARG(extract, NULL,
		      "Stored samples to a file: extract <report> <path> [from=<sequence>] [to=<sequence>] "
		      "[since=<seconds>] [until=<seconds>] [skip=<flags>]",
		      cmd_hk_extract, 3, CONFIG_KFSW_HK_ENTRIES),
#endif
#if CONFIG_KFSW_HK_BEACON
	SHELL_CMD_ARG(beacon, NULL,
		      "Send unprompted; 0 to stop, "
		      STRINGIFY(CONFIG_KFSW_HK_BEACON_FLOOR_MS) " at least: beacon <report> <node> <ms>",
		      cmd_hk_beacon, 4, 0),
#endif
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(hk, &hk_commands, "Housekeeping: collect a set of values in one pass.", NULL);
