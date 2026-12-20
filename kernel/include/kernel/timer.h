#ifndef _KERNEL_TIMER_H
#define _KERNEL_TIMER_H

#include <stdint.h>

struct timer_driver {
    const char *name;
    uint32_t freq_hz;
    int (*init)(uint32_t hz);
};

int timer_register_driver(struct timer_driver *driver, uint32_t hz);
void timer_tick(void);

uint32_t timer_hz(void);
uint64_t timer_ticks(void);
uint64_t timer_ms(void);
void timer_sleep_ms(uint32_t ms);

#endif
