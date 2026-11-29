/*
 * Saves from PCSX2 memory cards into the port's memory card 1 (mcimport.h).
 *
 * The cards are only ever opened for reading. A save is first written into a
 * scratch folder next to memcard0, read back and compared with the card, and
 * only then moved into memcard0 in one rename, so a failure half-way (full
 * disk, a damaged card) never leaves half a save where the games look. An
 * existing save folder is never overwritten here; the launcher asks first and
 * moves the old one aside itself.
 *
 * PS2 card layout (the format PCSX2 file cards use): a superblock at page 0
 * ("Sony PS2 Memory Card Format "), clusters of 2 pages of 512 bytes, each
 * page followed by 16 ECC bytes in a raw dump; a FAT reached through the
 * superblock's indirect cluster list; directories of 512-byte entries.
 */
#include "mcimport.h"
#include "launcher.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define mc_rmdir _rmdir
#else
#include <unistd.h>
#define mc_rmdir rmdir
#endif

#define MAX_SAVES 512
#define MAX_FILES 64            /* per save; a real save has 3-10 */
#define MAX_FILE (16u << 20)    /* no PS2 save file comes near this */

typedef struct McFile {
    char name[33];
    uint32_t size;
    uint32_t cluster;           /* file cards: first cluster (relative to alloc_offset) */
    uint64_t offset;            /* .psu: where the data starts */
} McFile;

typedef struct McSaveIn {
    int first, count;           /* into card->files */
} McSaveIn;

struct McCard {
    int kind;
    char path[LP_PATH];
    FILE *f;
    /* file cards */
    uint32_t page_len, ppc, clusters, alloc_offset, rootdir, ifc[32];
    uint32_t raw_page, cluster_size;
    uint8_t *cbuf;              /* one cluster */
    uint32_t cache_id[2];
    uint8_t *cache[2];
    /* every card */
    McSave saves[MAX_SAVES];
    McSaveIn in[MAX_SAVES];
    int nsaves;
    McFile *files;
    int nfiles, cap;
};

static void set_err(char *err, size_t n, const char *msg)
{
    if (err && n)
        snprintf(err, n, "%s", msg);
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* A name that is safe as one path component (cards can be damaged or made up). */
static int safe_name(const char *s)
{
    if (!s[0] || !strcmp(s, ".") || !strcmp(s, ".."))
        return 0;
    for (; *s; s++)
        if (*s == '/' || *s == '\\' || *s == ':' || (unsigned char)*s < 32 || *s == '*' || *s == '?' || *s == '"' ||
            *s == '<' || *s == '>' || *s == '|')
            return 0;
    return 1;
}

int mc_game_of(const char *dir)
{
    if (!strncmp(dir, "BASLUS-20469", 12))
        return 0;
    if (!strncmp(dir, "BASLUS-20892", 12) || !strncmp(dir, "BASLUS-21133", 12))
        return 1;
    if (!strncmp(dir, "BASLUS-21389", 12) || !strncmp(dir, "BASLUS-21417", 12))
        return 2;
    return -1;
}

/* ---- dates ---- */

static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* A PS2 directory entry time: sec, min, hour, day, month, year; Japan time. */
static int64_t ps2_time(const uint8_t *t)
{
    int y = rd16(t + 6), mo = t[5], d = t[4];

    if (y < 1990 || y > 2200 || mo < 1 || mo > 12 || d < 1 || d > 31)
        return 0;
    return days_from_civil(y, mo, d) * 86400 + t[3] * 3600 + t[2] * 60 + t[1] - 9 * 3600;
}

/* ---- adding saves ---- */

static McFile *add_file(McCard *c)
{
    if (c->nfiles == c->cap) {
        int ncap = c->cap ? c->cap * 2 : 64;
        McFile *nf = realloc(c->files, (size_t)ncap * sizeof(McFile));

        if (!nf)
            return NULL;
        c->files = nf;
        c->cap = ncap;
    }
    memset(&c->files[c->nfiles], 0, sizeof(McFile));
    return &c->files[c->nfiles++];
}

static int read_file(McCard *c, int save, int k, uint8_t *out);

/* icon.sys: the title is Shift-JIS at 0xC0 (68 bytes), the second line
 * starting at the byte offset stored at 0x06. Full-width ASCII is the norm. */
static void title_from_icon(McCard *c, int s)
{
    static const char punct[][2] = {
        { 0x40, ' ' }, { 0x43, ',' }, { 0x44, '.' }, { 0x46, ':' }, { 0x47, ';' }, { 0x48, '?' }, { 0x49, '!' },
        { 0x5b, '-' }, { 0x5e, '/' }, { 0x60, '~' }, { 0x65, '\'' }, { 0x66, '\'' }, { 0x67, '"' }, { 0x68, '"' },
        { 0x69, '(' }, { 0x6a, ')' }, { 0x6d, '[' }, { 0x6e, ']' }, { 0x7b, '+' }, { 0x7c, '-' }, { 0x81, '=' },
        { 0x93, '%' }, { 0x94, '#' }, { 0x95, '&' }, { 0x96, '*' }, { 0x97, '@' }, { 0x5c, '-' }, { 0x5d, '-' },
    };
    McSave *sv = &c->saves[s];
    McSaveIn *in = &c->in[s];
    uint8_t buf[964];
    char out[100];
    int o = 0, brk;

    for (int k = 0; k < in->count; k++) {
        McFile *f = &c->files[in->first + k];

        if (strcasecmp(f->name, "icon.sys") || f->size != sizeof(buf))
            continue;
        if (read_file(c, s, k, buf) || memcmp(buf, "PS2D", 4))
            return;
        brk = rd16(buf + 6);
        for (int i = 0; i < 68 && buf[0xc0 + i] && o < (int)sizeof(out) - 2;) {
            uint8_t a = buf[0xc0 + i], b = i + 1 < 68 ? buf[0xc0 + i + 1] : 0;
            char ch = 0;

            if (i == brk && o && out[o - 1] != ' ')
                out[o++] = ' ';
            if (a < 0x80) {
                ch = (char)a;
                i++;
            } else if ((a >= 0x81 && a <= 0x9f) || (a >= 0xe0 && a <= 0xef)) {
                if (a == 0x82 && b >= 0x4f && b <= 0x58)
                    ch = (char)('0' + b - 0x4f);
                else if (a == 0x82 && b >= 0x60 && b <= 0x79)
                    ch = (char)('A' + b - 0x60);
                else if (a == 0x82 && b >= 0x81 && b <= 0x9a)
                    ch = (char)('a' + b - 0x81);
                else if (a == 0x81)
                    for (size_t p = 0; p < sizeof(punct) / sizeof(punct[0]); p++)
                        if ((uint8_t)punct[p][0] == b)
                            ch = punct[p][1];
                i += 2;
            } else {
                i++;
            }
            if (ch && (unsigned char)ch >= 32 && !(ch == ' ' && (!o || out[o - 1] == ' ')))
                out[o++] = ch;
        }
        while (o && out[o - 1] == ' ')
            o--;
        out[o] = 0;
        snprintf(sv->title, sizeof(sv->title), "%s", out);
        return;
    }
}

static void finish_save(McCard *c, int s)
{
    McSave *sv = &c->saves[s];

    sv->files = c->in[s].count;
    sv->bytes = 0;
    for (int k = 0; k < sv->files; k++)
        sv->bytes += c->files[c->in[s].first + k].size;
    sv->game = mc_game_of(sv->dir);
    title_from_icon(c, s);
}

/* ---- file cards ---- */

static int read_cluster(McCard *c, uint32_t abs, uint8_t *out)
{
    if (abs >= c->clusters)
        return -1;
    for (uint32_t p = 0; p < c->ppc; p++) {
        uint64_t off = ((uint64_t)abs * c->ppc + p) * c->raw_page;

        if (lp_fseek(c->f, (off_t)off, SEEK_SET) || fread(out + p * c->page_len, 1, c->page_len, c->f) != c->page_len)
            return -1;
    }
    return 0;
}

static const uint8_t *cached_cluster(McCard *c, int slot, uint32_t abs)
{
    if (c->cache_id[slot] != abs) {
        if (read_cluster(c, abs, c->cache[slot])) {
            c->cache_id[slot] = 0xffffffff;
            return NULL;
        }
        c->cache_id[slot] = abs;
    }
    return c->cache[slot];
}

static int fat_entry(McCard *c, uint32_t n, uint32_t *out)
{
    uint32_t epc = c->cluster_size / 4, fat_off = n % epc, ind = n / epc, ind_off = ind % epc, dbl = ind / epc;
    const uint8_t *p;

    if (dbl >= 32 || c->ifc[dbl] >= c->clusters)
        return -1;
    if (!(p = cached_cluster(c, 0, c->ifc[dbl])))
        return -1;
    if (!(p = cached_cluster(c, 1, rd32(p + ind_off * 4))))
        return -1;
    *out = rd32(p + fat_off * 4);
    return 0;
}

/* nbytes from the cluster chain starting at cluster (relative). */
static int read_chain(McCard *c, uint32_t cluster, uint32_t nbytes, uint8_t *out)
{
    uint32_t done = 0, steps = 0;

    while (done < nbytes) {
        uint32_t n = nbytes - done < c->cluster_size ? nbytes - done : c->cluster_size, next;

        if (cluster >= c->clusters - c->alloc_offset || ++steps > c->clusters)
            return -1;
        if (read_cluster(c, c->alloc_offset + cluster, c->cbuf))
            return -1;
        memcpy(out + done, c->cbuf, n);
        done += n;
        if (done >= nbytes)
            break;
        if (fat_entry(c, cluster, &next) || !(next & 0x80000000u))
            return -1;  /* a free cluster inside a file: damaged card */
        next &= 0x7fffffffu;
        if (next == 0x7fffffffu)
            return -1;  /* the chain ends before the file does */
        cluster = next;
    }
    return 0;
}

static int read_dir(McCard *c, uint32_t cluster, uint8_t **out, uint32_t *count)
{
    uint8_t *first = malloc(c->cluster_size), *all;
    uint32_t n;

    if (!first)
        return -1;
    if (read_chain(c, cluster, 512, first)) {
        free(first);
        return -1;
    }
    n = rd32(first + 4);    /* the "." entry's length: how many entries */
    free(first);
    if (n < 2 || n > 4096)
        return -1;
    if (!(all = malloc((size_t)n * 512)))
        return -1;
    if (read_chain(c, cluster, n * 512, all)) {
        free(all);
        return -1;
    }
    *out = all;
    *count = n;
    return 0;
}

static void entry_name(const uint8_t *e, char *name)
{
    memcpy(name, e + 0x40, 32);
    name[32] = 0;
}

static int open_file_card(McCard *c, char *err, size_t errsize)
{
    uint8_t sb[0x154];
    long long size = lp_filesize(c->path);
    uint64_t pages;
    uint8_t *root = NULL;
    uint32_t nroot;
    int all_ff = 1;

    if (size >= 131072 && size <= 131072 + 3904) {
        /* PS1 card: raw (.mcr/.mcd/.ps1 "MC" header) or a DexDrive/VGS dump with a header */
        c->kind = MC_PS1;
        return 0;
    }
    if (fread(sb, 1, sizeof(sb), c->f) != sizeof(sb)) {
        set_err(err, errsize, "This file is too short to be a memory card.");
        return -1;
    }
    for (size_t i = 0; i < sizeof(sb); i++)
        all_ff &= sb[i] == 0xff || sb[i] == 0;
    if (memcmp(sb, "Sony PS2 Memory Card Format ", 28)) {
        set_err(err, errsize, all_ff ? "This memory card was never formatted, so it has no saves."
                                     : "This is not a PS2 memory card.");
        return -1;
    }
    c->kind = MC_FILE;
    c->page_len = rd16(sb + 0x28);
    c->ppc = rd16(sb + 0x2a);
    c->clusters = rd32(sb + 0x30);
    c->alloc_offset = rd32(sb + 0x34);
    c->rootdir = rd32(sb + 0x3c);
    for (int i = 0; i < 32; i++)
        c->ifc[i] = rd32(sb + 0x50 + i * 4);
    pages = (uint64_t)c->clusters * c->ppc;
    if (c->page_len != 512 || c->ppc < 1 || c->ppc > 16 || c->clusters < 16 || c->clusters > (1u << 22) ||
        c->alloc_offset >= c->clusters || !pages || size <= 0 || (uint64_t)size % pages) {
        set_err(err, errsize, "This memory card's layout is damaged or unknown.");
        return -1;
    }
    c->raw_page = (uint32_t)((uint64_t)size / pages);
    if (c->raw_page != c->page_len && c->raw_page != c->page_len + c->page_len / 32) {
        set_err(err, errsize, "This memory card's size does not match its layout.");
        return -1;
    }
    c->cluster_size = c->page_len * c->ppc;
    c->cbuf = malloc(c->cluster_size);
    c->cache[0] = malloc(c->cluster_size);
    c->cache[1] = malloc(c->cluster_size);
    c->cache_id[0] = c->cache_id[1] = 0xffffffff;
    if (!c->cbuf || !c->cache[0] || !c->cache[1] || read_dir(c, c->rootdir, &root, &nroot)) {
        free(root);
        set_err(err, errsize, "This memory card's folder list cannot be read (damaged card?).");
        return -1;
    }
    for (uint32_t i = 0; i < nroot && c->nsaves < MAX_SAVES; i++) {
        const uint8_t *e = root + i * 512;
        uint16_t mode = rd16(e);
        uint8_t *sub = NULL;
        uint32_t nsub;
        char name[33];
        int s = c->nsaves, bad = 0;

        entry_name(e, name);
        if ((mode & 0x8020) != 0x8020 || !safe_name(name))
            continue;
        if (read_dir(c, rd32(e + 0x10), &sub, &nsub))
            continue;   /* a damaged save: leave it out */
        memset(&c->saves[s], 0, sizeof(McSave));
        snprintf(c->saves[s].dir, sizeof(c->saves[s].dir), "%s", name);
        c->saves[s].modified = ps2_time(e + 0x18);
        c->in[s].first = c->nfiles;
        c->in[s].count = 0;
        for (uint32_t k = 0; k < nsub; k++) {
            const uint8_t *fe = sub + k * 512;
            uint16_t fm = rd16(fe);
            McFile *f;
            char fname[33];

            entry_name(fe, fname);
            if (!(fm & 0x8000) || !strcmp(fname, ".") || !strcmp(fname, ".."))
                continue;
            if (!(fm & 0x0010) || !safe_name(fname) || rd32(fe + 4) > MAX_FILE || c->in[s].count >= MAX_FILES ||
                !(f = add_file(c))) {
                bad = 1;    /* a subfolder or an odd entry: the games would not cope either */
                break;
            }
            snprintf(f->name, sizeof(f->name), "%s", fname);
            f->size = rd32(fe + 4);
            f->cluster = rd32(fe + 0x10);
            c->in[s].count++;
        }
        free(sub);
        if (bad || !c->in[s].count) {
            c->nfiles = c->in[s].first;
            continue;
        }
        c->nsaves++;
        finish_save(c, s);
    }
    free(root);
    return 0;
}

/* ---- folder cards ---- */

static int is_pcsx2_meta(const char *name)
{
    return !strncmp(name, "_pcsx2_", 7) || name[0] == '.';
}

int mc_is_folder_card(const char *path)
{
    char p[LP_PATH];
    LpDirEnt *e;
    int n, yes = 0;
    size_t l = strlen(path);

    if (!lp_isdir(path))
        return 0;
    snprintf(p, sizeof(p), "%s%c_pcsx2_superblock", path, LP_SEP);
    if (lp_isfile(p) || (l > 4 && !strcasecmp(path + l - 4, ".ps2")))
        return 1;
    if ((n = lp_list_dir(path, &e)) < 0)
        return 0;
    for (int i = 0; i < n && !yes; i++) {
        if (!e[i].is_dir)
            continue;
        snprintf(p, sizeof(p), "%s%c%s%c_pcsx2_index", path, LP_SEP, e[i].name, LP_SEP);
        yes = lp_isfile(p);
    }
    free(e);
    return yes;
}

static int64_t index_time(const char *save_dir)
{
    char p[LP_PATH], buf[4096], *s;
    FILE *f;
    size_t n;

    snprintf(p, sizeof(p), "%s%c_pcsx2_index", save_dir, LP_SEP);
    if (!(f = fopen(p, "rb")))
        return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    /* PCSX2 writes the PS2's own clock: Japan time counted as if it were UTC */
    if ((s = strstr(buf, "$ROOT")) && (s = strstr(s, "timeModified:")) && strtoll(s + 13, NULL, 10) > 9 * 3600)
        return strtoll(s + 13, NULL, 10) - 9 * 3600;
    return 0;
}

static int open_folder_card(McCard *c, char *err, size_t errsize)
{
    LpDirEnt *e;
    int n = lp_list_dir(c->path, &e);

    c->kind = MC_FOLDER;
    if (n < 0) {
        set_err(err, errsize, "This memory card folder cannot be read.");
        return -1;
    }
    for (int i = 0; i < n && c->nsaves < MAX_SAVES; i++) {
        char sd[LP_PATH];
        LpDirEnt *fe;
        int m, s = c->nsaves, bad = 0;
        struct stat st;

        if (!e[i].is_dir || is_pcsx2_meta(e[i].name) || !safe_name(e[i].name) || strlen(e[i].name) > 31)
            continue;
        snprintf(sd, sizeof(sd), "%s%c%s", c->path, LP_SEP, e[i].name);
        if ((m = lp_list_dir(sd, &fe)) < 0)
            continue;
        memset(&c->saves[s], 0, sizeof(McSave));
        snprintf(c->saves[s].dir, sizeof(c->saves[s].dir), "%s", e[i].name);
        c->saves[s].modified = index_time(sd);
        if (!c->saves[s].modified && !stat(sd, &st))
            c->saves[s].modified = st.st_mtime;
        c->in[s].first = c->nfiles;
        c->in[s].count = 0;
        for (int k = 0; k < m; k++) {
            char fp[LP_PATH];
            long long sz;
            McFile *f;

            if (is_pcsx2_meta(fe[k].name))
                continue;
            snprintf(fp, sizeof(fp), "%s%c%s", sd, LP_SEP, fe[k].name);
            sz = lp_filesize(fp);
            if (fe[k].is_dir || !safe_name(fe[k].name) || strlen(fe[k].name) > 31 || sz < 0 || sz > MAX_FILE ||
                c->in[s].count >= MAX_FILES || !(f = add_file(c))) {
                bad = 1;
                break;
            }
            snprintf(f->name, sizeof(f->name), "%s", fe[k].name);
            f->size = (uint32_t)sz;
            c->in[s].count++;
        }
        free(fe);
        if (bad || !c->in[s].count) {
            c->nfiles = c->in[s].first;
            continue;
        }
        c->nsaves++;
        finish_save(c, s);
    }
    free(e);
    return 0;
}

/* ---- .psu (one exported save) ---- */

static int open_psu(McCard *c, char *err, size_t errsize)
{
    uint8_t h[512];
    uint32_t n;
    uint64_t off = 512;
    long long size = lp_filesize(c->path);
    char name[33];
    int s = 0;

    c->kind = MC_PSU;
    if (fread(h, 1, 512, c->f) != 512 || (rd16(h) & 0x8020) != 0x8020) {
        set_err(err, errsize, "This is not a .psu save.");
        return -1;
    }
    entry_name(h, name);
    n = rd32(h + 4);
    if (!safe_name(name) || n < 2 || n > MAX_FILES + 2) {
        set_err(err, errsize, "This .psu save is damaged.");
        return -1;
    }
    memset(&c->saves[0], 0, sizeof(McSave));
    snprintf(c->saves[0].dir, sizeof(c->saves[0].dir), "%s", name);
    c->saves[0].modified = ps2_time(h + 0x18);
    c->in[0].first = 0;
    c->in[0].count = 0;
    for (uint32_t k = 0; k < n; k++) {
        uint8_t fe[512];
        char fname[33];
        uint32_t fsz;
        McFile *f;

        if (lp_fseek(c->f, (off_t)off, SEEK_SET) || fread(fe, 1, 512, c->f) != 512) {
            set_err(err, errsize, "This .psu save is cut short.");
            return -1;
        }
        off += 512;
        entry_name(fe, fname);
        if (!strcmp(fname, ".") || !strcmp(fname, ".."))
            continue;
        fsz = rd32(fe + 4);
        if (!(rd16(fe) & 0x0010) || !safe_name(fname) || fsz > MAX_FILE || off + fsz > (uint64_t)size ||
            !(f = add_file(c))) {
            set_err(err, errsize, "This .psu save is damaged.");
            return -1;
        }
        snprintf(f->name, sizeof(f->name), "%s", fname);
        f->size = fsz;
        f->offset = off;
        c->in[0].count++;
        off += (fsz + 1023) & ~1023u;
    }
    if (!c->in[0].count) {
        set_err(err, errsize, "This .psu save has no files.");
        return -1;
    }
    c->nsaves = 1;
    finish_save(c, s);
    return 0;
}

/* ---- the card ---- */

int mc_open(const char *path, McCard **out, char *err, size_t errsize)
{
    McCard *c = calloc(1, sizeof(McCard));
    size_t l = strlen(path);
    int r;

    *out = NULL;
    if (!c) {
        set_err(err, errsize, "Out of memory.");
        return -1;
    }
    snprintf(c->path, sizeof(c->path), "%s", path);
    while (l > 1 && c->path[l - 1] == LP_SEP)
        c->path[--l] = 0;
    if (lp_isdir(c->path)) {
        r = open_folder_card(c, err, errsize);
    } else if (!(c->f = fopen(c->path, "rb"))) {
        set_err(err, errsize, "This file cannot be opened.");
        r = -1;
    } else if (l > 4 && !strcasecmp(c->path + l - 4, ".psu")) {
        r = open_psu(c, err, errsize);
    } else {
        r = open_file_card(c, err, errsize);
    }
    if (r) {
        mc_close(c);
        return -1;
    }
    *out = c;
    return 0;
}

int mc_kind(const McCard *c) { return c->kind; }

int mc_saves(McCard *c, const McSave **out)
{
    *out = c->saves;
    return c->nsaves;
}

void mc_close(McCard *c)
{
    if (!c)
        return;
    if (c->f)
        fclose(c->f);
    free(c->cbuf);
    free(c->cache[0]);
    free(c->cache[1]);
    free(c->files);
    free(c);
}

/* The bytes of file k of save i (out holds its size). */
static int read_file(McCard *c, int i, int k, uint8_t *out)
{
    McFile *f = &c->files[c->in[i].first + k];

    if (!f->size)
        return 0;
    switch (c->kind) {
    case MC_FILE:
        return read_chain(c, f->cluster, f->size, out);
    case MC_PSU:
        return lp_fseek(c->f, (off_t)f->offset, SEEK_SET) || fread(out, 1, f->size, c->f) != f->size ? -1 : 0;
    case MC_FOLDER: {
        char p[LP_PATH];
        FILE *in;
        int r;

        snprintf(p, sizeof(p), "%s%c%s%c%s", c->path, LP_SEP, c->saves[i].dir, LP_SEP, f->name);
        if (!(in = fopen(p, "rb")))
            return -1;
        r = fread(out, 1, f->size, in) == f->size ? 0 : -1;
        fclose(in);
        return r;
    }
    }
    return -1;
}

static int same_file(const char *path, const uint8_t *data, uint32_t size)
{
    FILE *f = fopen(path, "rb");
    uint8_t buf[8192];
    uint32_t done = 0;
    int same = 1;

    if (!f)
        return 0;
    while (same && done < size) {
        size_t want = size - done < sizeof(buf) ? size - done : sizeof(buf);

        if (fread(buf, 1, want, f) != want || memcmp(buf, data + done, want))
            same = 0;
        done += (uint32_t)want;
    }
    if (same && fgetc(f) != EOF)
        same = 0;   /* longer than the card's file */
    fclose(f);
    return same;
}

int mc_same(McCard *c, int i, const char *dest_dir)
{
    uint8_t *buf;
    int same = 1;

    if (i < 0 || i >= c->nsaves || !lp_isdir(dest_dir))
        return 0;
    for (int k = 0; k < c->in[i].count && same; k++) {
        McFile *f = &c->files[c->in[i].first + k];
        char p[LP_PATH];

        if (!(buf = malloc(f->size ? f->size : 1)))
            return 0;
        snprintf(p, sizeof(p), "%s%c%s", dest_dir, LP_SEP, f->name);
        same = !read_file(c, i, k, buf) && same_file(p, buf, f->size);
        free(buf);
    }
    return same;
}

/* Empties and removes a scratch folder of ours (files only, one level). */
static void clear_dir(const char *dir)
{
    LpDirEnt *e;
    int n = lp_list_dir(dir, &e);

    for (int i = 0; i < n; i++) {
        char p[LP_PATH];

        if (e[i].is_dir)
            continue;
        snprintf(p, sizeof(p), "%s%c%s", dir, LP_SEP, e[i].name);
        lp_remove(p);
    }
    if (n >= 0)
        free(e);
    mc_rmdir(dir);
}

int mc_import(McCard *c, int i, const char *dest_root, const char *tmp_root, char *err, size_t errsize)
{
    char dest[LP_PATH], tmp[LP_PATH];
    const McSave *sv;
    int ok = 1;

    if (i < 0 || i >= c->nsaves) {
        set_err(err, errsize, "No such save.");
        return -1;
    }
    sv = &c->saves[i];
    if (!safe_name(sv->dir)) {
        set_err(err, errsize, "This save's folder name is not usable.");
        return -1;
    }
    snprintf(dest, sizeof(dest), "%s%c%s", dest_root, LP_SEP, sv->dir);
    snprintf(tmp, sizeof(tmp), "%s%c%s", tmp_root, LP_SEP, sv->dir);
    if (lp_isdir(dest) || lp_isfile(dest)) {
        set_err(err, errsize, "A save with this name is already on memory card 1.");
        return -2;
    }
    if (lp_isdir(tmp))
        clear_dir(tmp);     /* left over from an interrupted import */
    if (lp_mkdirs(dest_root) || lp_mkdirs(tmp)) {
        set_err(err, errsize, "Cannot create the save folder.");
        return -1;
    }
    for (int k = 0; k < c->in[i].count && ok; k++) {
        McFile *f = &c->files[c->in[i].first + k];
        char p[LP_PATH];
        uint8_t *buf = malloc(f->size ? f->size : 1);
        FILE *o;

        snprintf(p, sizeof(p), "%s%c%s", tmp, LP_SEP, f->name);
        if (!buf) {
            set_err(err, errsize, "Out of memory.");
            ok = 0;
        } else if (read_file(c, i, k, buf)) {
            set_err(err, errsize, "This save cannot be read from the card (damaged?). Nothing was changed.");
            ok = 0;
        } else if (!(o = fopen(p, "wb"))) {
            set_err(err, errsize, "Cannot write the save. Nothing was changed.");
            ok = 0;
        } else {
            int w = fwrite(buf, 1, f->size, o) == f->size;

            w &= fflush(o) == 0;
            w &= fclose(o) == 0;
            if (!w || !same_file(p, buf, f->size)) {
                set_err(err, errsize, "Writing the save failed (disk full?). Nothing was changed.");
                ok = 0;
            }
        }
        free(buf);
    }
    if (ok && lp_replace(tmp, dest)) {
        set_err(err, errsize, "Cannot move the save onto memory card 1. Nothing was changed.");
        ok = 0;
    }
    if (!ok) {
        clear_dir(tmp);
        mc_rmdir(tmp_root);
        return -1;
    }
    mc_rmdir(tmp_root);     /* only when empty */
    return 0;
}

/* ---- finding PCSX2's cards ---- */

int mc_card_name(const char *name)
{
    static const char *ext[] = { ".ps2", ".mcd", ".mc2", ".bin", ".vmc", ".mcr", ".psu" };
    size_t l = strlen(name);

    for (size_t i = 0; i < sizeof(ext) / sizeof(ext[0]); i++)
        if (l > 4 && !strcasecmp(name + l - 4, ext[i]))
            return 1;
    return 0;
}

static int add_path(char (*paths)[1024], int n, int max, const char *p)
{
    char real[LP_PATH];

#ifndef _WIN32
    if (!realpath(p, real))
#endif
        snprintf(real, sizeof(real), "%s", p);
    for (int i = 0; i < n; i++)
        if (!strcmp(paths[i], real))
            return n;
    if (n < max)
        snprintf(paths[n++], 1024, "%s", real);
    return n;
}

/* PCSX2.ini [Folders] MemoryCards (relative to the PCSX2 folder). */
static int ini_memcards(const char *base, char *out, size_t size)
{
    char p[LP_PATH], line[LP_PATH];
    FILE *f;
    int folders = 0, found = 0;

    snprintf(p, sizeof(p), "%s%cinis%cPCSX2.ini", base, LP_SEP, LP_SEP);
    if (!(f = fopen(p, "r")))
        return 0;
    while (!found && fgets(line, sizeof(line), f)) {
        char *s = line, *v;
        size_t l;

        while (isspace((unsigned char)*s))
            s++;
        l = strlen(s);
        while (l && isspace((unsigned char)s[l - 1]))
            s[--l] = 0;
        if (*s == '[') {
            folders = !strcasecmp(s, "[Folders]");
            continue;
        }
        if (!folders || strncasecmp(s, "MemoryCards", 11) || !(v = strchr(s, '=')))
            continue;
        v++;
        while (isspace((unsigned char)*v))
            v++;
        if (!*v)
            continue;
#ifdef _WIN32
        if (v[0] && v[1] == ':')
#else
        if (v[0] == '/')
#endif
            snprintf(out, size, "%s", v);
        else
            snprintf(out, size, "%s%c%s", base, LP_SEP, v);
        found = 1;
    }
    fclose(f);
    return found;
}

int mc_find_cards(char (*paths)[1024], int max)
{
    const char *h = lp_home();
    char dirs[24][LP_PATH], bases[8][LP_PATH];
    int nd = 0, nb = 0, n = 0;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    LpDirEnt *media;
    int nm;

    /* PCSX2's own folders: native/AppImage, Flatpak, Snap, Documents (Windows, old Linux versions) */
    if (xdg && xdg[0])
        snprintf(bases[nb++], LP_PATH, "%s%cPCSX2", xdg, LP_SEP);
    snprintf(bases[nb++], LP_PATH, "%s/.config/PCSX2", h);
    snprintf(bases[nb++], LP_PATH, "%s/.var/app/net.pcsx2.PCSX2/config/PCSX2", h);
    snprintf(bases[nb++], LP_PATH, "%s/snap/pcsx2-emu/current/.config/PCSX2", h);
    snprintf(bases[nb++], LP_PATH, "%s%cDocuments%cPCSX2", h, LP_SEP, LP_SEP);
    snprintf(bases[nb++], LP_PATH, "%s%cOneDrive%cDocuments%cPCSX2", h, LP_SEP, LP_SEP, LP_SEP);
    snprintf(bases[nb++], LP_PATH, "%s%cPCSX2", h, LP_SEP);
    for (int b = 0; b < nb && nd < 20; b++) {
        if (!lp_isdir(bases[b]))
            continue;
        if (ini_memcards(bases[b], dirs[nd], LP_PATH))
            nd++;
        snprintf(dirs[nd++], LP_PATH, "%s%cmemcards", bases[b], LP_SEP);
    }
    /* front-ends that keep the cards elsewhere: EmuDeck, RetroDECK (also on an SD card) */
    snprintf(dirs[nd++], LP_PATH, "%s/Emulation/saves/pcsx2/saves", h);
    snprintf(dirs[nd++], LP_PATH, "%s/retrodeck/saves/ps2/pcsx2", h);
    snprintf(dirs[nd++], LP_PATH, "%s/retrodeck/saves/ps2", h);
    nm = lp_list_dir("/run/media", &media);
    for (int i = 0; i < nm && nd < 24; i++) {
        LpDirEnt *sub;
        char u[LP_PATH];
        int ns;

        snprintf(u, sizeof(u), "/run/media/%s", media[i].name);
        ns = lp_list_dir(u, &sub);
        for (int k = 0; k < ns && nd < 24; k++)
            if (sub[k].is_dir) {
                snprintf(dirs[nd], LP_PATH, "%s/%s/Emulation/saves/pcsx2/saves", u, sub[k].name);
                if (lp_isdir(dirs[nd]))
                    nd++;
            }
        if (ns >= 0)
            free(sub);
    }
    if (nm >= 0)
        free(media);

    for (int d = 0; d < nd; d++) {
        LpDirEnt *e;
        int m = lp_list_dir(dirs[d], &e);

        for (int i = 0; i < m; i++) {
            char p[LP_PATH];

            snprintf(p, sizeof(p), "%s%c%s", dirs[d], LP_SEP, e[i].name);
            if (e[i].is_dir ? mc_is_folder_card(p) : (mc_card_name(e[i].name) && lp_filesize(p) >= 1024))
                n = add_path(paths, n, max, p);
        }
        if (m >= 0)
            free(e);
    }
    return n;
}
