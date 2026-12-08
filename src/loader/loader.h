/* The loading sequence: find the plugins, settle the load order, load them, fire pre_init. */
#ifndef RON_LOADER_H
#define RON_LOADER_H

#include <wchar.h>
#include "ron_plugin.h"
#include "loader/manifest.h"
#include "loader/order.h"

typedef enum { LP_DISABLED, LP_LOADED, LP_FAILED } LpState;

typedef struct LoaderPlugin {
    wchar_t id[64];       /* the DLL's file name without .dll */
    Manifest m;           /* its ini; m.name is the id when the ini has no Name */
    int enabled, is_new;
    LpState state;
    char reason[128];     /* why it failed */
    int has_scripts;      /* its Folder holds install.rbat (scripts.h) */
    char script_note[96]; /* a script that failed this start, or one antivirus programs may flag */
} LoaderPlugin;

typedef struct LoaderConfig {
    RonGameInfo game;
    int install_game_hooks;
    int install_file_hooks;   /* tests: the KernelBase file hooks without the game's */
    int script_window;        /* install and uninstall scripts in a console window (the game; not tests) */
} LoaderConfig;

int loader_run(const LoaderConfig *cfg);   /* returns the number of plugins loaded */
const LoaderPlugin *loader_plugins(int *count);
void loader_menu_frame(void);  /* the menu drew a frame: clears the safe-start marker when that is due */
int loader_safe_start(void);  /* 1 when this start loads no plugins because the last one stopped early */

/* Runs the loader for the real game. Called once, from the hook at Main::main (bootstrap/shfolder.c),
   on the game's main thread, outside the loader lock. Not exported: shfolder.dll exports only its two
   shell32 forwarders. */
void loader_start(void);

/* ---- shared with api.c ---- */
struct RonPlugin {
    int owner;            /* 1-based position in the load order */
};
const RonApi *api_table(void);
const RonGameInfo *loader_game(void);
const char *loader_owner_name(int owner);       /* "loader" for owner 0 */
const wchar_t *loader_owner_folder(int owner);  /* <game>\plugins\<Folder> or NULL */
const wchar_t *loader_owner_id(int owner);      /* the plugin's DLL name without .dll; "loader" for 0 */
void api_notify(int owner, int other, uintptr_t at, int kind);

#endif
