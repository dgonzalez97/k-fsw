#include <errno.h>
#include <string.h>

#include <zephyr/drivers/flash/flash_simulator.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/boot_store.h>

#define PAGE 4096U
#define CELL 8U
#define CELLS (2U * PAGE / CELL)
#define NEVER UINT32_MAX

extern struct nvs_fs *mounted;

/* Flash faults. A step is one byte written or one page erased. */
static uint32_t steps;
static uint32_t refuse_step;
static uint32_t cut_step;
static bool torn;           /* the step of the cut is half done */
static uint32_t dead_cell;  /* refuses every write, also after an erase */
static uint32_t dirty_cell; /* as after a torn write on STM32L4: takes only zero until erased */

static uint8_t *flash;
static uint8_t start[2U * PAGE];
static bool touched[CELLS];

static int write_byte(const struct device *device, off_t offset, uint8_t value)
{
	const uint32_t step = steps++;
	const uint32_t cell = (uint32_t)(offset - mounted->offset) / CELL;

	ARG_UNUSED(device);
	touched[cell] = true;
	if (step == cut_step && torn) {
		flash[offset - mounted->offset] = value | 0xf0U;
		return -EIO;
	}
	if (step >= cut_step || step == refuse_step || cell == dead_cell ||
	    (cell == dirty_cell && value != 0U)) {
		return -EIO;
	}
	return value;
}

static int erase_page(const struct device *device, off_t offset)
{
	const uint32_t step = steps++;
	const uint32_t page = (uint32_t)(offset - mounted->offset) / PAGE;

	ARG_UNUSED(device);
	if (step == cut_step && torn) {
		memset(&flash[page * PAGE], 0xff, PAGE / 2U);
		return -EIO;
	}
	if (step >= cut_step || step == refuse_step) {
		return -EIO;
	}
	memset(&flash[page * PAGE], 0xff, PAGE);
	if (dirty_cell / (PAGE / CELL) == page) {
		dirty_cell = NEVER;
	}
	return 0;
}

static void clear_faults(void)
{
	steps = 0U;
	refuse_step = cut_step = dead_cell = dirty_cell = NEVER;
	torn = false;
}

static int reboot(void)
{
	mounted->ready = false;
	return kfsw_boot_store_open();
}

static int write_budget(uint8_t left)
{
	return kfsw_boot_store_write(left, 10U);
}

static int write_entry(uint16_t entries)
{
	const struct kfsw_boot_entry entry = {KFSW_BOOT_GOLDEN, KFSW_BOOT_REASON_BUDGET, entries};

	return kfsw_boot_store_write_entry(&entry);
}

static const struct kfsw_boot_routes stored_routes = {.kept = "3 CAN,0/0 KISS", .tried = "0/0 CAN"};

/* The old values are 9 and 100, the new ones 8 and 101. The routes stay. */
static void check(bool budget_new, bool entry_new, const char *when)
{
	struct kfsw_boot_routes routes = {0};
	struct kfsw_boot_entry entry;
	uint8_t left;
	uint8_t maximum;

	zassert_ok(kfsw_boot_store_read_routes(&routes), "%s", when);
	zassert_mem_equal(&routes, &stored_routes, sizeof(routes), "%s", when);
	zassert_ok(kfsw_boot_store_read(&left, &maximum), "%s", when);
	zassert_ok(kfsw_boot_store_read_entry(&entry), "%s", when);
	zassert_true(left == 8U || (left == 9U && !budget_new), "%s: budget %u", when, left);
	zassert_true(entry.entries == 101U || (entry.entries == 100U && !entry_new), "%s: entry %u",
		     when, entry.entries);
}

enum fill {
	ROOMY,
	LAST_SLOT,
	FULL,
	FILLS,
};

static void prepare(uint32_t page, enum fill fill)
{
	static const struct flash_simulator_cb callbacks = {write_byte, erase_page};
	const uint32_t room = fill == LAST_SLOT ? 48U : 24U;

	clear_faults();
	zassert_ok(kfsw_boot_store_open());
	zassert_equal(mounted->sector_size, PAGE);
	flash = (uint8_t *)flash_simulator_get_memory(mounted->flash_device, &(size_t){0}) +
		mounted->offset;
	flash_simulator_set_callbacks(mounted->flash_device, &callbacks);
	memset(flash, 0xff, 2U * PAGE);
	zassert_ok(reboot());
	zassert_ok(kfsw_boot_store_write_routes(&stored_routes));
	/* Routes and this entry fill whole budget records, so 9 fits below. */
	zassert_ok(write_entry(99U));
	zassert_ok(write_entry(100U));
	zassert_ok(write_budget(10U));
	if (page == 1U) {
		zassert_ok(nvs_sector_use_next(mounted));
	}
	for (uint8_t left = 0U; fill != ROOMY && mounted->ate_wra >= mounted->data_wra + room;
	     left ^= 1U) {
		zassert_ok(write_budget(left));
	}
	/* The old budget itself takes 16 bytes when there is room for it. */
	if (mounted->ate_wra >= mounted->data_wra + 16U) {
		zassert_ok(write_budget(9U));
	}
	zassert_equal(mounted->ate_wra >> 16, page);
	memcpy(start, flash, sizeof(start));
}

static void restore(void)
{
	clear_faults();
	memcpy(flash, start, sizeof(start));
	zassert_ok(reboot());
	steps = 0U;
}

/* As the bootloader does: one record, then the other whatever the first returned. */
static void write_both(bool entry_first, int *budget, int *entry)
{
	if (entry_first) {
		*entry = write_entry(101U);
		*budget = write_budget(8U);
	} else {
		*budget = write_budget(8U);
		*entry = write_entry(101U);
	}
}

static void finish(int budget, int entry, const char *when)
{
	zassert_ok(reboot(), "%s", when);
	check(budget == 0, entry == 0, when);
	zassert_ok(write_budget(8U), "%s", when);
	zassert_ok(write_entry(101U), "%s", when);
	zassert_ok(reboot(), "%s", when);
	check(true, true, when);
}

#define FOR_EACH_START(page, fill, first)                                                          \
	for (uint32_t page = 0U; page < 2U; page++)                                                \
		for (int fill = ROOMY; fill < FILLS; fill++)                                       \
			for (int first = 0; first < 2; first++)

/* A refused write or erase that works the next time costs neither record. */
ZTEST(boot_store_sweep, test_one_refusal_at_every_step)
{
	char when[64];
	uint32_t cases = 0U;
	int budget;
	int entry;

	FOR_EACH_START(page, fill, first)
	{
		prepare(page, fill);
		for (uint32_t step = 0U;; step++, cases++) {
			restore();
			refuse_step = step;
			write_both(first, &budget, &entry);
			if (steps <= step) {
				break;
			}
			snprintk(when, sizeof(when), "page %u fill %d first %d step %u", page, fill,
				 first, step);
			zassert_ok(budget, "%s", when);
			zassert_ok(entry, "%s", when);
			check(true, true, when);
			finish(budget, entry, when);
		}
	}
	printk("%u refusals\n", cases);
}

ZTEST(boot_store_sweep, test_a_power_cut_at_every_step)
{
	char when[64];
	uint32_t cases = 0U;
	int budget;
	int entry;

	FOR_EACH_START(page, fill, first)
	{
		prepare(page, fill);
		for (uint32_t step = 0U;; step++, cases++) {
			restore();
			cut_step = step / 2U;
			torn = (step & 1U) != 0U;
			write_both(first, &budget, &entry);
			if (steps <= step / 2U) {
				break;
			}
			clear_faults();
			snprintk(when, sizeof(when), "page %u fill %d first %d cut %u torn %u",
				 page, fill, first, step / 2U, step & 1U);
			finish(budget, entry, when);
		}
	}
	printk("%u cuts\n", cases);
}

/* Cells NVS gives no way around: the last of a page closes it, and the first
 * entry of page 1 marks that page as the one in use.
 */
static bool needed(uint32_t cell)
{
	return cell == PAGE / CELL - 1U || cell == CELLS - 1U || cell == CELLS - 2U;
}

static void bad_cell(bool dirty)
{
	char when[64];
	int budget;
	int entry;

	FOR_EACH_START(page, fill, first)
	{
		prepare(page, fill);
		for (uint32_t cell = 0U; cell < CELLS; cell++) {
			restore();
			dead_cell = dirty ? NEVER : cell;
			dirty_cell = dirty ? cell : NEVER;
			snprintk(when, sizeof(when), "page %u fill %d first %d %s cell %u", page,
				 fill, first, dirty ? "dirty" : "dead", cell);
			write_both(first, &budget, &entry);
			if (dirty || !needed(cell)) {
				zassert_ok(budget, "%s", when);
				zassert_ok(entry, "%s", when);
				finish(budget, entry, when);
			}
			/* Nothing is lost even where the store cannot go on. */
			clear_faults();
			finish(budget, entry, when);
		}
	}
}

ZTEST(boot_store_sweep, test_a_dead_cell_anywhere)
{
	bad_cell(false);
}

ZTEST(boot_store_sweep, test_a_cell_that_takes_only_zero_anywhere)
{
	bad_cell(true);
}

/* The way around a dead cell can be cut short too. */
ZTEST(boot_store_sweep, test_a_power_cut_at_every_step_around_a_dead_cell)
{
	static bool cells[CELLS];
	char when[64];
	uint32_t cases = 0U;
	int budget;
	int entry;

	FOR_EACH_START(page, fill, first)
	{
		if (fill == LAST_SLOT) {
			continue;
		}
		prepare(page, fill);
		restore();
		memset(touched, 0, sizeof(touched));
		write_both(first, &budget, &entry);
		memcpy(cells, touched, sizeof(cells));
		for (uint32_t cell = 0U; cell < CELLS; cell++) {
			if (!cells[cell]) {
				continue;
			}
			for (uint32_t step = 0U;; step++, cases++) {
				restore();
				dead_cell = cell;
				cut_step = step;
				write_both(first, &budget, &entry);
				if (steps <= step) {
					break;
				}
				clear_faults();
				snprintk(when, sizeof(when),
					 "page %u fill %d first %d dead %u cut %u", page, fill,
					 first, cell, step);
				if (!needed(cell)) {
					dead_cell = cell;
				}
				finish(budget, entry, when);
			}
		}
	}
	printk("%u cuts around a dead cell\n", cases);
}

/* A cut while new routes are written leaves the old ones or the new ones. */
ZTEST(boot_store_sweep, test_new_routes_are_whole_after_a_cut)
{
	static const struct kfsw_boot_routes changed = {.kept = "0/0 CAN"};
	struct kfsw_boot_routes routes;

	for (int fill = ROOMY; fill < FILLS; fill++) {
		prepare(0U, fill);
		for (uint32_t step = 0U;; step++) {
			restore();
			cut_step = step;
			const int result = kfsw_boot_store_write_routes(&changed);

			if (steps <= step) {
				zassert_ok(result);
				break;
			}
			clear_faults();
			zassert_ok(reboot());
			zassert_ok(kfsw_boot_store_read_routes(&routes));
			zassert_true(memcmp(&routes, &changed, sizeof(routes)) == 0 ||
					     memcmp(&routes, &stored_routes, sizeof(routes)) == 0,
				     "fill %d cut %u", fill, step);
		}
	}
}

/* Success means the new routes are stored, also when a dead cell in the new page
 * made the store copy the old ones on the way.
 */
ZTEST(boot_store_sweep, test_new_routes_are_stored_around_a_dead_cell)
{
	static const struct kfsw_boot_routes changed = {.kept = "0/0 CAN"};
	struct kfsw_boot_routes routes;

	for (uint32_t page = 0U; page < 2U; page++) {
		for (int fill = ROOMY; fill < FILLS; fill++) {
			prepare(page, fill);
			for (uint32_t cell = 0U; cell < CELLS; cell++) {
				restore();
				dead_cell = cell;
				const int result = kfsw_boot_store_write_routes(&changed);

				zassert_true(result == 0 || needed(cell), "page %u fill %d cell %u",
					     page, fill, cell);
				if (needed(cell)) {
					continue;
				}
				zassert_ok(reboot());
				zassert_ok(kfsw_boot_store_read_routes(&routes));
				zassert_mem_equal(&routes, &changed, sizeof(routes),
						  "page %u fill %d cell %u", page, fill, cell);
			}
		}
	}
}

/* Counting goes on through both pages and back. */
ZTEST(boot_store_sweep, test_a_dead_cell_through_two_collections)
{
	struct kfsw_boot_entry entry;
	uint8_t left;
	uint8_t maximum;

	prepare(0U, FULL);
	for (uint32_t cell = 0U; cell < CELLS; cell++) {
		const uint32_t place = cell % (PAGE / CELL);

		/* Both ends of each page, where collections write, and some between. */
		if (needed(cell) ||
		    (place >= 8U && place < PAGE / CELL - 12U && place % 41U != 0U)) {
			continue;
		}
		restore();
		dead_cell = cell;
		zassert_ok(write_entry(101U));
		for (uint32_t reset = 0U; reset < 400U; reset++) {
			zassert_ok(write_budget(reset % 8U), "cell %u reset %u", cell, reset);
			zassert_ok(reboot(), "cell %u reset %u", cell, reset);
			zassert_ok(kfsw_boot_store_read(&left, &maximum));
			zassert_equal(left, reset % 8U, "cell %u reset %u", cell, reset);
		}
		zassert_ok(kfsw_boot_store_read_entry(&entry));
		zassert_equal(entry.entries, 101U);
	}
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	clear_faults();
	flash_simulator_set_callbacks(mounted->flash_device, NULL);
}

ZTEST_SUITE(boot_store_sweep, NULL, NULL, NULL, after, NULL);
