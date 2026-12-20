// PIT Driver (pit.c)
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

#include <kernel/pit.h>
#include <kernel/timer.h>
#include <kernel/irq.h>
#include <kernel/io.h>
#include <errno.h>

#define PIT_CHANNEL0 0x40
#define PIT_COMMAND  0x43
#define PIT_INPUT_HZ 1193182

static struct timer_driver pit_driver;

static void pit_irq_handler(struct regs *r) {
    (void)r;
    timer_tick();
}

static int pit_driver_init(uint32_t hz) {
    uint32_t divisor = PIT_INPUT_HZ / hz;
    if (divisor == 0) divisor = 1;
    if (divisor > 65536) divisor = 65536;

    pit_driver.freq_hz = PIT_INPUT_HZ / divisor;
    if (pit_driver.freq_hz == 0) pit_driver.freq_hz = hz;

    uint16_t reload = divisor == 65536 ? 0 : (uint16_t)divisor;
    outb(PIT_COMMAND, 0x36);
    outb(PIT_CHANNEL0, (uint8_t)(reload & 0xFF));
    outb(PIT_CHANNEL0, (uint8_t)((reload >> 8) & 0xFF));

    irq_install_handler(0, pit_irq_handler);
    return 0;
}

int pit_init(uint32_t hz) {
    if (hz == 0) return -EINVAL;

    pit_driver.name = "pit";
    pit_driver.freq_hz = hz;
    pit_driver.init = &pit_driver_init;
    return timer_register_driver(&pit_driver, hz);
}
