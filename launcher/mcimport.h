/*
 * Importing saves from PCSX2 memory cards into the port's memory card 1
 * (<data>/memcard0/<save folder>/<files>, see the games' pc_input_mc.c).
 *
 * Reads, never writes, the three kinds of PCSX2 memory card:
 *   - file cards (.ps2, also .mcd/.mc2/.bin/.vmc): the raw card image, 8 MB
 *     or the bigger 16/32/64 MB ones, with or without the ECC spare bytes;
 *   - folder cards: a folder holding one folder per save (_pcsx2_superblock,
 *     _pcsx2_index files are PCSX2's own bookkeeping and are skipped);
 *   - PS1 cards (.mcd/.mcr, 128 KB): recognised, but they cannot hold PS2
 *     saves, so they list none;
 * and single exported saves (.psu, as uLaunchELF/PCSX2 tools write them).
 */
#ifndef MCIMPORT_H
#define MCIMPORT_H

#include <stddef.h>
#include <stdint.h>

enum { MC_FILE, MC_FOLDER, MC_PS1, MC_PSU };

typedef struct McSave {
    char dir[33];           /* BASLUS-20469Xeno00 */
    char title[100];        /* from icon.sys, as ASCII ("" when there is none) */
    int game;               /* 0 = Episode I, 1 = II, 2 = III, -1 = another game */
    int files;
    uint64_t bytes;
    int64_t modified;       /* unix time, 0 = unknown */
} McSave;

typedef struct McCard McCard;

/* Opens a card (file or folder) or a .psu read-only. 0 = ok. */
int mc_open(const char *path, McCard **out, char *err, size_t errsize);
int mc_kind(const McCard *c);
/* Every save on the card (all games); the array belongs to the card. */
int mc_saves(McCard *c, const McSave **out);
/* Copies save i into dest_root/<dir>: written into tmp_root first, checked
 * byte for byte against the card, then moved into place. Never replaces an
 * existing dest_root/<dir> (returns -2). 0 = ok. */
int mc_import(McCard *c, int i, const char *dest_root, const char *tmp_root, char *err, size_t errsize);
/* 1 when dest_dir already holds exactly save i's files. */
int mc_same(McCard *c, int i, const char *dest_dir);
void mc_close(McCard *c);

/* Which episode a save folder name belongs to (-1: another game). */
int mc_game_of(const char *dir);

/* The places PCSX2 keeps its memory cards (Flatpak, AppImage/native,
 * EmuDeck, RetroDECK, the Documents folder, PCSX2.ini's MemoryCards),
 * and the cards in them. Returns how many paths were written. */
int mc_find_cards(char (*paths)[1024], int max);
/* A file or folder name that looks like a card or an exported save. */
int mc_card_name(const char *name);
/* A folder that is a PCSX2 folder card. */
int mc_is_folder_card(const char *path);

#endif
