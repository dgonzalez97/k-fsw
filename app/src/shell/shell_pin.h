#ifndef KFSW_APP_SHELL_PIN_H
#define KFSW_APP_SHELL_PIN_H

#include <zephyr/shell/shell.h>

#include <kfsw/services/authority.h>

/** Replace the digits of @p pin with stars in the newest line of the shell history. */
void kfsw_shell_forget_pin(const struct shell *sh, const char *pin);

/**
 * Take a PIN typed for another node: forget it in the history, and check that
 * it has four digits and was typed at the debug shell. Prints why not.
 */
int kfsw_shell_take_pin(const struct shell *sh, enum kfsw_authority_class action, const char *pin);

#endif
