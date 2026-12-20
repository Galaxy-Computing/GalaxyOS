#ifndef _KERNEL_SYSCALL_H
#define _KERNEL_SYSCALL_H

#define SYSCALL_EXIT     1
#define SYSCALL_WAIT     2
#define SYSCALL_READ     3
#define SYSCALL_WRITE    4
#define SYSCALL_OPEN     5
#define SYSCALL_CLOSE    6
#define SYSCALL_EXEC     7
#define SYSCALL_BRK      8
#define SYSCALL_SIZE     9
#define SYSCALL_ERET     10
#define SYSCALL_EHNDLR   11
#define SYSCALL_GETENV   12
#define SYSCALL_SETENV   13
#define SYSCALL_SETUP    14
#define SYSCALL_GETVER   15
#define SYSCALL_CHDIR    16
#define SYSCALL_LIST     17
#define SYSCALL_GETCWD   18
#define SYSCALL_MEMUSAGE 19
#define SYSCALL_INTFC    20
#define SYSCALL_INTFD    21
#define SYSCALL_INTFS    22
#define SYSCALL_INTFR    23
#define SYSCALL_INTFW    24
#define SYSCALL_TFORK    25
#define SYSCALL_SPSTATE  26
#define SYSCALL_KILL     27
#define SYSCALL_PSCOUNT  28
#define SYSCALL_PSLIST   29
#define SYSCALL_TEXIT    30
#define SYSCALL_UPANIC   31
#define SYSCALL_CPUUSAGE 32

void syscall_init(void);

#endif