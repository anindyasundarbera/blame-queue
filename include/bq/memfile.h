/*
 * Render stdio output into a fixed buffer without fmemopen().
 *
 * QNX 8.0's libc has no fmemopen() (or open_memstream/fopencookie), so the
 * printers write to an anonymous tmpfile() and the text is read back. Used the
 * same way on every host so the tested path is the shipped path.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BQ_MEMFILE_H
#define BQ_MEMFILE_H

#include <stdio.h>

static inline FILE *bq_memfile_open(void)
{
    return tmpfile();
}

/* Copy what was written (truncated to len-1 bytes) into buf, NUL-terminate it
 * and close f. Returns the number of bytes copied. */
static inline size_t bq_memfile_take(FILE *f, char *buf, size_t len)
{
    size_t n = 0;
    if (len == 0) {
        fclose(f);
        return 0;
    }
    fflush(f);
    rewind(f);
    n = fread(buf, 1, len - 1, f);
    buf[n] = '\0';
    fclose(f);
    return n;
}

#endif
