#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>

#include <bootutil/fault_injection_hardening.h>
#include <bootutil/image.h>
#include <bootutil/sign_key.h>

#include "fixtures.h"

static const unsigned int public_key_len = sizeof(trusted_public_key);
const struct bootutil_key bootutil_keys[] = {
	{.key = trusted_public_key, .len = &public_key_len},
};
const int bootutil_key_cnt = ARRAY_SIZE(bootutil_keys);

static void validate(const uint8_t *image, size_t size, bool accepted)
{
	const struct flash_area *area;
	struct image_header header;
	uint8_t scratch[256];
	uint8_t stored[2048];
	FIH_DECLARE(result, FIH_FAILURE);

	zassert_ok(flash_area_open(PARTITION_ID(slot0_partition), &area));
	zassert_true(size <= sizeof(stored));
	zassert_ok(flash_area_erase(area, 0, area->fa_size));
	memset(stored, 0xff, sizeof(stored));
	memcpy(stored, image, size);
	zassert_ok(flash_area_write(area, 0, stored, sizeof(stored)));
	zassert_ok(flash_area_read(area, 0, stored, sizeof(stored)));
	zassert_mem_equal(stored, image, size);
	zassert_ok(flash_area_read(area, 0, &header, sizeof(header)));
	zassert_equal(header.ih_magic, IMAGE_MAGIC);
	zassert_equal(header.ih_img_size, 1024);
	FIH_CALL(bootutil_img_validate, result, NULL, &header, area, scratch, sizeof(scratch), NULL,
		 0, NULL);
	flash_area_close(area);
	zassert_equal(FIH_EQ(result, FIH_SUCCESS), accepted);
}

ZTEST(mcuboot_auth, test_project_signature_is_accepted)
{
	validate(valid_image, sizeof(valid_image), true);
}

ZTEST(mcuboot_auth, test_other_key_signature_is_rejected)
{
	validate(wrong_key_image, sizeof(wrong_key_image), false);
}

ZTEST(mcuboot_auth, test_unsigned_image_is_rejected)
{
	validate(unsigned_image, sizeof(unsigned_image), false);
}

ZTEST(mcuboot_auth, test_payload_byte_flip_is_rejected)
{
	zassert_equal(sizeof(altered_image), sizeof(valid_image));
	for (size_t i = 0; i < sizeof(valid_image); ++i) {
		zassert_equal(altered_image[i], valid_image[i] ^ (i == 512 + 17 ? 1 : 0));
	}
	validate(altered_image, sizeof(altered_image), false);
}

ZTEST(mcuboot_auth, test_replaced_keyhash_signature_is_rejected)
{
	validate(replaced_keyhash_image, sizeof(replaced_keyhash_image), false);
}

ZTEST(mcuboot_auth, test_recomputed_digest_signature_is_rejected)
{
	validate(recomputed_digest_image, sizeof(recomputed_digest_image), false);
}

static void *announce(void)
{
	TC_PRINT("trust anchor: %s\n", KFSW_AUTH_TRUST_ANCHOR);
	return NULL;
}

ZTEST_SUITE(mcuboot_auth, NULL, announce, NULL, NULL, NULL);
