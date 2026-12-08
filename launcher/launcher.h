/*
 * Xenosaga trilogy PC ports: the settings launcher (README.md).
 * Shared declarations of its parts: disc.c (the disc image), convert.c (the
 * first-run conversion), lplat_posix.c / lplat_win32.c (the OS), launcher.c
 * (the window).
 */
#ifndef LAUNCHER_H
#define LAUNCHER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LP_PATH 1024
#define LP_LANG_CODE_SIZE 16

#ifdef _WIN32
#define LP_SEP '\\'
#define lp_fseek _fseeki64
#else
#define LP_SEP '/'
#define lp_fseek fseeko
#endif

/* ---- lplat_*.c ---- */
const char *lp_home(void);
void lp_config_dir(char *out, size_t size);         /* default settings folder */
void lp_data_dir(char *out, size_t size);           /* default saves/extracted-files folder */
void lp_exe_dir(char *out, size_t size);            /* folder of the launcher itself */
int lp_mkdirs(const char *path);                    /* 0 = ok */
int lp_isfile(const char *path);
int lp_isdir(const char *path);
long long lp_filesize(const char *path);
int lp_replace(const char *from, const char *to);   /* 0 = ok */
int lp_remove(const char *path);
int lp_rmdir(const char *path);                     /* an empty folder; 0 = ok */
enum { LP_PATH_MISSING, LP_PATH_FILE, LP_PATH_DIR, LP_PATH_LINK, LP_PATH_DIR_LINK };
int lp_path_kind(const char *path);                 /* does not follow the final link; -1 on error */
int lp_cpus(void);
void lp_setenv(const char *name, const char *value);    /* NULL value unsets */
int lp_writable_dir(const char *path);

typedef struct LpProc LpProc;
/* Starts argv[0] (searched on PATH); stdin / stdout become pipes when asked,
 * stderr is appended to err_log (or discarded when NULL). */
LpProc *lp_spawn(const char *const argv[], int pipe_in, int pipe_out, const char *err_log);
int lp_proc_write(LpProc *p, const void *data, size_t n);   /* 0 on a broken pipe */
void lp_proc_close_in(LpProc *p);
int lp_proc_readline(LpProc *p, char *buf, size_t size);    /* 0 at the end */
int lp_proc_wait(LpProc *p);                                /* exit code; frees p */
void lp_proc_kill(LpProc *p);
int lp_proc_running(LpProc *p);                             /* 0 once it has ended (lp_proc_wait still needed) */
/* Runs the program in argv in place of the launcher (Windows: starts it and
 * waits); returns only on failure. */
int lp_exec(const char *const argv[]);

typedef struct LpDirEnt {
    char name[256];
    int is_dir;
    int is_link;
} LpDirEnt;
int lp_list_dir(const char *dir, LpDirEnt **out);   /* sorted: folders first; -1 when unreadable */
int lp_list_dir_all(const char *dir, LpDirEnt **out);   /* also lists hidden entries, without following links */
int lp_roots(LpDirEnt **out);                       /* places to start browsing from */

/* ---- disc.c ---- */
enum { MEDIA_MOVIE, MEDIA_STREAM_STEREO, MEDIA_STREAM_MONO, MEDIA_MOVIE_IPU };

typedef struct DiscFile {
    char name[64];          /* PROLOGUE, s195001, gameover */
    uint64_t offset;        /* bytes from the start of the image */
    uint32_t size;
    int kind;
} DiscFile;

typedef struct Disc {
    FILE *f;
    char path[LP_PATH];
    int layers;
    uint32_t base[2], root[2], root_size[2];
} Disc;

extern const char *disc_expect_file, *disc_expect_name;   /* default: Episode I */
int disc_open(Disc *d, const char *path, char *err, size_t errsize);  /* 0 = ok and it is the game */
void disc_close(Disc *d);
int disc_read(Disc *d, uint64_t offset, void *buf, size_t n);         /* 0 = ok */
/* Copies SYSTEM.CNF, SLUS_204.69, OV*.OVL and IOP/ into out_dir. */
int disc_extract_loose(Disc *d, const char *out_dir, char *err, size_t errsize);
int disc_media(Disc *d, DiscFile **out);    /* movies and streams; count, or -1 */

/* Every file of the game's archive directories (XENOSAGA.n0), in lookup order. */
typedef struct DiscArcFile {
    char path[160];         /* scene\ST0010.evt, umn\0040.uml, font0.tex */
    uint64_t offset;        /* bytes from the start of the image */
    uint32_t size;          /* stored bytes */
    int packed;             /* ARX-packed (stored size is not the file size) */
} DiscArcFile;
int disc_archive_files(Disc *d, DiscArcFile **out);     /* count, or -1 */
/* The first file with this path (case does not matter, / or \); NULL if none. */
const DiscArcFile *disc_find_file(const DiscArcFile *files, int n, const char *path);

/* ---- langpack.c ---- */
/* A language pack (agent2translate's `a2t pack`, format a2t-langpack 1): a
 * folder with language.json, strings.json and BPS patches. It holds no game
 * data: the translated files are made from the player's own disc. */
typedef struct LangPack {
    char dir[LP_PATH];      /* the folder with language.json */
    char game[8];           /* ep1 */
    char disc[16];          /* SLUS-20469 */
    char lang[LP_LANG_CODE_SIZE];   /* de */
    char name[64];          /* Deutsch */
    char version[32];
    char authors[160];
    int translated, total;  /* lines */
    int nfiles;             /* archive files it changes */
} LangPack;
int langpack_valid_code(const char *code);
/* Finds the packs in the subfolders of each of dirs for this game (ep1) and
 * disc (SLUS-20469); the first pack of a language wins. Returns the count. */
int langpack_scan(const char *const *dirs, int ndirs, const char *game, const char *disc, LangPack **out);
/* Writes the pack's archive files, made from the disc, into out_dir (same
 * paths, / as separator); does nothing when out_dir already holds this pack
 * for this disc. progress (may be NULL) gets done/total. 0 = ok. */
int langpack_apply(const LangPack *p, Disc *d, const char *out_dir,
                   void (*progress)(void *ctx, int done, int total), void *ctx, char *err, size_t errsize);
/* BPS (beat) patch: source -> *out (malloc). 0 = ok, else err says why. */
int bps_apply(const uint8_t *src, size_t src_n, const uint8_t *patch, size_t patch_n, uint8_t **out,
              size_t *out_n, char *err, size_t errsize);
uint32_t lp_crc32(const uint8_t *p, size_t n);

/* ---- convert.c ---- */
typedef struct Conv Conv;
/* Plans the conversion of the disc's movies and streams into
 * <mods>/Original/{movies,music}; jobs whose result exists are skipped. */
Conv *conv_plan(const char *iso, const DiscFile *files, int n, const char *mods_root,
                const char *ffmpeg, const char *log_path);
int conv_missing(const Conv *c);            /* jobs still to do */
int conv_total(const Conv *c);              /* all jobs (done or not) */
void conv_start(Conv *c, int threads);
typedef struct ConvStatus {
    int movies_done, movies_total, music_done, music_total, failed;
    double fraction;        /* 0..1, by bytes */
    int finished;
    char current[96];
} ConvStatus;
void conv_status(Conv *c, ConvStatus *s);
void conv_free(Conv *c);    /* cancels and waits for running jobs */
int conv_ffmpeg_works(const char *ffmpeg);

/* PS2 ADPCM (the SPU2's 16-byte frames of 28 samples) into s16. */
typedef struct AdpcmState { int h1, h2, ended; } AdpcmState;
int adpcm_decode(AdpcmState *st, const uint8_t *in, size_t frames, int16_t *out, int stride);

#endif
