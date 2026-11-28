/*
 * Add-on packs (.zip / .7z): HD textures, movies, music, title screens and
 * Event Theatre data, installed into a game's mods folder (addons.c).
 */
#ifndef ADDONS_H
#define ADDONS_H

#include <stdint.h>
#include "launcher.h"

enum { AK_TEXTURES, AK_MOVIES, AK_MUSIC, AK_SCREENS, AK_THEATRE, AK_PREVIEWS, AK_COUNT };
extern const char *const addon_kind_names[AK_COUNT];

typedef struct AddonFile {
    char *src;              /* name in the archive */
    char *dst;              /* path under the game's mods folder */
    uint64_t size;
    int kind, exists;
} AddonFile;

typedef struct AddonPlan {
    char archive[LP_PATH];
    char id[96], name[128];
    int game;               /* from the pack: 0..2, or -1 when it does not say */
    int votes[3];
    AddonFile *files;
    int nfiles;
    int count[AK_COUNT];
    uint64_t bytes[AK_COUNT], total;
    int skipped, unsafe, conflicts;
    uint64_t conflict_bytes;
    char skipped_example[160];
} AddonPlan;

int addon_is_archive(const char *path);
/* Lists the archive and decides where each file goes. 0 = ok. */
int addon_scan(const char *bsdtar, const char *archive, AddonPlan *p, char *err, size_t errsize);
void addon_plan_free(AddonPlan *p);
/* Marks files that already exist under mods_dir; returns how many. */
int addon_check_dest(AddonPlan *p, const char *mods_dir);
uint64_t addon_free_bytes(const char *dir);

typedef struct AddonJob AddonJob;
/* Extracts into a staging folder inside mods_dir, then moves the files into
 * place: existing files are kept, or (replace) moved into addons/<id>.backup.
 * Writes addons/<id>.files (what was installed, for removal). */
AddonJob *addon_install_start(AddonPlan *p, const char *bsdtar, const char *mods_dir, int replace);
typedef struct AddonStatus {
    uint64_t done_bytes, total_bytes;
    int done_files, total_files, finished, ok, installed, kept;
    char msg[300];
} AddonStatus;
void addon_install_status(AddonJob *j, AddonStatus *s);
void addon_install_cancel(AddonJob *j);
void addon_install_free(AddonJob *j);   /* waits for the job */

typedef struct AddonInstalled {
    char id[96], name[128];
    int files;
} AddonInstalled;
int addon_list_installed(const char *mods_dir, AddonInstalled *out, int max);
/* Deletes the pack's files, puts replaced files back. 0 = ok. */
int addon_remove(const char *mods_dir, const char *id, char *msg, size_t msgsize);

#endif
