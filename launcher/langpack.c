/*
 * Language packs: finds them and turns one into translated game files.
 *
 * A pack (agent2translate's `a2t pack`, format "a2t-langpack" version 1) is a
 * folder:
 *   language.json   game, disc, language, name, version, authors, and per
 *                   changed archive file its path, patch, and size + CRC32
 *                   of the original and the result
 *   strings.json    program texts for the game itself (menus, items)
 *   files/...bps    one BPS patch per archive file (scripts, U.M.N., fonts)
 *   ps2/...bps      patches for the PS2 program files (not used here)
 * It holds no game data: every byte the original has comes from the player's
 * disc. The launcher writes the results into a folder of loose files that the
 * game reads before the disc (XENO_PC_LANG_DIR).
 *
 * Packs come from anyone, so everything in them is checked: paths must name
 * a file on the disc (and are written under the disc's own name, inside the
 * output folder), sizes and CRCs must match, and BPS checks its own CRCs.
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "launcher.h"

/* ---- CRC32 (zlib's) ---- */

uint32_t lp_crc32(const uint8_t *p, size_t n)
{
    static uint32_t table[256];
    uint32_t c = 0xFFFFFFFFu;

    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t k = i;

            for (int j = 0; j < 8; j++)
                k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1;
            table[i] = k;
        }
    while (n--)
        c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ---- BPS ---- */

static int bps_num(const uint8_t *p, size_t end, size_t *pos, uint64_t *out)
{
    uint64_t v = 0, shift = 1;

    while (*pos < end) {
        uint8_t x = p[(*pos)++];

        v += (x & 0x7F) * shift;
        if (x & 0x80) {
            *out = v;
            return 0;
        }
        if (shift > (1ull << 56))
            return -1;
        shift <<= 7;
        v += shift;
    }
    return -1;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int bps_apply(const uint8_t *src, size_t src_n, const uint8_t *patch, size_t patch_n, uint8_t **out,
              size_t *out_n, char *err, size_t errsize)
{
    size_t pos = 4, end, outpos = 0;
    uint64_t ss, ts, ms, srel = 0, trel = 0;
    uint8_t *t;

    *out = NULL;
    if (patch_n < 4 + 3 + 12 || memcmp(patch, "BPS1", 4) != 0) {
        snprintf(err, errsize, "not a BPS patch");
        return -1;
    }
    end = patch_n - 12;
    if (lp_crc32(patch, patch_n - 4) != rd32(patch + patch_n - 4)) {
        snprintf(err, errsize, "the patch is damaged (CRC)");
        return -1;
    }
    if (bps_num(patch, end, &pos, &ss) || bps_num(patch, end, &pos, &ts) || bps_num(patch, end, &pos, &ms) ||
        ms > end - pos) {
        snprintf(err, errsize, "the patch is damaged (header)");
        return -1;
    }
    pos += ms;
    if (ss != src_n || lp_crc32(src, src_n) != rd32(patch + end)) {
        snprintf(err, errsize, "the disc's file is not the one the patch was made for");
        return -1;
    }
    if (ts > (256u << 20) || !(t = malloc(ts ? ts : 1))) {
        snprintf(err, errsize, "out of memory");
        return -1;
    }
    while (pos < end) {
        uint64_t d, len, off;
        int cmd;

        if (bps_num(patch, end, &pos, &d))
            goto bad;
        cmd = d & 3;
        len = (d >> 2) + 1;
        if (len > ts - outpos)
            goto bad;
        switch (cmd) {
        case 0:                 /* SourceRead: the same place in the original */
            if (outpos + len > src_n)
                goto bad;
            memcpy(t + outpos, src + outpos, len);
            break;
        case 1:                 /* TargetRead: new bytes from the patch */
            if (len > end - pos)
                goto bad;
            memcpy(t + outpos, patch + pos, len);
            pos += len;
            break;
        case 2:                 /* SourceCopy: another place in the original */
        case 3:                 /* TargetCopy: earlier output */
            if (bps_num(patch, end, &pos, &off))
                goto bad;
            {
                uint64_t *rel = cmd == 2 ? &srel : &trel;
                int64_t delta = (int64_t)(off >> 1) * (off & 1 ? -1 : 1);

                *rel += delta;
                if (cmd == 2) {
                    if (*rel > src_n || len > src_n - *rel)
                        goto bad;
                    memcpy(t + outpos, src + *rel, len);
                } else {
                    if (*rel >= outpos)
                        goto bad;
                    for (uint64_t i = 0; i < len; i++)      /* may overlap: byte by byte */
                        t[outpos + i] = t[*rel + i];
                }
                *rel += len;
            }
            break;
        }
        outpos += len;
    }
    if (outpos != ts || lp_crc32(t, ts) != rd32(patch + end + 4)) {
        free(t);
        snprintf(err, errsize, "the patched file is wrong (CRC)");
        return -1;
    }
    *out = t;
    *out_n = ts;
    return 0;
bad:
    free(t);
    snprintf(err, errsize, "the patch is damaged");
    return -1;
}

/* ---- a small JSON reader (language.json) ---- */

enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };

typedef struct J {
    int type;
    double num;
    char *str, *key;
    struct J *kid, *next;
} J;

static void jfree(J *j)
{
    while (j) {
        J *n = j->next;

        jfree(j->kid);
        free(j->str);
        free(j->key);
        free(j);
        j = n;
    }
}

static void jws(const char **p)
{
    while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r')
        (*p)++;
}

static void put_utf8(char *o, size_t *k, unsigned cp)
{
    if (cp < 0x80)
        o[(*k)++] = (char)cp;
    else if (cp < 0x800) {
        o[(*k)++] = (char)(0xC0 | cp >> 6);
        o[(*k)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        o[(*k)++] = (char)(0xE0 | cp >> 12);
        o[(*k)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[(*k)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        o[(*k)++] = (char)(0xF0 | cp >> 18);
        o[(*k)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        o[(*k)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[(*k)++] = (char)(0x80 | (cp & 0x3F));
    }
}

static int hex4(const char *s, unsigned *out)
{
    unsigned v = 0;

    for (int i = 0; i < 4; i++) {
        int c = s[i];

        v <<= 4;
        if (c >= '0' && c <= '9')
            v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            v |= (unsigned)(c - 'A' + 10);
        else
            return -1;
    }
    *out = v;
    return 0;
}

static char *jstring(const char **p)
{
    const char *s = *p + 1;
    size_t n = 0, k = 0;
    char *o;

    while (s[n] && s[n] != '"')
        n += s[n] == '\\' && s[n + 1] ? 2 : 1;
    if (s[n] != '"' || !(o = malloc(n + 1)))
        return NULL;
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '\\') {
            o[k++] = s[i];
            continue;
        }
        switch (s[++i]) {
        case 'n': o[k++] = '\n'; break;
        case 't': o[k++] = '\t'; break;
        case 'r': o[k++] = '\r'; break;
        case 'b': o[k++] = '\b'; break;
        case 'f': o[k++] = '\f'; break;
        case 'u': {
            unsigned cp, lo;

            /* The reader stores strings without a separate length. */
            if (i + 4 >= n || hex4(s + i + 1, &cp) || !cp) {
                free(o);
                return NULL;
            }
            i += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < n && s[i + 1] == '\\' && s[i + 2] == 'u' &&
                !hex4(s + i + 3, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
            }
            put_utf8(o, &k, cp);    /* never longer than the 6+ escape bytes it replaces */
            break;
        }
        default: o[k++] = s[i]; break;
        }
    }
    o[k] = 0;
    *p = s + n + 1;
    return o;
}

static J *jvalue(const char **p, int depth)
{
    J *j;

    jws(p);
    if (depth > 32 || !(j = calloc(1, sizeof(J))))
        return NULL;
    if (**p == '{' || **p == '[') {
        int obj = **p == '{';
        J **tail = &j->kid;

        j->type = obj ? J_OBJ : J_ARR;
        (*p)++;
        jws(p);
        if (**p == (obj ? '}' : ']')) {
            (*p)++;
            return j;
        }
        for (;;) {
            char *key = NULL;
            J *v;

            jws(p);
            if (obj) {
                if (**p != '"' || !(key = jstring(p)))
                    goto bad;
                jws(p);
                if (**p != ':') {
                    free(key);
                    goto bad;
                }
                (*p)++;
            }
            if (!(v = jvalue(p, depth + 1))) {
                free(key);
                goto bad;
            }
            v->key = key;
            *tail = v;
            tail = &v->next;
            jws(p);
            if (**p == ',') {
                (*p)++;
                continue;
            }
            if (**p == (obj ? '}' : ']')) {
                (*p)++;
                return j;
            }
            goto bad;
        }
    }
    if (**p == '"') {
        j->type = J_STR;
        if (!(j->str = jstring(p)))
            goto bad;
        return j;
    }
    if (!strncmp(*p, "true", 4) || !strncmp(*p, "false", 5)) {
        j->type = J_BOOL;
        j->num = **p == 't';
        *p += j->num ? 4 : 5;
        return j;
    }
    if (!strncmp(*p, "null", 4)) {
        *p += 4;
        return j;
    }
    {
        char *e;

        j->num = strtod(*p, &e);
        if (e == *p)
            goto bad;
        j->type = J_NUM;
        *p = e;
        return j;
    }
bad:
    jfree(j);
    return NULL;
}

static const J *jget(const J *o, const char *key)
{
    if (!o || o->type != J_OBJ)
        return NULL;
    for (const J *k = o->kid; k; k = k->next)
        if (k->key && !strcmp(k->key, key))
            return k;
    return NULL;
}

static const char *jstr(const J *o, const char *key)
{
    const J *v = jget(o, key);

    return v && v->type == J_STR ? v->str : NULL;
}

static double jnum(const J *o, const char *key, double def)
{
    const J *v = jget(o, key);

    return v && v->type == J_NUM ? v->num : def;
}

static uint8_t *read_all(const char *path, size_t *n, size_t max)
{
    long long size = lp_filesize(path);
    FILE *f;
    uint8_t *b;

    if (size < 0 || !(f = fopen(path, "rb")))
        return NULL;
    if (size < 0 || (unsigned long long)size > max || !(b = malloc((size_t)size + 1))) {
        fclose(f);
        return NULL;
    }
    if (fread(b, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(b);
        return NULL;
    }
    fclose(f);
    b[size] = 0;
    *n = (size_t)size;
    return b;
}

/* language.json of a pack folder, NULL when it is none (or another format). */
static J *read_manifest(const char *dir, uint32_t *crc)
{
    char p[LP_PATH + 32];
    size_t n;
    uint8_t *b;
    const char *s;
    J *j;

    snprintf(p, sizeof(p), "%s%clanguage.json", dir, LP_SEP);
    if (!(b = read_all(p, &n, 4u << 20)))
        return NULL;
    s = (const char *)b;
    j = jvalue(&s, 0);
    if (crc)
        *crc = lp_crc32(b, n);
    free(b);
    if (j && (!jstr(j, "format") || strcmp(jstr(j, "format"), "a2t-langpack") ||
              jnum(j, "format_version", 0) < 1 || jnum(j, "format_version", 0) >= 2)) {
        jfree(j);
        j = NULL;
    }
    return j;
}

static void copy_str(char *dst, size_t n, const char *s)
{
    size_t k = 0;

    for (; s && *s && k < n - 1; s++)       /* printable only: it is shown in the window */
        if ((unsigned char)*s >= 0x20)
            dst[k++] = *s;
    dst[k] = 0;
}

int langpack_valid_code(const char *code)
{
    if (!code || !*code)
        return 0;
    for (size_t i = 0; code[i]; i++) {
        unsigned char c = code[i];

        if (i >= LP_LANG_CODE_SIZE - 1 ||
            !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return 0;
    }
    return 1;
}

int langpack_scan(const char *const *dirs, int ndirs, const char *game, const char *disc, LangPack **out)
{
    LangPack *v = NULL;
    int n = 0, cap = 0;

    for (int d = 0; d < ndirs; d++) {
        LpDirEnt *e;
        int m;

        if (!dirs[d] || !dirs[d][0] || (m = lp_list_dir(dirs[d], &e)) <= 0)
            continue;
        for (int i = 0; i < m; i++) {
            char dir[LP_PATH];
            J *j;
            const J *a;
            const char *lang;
            int dup = 0;

            if (!e[i].is_dir || e[i].name[0] == '.')
                continue;
            snprintf(dir, sizeof(dir), "%s%c%s", dirs[d], LP_SEP, e[i].name);
            if (!(j = read_manifest(dir, NULL)))
                continue;
            lang = jstr(j, "lang");
            if (!langpack_valid_code(lang) || !jstr(j, "game") || strcmp(jstr(j, "game"), game) ||
                (disc && jstr(j, "disc") && strcmp(jstr(j, "disc"), disc))) {
                jfree(j);
                continue;
            }
            for (int k = 0; k < n; k++)
                dup |= !strcmp(v[k].lang, lang);
            if (dup || (n == cap && !(v = realloc(v, (size_t)(cap = cap ? cap * 2 : 8) * sizeof(*v))))) {
                jfree(j);
                if (!v)
                    n = cap = 0;
                continue;
            }
            memset(&v[n], 0, sizeof(v[n]));
            snprintf(v[n].dir, sizeof(v[n].dir), "%s", dir);
            copy_str(v[n].game, sizeof(v[n].game), game);
            copy_str(v[n].disc, sizeof(v[n].disc), jstr(j, "disc"));
            strcpy(v[n].lang, lang);
            copy_str(v[n].name, sizeof(v[n].name), jstr(j, "name") ? jstr(j, "name") : lang);
            copy_str(v[n].version, sizeof(v[n].version), jstr(j, "version"));
            if ((a = jget(j, "authors")) && a->type == J_ARR) {
                size_t k = 0;

                for (const J *x = a->kid; x; x = x->next)
                    if (x->type == J_STR && k + 3 < sizeof(v[n].authors))
                        k += (size_t)snprintf(v[n].authors + k, sizeof(v[n].authors) - k, "%s%s", k ? ", " : "",
                                              x->str);
                copy_str(v[n].authors, sizeof(v[n].authors), v[n].authors);
            }
            a = jget(j, "units");
            v[n].translated = (int)jnum(a, "translated", 0);
            v[n].total = (int)jnum(a, "total", 0);
            if ((a = jget(j, "files")) && a->type == J_ARR)
                for (const J *x = a->kid; x; x = x->next)
                    v[n].nfiles++;
            n++;
            jfree(j);
        }
        free(e);
    }
    *out = v;
    return n;
}

/* A relative path inside a pack: no absolute paths, drive letters or "..". */
static int safe_rel(const char *p)
{
    const char *c = p;

    if (!p || !*p || *p == '/' || *p == '\\' || strchr(p, ':'))
        return 0;
    while (*c) {
        const char *e = c;

        while (*e && *e != '/' && *e != '\\')
            e++;
        if ((e - c == 2 && c[0] == '.' && c[1] == '.') || e == c)
            return 0;
        c = *e ? e + 1 : e;
    }
    return 1;
}

static int rm_tree(const char *dir)
{
    LpDirEnt *e;
    char p[LP_PATH];
    size_t len = strlen(dir);
    int n, rc = 0;

    /* A trailing slash can make the OS follow a directory link. */
    while (len && (dir[len - 1] == LP_SEP || dir[len - 1] == '/'))
        len--;
    if (!len || len >= sizeof(p))
        return -1;
    if (dir[len]) {
#ifdef _WIN32
        if (len == 2 && dir[1] == ':')
            return -1;
#endif
        memcpy(p, dir, len);
        p[len] = 0;
        return rm_tree(p);
    }
    switch (lp_path_kind(dir)) {
    case LP_PATH_MISSING: return 0;
    case LP_PATH_LINK: return lp_remove(dir);
    case LP_PATH_DIR_LINK: return lp_rmdir(dir);
    case LP_PATH_DIR: break;
    default: return -1;
    }
    if ((n = lp_list_dir_all(dir, &e)) < 0)
        return -1;

    for (int i = 0; i < n; i++) {
        if ((size_t)snprintf(p, sizeof(p), "%s%c%s", dir, LP_SEP, e[i].name) >= sizeof(p))
            rc = -1;
        else if (e[i].is_link)
            rc |= e[i].is_dir ? lp_rmdir(p) : lp_remove(p);
        else if (e[i].is_dir)
            rc |= rm_tree(p);
        else
            rc |= lp_remove(p);
    }
    free(e);
    return rc ? -1 : lp_rmdir(dir);
}

static void stamp_text(char *o, size_t n, const LangPack *p, Disc *d, uint32_t crc)
{
    long long size = lp_filesize(d->path);

    snprintf(o, n, "a2t-langpack 1\ndisc=%s\ndisc_size=%lld\npack=%s\nversion=%s\nmanifest=%08x\n", d->path, size,
             p->dir, p->version, crc);
}

int langpack_apply(const LangPack *p, Disc *d, const char *out_dir,
                   void (*progress)(void *ctx, int done, int total), void *ctx, char *err, size_t errsize)
{
    char stamp[LP_PATH * 2 + 200], tmp[LP_PATH], sp[LP_PATH + 32], old[sizeof(stamp)];
    uint32_t crc = 0;
    J *j;
    const J *files;
    DiscArcFile *arc = NULL;
    int narc, total = 0, done = 0, rc = -1;
    FILE *f;

    if (!(j = read_manifest(p->dir, &crc))) {
        snprintf(err, errsize, "%s: language.json is missing or not a language pack.", p->dir);
        return -1;
    }
    stamp_text(stamp, sizeof(stamp), p, d, crc);
    snprintf(sp, sizeof(sp), "%s%c.source", out_dir, LP_SEP);
    if (lp_path_kind(out_dir) == LP_PATH_DIR && (f = fopen(sp, "rb"))) {
        size_t n = fread(old, 1, sizeof(old) - 1, f);

        old[n] = 0;
        fclose(f);
        if (!strcmp(old, stamp)) {
            jfree(j);
            return 0;           /* made from this pack and this disc before */
        }
    }
    files = jget(j, "files");
    if (!files || files->type != J_ARR) {
        snprintf(err, errsize, "%s: language.json lists no files.", p->dir);
        goto out;
    }
    for (const J *x = files->kid; x; x = x->next)
        total++;
    if ((narc = disc_archive_files(d, &arc)) <= 0) {
        snprintf(err, errsize, "The disc's archive directory could not be read.");
        goto out;
    }
    if ((size_t)snprintf(tmp, sizeof(tmp), "%s.new", out_dir) >= sizeof(tmp)) {
        snprintf(err, errsize, "The language pack output path is too long.");
        goto out;
    }
    if (rm_tree(tmp) != 0) {
        snprintf(err, errsize, "Cannot remove %s", tmp);
        goto out;
    }
    if (lp_mkdirs(tmp) != 0) {
        snprintf(err, errsize, "Cannot create %s", tmp);
        goto out;
    }
    for (const J *x = files->kid; x; x = x->next, done++) {
        const char *path = jstr(x, "path"), *patch = jstr(x, "patch");
        const char *scrc = jstr(x, "source_crc32"), *tcrc = jstr(x, "target_crc32");
        const DiscArcFile *af;
        uint8_t *src = NULL, *pb = NULL, *res = NULL;
        size_t pn = 0, rn = 0;
        char pp[LP_PATH + 200], op[LP_PATH + 200], why[120];

        if (progress)
            progress(ctx, done, total);
        if (!path || !patch || !scrc || !tcrc || !safe_rel(patch)) {
            snprintf(err, errsize, "language.json has a broken file entry.");
            goto fail;
        }
        if (!(af = disc_find_file(arc, narc, path)) || af->packed || !safe_rel(af->path)) {
            snprintf(err, errsize, "%s: not on this disc (or packed).", path);
            goto fail;
        }
        if ((double)af->size != jnum(x, "source_size", -1) || !(src = malloc(af->size ? af->size : 1)) ||
            disc_read(d, af->offset, src, af->size) != 0 || strtoul(scrc, NULL, 16) != lp_crc32(src, af->size)) {
            free(src);
            snprintf(err, errsize, "%s: the disc's file differs from the one the pack was made for "
                     "(another disc or version?).", path);
            goto fail;
        }
        snprintf(pp, sizeof(pp), "%s%c%s", p->dir, LP_SEP, patch);
        if (!(pb = read_all(pp, &pn, 64u << 20))) {
            free(src);
            snprintf(err, errsize, "%s is missing from the pack.", patch);
            goto fail;
        }
        if (bps_apply(src, af->size, pb, pn, &res, &rn, why, sizeof(why)) != 0 ||
            strtoul(tcrc, NULL, 16) != lp_crc32(res, rn)) {
            snprintf(err, errsize, "%s: %s.", path, res ? "the result is not the one the pack expects" : why);
            free(src);
            free(pb);
            free(res);
            goto fail;
        }
        free(src);
        free(pb);
        {   /* out under the disc's own name, \ -> the folder separator */
            int k = snprintf(op, sizeof(op), "%s%c", tmp, LP_SEP);
            char *slash;

            for (const char *c = af->path; *c && k < (int)sizeof(op) - 1; c++)
                op[k++] = *c == '\\' || *c == '/' ? LP_SEP : *c;
            op[k] = 0;
            if ((slash = strrchr(op, LP_SEP)) && slash > op + strlen(tmp)) {
                *slash = 0;
                lp_mkdirs(op);
                *slash = LP_SEP;
            }
        }
        if (!(f = fopen(op, "wb")) || fwrite(res, 1, rn, f) != rn) {
            if (f)
                fclose(f);
            free(res);
            snprintf(err, errsize, "Could not write %s (disk full?)", op);
            goto fail;
        }
        free(res);
        if (fclose(f) != 0) {
            snprintf(err, errsize, "Could not write %s (disk full?)", op);
            goto fail;
        }
    }
    snprintf(sp, sizeof(sp), "%s%c.source", tmp, LP_SEP);
    if (!(f = fopen(sp, "wb")) || fputs(stamp, f) < 0 || fclose(f) != 0) {
        snprintf(err, errsize, "Could not write %s", sp);
        goto fail;
    }
    if (rm_tree(out_dir) != 0) {
        snprintf(err, errsize, "Cannot remove %s", out_dir);
        goto fail;
    }
    if (lp_replace(tmp, out_dir) != 0) {
        snprintf(err, errsize, "Could not rename %s", tmp);
        goto fail;
    }
    if (progress)
        progress(ctx, total, total);
    rc = 0;
    goto out;
fail:
    rm_tree(tmp);
out:
    free(arc);
    jfree(j);
    return rc;
}
