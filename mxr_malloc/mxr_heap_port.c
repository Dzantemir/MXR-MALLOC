#include "mxr_malloc.h"

#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include "esp_attr.h"

/* FIX(R7): в newlib struct _reent объявлена в <reent.h> (через stdlib.h).
 * Явное предварительное объявление убирает предупреждение "declared inside
 * parameter list" на другой libc / при хостовой сборке; на newlib безвредно. */
struct _reent;

#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

#ifdef CONFIG_MXR_IRAM_HOT_PATH_DISABLED
#define MXR_PORT_IRAM
#define MXR_PORT_ALLOC_ATTR
#else
#define MXR_PORT_IRAM IRAM_ATTR
#ifdef CONFIG_MXR_IRAM_PATH_ALLOC_FAMILY
#define MXR_PORT_ALLOC_ATTR IRAM_ATTR
#else
#define MXR_PORT_ALLOC_ATTR
#endif
#endif

/* SDK extension, not part of ISO C stdlib.h. */
void *zalloc(size_t n);

/*
 * Optional direct libc wrappers.
 * Do NOT compile this file in wrap mode.
 */

void *MXR_PORT_IRAM malloc(size_t n)
{
    void *ra = (void *)__builtin_return_address(0);
    void *p = _heap_caps_malloc(n, MXR_DEFAULT_CAPS, (const char *)ra, 0);
    if (!p)
    {
        /* ВНИМАНИЕ: errno = ENOMEM из IRAM-кода. Если newlib раскрывает errno
         * через (*__errno()) и эта функция лежит во flash, обращение при
         * выключенном кэше упадёт. При необходимости перенести установку errno
         * в flash-путь или обеспечить IRAM-размещение __errno. */
        errno = ENOMEM;
    }
    return p;
}

void MXR_PORT_IRAM free(void *ptr)
{
    void *ra = (void *)__builtin_return_address(0);
    _heap_caps_free(ptr, (const char *)ra, 0);
}

void *MXR_PORT_ALLOC_ATTR calloc(size_t c, size_t s)
{
    void *ra = (void *)__builtin_return_address(0);
    void *p = _heap_caps_calloc(c, s, MXR_DEFAULT_CAPS, (const char *)ra, 0);
    if (!p)
        errno = ENOMEM;
    return p;
}

void *MXR_PORT_ALLOC_ATTR realloc(void *old_ptr, size_t n)
{
    void *ra = (void *)__builtin_return_address(0);
    void *p = _heap_caps_realloc(old_ptr, n, MXR_DEFAULT_CAPS, (const char *)ra, 0);
    if (!p && !(old_ptr != NULL && n == 0 && MXR_REALLOC_ZERO_FREES))
        errno = ENOMEM;
    return p;
}

void *MXR_PORT_ALLOC_ATTR zalloc(size_t n)
{
    void *ra = (void *)__builtin_return_address(0);
    void *p = _heap_caps_zalloc(n, MXR_DEFAULT_CAPS, (const char *)ra, 0);
    if (!p)
        errno = ENOMEM;
    return p;
}

void *MXR_PORT_IRAM _malloc_r(struct _reent *reent, size_t n)
{
    (void)reent;
    void *ra = (void *)__builtin_return_address(0);
    void *p = _heap_caps_malloc(n, MXR_DEFAULT_CAPS, (const char *)ra, 0);
    if (!p)
        errno = ENOMEM;
    return p;
}

void MXR_PORT_IRAM _free_r(struct _reent *reent, void *ptr)
{
    (void)reent;
    void *ra = (void *)__builtin_return_address(0);
    _heap_caps_free(ptr, (const char *)ra, 0);
}

void *MXR_PORT_ALLOC_ATTR _calloc_r(struct _reent *reent, size_t c, size_t s)
{
    (void)reent;
    void *ra = (void *)__builtin_return_address(0);
    void *p = _heap_caps_calloc(c, s, MXR_DEFAULT_CAPS, (const char *)ra, 0);
    if (!p)
        errno = ENOMEM;
    return p;
}

void *MXR_PORT_ALLOC_ATTR _realloc_r(struct _reent *reent, void *old_ptr, size_t n)
{
    (void)reent;
    void *ra = (void *)__builtin_return_address(0);
    void *p = _heap_caps_realloc(old_ptr, n, MXR_DEFAULT_CAPS, (const char *)ra, 0);
    if (!p && !(old_ptr != NULL && n == 0 && MXR_REALLOC_ZERO_FREES))
        errno = ENOMEM;
    return p;
}
