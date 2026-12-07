#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

static bool active;
static size_t allocations, reads;

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t width);
void *__real_realloc(void *p, size_t n);
ssize_t __real_pread(int fd, void *p, size_t n, off_t at);
ssize_t __real_pread64(int fd, void *p, size_t n, off_t at);

void *__wrap_malloc(size_t n)
{
    allocations += active;
    return __real_malloc(n);
}

void *__wrap_calloc(size_t n, size_t width)
{
    allocations += active;
    return __real_calloc(n, width);
}

void *__wrap_realloc(void *p, size_t n)
{
    allocations += active;
    return __real_realloc(p, n);
}

ssize_t __wrap_pread(int fd, void *p, size_t n, off_t at)
{
    reads += active;
    return __real_pread(fd, p, n, at);
}

ssize_t __wrap_pread64(int fd, void *p, size_t n, off_t at)
{
    reads += active;
    return __real_pread64(fd, p, n, at);
}

void begin_query_count(void)
{
    reads = allocations = 0;
    active = true;
}

void end_query_count(void)
{
    active = false;
    printf("100 iterations of v3 probes, lookup hits/misses and AND: %zu allocations, %zu preads\n",
           allocations, reads);
    if (allocations || reads) abort();
}
