#ifndef VITA_TEST_CPU_H
#define VITA_TEST_CPU_H

#include <stddef.h>

void ksceKernelDcacheCleanRange(void *ptr, size_t len);
void ksceKernelDcacheCleanInvalidateRange(void *ptr, size_t len);

#endif
