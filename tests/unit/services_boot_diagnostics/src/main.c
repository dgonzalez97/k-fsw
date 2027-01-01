#include <errno.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <kfsw/services/parameter.h>
#include <kfsw/platform/storage.h>
#include <kfsw/services/boot.h>

#define RECORD_PATH KFSW_STORAGE_MOUNT_POINT "/boot-trial.dat"
#define TEMP_PATH KFSW_STORAGE_MOUNT_POINT "/boot-trial.tmp"
#define REJECTED_PATH KFSW_STORAGE_MOUNT_POINT "/boot-trial.bad"

static const uint8_t image_a[KFSW_BOOT_IMAGE_ID_SIZE] = {1U};
static const uint8_t image_b[KFSW_BOOT_IMAGE_ID_SIZE] = {2U};

static void check(uint32_t attempts, uint8_t reason, bool valid, uint8_t quarantined)
{
	struct kfsw_boot_diagnostics value;

	kfsw_boot_get_diagnostics(&value);
	zassert_equal(value.attempts, attempts);
	zassert_equal(value.revert_reason, reason);
	zassert_equal(value.valid, valid);
	zassert_equal(value.quarantined, quarantined);
}

static void check_file(const char *path, const void *expected, size_t size)
{
	struct fs_file_t file;
	uint8_t bytes[80];
	uint8_t extra;

	zassert_true(size <= sizeof(bytes));
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, path, FS_O_READ));
	zassert_equal(fs_read(&file, bytes, size), size);
	zassert_mem_equal(bytes, expected, size);
	zassert_equal(fs_read(&file, &extra, 1U), 0);
	zassert_ok(fs_close(&file));
}

static void write_bad_file(const char *path)
{
	struct fs_file_t file;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, "bad", 3U), 3);
	zassert_ok(fs_close(&file));
}

static void test_record_errors(void)
{
	struct fs_file_t file;
	uint8_t record[80];

	zassert_ok(kfsw_boot_record_image(image_a, false, true));
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, RECORD_PATH, FS_O_READ));
	zassert_equal(fs_read(&file, record, sizeof(record)), sizeof(record));
	zassert_ok(fs_close(&file));
	/* Correct length and magic, but incorrect CRC. */
	record[4] ^= 1U;
	zassert_ok(fs_open(&file, RECORD_PATH, FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, record, sizeof(record)), sizeof(record));
	zassert_ok(fs_close(&file));
	zassert_ok(kfsw_boot_record_image(image_a, false, true));
	check(1U, KFSW_BOOT_REVERT_NONE, true, 2U);
	check_file(REJECTED_PATH, record, sizeof(record));
	record[4] ^= 1U;
	/* Saturate below the reserved invalid value. */
	sys_put_be32(UINT32_MAX - 1U, &record[36]);
	sys_put_be32(crc32_ieee(record, 76U), &record[76]);
	zassert_ok(fs_open(&file, RECORD_PATH, FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, record, sizeof(record)), sizeof(record));
	zassert_ok(fs_close(&file));
	zassert_ok(kfsw_boot_record_image(image_a, false, true));
	check(UINT32_MAX - 1U, KFSW_BOOT_REVERT_NONE, true, 2U);
	/* A nonempty directory blocks the temporary path; preserve the good file. */
	zassert_ok(fs_mkdir(TEMP_PATH));
	write_bad_file(TEMP_PATH "/block");
	zassert_true(kfsw_boot_record_image(image_b, true, false) < 0);
	check(UINT32_MAX, UINT8_MAX, false, 2U);
	zassert_ok(fs_unlink(TEMP_PATH "/block"));
	zassert_ok(fs_unlink(TEMP_PATH));
	zassert_ok(kfsw_boot_record_image(image_a, false, true));
	check(UINT32_MAX - 1U, KFSW_BOOT_REVERT_NONE, true, 2U);
	zassert_ok(kfsw_boot_record_image(image_a, true, false));
	zassert_ok(kfsw_boot_record_image(image_b, false, false));
	check(1U, KFSW_BOOT_REVERT_NONE, true, 2U);
	zassert_ok(kfsw_boot_record_image(image_a, true, false));
	check(0U, KFSW_BOOT_REVERT_REPLACED_UNKNOWN, true, 2U);
	zassert_ok(fs_unlink(RECORD_PATH));
	/* A nonempty directory prevents quarantine; leave the rejected file intact. */
	zassert_ok(fs_unlink(REJECTED_PATH));
	zassert_ok(fs_mkdir(REJECTED_PATH));
	write_bad_file(REJECTED_PATH "/block");
	write_bad_file(RECORD_PATH);
	zassert_equal(kfsw_boot_record_image(image_a, false, true), -EBADMSG);
	check(UINT32_MAX, UINT8_MAX, false, 2U);
	check_file(RECORD_PATH, "bad", 3U);
	check_file(REJECTED_PATH "/block", "bad", 3U);
	zassert_ok(fs_unlink(REJECTED_PATH "/block"));
	zassert_ok(fs_unlink(REJECTED_PATH));
	zassert_ok(fs_unlink(RECORD_PATH));

	/* A record that cannot be read is not a rejected one: nothing is moved. */
	struct fs_dirent entry;

	zassert_ok(fs_mkdir(RECORD_PATH));
	write_bad_file(RECORD_PATH "/block");
	int result = kfsw_boot_record_image(image_a, false, true);

	zassert_true((result < 0) && (result != -EBADMSG), "result %d", result);
	check(UINT32_MAX, UINT8_MAX, false, 2U);
	check_file(RECORD_PATH "/block", "bad", 3U);
	zassert_equal(fs_stat(REJECTED_PATH, &entry), -ENOENT);
	zassert_ok(fs_unlink(RECORD_PATH "/block"));
	zassert_ok(fs_unlink(RECORD_PATH));
}

ZTEST(boot_diagnostics, test_write_restart_recover_verify)
{
	struct fs_dirent entry;
	const struct kfsw_param_definition_set *sets[] = {&kfsw_boot_param_definitions};
	struct kfsw_param_value value = {.type = KFSW_PARAM_U32, .scalar.u32 = 0U};

	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_ok(kfsw_param_get("boot_attempts", &value));
	zassert_equal(value.scalar.u32, UINT32_MAX);
	zassert_equal(kfsw_param_set("boot_attempts", &value), -EACCES);
	zassert_ok(kfsw_param_get("boot_revert_reason", &value));
	zassert_equal(value.scalar.u8, UINT8_MAX);
	zassert_equal(kfsw_param_set("boot_revert_reason", &value), -EACCES);
	zassert_ok(kfsw_param_get("boot_trial_valid", &value));
	zassert_equal(value.scalar.u8, 0U);
	zassert_equal(kfsw_param_set("boot_trial_valid", &value), -EACCES);
	zassert_ok(kfsw_param_get("boot_trial_quarantined", &value));
	zassert_equal(value.scalar.u8, 0U);
	zassert_equal(kfsw_param_set("boot_trial_quarantined", &value), -EACCES);

#if !CONFIRMATION_TEST
	zassert_equal(kfsw_boot_diagnostics_start(), -ENOTSUP);
	zassert_equal(kfsw_boot_confirm_image(), -ENOTSUP);
#endif
	check(UINT32_MAX, UINT8_MAX, false, 0U);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());

	if (fs_stat(RECORD_PATH, &entry) == 0) {
		/* The restart runner invokes a new process against the same flash file. */
		zassert_ok(kfsw_boot_record_image(image_a, false, true));
		check(2U, KFSW_BOOT_REVERT_NONE, true, 0U);
		zassert_ok(kfsw_boot_record_image(image_b, true, false));
		check(0U, KFSW_BOOT_REVERT_UNCONFIRMED_REPLACED, true, 0U);
		zassert_ok(kfsw_storage_unmount());
		zassert_ok(kfsw_storage_mount());
		zassert_ok(kfsw_boot_record_image(image_b, true, false));
		check(0U, KFSW_BOOT_REVERT_UNCONFIRMED_REPLACED, true, 0U);
		zassert_ok(kfsw_boot_record_image(image_b, false, true));
		check(1U, KFSW_BOOT_REVERT_UNCONFIRMED_REPLACED, true, 0U);
		zassert_ok(kfsw_boot_record_image(image_b, true, false));
		check(0U, KFSW_BOOT_REVERT_UNCONFIRMED_REPLACED, true, 0U);
		printk("BOOT TRIAL RECOVER VERIFIED\n");
	} else {
		zassert_equal(kfsw_boot_record_image(NULL, false, true), -EINVAL);
		zassert_ok(kfsw_storage_unmount());
		zassert_equal(kfsw_boot_record_image(image_a, false, true), -ENODEV);
		check(UINT32_MAX, UINT8_MAX, false, 0U);
		zassert_ok(kfsw_storage_mount());
		write_bad_file(RECORD_PATH);
		zassert_ok(kfsw_boot_record_image(image_a, false, true));
		check(1U, KFSW_BOOT_REVERT_NONE, true, 1U);
		check_file(REJECTED_PATH, "bad", 3U);
		zassert_ok(kfsw_param_get("boot_trial_quarantined", &value));
		zassert_equal(value.scalar.u8, 1U);
		test_record_errors();
		zassert_ok(kfsw_boot_record_image(image_a, false, true));
		check(1U, KFSW_BOOT_REVERT_NONE, true, 2U);
		/* An interrupted replacement leaves the previous good snapshot intact. */
		write_bad_file(TEMP_PATH);
		printk("BOOT TRIAL WRITE VERIFIED\n");
	}
	zassert_ok(kfsw_storage_unmount());
}

ZTEST_SUITE(boot_diagnostics, NULL, NULL, NULL, NULL, NULL);

#if CONFIRMATION_TEST
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/storage/flash_map.h>
#include <bootutil/image.h>
#include <kfsw/services/boot_budget.h>

static int confirm_error;
static unsigned int confirmation_writes;

int boot_write_img_confirmed(void)
{
	confirmation_writes++;
	return confirm_error;
}

bool boot_is_img_confirmed(void)
{
	return confirm_error == 0;
}

static int swap_type = BOOT_SWAP_TYPE_NONE;

int mcuboot_swap_type(void)
{
	return swap_type;
}

static uint8_t active_slot = PARTITION_ID(slot0_partition);

uint8_t boot_fetch_active_slot(void)
{
	return active_slot;
}

ZTEST(zz_boot_confirmation, test_golden_never_confirms_primary)
{
	const struct kfsw_param_definition_set *sets[] = {&kfsw_boot_param_definitions};
	struct kfsw_param_value value = {.type = KFSW_PARAM_U8, .size = 1U, .scalar.u8 = 1U};

	bool protected = false;
	for (size_t i = 0; i < kfsw_boot_param_definitions.count; i++) {
		const struct kfsw_param_definition *definition =
			&kfsw_boot_param_definitions.definitions[i];
		if (strcmp(definition->name, "boot_confirmed") == 0) {
			protected = (definition->flags & KFSW_PARAM_FLAG_ACTIVATION) != 0U;
		}
	}
	zassert_true(protected);

#if CONFIG_KFSW_GOLDEN_IMAGE
	zassert_equal(kfsw_boot_confirm_image(), -ENOTSUP);
	zassert_equal(kfsw_boot_diagnostics_start(), -ENOTSUP);
	zassert_equal(confirmation_writes, 0U);
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_equal(kfsw_param_set("boot_confirmed", &value), -ENOTSUP);
	zassert_equal(confirmation_writes, 0U);
#else
	struct kfsw_param_value sample;

	confirm_error = -EIO;
	zassert_equal(kfsw_boot_confirm_image(), -EIO);
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_equal(kfsw_param_set("boot_confirmed", &value), -EIO);
	zassert_ok(kfsw_param_get("boot_confirmed", &sample));
	zassert_equal(sample.scalar.u8, 0U);
	zassert_equal(confirmation_writes, 2U);

	value.scalar.u8 = 0U;
	zassert_ok(kfsw_param_set("boot_confirmed", &value));
	value.scalar.u8 = 2U;
	zassert_equal(kfsw_param_set("boot_confirmed", &value), -EINVAL);
	zassert_equal(confirmation_writes, 2U);

	confirm_error = 0;
	value.scalar.u8 = 1U;
	zassert_ok(kfsw_param_set("boot_confirmed", &value));
	zassert_ok(kfsw_param_get("boot_confirmed", &sample));
	zassert_equal(sample.scalar.u8, 1U);
	zassert_equal(confirmation_writes, 3U);
#endif
}
ZTEST_SUITE(zz_boot_confirmation, NULL, NULL, NULL, NULL, NULL);

/* Failures injected under the record and the running image. */
static int record_open_error;
static int record_read_error;
static unsigned int record_read_fails_at;
static unsigned int record_reads;
static int record_close_error;
static int slot_open_error;
/* Fail this read of slot0, counting from 1; 0 for none. */
static unsigned int slot_read_fails_at;
static unsigned int slot_reads;

int __real_fs_open(struct fs_file_t *file, const char *path, fs_mode_t flags);
int __wrap_fs_open(struct fs_file_t *file, const char *path, fs_mode_t flags)
{
	if ((record_open_error != 0) && (strcmp(path, RECORD_PATH) == 0)) {
		int error = record_open_error;

		record_open_error = 0;
		return error;
	}
	return __real_fs_open(file, path, flags);
}

ssize_t __real_fs_read(struct fs_file_t *file, void *data, size_t size);
ssize_t __wrap_fs_read(struct fs_file_t *file, void *data, size_t size)
{
	if ((record_read_error != 0) && (++record_reads == record_read_fails_at)) {
		int error = record_read_error;

		record_read_error = 0;
		return error;
	}
	return __real_fs_read(file, data, size);
}

int __real_fs_close(struct fs_file_t *file);
int __wrap_fs_close(struct fs_file_t *file)
{
	int result = __real_fs_close(file);

	if (record_close_error != 0) {
		int error = record_close_error;

		record_close_error = 0;
		return error;
	}
	return result;
}

int __real_flash_area_open(uint8_t id, const struct flash_area **area);
int __wrap_flash_area_open(uint8_t id, const struct flash_area **area)
{
	if ((slot_open_error != 0) && (id == PARTITION_ID(slot0_partition))) {
		return slot_open_error;
	}
	return __real_flash_area_open(id, area);
}

int __real_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size);
int __wrap_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size)
{
	if ((area->fa_id == PARTITION_ID(slot0_partition)) &&
	    (++slot_reads == slot_read_fails_at)) {
		return -EIO;
	}
	return __real_flash_area_read(area, offset, data, size);
}

static void records_before(void *fixture)
{
	ARG_UNUSED(fixture);
	record_open_error = 0;
	record_read_error = 0;
	record_read_fails_at = 0U;
	record_reads = 0U;
	record_close_error = 0;
	slot_open_error = 0;
	slot_read_fails_at = 0U;
	slot_reads = 0U;
	active_slot = PARTITION_ID(slot0_partition);
	swap_type = BOOT_SWAP_TYPE_NONE;
	confirm_error = 0;
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	(void)fs_unlink(RECORD_PATH);
}

static void records_after(void *fixture)
{
	ARG_UNUSED(fixture);
	record_open_error = 0;
	record_read_error = 0;
	record_read_fails_at = 0U;
	record_reads = 0U;
	record_close_error = 0;
	(void)fs_unlink(RECORD_PATH);
	(void)kfsw_storage_unmount();
}

static void read_record(uint8_t *record)
{
	struct fs_file_t file;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, RECORD_PATH, FS_O_READ));
	zassert_equal(fs_read(&file, record, 80U), 80);
	zassert_ok(fs_close(&file));
}

static void write_record(const uint8_t *record, size_t size)
{
	struct fs_file_t file;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, RECORD_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, record, size), size);
	zassert_ok(fs_close(&file));
}

static uint8_t quarantined(void)
{
	struct kfsw_boot_diagnostics value;

	kfsw_boot_get_diagnostics(&value);
	return value.quarantined;
}

ZTEST(zz_boot_records, test_each_field_check_quarantines_the_record)
{
	/* Offset and value of one bad field in an otherwise sound record. */
	static const struct {
		size_t offset;
		uint8_t value;
	} bad[] = {{0U, 'X'}, {40U, 2U}, {41U, 3U}, {42U, 2U}};
	uint8_t good[81] = {0};
	uint8_t record[81];

	zassert_ok(kfsw_boot_record_image(image_a, false, false));
	read_record(good);
	/* The four fields, then the reserved attempts value, then one byte too many. */
	for (size_t i = 0; i < ARRAY_SIZE(bad) + 2U; i++) {
		const uint8_t count = quarantined();
		size_t size = 80U;

		memcpy(record, good, sizeof(record));
		if (i < ARRAY_SIZE(bad)) {
			record[bad[i].offset] = bad[i].value;
		} else if (i == ARRAY_SIZE(bad)) {
			sys_put_be32(UINT32_MAX, &record[36]);
		} else {
			size = 81U;
		}
		sys_put_be32(crc32_ieee(record, 76U), &record[76]);
		write_record(record, size);
		zassert_ok(kfsw_boot_record_image(image_a, false, false), "case %zu", i);
		check(1U, KFSW_BOOT_REVERT_NONE, true, count + 1U);
	}
}

enum record_failure {
	RECORD_OPEN,
	RECORD_BODY_READ,
	RECORD_EOF_READ,
	RECORD_CLOSE,
};

static void check_record_preserved(enum record_failure failure)
{
	uint8_t good[80];
	const uint8_t count = quarantined();
	struct fs_dirent entry;

	zassert_ok(kfsw_boot_record_image(image_a, false, false));
	read_record(good);
	(void)fs_unlink(REJECTED_PATH);
	switch (failure) {
	case RECORD_OPEN:
		record_open_error = -ENXIO;
		break;
	case RECORD_BODY_READ:
		record_read_error = -ENXIO;
		record_read_fails_at = 1U;
		break;
	case RECORD_EOF_READ:
		record_read_error = -ENXIO;
		record_read_fails_at = 2U;
		break;
	case RECORD_CLOSE:
		record_close_error = -ENXIO;
		break;
	}
	zassert_equal(kfsw_boot_record_image(image_b, true, false), -ENXIO);
	zassert_equal(record_open_error, 0);
	zassert_equal(record_read_error, 0);
	zassert_equal(record_close_error, 0);
	check(UINT32_MAX, UINT8_MAX, false, count);
	check_file(RECORD_PATH, good, sizeof(good));
	zassert_equal(fs_stat(REJECTED_PATH, &entry), -ENOENT);
}

ZTEST(zz_boot_records, test_an_open_error_keeps_the_record)
{
	check_record_preserved(RECORD_OPEN);
}

ZTEST(zz_boot_records, test_a_body_read_error_keeps_the_record)
{
	check_record_preserved(RECORD_BODY_READ);
}

ZTEST(zz_boot_records, test_an_eof_read_error_keeps_the_record)
{
	check_record_preserved(RECORD_EOF_READ);
}

ZTEST(zz_boot_records, test_a_close_error_keeps_the_record)
{
	check_record_preserved(RECORD_CLOSE);
}

ZTEST(zz_boot_records, test_quarantine_count_saturates)
{
	for (unsigned int i = quarantined(); i < UINT8_MAX + 2U; i++) {
		write_bad_file(RECORD_PATH);
		zassert_ok(kfsw_boot_record_image(image_a, false, false));
	}
	check(1U, KFSW_BOOT_REVERT_NONE, true, UINT8_MAX);
}

#if !CONFIG_KFSW_GOLDEN_IMAGE
#define HEADER_SIZE 32U
#define BODY_SIZE 64U
#define TLV_OFFSET (HEADER_SIZE + BODY_SIZE)

/* A header and TLV area as imgtool lays them out; the body is not read. */
struct slot_layout {
	uint32_t magic;
	uint16_t header_size;
	uint32_t body_size;
	uint16_t protected_size;
	/* Where the TLV area is written. */
	uint32_t tlv_offset;
	uint16_t info_magic;
	uint16_t info_total;
	uint16_t hash_length;
	uint8_t hash_type;
};

/* Info, a 4-byte TLV of another type, a short SHA256 and the real one. */
#define TLV_TOTAL (4U + (4U + 4U) + (4U + 4U) + (4U + KFSW_BOOT_IMAGE_ID_SIZE))

static const struct slot_layout sound = {
	.magic = IMAGE_MAGIC,
	.header_size = HEADER_SIZE,
	.body_size = BODY_SIZE,
	.tlv_offset = TLV_OFFSET,
	.info_magic = IMAGE_TLV_INFO_MAGIC,
	.info_total = TLV_TOTAL,
	.hash_length = KFSW_BOOT_IMAGE_ID_SIZE,
	.hash_type = IMAGE_TLV_SHA256,
};

static size_t put_tlv(uint8_t *out, uint8_t type, uint16_t length, uint8_t fill)
{
	sys_put_le16(type, out);
	sys_put_le16(length, &out[2]);
	/* An over-long length is declared but not filled. */
	if (length > KFSW_BOOT_IMAGE_ID_SIZE) {
		return 4U;
	}
	memset(&out[4], fill, length);
	return 4U + length;
}

static void write_slot(const struct slot_layout *layout)
{
	const struct flash_area *area;
	struct image_header header = {
		.ih_magic = sys_cpu_to_le32(layout->magic),
		.ih_hdr_size = sys_cpu_to_le16(layout->header_size),
		.ih_protect_tlv_size = sys_cpu_to_le16(layout->protected_size),
		.ih_img_size = sys_cpu_to_le32(layout->body_size),
	};
	uint8_t tlv[TLV_TOTAL] = {0};
	size_t offset = 4U;

	sys_put_le16(layout->info_magic, tlv);
	sys_put_le16(layout->info_total, &tlv[2]);
	offset += put_tlv(&tlv[offset], IMAGE_TLV_KEYHASH, 4U, 0x11U);
	offset += put_tlv(&tlv[offset], IMAGE_TLV_SHA256, 4U, 0x22U);
	(void)put_tlv(&tlv[offset], layout->hash_type, layout->hash_length, 0x5aU);

	zassert_ok(flash_area_open(PARTITION_ID(slot0_partition), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	zassert_ok(flash_area_write(area, 0U, &header, sizeof(header)));
	zassert_ok(flash_area_write(area, layout->tlv_offset, tlv, sizeof(tlv)));
	flash_area_close(area);
	slot_reads = 0U;
}

static void check_start_fails(int error)
{
	slot_reads = 0U;
	int result = kfsw_boot_diagnostics_start();

	zassert_equal(result, error, "result %d expected %d after %u reads", result, error,
		      slot_reads);
	check(UINT32_MAX, UINT8_MAX, false, quarantined());
}

ZTEST(zz_boot_records, test_start_records_the_running_image_hash)
{
	uint8_t hash[KFSW_BOOT_IMAGE_ID_SIZE];
	uint8_t record[80];

	memset(hash, 0x5a, sizeof(hash));
	write_slot(&sound);
	confirm_error = -EIO; /* boot_is_img_confirmed() reports unconfirmed. */
	swap_type = BOOT_SWAP_TYPE_REVERT;
	zassert_ok(kfsw_boot_diagnostics_start());
	check(1U, KFSW_BOOT_REVERT_NONE, true, quarantined());
	read_record(record);
	zassert_mem_equal(&record[4], hash, sizeof(hash));
	zassert_equal(record[42], 1U, "revert pending is recorded");

	/* Replaced while the revert was pending. */
	zassert_ok(kfsw_boot_record_image(image_a, true, false));
	check(0U, KFSW_BOOT_REVERT_UNCONFIRMED_REPLACED, true, quarantined());
}

ZTEST(zz_boot_records, test_an_unreadable_running_image_is_refused)
{
	struct slot_layout layout;
	const struct flash_area *area;
	uint32_t slot_size;

	zassert_ok(flash_area_open(PARTITION_ID(slot0_partition), &area));
	slot_size = area->fa_size;
	flash_area_close(area);
	write_slot(&sound);
	zassert_ok(kfsw_boot_record_image(image_a, true, false));

	slot_open_error = -ENODEV;
	check_start_fails(-ENODEV);
	slot_open_error = 0;
	/* Header, TLV info, first TLV header and the hash itself. */
	static const unsigned int reads[] = {1U, 2U, 3U, 6U};

	for (size_t i = 0; i < ARRAY_SIZE(reads); i++) {
		slot_read_fails_at = reads[i];
		check_start_fails(-EIO);
	}
	slot_read_fails_at = 0U;

	layout = sound;
	layout.magic = 0U;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.body_size = slot_size;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.body_size = slot_size - HEADER_SIZE - 8U;
	layout.protected_size = 16U;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.body_size = slot_size - HEADER_SIZE - 2U;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.info_magic = 0U;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.info_total = 3U;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.tlv_offset = slot_size - TLV_TOTAL;
	layout.body_size = layout.tlv_offset - HEADER_SIZE;
	layout.info_total = TLV_TOTAL + 1U;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.hash_length = KFSW_BOOT_IMAGE_ID_SIZE + 1U;
	write_slot(&layout);
	check_start_fails(-EBADMSG);
	layout = sound;
	layout.hash_type = IMAGE_TLV_ECDSA_SIG;
	write_slot(&layout);
	check_start_fails(-ENOENT);
}

/* The header size is 16 bits, so only a slot under 64 KiB can be overrun by it. */
ZTEST(zz_boot_records, test_a_header_larger_than_the_slot_is_refused)
{
	const struct flash_area *area;
	struct image_header header = {.ih_magic = sys_cpu_to_le32(IMAGE_MAGIC)};

	active_slot = PARTITION_ID(test_small_slot);
	zassert_ok(flash_area_open(active_slot, &area));
	header.ih_hdr_size = sys_cpu_to_le16((uint16_t)(area->fa_size + 1U));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	zassert_ok(flash_area_write(area, 0U, &header, sizeof(header)));
	flash_area_close(area);
	check_start_fails(-EBADMSG);
}

ZTEST(zz_boot_records, test_confirmation_stands_when_diagnostics_cannot_be_saved)
{
	const unsigned int writes = confirmation_writes;

	write_slot(&sound);
	zassert_ok(kfsw_storage_unmount());
	zassert_ok(kfsw_boot_confirm_image());
	zassert_equal(confirmation_writes, writes + 1U);
	check(UINT32_MAX, UINT8_MAX, false, quarantined());
	zassert_ok(kfsw_storage_mount());
}
#endif

ZTEST_SUITE(zz_boot_records, NULL, NULL, records_before, records_after, NULL);
#endif
