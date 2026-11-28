/*
 * Add-on packs: installs HD textures, movies, music, title screens and Event
 * Theatre data from a .zip or .7z into a game's mods folder.
 *
 * The archive is read with bsdtar (libarchive, BSD licence; bundled in the
 * AppImage). Nothing is written before the user agrees, and then only files
 * of the media types below, at paths this code computes itself: archive
 * names are never used as paths (no absolute paths, no "..", no links).
 *
 * Recognised layouts (any leading folders are fine):
 *   mods/Replacements/<kind>/...   the launcher's own mods layout (also
 *   Replacements/<kind>/...        without mods/, and <kind>/... at the top)
 *     kind = textures, movies, music, screens, theatre
 *   SLUS-xxxxx/replacements/...    a PCSX2 texture pack, installed as
 *                                  Replacements/textures/SLUS-xxxxx/...
 *   theatre.pak                    Event Theatre previews (Episode I)
 *   theatre-ep2.pak                Event Theatre previews (Episode II)
 *   xenosaga-addon.ini             optional: game=ep1|ep2|ep3, name=, id=
 *
 * Installed packs are listed in <mods>/addons/<id>.files ("+ path" new,
 * "r path" replaced; the replaced originals wait in addons/<id>.backup).
 */
#include <SDL.h>
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <unistd.h>

#include "addons.h"

const char *const addon_kind_names[AK_COUNT] = { "HD textures", "Movies", "Music and sound", "Title / UI screens",
                                                 "Event Theatre names", "Event Theatre previews" };
static const char *const kind_dirs[] = { "textures", "movies", "music", "screens", "theatre" };

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return 0;
    return *a == *b;
}

static const char *ext_of(const char *name)
{
    const char *dot = strrchr(name, '.'), *slash = strrchr(name, '/');

    return dot && (!slash || dot > slash) ? dot + 1 : "";
}

static int ext_in(const char *e, const char *const list[])
{
    for (int i = 0; list[i]; i++)
        if (ieq(e, list[i]))
            return 1;
    return 0;
}

/* Media types each kind may hold; anything else (programs, scripts,
 * libraries, unknown files) is never extracted. */
static int allowed(int kind, const char *name)
{
    static const char *const tex[] = { "dds", "png", "jpg", "jpeg", "bmp", "tga", "webp", "txt", NULL };
    static const char *const mov[] = { "mp4", "mkv", "webm", "mov", "m4v", "avi", NULL };
    static const char *const mus[] = { "flac", "ogg", "wav", "opus", "mp3", "m4a", "loop", NULL };
    static const char *const scr[] = { "png", "jpg", "jpeg", "webp", "bmp", NULL };
    static const char *const the[] = { "txt", NULL };
    const char *e = ext_of(name);

    switch (kind) {
    case AK_TEXTURES: return ext_in(e, tex);
    case AK_MOVIES: return ext_in(e, mov);
    case AK_MUSIC: return ext_in(e, mus);
    case AK_SCREENS: return ext_in(e, scr);
    case AK_THEATRE: return ext_in(e, the);
    case AK_PREVIEWS: return ieq(e, "pak");
    }
    return 0;
}

int addon_is_archive(const char *path)
{
    const char *e = ext_of(path);

    return ieq(e, "zip") || ieq(e, "7z");
}

/* A path component that is safe to reuse in a destination path. */
static int safe_component(const char *c, size_t n)
{
    if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.'))
        return 0;
    for (size_t i = 0; i < n; i++)
        if (c[i] == '\\' || c[i] == ':' || (unsigned char)c[i] < 32)
            return 0;
    return 1;
}

static int path_safe(const char *p)
{
    if (!*p || *p == '/' || *p == '\\')
        return 0;
    while (*p) {
        const char *s = strchr(p, '/');
        size_t n = s ? (size_t)(s - p) : strlen(p);

        if (!safe_component(p, n))
            return 0;
        p += n;
        if (*p == '/')
            p++;
    }
    return 1;
}

static int serial_game(const char *c, size_t n)
{
    static const struct { const char *s; int g; } ser[] = {
        { "SLUS-20469", 0 }, { "SLUS-20892", 1 }, { "SLUS-21133", 1 }, { "SLUS-21389", 2 }, { "SLUS-21417", 2 } };

    for (size_t i = 0; i < sizeof(ser) / sizeof(ser[0]); i++)
        if (n == 10 && !strncasecmp(c, ser[i].s, 10))
            return ser[i].g;
    return -2;          /* a serial of another game: not ours */
}

static int is_serial(const char *c, size_t n)
{
    return n == 10 && (!strncasecmp(c, "SLUS-", 5) || !strncasecmp(c, "SLES-", 5) || !strncasecmp(c, "SLPS-", 5)) &&
           isdigit((unsigned char)c[5]);
}

static int map_entry_layout(const char *const *comp, const size_t *len, int n, char *dst, size_t dsize, int *kind,
                            int *game);

/* Where an archive entry goes (relative to the game's mods folder); kind and
 * game vote set. Returns 0 when the entry is not part of an add-on. */
static int map_entry(const char *src, char *dst, size_t dsize, int *kind, int *game)
{
    const char *comp[64];
    size_t len[64];
    int n = 0;
    const char *p = src;

    *game = -1;
    while (*p && n < 64) {
        const char *s = strchr(p, '/');

        comp[n] = p;
        len[n] = s ? (size_t)(s - p) : strlen(p);
        n++;
        p += len[n - 1];
        if (*p == '/')
            p++;
    }
    if (n == 0)
        return 0;
    {   /* mods/ep1/..., mods/ep2/...: the trilogy's own per-game layout says the game */
        int hint = -1, r;

        for (int i = 0; i + 1 < n; i++)
            if (len[i] == 4 && !strncasecmp(comp[i], "mods", 4) && len[i + 1] == 3 && !strncasecmp(comp[i + 1], "ep", 2) &&
                comp[i + 1][2] >= '1' && comp[i + 1][2] <= '3')
                hint = comp[i + 1][2] - '1';
        r = map_entry_layout(comp, len, n, dst, dsize, kind, game);
        if (r && *game < 0)
            *game = hint;
        return r;
    }
}

static int map_entry_layout(const char *const *comp, const size_t *len, int n, char *dst, size_t dsize, int *kind,
                            int *game)
{
    /* PCSX2 texture pack: SLUS-xxxxx/replacements/... */
    for (int i = 0; i + 2 < n; i++)
        if (is_serial(comp[i], len[i]) && len[i + 1] == 12 && !strncasecmp(comp[i + 1], "replacements", 12)) {
            int g = serial_game(comp[i], len[i]);

            if (g < -1)
                return 0;
            *kind = AK_TEXTURES;
            *game = g;
            snprintf(dst, dsize, "Replacements/textures/%.10s/%s", comp[i], comp[i + 2]);
            return 1;
        }
    /* Episode II's Event Theatre previews, wherever they sit in the pack:
     * the game reads them from <mods>/Replacements/theatre/ */
    if (len[n - 1] == 15 && !strncasecmp(comp[n - 1], "theatre-ep2.pak", 15)) {
        *kind = AK_PREVIEWS;
        *game = 1;
        snprintf(dst, dsize, "Replacements/theatre/theatre-ep2.pak");
        return 1;
    }
    /* [mods/][Replacements/]<kind>/... */
    for (int i = 0; i + 1 < n; i++) {
        int k = -1;

        for (int t = 0; t < 5; t++)
            if (len[i] == strlen(kind_dirs[t]) && !strncasecmp(comp[i], kind_dirs[t], len[i]))
                k = t;
        if (k < 0)
            continue;
        if (i > 0 && len[i - 1] == 8 && !strncasecmp(comp[i - 1], "Original", 8))
            return 0;   /* the launcher makes Original/ itself */
        /* at the top, under one pack folder, or under Replacements/ or mods/ */
        if (!(i <= 1 || (len[i - 1] == 12 && !strncasecmp(comp[i - 1], "Replacements", 12)) ||
              (len[i - 1] == 4 && !strncasecmp(comp[i - 1], "mods", 4))))
            continue;
        *kind = k;
        snprintf(dst, dsize, "Replacements/%s/%s", kind_dirs[k], comp[i + 1]);
        /* a texture pack inside Replacements/textures/SLUS-xxxxx says its game */
        if (k == AK_TEXTURES && i + 2 < n && is_serial(comp[i + 1], len[i + 1]))
            *game = serial_game(comp[i + 1], len[i + 1]) >= 0 ? serial_game(comp[i + 1], len[i + 1]) : -1;
        return 1;
    }
    /* Event Theatre previews */
    if (len[n - 1] == 11 && !strncasecmp(comp[n - 1], "theatre.pak", 11)) {
        *kind = AK_PREVIEWS;
        *game = 0;
        snprintf(dst, dsize, "theatre.pak");
        return 1;
    }
    return 0;
}

static int movie_game(const char *base)
{
    /* Episode II's movies: s010100, s06over, EP07, EPSTAFF; Episode I's: 1001_1, 10OP, NAMCO, LOGO_MSI ... */
    if ((tolower((unsigned char)base[0]) == 's' && isdigit((unsigned char)base[1]) && isdigit((unsigned char)base[2])) ||
        !strncasecmp(base, "EP0", 3) || !strncasecmp(base, "EPSTAFF", 7))
        return 1;
    if (isdigit((unsigned char)base[0]) || !strncasecmp(base, "NAMCO", 5) || !strncasecmp(base, "LOGO_MSI", 8) ||
        !strncasecmp(base, "PROLOGUE", 8))
        return 0;
    return -1;
}

static const char *base_of(const char *p)
{
    const char *s = strrchr(p, '/');

    return s ? s + 1 : p;
}

/* bsdtar runs through a shell only to merge stderr into the pipe. */
static LpProc *run_bsdtar(const char *bsdtar, const char *script, const char *a1, const char *a2, const char *a3)
{
    const char *argv[] = { "/bin/sh", "-c", script, bsdtar, a1, a2, a3, NULL };

    return lp_spawn(argv, 0, 1, NULL);
}

static void read_manifest(const char *bsdtar, AddonPlan *p, const char *member)
{
    LpProc *pr = run_bsdtar(bsdtar, "exec \"$0\" -xOf \"$1\" -- \"$2\" 2>/dev/null", p->archive, member, "");
    char line[300];
    int lines = 0;

    if (!pr)
        return;
    while (lp_proc_readline(pr, line, sizeof(line)) && lines++ < 64) {
        char *eq = strchr(line, '=');

        if (!eq)
            continue;
        *eq = 0;
        if (!strcmp(line, "game")) {
            if (!strcmp(eq + 1, "ep1"))
                p->game = 0;
            else if (!strcmp(eq + 1, "ep2"))
                p->game = 1;
            else if (!strcmp(eq + 1, "ep3"))
                p->game = 2;
        } else if (!strcmp(line, "name")) {
            snprintf(p->name, sizeof(p->name), "%s", eq + 1);
        } else if (!strcmp(line, "id")) {
            char *s = eq + 1;
            size_t k = 0;

            for (; *s && k < sizeof(p->id) - 1; s++)
                if (isalnum((unsigned char)*s) || *s == '-' || *s == '_' || *s == '.')
                    p->id[k++] = *s;
            if (k)
                p->id[k] = 0;
        }
    }
    lp_proc_wait(pr);
}

int addon_scan(const char *bsdtar, const char *archive, AddonPlan *p, char *err, size_t errsize)
{
    LpProc *pr;
    char line[2048], manifest[1024] = "";
    int cap = 0;

    memset(p, 0, sizeof(*p));
    p->game = -1;
    snprintf(p->archive, sizeof(p->archive), "%s", archive);
    {   /* id and name from the file name */
        const char *b = base_of(archive);
        size_t k = 0;

        const char *dot = strrchr(b, '.');

        for (; *b && b != dot && k < sizeof(p->id) - 1; b++)
            p->id[k++] = isalnum((unsigned char)*b) || *b == '-' || *b == '_' || *b == '.' ? *b : '-';
        p->id[k] = 0;
        snprintf(p->name, sizeof(p->name), "%s", base_of(archive));
        if (strrchr(p->name, '.'))
            *strrchr(p->name, '.') = 0;
    }
    /* -tv: "perms links uid gid size month day time-or-year name" */
    pr = run_bsdtar(bsdtar, "exec \"$0\" -tvf \"$1\" 2>&1", archive, "", "");
    if (!pr) {
        snprintf(err, errsize, "Cannot run the archive reader (bsdtar).");
        return -1;
    }
    while (lp_proc_readline(pr, line, sizeof(line))) {
        char perms[16], *name = line, dst[1100];
        unsigned long long size = 0;
        int field = 0, kind, game;


        if (sscanf(line, "%15s %*s %*s %*s %llu", perms, &size) != 2)
            continue;
        while (*name && field < 8) {           /* skip 8 fields */
            while (*name && !isspace((unsigned char)*name))
                name++;
            while (*name && isspace((unsigned char)*name))
                name++;
            field++;
        }
        if (!*name)
            continue;
        if (perms[0] == 'd')
            continue;
        while (name[0] == '.' && name[1] == '/')
            name += 2;
        if (perms[0] != '-' || strstr(name, " link to ")) {    /* symlink, hard link, device: never */
            p->unsafe++;
            continue;
        }
        if (!strcmp(base_of(name), "xenosaga-addon.ini") && strlen(name) < sizeof(manifest)) {
            snprintf(manifest, sizeof(manifest), "%s", name);
            continue;
        }
        if (!path_safe(name)) {
            p->unsafe++;
            continue;
        }
        if (!map_entry(name, dst, sizeof(dst), &kind, &game) || !path_safe(dst) || !allowed(kind, name)) {
            const char *b = base_of(name);

            if (strncasecmp(b, "README", 6) && strncasecmp(b, "LICENSE", 7)) {
                p->skipped++;
                if (!p->skipped_example[0])
                    snprintf(p->skipped_example, sizeof(p->skipped_example), "%s", name);
            }
            continue;
        }
        if (game >= 0)
            p->votes[game] += 3;
        if (kind == AK_MOVIES && movie_game(base_of(name)) >= 0)
            p->votes[movie_game(base_of(name))]++;
        if (kind == AK_SCREENS || kind == AK_THEATRE)
            p->votes[0]++;              /* only Episode I has these so far */
        if (p->nfiles == cap) {
            cap = cap ? cap * 2 : 1024;
            p->files = realloc(p->files, (size_t)cap * sizeof(*p->files));
        }
        p->files[p->nfiles].src = strdup(name);
        p->files[p->nfiles].dst = strdup(dst);
        p->files[p->nfiles].size = size;
        p->files[p->nfiles].kind = kind;
        p->files[p->nfiles].exists = 0;
        p->count[kind]++;
        p->bytes[kind] += size;
        p->total += size;
        p->nfiles++;
    }
    if (lp_proc_wait(pr) != 0 && p->nfiles == 0) {
        snprintf(err, errsize, "This file could not be read as a .zip or .7z archive.");
        return -1;
    }
    if (manifest[0])
        read_manifest(bsdtar, p, manifest);
    if (p->game < 0) {
        int best = -1;

        for (int g = 0; g < 3; g++)
            if (p->votes[g] && (best < 0 || p->votes[g] > p->votes[best]))
                best = g;
        p->game = best;
    }
    if (p->nfiles == 0) {
        snprintf(err, errsize, "No add-on files found in this archive (textures, movies, music, screens or "
                 "Event Theatre data in a mods/Replacements layout or a PCSX2 texture pack).");
        return -1;
    }
    return 0;
}

void addon_plan_free(AddonPlan *p)
{
    for (int i = 0; i < p->nfiles; i++) {
        free(p->files[i].src);
        free(p->files[i].dst);
    }
    free(p->files);
    p->files = NULL;
    p->nfiles = 0;
}

int addon_check_dest(AddonPlan *p, const char *mods_dir)
{
    char path[2200];
    struct stat st;

    p->conflicts = 0;
    p->conflict_bytes = 0;
    for (int i = 0; i < p->nfiles; i++) {
        snprintf(path, sizeof(path), "%s/%s", mods_dir, p->files[i].dst);
        p->files[i].exists = stat(path, &st) == 0;
        if (p->files[i].exists) {
            p->conflicts++;
            p->conflict_bytes += (uint64_t)st.st_size;
        }
    }
    return p->conflicts;
}

uint64_t addon_free_bytes(const char *dir)
{
    struct statvfs v;
    char d[LP_PATH];

    snprintf(d, sizeof(d), "%s", dir);
    while (statvfs(d, &v) != 0) {           /* nearest existing parent */
        char *s = strrchr(d, '/');

        if (!s || s == d)
            return 0;
        *s = 0;
    }
    return (uint64_t)v.f_bavail * v.f_frsize;
}

/* ---- installing ---- */

struct AddonJob {
    AddonPlan *p;
    char bsdtar[LP_PATH], mods[LP_PATH], stage[LP_PATH + 64], list[LP_PATH + 64];
    int replace;
    SDL_Thread *th;
    SDL_mutex *mu;
    AddonStatus st;
    LpProc *proc;
    volatile int cancel;
};

static void mkdirs_for(const char *file)
{
    char d[2400];

    snprintf(d, sizeof(d), "%s", file);
    for (char *s = d + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(d, 0755);
            *s = '/';
        }
}

/* Removes a folder tree this code made (the staging folder); never follows links. */
static void remove_tree(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[2400];
    struct stat st;

    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
            remove_tree(p);
        else
            unlink(p);
    }
    closedir(d);
    rmdir(dir);
}

/* bsdtar -T reads patterns: escape the wildcard characters. */
static void put_pattern(FILE *f, const char *s)
{
    for (; *s; s++) {
        if (*s == '*' || *s == '?' || *s == '[' || *s == '\\')
            fputc('\\', f);
        fputc(*s, f);
    }
    fputc('\n', f);
}

static void set_msg(AddonJob *j, const char *m)
{
    SDL_LockMutex(j->mu);
    snprintf(j->st.msg, sizeof(j->st.msg), "%s", m);
    SDL_UnlockMutex(j->mu);
}

static int job_main(void *arg)
{
    AddonJob *j = arg;
    AddonPlan *p = j->p;
    char members[LP_PATH + 64], line[2400], src[2400], dst[2400], bak[2400];
    FILE *f, *rec;
    int ok = 1, installed = 0, kept = 0;

    snprintf(members, sizeof(members), "%s.members", j->stage);
    mkdir(j->stage, 0755);
    if (!(f = fopen(members, "w"))) {
        set_msg(j, "Cannot write to the mods folder.");
        ok = 0;
        goto done;
    }
    for (int i = 0; i < p->nfiles; i++)
        if (!p->files[i].exists || j->replace)
            put_pattern(f, p->files[i].src);
    fclose(f);
    /* no owners, no permissions from the archive; bsdtar itself also refuses
     * absolute paths and ".." (no -P) */
    j->proc = run_bsdtar(j->bsdtar,
                         "exec \"$0\" -xvf \"$1\" -C \"$2\" -T \"$3\" --no-same-owner --no-same-permissions 2>&1",
                         p->archive, j->stage, members);
    if (!j->proc) {
        set_msg(j, "Cannot run the archive reader (bsdtar).");
        ok = 0;
        goto done;
    }
    {
        int k = 0;      /* bsdtar extracts in archive order, which is the plan's order */

        while (lp_proc_readline(j->proc, line, sizeof(line))) {
            int start = k;

            if (strncmp(line, "x ", 2))
                continue;
            while (k < p->nfiles && strcmp(p->files[k].src, line + 2))
                k++;
            SDL_LockMutex(j->mu);
            j->st.done_files++;
            if (k < p->nfiles)
                j->st.done_bytes += p->files[k++].size;
            else
                k = start;
            SDL_UnlockMutex(j->mu);
        }
    }
    if (lp_proc_wait(j->proc) != 0 && !j->cancel) {
        set_msg(j, "The archive could not be extracted completely (damaged download, or the disk is full?). "
                   "Nothing was installed.");
        ok = 0;
    }
    j->proc = NULL;
    if (j->cancel) {
        set_msg(j, "Cancelled. Nothing was installed.");
        ok = 0;
    }
    if (!ok)
        goto done;
    /* move into place, recording what was done */
    snprintf(line, sizeof(line), "%s/addons", j->mods);
    mkdir(line, 0755);
    if (!(rec = fopen(j->list, "a"))) {
        set_msg(j, "Cannot write the add-on list.");
        ok = 0;
        goto done;
    }
    fprintf(rec, "# name=%s\n# archive=%s\n", p->name, p->archive);
    for (int i = 0; i < p->nfiles; i++) {
        struct stat st;

        snprintf(src, sizeof(src), "%s/%s", j->stage, p->files[i].src);
        snprintf(dst, sizeof(dst), "%s/%s", j->mods, p->files[i].dst);
        if (p->files[i].exists && !j->replace) {
            kept++;
            continue;
        }
        if (lstat(src, &st) != 0 || !S_ISREG(st.st_mode))
            continue;           /* not extracted, or not a plain file */
        mkdirs_for(dst);
        if (lstat(dst, &st) == 0) {
            snprintf(bak, sizeof(bak), "%s/addons/%s.backup/%s", j->mods, p->id, p->files[i].dst);
            mkdirs_for(bak);
            if (rename(dst, bak) != 0)
                continue;
            if (rename(src, dst) == 0) {
                fprintf(rec, "r %s\n", p->files[i].dst);
                installed++;
            } else {
                rename(bak, dst);
            }
        } else if (rename(src, dst) == 0) {
            fprintf(rec, "+ %s\n", p->files[i].dst);
            installed++;
        }
    }
    fclose(rec);
    snprintf(line, sizeof(line), "Installed %d file%s.%s", installed, installed == 1 ? "" : "s",
             kept ? " Files you already had were kept." : "");
    set_msg(j, line);
done:
    remove_tree(j->stage);
    unlink(members);
    SDL_LockMutex(j->mu);
    j->st.finished = 1;
    j->st.ok = ok;
    j->st.installed = installed;
    j->st.kept = kept;
    SDL_UnlockMutex(j->mu);
    return 0;
}

AddonJob *addon_install_start(AddonPlan *p, const char *bsdtar, const char *mods_dir, int replace)
{
    AddonJob *j = calloc(1, sizeof(*j));

    if (!j)
        return NULL;
    j->p = p;
    j->replace = replace;
    snprintf(j->bsdtar, sizeof(j->bsdtar), "%s", bsdtar);
    snprintf(j->mods, sizeof(j->mods), "%s", mods_dir);
    snprintf(j->stage, sizeof(j->stage), "%s/.addon-staging-%s", mods_dir, p->id);
    snprintf(j->list, sizeof(j->list), "%s/addons/%s.files", mods_dir, p->id);
    for (int i = 0; i < p->nfiles; i++)
        if (!p->files[i].exists || replace) {
            j->st.total_files++;
            j->st.total_bytes += p->files[i].size;
        }
    remove_tree(j->stage);
    j->mu = SDL_CreateMutex();
    j->th = SDL_CreateThread(job_main, "addon", j);
    return j;
}

void addon_install_status(AddonJob *j, AddonStatus *s)
{
    SDL_LockMutex(j->mu);
    *s = j->st;
    SDL_UnlockMutex(j->mu);
}

void addon_install_cancel(AddonJob *j)
{
    j->cancel = 1;
    if (j->proc)
        lp_proc_kill(j->proc);
}

void addon_install_free(AddonJob *j)
{
    if (!j)
        return;
    SDL_WaitThread(j->th, NULL);
    SDL_DestroyMutex(j->mu);
    free(j);
}

/* ---- installed packs ---- */

int addon_list_installed(const char *mods_dir, AddonInstalled *out, int max)
{
    char dir[LP_PATH + 16], p[2400], line[2400];
    DIR *d;
    struct dirent *e;
    int n = 0;

    snprintf(dir, sizeof(dir), "%s/addons", mods_dir);
    if (!(d = opendir(dir)))
        return 0;
    while ((e = readdir(d)) != NULL && n < max) {
        size_t l = strlen(e->d_name);
        FILE *f;

        if (l < 7 || strcmp(e->d_name + l - 6, ".files"))
            continue;
        snprintf(out[n].id, sizeof(out[n].id), "%.*s", (int)(l - 6), e->d_name);
        snprintf(out[n].name, sizeof(out[n].name), "%s", out[n].id);
        out[n].files = 0;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if ((f = fopen(p, "r")) != NULL) {
            while (fgets(line, sizeof(line), f)) {
                line[strcspn(line, "\r\n")] = 0;
                if (!strncmp(line, "# name=", 7))
                    snprintf(out[n].name, sizeof(out[n].name), "%s", line + 7);
                else if (line[0] == '+' || line[0] == 'r')
                    out[n].files++;
            }
            fclose(f);
        }
        n++;
    }
    closedir(d);
    return n;
}

static void prune_dirs(const char *mods_dir, const char *file)
{
    char d[2400];
    size_t base = strlen(mods_dir);

    snprintf(d, sizeof(d), "%s", file);
    for (;;) {
        char *s = strrchr(d, '/');

        if (!s || (size_t)(s - d) <= base)
            break;
        *s = 0;
        if (rmdir(d) != 0)
            break;
    }
}

int addon_remove(const char *mods_dir, const char *id, char *msg, size_t msgsize)
{
    char list[2400], line[2400], path[2400], bak[2400];
    FILE *f;
    int removed = 0, restored = 0;

    snprintf(list, sizeof(list), "%s/addons/%s.files", mods_dir, id);
    if (!(f = fopen(list, "r"))) {
        snprintf(msg, msgsize, "This add-on's file list is missing.");
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if ((line[0] != '+' && line[0] != 'r') || line[1] != ' ' || !path_safe(line + 2))
            continue;
        snprintf(path, sizeof(path), "%s/%s", mods_dir, line + 2);
        if (unlink(path) == 0)
            removed++;
        if (line[0] == 'r') {
            snprintf(bak, sizeof(bak), "%s/addons/%s.backup/%s", mods_dir, id, line + 2);
            if (rename(bak, path) == 0)
                restored++;
            prune_dirs(mods_dir, bak);
        } else {
            prune_dirs(mods_dir, path);
        }
    }
    fclose(f);
    unlink(list);
    snprintf(path, sizeof(path), "%s/addons/%s.backup", mods_dir, id);
    remove_tree(path);
    snprintf(path, sizeof(path), "%s/addons", mods_dir);
    rmdir(path);
    snprintf(msg, msgsize, "Removed %d file%s%s.", removed, removed == 1 ? "" : "s",
             restored ? ", put your earlier files back" : "");
    return 0;
}
