#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/fs/fs.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/snapshot.h>

#include "snapshot_file.h"

#define TEST_PATH KFSW_STORAGE_MOUNT_POINT "/reader.dat"
#define TEST_TEMP_PATH KFSW_STORAGE_MOUNT_POINT "/reader.tmp"
#define UNSET_SIZE 99U

static const uint8_t content[] = "0123456789";

/* Set to split each read, to fail one read, or to fail the next close. */
static size_t read_part;
static int read_error;
static unsigned int read_fails_at;
static unsigned int reads;
static int close_error;
static unsigned int closes;

ssize_t __real_fs_read(struct fs_file_t *file, void *data, size_t size);
ssize_t __wrap_fs_read(struct fs_file_t *file, void *data, size_t size)
{
	reads++;
	if ((read_error != 0) && (reads == read_fails_at)) {
		return read_error;
	}
	return __real_fs_read(file, data, (read_part == 0U) ? size : MIN(size, read_part));
}

int __real_fs_close(struct fs_file_t *file);
int __wrap_fs_close(struct fs_file_t *file)
{
	int result = __real_fs_close(file);

	closes++;
	return (close_error != 0) ? close_error : result;
}

static void reset_faults(void)
{
	read_part = 0U;
	read_error = 0;
	read_fails_at = 0U;
	reads = 0U;
	close_error = 0;
	closes = 0U;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_snapshot_write(TEST_PATH, TEST_TEMP_PATH, content, sizeof(content)));
	reset_faults();
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	reset_faults();
	(void)fs_unlink(TEST_PATH);
}

static void check_read(size_t capacity)
{
	uint8_t buffer[sizeof(content) + 1U] = {0};
	size_t size = UNSET_SIZE;

	zassert_ok(kfsw_snapshot_read(TEST_PATH, buffer, capacity, &size));
	zassert_equal(size, sizeof(content));
	zassert_mem_equal(buffer, content, sizeof(content));
	zassert_equal(closes, 1U);
}

static void check_error(size_t capacity, int expected)
{
	uint8_t buffer[sizeof(content) + 1U];
	size_t size = UNSET_SIZE;

	zassert_equal(kfsw_snapshot_read(TEST_PATH, buffer, capacity, &size), expected);
	zassert_equal(size, UNSET_SIZE, "a failed read set the size");
	zassert_equal(closes, 1U, "the file was not closed once");
}

ZTEST(snapshot_read, test_a_whole_file_is_read)
{
	check_read(sizeof(content) + 1U);
}

ZTEST(snapshot_read, test_short_reads_are_joined)
{
	read_part = 3U;
	check_read(sizeof(content));
	zassert_true(reads > 2U);
}

ZTEST(snapshot_read, test_a_file_that_is_too_big_is_refused)
{
	check_error(sizeof(content) - 1U, -EFBIG);
}

ZTEST(snapshot_read, test_a_read_error_is_kept_over_a_close_error)
{
	read_part = 3U;
	read_error = -ENXIO;
	read_fails_at = 2U;
	close_error = -EIO;
	check_error(sizeof(content), -ENXIO);
}

ZTEST(snapshot_read, test_an_error_at_the_end_is_reported)
{
	read_error = -ENXIO;
	read_fails_at = 2U;
	check_error(sizeof(content), -ENXIO);
}

ZTEST(snapshot_read, test_a_close_error_is_reported)
{
	close_error = -EIO;
	check_error(sizeof(content), -EIO);
}

ZTEST(snapshot_read, test_a_missing_file_and_a_directory_are_told_apart)
{
	uint8_t buffer[1];
	size_t size;

	zassert_ok(fs_unlink(TEST_PATH));
	zassert_equal(kfsw_snapshot_read(TEST_PATH, buffer, sizeof(buffer), &size), -ENOENT);
	zassert_ok(fs_mkdir(TEST_PATH));
	zassert_equal(kfsw_snapshot_read(TEST_PATH, buffer, sizeof(buffer), &size), -EISDIR);
}

ZTEST_SUITE(snapshot_read, NULL, NULL, before, after, NULL);
