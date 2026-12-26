#pragma once
typedef const void *CFTypeRef;
static inline CFTypeRef CFRetain(CFTypeRef p) { return p; }
static inline void CFRelease(CFTypeRef p) { (void)p; }
