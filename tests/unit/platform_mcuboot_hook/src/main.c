#include <errno.h>
#if CONFIG_BOOT_FIRMWARE_LOADER
#include <setjmp.h>
#include <zephyr/retention/bootmode.h>
#include <zephyr/sys/reboot.h>
#endif
#include <string.h>
#include <zephyr/ztest.h>
#include <zephyr/storage/flash_map.h>
#include <bootutil/boot_hooks.h>
#include <bootutil/bootutil_log.h>
#include <bootutil_priv.h>
#include <bootutil_loader.h>
#include <kfsw/platform/boot_store.h>

BOOT_LOG_MODULE_REGISTER(mcuboot);

#define GOLDEN DT_CHOSEN(kfsw_golden_partition)
#define FLASH_BASE 0x08000000U

static bool primary_valid;
static struct boot_swap_state swap_state;
static bool signature_valid;
static bool boot_done;
static bool geometry_ready;
static int open_error;
static int read_error;
static int entry_error;
static unsigned int opens;
static unsigned int budget_writes;
static unsigned int entry_writes;
static unsigned int validations;
static uint8_t left;
static struct kfsw_boot_entry entry;
static struct image_header primary_header;

#if CONFIG_BOOT_FIRMWARE_LOADER
static int boot_mode;
static int mode_error;
static unsigned int requests;
static bool button;
static jmp_buf reboot_return;

int bootmode_check(uint8_t mode)
{
	zassert_equal(mode, BOOT_MODE_TYPE_BOOTLOADER);
	return boot_mode;
}

int bootmode_set(uint8_t mode)
{
	zassert_equal(mode, BOOT_MODE_TYPE_BOOTLOADER);
	requests++;
	if (mode_error == 0) {
		boot_mode = 1;
	}
	return mode_error;
}

void sys_reboot(int type)
{
	zassert_equal(type, SYS_REBOOT_COLD);
	longjmp(reboot_return, 1);
}
#endif

fih_ret boot_go(struct boot_rsp *rsp)
{
	boot_done = true;
	rsp->br_hdr = &primary_header;
	rsp->br_image_off = DT_REG_ADDR(DT_NODELABEL(slot0_partition));
#if CONFIG_BOOT_FIRMWARE_LOADER
	bool recovery = button || boot_mode == 1 || !primary_valid;

	boot_mode = 0;
	if (recovery && signature_valid) {
		rsp->br_image_off = DT_REG_ADDR(GOLDEN);
		FIH_RET(FIH_SUCCESS);
	}
#endif
	FIH_RET(primary_valid ? FIH_SUCCESS : FIH_FAILURE);
}

int __wrap_boot_read_swap_state_by_id(int id, struct boot_swap_state *swap)
{
	ARG_UNUSED(id);
	zassert_true(boot_done);
	*swap = swap_state;
	return 0;
}

void boot_state_init(struct boot_loader_state *state)
{
	memset(state, 0, sizeof(*state));
}
void boot_state_clear(struct boot_loader_state *state)
{
	memset(state, 0, sizeof(*state));
}
int boot_open_all_flash_areas(struct boot_loader_state *state)
{
	zassert_not_null(state);
	return 0;
}
int boot_read_sectors(struct boot_loader_state *state, struct boot_sector_buffer *sectors)
{
	zassert_not_null(state);
	zassert_is_null(sectors);
	geometry_ready = true;
	return 0;
}
void boot_close_all_flash_areas(struct boot_loader_state *state)
{
	ARG_UNUSED(state);
}
void mcuboot_watchdog_feed(void)
{
}
int flash_device_base(uint8_t id, uintptr_t *base)
{
	ARG_UNUSED(id);
	*base = FLASH_BASE;
	return 0;
}
uint8_t flash_area_get_device_id(const struct flash_area *area)
{
	ARG_UNUSED(area);
	return 0U;
}

fih_ret bootutil_img_validate(struct boot_loader_state *state, struct image_header *header,
			      const struct flash_area *area, uint8_t *buffer, uint32_t size,
			      uint8_t *seed, int seed_length, uint8_t *hash)
{
	ARG_UNUSED(header);
	ARG_UNUSED(area);
	ARG_UNUSED(buffer);
	ARG_UNUSED(size);
	ARG_UNUSED(seed);
	ARG_UNUSED(seed_length);
	ARG_UNUSED(hash);
	zassert_not_null(state);
	zassert_true(boot_done && geometry_ready);
	validations++;
	FIH_RET(signature_valid ? FIH_SUCCESS : FIH_FAILURE);
}

int kfsw_boot_store_open(void)
{
	zassert_true(boot_done);
	opens++;
	return open_error;
}
int kfsw_boot_store_read(uint8_t *remaining, uint8_t *maximum)
{
	if (read_error != 0) {
		return read_error;
	}
	*remaining = left;
	*maximum = 3U;
	return 0;
}
int kfsw_boot_store_read_entry(struct kfsw_boot_entry *value)
{
	if (entry_error != 0) {
		return entry_error;
	}
	*value = entry;
	return 0;
}
int kfsw_boot_store_write(uint8_t remaining, uint8_t maximum)
{
	zassert_equal(maximum, 3U);
	budget_writes++;
	left = remaining;
	return 0;
}
int kfsw_boot_store_write_entry(const struct kfsw_boot_entry *value)
{
	entry_writes++;
	entry = *value;
	return 0;
}

static void golden_bytes(const struct image_header *header, uint32_t vector,
			 const struct image_tlv_info *info)
{
	const struct flash_area *area;
	uint8_t data[64] = {0};

	memcpy(data, header, sizeof(*header));
	memcpy(&data[36], &vector, sizeof(vector));
	memcpy(&data[40], info, sizeof(*info));
	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(GOLDEN), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	zassert_ok(flash_area_write(area, 0U, data, sizeof(data)));
	flash_area_close(area);
}

static void golden_image(uint32_t body, uint32_t vector, uint16_t tlv_size)
{
	const struct image_header header = {
		.ih_magic = IMAGE_MAGIC, .ih_hdr_size = 32U, .ih_img_size = body};
	const struct image_tlv_info info = {.it_magic = IMAGE_TLV_INFO_MAGIC,
					    .it_tlv_tot = tlv_size};

	golden_bytes(&header, vector, &info);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	primary_valid = signature_valid = true;
	boot_done = geometry_ready = false;
	swap_state = (struct boot_swap_state){.magic = BOOT_MAGIC_UNSET, .image_ok = BOOT_FLAG_SET};
	open_error = read_error = entry_error = 0;
	opens = budget_writes = entry_writes = validations = 0U;
	left = 3U;
	entry = (struct kfsw_boot_entry){.last_image = KFSW_BOOT_PRIMARY};
	golden_image(8U, FLASH_BASE + DT_REG_ADDR(GOLDEN) + 33U, sizeof(struct image_tlv_info));
}

static struct boot_rsp run(void)
{
	struct boot_rsp rsp;
	zassert_equal(boot_go_hook(&rsp), FIH_SUCCESS);
	return rsp;
}

#if !CONFIG_BOOT_FIRMWARE_LOADER
ZTEST(mcuboot_hook, test_primary_trial_and_last_attempt)
{
	left = 1U;
	struct boot_rsp rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	zassert_equal(left, 0U);
	zassert_equal(budget_writes, 1U);
	swap_state =
		(struct boot_swap_state){.magic = BOOT_MAGIC_GOOD, .image_ok = BOOT_FLAG_UNSET};
	rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	zassert_equal(validations, 0U);
}

/* Only an unconfirmed swap is a trial; anything else must respect the budget. */
ZTEST(mcuboot_hook, test_a_spent_budget_is_only_ignored_by_an_unconfirmed_trial)
{
	const struct boot_swap_state settled[] = {
		{.magic = BOOT_MAGIC_GOOD, .image_ok = BOOT_FLAG_SET},
		{.magic = BOOT_MAGIC_UNSET, .image_ok = BOOT_FLAG_UNSET},
		{.magic = BOOT_MAGIC_BAD, .image_ok = BOOT_FLAG_UNSET},
	};

	for (size_t i = 0; i < ARRAY_SIZE(settled); i++) {
		left = 0U;
		swap_state = settled[i];
		struct boot_rsp rsp = run();
		zassert_equal(rsp.br_image_off, DT_REG_ADDR(GOLDEN), "state %zu", i);
	}
}

ZTEST(mcuboot_hook, test_golden_latch_and_invalid_primary)
{
	left = 0U;
	struct boot_rsp rsp = run();
	zassert_equal(rsp.br_image_off, DT_REG_ADDR(GOLDEN));
	zassert_equal(entry.reason, KFSW_BOOT_REASON_BUDGET);
	zassert_equal(entry.entries, 1U);
	(void)run();
	zassert_equal(entry.entries, 1U);
	zassert_equal(budget_writes, 0U);
	primary_valid = false;
	left = 3U;
	(void)run();
	zassert_equal(entry.reason, KFSW_BOOT_REASON_PRIMARY_INVALID);
	zassert_equal(left, 3U);
}

ZTEST(mcuboot_hook, test_store_fault_never_selects_golden_or_writes)
{
	left = 0U;
	const int errors[] = {-EIO, -ENOENT, -EBADMSG};
	for (size_t i = 0; i < ARRAY_SIZE(errors); i++) {
		open_error = errors[i];
		struct boot_rsp rsp = run();
		zassert_equal(rsp.br_hdr, &primary_header);
	}
	open_error = 0;
	read_error = -EIO;
	(void)run();
	read_error = 0;
	entry_error = -EIO;
	(void)run();
	zassert_equal(budget_writes, 0U);
	zassert_equal(entry_writes, 0U);
	zassert_equal(validations, 0U);
}

ZTEST(mcuboot_hook, test_empty_or_damaged_budget_uses_compiled_maximum)
{
	const int errors[] = {-ENOENT, -EBADMSG};
	for (size_t i = 0; i < ARRAY_SIZE(errors); i++) {
		left = 0U;
		read_error = errors[i];
		struct boot_rsp rsp = run();
		zassert_equal(rsp.br_hdr, &primary_header);
		zassert_equal(left, CONFIG_KFSW_BOOT_ATTEMPTS_MAX - 1U);
	}
	zassert_equal(validations, 0U);
	zassert_equal(budget_writes, ARRAY_SIZE(errors));
}

ZTEST(mcuboot_hook, test_bad_signature_and_both_invalid_skip_mount)
{
	left = 0U;
	signature_valid = false;
	struct boot_rsp rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	primary_valid = false;
	opens = budget_writes = entry_writes = 0U;
	zassert_equal(boot_go_hook(&rsp), FIH_FAILURE);
	zassert_equal(opens, 0U);
	zassert_equal(budget_writes, 0U);
	zassert_equal(entry_writes, 0U);
}

ZTEST(mcuboot_hook, test_reject_slot0_vector_body_overflow_and_tlv_overflow)
{
	primary_valid = false;
	struct boot_rsp rsp;
	golden_image(8U, FLASH_BASE + DT_REG_ADDR(DT_NODELABEL(slot0_partition)) + 33U, 4U);
	zassert_equal(boot_go_hook(&rsp), FIH_FAILURE);
	golden_image(UINT32_MAX, FLASH_BASE + DT_REG_ADDR(GOLDEN) + 33U, 4U);
	zassert_equal(boot_go_hook(&rsp), FIH_FAILURE);
	golden_image(8U, FLASH_BASE + DT_REG_ADDR(GOLDEN) + 33U, UINT16_MAX);
	zassert_equal(boot_go_hook(&rsp), FIH_FAILURE);
	zassert_equal(validations, 0U);
	zassert_equal(opens, 0U);
}

/* Unsigned fields are bounded before the validator reads by them. */
ZTEST(mcuboot_hook, test_an_unusable_golden_header_never_reaches_the_validator)
{
	const uint32_t good_vector = FLASH_BASE + DT_REG_ADDR(GOLDEN) + 33U;
	const struct image_header good = {
		.ih_magic = IMAGE_MAGIC, .ih_hdr_size = 32U, .ih_img_size = 8U};
	const struct image_tlv_info good_info = {.it_magic = IMAGE_TLV_INFO_MAGIC,
						 .it_tlv_tot = 4U};
	struct image_header bad[8];
	struct image_tlv_info info = good_info;
	struct boot_rsp rsp;

	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		bad[i] = good;
	}
	bad[0].ih_magic ^= 1U;
	bad[1].ih_flags = IMAGE_F_NON_BOOTABLE;
	bad[2].ih_flags = IMAGE_F_ENCRYPTED_AES128;
	bad[3].ih_flags = IMAGE_F_COMPRESSED_LZMA2;
	bad[4].ih_hdr_size = 31U;
	bad[5].ih_hdr_size = UINT16_MAX;
	bad[6].ih_img_size = 4U;
	/* These sizes wrap round to the real records at offset 40. */
	bad[7].ih_img_size = 8U - 16U;
	bad[7].ih_protect_tlv_size = 16U;
	primary_valid = false;
	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		golden_bytes(&bad[i], good_vector, &good_info);
		zassert_equal(boot_go_hook(&rsp), FIH_FAILURE, "header %zu", i);
	}
	info.it_magic = IMAGE_TLV_PROT_INFO_MAGIC;
	golden_bytes(&good, good_vector, &info);
	zassert_equal(boot_go_hook(&rsp), FIH_FAILURE, "record magic");
	info = (struct image_tlv_info){.it_magic = IMAGE_TLV_INFO_MAGIC, .it_tlv_tot = 3U};
	golden_bytes(&good, good_vector, &info);
	zassert_equal(boot_go_hook(&rsp), FIH_FAILURE, "record size");
	/* No Thumb bit, the byte before the body, the first byte after it. */
	const uint32_t vectors[] = {good_vector - 1U, good_vector - 2U, good_vector + 8U};

	for (size_t i = 0; i < ARRAY_SIZE(vectors); i++) {
		golden_image(8U, vectors[i], 4U);
		zassert_equal(boot_go_hook(&rsp), FIH_FAILURE, "vector %zu", i);
	}
	zassert_equal(validations, 0U);
	golden_image(8U, good_vector + 6U, 4U);
	zassert_equal(boot_go_hook(&rsp), FIH_SUCCESS, "the last halfword of the body is usable");
}

/* A reset in the non-atomic Golden write window must retain valid flight. */
ZTEST(mcuboot_hook, test_interrupted_golden_copy_keeps_confirmed_flight)
{
	const struct flash_area *area;
	left = 0U; /* Force the hook to inspect Golden. */
	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(GOLDEN), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	uint8_t body[32] = {0};
	/* Writer copies body first, leaving header erased until completion. */
	zassert_ok(flash_area_write(area, 32U, body, sizeof(body)));
	struct boot_rsp rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	zassert_equal(entry.last_image, KFSW_BOOT_PRIMARY);
	zassert_equal(validations, 0U);
	/* Partial header and a damaged signature also keep confirmed flight. */
	uint32_t magic[2] = {IMAGE_MAGIC, 0U};
	zassert_ok(flash_area_write(area, 0U, magic, sizeof(magic)));
	rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	flash_area_close(area);
	golden_image(8U, FLASH_BASE + DT_REG_ADDR(GOLDEN) + 33U, 4U);
	signature_valid = false;
	rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	zassert_equal(entry.entries, 0U);
}

#else
ZTEST(mcuboot_hook, test_loader_budget_request_and_fallback)
{
	requests = 0U;
	mode_error = boot_mode = 0;
	button = false;
	left = 1U;
	struct boot_rsp rsp = run();

	zassert_equal(rsp.br_hdr, &primary_header);
	zassert_equal(left, 0U);
	zassert_equal(requests, 0U);
	if (setjmp(reboot_return) == 0) {
		(void)run();
		zassert_unreachable("exhaustion must request a reboot");
	}
	zassert_equal(requests, 1U);
	zassert_equal(budget_writes, 1U);
	rsp = run();
	zassert_equal(rsp.br_image_off, DT_REG_ADDR(GOLDEN));
	zassert_equal(entry.reason, KFSW_BOOT_REASON_BUDGET);
	zassert_equal(entry.entries, 1U);
	button = true;
	(void)run();
	zassert_equal(left, 0U);
	zassert_equal(entry.entries, 1U);
	button = false;
	signature_valid = false;
	boot_mode = 1;
	rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	zassert_equal(requests, 1U, "consumed request must keep valid A fallback");
	mode_error = -EIO;
	rsp = run();
	zassert_equal(rsp.br_hdr, &primary_header);
	zassert_equal(requests, 2U, "failed request must return without reboot");
	boot_mode = -EIO;
	(void)run();
	zassert_equal(requests, 2U);
	open_error = -EIO;
	unsigned int saved = budget_writes;

	(void)run();
	zassert_equal(budget_writes, saved);
	zassert_equal(requests, 2U);
	open_error = 0;
	primary_valid = false;
	signature_valid = true;
	left = 3U;
	rsp = run();
	zassert_equal(rsp.br_image_off, DT_REG_ADDR(GOLDEN));
	zassert_equal(left, 3U, "Golden must not consume A attempts");
	signature_valid = false;
	saved = opens;
	zassert_equal(boot_go_hook(&rsp), FIH_FAILURE);
	zassert_equal(opens, saved, "both invalid must not mount the store");
}
#endif

ZTEST_SUITE(mcuboot_hook, NULL, NULL, before, NULL, NULL);
