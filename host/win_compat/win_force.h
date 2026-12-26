/* Force-included (-include) into every Windows TU: POSIX file calls the engine
   uses that the MSVC runtime spells differently (implemented in host/win_stubs.c). */
#pragma once
/* 24 GB disk images: mingw's 32-bit off_t makes fstat() fail with EOVERFLOW on them. */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#include <stddef.h>
#include <sys/types.h>
#include <io.h>
/* disk.c's fcntl(F_BARRIERFSYNC) flush: the Windows equivalent of the barrier is _commit. */
#define F_BARRIERFSYNC 0
#define fcntl(fd, cmd, ...) _commit(fd)
ssize_t pread(int fd, void *buf, size_t n, long long off);
ssize_t pwrite(int fd, const void *buf, size_t n, long long off);
int fsync(int fd);
