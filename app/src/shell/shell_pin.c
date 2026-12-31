#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#if CONFIG_SHELL_HISTORY
#include <zephyr/shell/shell_history.h>
#include <zephyr/sys/sys_heap.h>
#endif

#include "shell_pin.h"
#include "shell_source.h"

#if CONFIG_SHELL_HISTORY
/* Zephyr stores a line before it runs the command, as a list node, a 16-bit
 * length and the text in one heap block, and has no call to change one.
 */
#define HISTORY_TEXT_OFFSET (sizeof(sys_dnode_t) + sizeof(uint16_t))

void kfsw_shell_forget_pin(const struct shell *sh, const char *pin)
{
	const size_t pin_size = strlen(pin);
	struct shell_history *history = sh->history;
	sys_dnode_t *newest;
	size_t size;
	char *text;

	if ((history == NULL) || (pin_size == 0U)) {
		return;
	}
	newest = sys_dlist_peek_head(&history->list);
	if (newest == NULL) {
		return;
	}
	text = (char *)newest + HISTORY_TEXT_OFFSET;
	size = sys_heap_usable_size(&history->heap->heap, newest) - HISTORY_TEXT_OFFSET;
	for (size_t i = 0U; i + pin_size <= size; i++) {
		if (memcmp(&text[i], pin, pin_size) == 0) {
			memset(&text[i], '*', pin_size);
		}
	}
}
#else
void kfsw_shell_forget_pin(const struct shell *sh, const char *pin)
{
	ARG_UNUSED(sh);
	ARG_UNUSED(pin);
}
#endif

int kfsw_shell_take_pin(const struct shell *sh, enum kfsw_authority_class action, const char *pin)
{
	const struct kfsw_command_source source = kfsw_shell_source(sh);

	kfsw_shell_forget_pin(sh, pin);
	if (kfsw_authority_check_shell(action, 0U, &source) != 0) {
		shell_error(sh, "a pin is only taken at the debug shell");
		return -EACCES;
	}
	if ((strlen(pin) != KFSW_AUTHORITY_PIN_SIZE) ||
	    (strspn(pin, "0123456789") != KFSW_AUTHORITY_PIN_SIZE)) {
		shell_error(sh, "a pin has %u digits", KFSW_AUTHORITY_PIN_SIZE);
		return -EINVAL;
	}
	return 0;
}
