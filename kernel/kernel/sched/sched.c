// Task Scheduler (sched.c)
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

#include <kernel/liballoc.h>
#include <kernel/exception.h>
#include <kernel/sched.h>
#include <kernel/kernel.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>
#include <kernel/idle.h>
#include <kernel/pload.h>
#include <kernel/term.h>
#include <kernel/irq.h>
#include <kernel/interface.h>
#include <kernel/timer.h>
#include <sys/types.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>

#define PAGE_DIRECTORY_ADDR 0xFFFFF000

#define THREAD_STACK_SIZE 4096 * 2

#define REALLOC_INCREMENT 512
#define DEFAULT_PROCESS_LIST_SIZE REALLOC_INCREMENT*2
#define DEFAULT_THREAD_LIST_SIZE REALLOC_INCREMENT*2
#define MAX_PROCESSES REALLOC_INCREMENT*128
#define MAX_THREADS REALLOC_INCREMENT*256

#define SMALL_REALLOC_INCREMENT 64 // used in the tid list for processes
#define DEFAULT_P_TID_LIST_SIZE SMALL_REALLOC_INCREMENT*2

struct process **processes;
int processes_size;
int last_pid;
int processes_count;

struct thread **threads;
int last_tid;
int threads_size;

int *queue;
int queue_start;
int queue_loc;
int queue_end;

int currenttid;
struct process *currentps = NULL;

int idletid;

static uint32_t cpu_window_start;
static uint32_t cpu_system_usage_permille;

static void sched_cpu_account(uint32_t now) {
    if (currenttid < 0 || threads[currenttid] == NULL) return;

    struct thread *t = threads[currenttid];
    uint32_t delta = now - t->run_start_tick;
    if (delta == 0) return;

    t->cpu_ticks_total += delta;
    t->cpu_window_ticks += delta;

    struct process *p = processes[t->pid];
    if (p != NULL) {
        p->cpu_ticks_total += delta;
        p->cpu_window_ticks += delta;
    }
}

static void sched_cpu_roll_window(uint32_t now) {
    uint32_t window = timer_hz();
    uint32_t elapsed = now - cpu_window_start;
    if (window == 0 || elapsed < window) return;

    uint32_t idle_ticks = 0;
    for (int i = 0; i < last_pid; i++) {
        struct process *p = processes[i];
        if (p == NULL) continue;
        p->cpu_usage_permille = (uint32_t)(((uint64_t)p->cpu_window_ticks * 1000) / elapsed);
        p->cpu_window_ticks = 0;
    }
    if (idletid >= 0 && idletid < last_tid && threads[idletid] != NULL) {
        idle_ticks = threads[idletid]->cpu_window_ticks;
    }
    uint32_t idle_permille = (uint32_t)(((uint64_t)idle_ticks * 1000) / elapsed);
    cpu_system_usage_permille = idle_permille >= 1000 ? 0 : 1000 - idle_permille;
    for (int i = 0; i < last_tid; i++) {
        struct thread *t = threads[i];
        if (t == NULL) continue;
        t->cpu_window_ticks = 0;
    }
    cpu_window_start = now;
}

uint32_t sched_get_cpu_usage(int pid) {
    if (pid < 0 || pid >= last_pid || processes[pid] == NULL) return 0;
    return processes[pid]->cpu_usage_permille;
}

uint32_t sched_get_system_cpu_usage(void) {
    return cpu_system_usage_permille;
}

uint32_t get_eflags(void) {
    uint32_t flags;
    asm volatile (
        "pushfl\n\t"
        "popl %0\n\t"
        : "=r" (flags) // Output operand: the 'flags' variable receives the value
        :              // No input operands
        : "memory"     // Clobber list: indicates that memory might be changed
    );
    return flags;
}

int sched_create_thread(int ownerpid, uint8_t noqueue, uint32_t entrypoint) {
    if (kmode) { asm("cli"); }
    
    if (last_tid >= MAX_THREADS) {
        panic("Out of thread ids"); // todo: reuse dead ids
    }
    if (last_tid >= processes_size) {
        threads = (struct thread**)krealloc((void*)threads, sizeof(struct thread*) * (threads_size + REALLOC_INCREMENT));
        threads_size += REALLOC_INCREMENT;
    }

    threads[last_tid] = (struct thread*)kmalloc(sizeof(struct thread));
    threads[last_tid]->pid = ownerpid;
    threads[last_tid]->state = THREAD_STATE_STARTING;
    threads[last_tid]->cr3 = processes[ownerpid]->cr3;
    threads[last_tid]->stackpdi = 767;
    // scheduler reads these for waiting threads
    threads[last_tid]->wait = 0;
    threads[last_tid]->wait_msg = NULL;
    threads[last_tid]->run_start_tick = (uint32_t)timer_ticks();
    threads[last_tid]->cpu_ticks_total = 0;
    threads[last_tid]->cpu_window_ticks = 0;
    
    // create the stack
    threads[last_tid]->esp_k = (uint32_t*)((uint32_t)kmalloc(THREAD_STACK_SIZE)+THREAD_STACK_SIZE); // this is for context switches and kernel level threads

    if (!processes[ownerpid]->privilege_level) {
        // set up the stack frame that the irq routine expects
        threads[last_tid]->esp_k = (uint32_t*)((uint32_t)(threads[last_tid]->esp_k) - 68);
        threads[last_tid]->esp_k[0] = 0x10; // gs
        threads[last_tid]->esp_k[1] = 0x10; // fs
        threads[last_tid]->esp_k[2] = 0x10; // es
        threads[last_tid]->esp_k[3] = 0x10; // ds
        threads[last_tid]->esp_k[4] = 0; // edi
        threads[last_tid]->esp_k[5] = 0; // esi
        threads[last_tid]->esp_k[6] = 0; // ebp
        threads[last_tid]->esp_k[7] = 0; // esp (this is ignored)
        threads[last_tid]->esp_k[8] = 0; // ebx
        threads[last_tid]->esp_k[9] = 0; // edx
        threads[last_tid]->esp_k[10] = 0; // ecx
        threads[last_tid]->esp_k[11] = last_tid; // eax
        threads[last_tid]->esp_k[12] = 0;
        threads[last_tid]->esp_k[13] = 0; 
        threads[last_tid]->esp_k[14] = entrypoint; // eip
        threads[last_tid]->esp_k[15] = 0x08; // cs
        threads[last_tid]->esp_k[16] = get_eflags(); // eflags
    } else {
        // userland thread
        vmm_map_stack(threads[last_tid]);

        threads[last_tid]->esp_k = (uint32_t*)((uint32_t)(threads[last_tid]->esp_k) - 76);
        threads[last_tid]->esp_k[0] = 0x20 | 3; // gs
        threads[last_tid]->esp_k[1] = 0x20 | 3; // fs
        threads[last_tid]->esp_k[2] = 0x20 | 3; // es
        threads[last_tid]->esp_k[3] = 0x20 | 3; // ds
        threads[last_tid]->esp_k[4] = 0; // edi
        threads[last_tid]->esp_k[5] = 0; // esi
        threads[last_tid]->esp_k[6] = 0; // ebp
        threads[last_tid]->esp_k[7] = 0; // esp (this is ignored)
        threads[last_tid]->esp_k[8] = 0; // ebx
        threads[last_tid]->esp_k[9] = 0; // edx
        threads[last_tid]->esp_k[10] = 0; // ecx
        threads[last_tid]->esp_k[11] = last_tid; // eax
        threads[last_tid]->esp_k[12] = 0;
        threads[last_tid]->esp_k[13] = 0; 
        threads[last_tid]->esp_k[14] = entrypoint; // eip
        threads[last_tid]->esp_k[15] = 0x18 | 3; // cs
        threads[last_tid]->esp_k[16] = 0b1000000010; // eflags
        threads[last_tid]->esp_k[17] = (threads[last_tid]->stackpdi+1) * 0x400000; // userland esp
        threads[last_tid]->esp_k[18] = 0x20 | 3; // ss
    }
    threads[last_tid]->entrypoint = &threads[last_tid]->esp_k[14];
    threads[last_tid]->privilege_level = processes[ownerpid]->privilege_level;

    // add the thread to the process
    if (processes[ownerpid]->threadcount >= threads_size) {
        processes[ownerpid]->tids = (int*)krealloc((void*)processes[ownerpid]->tids, sizeof(int) * (processes[ownerpid]->tids_size + SMALL_REALLOC_INCREMENT));
        processes[ownerpid]->tids_size += SMALL_REALLOC_INCREMENT;
    }
    processes[ownerpid]->tids[processes[ownerpid]->threadcount++] = last_tid;
    
    if (!noqueue) {
        queue[queue_end] = last_tid;
        queue_end++;
        queue_end = queue_end % processes_size;
    }

    if (kmode) { asm("sti"); }

    return last_tid++;
}

// should only be called for user mode threads
int sched_fork_thread(int tid, struct regs* r) {
    // don't panic on userspace exhaustion
    if (last_tid >= MAX_THREADS) return -EAGAIN;
    if (pmm_available() < 16) return -ENOMEM;

    // user controls esp, so keep it inside the stack region
    uintptr_t stackbase = (uintptr_t)threads[tid]->stackpdi * 0x400000;
    uintptr_t stackend = stackbase + 0x400000;
    uintptr_t useresp = (uintptr_t)r->useresp;
    if (useresp < stackbase || useresp >= stackend) return -EFAULT;

    int retvalue = sched_create_thread(threads[tid]->pid, 0, r->eip);
    if (retvalue == -1) return retvalue;

    uintptr_t newstackbase = (uintptr_t)threads[retvalue]->stackpdi * 0x400000;
    uintptr_t newdst = newstackbase + (useresp - stackbase);

    // copy page by page, only one stack is mapped at a time
    void* tempstackpage = kmalloc(4096);
    int oldtid = currenttid;
    for (uintptr_t off = 0; off < stackend - useresp; ) {
        uintptr_t src = useresp + off;
        size_t chunk = 4096 - (src & 0xFFF);
        if (chunk > stackend - src) chunk = stackend - src;

        memcpy(tempstackpage, (void*)src, chunk);
        vmm_switch_stack(threads[retvalue]);
        currenttid = retvalue;
        memcpy((void*)(newdst + off), tempstackpage, chunk);
        currenttid = oldtid;
        vmm_switch_stack(threads[oldtid]);

        off += chunk;
    }
    kfree(tempstackpage);

    threads[retvalue]->esp_k[4] = r->edi;
    threads[retvalue]->esp_k[5] = r->esi;
    threads[retvalue]->esp_k[6] = r->ebp;
    threads[retvalue]->esp_k[8] = r->ebx;
    threads[retvalue]->esp_k[9] = r->edx;
    threads[retvalue]->esp_k[10] = r->ecx;
    threads[retvalue]->esp_k[11] = 0; // set eax to 0 in the new thread's stack

    threads[retvalue]->esp_k[16] = r->eflags;
    threads[retvalue]->esp_k[17] = r->useresp;

    return retvalue;
}

int sched_create_process(uint8_t privilege, const char* name) {
    if (kmode) { asm("cli"); }
    if (last_pid >= MAX_PROCESSES) {
        panic("Out of process ids"); // todo: reuse dead ids
    }
    if (last_pid >= processes_size) {
        processes = (struct process**)krealloc((void*)processes, sizeof(struct process*) * (processes_size + REALLOC_INCREMENT));
        queue = (int*)krealloc((void*)queue, sizeof(int) * (processes_size + REALLOC_INCREMENT));

        processes_size += REALLOC_INCREMENT;
    }
    processes[last_pid] = (struct process*)kmalloc(sizeof(struct process));
    processes[last_pid]->name = (char*)kmalloc(strlen(name)+1);
    memcpy(processes[last_pid]->name,name,strlen(name));
    processes[last_pid]->name[strlen(name)] = '\0';
    processes[last_pid]->argv = NULL; // should implement this later
    processes[last_pid]->argc = 0; // should implement this later
    processes[last_pid]->environ = NULL;
    processes[last_pid]->environc = 0;
    processes[last_pid]->environ_size = 0;
    processes[last_pid]->pwd = NULL;
    processes[last_pid]->privilege_level = privilege;
    processes[last_pid]->threadcount = 0;
    processes[last_pid]->pid = last_pid;
    processes[last_pid]->tids = (int*)kmalloc(sizeof(int) * DEFAULT_P_TID_LIST_SIZE);
    processes[last_pid]->tids_size = DEFAULT_P_TID_LIST_SIZE;
    processes[last_pid]->cr3_virt = (uint32_t*)liballoc_alloc(1); // this gives us a page aligned 4k block of memory for our page directory
    memset(processes[last_pid]->cr3_virt, 0, 4096);
    processes[last_pid]->cr3 = (uint32_t*)vmm_get_physaddr((address_t)processes[last_pid]->cr3_virt);

    processes[last_pid]->psregions = kmalloc(sizeof(struct ps_region*) * 64);
    processes[last_pid]->psregions_count = 0;

    processes[last_pid]->pages_used = 0;

    processes[last_pid]->openfiles = (struct vfs_file_open**)kmalloc(sizeof(struct vfs_file_open*) * 32);
    processes[last_pid]->openfiles_size = 32;
    processes[last_pid]->openfiles_loc = 0;

    // these two should be changed by the process loader, but we don't need these if the process is in the kernel
    processes[last_pid]->brk = 0;
    processes[last_pid]->brk_offset = 0;
    processes[last_pid]->pgbrk = 0;

    processes[last_pid]->procerr = 0;
    processes[last_pid]->procerr_unhandled = 0;
    processes[last_pid]->procerrhandler = NULL;
    processes[last_pid]->state = 2;
    processes[last_pid]->waiting_threads = 0;

    processes[last_pid]->exitcode = 0;
    processes[last_pid]->terminal = &defaultterm;

    processes[last_pid]->cpu_ticks_total = 0;
    processes[last_pid]->cpu_window_ticks = 0;
    processes[last_pid]->cpu_usage_permille = 0;

    // copy the kernel directory entries into the process page directory
    unsigned long *pd = (unsigned long *)PAGE_DIRECTORY_ADDR;
    for (int i = 768; i < 1024; i++) {
        processes[last_pid]->cr3_virt[i] = pd[i];
    }

    // change the last page directory entry to map to itself
    processes[last_pid]->cr3_virt[1023] = ((uint32_t)processes[last_pid]->cr3 | 0x3);
    
    processes_count++;

    if (kmode) { asm("sti"); }
    return last_pid++;
}

int sched_set_cr3(int pid, uint32_t* newcr3) {
    liballoc_free((void*)processes[pid]->cr3_virt, 1);
    processes[pid]->cr3_virt = newcr3;
    processes[pid]->cr3 = (uint32_t*)vmm_get_physaddr((uint32_t)newcr3);
    return pid;
}

uintptr_t sched_setbrk_true(void* addr, struct process *ps) {
    uintptr_t retval = ps->brk;
    if (addr == NULL) return retval; // just query the current break

    uintptr_t wantbrk = (uintptr_t)addr;
    uintptr_t minbrk = ps->pgbrk - ps->brk_offset;

    // stay above the loader break and below kernel space
    if (wantbrk < minbrk || wantbrk >= KERNEL_START) return retval;

    uintptr_t realbrk = wantbrk;
    if (realbrk % 4096) { realbrk += 4096 - (realbrk % 4096); } // round up to a page boundary
    if (realbrk < wantbrk) return retval; // rounding overflowed
    // keep out of the thread stack region
    if (realbrk > (uintptr_t)(KERNEL_START - 0x400000)) return retval;

    if (ps->pgbrk == realbrk) { // we already have the proper amount of memory allocated
        ps->brk = wantbrk;
        return ps->brk;
    }

    // make sure we're in the right page directory
    uintptr_t oldcr3;
    uintptr_t cr3 = (uintptr_t)ps->cr3;
    __asm__ (
        "mov %%cr3, %0\n\t"
        "mov %1, %%cr3\n\t"
        : "=r" (oldcr3)
        : "r" (cr3)
    );

    if (ps->pgbrk < realbrk) { // we need to allocate more pages
        uintptr_t pagecnt = (realbrk - ps->pgbrk) / 4096;
        uintptr_t oldpgbrk = ps->pgbrk;
        int failed = 0;

        // check up front so a huge request fails cleanly
        uintptr_t ptpages = (pagecnt / 1024) + 2;
        if (pagecnt + ptpages > (uintptr_t)pmm_available()) {
            failed = 1;
        } else {
            for (uintptr_t i = 0; i < pagecnt; i++) {
                // keep a reserve so pmm can't panic
                if (pmm_available() < 8) {
                    failed = 1;
                    break;
                }
                address_t page = pmm_alloc_page();
                if (vmm_map_page(page, ps->pgbrk, 0x7, 0) != 0) {
                    pmm_free_page(page);
                    failed = 1;
                    break;
                }
                ps->pgbrk += 4096;
            }
        }

        if (!failed) {
            ps->brk_offset += realbrk - oldpgbrk;
            ps->brk = wantbrk;
            retval = wantbrk;
        } else {
            // roll back any pages we managed to map
            while (ps->pgbrk > oldpgbrk) {
                ps->pgbrk -= 4096;
                address_t physaddr = vmm_get_physaddr(ps->pgbrk);
                if (physaddr) {
                    pmm_free_page(physaddr & ~0xFFF);
                    vmm_unmap_page(ps->pgbrk);
                }
            }
        }
    } else { // we need to free some pages
        uintptr_t pagecnt = (ps->pgbrk - realbrk) / 4096;
        uintptr_t oldpgbrk = ps->pgbrk;

        for (uintptr_t i = 0; i < pagecnt; i++) {
            uintptr_t page = ps->pgbrk - 4096;
            address_t physaddr = vmm_get_physaddr(page);
            if (physaddr) {
                pmm_free_page(physaddr & ~0xFFF);
                vmm_unmap_page(page);
            }
            ps->pgbrk -= 4096;
        }
        ps->brk_offset -= oldpgbrk - realbrk;
        ps->brk = wantbrk;
        retval = wantbrk;
    }

    __asm__ (
        "mov %0, %%cr3\n\t"
        : : "r" (oldcr3)
    );
    return retval;
}

uintptr_t sched_setbrk(void* addr) {
    return sched_setbrk_true(addr, currentps);
}

void sched_free_all(struct process *ps) {
    uintptr_t oldcr3;
    uintptr_t cr3 = (uintptr_t)ps->cr3;
    __asm__ volatile (
        "mov %%cr3, %0\n\t"
        "mov %1, %%cr3\n\t"
        : "=&r" (oldcr3)
        : "r" (cr3)
        : "memory"
    );
    sched_setbrk_true((void*)(ps->pgbrk-ps->brk_offset), ps);
    for (uint32_t i = 0; i < ps->psregions_count; i++) {
        uint32_t pagecnt = ps->psregions[i]->size / 4096;
        for (uint32_t x = 0; x < pagecnt; x++) {
            address_t physaddr = vmm_get_physaddr((address_t)ps->psregions[i]->offset+(x*4096));
            if (!physaddr) {
                continue;
            }
            pmm_free_page(physaddr);
            vmm_unmap_page((address_t)ps->psregions[i]->offset+(x*4096));
        }
        kfree(ps->psregions[i]);
    }
    kfree(ps->psregions);
    __asm__ volatile (
        "mov %0, %%cr3\n\t"
        : : "r" (oldcr3)
        : "memory"
    );
}

int sched_exit_process(int exitcode) {
    currentps->exitcode = exitcode;
    currentps->state = 1;
    sched_reap_process(currentps->pid);
    return 0;
}

void sched_exit_thread(void) {
    threads[currenttid]->state = THREAD_STATE_EXITING;
}

int sched_kill_process(int pid) {
    if (pid < 0 || pid >= last_pid) { return -ESRCH; } // pid is out of range
    if (processes[pid] == NULL) { return -ESRCH; } // process doesn't exist
    if (pid == currentps->pid) { return -EINVAL; } // use exit() to terminate yourself
    if (processes[pid]->privilege_level < currentps->privilege_level) { return -EACCES; } // killing process of higher ring level than it
    processes[pid]->exitcode = currentps->pid + 255;
    processes[pid]->state = PROCESS_STATE_EXITING;
    sched_reap_process(pid);
    return 0;
}

int sched_create_process_idle(void) {
    int idlepid = sched_create_process(0, "(idle)");
    idletid = sched_create_thread(idlepid, 1, (uint32_t)&idle_loop);
    return idlepid;
}

void sched_suspend_thread(uint8_t irq, int tid) {
    if (kmode) { asm("cli"); }
    threads[tid]->wait = irq;
    threads[tid]->state = THREAD_STATE_SUSPENDED;
    if (kmode) { asm("sti"); }
}

void sched_suspend_current_thread(uint8_t irq) {
    sched_suspend_thread(irq, currenttid);
    asm("int $0x30"); // this yields to the next thread
}

int sched_wait_process(int pid) {
    if (pid < 0 || pid >= last_pid) {
        return -ESRCH;
    }
    if (processes[pid] == NULL) {
        return -ESRCH;
    }
    if (pid == currentps->pid) {
        return -EINVAL; // waiting for yourself would deadlock
    }
    threads[currenttid]->wait = pid;
    threads[currenttid]->wait_msg = NULL;
    processes[pid]->waiting_threads++;
    threads[currenttid]->state = THREAD_STATE_WAITING;
    return 0;
}

int sched_find_next_tid(void) {
    if (queue_end-queue_loc > 0) {
        return queue[queue_loc];
    }
    return -1; // no threads are left
}

int sched_pop_next_tid(void) {
    if (queue_end-queue_loc > 0) {
        return queue[queue_loc++];
    }
    return -1; // no threads are left
}

void sched_check_suspended_threads(uint8_t irq) {
    for (int i = 0; i < last_tid; i++) {
        if (threads[i] != NULL) {
            if (threads[i]->state == THREAD_STATE_SUSPENDED) {
                if (threads[i]->wait == irq) {
                    threads[i]->state = THREAD_STATE_RUNNING;
                }
            }
        }
    }
}

int sched_check_waiting_thread(int tid) {
    int pid = threads[tid]->wait;
    if (pid < 0 || pid >= last_pid || processes[pid] == NULL) {
        // waited process vanished, don't dereference a stale pid
        threads[tid]->wait = 0;
        threads[tid]->state = THREAD_STATE_RUNNING;
        return -1;
    }
    if (processes[pid]->threadcount == 0) {
        processes[pid]->waiting_threads--;
        threads[tid]->wait = 0;
        threads[tid]->state = THREAD_STATE_RUNNING;
        return pid;
    }
    return -1;
}

void sched_reap_process(int pid) {
    if (pid < 0 || pid >= last_pid || processes[pid] == NULL) return;

    // if there are any threads still active, kill them all
    if (processes[pid]->threadcount) {
        for (int i = 0; i < processes[pid]->threadcount; i++) {
            threads[processes[pid]->tids[i]]->state = THREAD_STATE_DEAD; // if a thread is marked dead, it will be freed later
        }
        processes[pid]->tids_size = 0;
        processes[pid]->threadcount = 0;
    }
    
    // check if there are still any waiting threads
    if (!(processes[pid]->waiting_threads)) {
        // if there aren't any, we can safely free the entire process
        kfree(processes[pid]->tids); 
        liballoc_free(processes[pid]->cr3_virt, 1);

        kfree(processes[pid]->name);
        if (processes[pid]->argv != NULL) {
            for (int i = 0; i < processes[pid]->argc; i++) {
                kfree(processes[pid]->argv[i]);
            }
            kfree(processes[pid]->argv);
        }
        if (processes[pid]->environ != NULL) {
            for (int i = 0; i < processes[pid]->environc; i++) {
                kfree(processes[pid]->environ[i]);
            }
            kfree(processes[pid]->environ);
        }
        if (processes[pid]->pwd != NULL) {
            kfree(processes[pid]->pwd);
        }

        sched_free_all(processes[pid]); // free all memory used by the process in userspace

        kfree(processes[pid]);
        processes[pid] = NULL; // set it to a null pointer just so we know this isn't valid
        processes_count--;
    }
}



void sched_pick_next(void) {
    currenttid = -1;
    int loop = 0;
    while (currenttid == -1) {
        int nexttid = sched_pop_next_tid();
        if (nexttid == -1) {
            if (loop) {
                // we have no active threads
                nexttid = idletid;
            } else {
                // refresh the queue
                queue_loc = queue_start;
                nexttid = sched_pop_next_tid();
                loop = 1;
                if (nexttid == -1) {
                    // there are no threads in the queue
                    nexttid = idletid;
                }
            }
        }
        if (threads[nexttid] == NULL) {
            panic("Tried to schedule null thread");
        }
        if ((processes[threads[nexttid]->pid] == NULL) && (threads[nexttid]->state != THREAD_STATE_DEAD)) {
            panic("Tried to schedule null process");
        }
        if ((processes[threads[nexttid]->pid] != NULL)) {
            if ((processes[threads[nexttid]->pid]->state == PROCESS_STATE_EXITING) && (threads[nexttid]->state != THREAD_STATE_DEAD)) {
                panic("Tried to schedule exiting process");
            }
        }
        switch (threads[nexttid]->state) {
            case THREAD_STATE_RUNNING:
                // this is the next thread we will run
                if (threads[nexttid]->privilege_level) {
                    // need to switch out the stack
                    vmm_switch_stack(threads[nexttid]);
                }
                currentps = processes[threads[nexttid]->pid];
                currenttid = nexttid;
                break;
            case THREAD_STATE_SUSPENDED:
                // skip it
                break;
            case THREAD_STATE_WAITING:
                if (threads[nexttid]->wait_msg != NULL) {
                    // we're waiting for a message queue
                    if (interface_has_msg(threads[nexttid]->wait_msg, threads[nexttid]->pid)) {
                        threads[nexttid]->wait_msg = NULL; // no longer waiting on a queue
                        threads[nexttid]->state = THREAD_STATE_RUNNING;
                        break;
                    }
                    break;
                }
                // check for the process the thread is waiting for
                int pid = sched_check_waiting_thread(nexttid);
                if (pid != -1) {
                    // that process has exited, so the thread is resumed
                    if (threads[nexttid]->privilege_level) {
                        // need to switch out the stack
                        vmm_switch_stack(threads[nexttid]);
                    }
                    currentps = processes[threads[nexttid]->pid];
                    currenttid = nexttid;
                    threads[nexttid]->esp_k[11] = processes[pid]->exitcode; // set eax to the exitcode of the process

                    sched_reap_process(pid);
                }
                break;
            case THREAD_STATE_STARTING:
                // if it's a kernel thread, we have nothing to do here
                if (threads[nexttid]->privilege_level == 0) { 
                    threads[nexttid]->state = THREAD_STATE_RUNNING; 
                    break;
                }
                // if it's not, we need to check if the process is still starting
                switch (processes[threads[nexttid]->pid]->state) {
                    case PROCESS_STATE_STARTING:
                        // it is, so call the process loader
                        pload_load_process(threads[nexttid]->pid, nexttid);
                        break;
                    case PROCESS_STATE_RUNNING:
                    case PROCESS_STATE_LOADING:
                        // we can safely start the thread
                        threads[nexttid]->state = THREAD_STATE_RUNNING;
                        break;
                }
                break;
            case THREAD_STATE_EXITING:
                /*if (processes[threads[nexttid]->pid]->state == PROCESS_STATE_EXITING) {
                    // the entire process is exiting, mark everything as dead
                    sched_reap_process(threads[nexttid]->pid);
                }*/
                threads[nexttid]->state = THREAD_STATE_DEAD;
                break;
            case THREAD_STATE_DEAD:
                // take it out of the queue
                for (int i = queue_loc-1; i < queue_end-1; i++) {
                    queue[i] = queue[i+1];
                }
                queue_end--;
                queue_loc--;

                // TODO: free all pages allocated for the thread's user stack

                // check if this thread was waiting for any other processes to exit, if so, remove that waiting thread from the other process
                if (threads[nexttid]->wait) {
                    if (processes[threads[nexttid]->wait] != NULL) {
                        processes[threads[nexttid]->wait]->waiting_threads--;
                    }
                }

                // free the thread
                kfree(threads[nexttid]->esp_k);
                kfree(threads[nexttid]);
                threads[nexttid] = NULL; // set it to a null pointer just so we know this isn't valid
                break;
        }
    }
}

struct thread *sched_loop(void) {
    kmode = 0;
    uint32_t now = (uint32_t)timer_ticks();
    if (timer_hz() != 0) {
        sched_cpu_account(now);
        sched_cpu_roll_window(now);
    }

    sched_pick_next();

    if (currenttid != -1 && threads[currenttid] != NULL) {
        threads[currenttid]->run_start_tick = now;
    }
    if (currenttid == -1) {
        panic("sched_pick_next returned -1");
    }
    kmode = 1;
    return threads[currenttid];
}

void sched_user_fault(int eno, uint32_t errorcode) {
    switch (eno) {
        case 0x0E: // it's a page fault
            uintptr_t cr2;
            __asm__(
                "mov %%cr2, %0\n\t"
                : "=r" (cr2)
            );
            if (!(errorcode & 1)) {
                // check if the page fault was in the range for the stack
                if ((cr2 >= (uintptr_t)(threads[currenttid]->stackpdi * 0x400000)) && (cr2 < (uintptr_t)(threads[currenttid]->stackpdi * 0x400000 + 0x400000))) {
                    // if it was, allocate the page
                    address_t newpage = pmm_alloc_page();
                    vmm_map_page(newpage, cr2 & 0xFFFFF000, 0x7, 0);
                    return; // the program can continue on
                }
            }
            break;
        case 0x01: // debugger interrupt, we can just ignore this
            return;
    }
    // we couldn't handle the exception if we're down here
    // send it to the process as procerr
    currentps->procerr = eno+1;
}

void sched_init(void) {
    // set up dynamic arrays
    processes = (struct process**)kmalloc(sizeof(struct process) * DEFAULT_PROCESS_LIST_SIZE);
    processes_count = 0;
    threads = (struct thread**)kmalloc(sizeof(struct thread) * DEFAULT_THREAD_LIST_SIZE);
    queue = (int*)kmalloc(sizeof(int) * DEFAULT_THREAD_LIST_SIZE);
    queue_start = 0;
    queue_loc = 0;
    queue_end = 0;

    processes_size = DEFAULT_PROCESS_LIST_SIZE;
    threads_size = DEFAULT_THREAD_LIST_SIZE;
    last_pid = 0;
    last_tid = 0;

    currenttid = -1;
    idletid = -1;
    cpu_window_start = (uint32_t)timer_ticks();
    cpu_system_usage_permille = 0;

    sched_create_process_idle();
}

void set_thread_stack(uint32_t *esp_k) {
    if (currenttid == -1) { 
        //printf("setting stack of tid -1!\n");
        return;
    }
    threads[currenttid]->esp_k = esp_k;
}