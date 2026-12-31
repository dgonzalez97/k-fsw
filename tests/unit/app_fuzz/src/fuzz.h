#ifndef KFSW_TEST_FUZZ_H
#define KFSW_TEST_FUZZ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FUZZ_GROUND 16U
#define FUZZ_NODE 1U

/* Multiplies the number of inputs. */
extern uint32_t fuzz_scale;

/* A fixed sequence for a given seed, so every failure can be repeated. */
uint32_t fuzz_random(void);
uint32_t fuzz_below(uint32_t limit);
bool fuzz_one_in(uint32_t odds);

/* Change a valid input: fields, single bits, length, copies of its own bytes. */
size_t fuzz_mutate(uint8_t *data, size_t size, size_t capacity);

/* Remember an input, so that a fault can print what led to it. */
void fuzz_note(const char *what, const uint8_t *data, size_t size);
void fuzz_dump(void);

/* One valid request for a service. Returns its size and sets the port. */
size_t fuzz_request(uint8_t *data, size_t capacity, uint8_t *port);
void fuzz_learn(uint8_t port, const uint8_t *data, size_t size);
void fuzz_collect_parameters(void);
uint16_t fuzz_parameter_id(void);

#endif
