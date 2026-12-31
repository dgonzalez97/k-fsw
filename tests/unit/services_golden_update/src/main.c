#include <errno.h>
#include <psa/crypto.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>
#include <kfsw/services/fwu.h>
#include <kfsw/services/fwu_lite.h>
#include <kfsw/services/event.h>
#include <kfsw/services/event_ids.h>
#include "fixture.h"

#define GOLDEN_ID DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition))
static bool confirmed;
static bool fail_trailer;
static int swap_type;
static unsigned int erases, writes;
static bool fail_erase, fail_write, fail_readback;
#define PIN "1234"
static const struct kfsw_command_source ground = {.node = 17, .via_csp = true, .interface = "KISS"};
static struct kfsw_fwu_handle handle;
static struct kfsw_fwu_status snapshot;

bool __wrap_boot_is_img_confirmed(void)
{
	return confirmed;
}
int __wrap_mcuboot_swap_type(void)
{
	return swap_type;
}

int __real_flash_area_read(const struct flash_area *, off_t, void *, size_t);
int __wrap_flash_area_read(const struct flash_area *area, off_t off, void *data, size_t size)
{
	if (fail_trailer && area->fa_id == DT_FIXED_PARTITION_ID(DT_NODELABEL(slot1_partition)) &&
	    off >= area->fa_size - 4096U) {
		return -EIO;
	}
	return __real_flash_area_read(area, off, data, size);
}

int __real_flash_area_flatten(const struct flash_area *, off_t, size_t);
int __wrap_flash_area_flatten(const struct flash_area *area, off_t off, size_t size)
{
	if (area->fa_id == GOLDEN_ID) {
		erases++;
		if (fail_erase) {
			return -EIO;
		}
	}
	return __real_flash_area_flatten(area, off, size);
}
int __real_flash_area_write(const struct flash_area *, off_t, const void *, size_t);
int __wrap_flash_area_write(const struct flash_area *area, off_t off, const void *data, size_t size)
{
	if (area->fa_id == GOLDEN_ID) {
		writes++;
		if (fail_write && writes == 2U) {
			return -EIO;
		}
		/* First body writes must leave the entire header erased. */
		if (off != 0) {
			uint32_t magic;
			zassert_ok(flash_area_read(area, 0, &magic, sizeof(magic)));
			zassert_equal(magic, UINT32_MAX);
		}
		if (fail_readback && off == 0) {
			uint8_t bad[32] = {0};
			return __real_flash_area_write(area, off, bad, sizeof(bad));
		}
	}
	return __real_flash_area_write(area, off, data, size);
}

static void before(void *unused)
{
	ARG_UNUSED(unused);
	fail_trailer = fail_erase = fail_write = fail_readback = false;
	confirmed = true;
	swap_type = BOOT_SWAP_TYPE_NONE;
	(void)kfsw_fwu_session_abort(&handle, &snapshot);
	const struct flash_area *area;
	zassert_ok(flash_area_open(GOLDEN_ID, &area));
	zassert_ok(__real_flash_area_flatten(area, 0, area->fa_size));
	uint8_t sentinel[32];
	memset(sentinel, 0xa5, sizeof(sentinel));
	zassert_ok(__real_flash_area_write(area, 0, sentinel, sizeof(sentinel)));
	flash_area_close(area);
	erases = writes = 0;
	kfsw_event_clear();
}

static void stage(const uint8_t *data, size_t size, bool verify)
{
	const struct kfsw_fwu_owner owner = {.kind = KFSW_FWU_OWNER_LITE, .peer = 17};
	static uint32_t transfer_id;
	struct kfsw_fwu_image image = {.size = size,
				       .crc32 = crc32_ieee(data, size),
				       .digest_present = true,
				       .block_size = CONFIG_KFSW_FWU_LITE_BLOCK_SIZE};
	size_t digest_size;
	zassert_equal(psa_hash_compute(PSA_ALG_SHA_256, data, size, image.sha256,
				       sizeof(image.sha256), &digest_size),
		      PSA_SUCCESS);
	zassert_equal(digest_size, sizeof(image.sha256));
	zassert_ok(kfsw_fwu_session_begin(&owner, &image, ++transfer_id, &handle, &snapshot));
	for (size_t pos = 0; pos < size;) {
		size_t count = MIN(CONFIG_KFSW_FWU_LITE_BLOCK_SIZE, size - pos);
		zassert_ok(kfsw_fwu_session_write(&handle, pos, data + pos, count, &snapshot));
		pos += count;
	}
	if (verify) {
		zassert_ok(kfsw_fwu_session_verify(&handle, &snapshot));
	}
}

static void unchanged(void)
{
	const struct flash_area *area;
	uint8_t bytes[32];
	zassert_equal(erases, 0);
	zassert_equal(writes, 0);
	zassert_ok(flash_area_open(GOLDEN_ID, &area));
	zassert_ok(flash_area_read(area, 0, bytes, sizeof(bytes)));
	for (size_t i = 0; i < sizeof(bytes); i++) {
		zassert_equal(bytes[i], 0xa5);
	}
	flash_area_close(area);
}

ZTEST(golden_update, test_confirmed_flight_and_no_pending_swap)
{
	stage(valid, sizeof(valid), true);
	confirmed = false;
	zassert_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot), -EBUSY);
	confirmed = true;
	int swaps[] = {BOOT_SWAP_TYPE_REVERT, BOOT_SWAP_TYPE_TEST, BOOT_SWAP_TYPE_PERM,
		       BOOT_SWAP_TYPE_FAIL};
	for (size_t i = 0; i < ARRAY_SIZE(swaps); i++) {
		swap_type = swaps[i];
		zassert_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot),
			      -EBUSY);
	}
	unchanged();
}

ZTEST(golden_update, test_unreadable_secondary_trailer_preserves_golden)
{
	stage(valid, sizeof(valid), true);
	fail_trailer = true;
	zassert_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot), -EBUSY);
	unchanged();
	fail_trailer = false;
	zassert_ok(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot));
}

ZTEST(golden_update, test_authority_owner_and_stale_handle)
{
	stage(valid, sizeof(valid), true);
	zassert_equal(kfsw_fwu_session_golden(&handle, &ground, "0001", 4U, &snapshot), -EACCES);
	zassert_equal(kfsw_fwu_session_golden(&handle, &ground, NULL, 0U, &snapshot), -EACCES);
	zassert_equal(kfsw_fwu_session_golden(&handle, NULL, PIN, 4U, &snapshot), -EACCES);
	struct kfsw_fwu_handle other = handle;
	other.owner.peer++;
	zassert_equal(kfsw_fwu_session_golden(&other, &ground, PIN, 4U, &snapshot), -EACCES);
	other = handle;
	other.generation++;
	zassert_equal(kfsw_fwu_session_golden(&other, &ground, PIN, 4U, &snapshot), -ESTALE);
	unchanged();
}

ZTEST(golden_update, test_incomplete_or_unverified_stage)
{
	stage(valid, sizeof(valid), false);
	zassert_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot), -EBUSY);
	unchanged();
}

/* A firmware-file reader must not race with replacement or staging lifetime. */
extern int kfsw_fwu_secondary_acquire(void);
extern void kfsw_fwu_secondary_release(void);
ZTEST(golden_update, test_reader_refuses_replacement)
{
	stage(valid, sizeof(valid), true);
	zassert_ok(kfsw_fwu_secondary_acquire());
	zassert_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot), -EBUSY);
	unchanged();
	kfsw_fwu_secondary_release();
}

ZTEST(golden_update, test_lite_endpoint_needs_the_pin_and_returns_completion)
{
	stage(valid, sizeof(valid), true);
	struct kfsw_fwu_lite_message request = {
		.version = KFSW_FWU_LITE_VERSION,
		.direction = KFSW_FWU_LITE_REQUEST,
		.opcode = KFSW_FWU_LITE_OP_GOLDEN,
		.request_id = 1U,
		.transfer_id = handle.transfer_id,
		.generation = handle.generation,
	};
	struct kfsw_fwu_lite_message reply;
	uint8_t receipt[KFSW_FWU_LITE_RECEIPT_SIZE];
	/* Without a PIN, as a v1.2.5 sender asks. */
	zassert_ok(kfsw_fwu_lite_handle_source(&ground, &request, &reply, receipt));
	zassert_equal(reply.status, KFSW_FWU_LITE_STATUS_OWNER);
	unchanged();
	request.data = (const uint8_t *)PIN;
	request.data_size = 4U;
	zassert_ok(kfsw_fwu_lite_handle_source(&ground, &request, &reply, receipt));
	zassert_equal(reply.status, KFSW_FWU_LITE_STATUS_OK);
	zassert_ok(kfsw_fwu_lite_receipt(&reply, &snapshot));
	zassert_equal(snapshot.state, KFSW_FWU_GOLDEN_READY);
	zassert_equal(erases, 1U);
	zassert_ok(kfsw_fwu_lite_handle_source(&ground, &request, &reply, receipt));
	zassert_equal(erases, 1U);
}

/* Refused before any erase, so the reply is definite and a campaign can retry. */
ZTEST(golden_update, test_lite_stale_generation_is_definite_and_never_erases)
{
	stage(valid, sizeof(valid), true);
	struct kfsw_fwu_lite_message request = {
		.version = KFSW_FWU_LITE_VERSION,
		.direction = KFSW_FWU_LITE_REQUEST,
		.opcode = KFSW_FWU_LITE_OP_GOLDEN,
		.request_id = 1U,
		.transfer_id = handle.transfer_id,
		.generation = handle.generation + 1U,
		.data = (const uint8_t *)PIN,
		.data_size = 4U,
	};
	struct kfsw_fwu_lite_message reply;
	uint8_t receipt[KFSW_FWU_LITE_RECEIPT_SIZE];

	zassert_ok(kfsw_fwu_lite_handle_source(&ground, &request, &reply, receipt));
	zassert_equal(reply.status, KFSW_FWU_LITE_STATUS_STALE,
		      "a refusal before erase was reported as outcome-unknown");
	zassert_equal(erases, 0U);
	unchanged();
}

ZTEST(golden_update, test_signed_wrong_link_or_reset_outside_body)
{
	const uint8_t *images[] = {flight_link, tail_vector, arm_vector};
	size_t sizes[] = {sizeof(flight_link), sizeof(tail_vector), sizeof(arm_vector)};
	for (size_t i = 0; i < ARRAY_SIZE(images); i++) {
		stage(images[i], sizes[i], true);
		zassert_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot),
			      -ENOEXEC);
		unchanged();
		zassert_ok(kfsw_fwu_session_abort(&handle, &snapshot));
	}
}

ZTEST(golden_update, test_bad_signature_hash_header_and_tlv_never_erase)
{
	uint8_t image[sizeof(valid)];
	/* Signature mismatch, signed body mismatch, header overflow, TLV overflow. */
	const size_t positions[] = {sizeof(valid) - 1U, 48U, 15U, 291U};
	for (size_t i = 0; i < ARRAY_SIZE(positions); i++) {
		memcpy(image, valid, sizeof(image));
		image[positions[i]] ^= 0x40;
		stage(image, sizeof(image), true);
		zassert_not_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot), 0);
		unchanged();
		zassert_ok(kfsw_fwu_session_abort(&handle, &snapshot));
	}
}

/* Each image is signed for what it holds, so only the named defect refuses it. */
ZTEST(golden_update, test_a_well_signed_but_unacceptable_image_never_erases)
{
	for (size_t i = 0; i < ARRAY_SIZE(refused); i++) {
		stage(refused[i].data, refused[i].size, true);
		int result = kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot);

		zassert_equal(result, refused[i].error, "%s: %d", refused[i].name, result);
		unchanged();
		zassert_ok(kfsw_fwu_session_abort(&handle, &snapshot));
	}
}

ZTEST(golden_update, test_a_protected_security_counter_is_accepted)
{
	stage(protected_counter, sizeof(protected_counter), true);
	zassert_ok(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot));
	zassert_equal(snapshot.state, KFSW_FWU_GOLDEN_READY);
}

ZTEST(golden_update, test_oversize_never_erases)
{
	uint8_t large[4104];
	memset(large, 0, sizeof(large));
	memcpy(large, valid, sizeof(valid));
	stage(large, sizeof(large), true);
	zassert_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot), -EFBIG);
	unchanged();
}

ZTEST(golden_update, test_success_real_signature_copy_and_idempotence)
{
	struct kfsw_golden_update_status before_status, after;
	kfsw_golden_update_get_status(&before_status);
	stage(valid, sizeof(valid), true);
	zassert_ok(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot));
	zassert_equal(snapshot.state, KFSW_FWU_GOLDEN_READY);
	zassert_false(snapshot.swap_scheduled);
	zassert_equal(erases, 1);
	const struct flash_area *area;
	uint8_t bytes[sizeof(valid)];
	zassert_ok(flash_area_open(GOLDEN_ID, &area));
	zassert_ok(flash_area_read(area, 0, bytes, sizeof(bytes)));
	zassert_mem_equal(bytes, valid, sizeof(valid));
	flash_area_close(area);
	zassert_ok(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot));
	zassert_equal(erases, 1);
	zassert_equal(kfsw_fwu_session_activate(&handle, &snapshot), -EINVAL);
	kfsw_golden_update_get_status(&after);
	zassert_equal(after.attempts, before_status.attempts + 1U);
	zassert_equal(after.completed, before_status.completed + 1U);
	zassert_equal(after.state, 2U);
	zassert_equal(after.result, 0);
	struct kfsw_event_record event;
	zassert_ok(kfsw_event_get(0, &event));
	zassert_equal(event.source, KFSW_EVENT_SOURCE_FWU);
	zassert_equal(event.id, KFSW_EVENT_FWU_GOLDEN);
	zassert_equal(event.payload[0], 2U);
	zassert_ok(kfsw_event_get(1, &event));
	zassert_equal(event.payload[0], 1U);
}

ZTEST(golden_update, test_erase_write_and_readback_failures_reported)
{
	for (int i = 0; i < 3; i++) {
		stage(valid, sizeof(valid), true);
		fail_erase = i == 0;
		fail_write = i == 1;
		fail_readback = i == 2;
		zassert_not_equal(kfsw_fwu_session_golden(&handle, &ground, PIN, 4U, &snapshot), 0);
		zassert_equal(snapshot.state, KFSW_FWU_FAILED);
		struct kfsw_golden_update_status status;
		kfsw_golden_update_get_status(&status);
		zassert_equal(status.state, 3);
		zassert_true(status.result < 0);
		if (i < 2) {
			/* Nothing may look like an image until every byte is there. */
			const struct flash_area *area;
			uint32_t magic;

			zassert_ok(flash_area_open(GOLDEN_ID, &area));
			zassert_ok(flash_area_read(area, 0, &magic, sizeof(magic)));
			zassert_not_equal(magic, 0x96f3b83dU);
			flash_area_close(area);
		}
		fail_erase = fail_write = fail_readback = false;
		zassert_ok(kfsw_fwu_session_abort(&handle, &snapshot));
		writes = 0;
	}
}
extern struct k_mutex fwu_lock;
static K_THREAD_STACK_DEFINE(poll_stack, 2048);
static struct k_thread poll_thread;

static void poll_golden(void *status, void *unused1, void *unused2)
{
	ARG_UNUSED(unused1);
	ARG_UNUSED(unused2);
	kfsw_golden_update_get_status(status);
}

/* Parameter samples hold the parameter lock while an erase or a copy runs. */
ZTEST(golden_update, test_polling_the_state_does_not_wait_for_an_operation)
{
	struct kfsw_golden_update_status status;
	int joined;

	zassert_ok(k_mutex_lock(&fwu_lock, K_NO_WAIT));
	k_thread_create(&poll_thread, poll_stack, K_THREAD_STACK_SIZEOF(poll_stack), poll_golden,
			&status, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	joined = k_thread_join(&poll_thread, K_SECONDS(1));
	k_mutex_unlock(&fwu_lock);
	(void)k_thread_join(&poll_thread, K_FOREVER);
	zassert_ok(joined, "the poll waited");
}

ZTEST_SUITE(golden_update, NULL, NULL, before, NULL, NULL);
