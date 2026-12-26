#pragma once
typedef struct Dl_info { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } Dl_info;
static inline int dladdr(const void *p, Dl_info *d) { (void)p; if (d) { d->dli_sname = 0; d->dli_saddr = 0; d->dli_fname = 0; d->dli_fbase = 0; } return 0; }
