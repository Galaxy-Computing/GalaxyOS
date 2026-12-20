// Timer Abstraction (timer.c)
// Copyright (C) 2025-2026 Skye310 (Galaxy Computing)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Lesser General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include <kernel/timer.h>
#include <kernel/sched.h>
#include <errno.h>

static struct timer_driver *active_timer = 0;
static volatile uint32_t timer_ticks_counter = 0;

int timer_register_driver(struct timer_driver *driver, uint32_t hz) {
    if (driver == 0 || driver->init == 0 || hz == 0) return -EINVAL;
    if (active_timer != 0) return -EEXIST;

    active_timer = driver;
    timer_ticks_counter = 0;

    int ret = driver->init(hz);
    if (ret < 0) {
        active_timer = 0;
        return ret;
    }
    return 0;
}

void timer_tick(void) {
    timer_ticks_counter++;
}

uint32_t timer_hz(void) {
    if (active_timer == 0) return 0;
    return active_timer->freq_hz;
}

uint64_t timer_ticks(void) {
    return (uint64_t)timer_ticks_counter;
}

uint64_t timer_ms(void) {
    uint32_t hz = timer_hz();
    if (hz == 0) return 0;
    return ((uint64_t)timer_ticks_counter * 1000) / hz;
}

void timer_sleep_ms(uint32_t ms) {
    uint32_t hz = timer_hz();
    if (hz == 0) return;

    uint64_t end = timer_ticks() + ((uint64_t)ms * hz + 999) / 1000;
    while (timer_ticks() < end) {
        sched_suspend_current_thread(0);
    }
}
