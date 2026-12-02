/*
 * Safe start (design section 8). A marker file, <plugins>\.start-marker, says how far the current
 * start got: "starting", "loading <id>" while each plugin loads, "loaded" after the last one. It is
 * deleted once the main menu is up, or once a match is running (a start through autostart.ini goes
 * straight into a match and never draws the menu). Found at the next start, it means that start
 * reached neither (a plugin crashed or hung the game), so this start loads no plugins.
 */
#ifndef RON_SAFESTART_H
#define RON_SAFESTART_H

#include <stddef.h>
#include <wchar.h>

/* 1 when the marker of an earlier start is still there; culprit gets the id it names ("loading
   <id>") or L"". Then writes a fresh "starting" marker. 0 when there was no marker, or the marker
   cannot be read or written (later calls then do nothing). */
int ss_begin(const wchar_t *plugins_dir, wchar_t *culprit, size_t cap);
void ss_loading(const wchar_t *id);  /* marker: "loading <id>" */
void ss_loaded(void);                /* marker: "loaded" */
void ss_menu_reached(void);          /* deletes the marker */

/* When ss_menu_reached is due, as flags; whichever comes first clears it. The menu: at the first
   frame it draws (the panel's redraw hook took), else at post_init (that hook took). A match: once
   its first simulation frame has run, with every plugin's sim_frame callback for it (the sim_frame
   hook took). Without game hooks (tests, tools fire the events by hand) post_init and the match
   both count. 0 (SS_CLEAR_NOW): no menu signal can come, so the start counts as good at once; a
   match alone is never the only way out, or a start that stays in the menus would never clear. */
enum { SS_CLEAR_NOW = 0, SS_CLEAR_AT_FRAME = 1, SS_CLEAR_AT_POST_INIT = 2, SS_CLEAR_AT_MATCH = 4 };
typedef unsigned SsClear;
SsClear ss_clear_point(int game_hooks, int frame_hook, int post_init_hook, int sim_frame_hook);

/* The sim_frame count at which a match clears the marker: the loader's own callback runs before
   the plugins' in each frame, so at the second call the first frame and all its callbacks are done. */
#define SS_MATCH_FRAMES 2

#endif
