/*
 * Minimal checks for the unit tests. Each test is one program that includes this header
 * once; a failed check prints its location and the test continues.
 */
#pragma once
#include <stdio.h>
#include <string.h>

static int check_count;
static int check_failures;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        check_count++;                                                                 \
        if (!(cond)) {                                                                 \
            check_failures++;                                                          \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);   \
        }                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                 \
    do {                                                                               \
        long long a_ = (long long)(a), b_ = (long long)(b);                            \
        check_count++;                                                                 \
        if (a_ != b_) {                                                                \
            check_failures++;                                                          \
            fprintf(stderr, "%s:%d: %s == %lld, expected %s == %lld\n", __FILE__,      \
                    __LINE__, #a, a_, #b, b_);                                         \
        }                                                                              \
    } while (0)

/* Compare byte strings; on a difference print the first differing offset. */
#define CHECK_BYTES(a, alen, b, blen)                                                  \
    check_bytes_at(__FILE__, __LINE__, #a, (const unsigned char *)(a), (alen),         \
                   (const unsigned char *)(b), (blen))

static inline void check_bytes_at(const char *file, int line, const char *what,
                           const unsigned char *a, size_t alen, const unsigned char *b,
                           size_t blen)
{
    check_count++;
    if (alen == blen && (alen == 0 || memcmp(a, b, alen) == 0)) {
        return;
    }
    check_failures++;
    size_t i = 0;
    while (i < alen && i < blen && a[i] == b[i]) {
        i++;
    }
    fprintf(stderr, "%s:%d: %s: length %zu, expected %zu; first difference at byte %zu\n",
            file, line, what, alen, blen, i);
}

/* Print the result line and return the exit code for main. */
static inline int check_summary(const char *name)
{
    printf("%-14s %d checks, %d failed\n", name, check_count, check_failures);
    return check_failures ? 1 : 0;
}
