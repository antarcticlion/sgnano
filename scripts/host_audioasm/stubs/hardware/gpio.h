#ifndef SGNANO_HOST_AUDIOASM_HARDWARE_GPIO_H
#define SGNANO_HOST_AUDIOASM_HARDWARE_GPIO_H
#include <stdint.h>
#include <stdbool.h>
enum { GPIO_OUT = 1, GPIO_IN = 0 };
enum { GPIO_FUNC_SIO = 5, GPIO_FUNC_PIO1 = 7 };
void gpio_init(uint gpio);
void gpio_put(uint gpio, bool value);
void gpio_set_dir(uint gpio, bool out);
void gpio_set_function(uint gpio, int fn);
#endif
