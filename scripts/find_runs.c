/*
 * find_runs: reports byte runs that two sets of files have in common.
 *
 *   find_runs <window> <reference files...> -- <files to check...>
 *
 * Every 4-byte-aligned window of the reference files (the game's own
 * programs) is indexed, skipping low-information windows (few distinct byte
 * values: padding, zero runs, repeated patterns); every byte offset of the
 * checked files is then looked up with a rolling hash and confirmed with a
 * byte compare. Output, one line per run (merged, extended both ways):
 *   <checked file> <offset> <length> <reference file> <offset> <text|binary>
 * "text" = mostly printable ASCII (strings, also in the public decomp source).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int W;
typedef struct { uint64_t h; uint32_t file, off; } Ent;
static Ent *tab;
static uint64_t mask;
static unsigned char **ref;
static long *refn;
static char **refname;
static uint64_t B = 1099511628211ull, BW = 1;

static unsigned char *slurp(const char *p, long *n)
{
    FILE *f = fopen(p, "rb");
    unsigned char *b;

    if (!f) { perror(p); exit(2); }
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(*n + 1);
    if (*n && fread(b, 1, *n, f) != (size_t)*n) { perror(p); exit(2); }
    fclose(f);
    return b;
}

static uint64_t hash(const unsigned char *p)
{
    uint64_t h = 0;
    for (int i = 0; i < W; i++)
        h = h * B + p[i] + 1;
    return h;
}

static int informative(const unsigned char *p)
{
    unsigned char seen[256] = { 0 };
    int d = 0;

    for (int i = 0; i < W; i++)
        if (!seen[p[i]]++)
            d++;
    return d >= W / 3;
}

static int is_text(const unsigned char *p, long n)
{
    long t = 0;
    for (long i = 0; i < n; i++)
        t += (p[i] >= 32 && p[i] < 127) || p[i] == '\n' || p[i] == '\t' || p[i] == 0;
    return t * 10 >= n * 9;
}

int main(int argc, char **argv)
{
    int sep, nref, found = 0;
    long total = 0, cap = 1;

    if (argc < 4) { fprintf(stderr, "usage: find_runs <window> refs... -- files...\n"); return 2; }
    W = atoi(argv[1]);
    for (sep = 2; sep < argc && strcmp(argv[sep], "--"); sep++)
        ;
    nref = sep - 2;
    ref = calloc(nref, sizeof(*ref));
    refn = calloc(nref, sizeof(*refn));
    refname = argv + 2;
    for (int i = 0; i < nref; i++) {
        ref[i] = slurp(argv[2 + i], &refn[i]);
        total += refn[i] / 4;
    }
    while (cap < total * 2)
        cap <<= 1;
    mask = cap - 1;
    tab = calloc(cap, sizeof(Ent));
    for (int i = 0; i < W; i++)
        BW *= B;
    for (int r = 0; r < nref; r++)
        for (long o = 0; o + W <= refn[r]; o += 4) {
            uint64_t h;

            if (!informative(ref[r] + o))
                continue;
            h = hash(ref[r] + o) | 1;
            for (uint64_t k = h & mask;; k = (k + 1) & mask)
                if (!tab[k].h) { tab[k].h = h; tab[k].file = r; tab[k].off = o; break; }
                else if (tab[k].h == h) break;
        }
    for (int a = sep + 1; a < argc; a++) {
        long n, o, skip_to = 0;
        unsigned char *b = slurp(argv[a], &n);
        uint64_t h;

        if (n < W) { free(b); continue; }
        h = hash(b);
        for (o = 0;; o++) {
            if (o >= skip_to) {
                uint64_t q = h | 1;
                for (uint64_t k = q & mask; tab[k].h; k = (k + 1) & mask) {
                    Ent *e = &tab[k];
                    if (e->h == q && !memcmp(ref[e->file] + e->off, b + o, W)) {
                        long s = o, rs = e->off, len = W;
                        while (s > 0 && rs > 0 && b[s - 1] == ref[e->file][rs - 1]) { s--; rs--; len++; }
                        while (s + len < n && rs + len < refn[e->file] && b[s + len] == ref[e->file][rs + len]) len++;
                        printf("%s %ld %ld %s %ld %s\n", argv[a], s, len, refname[e->file], rs,
                               is_text(b + s, len) ? "text" : "binary");
                        found++;
                        skip_to = s + len;
                        break;
                    }
                }
            }
            if (o + W >= n)
                break;
            h = h * B + b[o + W] + 1 - BW * (b[o] + 1);
        }
        free(b);
    }
    fprintf(stderr, "find_runs: %d run(s)\n", found);
    return 0;
}
