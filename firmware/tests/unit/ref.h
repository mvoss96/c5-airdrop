/*
 * Reader for the reference files in tests/reference: one case per line, a kind and then
 * key=value pairs. Byte strings are hex, "-" when empty.
 */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#define strtok_r strtok_s       /* MSVC's name for the same function */
#endif

#define REF_MAX_FIELDS 48

typedef struct {
    char kind[24];
    int n;
    char *key[REF_MAX_FIELDS];
    char *val[REF_MAX_FIELDS];
    char buf[40000];            /* the longest line (COBS of 4100 bytes) is about 16.5 KB */
} ref_line_t;

/* Read the next line of the given kind; false at the end of the file. */
static inline int ref_next(FILE *f, const char *kind, ref_line_t *r)
{
    while (fgets(r->buf, sizeof(r->buf), f)) {
        r->buf[strcspn(r->buf, "\r\n")] = '\0';
        char *save = NULL;
        char *tok = strtok_r(r->buf, " ", &save);
        if (!tok || strcmp(tok, kind) != 0) {
            continue;
        }
        snprintf(r->kind, sizeof(r->kind), "%s", tok);
        r->n = 0;
        while ((tok = strtok_r(NULL, " ", &save)) && r->n < REF_MAX_FIELDS) {
            char *eq = strchr(tok, '=');
            if (!eq) {
                continue;
            }
            *eq = '\0';
            r->key[r->n] = tok;
            r->val[r->n] = eq + 1;
            r->n++;
        }
        return 1;
    }
    return 0;
}

/* Value of a key, or NULL. */
static inline const char *ref_get(const ref_line_t *r, const char *key)
{
    for (int i = 0; i < r->n; i++) {
        if (strcmp(r->key[i], key) == 0) {
            return r->val[i];
        }
    }
    return NULL;
}

static inline long long ref_int(const ref_line_t *r, const char *key)
{
    const char *v = ref_get(r, key);
    return v ? strtoll(v, NULL, 10) : -1;
}

/* Decode a hex value into out; returns the number of bytes. */
static inline size_t ref_hex(const ref_line_t *r, const char *key, uint8_t *out, size_t cap)
{
    const char *v = ref_get(r, key);
    size_t n = 0;
    if (!v || strcmp(v, "-") == 0) {
        return 0;
    }
    while (v[0] && v[1] && n < cap) {
        unsigned b;
        sscanf(v, "%2x", &b);
        out[n++] = (uint8_t)b;
        v += 2;
    }
    return n;
}

static inline FILE *ref_open(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(2);
    }
    return f;
}
