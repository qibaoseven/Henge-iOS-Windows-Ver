/* Force-included (-include) into every Windows TU: POSIX file calls the engine
   uses that the MSVC runtime spells differently (implemented in host/win_stubs.c). */
#pragma once
#include <stddef.h>
#include <sys/types.h>
#include <io.h>
/* disk.c's fcntl(F_BARRIERFSYNC) flush: the Windows equivalent of the barrier is _commit. */
#define F_BARRIERFSYNC 0
#define fcntl(fd, cmd, ...) _commit(fd)
ssize_t pread(int fd, void *buf, size_t n, long long off);
ssize_t pwrite(int fd, const void *buf, size_t n, long long off);
int fsync(int fd);
