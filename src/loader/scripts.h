/*
 * Install and uninstall scripts (design section 5, "Install and uninstall scripts"). A plugin's Folder may hold install.rbat and
 * uninstall.rbat: batch files (a name cmd does not run on a double click) that the loader runs when
 * the plugin is turned on or off, at the start that follows (Apply and Restart starts it), before
 * any plugin loads and so before the game holds any plugin file, and after the program that started
 * the game (the restarting game or the launcher) has closed when it runs from the game folder.
 *
 *  - install.rbat runs for a ticked plugin that is not installed yet (a new one too: a plugin put in
 *    the folder is ticked), and again when its Version changes. Exit code 0 = installed; anything
 *    else turns the plugin off, after its uninstall script has undone what the install did.
 *  - uninstall.rbat runs for an installed plugin that is unticked, or whose DLL is gone (from the
 *    copy kept at install). Exit code 0 = uninstalled; a ticked-off plugin whose uninstall fails is
 *    ticked again, so what is on the list is what is installed.
 *  - Every script runs in the plugin's own folder (relative paths: the game folder is ..\..), from a
 *    CRLF copy named .cmd in plugins\.cache\scripts\<id>\, in a console window of its own, with no
 *    input and its output in loader.log. plugins\.keep\<Folder>\ (..\.keep\<Folder>) is made for the
 *    plugin's own backups and kept across updates; the loader never deletes it.
 */
#ifndef RON_SCRIPTS_H
#define RON_SCRIPTS_H

#include <stddef.h>
#include <wchar.h>

#define SCRIPT_TIMEOUT_MS (5 * 60 * 1000)

typedef enum { SCRIPT_NONE, SCRIPT_INSTALL, SCRIPT_UNINSTALL } ScriptAction;

typedef struct ScriptFacts {
    int found;             /* its DLL and ini are in plugins\ */
    int enabled;           /* ticked in load-order.txt */
    int has_install;       /* its Folder holds install.rbat */
    int installed;         /* its install script ran and has not been undone */
    const char *version;   /* its ini's Version now */
    const char *installed_version;
} ScriptFacts;

ScriptAction script_decide(const ScriptFacts *f);

/* The script as cmd reads it best: every line ending CRLF (cmd misreads labels in LF files), no
   UTF-8 BOM. Returns the length written (NUL-terminated), 0 when cap is too small. */
size_t script_crlf(const char *in, size_t len, char *out, size_t cap);

/* The first command in the text that antivirus programs flag in downloaders (certutil, bitsadmin,
   encoded or policy-bypassing PowerShell, ...), or NULL. */
const char *script_risky(const char *text, size_t len);

/* plugins\.cache\scripts\<id>\installed.txt: the installed version and the plugin's Folder. */
int script_state_read(const wchar_t *path, char *version, size_t vcap, char *folder, size_t fcap);
int script_state_write(const wchar_t *path, const char *version, const char *folder);

typedef struct ScriptItem {
    const wchar_t *id;     /* the plugin id (its DLL's name) */
    const char *name;      /* for the log and the window title */
    const char *version;   /* its ini's Version, "" for none */
    const char *folder;    /* its ini's Folder, "" for none or a bad one */
    int enabled;           /* in: ticked; out: ticked after the scripts */
    int has_install;       /* out: its Folder holds install.rbat */
    char note[96];         /* out: a failed script, or a command antivirus programs flag */
} ScriptItem;

/* Runs the scripts the list calls for: uninstalls first (also of plugins no longer in the list),
   then installs, in list order. show_window 0 runs them without a window (tests). Returns how many
   items changed `enabled`; the caller writes load-order.txt. */
int scripts_settle(const wchar_t *plugins_dir, ScriptItem *items, int n, unsigned timeout_ms, int show_window);

#endif
