#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "check.h"
#include "loader/scripts.h"

/* ---- the rules ---- */

TEST(scripts_decide_rules)
{
    ScriptFacts f = {1, 1, 1, 0, "1.0", ""};
    CHECK_EQ(script_decide(&f), SCRIPT_INSTALL);    /* ticked, not installed (a new plugin too) */
    f.installed = 1;
    f.installed_version = "1.0";
    CHECK_EQ(script_decide(&f), SCRIPT_NONE);       /* installed, same version */
    f.installed_version = "0.9";
    CHECK_EQ(script_decide(&f), SCRIPT_INSTALL);    /* a new version */
    f.enabled = 0;
    CHECK_EQ(script_decide(&f), SCRIPT_UNINSTALL);  /* unticked */
    f.enabled = 1;
    f.found = 0;
    CHECK_EQ(script_decide(&f), SCRIPT_UNINSTALL);  /* its DLL is gone */
    f.found = 1;
    f.installed = 0;
    f.enabled = 0;
    CHECK_EQ(script_decide(&f), SCRIPT_NONE);       /* off and not installed */
    f.enabled = 1;
    f.has_install = 0;
    CHECK_EQ(script_decide(&f), SCRIPT_NONE);       /* no install script */
    f.installed = 1;
    f.installed_version = "0.9";
    CHECK_EQ(script_decide(&f), SCRIPT_NONE);       /* installed, the new version has no install script */
}

TEST(scripts_crlf_and_bom)
{
    char out[64];
    const char *in = "\xEF\xBB\xBF@echo off\n:a\r\nexit /b 0\rx";
    size_t n = script_crlf(in, strlen(in), out, sizeof out);
    CHECK_STR(out, "@echo off\r\n:a\r\nexit /b 0\r\nx\r\n");
    CHECK_EQ(n, strlen("@echo off\r\n:a\r\nexit /b 0\r\nx\r\n"));
    CHECK_EQ(script_crlf("abc\n", 4, out, 5), 0);  /* too small */
}

TEST(scripts_risky_words)
{
    const char *ok = "@echo off\r\ncurl.exe -L -o x.zip https://example.org/x.zip\r\ncopy /y a b\r\n";
    CHECK(script_risky(ok, strlen(ok)) == NULL);
    const char *bad = "@echo off\r\nCertUtil -urlcache -f http://x/y.exe y.exe\r\n";
    CHECK_STR(script_risky(bad, strlen(bad)), "certutil -urlcache");
    const char *hash = "certutil -hashfile x.zip SHA256\r\n";
    CHECK(script_risky(hash, strlen(hash)) == NULL);
    const char *ps = "powershell -ExecutionPolicy Bypass -File x.ps1\r\n";
    CHECK_STR(script_risky(ps, strlen(ps)), "-ExecutionPolicy Bypass");
    const char *enc = "powershell -enc AAAA\r\n";
    CHECK_STR(script_risky(enc, strlen(enc)), "-enc");
}

/* ---- a game folder in %TEMP% ---- */

typedef struct Game {
    wchar_t dir[MAX_PATH], plugins[MAX_PATH], folder[MAX_PATH];
} Game;

static void make_game(Game *g)
{
    static int counter;
    GetTempPathW(MAX_PATH, g->dir);
    swprintf(g->dir + wcslen(g->dir), 64, L"ron_scripts (x86) %lu_%d", GetCurrentProcessId(), ++counter);
    CreateDirectoryW(g->dir, NULL);
    swprintf(g->plugins, MAX_PATH, L"%ls\\plugins", g->dir);
    CreateDirectoryW(g->plugins, NULL);
    swprintf(g->folder, MAX_PATH, L"%ls\\Foo Files", g->plugins);
    CreateDirectoryW(g->folder, NULL);
}

static void put(const wchar_t *dir, const wchar_t *rel, const char *text)
{
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\%ls", dir, rel);
    FILE *f = _wfopen(p, L"wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static int has(const wchar_t *dir, const wchar_t *rel)
{
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\%ls", dir, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static size_t get(const wchar_t *dir, const wchar_t *rel, char *buf, size_t cap)
{
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\%ls", dir, rel);
    buf[0] = 0;
    FILE *f = _wfopen(p, L"rb");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return n;
}

static void gone(const wchar_t *dir, const wchar_t *rel)
{
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\%ls", dir, rel);
    DeleteFileW(p);
}

/* LF line endings on purpose: the loader makes them CRLF. Relative paths: ..\.. is the game folder. */
static const char k_install[] =
    "@echo off\n"
    "echo installing %RON_VERSION% over [%RON_OLD_VERSION%]\n"
    "if not exist \"..\\.keep\\Foo Files\" exit /b 7\n"
    "goto write\n"
    "exit /b 9\n"
    ":write\n"
    ">..\\..\\installed.txt echo %RON_VERSION%\n"
    ">..\\..\\old.txt echo [%RON_OLD_VERSION%]\n"
    "exit /b 0\n";
static const char k_uninstall[] =
    "@echo off\n"
    "echo uninstalling\n"
    "del ..\\..\\installed.txt\n"
    "echo done>..\\..\\uninstalled.txt\n"
    "exit /b 0\n";

static ScriptItem item(const char *version, int enabled)
{
    ScriptItem it;
    memset(&it, 0, sizeof it);
    it.id = L"Foo";
    it.name = "Foo";
    it.version = version;
    it.folder = "Foo Files";
    it.enabled = enabled;
    return it;
}

static int settle(Game *g, ScriptItem *it, int n) { return scripts_settle(g->plugins, it, n, 20000, 0); }

TEST(scripts_state_roundtrip)
{
    Game g;
    make_game(&g);
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\installed.txt", g.plugins);
    CHECK(script_state_write(p, "2026.12.01", "RON Revived"));
    char v[32], f[64];
    CHECK(script_state_read(p, v, sizeof v, f, sizeof f));
    CHECK_STR(v, "2026.12.01");
    CHECK_STR(f, "RON Revived");
    swprintf(p, MAX_PATH, L"%ls\\none.txt", g.plugins);
    CHECK(!script_state_read(p, v, sizeof v, f, sizeof f));
}

TEST(scripts_install_then_nothing)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", k_install);
    put(g.folder, L"uninstall.rbat", k_uninstall);
    ScriptItem it = item("1.0", 1);
    CHECK_EQ(settle(&g, &it, 1), 0);
    CHECK_EQ(it.enabled, 1);
    CHECK_EQ(it.has_install, 1);
    CHECK_STR(it.note, "");
    char buf[256];
    get(g.dir, L"installed.txt", buf, sizeof buf);
    CHECK_STR(buf, "1.0\r\n");
    get(g.dir, L"old.txt", buf, sizeof buf);
    CHECK_STR(buf, "[]\r\n");
    CHECK(has(g.plugins, L".cache\\scripts\\Foo\\installed.txt"));
    CHECK(has(g.plugins, L".cache\\scripts\\Foo\\uninstall.rbat"));  /* kept for when the folder goes */
    CHECK(has(g.plugins, L".cache\\scripts\\Foo\\install.log"));
    CHECK(!has(g.plugins, L".cache\\scripts\\Foo\\install.cmd"));     /* the copy is removed */
    get(g.plugins, L".cache\\scripts\\Foo\\install.log", buf, sizeof buf);
    CHECK(strstr(buf, "installing 1.0 over []") != NULL);

    gone(g.dir, L"installed.txt");
    ScriptItem again = item("1.0", 1);
    CHECK_EQ(settle(&g, &again, 1), 0);
    CHECK(!has(g.dir, L"installed.txt"));  /* installed already: nothing ran */
}

TEST(scripts_untick_uninstalls)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", k_install);
    put(g.folder, L"uninstall.rbat", k_uninstall);
    ScriptItem it = item("1.0", 1);
    settle(&g, &it, 1);
    CHECK(has(g.dir, L"installed.txt"));
    it = item("1.0", 0);
    CHECK_EQ(settle(&g, &it, 1), 0);
    CHECK_EQ(it.enabled, 0);
    CHECK(!has(g.dir, L"installed.txt"));
    CHECK(has(g.dir, L"uninstalled.txt"));
    CHECK(!has(g.plugins, L".cache\\scripts\\Foo\\installed.txt"));
    CHECK(has(g.plugins, L".keep\\Foo Files"));  /* the plugin's backups stay */

    gone(g.dir, L"uninstalled.txt");
    it = item("1.0", 0);
    settle(&g, &it, 1);
    CHECK(!has(g.dir, L"uninstalled.txt"));  /* off and not installed: nothing ran */
}

TEST(scripts_install_fails_turns_off)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", "@echo off\necho half>..\\..\\installed.txt\necho broken\nexit /b 2\n");
    put(g.folder, L"uninstall.rbat", k_uninstall);
    ScriptItem it = item("1.0", 1);
    CHECK_EQ(settle(&g, &it, 1), 1);
    CHECK_EQ(it.enabled, 0);
    CHECK(strstr(it.note, "Install script failed (exit 2)") != NULL);
    CHECK(!has(g.dir, L"installed.txt"));   /* undone by the uninstall script */
    CHECK(has(g.dir, L"uninstalled.txt"));
    CHECK(!has(g.plugins, L".cache\\scripts\\Foo\\installed.txt"));
}

TEST(scripts_uninstall_fails_ticks_again)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", k_install);
    put(g.folder, L"uninstall.rbat", "@echo off\nexit /b 4\n");
    ScriptItem it = item("1.0", 1);
    settle(&g, &it, 1);
    it = item("1.0", 0);
    CHECK_EQ(settle(&g, &it, 1), 1);
    CHECK_EQ(it.enabled, 1);
    CHECK(strstr(it.note, "Uninstall script failed (exit 4)") != NULL);
    CHECK(has(g.plugins, L".cache\\scripts\\Foo\\installed.txt"));  /* still installed */
}

TEST(scripts_gone_plugin_uninstalls_from_copy)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", k_install);
    put(g.folder, L"uninstall.rbat", k_uninstall);
    ScriptItem it = item("1.0", 1);
    settle(&g, &it, 1);
    gone(g.folder, L"install.rbat");
    gone(g.folder, L"uninstall.rbat");
    RemoveDirectoryW(g.folder);
    CHECK(!has(g.plugins, L"Foo Files"));
    CHECK_EQ(settle(&g, NULL, 0), 0);  /* Foo is no longer in the list */
    CHECK(!has(g.dir, L"installed.txt"));
    CHECK(has(g.dir, L"uninstalled.txt"));  /* the kept copy ran, its relative paths held */
    CHECK(!has(g.plugins, L"Foo Files"));    /* the folder made for the run is gone again */
    CHECK(!has(g.plugins, L".cache\\scripts\\Foo\\installed.txt"));
}

TEST(scripts_new_version_reinstalls)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", k_install);
    ScriptItem it = item("1.0", 1);
    settle(&g, &it, 1);
    it = item("1.1", 1);
    CHECK_EQ(settle(&g, &it, 1), 0);
    char buf[64];
    get(g.dir, L"installed.txt", buf, sizeof buf);
    CHECK_STR(buf, "1.1\r\n");
    get(g.dir, L"old.txt", buf, sizeof buf);
    CHECK_STR(buf, "[1.0]\r\n");
    CHECK(!has(g.plugins, L".cache\\scripts\\Foo\\uninstall.rbat"));  /* no uninstall script to keep */
}

TEST(scripts_no_input_no_hang)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", "@echo off\nset /p X=Type something: \npause\nexit /b 0\n");
    ScriptItem it = item("1.0", 1);
    CHECK_EQ(settle(&g, &it, 1), 0);
    CHECK_EQ(it.enabled, 1);
}

TEST(scripts_timeout_turns_off)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", "@echo off\nping -n 30 127.0.0.1 >nul\nexit /b 0\n");
    ScriptItem it = item("1.0", 1);
    CHECK_EQ(scripts_settle(g.plugins, &it, 1, 500, 0), 1);
    CHECK_EQ(it.enabled, 0);
    CHECK(strstr(it.note, "timed out") != NULL);
}

TEST(scripts_risky_note)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", "@echo off\nrem bitsadmin /transfer x\nexit /b 0\n");
    ScriptItem it = item("1.0", 1);
    settle(&g, &it, 1);
    CHECK_EQ(it.enabled, 1);
    CHECK(strstr(it.note, "bitsadmin") != NULL);
}

TEST(scripts_no_folder_no_scripts)
{
    Game g;
    make_game(&g);
    put(g.folder, L"install.rbat", k_install);
    ScriptItem it = item("1.0", 1);
    it.folder = "";
    CHECK_EQ(settle(&g, &it, 1), 0);
    CHECK_EQ(it.has_install, 0);
    CHECK(!has(g.dir, L"installed.txt"));
}
