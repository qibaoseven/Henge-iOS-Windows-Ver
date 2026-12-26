/* mmap() enough for the engine on Windows: anonymous, private, read/write(/exec). */
#pragma once
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_PRIVATE 0x02
#define MAP_SHARED 0x01
#define MAP_ANON 0x1000
#define MAP_ANONYMOUS MAP_ANON
#define MAP_FAILED ((void *)-1)
static inline void *mmap(void *addr, size_t len, int prot, int flags, int fd, long long off) {
    (void)flags; (void)fd; (void)off;
    DWORD p = PAGE_READWRITE;
    if (prot & PROT_EXEC) p = PAGE_EXECUTE_READWRITE;
    return VirtualAlloc(addr, len, MEM_COMMIT | MEM_RESERVE, p);
}
static inline int munmap(void *addr, size_t len) { (void)len; return VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1; }
static inline int mprotect(void *addr, size_t len, int prot) { (void)addr; (void)len; (void)prot; return 0; }
