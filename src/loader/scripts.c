#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader/scripts.h"
#include "loader/log.h"

#define SCRIPT_MAX_BYTES (256 * 1024)
#define LOG_MAX_BYTES (16 * 1024)
#define LOG_MAX_LINES 40
#define RESTART_WAIT_MS 15000

enum { RUN_START_FAILED = -1, RUN_TIMED_OUT = -2, RUN_NO_SCRIPT = -3 };

ScriptAction script_decide(const ScriptFacts *f)
{
    const char *v = f->version ? f->version : "", *iv = f->installed_version ? f->installed_version : "";
    if (f->installed && (!f->found || !f->enabled))
        return SCRIPT_UNINSTALL;
    if (f->found && f->enabled && f->has_install && (!f->installed || strcmp(v, iv) != 0))
        return SCRIPT_INSTALL;
    return SCRIPT_NONE;
}

size_t script_crlf(const char *in, size_t len, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    int at_line_start = 1;
    if (len >= 3 && (unsigned char)in[0] == 0xEF && (unsigned char)in[1] == 0xBB && (unsigned char)in[2] == 0xBF)
        i = 3;
    for (; i < len; i++) {
        char c = in[i];
        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < len && in[i + 1] == '\n')
                i++;
            if (o + 2 >= cap)
                return 0;
            out[o++] = '\r';
            out[o++] = '\n';
            at_line_start = 1;
        } else {
            if (o + 1 >= cap)
                return 0;
            out[o++] = c;
            at_line_start = 0;
        }
    }
    if (!at_line_start) {  /* a last line without an ending gets one */
        if (o + 2 >= cap)
            return 0;
        out[o++] = '\r';
        out[o++] = '\n';
    }
    if (o >= cap)
        return 0;
    out[o] = 0;
    return o;
}

static const char *ci_find(const char *text, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    for (size_t i = 0; n && i + n <= len; i++)
        if (_strnicmp(text + i, needle, n) == 0)
            return text + i;
    return NULL;
}

const char *script_risky(const char *text, size_t len)
{
    /* what antivirus programs look for in downloaders; the text to find, then the name to show */
    static const char *const k[][2] = {
        {"-urlcache", "certutil -urlcache"},  /* certutil -hashfile is fine */
        {"certutil -decode", "certutil -decode"},
        {"certutil.exe -decode", "certutil -decode"},
        {"bitsadmin", "bitsadmin"},
        {"mshta", "mshta"},
        {"regsvr32", "regsvr32"},
        {"-encodedcommand", "-EncodedCommand"},
        {" -enc ", "-enc"},
        {" -ec ", "-ec"},
        {"bypass", "-ExecutionPolicy Bypass"},
        {"downloadstring", "DownloadString"},
        {"downloadfile", "DownloadFile"},
        {"invoke-expression", "Invoke-Expression"},
        {"iex(", "IEX"},
        {"iex (", "IEX"},
        {"|iex", "IEX"},
        {"| iex", "IEX"},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (ci_find(text, len, k[i][0]))
            return k[i][1];
    return NULL;
}

static char *read_file(const wchar_t *path, size_t max, size_t *len)
{
    FILE *f = _wfopen(path, L"rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = n >= 0 && (size_t)n <= max ? malloc((size_t)n + 1) : NULL;
    if (buf) {
        *len = fread(buf, 1, (size_t)n, f);
        buf[*len] = 0;
    }
    fclose(f);
    return buf;
}

static int write_file(const wchar_t *path, const char *text, size_t len)
{
    FILE *f = _wfopen(path, L"wb");
    if (!f)
        return 0;
    int ok = fwrite(text, 1, len, f) == len;
    if (fclose(f) != 0)
        ok = 0;
    return ok;
}

static void copy_value(char *out, size_t cap, const char *s, const char *e)
{
    size_t n = (size_t)(e - s);
    if (n >= cap)
        n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

int script_state_read(const wchar_t *path, char *version, size_t vcap, char *folder, size_t fcap)
{
    size_t len = 0;
    char *text = read_file(path, 4096, &len);
    if (!text)
        return 0;
    version[0] = folder[0] = 0;
    for (char *p = text; p < text + len;) {
        char *eol = memchr(p, '\n', (size_t)(text + len - p));
        char *e = eol ? eol : text + len;
        char *next = eol ? eol + 1 : text + len;
        while (e > p && (e[-1] == '\r' || e[-1] == ' '))
            e--;
        if (e - p > 8 && strncmp(p, "version=", 8) == 0)
            copy_value(version, vcap, p + 8, e);
        else if (e - p > 7 && strncmp(p, "folder=", 7) == 0)
            copy_value(folder, fcap, p + 7, e);
        p = next;
    }
    free(text);
    return 1;
}

int script_state_write(const wchar_t *path, const char *version, const char *folder)
{
    char text[256];
    int n = snprintf(text, sizeof text, "version=%s\r\nfolder=%s\r\n", version ? version : "", folder ? folder : "");
    return n > 0 && (size_t)n < sizeof text && write_file(path, text, (size_t)n);
}

/* ---- running a script ---- */

static void widen(const char *s, wchar_t *out, int cap)
{
    if (MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, out, cap) <= 0)
        out[0] = 0;
}

static int exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

/* A Folder from a state file: one plain folder name, as the ini's own Folder must be. */
static int folder_ok(const char *f)
{
    return f[0] && !strpbrk(f, "\\/:*?\"<>|") && strcmp(f, ".") != 0 && strcmp(f, "..") != 0;
}

/* The process that started this one is still closing when it is the game that restarted (Apply and
   Restart) or the game's launcher (which ends once the game runs): the files it holds, its own exe
   included, are free once it is gone. Waits only for a parent whose exe is inside the game folder,
   so Steam or a tool that starts the game is never waited for. */
static void wait_for_parent_in_game_folder(void)
{
    wchar_t dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t *slash = n && n < MAX_PATH ? wcsrchr(dir, L'\\') : NULL;
    if (!slash)
        return;
    slash[1] = 0;  /* the game folder, with its backslash */
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return;
    DWORD self = GetCurrentProcessId(), parent = 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !parent; ok = Process32NextW(snap, &pe))
        if (pe.th32ProcessID == self)
            parent = pe.th32ParentProcessID;
    CloseHandle(snap);
    HANDLE h = parent ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent) : NULL;
    if (!h)
        return;
    wchar_t exe[MAX_PATH];
    DWORD len = MAX_PATH;
    size_t dl = wcslen(dir);
    if (QueryFullProcessImageNameW(h, 0, exe, &len) && len > dl &&
        CompareStringOrdinal(exe, (int)dl, dir, (int)dl, TRUE) == CSTR_EQUAL) {
        char name[MAX_PATH];
        if (WideCharToMultiByte(CP_UTF8, 0, exe + dl, -1, name, sizeof name, NULL, NULL) <= 0)
            name[0] = 0;
        log_line("loader", "scripts: waiting for %s, which started this game, to close", name);
        if (WaitForSingleObject(h, RESTART_WAIT_MS) == WAIT_TIMEOUT)
            log_line("loader", "scripts: it is still open after %d s; running them anyway", RESTART_WAIT_MS / 1000);
    }
    CloseHandle(h);
}

/* The script's output into loader.log, under the plugin's name (cmd writes the OEM code page). */
static void log_output(const char *name, const char *what, const wchar_t *path)
{
    size_t len = 0;
    char *raw = read_file(path, (size_t)-1 / 2, &len);
    if (!raw)
        return;
    size_t start = len > LOG_MAX_BYTES ? len - LOG_MAX_BYTES : 0;
    int lines = 0, skipped = 0;
    for (char *p = raw + start; p < raw + len;) {
        char *eol = memchr(p, '\n', (size_t)(raw + len - p));
        char *e = eol ? eol : raw + len;
        char *next = eol ? eol + 1 : raw + len;
        while (e > p && (e[-1] == '\r' || e[-1] == ' '))
            e--;
        if (e > p) {
            if (lines < LOG_MAX_LINES) {
                wchar_t w[512];
                char u[1024];
                int wn = MultiByteToWideChar(CP_OEMCP, 0, p, (int)(e - p < 500 ? e - p : 500), w, 511);
                w[wn > 0 ? wn : 0] = 0;
                if (WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, NULL, NULL) <= 0)
                    u[0] = 0;
                log_line(name, "%s: %s", what, u);
                lines++;
            } else {
                skipped++;
            }
        }
        p = next;
    }
    if (skipped)
        log_line(name, "%s: %d more lines in its log", what, skipped);
    free(raw);
}

typedef struct Run {
    const wchar_t *plugins_dir;
    const wchar_t *id;
    const char *name, *folder, *version, *old_version;
    unsigned timeout_ms;
    int show_window;
    char risky[48];  /* out */
} Run;

static void state_dir(const Run *r, wchar_t *out)
{
    _snwprintf(out, MAX_PATH, L"%ls\\.cache", r->plugins_dir);
    out[MAX_PATH - 1] = 0;
    CreateDirectoryW(out, NULL);
    wcsncat(out, L"\\scripts", MAX_PATH - wcslen(out) - 1);
    CreateDirectoryW(out, NULL);
    wcsncat(out, L"\\", MAX_PATH - wcslen(out) - 1);
    wcsncat(out, r->id, MAX_PATH - wcslen(out) - 1);
    CreateDirectoryW(out, NULL);
}

/* Runs install.rbat or uninstall.rbat of r's plugin. Returns its exit code or RUN_*. */
static int run_script(Run *r, int install)
{
    const wchar_t *file = install ? L"install.rbat" : L"uninstall.rbat";
    const char *what = install ? "install script" : "uninstall script";
    wchar_t wfolder[64], work[MAX_PATH], src[MAX_PATH], state[MAX_PATH], copy[MAX_PATH], logp[MAX_PATH];
    widen(r->folder, wfolder, 64);
    _snwprintf(work, MAX_PATH, L"%ls\\%ls", r->plugins_dir, wfolder);
    work[MAX_PATH - 1] = 0;
    state_dir(r, state);
    _snwprintf(src, MAX_PATH, L"%ls\\%ls", work, file);
    src[MAX_PATH - 1] = 0;
    if (!install && !exists(src)) {  /* the folder is gone or has none: the copy kept at install */
        _snwprintf(src, MAX_PATH, L"%ls\\uninstall.rbat", state);
        src[MAX_PATH - 1] = 0;
    }
    size_t len = 0;
    char *text = exists(src) ? read_file(src, SCRIPT_MAX_BYTES, &len) : NULL;
    if (!text)
        return RUN_NO_SCRIPT;
    char *crlf = malloc(len * 2 + 3);
    size_t clen = crlf ? script_crlf(text, len, crlf, len * 2 + 3) : 0;
    const char *risk = script_risky(text, len);
    free(text);
    r->risky[0] = 0;
    if (risk) {
        snprintf(r->risky, sizeof r->risky, "%s", risk);
        log_line("loader", "%s: its %s uses %s, which antivirus programs flag", r->name, what, risk);
    }
    _snwprintf(copy, MAX_PATH, L"%ls\\%ls.cmd", state, install ? L"install" : L"uninstall");
    _snwprintf(logp, MAX_PATH, L"%ls\\%ls.log", state, install ? L"install" : L"uninstall");
    copy[MAX_PATH - 1] = logp[MAX_PATH - 1] = 0;
    int ok = clen && write_file(copy, crlf, clen);
    free(crlf);
    if (!ok)
        return RUN_START_FAILED;

    /* its own folder, also for an uninstall after the folder was deleted: relative paths hold */
    int made = 0;
    if (!exists(work))
        made = CreateDirectoryW(work, NULL);
    wchar_t keep[MAX_PATH];
    _snwprintf(keep, MAX_PATH, L"%ls\\.keep", r->plugins_dir);
    keep[MAX_PATH - 1] = 0;
    CreateDirectoryW(keep, NULL);
    wcsncat(keep, L"\\", MAX_PATH - wcslen(keep) - 1);
    wcsncat(keep, wfolder, MAX_PATH - wcslen(keep) - 1);
    CreateDirectoryW(keep, NULL);

    wchar_t v[32], ov[32];
    widen(r->version, v, 32);
    widen(r->old_version, ov, 32);
    SetEnvironmentVariableW(L"RON_VERSION", v[0] ? v : NULL);
    SetEnvironmentVariableW(L"RON_OLD_VERSION", ov[0] ? ov : NULL);

    wchar_t cmd_exe[MAX_PATH], line[4 * MAX_PATH + 160], title[160], wname[64];
    GetSystemDirectoryW(cmd_exe, MAX_PATH - 10);
    wcsncat(cmd_exe, L"\\cmd.exe", MAX_PATH - wcslen(cmd_exe) - 1);
    /* /s: the outer quotes go and the rest stays as written; no input, so pause and set /p return */
    _snwprintf(line, sizeof line / sizeof line[0],
               L"\"%ls\" /d /s /c \"echo RoN Plugin Loader: running a plugin's %ls script. This window closes by itself.& "
               L"\"%ls\" <nul >\"%ls\" 2>&1\"",
               cmd_exe, install ? L"install" : L"uninstall", copy, logp);
    line[sizeof line / sizeof line[0] - 1] = 0;
    widen(r->name, wname, 64);
    _snwprintf(title, 160, L"RoN Plugin Loader: %ls %ls", install ? L"installing" : L"uninstalling", wname);
    title[159] = 0;

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNOACTIVATE;
    si.lpTitle = title;
    PROCESS_INFORMATION pi;
    DWORD flags = CREATE_SUSPENDED | (r->show_window ? CREATE_NEW_CONSOLE : CREATE_NO_WINDOW);
    if (install && r->old_version && r->old_version[0])
        log_line("loader", "%s: running its %s (version %s replaces %s)", r->name, what,
                 r->version && r->version[0] ? r->version : "none", r->old_version);
    else
        log_line("loader", "%s: running its %s", r->name, what);
    DWORD t0 = GetTickCount();
    int result;
    if (!CreateProcessW(cmd_exe, line, NULL, NULL, FALSE, flags, NULL, work, &si, &pi)) {
        log_line("loader", "%s: could not start cmd.exe (error %lu)", r->name, GetLastError());
        result = RUN_START_FAILED;
    } else {
        /* a job, so a timeout also ends what the script started; finished scripts leave theirs alone */
        HANDLE job = CreateJobObjectW(NULL, NULL);
        if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
            CloseHandle(job);
            job = NULL;
        }
        ResumeThread(pi.hThread);
        if (WaitForSingleObject(pi.hProcess, r->timeout_ms) == WAIT_TIMEOUT) {
            if (job)
                TerminateJobObject(job, 1);
            else
                TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            result = RUN_TIMED_OUT;
        } else {
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            result = (int)code;
        }
        if (job)
            CloseHandle(job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    SetEnvironmentVariableW(L"RON_VERSION", NULL);
    SetEnvironmentVariableW(L"RON_OLD_VERSION", NULL);
    DeleteFileW(copy);
    if (made)
        RemoveDirectoryW(work);  /* only while empty */
    log_output(r->name, what, logp);
    unsigned ms = (unsigned)(GetTickCount() - t0);
    if (result == RUN_TIMED_OUT)
        log_line("loader", "%s: its %s timed out after %u s and was stopped", r->name, what, ms / 1000);
    else if (result != RUN_START_FAILED)
        log_line("loader", "%s: its %s exited with %d after %u.%u s", r->name, what, result, ms / 1000, ms % 1000 / 100);
    return result;
}

static void failure_note(char *note, size_t cap, const char *what, int rc, const char *then)
{
    if (rc == RUN_TIMED_OUT)
        snprintf(note, cap, "%s timed out, so %s.", what, then);
    else if (rc == RUN_START_FAILED || rc == RUN_NO_SCRIPT)
        snprintf(note, cap, "%s could not run, so %s.", what, then);
    else
        snprintf(note, cap, "%s failed (exit %d), so %s.", what, rc, then);
}

static void state_paths(const wchar_t *plugins_dir, const wchar_t *id, wchar_t *installed, wchar_t *kept)
{
    _snwprintf(installed, MAX_PATH, L"%ls\\.cache\\scripts\\%ls\\installed.txt", plugins_dir, id);
    _snwprintf(kept, MAX_PATH, L"%ls\\.cache\\scripts\\%ls\\uninstall.rbat", plugins_dir, id);
    installed[MAX_PATH - 1] = kept[MAX_PATH - 1] = 0;
}

static void forget(const wchar_t *plugins_dir, const wchar_t *id)
{
    wchar_t installed[MAX_PATH], kept[MAX_PATH];
    state_paths(plugins_dir, id, installed, kept);
    DeleteFileW(installed);
    DeleteFileW(kept);
}

typedef struct Plan {
    ScriptAction act;
    int installed;
    char old_version[32], folder[64];
} Plan;

int scripts_settle(const wchar_t *plugins_dir, ScriptItem *items, int n, unsigned timeout_ms, int show_window)
{
    static Plan plan[128];
    static wchar_t orphan[64][64];
    static char orphan_folder[64][64], orphan_version[64][32];
    if (n > 128)
        n = 128;
    int jobs = 0, flips = 0, n_orphans = 0;
    for (int i = 0; i < n; i++) {
        ScriptItem *it = &items[i];
        Plan *p = &plan[i];
        memset(p, 0, sizeof *p);
        it->has_install = 0;
        it->note[0] = 0;
        if (it->folder && it->folder[0]) {
            wchar_t wf[64], path[MAX_PATH];
            widen(it->folder, wf, 64);
            _snwprintf(path, MAX_PATH, L"%ls\\%ls\\install.rbat", plugins_dir, wf);
            path[MAX_PATH - 1] = 0;
            it->has_install = exists(path);
        }
        wchar_t installed[MAX_PATH], kept[MAX_PATH];
        state_paths(plugins_dir, it->id, installed, kept);
        p->installed = script_state_read(installed, p->old_version, sizeof p->old_version, p->folder, sizeof p->folder);
        if (it->folder && it->folder[0])
            snprintf(p->folder, sizeof p->folder, "%s", it->folder);  /* the ini's Folder wins */
        ScriptFacts f = {1, it->enabled, it->has_install, p->installed, it->version, p->old_version};
        p->act = folder_ok(p->folder) ? script_decide(&f) : SCRIPT_NONE;
        jobs += p->act != SCRIPT_NONE;
    }
    /* installed plugins that are no longer in the list: their DLL is gone */
    wchar_t pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%ls\\.cache\\scripts\\*", plugins_dir);
    pattern[MAX_PATH - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.' || wcslen(fd.cFileName) >= 64)
                continue;
            int listed = 0;
            for (int i = 0; i < n && !listed; i++)
                listed = CompareStringOrdinal(items[i].id, -1, fd.cFileName, -1, TRUE) == CSTR_EQUAL;
            wchar_t installed[MAX_PATH], kept[MAX_PATH];
            state_paths(plugins_dir, fd.cFileName, installed, kept);
            if (listed || n_orphans >= 64 ||
                !script_state_read(installed, orphan_version[n_orphans], 32, orphan_folder[n_orphans], 64))
                continue;
            if (!folder_ok(orphan_folder[n_orphans])) {
                DeleteFileW(installed);
                continue;
            }
            wcscpy(orphan[n_orphans++], fd.cFileName);
            jobs++;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!jobs)
        return 0;

    wait_for_parent_in_game_folder();
    /* uninstalls first: what a plugin turned off put in place is gone before another's install */
    for (int i = 0; i < n; i++) {
        ScriptItem *it = &items[i];
        if (plan[i].act != SCRIPT_UNINSTALL)
            continue;
        Run r = {plugins_dir, it->id, it->name, plan[i].folder, it->version, plan[i].old_version, timeout_ms, show_window, ""};
        int rc = run_script(&r, 0);
        if (rc == 0 || rc == RUN_NO_SCRIPT) {
            forget(plugins_dir, it->id);
        } else {
            it->enabled = 1;  /* still installed: it stays on, so the list shows what is installed */
            flips++;
            failure_note(it->note, sizeof it->note, "Uninstall script", rc, "it stays on");
        }
    }
    for (int k = 0; k < n_orphans; k++) {
        char name[64];
        if (WideCharToMultiByte(CP_UTF8, 0, orphan[k], -1, name, sizeof name, NULL, NULL) <= 0)
            snprintf(name, sizeof name, "plugin");
        log_line("loader", "%s: its DLL is gone, so it is uninstalled", name);
        Run r = {plugins_dir, orphan[k], name, orphan_folder[k], "", orphan_version[k], timeout_ms, show_window, ""};
        int rc = run_script(&r, 0);
        if (rc != 0 && rc != RUN_NO_SCRIPT)
            log_line("loader", "%s: its uninstall script failed; what it installed may still be in place", name);
        forget(plugins_dir, orphan[k]);  /* nothing left to run it from next time either way */
    }
    for (int i = 0; i < n; i++) {
        ScriptItem *it = &items[i];
        if (plan[i].act != SCRIPT_INSTALL)
            continue;
        Run r = {plugins_dir, it->id, it->name, plan[i].folder, it->version, plan[i].installed ? plan[i].old_version : "",
                 timeout_ms, show_window, ""};
        int rc = run_script(&r, 1);
        wchar_t installed[MAX_PATH], kept[MAX_PATH], src[MAX_PATH], wf[64];
        state_paths(plugins_dir, it->id, installed, kept);
        widen(plan[i].folder, wf, 64);
        _snwprintf(src, MAX_PATH, L"%ls\\%ls\\uninstall.rbat", plugins_dir, wf);
        src[MAX_PATH - 1] = 0;
        if (rc == 0) {
            script_state_write(installed, it->version, plan[i].folder);
            if (exists(src))
                CopyFileW(src, kept, FALSE);  /* for when the plugin's folder is deleted */
            else
                DeleteFileW(kept);
            if (r.risky[0])
                snprintf(it->note, sizeof it->note, "Its install script uses %s, which antivirus programs flag.", r.risky);
            continue;
        }
        /* a failed install is undone by the uninstall script and the plugin goes off */
        failure_note(it->note, sizeof it->note, "Install script", rc, "it was turned off");
        Run u = r;
        int urc = run_script(&u, 0);
        if (urc != 0 && urc != RUN_NO_SCRIPT)
            log_line("loader", "%s: its uninstall script failed too; what the install did may still be in place", it->name);
        forget(plugins_dir, it->id);
        it->enabled = 0;
        flips++;
    }
    return flips;
}
