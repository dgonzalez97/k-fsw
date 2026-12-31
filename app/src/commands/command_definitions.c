#include "commands/command_definitions.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>

#include <kfsw/platform/time.h>

#define KFSW_LOG_MODULE KFSW_LOG_MODULE_COMMAND
#if CONFIG_KFSW_LASTWORDS
#include <kfsw/platform/lastwords.h>
#include <kfsw/services/boot.h>
#endif
#include <kfsw/services/golden.h>
#include <kfsw/services/log.h>
#if CONFIG_KFSW_JOURNAL
#include <kfsw/services/journal.h>
#endif

#if CONFIG_KFSW_CSP
#include <kfsw/comms/csp.h>
#endif

#if CONFIG_KFSW_PARAM
#include "../parameters/tables.h"
#endif

#if CONFIG_KFSW_STORAGE
#include <kfsw/platform/storage.h>
#endif
#if CONFIG_KFSW_HK
#include <kfsw/services/hk.h>

#include "../hk_entries.h"
#endif

#if CONFIG_KFSW_EVENT
#include <kfsw/services/event.h>
#endif

/*
 * Application commands: noop, info (read-only) and reboot (mutating).
 */

#define KFSW_COMMAND_ID_NOOP 1U
#define KFSW_COMMAND_ID_INFO 2U
#define KFSW_COMMAND_ID_REBOOT 3U
#define KFSW_COMMAND_ID_EVENT_STATS 4U
#define KFSW_COMMAND_ID_EVENT_TAIL 5U
#define KFSW_COMMAND_ID_HK_DEFINE 6U
#define KFSW_COMMAND_ID_HK_PERIOD 7U
#define KFSW_COMMAND_ID_HK_CLEAR 8U
#define KFSW_COMMAND_ID_JOURNAL_STATS 9U
#define KFSW_COMMAND_ID_JOURNAL_TAIL 10U
#define KFSW_COMMAND_ID_JOURNAL_TIME 11U
#define KFSW_COMMAND_ID_JOURNAL_ADMISSION 12U
#define KFSW_COMMAND_ID_JOURNAL_RETENTION 13U
#define KFSW_COMMAND_ID_CLOCK_SET 14U
#define KFSW_COMMAND_ID_ROUTES_KEEP 15U

/* Give the reply time to leave before the reset takes the link down. */
#define KFSW_COMMAND_REBOOT_DELAY_MS 500U

static int command_noop(const struct kfsw_command_arg *args, size_t arg_count,
			const struct kfsw_command_source *source,
			struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);

	result->status = KFSW_COMMAND_OK;
	(void)snprintf(result->detail, sizeof(result->detail), "noop from node %u", source->node);
	return 0;
}

static int command_info(const struct kfsw_command_arg *args, size_t arg_count,
			const struct kfsw_command_source *source,
			struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

#if CONFIG_KFSW_STORAGE
	struct kfsw_storage_info storage;

	kfsw_storage_get_info(&storage);
	(void)snprintf(result->detail, sizeof(result->detail),
		       "uptime_ms=%" PRIu64 " storage=%s free_bytes=%" PRIu64,
		       kfsw_time_monotonic_ms(), storage.ready ? "ready" : "down",
		       storage.free_bytes);
#else
	(void)snprintf(result->detail, sizeof(result->detail),
		       "uptime_ms=%" PRIu64 " storage=absent", kfsw_time_monotonic_ms());
#endif
	result->status = KFSW_COMMAND_OK;
	return 0;
}

#if CONFIG_KFSW_CSP
/* The pin, seconds since 1970 UTC and nanoseconds. */
static const enum kfsw_command_type clock_set_args[] = {
	KFSW_COMMAND_TYPE_TEXT, KFSW_COMMAND_TYPE_U32, KFSW_COMMAND_TYPE_U32};

static int command_clock_set(const struct kfsw_command_arg *args, size_t arg_count,
			     const struct kfsw_command_source *source,
			     struct kfsw_command_result *result)
{
	const uint32_t seconds = args[1].value.u32;
	const struct kfsw_csp_clock clock = {
		.seconds = (int32_t)seconds,
		.nanoseconds = args[2].value.u32,
	};
	int outcome;

	ARG_UNUSED(arg_count);
	if ((seconds > INT32_MAX) || !kfsw_csp_clock_is_set(&clock) ||
	    (clock.nanoseconds >= NSEC_PER_SEC)) {
		result->status = KFSW_COMMAND_INVALID_ARGUMENT;
		(void)snprintf(result->detail, sizeof(result->detail), "not a usable time");
		return -EINVAL;
	}
	outcome = kfsw_csp_clock_set(&clock);
	if (outcome != 0) {
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "clock set: %d", outcome);
		return outcome;
	}
	kfsw_log_info("Clock set by node %u", source->node);
	(void)snprintf(result->detail, sizeof(result->detail), "utc=%" PRIu32, seconds);
	return 0;
}
#endif

#if CONFIG_KFSW_CSP && CONFIG_KFSW_PARAM && CONFIG_KFSW_BOOT_STORE && !CONFIG_KFSW_GOLDEN_IMAGE
static const enum kfsw_command_type routes_keep_args[] = {KFSW_COMMAND_TYPE_TEXT};

static int command_routes_keep(const struct kfsw_command_arg *args, size_t arg_count,
			       const struct kfsw_command_source *source,
			       struct kfsw_command_result *result)
{
	int outcome;

	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);
	outcome = kfsw_csp_parameters_keep_routes();
	if (outcome == -ENOENT) {
		/* Also the answer to a repeat after a lost reply. */
		(void)snprintf(result->detail, sizeof(result->detail), "no routes on trial");
		return 0;
	}
	if (outcome != 0) {
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "routes not saved: %d",
			       outcome);
		return outcome;
	}
	kfsw_log_info("Routes confirmed by node %u", source->node);
	(void)snprintf(result->detail, sizeof(result->detail), "routes kept");
	return 0;
}
#endif

#if CONFIG_REBOOT
static void reboot_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	kfsw_log_warning("Rebooting on command");
#if CONFIG_KFSW_LASTWORDS
	/* Leave a note before the reset. */
#if CONFIG_KFSW_PARAM
	kfsw_lastwords_write(KFSW_LASTWORDS_COMMANDED, 0U, (uint32_t)kfsw_time_monotonic_ms(),
			     kfsw_boot_get_count());
#else
	kfsw_lastwords_write(KFSW_LASTWORDS_COMMANDED, 0U, (uint32_t)kfsw_time_monotonic_ms(), 0U);
#endif
#endif
	sys_reboot(SYS_REBOOT_COLD);
}

static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_work_handler);

/* A hosted node has no recovery image, but must know the command to send it. */
#if CONFIG_KFSW_GOLDEN || CONFIG_ARCH_POSIX
static int command_golden_enter(const struct kfsw_command_arg *args, size_t arg_count,
				const struct kfsw_command_source *source,
				struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);

#if CONFIG_KFSW_GOLDEN
	int outcome;

	outcome = kfsw_golden_enter(&reboot_work, KFSW_COMMAND_REBOOT_DELAY_MS);
	if (outcome != 0) {
		result->status = (outcome == -ENOENT) ? KFSW_COMMAND_DENIED : KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "entry failed (%d)",
			       outcome);
		return outcome;
	}
	kfsw_log_warning("Recovery image requested by node %u", source->node);
	result->status = KFSW_COMMAND_ACCEPTED;
	(void)snprintf(result->detail, sizeof(result->detail), "rebooting in %u ms",
		       KFSW_COMMAND_REBOOT_DELAY_MS);
	return 0;
#else
	ARG_UNUSED(source);
	result->status = KFSW_COMMAND_UNAVAILABLE;
	(void)snprintf(result->detail, sizeof(result->detail), "no recovery image on this node");
	return -ENOTSUP;
#endif
}
#endif

/* Text, so 0123 keeps its zero and 0007 doesn't match 7. */
static const enum kfsw_command_type reboot_arg_types[] = {KFSW_COMMAND_TYPE_TEXT};

static int command_reboot(const struct kfsw_command_arg *args, size_t arg_count,
			  const struct kfsw_command_source *source,
			  struct kfsw_command_result *result)
{
	/* The registry has checked the PIN in args. */
	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);

	/* Reset after a short delay so the reply is sent first. */
	if (k_work_schedule(&reboot_work, K_MSEC(KFSW_COMMAND_REBOOT_DELAY_MS)) < 0) {
		result->status = KFSW_COMMAND_BUSY;
		return -EBUSY;
	}
	kfsw_log_warning("Reboot requested by node %u", source->node);
	result->status = KFSW_COMMAND_ACCEPTED;
	(void)snprintf(result->detail, sizeof(result->detail), "rebooting in %u ms",
		       KFSW_COMMAND_REBOOT_DELAY_MS);
	return 0;
}
#endif /* CONFIG_REBOOT */

#if CONFIG_KFSW_EVENT
static int command_event_stats(const struct kfsw_command_arg *args, size_t arg_count,
			       const struct kfsw_command_source *source,
			       struct kfsw_command_result *result)
{
	struct kfsw_event_stats stats;

	ARG_UNUSED(args);
	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

	(void)kfsw_event_get_stats(&stats);
	(void)snprintf(result->detail, sizeof(result->detail),
		       "held=%u/%u rec=%u old=%u bad=%u prot=%u", stats.held, stats.capacity,
		       stats.recorded, stats.overwritten, stats.rejected,
		       stats.protected_overwritten);
	result->status = KFSW_COMMAND_OK;
	return 0;
}

/* Read event records by age. */
static int command_event_tail(const struct kfsw_command_arg *args, size_t arg_count,
			      const struct kfsw_command_source *source,
			      struct kfsw_command_result *result)
{
	struct kfsw_event_record record;
	char payload_text[(KFSW_EVENT_MAX_PAYLOAD_SIZE * 2U) + 1U];
	int outcome;

	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

	if (args[0].value.u32 > UINT16_MAX) {
		result->status = KFSW_COMMAND_INVALID_ARGUMENT;
		return -EINVAL;
	}
	outcome = kfsw_event_get((uint16_t)args[0].value.u32, &record);
	if (outcome != 0) {
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "no record at age %u",
			       args[0].value.u32);
		return outcome;
	}
	for (uint8_t index = 0U; index < record.payload_size; index++) {
		(void)snprintf(&payload_text[index * 2U], 3U, "%02x", record.payload[index]);
	}
	payload_text[record.payload_size * 2U] = '\0';

	(void)snprintf(result->detail, sizeof(result->detail),
		       "seq=%u t_ms=%u src=%s id=%u sev=%u data=%s", record.sequence,
		       (unsigned int)(record.monotonic_us / 1000U),
		       kfsw_event_source_name((enum kfsw_event_source)record.source), record.id,
		       record.severity, payload_text);
	result->status = KFSW_COMMAND_OK;
	return 0;
}

static const enum kfsw_command_type event_tail_args[] = {KFSW_COMMAND_TYPE_U32};
#endif /* CONFIG_KFSW_EVENT */

#if CONFIG_KFSW_HK
/*
 * Housekeeping commands, so reports can be set up from the ground. The entries
 * are one text argument in the shell syntax, because a command has at most four
 * arguments.
 */
static int command_hk_define(const struct kfsw_command_arg *args, size_t arg_count,
			     const struct kfsw_command_source *source,
			     struct kfsw_command_result *result)
{
	struct kfsw_hk_entry entries[CONFIG_KFSW_HK_ENTRIES];
	size_t count = 0U;
	uint8_t retrieval_class;
	const char *text = args[1].value.text;
	int outcome;

	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

	if (args[0].value.u32 > UINT8_MAX) {
		result->status = KFSW_COMMAND_INVALID_ARGUMENT;
		return -EINVAL;
	}

	outcome = kfsw_app_hk_parse_class(&text, &retrieval_class);
	if (outcome == 0) {
		outcome = kfsw_app_hk_parse_entries(text, entries, ARRAY_SIZE(entries), &count);
	}
	if (outcome != 0) {
		result->status = KFSW_COMMAND_INVALID_ARGUMENT;
		if (outcome == -ERANGE) {
			(void)snprintf(result->detail, sizeof(result->detail),
				       "class must be 0..7");
		} else if (outcome == -E2BIG) {
			(void)snprintf(result->detail, sizeof(result->detail),
				       "more than %u entries", (unsigned int)ARRAY_SIZE(entries));
		} else {
			/* A text argument is at most 64 bytes, so a long list arrives cut
			 * and fails here; quote it back so the ground can see that.
			 */
			(void)snprintf(result->detail, sizeof(result->detail),
				       "cannot read '%s' as [node:]table:offset",
				       args[1].value.text);
		}
		return outcome;
	}

	outcome = kfsw_hk_define_class((uint8_t)args[0].value.u32, entries, count, retrieval_class);
	if (outcome == KFSW_HK_APPLIED_UNSAVED) {
		struct kfsw_hk_stats stats;

		(void)kfsw_hk_get_stats(&stats);
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail),
			       "applied in RAM; save failed: %d", stats.last_save_error);
		return outcome;
	}
	if (outcome != 0) {
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "define report %u: %d",
			       args[0].value.u32, outcome);
		return outcome;
	}
	(void)snprintf(result->detail, sizeof(result->detail), "report %u defines %u values",
		       args[0].value.u32, (unsigned int)count);
	return 0;
}

static int command_hk_period(const struct kfsw_command_arg *args, size_t arg_count,
			     const struct kfsw_command_source *source,
			     struct kfsw_command_result *result)
{
	int outcome;

	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

	if (args[0].value.u32 > UINT8_MAX) {
		result->status = KFSW_COMMAND_INVALID_ARGUMENT;
		return -EINVAL;
	}
	outcome = kfsw_hk_set_period((uint8_t)args[0].value.u32, args[1].value.u32);
	if (outcome == KFSW_HK_APPLIED_UNSAVED) {
		struct kfsw_hk_stats stats;

		(void)kfsw_hk_get_stats(&stats);
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail),
			       "applied in RAM; save failed: %d", stats.last_save_error);
		return outcome;
	}
	if (outcome != 0) {
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "period for report %u: %d",
			       args[0].value.u32, outcome);
		return outcome;
	}
	(void)snprintf(result->detail, sizeof(result->detail), "report %u every %u ms",
		       args[0].value.u32, args[1].value.u32);
	return 0;
}

static int command_hk_clear(const struct kfsw_command_arg *args, size_t arg_count,
			    const struct kfsw_command_source *source,
			    struct kfsw_command_result *result)
{
	int outcome;

	ARG_UNUSED(arg_count);
	ARG_UNUSED(source);

	if (args[0].value.u32 > UINT8_MAX) {
		result->status = KFSW_COMMAND_INVALID_ARGUMENT;
		return -EINVAL;
	}
	outcome = kfsw_hk_clear((uint8_t)args[0].value.u32);
	if (outcome == KFSW_HK_APPLIED_UNSAVED) {
		struct kfsw_hk_stats stats;

		(void)kfsw_hk_get_stats(&stats);
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail),
			       "applied in RAM; save failed: %d", stats.last_save_error);
		return outcome;
	}
	if (outcome != 0) {
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "clear report %u: %d",
			       args[0].value.u32, outcome);
		return outcome;
	}
	(void)snprintf(result->detail, sizeof(result->detail), "report %u cleared",
		       args[0].value.u32);
	return 0;
}

static const enum kfsw_command_type hk_define_args[] = {KFSW_COMMAND_TYPE_U32,
							KFSW_COMMAND_TYPE_TEXT};
static const enum kfsw_command_type hk_period_args[] = {KFSW_COMMAND_TYPE_U32,
							KFSW_COMMAND_TYPE_U32};
static const enum kfsw_command_type hk_clear_args[] = {KFSW_COMMAND_TYPE_U32};
#endif /* CONFIG_KFSW_HK */

#if CONFIG_KFSW_JOURNAL
static int command_journal_stats(const struct kfsw_command_arg *args, size_t count,
				 const struct kfsw_command_source *source,
				 struct kfsw_command_result *result)
{
	struct kfsw_journal_stats stats;

	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	(void)kfsw_journal_get_stats(&stats);
	result->status = KFSW_COMMAND_OK;
	(void)snprintf(result->detail, sizeof(result->detail),
		       "held=%u queued=%u drop=%u err=%u bad=%u ready=%u last=%d", stats.held,
		       stats.queued, stats.dropped, stats.errors, stats.corrupt, stats.ready,
		       stats.last_error);
	return 0;
}

static int command_journal_admission(const struct kfsw_command_arg *args, size_t count,
				     const struct kfsw_command_source *source,
				     struct kfsw_command_result *result)
{
	struct kfsw_journal_stats stats;
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	(void)kfsw_journal_get_stats(&stats);
	result->status = KFSW_COMMAND_OK;
	(void)snprintf(result->detail, sizeof(result->detail),
		       "invalid=%u filter=%u full=%u protected_full=%u", stats.invalid,
		       stats.filtered, stats.refused, stats.protected_refused);
	return 0;
}

static int command_journal_retention(const struct kfsw_command_arg *args, size_t count,
				     const struct kfsw_command_source *source,
				     struct kfsw_command_result *result)
{
	struct kfsw_journal_stats stats;
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	(void)kfsw_journal_get_stats(&stats);
	result->status = KFSW_COMMAND_OK;
	(void)snprintf(result->detail, sizeof(result->detail),
		       "overwritten=%u protected_overwritten=%u", stats.overwritten,
		       stats.protected_overwritten);
	return 0;
}

static int journal_record(const struct kfsw_command_arg *args, struct kfsw_journal_record *record,
			  struct kfsw_command_result *result)
{
	int outcome = (args[0].value.u32 <= UINT16_MAX)
			      ? kfsw_journal_get((uint16_t)args[0].value.u32, record)
			      : -EINVAL;

	if (outcome == -ENOENT) {
		result->status = KFSW_COMMAND_FAILED;
		(void)snprintf(result->detail, sizeof(result->detail), "no record at age %u",
			       args[0].value.u32);
	} else if (outcome != 0) {
		result->status = KFSW_COMMAND_UNAVAILABLE;
		(void)snprintf(result->detail, sizeof(result->detail), "journal read: %d", outcome);
	} else {
		result->status = KFSW_COMMAND_OK;
	}
	return outcome;
}

static int command_journal_tail(const struct kfsw_command_arg *args, size_t count,
				const struct kfsw_command_source *source,
				struct kfsw_command_result *result)
{
	struct kfsw_journal_record record;
	static const char hex[] = "0123456789abcdef";
	char data[KFSW_EVENT_MAX_PAYLOAD_SIZE * 2U + 1U];

	ARG_UNUSED(count);
	ARG_UNUSED(source);
	if (journal_record(args, &record, result) != 0) {
		return 0;
	}
	for (size_t i = 0; i < record.event.payload_size; i++) {
		data[2U * i] = hex[record.event.payload[i] >> 4];
		data[2U * i + 1U] = hex[record.event.payload[i] & 15U];
	}
	data[2U * record.event.payload_size] = '\0';
	(void)snprintf(result->detail, sizeof(result->detail),
		       "seq=%" PRIu64 " boot=%" PRIu64 " src=%s id=%u sev=%u data=%s",
		       record.sequence, record.boot,
		       kfsw_event_source_name((enum kfsw_event_source)record.event.source),
		       record.event.id, record.event.severity, data);
	return 0;
}

static int command_journal_time(const struct kfsw_command_arg *args, size_t count,
				const struct kfsw_command_source *source,
				struct kfsw_command_result *result)
{
	struct kfsw_journal_record record;

	ARG_UNUSED(count);
	ARG_UNUSED(source);
	if (journal_record(args, &record, result) == 0) {
		(void)snprintf(result->detail, sizeof(result->detail),
			       "seq=%" PRIu64 " up_us=%" PRIu64 " utc=%" PRId64 " valid=%u",
			       record.sequence, record.event.monotonic_us, record.utc_seconds,
			       record.utc_valid);
	}
	return 0;
}

static const enum kfsw_command_type journal_age[] = {KFSW_COMMAND_TYPE_U32};
#endif

static const struct kfsw_command_definition app_commands[] = {
#if CONFIG_KFSW_JOURNAL
	{.id = KFSW_COMMAND_ID_JOURNAL_ADMISSION,
	 .name = "journal_admission",
	 .help = "Read journal admission losses.",
	 .handler = command_journal_admission},
	{.id = KFSW_COMMAND_ID_JOURNAL_RETENTION,
	 .name = "journal_retention",
	 .help = "Read journal rotation losses.",
	 .handler = command_journal_retention},
	{.id = KFSW_COMMAND_ID_JOURNAL_STATS,
	 .name = "journal_stats",
	 .help = "Read persistent journal status.",
	 .handler = command_journal_stats},
	{.id = KFSW_COMMAND_ID_JOURNAL_TAIL,
	 .name = "journal_tail",
	 .arg_count = 1U,
	 .arg_types = journal_age,
	 .help = "Read a journal event by age, newest is 0.",
	 .handler = command_journal_tail},
	{.id = KFSW_COMMAND_ID_JOURNAL_TIME,
	 .name = "journal_time",
	 .arg_count = 1U,
	 .arg_types = journal_age,
	 .help = "Read a journal event's sequence and time by age.",
	 .handler = command_journal_time},
#endif
	{
		.id = KFSW_COMMAND_ID_NOOP,
		.name = "noop",
		.help = "Round trip with no effect.",
		.handler = command_noop,
	},
	{
		.id = KFSW_COMMAND_ID_INFO,
		.name = "info",
		.help = "Report uptime and storage state.",
		.handler = command_info,
	},
#if CONFIG_KFSW_EVENT
	{
		.id = KFSW_COMMAND_ID_EVENT_STATS,
		.name = "event_stats",
		.help = "Report event record counters.",
		.handler = command_event_stats,
	},
	{
		.id = KFSW_COMMAND_ID_EVENT_TAIL,
		.name = "event_tail",
		.help = "Read one recorded event by age, newest is 0.",
		.arg_count = 1U,
		.arg_types = event_tail_args,
		.handler = command_event_tail,
	},
#endif
#if CONFIG_KFSW_HK
	{
		.id = KFSW_COMMAND_ID_HK_DEFINE,
		.name = "hk_define",
		.flags = KFSW_COMMAND_FLAG_MUTATING,
		.help = "Name what a report collects: <report> \"[class=N] [node:]table:offset "
			"...\".",
		.arg_count = 2U,
		.arg_types = hk_define_args,
		.handler = command_hk_define,
	},
	{
		.id = KFSW_COMMAND_ID_HK_PERIOD,
		.name = "hk_period",
		.flags = KFSW_COMMAND_FLAG_MUTATING,
		.help = "Collect repeatedly: hk_period <report> <ms>, 0 to stop.",
		.arg_count = 2U,
		.arg_types = hk_period_args,
		.handler = command_hk_period,
	},
	{
		.id = KFSW_COMMAND_ID_HK_CLEAR,
		.name = "hk_clear",
		.flags = KFSW_COMMAND_FLAG_MUTATING,
		.help = "Forget a report: hk_clear <report>.",
		.arg_count = 1U,
		.arg_types = hk_clear_args,
		.handler = command_hk_clear,
	},
#endif
#if CONFIG_KFSW_CSP
	{
		.id = KFSW_COMMAND_ID_CLOCK_SET,
		.name = "clock_set",
		.help = "Set this node's clock: clock_set <pin> <utc seconds> <nanoseconds>.",
		.flags = KFSW_COMMAND_FLAG_MUTATING | KFSW_COMMAND_FLAG_IRREVERSIBLE |
			 KFSW_COMMAND_FLAG_PIN,
		.authority = KFSW_AUTHORITY_IRREVERSIBLE,
		.arg_count = 3U,
		.arg_types = clock_set_args,
		.handler = command_clock_set,
	},
#endif
#if CONFIG_KFSW_CSP && CONFIG_KFSW_PARAM && CONFIG_KFSW_BOOT_STORE && !CONFIG_KFSW_GOLDEN_IMAGE
	{
		.id = KFSW_COMMAND_ID_ROUTES_KEEP,
		.name = "routes_keep",
		.help = "Keep the routes on trial: routes_keep <pin>.",
		.flags = KFSW_COMMAND_FLAG_MUTATING | KFSW_COMMAND_FLAG_IRREVERSIBLE |
			 KFSW_COMMAND_FLAG_PIN,
		.authority = KFSW_AUTHORITY_IRREVERSIBLE,
		.arg_count = 1U,
		.arg_types = routes_keep_args,
		.handler = command_routes_keep,
	},
#endif
#if CONFIG_KFSW_GOLDEN || CONFIG_ARCH_POSIX
	{
		.id = KFSW_COMMAND_ID_GOLDEN_ENTER,
		.name = "golden_enter",
		.help = "Enter recovery in place and restart: golden_enter <pin>.",
		.flags = KFSW_COMMAND_FLAG_MUTATING | KFSW_COMMAND_FLAG_IRREVERSIBLE |
			 KFSW_COMMAND_FLAG_PIN | KFSW_COMMAND_FLAG_NO_WAIT,
		.authority = KFSW_AUTHORITY_ACTIVATION,
		.arg_count = 1U,
		.arg_types = reboot_arg_types,
		.handler = command_golden_enter,
	},
#endif
#if CONFIG_REBOOT
	{
		.id = KFSW_COMMAND_ID_REBOOT,
		.name = "reboot",
		.help = "Reset this node after a short delay: reboot <pin>.",
		.flags = KFSW_COMMAND_FLAG_MUTATING | KFSW_COMMAND_FLAG_IRREVERSIBLE |
			 KFSW_COMMAND_FLAG_PIN | KFSW_COMMAND_FLAG_NO_WAIT,
		.authority = KFSW_AUTHORITY_REBOOT,
		.arg_count = 1U,
		.arg_types = reboot_arg_types,
		.handler = command_reboot,
	},
#endif
};

const struct kfsw_command_definition_set kfsw_app_command_definitions = {
	.commands = app_commands,
	.count = ARRAY_SIZE(app_commands),
};
