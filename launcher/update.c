/*
 * Xenosaga trilogy launcher: updates. See update.h.
 *
 * Why a plain download and not AppImageUpdate/zsync: zsync needs a .zsync
 * file made and uploaded with every release and an extra tool (or library)
 * in the AppImage, and it only saves part of a ~100 MB download. GitHub's API
 * already lists every release file with its size and SHA-256, and curl is
 * all it takes to fetch one, so that is what this uses.
 */
#include <SDL.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#include <utime.h>
#endif

#include "launcher.h"
#include "update.h"

#define API_URL "https://api.github.com/repos/xenosagaport/xenosaga-trilogy-port/releases?per_page=40"
#define USER_AGENT "xenosaga-trilogy-launcher"     /* generic: nothing about the player */
#define KEEP 4                                      /* kept versions besides the one in use */

static char vdir[LP_PATH], data[LP_PATH], curl_cmd[LP_PATH], appimage[LP_PATH], my_version[48], my_asset[160];
static char active[160], keep_also[160];
static char cacert[LP_PATH];

/* ---- SHA-256 ---- */

typedef struct Sha { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } Sha;

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(Sha *s, const uint8_t *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, h;

    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);

        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));

        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha_init(Sha *s)
{
    static const uint32_t h0[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

    memcpy(s->h, h0, sizeof(h0));
    s->len = 0;
    s->n = 0;
}

static void sha_add(Sha *s, const void *data_, size_t n)
{
    const uint8_t *p = data_;

    s->len += n;
    while (n) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;

        memcpy(s->buf + s->n, p, k);
        s->n += k;
        p += k;
        n -= k;
        if (s->n == 64) {
            sha_block(s, s->buf);
            s->n = 0;
        }
    }
}

static void sha_hex(Sha *s, char out[65])
{
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, z = 0, l[8];

    sha_add(s, &pad, 1);
    while (s->n != 56)
        sha_add(s, &z, 1);
    for (int i = 0; i < 8; i++)
        l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha_add(s, l, 8);
    for (int i = 0; i < 8; i++)
        snprintf(out + i * 8, 9, "%08x", s->h[i]);
}

/* ---- files ---- */

static void vpath(char *out, size_t n, const char *name, const char *ext)
{
    snprintf(out, n, "%s%c%s%s", vdir, LP_SEP, name, ext ? ext : "");
}

static int is_appimage(const char *path)
{
    unsigned char b[11];
    FILE *f = fopen(path, "rb");
    int ok;

    if (!f)
        return 0;
    ok = fread(b, 1, 11, f) == 11 && !memcmp(b, "\x7f" "ELF", 4) && b[8] == 'A' && b[9] == 'I' && b[10] == 2;
    fclose(f);
    return ok;
}

static int file_sha(const char *path, char out[65])
{
    static unsigned char buf[1 << 20];
    FILE *f = fopen(path, "rb");
    Sha s;
    size_t k;

    if (!f)
        return -1;
    sha_init(&s);
    while ((k = fread(buf, 1, sizeof(buf), f)) > 0)
        sha_add(&s, buf, k);
    fclose(f);
    sha_hex(&s, out);
    return 0;
}

/* Copies src to dst (made executable, flushed to disk), with its SHA-256. */
static int copy_file(const char *src, const char *dst, char sha[65])
{
    static unsigned char buf[1 << 20];
    FILE *in = fopen(src, "rb"), *out;
    Sha s;
    size_t k;
    int ok = 1;

    if (!in)
        return -1;
    if (!(out = fopen(dst, "wb"))) {
        fclose(in);
        return -1;
    }
    sha_init(&s);
    while ((k = fread(buf, 1, sizeof(buf), in)) > 0) {
        sha_add(&s, buf, k);
        if (fwrite(buf, 1, k, out) != k) {
            ok = 0;
            break;
        }
    }
    if (ferror(in))
        ok = 0;
    fclose(in);
    if (fflush(out) != 0)
        ok = 0;
#ifndef _WIN32
    if (fsync(fileno(out)) != 0)
        ok = 0;
#endif
    if (fclose(out) != 0)
        ok = 0;
    if (!ok) {
        lp_remove(dst);
        return -1;
    }
#ifndef _WIN32
    chmod(dst, 0755);
#endif
    sha_hex(&s, sha);
    return 0;
}

static void write_sha(const char *asset, const char *sha)
{
    char p[LP_PATH + 200];
    FILE *f;

    vpath(p, sizeof(p), asset, ".sha256");
    if ((f = fopen(p, "w")) != NULL) {
        fprintf(f, "%s\n", sha);
        fclose(f);
    }
}

static int read_sha(const char *asset, char sha[65])
{
    char p[LP_PATH + 200];
    FILE *f;
    int ok = 0;

    vpath(p, sizeof(p), asset, ".sha256");
    sha[0] = 0;
    if ((f = fopen(p, "r")) != NULL) {
        ok = fscanf(f, "%64s", sha) == 1 && strlen(sha) == 64;
        fclose(f);
    }
    if (!ok)
        sha[0] = 0;
    return ok;
}

static void touch(const char *path)
{
#ifndef _WIN32
    utime(path, NULL);
#endif
}

static time_t mtime(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 ? st.st_mtime : 0;
}

static int ends_with(const char *s, const char *end)
{
    size_t a = strlen(s), b = strlen(end);

    return a >= b && !strcmp(s + a - b, end);
}

typedef struct Kept { char name[160]; time_t t; } Kept;

static int kept_cmp(const void *a, const void *b)
{
    time_t x = ((const Kept *)a)->t, y = ((const Kept *)b)->t;

    return x < y ? 1 : x > y ? -1 : strcmp(((const Kept *)a)->name, ((const Kept *)b)->name);
}

int up_local_list(char names[][160], int max)
{
    Kept k[64];
    LpDirEnt *e;
    int n = lp_list_dir(vdir, &e), m = 0;

    for (int i = 0; i < n && m < 64; i++) {
        char p[LP_PATH + 200];

        if (e[i].is_dir || !ends_with(e[i].name, ".AppImage"))
            continue;
        vpath(p, sizeof(p), e[i].name, NULL);
        snprintf(k[m].name, sizeof(k[m].name), "%s", e[i].name);
        k[m++].t = mtime(p);
    }
    if (n > 0)
        free(e);
    qsort(k, (size_t)m, sizeof(k[0]), kept_cmp);
    if (m > max)
        m = max;
    for (int i = 0; i < m; i++)
        snprintf(names[i], 160, "%s", k[i].name);
    return m;
}

/* Keeps the KEEP most recently used versions besides the one in use and this build. */
static void prune(void)
{
    char names[64][160];
    int n = up_local_list(names, 64), kept = 0;

    for (int i = 0; i < n; i++) {
        char p[LP_PATH + 200];

        if (!strcmp(names[i], active) || !strcmp(names[i], my_asset) || !strcmp(names[i], keep_also) || kept++ < KEEP)
            continue;
        vpath(p, sizeof(p), names[i], NULL);
        lp_remove(p);
        vpath(p, sizeof(p), names[i], ".sha256");
        lp_remove(p);
    }
}

int up_have(const char *asset)
{
    char p[LP_PATH + 200];

    vpath(p, sizeof(p), asset, NULL);
    return lp_isfile(p) || (appimage[0] && !strcmp(asset, my_asset) && !strcmp(active, my_asset));
}

/* ---- versions ---- */

static void split_version(const char *v, long num[4], const char **suffix)
{
    if (*v == 'v' || *v == 'V')
        v++;
    for (int i = 0; i < 4; i++) {
        num[i] = 0;
        if (isdigit((unsigned char)*v)) {
            num[i] = strtol(v, (char **)&v, 10);
            if (*v == '.')
                v++;
        }
    }
    while (*v && *v != '-')
        v++;
    *suffix = *v == '-' ? v + 1 : v;
}

static int natural_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);

            if (x != y)
                return x < y ? -1 : 1;
        } else {
            if (*a != *b)
                return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
            a++;
            b++;
        }
    }
    return *a ? 1 : *b ? -1 : 0;
}

int up_version_cmp(const char *a, const char *b)
{
    long x[4], y[4];
    const char *sa, *sb;

    split_version(a, x, &sa);
    split_version(b, y, &sb);
    for (int i = 0; i < 4; i++)
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    if (!*sa || !*sb)               /* a release beats its own test builds */
        return !*sa - !*sb;
    return natural_cmp(sa, sb);
}

/* ---- JSON (just enough for the releases list) ---- */

typedef struct J { const char *p, *end; int err; } J;

static void ws(J *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t'))
        j->p++;
}

static int peek(J *j)
{
    ws(j);
    return j->p < j->end ? (unsigned char)*j->p : -1;
}

static int expect(J *j, char c)
{
    if (peek(j) != c) {
        j->err = 1;
        return 0;
    }
    j->p++;
    return 1;
}

static void put_utf8(char *out, size_t n, size_t *k, unsigned cp)
{
    char b[4];
    int len;

    if (cp < 0x80) { b[0] = (char)cp; len = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xc0 | cp >> 6); b[1] = (char)(0x80 | (cp & 63)); len = 2; }
    else if (cp < 0x10000) { b[0] = (char)(0xe0 | cp >> 12); b[1] = (char)(0x80 | (cp >> 6 & 63)); b[2] = (char)(0x80 | (cp & 63)); len = 3; }
    else { b[0] = (char)(0xf0 | cp >> 18); b[1] = (char)(0x80 | (cp >> 12 & 63)); b[2] = (char)(0x80 | (cp >> 6 & 63)); b[3] = (char)(0x80 | (cp & 63)); len = 4; }
    if (*k + len < n) {
        memcpy(out + *k, b, len);
        *k += len;
    }
}

static unsigned hex4(J *j)
{
    unsigned v = 0;

    for (int i = 0; i < 4; i++) {
        int c = j->p < j->end ? *j->p++ : 0;

        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else j->err = 1;
    }
    return v;
}

/* A string into out (cut to fit; out may be NULL to skip it). */
static void jstr(J *j, char *out, size_t n)
{
    size_t k = 0;

    if (!expect(j, '"'))
        return;
    while (j->p < j->end && *j->p != '"') {
        unsigned char c = (unsigned char)*j->p++;

        if (c == '\\' && j->p < j->end) {
            c = (unsigned char)*j->p++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': case 'f': c = ' '; break;
            case 'u': {
                unsigned cp = hex4(j);

                if (cp >= 0xd800 && cp < 0xdc00 && j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                    unsigned lo;

                    j->p += 2;
                    lo = hex4(j);
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                }
                if (out)
                    put_utf8(out, n, &k, cp);
                continue;
            }
            }
        }
        if (out && k + 1 < n)
            out[k++] = (char)c;
    }
    if (out && n)
        out[k] = 0;
    if (j->p >= j->end)
        j->err = 1;
    else
        j->p++;
}

static void jskip(J *j, int depth);

static int jbool(J *j)
{
    int v = peek(j) == 't';

    jskip(j, 0);
    return v;
}

static long long jnum(J *j)
{
    long long v = 0;

    ws(j);
    if (j->p < j->end && isdigit((unsigned char)*j->p))
        v = strtoll(j->p, NULL, 10);
    jskip(j, 0);
    return v;
}

static void jskip(J *j, int depth)
{
    int c = peek(j);

    if (depth > 64 || j->err) {
        j->err = 1;
        return;
    }
    if (c == '"') {
        jstr(j, NULL, 0);
    } else if (c == '{' || c == '[') {
        int close = c == '{' ? '}' : ']';

        j->p++;
        if (peek(j) == close) {
            j->p++;
            return;
        }
        for (;;) {
            if (c == '{') {
                jstr(j, NULL, 0);
                expect(j, ':');
            }
            jskip(j, depth + 1);
            if (j->err)
                return;
            if (peek(j) == ',') {
                j->p++;
                continue;
            }
            expect(j, (char)close);
            return;
        }
    } else if (c >= 0) {
        while (j->p < j->end && !strchr(",}] \n\r\t", *j->p))
            j->p++;
    } else {
        j->err = 1;
    }
}

/* Calls each(key) for every member of an object; each must consume the value. */
#define FOR_MEMBERS(j, key)                                                                    \
    if (expect(j, '{') && peek(j) == '}')                                                      \
        (j)->p++;                                                                              \
    else                                                                                       \
        for (int more_ = !(j)->err; more_ && !(j)->err;                                        \
             more_ = peek(j) == ',' ? ((j)->p++, 1) : (expect(j, '}'), 0))                     \
            if (jstr(j, key, sizeof(key)), !expect(j, ':')) break; else

static void asset(J *j, UpRelease *r)
{
    char key[32], name[160] = "", url[400] = "", digest[80] = "";
    long long size = 0;

    FOR_MEMBERS(j, key) {
        if (!strcmp(key, "name")) jstr(j, name, sizeof(name));
        else if (!strcmp(key, "browser_download_url")) jstr(j, url, sizeof(url));
        else if (!strcmp(key, "digest") && peek(j) == '"') jstr(j, digest, sizeof(digest));
        else if (!strcmp(key, "size")) size = jnum(j);
        else jskip(j, 1);
    }
    /* the release AppImage (never a personal build, which carries game pictures) */
    if (r->asset[0] || !ends_with(name, "-x86_64.AppImage") || strstr(name, "personal") || strchr(name, '/') ||
        strncmp(url, "https://github.com/", 19))
        return;
    snprintf(r->asset, sizeof(r->asset), "%s", name);
    snprintf(r->url, sizeof(r->url), "%s", url);
    r->size = size;
    if (!strncmp(digest, "sha256:", 7) && strlen(digest + 7) == 64)
        snprintf(r->sha256, sizeof(r->sha256), "%s", digest + 7);
}

/* Markdown into plain lines: headings and emphasis marks out, list items as bullets. */
static void plain_notes(const char *p, char *out, size_t n)
{
    size_t k = 0;
    int bol = 1, blank = 0;

    if (!n)
        return;
    while (*p && k + 5 < n) {
        if (*p == '\r') {
            p++;
            continue;
        }
        if (bol) {
            while (*p == ' ' || *p == '#')
                p++;
            if ((*p == '-' || *p == '*') && p[1] == ' ') {
                memcpy(out + k, "\xe2\x80\xa2 ", 4);
                k += 4;
                p += 2;
            }
            bol = 0;
            continue;
        }
        if (*p == ']' && p[1] == '(' && strchr(p, ')')) {  /* [text](link): the text */
            p = strchr(p, ')') + 1;
            continue;
        }
        if (*p == '[' || *p == '*' || *p == '`' || (*p == '_' && p[1] == '_')) {
            p += *p == '_' ? 2 : 1;   /* [ of a link too */
            continue;
        }
        if (*p == '\n') {
            bol = 1;
            if (k && out[k - 1] == '\n') {      /* one blank line at most */
                if (blank++) {
                    p++;
                    continue;
                }
            } else {
                blank = 0;
            }
        }
        out[k++] = *p++;
    }
    if (*p && k + 4 < n) {
        memcpy(out + k, "...", 3);
        k += 3;
    }
    while (k && (out[k - 1] == '\n' || out[k - 1] == ' '))
        k--;
    out[k] = 0;
}

static void nice_date(const char *iso, char *out, size_t n)
{
    static const char *const mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    int y, m, d;

    if (sscanf(iso, "%d-%d-%d", &y, &m, &d) == 3 && m >= 1 && m <= 12)
        snprintf(out, n, "%d %s %d", d, mon[m - 1], y);
    else
        out[0] = 0;
}

static int parse_releases(const char *text, size_t len, UpRelease *out, int max)
{
    J j = { text, text + len, 0 };
    int n = 0;

    if (!expect(&j, '['))
        return -1;
    if (peek(&j) == ']')
        return 0;
    for (;;) {
        UpRelease r;
        char key[32], date[32] = "", body[4000] = "";
        int draft = 0;

        memset(&r, 0, sizeof(r));
        FOR_MEMBERS(&j, key) {
            if (!strcmp(key, "tag_name")) jstr(&j, r.tag, sizeof(r.tag));
            else if (!strcmp(key, "prerelease")) r.prerelease = jbool(&j);
            else if (!strcmp(key, "draft")) draft = jbool(&j);
            else if (!strcmp(key, "published_at") && peek(&j) == '"') jstr(&j, date, sizeof(date));
            else if (!strcmp(key, "body") && peek(&j) == '"') jstr(&j, body, sizeof(body));
            else if (!strcmp(key, "assets") && expect(&j, '[')) {
                if (peek(&j) == ']')
                    j.p++;
                else
                    for (;;) {
                        asset(&j, &r);
                        if (j.err || peek(&j) != ',')
                            break;
                        j.p++;
                    }
                if (!j.err)
                    expect(&j, ']');
            } else jskip(&j, 1);
        }
        if (j.err)
            return -1;
        if (!draft && r.tag[0] && r.asset[0] && r.size > 0 && n < max) {
            snprintf(r.version, sizeof(r.version), "%s", r.tag[0] == 'v' ? r.tag + 1 : r.tag);
            nice_date(date, r.date, sizeof(r.date));
            plain_notes(body, r.notes, sizeof(r.notes));
            out[n++] = r;
        }
        if (peek(&j) == ',') {
            j.p++;
            continue;
        }
        return expect(&j, ']') ? n : -1;
    }
}

/* ---- curl ---- */

static void curl_argv(const char **a, int *n, const char *out, const char *url, int big)
{
    *n = 0;
    a[(*n)++] = curl_cmd;
    a[(*n)++] = "-q";                       /* no ~/.curlrc */
    a[(*n)++] = "--silent";
    a[(*n)++] = "--show-error";
    a[(*n)++] = "--fail";
    a[(*n)++] = "--location";
    a[(*n)++] = "--proto";
    a[(*n)++] = "=https";
    a[(*n)++] = "--connect-timeout";
    a[(*n)++] = "10";
    a[(*n)++] = "--retry";                  /* a dropped connection or slow name lookup */
    a[(*n)++] = "2";
    if (big) {                              /* give up on a stalled download, not a slow one */
        a[(*n)++] = "--speed-limit";
        a[(*n)++] = "2000";
        a[(*n)++] = "--speed-time";
        a[(*n)++] = "60";
    } else {
        a[(*n)++] = "--max-time";
        a[(*n)++] = "30";
        a[(*n)++] = "-H";
        a[(*n)++] = "Accept: application/vnd.github+json";
    }
    a[(*n)++] = "--user-agent";
    a[(*n)++] = USER_AGENT;
    if (cacert[0]) {
        a[(*n)++] = "--cacert";
        a[(*n)++] = cacert;
    }
    a[(*n)++] = "--output";
    a[(*n)++] = out;
    a[(*n)++] = url;
    a[*n] = NULL;
}

/* Runs curl until it ends or *cancel is set; its exit code (-1 cancelled). */
static int run_curl(const char *out, const char *url, int big, SDL_atomic_t *cancel)
{
    const char *a[32];
    char log[LP_PATH + 32];
    LpProc *p;
    int n, killed = 0, code;

    curl_argv(a, &n, out, url, big);
    snprintf(log, sizeof(log), "%s%cupdate.log", data, LP_SEP);
    if (!(p = lp_spawn(a, 0, 0, log)))
        return 127;
    while (lp_proc_running(p)) {
        if (cancel && SDL_AtomicGet(cancel) && !killed) {
            lp_proc_kill(p);
            killed = 1;
        }
        SDL_Delay(100);
    }
    code = lp_proc_wait(p);
    return killed ? -1 : code;
}

/* ---- the release list ---- */

static UpRelease rels[UP_MAX], fresh[UP_MAX];
static int nrels, nfresh;
static SDL_atomic_t check_state;
static char check_err[200];

static int rel_cmp(const void *a, const void *b)
{
    return up_version_cmp(((const UpRelease *)b)->version, ((const UpRelease *)a)->version);
}

static int check_worker(void *arg)
{
    char out[LP_PATH + 32];
    FILE *f;
    char *text = NULL;
    long len = 0;
    int code, n;

    (void)arg;
    lp_mkdirs(vdir);
    snprintf(out, sizeof(out), "%s%creleases.json", vdir, LP_SEP);
    lp_remove(out);
    code = run_curl(out, API_URL, 0, NULL);
    if (code != 0) {
        snprintf(check_err, sizeof(check_err), code == 127 ? "curl is missing, so updates cannot be checked."
                 : code == 22 ? "GitHub did not answer the request (try again later)."
                 : "No connection to GitHub.");
        SDL_AtomicSet(&check_state, UP_FAILED);
        return 0;
    }
    if ((f = fopen(out, "rb")) != NULL) {
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 0 && len < 16 << 20 && (text = malloc((size_t)len)) != NULL && fread(text, 1, (size_t)len, f) != (size_t)len) {
            free(text);
            text = NULL;
        }
        fclose(f);
    }
    n = text ? parse_releases(text, (size_t)len, fresh, UP_MAX) : -1;
    free(text);
    if (n < 0) {
        snprintf(check_err, sizeof(check_err), "GitHub's answer could not be read.");
        SDL_AtomicSet(&check_state, UP_FAILED);
        return 0;
    }
    qsort(fresh, (size_t)n, sizeof(fresh[0]), rel_cmp);
    nfresh = n;
    SDL_AtomicSet(&check_state, UP_DONE);
    return 0;
}

void up_check_start(void)
{
    SDL_Thread *t;

    if (SDL_AtomicGet(&check_state) == UP_BUSY)
        return;
    SDL_AtomicSet(&check_state, UP_BUSY);
    if ((t = SDL_CreateThread(check_worker, "update-check", NULL)) != NULL) {
        SDL_DetachThread(t);
    } else {
        snprintf(check_err, sizeof(check_err), "Could not start the check.");
        SDL_AtomicSet(&check_state, UP_FAILED);
    }
}

int up_check_state(void)
{
    int s = SDL_AtomicGet(&check_state);

    if (s == UP_DONE && nfresh >= 0) {      /* hand the new list to the window's thread */
        memcpy(rels, fresh, sizeof(rels));
        nrels = nfresh;
        nfresh = -1;
    }
    return s;
}

const char *up_check_error(void) { return check_err; }

int up_releases(const UpRelease **out)
{
    up_check_state();
    *out = rels;
    return nrels;
}

const UpRelease *up_newer(int with_tests)
{
    const UpRelease *r;
    int n = up_releases(&r);

    for (int i = 0; i < n; i++)
        if (with_tests || !r[i].prerelease)
            return up_version_cmp(r[i].version, my_version) > 0 ? &r[i] : NULL;
    return NULL;
}

/* ---- downloading ---- */

static UpRelease dl_rel;
static SDL_atomic_t dl_state, dl_cancel;
static char dl_msg[300], dl_partial[LP_PATH + 200];

static int download_worker(void *arg)
{
    char sha[65], final[LP_PATH + 200];
    int code;

    (void)arg;
    lp_remove(dl_partial);
    code = run_curl(dl_partial, dl_rel.url, 1, &dl_cancel);
    if (code != 0) {
        lp_remove(dl_partial);
        snprintf(dl_msg, sizeof(dl_msg), "%s", code < 0 ? "Download cancelled."
                 : code == 127 ? "curl is missing, so nothing can be downloaded."
                 : "The download did not finish (no connection, or GitHub stopped it). Nothing was changed.");
        SDL_AtomicSet(&dl_state, UP_FAILED);
        return 0;
    }
    snprintf(dl_msg, sizeof(dl_msg), "Checking the download\xe2\x80\xa6");
    if (lp_filesize(dl_partial) != dl_rel.size) {
        lp_remove(dl_partial);
        snprintf(dl_msg, sizeof(dl_msg), "The downloaded file has the wrong size, so it was deleted. Nothing was changed.");
        SDL_AtomicSet(&dl_state, UP_FAILED);
        return 0;
    }
    if (file_sha(dl_partial, sha) != 0 || (dl_rel.sha256[0] && strcmp(sha, dl_rel.sha256))) {
        lp_remove(dl_partial);
        snprintf(dl_msg, sizeof(dl_msg), "The downloaded file failed its checksum, so it was deleted. Nothing was changed.");
        SDL_AtomicSet(&dl_state, UP_FAILED);
        return 0;
    }
    if (!is_appimage(dl_partial)) {
        lp_remove(dl_partial);
        snprintf(dl_msg, sizeof(dl_msg), "The downloaded file is not an AppImage, so it was deleted.");
        SDL_AtomicSet(&dl_state, UP_FAILED);
        return 0;
    }
#ifndef _WIN32
    chmod(dl_partial, 0755);
#endif
    vpath(final, sizeof(final), dl_rel.asset, NULL);
    write_sha(dl_rel.asset, sha);
    if (lp_replace(dl_partial, final) != 0) {
        lp_remove(dl_partial);
        snprintf(dl_msg, sizeof(dl_msg), "The download could not be stored in %s.", vdir);
        SDL_AtomicSet(&dl_state, UP_FAILED);
        return 0;
    }
    prune();
    snprintf(dl_msg, sizeof(dl_msg), "Version %s is downloaded and checked.", dl_rel.version);
    SDL_AtomicSet(&dl_state, UP_DONE);
    return 0;
}

int up_download_start(const UpRelease *r)
{
    SDL_Thread *t;

    if (SDL_AtomicGet(&dl_state) == UP_BUSY)
        return -1;
    dl_rel = *r;
    if (lp_mkdirs(vdir) != 0) {
        snprintf(dl_msg, sizeof(dl_msg), "Cannot create %s.", vdir);
        SDL_AtomicSet(&dl_state, UP_FAILED);
        return -1;
    }
    vpath(dl_partial, sizeof(dl_partial), r->asset, ".partial");
    dl_msg[0] = 0;
    SDL_AtomicSet(&dl_cancel, 0);
    SDL_AtomicSet(&dl_state, UP_BUSY);
    if (!(t = SDL_CreateThread(download_worker, "update-download", NULL))) {
        snprintf(dl_msg, sizeof(dl_msg), "Could not start the download.");
        SDL_AtomicSet(&dl_state, UP_FAILED);
        return -1;
    }
    SDL_DetachThread(t);
    return 0;
}

void up_download_status(UpDownload *s)
{
    s->state = SDL_AtomicGet(&dl_state);
    s->total = dl_rel.size;
    s->done = s->state == UP_BUSY ? lp_filesize(dl_partial) : s->state == UP_DONE ? dl_rel.size : 0;
    if (s->done < 0)
        s->done = 0;
    snprintf(s->msg, sizeof(s->msg), "%s", dl_msg);
}

void up_download_cancel(void) { SDL_AtomicSet(&dl_cancel, 1); }

void up_download_forget(void)
{
    if (SDL_AtomicGet(&dl_state) != UP_BUSY)
        SDL_AtomicSet(&dl_state, UP_IDLE);
}

/* ---- switching ---- */

const char *up_active(void) { return active; }

void up_set_keep(const char *asset) { snprintf(keep_also, sizeof(keep_also), "%s", asset ? asset : ""); }

const char *up_path(const char *asset)
{
    static char p[LP_PATH + 200];

    vpath(p, sizeof(p), asset, NULL);
    return p;
}

int up_runnable(const char *asset)
{
    return asset[0] && !strchr(asset, LP_SEP) && is_appimage(up_path(asset));
}

void up_asset_version(const char *asset, char *out, size_t n)
{
    const char *p = asset, *pre = "Xenosaga-Trilogy-", *suf = "-x86_64.AppImage", *dash;
    size_t len;

    if (!strncmp(p, pre, strlen(pre)))
        p += strlen(pre);
    len = strlen(p);
    if (len > strlen(suf) && !strcmp(p + len - strlen(suf), suf))
        len -= strlen(suf);
    snprintf(out, n, "%.*s", (int)len, p);
    /* the commit at the end (7 or more hex digits) is not part of the version */
    if ((dash = strrchr(out, '-')) != NULL && strlen(dash + 1) >= 7 && strspn(dash + 1, "0123456789abcdef") == strlen(dash + 1))
        out[dash - out] = 0;
}

int up_activate(const char *asset, char *msg, size_t n)
{
    char src[LP_PATH + 200], tmp[LP_PATH + 200], dir[LP_PATH], want[65], got[65], *slash;

    if (!appimage[0]) {
        snprintf(msg, n, "The launcher was not started from the AppImage, so there is nothing to switch.");
        return -1;
    }
    if (!strcmp(asset, active)) {
        snprintf(msg, n, "That version is already the one in use.");
        return -1;
    }
    snprintf(dir, sizeof(dir), "%s", appimage);
    slash = strrchr(dir, LP_SEP);
    if (slash)
        *slash = 0;
    if (!lp_writable_dir(dir)) {
        snprintf(msg, n, "The folder of the AppImage (%s) cannot be written to, so it cannot be replaced.", dir);
        return -1;
    }
    vpath(src, sizeof(src), asset, NULL);
    if (!lp_isfile(src) || !is_appimage(src)) {
        snprintf(msg, n, "That version is not on this computer (any more).");
        return -1;
    }
    lp_mkdirs(vdir);
    /* keep the one in use first (once: after a switch it is a kept copy already) */
    if (!strcmp(active, my_asset)) {
        char keep[LP_PATH + 200], part[LP_PATH + 200], sha[65];

        vpath(keep, sizeof(keep), my_asset, NULL);
        if (!lp_isfile(keep)) {
            vpath(part, sizeof(part), my_asset, ".partial");
            if (copy_file(appimage, part, sha) != 0 || lp_replace(part, keep) != 0) {
                lp_remove(part);
                snprintf(msg, n, "Could not keep a copy of the version in use (disk full?), so nothing was changed.");
                return -1;
            }
            write_sha(my_asset, sha);
        }
        touch(keep);
    }
    /* the new one goes next to the AppImage first, then is renamed over it */
    snprintf(tmp, sizeof(tmp), "%s%c.%s.switching", dir, LP_SEP, asset);
    if (copy_file(src, tmp, got) != 0) {
        snprintf(msg, n, "Could not write next to the AppImage (disk full?), so nothing was changed.");
        return -1;
    }
    if (read_sha(asset, want) && strcmp(want, got)) {
        lp_remove(tmp);
        lp_remove(src);
        snprintf(msg, n, "The kept copy of that version was damaged, so it was deleted. Download it again.");
        return -1;
    }
    if (!is_appimage(tmp) || lp_replace(tmp, appimage) != 0) {
        lp_remove(tmp);
        snprintf(msg, n, "Could not replace the AppImage, so nothing was changed.");
        return -1;
    }
    touch(src);
    snprintf(active, sizeof(active), "%s", asset);
    prune();
    snprintf(msg, n, "Done. The new version starts the next time the launcher opens.");
    return 0;
}

/* ---- setup ---- */

const char *up_version(void) { return my_version; }
const char *up_appimage(void) { return appimage; }

void up_init(const char *data_dir, const char *curl, const char *appimage_path, const char *version, const char *asset)
{
    static const char *const certs[] = {
        "/etc/ssl/certs/ca-certificates.crt",       /* Debian, Ubuntu, Pop!_OS, Arch, SteamOS */
        "/etc/pki/tls/certs/ca-bundle.crt",         /* Fedora */
        "/etc/ssl/ca-bundle.pem",                   /* openSUSE */
        "/etc/ssl/cert.pem",                        /* Alpine, Void */
    };
    const char *e = getenv("SSL_CERT_FILE");

    snprintf(data, sizeof(data), "%s", data_dir);
    snprintf(vdir, sizeof(vdir), "%s%cversions", data_dir, LP_SEP);
    snprintf(curl_cmd, sizeof(curl_cmd), "%s", curl && *curl ? curl : "curl");
    snprintf(appimage, sizeof(appimage), "%s", appimage_path && lp_isfile(appimage_path) ? appimage_path : "");
    snprintf(my_version, sizeof(my_version), "%s", version);
    snprintf(my_asset, sizeof(my_asset), "%s", asset);
    snprintf(active, sizeof(active), "%s", asset);
    nfresh = -1;
    cacert[0] = 0;
    if (e && *e && lp_isfile(e))
        snprintf(cacert, sizeof(cacert), "%s", e);
    for (size_t i = 0; !cacert[0] && i < sizeof(certs) / sizeof(certs[0]); i++)
        if (lp_isfile(certs[i]))
            snprintf(cacert, sizeof(cacert), "%s", certs[i]);
}
