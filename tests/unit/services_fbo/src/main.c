#include <errno.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>
#include <kfsw/platform/storage.h>
#include <kfsw/services/command.h>
#include <kfsw/services/fbo.h>
#include <kfsw/services/gndwdt.h>

#define PROCEDURE "/kfsw/ftp/procedures/test"
static atomic_t commands;
static int fail_after = -1;
static bool hide_size;
static int64_t utc_values[8];
static size_t utc_count;
static size_t utc_read;
static int utc_error;
static bool expire_wait;
static atomic_t clock_offset_ms;

uint64_t __real_kfsw_time_monotonic_ms(void);
uint64_t __wrap_kfsw_time_monotonic_ms(void)
{
	return __real_kfsw_time_monotonic_ms() + atomic_get(&clock_offset_ms) +
	       ((expire_wait && utc_read >= 2U) ? 1000U * CONFIG_KFSW_FBO_WAIT_MAX_S : 0U);
}

int __wrap_kfsw_fbo_clock_seconds(int64_t *seconds)
{
	if (utc_error != 0) {
		return utc_error;
	}
	*seconds = utc_values[MIN(utc_read, utc_count - 1U)];
	utc_read++;
	return (*seconds < 0) ? -ENODATA : 0;
}
static K_SEM_DEFINE(entered, 0, 1);
static K_SEM_DEFINE(release_handler, 0, 1);

ssize_t __real_fs_read(struct fs_file_t *file, void *data, size_t size);
int __real_fs_stat(const char *path, struct fs_dirent *entry);

ssize_t __wrap_fs_read(struct fs_file_t *file, void *data, size_t size)
{
	if (fail_after == 0) {
		return -EIO;
	}
	if (fail_after > 0) {
		fail_after--;
	}
	return __real_fs_read(file, data, size);
}

int __wrap_fs_stat(const char *path, struct fs_dirent *entry)
{
	int result = __real_fs_stat(path, entry);

	if (hide_size && (result == 0) && (strcmp(path, PROCEDURE) == 0)) {
		entry->size = 0;
	}
	return result;
}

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

static int gate(const struct kfsw_command_arg *args, size_t count,
		const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	k_sem_give(&entered);
	if (k_sem_take(&release_handler, K_SECONDS(2)) != 0) {
		return -ETIMEDOUT;
	}
	result->status = KFSW_COMMAND_OK;
	return 0;
}

/* Reports success the way reboot does: the effect is scheduled. */
static int accepting(const struct kfsw_command_arg *args, size_t count,
		     const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	(void)handler(args, count, source, result);
	result->status = KFSW_COMMAND_ACCEPTED;
	return 0;
}

static void write_procedure(const char *text, size_t size)
{
	struct fs_file_t file;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, PROCEDURE, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, text, size), size);
	zassert_ok(fs_close(&file));
}

static int completed(void)
{
	struct kfsw_fbo_status status;
	int64_t deadline = k_uptime_get() + 1000;

	do {
		zassert_ok(kfsw_fbo_get_status(&status));
		if (!status.running) {
			return status.last_result;
		}
		k_sleep(K_MSEC(1));
	} while (k_uptime_get() < deadline);
	zassert_unreachable("Procedure did not stop within one second");
	return -ETIMEDOUT;
}

static void run_text(const char *text, int expected)
{
	write_procedure(text, strlen(text));
	zassert_ok(kfsw_fbo_run("test"));
	zassert_equal(completed(), expected);
}

static void *setup(void)
{
	static const struct kfsw_command_definition definitions[] = {
		{.id = 1, .name = "count", .handler = handler},
		{.id = 2, .name = "gate", .handler = gate},
		{.id = 3, .name = "accept", .handler = accepting},
	};
	static const struct kfsw_command_definition_set set = {
		.commands = definitions,
		.count = ARRAY_SIZE(definitions),
	};
	const struct kfsw_command_definition_set *sets[] = {&set, &kfsw_gndwdt_command_definitions,
							    &kfsw_fbo_command_definitions};
	const struct flash_area *area;

	zassert_ok(
		flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_storage_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(fs_mkdir("/kfsw/ftp"));
	zassert_ok(fs_mkdir("/kfsw/ftp/procedures"));
	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
	zassert_ok(kfsw_fbo_init());
	return NULL;
}

static void before(void *fixture)
{
	utc_error = -ENODATA;
	utc_count = 0U;
	utc_read = 0U;
	expire_wait = false;
	ARG_UNUSED(fixture);
	atomic_set(&commands, 0);
	atomic_clear(&clock_offset_ms);
	fail_after = -1;
	hide_size = false;
	k_sem_reset(&entered);
	k_sem_reset(&release_handler);
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)kfsw_gndwdt_stop();
}

ZTEST(services_fbo, test_idle_stop_does_not_cancel_next_run)
{
	zassert_ok(kfsw_fbo_stop());
	run_text("# comment\n\ncount\ncount", 0);
	zassert_equal(atomic_get(&commands), 2);
}

ZTEST(services_fbo, test_stop_wakes_long_wait_even_when_errors_continue)
{
	const char text[] = "on-error continue\ngate\nwait 600\ncount\n";
	int64_t start;

	write_procedure(text, sizeof(text) - 1U);
	zassert_ok(kfsw_fbo_run("test"));
	zassert_ok(k_sem_take(&entered, K_SECONDS(1)));
	zassert_equal(kfsw_fbo_run("test"), -EBUSY);
	k_sem_give(&release_handler);
	k_sleep(K_MSEC(20));
	start = k_uptime_get();
	zassert_ok(kfsw_fbo_stop());
	zassert_equal(completed(), -ECANCELED);
	zassert_true(k_uptime_get() - start < 100);
	zassert_equal(atomic_get(&commands), 0);
	run_text("count\n", 0);
	zassert_equal(atomic_get(&commands), 1);
}

ZTEST(services_fbo, test_read_failure_does_not_execute_partial_line)
{
	fail_after = 5;
	run_text("count\n", -EIO);
	zassert_equal(atomic_get(&commands), 0);
}

ZTEST(services_fbo, test_guard_ranges_and_unsigned_sign)
{
	const char *invalid[] = {"if-event 65536 1 skip\ncount\n", "if-event 1 65536 skip\ncount\n",
				 "if-event -1 1 skip\ncount\n", "wait -0\ncount\n",
				 "wait 4294967296\ncount\n"};

	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		run_text(invalid[i], -EINVAL);
	}
	zassert_equal(atomic_get(&commands), 0);
}

ZTEST(services_fbo, test_byte_limit_counts_comments_and_growth)
{
	char text[CONFIG_KFSW_FBO_BYTES_MAX + 2];

	memset(text, '\n', sizeof(text));
	write_procedure(text, sizeof(text));
	zassert_equal(kfsw_fbo_run("test"), -EFBIG);
	hide_size = true;
	zassert_ok(kfsw_fbo_run("test"));
	zassert_equal(completed(), -EFBIG);
	zassert_equal(atomic_get(&commands), 0);
}

ZTEST(services_fbo, test_continue_preserves_first_failure)
{
	run_text("on-error continue\nmissing\ncount\n", -ENOENT);
	zassert_equal(atomic_get(&commands), 1);
}

/* As in the queue, a command whose effect was scheduled has succeeded. */
ZTEST(services_fbo, test_an_accepted_command_does_not_stop_the_procedure)
{
	run_text("accept\ncount\n", 0);
	zassert_equal(atomic_get(&commands), 2);
}

/* The guard covers the next line, also when that line is too long to run. */
ZTEST(services_fbo, test_a_guard_skips_a_line_that_is_too_long)
{
	struct kfsw_fbo_status start;
	struct kfsw_fbo_status end;
	char text[CONFIG_KFSW_FBO_LINE_MAX + 64];
	size_t used = strlen(strcpy(text, "if-event 9 999 skip\n"));

	memset(&text[used], 'x', CONFIG_KFSW_FBO_LINE_MAX);
	strcpy(&text[used + CONFIG_KFSW_FBO_LINE_MAX], "\ncount\n");
	zassert_ok(kfsw_fbo_get_status(&start));
	run_text(text, 0);
	zassert_ok(kfsw_fbo_get_status(&end));
	zassert_equal(end.lines_skipped - start.lines_skipped, 1);
	zassert_equal(atomic_get(&commands), 1);
}

ZTEST(services_fbo, test_line_limit_is_reported)
{
	run_text("count\ncount\ncount\ncount\ncount\ncount\ncount\ncount\ncount\n", -E2BIG);
	zassert_equal(atomic_get(&commands), CONFIG_KFSW_FBO_LINES_MAX);
}

static void clock_script(const int64_t *values, size_t count)
{
	memcpy(utc_values, values, count * sizeof(*values));
	utc_count = count;
	utc_read = 0U;
	utc_error = 0;
}

ZTEST(services_fbo, test_utc_future_due_and_tolerance)
{
	const int64_t values[] = {100, 101, 102};

	clock_script(values, ARRAY_SIZE(values));
	run_text("wait-until 102 0\ncount\n", 0);
	zassert_equal(atomic_get(&commands), 1);
}

ZTEST(services_fbo, test_utc_forward_step_too_late_stops)
{
	const int64_t values[] = {100, 110};

	clock_script(values, ARRAY_SIZE(values));
	run_text("wait-until 102 1\ncount\n", -ETIME);
	zassert_equal(atomic_get(&commands), 0);
}

ZTEST(services_fbo, test_utc_clock_becomes_unset_while_waiting)
{
	const int64_t values[] = {100, -1};

	clock_script(values, ARRAY_SIZE(values));
	run_text("wait-until 102 0\ncount\n", -ENODATA);
	zassert_equal(atomic_get(&commands), 0);
}

ZTEST(services_fbo, test_utc_already_due_within_tolerance)
{
	const int64_t values[] = {103};

	clock_script(values, ARRAY_SIZE(values));
	run_text("wait-until 102 1\ncount\n", 0);
	zassert_equal(atomic_get(&commands), 1);
}

ZTEST(services_fbo, test_utc_backward_step_keeps_waiting)
{
	const int64_t values[] = {100, 90, 101, 102};

	clock_script(values, ARRAY_SIZE(values));
	run_text("wait-until 102 0\ncount\n", 0);
	zassert_equal(utc_read, 4);
	zassert_equal(atomic_get(&commands), 1);
}

ZTEST(services_fbo, test_utc_backward_step_cannot_exceed_monotonic_budget)
{
	const int64_t values[] = {100, 90};

	clock_script(values, ARRAY_SIZE(values));
	expire_wait = true;
	run_text("wait-until 102 0\ncount\n", -ETIMEDOUT);
	zassert_equal(atomic_get(&commands), 0);
}

ZTEST(services_fbo, test_utc_unset_clock_and_invalid_bounds)
{
	const char *invalid[] = {"wait-until 0 0\n",  "wait-until 2147483648 0\n",
				 "wait-until -1 0\n", "wait-until 102 -1\n",
				 "wait-until 102\n",  "wait-until 102 601\n"};
	const int64_t values[] = {100};

	run_text("wait-until 102 0\ncount\n", -ENODATA);
	clock_script(values, ARRAY_SIZE(values));
	run_text("wait-until 701 0\ncount\n", -ERANGE);
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		run_text(invalid[i], -EINVAL);
	}
	zassert_equal(atomic_get(&commands), 0);
}

ZTEST(services_fbo, test_stop_wakes_utc_wait_with_continue_policy)
{
	const char text[] = "on-error continue\nwait-until 102 0\ncount\n";
	const int64_t values[] = {100};

	clock_script(values, ARRAY_SIZE(values));
	write_procedure(text, strlen(text));
	zassert_ok(kfsw_fbo_run("test"));
	k_sleep(K_MSEC(30));
	zassert_ok(kfsw_fbo_stop());
	zassert_equal(completed(), -ECANCELED);
	zassert_equal(atomic_get(&commands), 0);
}

/* Supply the source that the command server would pass to the registry. */
static int feed(uint16_t node, const char *word, enum kfsw_command_status expected)
{
	const struct kfsw_command_source source = {.node = node, .via_csp = true};
	const struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = word};
	struct kfsw_command_result result;
	int rc = kfsw_command_invoke_id(KFSW_COMMAND_ID_GROUND_WTD, &arg, 1U, &source, &result);

	zassert_equal(result.status, expected);
	if (expected == KFSW_COMMAND_BUSY) {
		zassert_not_null(strstr(result.detail, "test"));
	}
	return rc;
}

static void start_near_expiry(const char *text, struct kfsw_gndwdt_status *initial)
{
	write_procedure(text, strlen(text));
	zassert_ok(kfsw_gndwdt_start());
	zassert_ok(feed(2U, KFSW_GNDWDT_FEED_WORD, KFSW_COMMAND_OK));
	/* Keep the real timeout floor. Only the last two seconds run on kernel ticks. */
	atomic_set(&clock_offset_ms, (CONFIG_KFSW_GNDWDT_TIMEOUT_S - 2) * MSEC_PER_SEC);
	zassert_ok(kfsw_gndwdt_get_status(initial));
	zassert_equal(initial->remaining_s, 2U);
	zassert_ok(kfsw_fbo_run("test"));
}

/* FBO publishes a line number on completion, before it takes the next wait. */
static void wait_after_line(uint16_t line)
{
	struct kfsw_fbo_status status;

	zassert_true(WAIT_FOR(kfsw_fbo_get_status(&status) == 0 && status.line >= line,
			      2 * USEC_PER_SEC, k_sleep(K_MSEC(5))));
	zassert_equal(status.line, line);
	zassert_true(status.running);
}

ZTEST(services_fbo, test_exclusive_waits_refuse_ground_contact_until_expiry)
{
	struct kfsw_gndwdt_status initial;
	struct kfsw_gndwdt_status watchdog;
	struct kfsw_command_result result;
	struct kfsw_command_claim_state claim;
	struct kfsw_fbo_status start;
	struct kfsw_fbo_status end;

	zassert_ok(kfsw_fbo_get_status(&start));
	start_near_expiry("concurrency exclusive\nwait 1\nwait 1\nwait 600\ncount\n", &initial);
	wait_after_line(1U);
	zassert_equal(feed(16U, KFSW_GNDWDT_FEED_WORD, KFSW_COMMAND_BUSY), -EBUSY);
	wait_after_line(2U);
	zassert_ok(kfsw_gndwdt_evaluate());
	zassert_equal(feed(16U, KFSW_GNDWDT_FEED_WORD, KFSW_COMMAND_BUSY), -EBUSY);
	zassert_equal(kfsw_command_invoke("count", NULL, 0U, &result), -EBUSY);
	zassert_equal(result.status, KFSW_COMMAND_BUSY);
	wait_after_line(3U);
	zassert_equal(kfsw_gndwdt_evaluate(), -ETIMEDOUT);
	zassert_ok(kfsw_gndwdt_get_status(&watchdog));
	zassert_equal(watchdog.expiries, initial.expiries + 1U);
	zassert_equal(watchdog.contacts, initial.contacts);
	zassert_equal(watchdog.last_node, 2U);
	zassert_ok(kfsw_fbo_stop());
	zassert_equal(completed(), -ECANCELED);
	zassert_ok(kfsw_fbo_get_status(&end));
	zassert_equal(end.refused_direct - start.refused_direct, 3U);
	zassert_equal(atomic_get(&commands), 0);
	zassert_ok(kfsw_command_claim_get(&claim));
	zassert_false(claim.held);
	zassert_equal(feed(16U, KFSW_GNDWDT_FEED_WORD, KFSW_COMMAND_UNAVAILABLE), -EAGAIN);
}

static int stop_with(const char *pin, struct kfsw_command_result *result)
{
	const struct kfsw_command_source source = {.node = 16U, .via_csp = true};
	const struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = pin};

	return kfsw_command_invoke_id(KFSW_COMMAND_ID_FBO_STOP, &arg, 1U, &source, result);
}

ZTEST(services_fbo, test_a_remote_stop_ends_an_exclusive_wait)
{
	const char *text = "on-error continue\nconcurrency exclusive\nwait 600\ncount\n";
	struct kfsw_command_result result;
	struct kfsw_fbo_status status;

	write_procedure(text, strlen(text));
	zassert_ok(kfsw_fbo_run("test"));
	wait_after_line(2U);
	zassert_equal(kfsw_command_invoke("count", NULL, 0U, &result), -EBUSY);
	zassert_equal(stop_with("4321", &result), -EACCES);
	zassert_equal(stop_with("", &result), -EACCES);
	zassert_equal(result.status, KFSW_COMMAND_DENIED);
	k_sleep(K_MSEC(20));
	zassert_ok(kfsw_fbo_get_status(&status));
	zassert_true(status.running, "a wrong pin stopped the procedure");

	zassert_ok(stop_with("1234", &result), "%s", result.detail);
	zassert_equal(strcmp(result.detail, "stopping=test"), 0, "%s", result.detail);
	zassert_equal(completed(), -ECANCELED);
	zassert_equal(atomic_get(&commands), 0);
	zassert_ok(kfsw_command_invoke("count", NULL, 0U, &result));

	zassert_ok(stop_with("1234", &result));
	zassert_equal(strcmp(result.detail, "running=no"), 0, "%s", result.detail);
}

ZTEST(services_fbo, test_shared_waits_admit_only_valid_ground_contact)
{
	struct kfsw_gndwdt_status initial;
	struct kfsw_gndwdt_status watchdog;
	struct kfsw_command_claim_state claim;

	start_near_expiry("concurrency shared\nwait 1\nwait 1\ncount\n", &initial);
	wait_after_line(1U);
	zassert_equal(feed(16U, "invalid", KFSW_COMMAND_DENIED), -EACCES);
	wait_after_line(2U);
	zassert_ok(kfsw_gndwdt_get_status(&watchdog));
	zassert_equal(watchdog.contacts, initial.contacts);
	zassert_equal(watchdog.remaining_s, 1U);
	zassert_ok(feed(16U, KFSW_GNDWDT_FEED_WORD, KFSW_COMMAND_OK));
	k_sleep(K_SECONDS(1));
	zassert_ok(completed());
	zassert_ok(kfsw_gndwdt_evaluate());
	zassert_ok(kfsw_gndwdt_get_status(&watchdog));
	zassert_equal(watchdog.contacts, initial.contacts + 1U);
	zassert_equal(watchdog.last_node, 16U);
	zassert_equal(watchdog.expiries, initial.expiries);
	zassert_equal(atomic_get(&commands), 1);
	zassert_ok(kfsw_command_claim_get(&claim));
	zassert_false(claim.held);
	zassert_equal(claim.intrusions, 2U);
}

ZTEST(services_fbo, test_cancel_reopens_ground_contact_but_procedure_cannot_feed_itself)
{
	struct kfsw_gndwdt_status initial;
	struct kfsw_gndwdt_status watchdog;

	start_near_expiry("concurrency exclusive\nwait 600\n", &initial);
	wait_after_line(1U);
	zassert_equal(feed(16U, KFSW_GNDWDT_FEED_WORD, KFSW_COMMAND_BUSY), -EBUSY);
	zassert_ok(kfsw_fbo_stop());
	zassert_equal(completed(), -ECANCELED);
	zassert_ok(feed(16U, KFSW_GNDWDT_FEED_WORD, KFSW_COMMAND_OK));
	run_text("concurrency exclusive\nground_wtd " KFSW_GNDWDT_FEED_WORD "\n", -EACCES);
	zassert_ok(kfsw_gndwdt_get_status(&watchdog));
	zassert_equal(watchdog.contacts, initial.contacts + 1U);
	zassert_equal(watchdog.last_node, 16U);
}

ZTEST_SUITE(services_fbo, NULL, setup, before, after, NULL);
