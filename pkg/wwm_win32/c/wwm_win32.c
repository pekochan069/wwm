#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <limits.h>
#include <errno.h>
#include <io.h>
#include <objbase.h>
#include <stdio.h>
#include <wctype.h>

#define PATH_CAP 32768
static HANDLE instance_mutex;
static const wchar_t lock_name[] = L"Local\\wwm.daemon.lock";
static const wchar_t run_key[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

void wwm_win32_hide_console(void) {
  HWND con = GetConsoleWindow();
  if (con) {
    ShowWindow(con, SW_HIDE);
    FreeConsole();
  }
}

int wwm_win32_is_running(void) {
  HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, lock_name);
  if (!m)
    return 0;
  CloseHandle(m);
  return 1;
}

static BOOL wide(const char *s, size_t len, wchar_t *out, int cap) {
  if (!len || len > INT_MAX)
    return FALSE;
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, out,
                              cap - 1);
  out[n] = 0;
  return n && !wmemchr(out, 0, n);
}

static BOOL module_path(wchar_t *exe) {
  DWORD n = GetModuleFileNameW(NULL, exe, PATH_CAP);
  return n && n < PATH_CAP;
}

static BOOL absolute_path(const char *path, size_t len, wchar_t *out) {
  wchar_t input[PATH_CAP];
  if (!wide(path, len, input, PATH_CAP) || wcschr(input, L'"'))
    return FALSE;
  DWORD n = GetFullPathNameW(input, PATH_CAP, out, NULL);
  return n && n < PATH_CAP;
}

static int path_bytes(const wchar_t *path, char *buf, size_t cap) {
  if (!cap || cap > INT_MAX)
    return 0;
  return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path,
                             (int)wcslen(path), buf, (int)cap, NULL, NULL);
}

int wwm_win32_exe_dir(char *buf, size_t cap) {
  wchar_t exe[PATH_CAP];
  if (!module_path(exe))
    return 0;
  wchar_t *sep = wcsrchr(exe, L'\\');
  if (!sep)
    return 0;
  *sep = 0;
  return path_bytes(exe, buf, cap);
}

int wwm_win32_full_path(const char *path, size_t len, char *buf, size_t cap) {
  wchar_t out[PATH_CAP];
  return absolute_path(path, len, out) ? path_bytes(out, buf, cap) : 0;
}

static BOOL daemon_command(wchar_t *exe, wchar_t *cmd, const wchar_t *ready,
                           const char *config, size_t len) {
  wchar_t path[PATH_CAP] = {0};
  if (!module_path(exe) || (len && !absolute_path(config, len, path)))
    return FALSE;
  int n = swprintf(cmd, PATH_CAP, L"\"%ls\" --daemon%ls%ls%ls%ls%ls%ls", exe,
                   ready ? L" --ready-event \"" : L"", ready ? ready : L"",
                   ready ? L"\"" : L"", len ? L" --config \"" : L"", path,
                   len ? L"\"" : L"");
  return n > 0 && n < PATH_CAP - 1;
}

static HANDLE bar_process;
static DWORD bar_pid;
static BOOL bar_stopping;
static ULONGLONG bar_stop_deadline;

static void release_bar_process(void) {
  CloseHandle(bar_process);
  bar_process = NULL;
  bar_pid = 0;
  bar_stopping = FALSE;
}

int wwm_win32_bar_running(void) {
  if (!bar_process)
    return 0;
  if (WaitForSingleObject(bar_process, 0) != WAIT_TIMEOUT) {
    release_bar_process();
    return 0;
  }
  if (bar_stopping && GetTickCount64() >= bar_stop_deadline)
    TerminateProcess(bar_process, 0);
  return 1;
}

int wwm_win32_bar_start(unsigned port, const char *config, size_t len,
                        unsigned explicit_config) {
  if (wwm_win32_bar_running())
    return !bar_stopping;
  wchar_t exe[PATH_CAP], cmd[PATH_CAP], path[PATH_CAP] = {0};
  if (!module_path(exe))
    return 0;
  wchar_t *sep = wcsrchr(exe, L'\\');
  static const wchar_t name[] = L"wwmbar.exe";
  if (!sep || sep + 1 - exe + ARRAYSIZE(name) > PATH_CAP)
    return 0;
  wmemcpy(sep + 1, name, ARRAYSIZE(name));
  BOOL use_config = explicit_config && len;
  if (use_config && !absolute_path(config, len, path))
    return 0;
  int n = swprintf(cmd, PATH_CAP, L"\"%ls\" --port %u --parent-pid %lu%ls%ls%ls",
                   exe, port, GetCurrentProcessId(),
                   use_config ? L" --config \"" : L"", path, use_config ? L"\"" : L"");
  if (n <= 0 || n >= PATH_CAP)
    return 0;
  STARTUPINFOW si = {0};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi;
  if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL,
                      &si, &pi))
    return 0;
  bar_process = pi.hProcess;
  bar_pid = pi.dwProcessId;
  CloseHandle(pi.hThread);
  return 1;
}

static BOOL CALLBACK close_bar_window(HWND hwnd, LPARAM unused) {
  (void)unused;
  DWORD pid = 0;
  wchar_t name[64];
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == bar_pid && GetClassNameW(hwnd, name, ARRAYSIZE(name)) &&
      !wcscmp(name, L"WwmStatusBar"))
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
  return TRUE;
}

void wwm_win32_bar_stop_async(void) {
  if (!wwm_win32_bar_running() || bar_stopping)
    return;
  EnumWindows(close_bar_window, 0);
  bar_stopping = TRUE;
  bar_stop_deadline = GetTickCount64() + 1500;
}

void wwm_win32_bar_stop(void) {
  if (!wwm_win32_bar_running())
    return;
  EnumWindows(close_bar_window, 0);
  if (WaitForSingleObject(bar_process, 1500) == WAIT_TIMEOUT) {
    TerminateProcess(bar_process, 0);
    WaitForSingleObject(bar_process, 500);
  }
  release_bar_process();
}

static CRITICAL_SECTION tray_lock;
static BOOL tray_added;

int wwm_win32_spawn_background(const char *config, size_t len,
                               unsigned explicit_config) {
  wchar_t exe[PATH_CAP], cmd[PATH_CAP], name[96];
  swprintf(name, ARRAYSIZE(name), L"Local\\wwm.ready.%lu.%llu",
           GetCurrentProcessId(), GetTickCount64());
  if (!daemon_command(exe, cmd, name, config, explicit_config ? len : 0))
    return 1;
  HANDLE ready = CreateEventW(NULL, TRUE, FALSE, name);
  if (!ready)
    return 1;
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(ready);
    return 1;
  }
  wchar_t name_notray[104];
  swprintf(name_notray, ARRAYSIZE(name_notray), L"%ls.notray", name);
  HANDLE ready_notray = CreateEventW(NULL, TRUE, FALSE, name_notray);
  if (!ready_notray || GetLastError() == ERROR_ALREADY_EXISTS) {
    if (ready_notray)
      CloseHandle(ready_notray);
    CloseHandle(ready);
    return 1;
  }
  STARTUPINFOW si = {.cb = sizeof(si)};
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi;
  int code = 1;
  if (CreateProcessW(exe, cmd, NULL, NULL, FALSE,
                     CREATE_NO_WINDOW | DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
    HANDLE waits[] = {ready, ready_notray, pi.hProcess};
    DWORD result = WaitForMultipleObjects(ARRAYSIZE(waits), waits, FALSE, 5000);
    if (result == WAIT_OBJECT_0)
      code = 0;
    else if (result == WAIT_OBJECT_0 + 1)
      code = -2;
    else if (result == WAIT_TIMEOUT)
      code = -1;
    else if (result == WAIT_OBJECT_0 + 2) {
      DWORD child = 1;
      if (GetExitCodeProcess(pi.hProcess, &child) && child >= 1 && child <= 255)
        code = (int)child;
      else
        code = 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  CloseHandle(ready_notray);
  CloseHandle(ready);
  return code;
}

void wwm_win32_signal_ready(const char *name, size_t len) {
  wchar_t wname[256 + ARRAYSIZE(L".notray")];
  if (!wide(name, len, wname, 256))
    return;
  EnterCriticalSection(&tray_lock);
  BOOL active = tray_added;
  LeaveCriticalSection(&tray_lock);
  if (!active && wcscat_s(wname, ARRAYSIZE(wname), L".notray"))
    return;
  HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, wname);
  if (ready) {
    SetEvent(ready);
    CloseHandle(ready);
  }
}

int wwm_win32_autostart_status(void) {
  wchar_t value[PATH_CAP];
  DWORD bytes = sizeof(value);
  return RegGetValueW(HKEY_CURRENT_USER, run_key, L"wwm",
                      RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL,
                      value, &bytes) == ERROR_SUCCESS &&
         bytes >= sizeof(wchar_t) && value[0];
}

int wwm_win32_autostart_set(unsigned enable, const char *config, size_t len) {
  HKEY key;
  LSTATUS result;
  if (!enable) {
    result = RegOpenKeyExW(HKEY_CURRENT_USER, run_key, 0, KEY_SET_VALUE, &key);
    if (result != ERROR_SUCCESS)
      return result == ERROR_FILE_NOT_FOUND;
    result = RegDeleteValueW(key, L"wwm");
    RegCloseKey(key);
    return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
  }
  wchar_t exe[PATH_CAP], cmd[PATH_CAP];
  if (!daemon_command(exe, cmd, NULL, config, len))
    return 0;
  if (wcslen(cmd) >= 260)
    return 0;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, run_key, 0, NULL, 0, KEY_SET_VALUE,
                      NULL, &key, NULL) != ERROR_SUCCESS)
    return 0;
  result = RegSetValueExW(key, L"wwm", 0, REG_SZ, (BYTE *)cmd,
                          (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  return result == ERROR_SUCCESS;
}

typedef uint64_t Id;
typedef struct {
  Id id, monitor;
  int x, y, w, h, left, top, right, bottom;
  unsigned flags, pid, dpi;
} Raw;
typedef struct {
  Id id;
  unsigned kind, mods, vk;
} Event;
typedef struct {
  Id id;
  int x, y, w, h;
  unsigned visible, color, corner, raise;
} Placement;
typedef struct {
  unsigned mods, vk;
} Key;
typedef struct {
  Raw *data;
  size_t n, cap;
} List;
static HWND hwnd(Id id) { return (HWND)(uintptr_t)id; }
int wwm_win32_init_dpi(void) {
  return SetProcessDpiAwarenessContext(
      DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}
static BOOL CALLBACK monitor_cb(HMONITOR m, HDC dc, LPRECT area, LPARAM arg) {
  (void)dc;
  (void)area;
  List *l = (List *)arg;
  if (l->n == l->cap)
    return FALSE;
  MONITORINFO info = {.cbSize = sizeof info};
  if (!GetMonitorInfoW(m, &info))
    return TRUE;
  RECT r = info.rcMonitor, a = info.rcWork;
  UINT x = 96, y = 96;
  GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &x, &y);
  l->data[l->n++] = (Raw){(Id)m,
                          0,
                          r.left,
                          r.top,
                          r.right - r.left,
                          r.bottom - r.top,
                          a.left,
                          a.top,
                          a.right - a.left,
                          a.bottom - a.top,
                          info.dwFlags,
                          0,
                          x};
  return TRUE;
}
int wwm_win32_monitors(Raw *out, size_t cap) {
  List list = {out, 0, cap};
  EnumDisplayMonitors(NULL, NULL, monitor_cb, (LPARAM)&list);
  return (int)list.n;
}

typedef struct Record {
  HWND h;
  DWORD pid;
  unsigned hidden;
  uint64_t token;
  DWORD original_color, original_corner;
  RECT saved;
  BOOL decorated, border_set;
  struct Record *next;
} Record;
static Record *records;
static const wchar_t recovery_token_prop[] = L"wwm.recovery.token";
static BOOL records_dirty, daemon_started;

static void set_hidden(Record *r, unsigned method) {
  if (r->hidden != method) {
    if (!method && r->token) {
      if (GetPropW(r->h, recovery_token_prop) == (HANDLE)(uintptr_t)r->token)
        RemovePropW(r->h, recovery_token_prop);
      r->token = 0;
    }
    r->hidden = method;
    records_dirty = TRUE;
  }
}

static BOOL recovery_path(wchar_t *path) {
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", path, PATH_CAP);
  if (!n || n >= PATH_CAP ||
      n + ARRAYSIZE(L"\\wwm\\recovery.state.tmp") > PATH_CAP)
    return FALSE;
  wcscat_s(path, PATH_CAP, L"\\wwm");
  if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
    return FALSE;
  return !wcscat_s(path, PATH_CAP, L"\\recovery.state");
}

typedef struct {
  Record *items;
  size_t count, capacity;
} RecoveryList;

static RecoveryList pending_recovery;
static BOOL ledger_unreadable;

static BOOL append_record(RecoveryList *list, const Record *r) {
  if (list->count == list->capacity) {
    if (list->capacity > SIZE_MAX / sizeof(Record) / 2)
      return FALSE;
    size_t cap = list->capacity ? list->capacity * 2 : 16;
    Record *items = realloc(list->items, cap * sizeof *items);
    if (!items)
      return FALSE;
    list->items = items;
    list->capacity = cap;
  }
  list->items[list->count++] = *r;
  return TRUE;
}

static BOOL write_record(FILE *file, const Record *r) {
  return fprintf(file, "%llu %lu %u %ld %ld %ld %ld %d %lu %lu %llu\n",
                 (unsigned long long)(uintptr_t)r->h, r->pid, r->hidden,
                 r->saved.left, r->saved.top, r->saved.right, r->saved.bottom,
                 !!r->decorated, r->original_color, r->original_corner,
                 (unsigned long long)r->token) > 0;
}

static BOOL save_records(const wchar_t *path, DWORD owner, const Record *r,
                         const RecoveryList *unresolved) {
  while (r && !r->hidden)
    r = r->next;
  if (!r && !unresolved->count)
    return DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND;

  wchar_t tmp[PATH_CAP];
  if (swprintf(tmp, PATH_CAP, L"%ls.tmp", path) < 0)
    return FALSE;
  FILE *file;
  if (_wfopen_s(&file, tmp, L"wb"))
    return FALSE;
  BOOL ok = fprintf(file, "wwm-recovery-v2\nowner %lu\n", owner) > 0;
  for (; ok && r; r = r->next)
    if (r->hidden)
      ok = write_record(file, r);
  for (size_t i = 0; ok && i < unresolved->count; ++i)
    ok = write_record(file, &unresolved->items[i]);
  ok = ok && !fflush(file) && !_commit(_fileno(file));
  if (fclose(file) || !ok ||
      !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(tmp);
    return FALSE;
  }
  return TRUE;
}

static BOOL flush_records(const wchar_t *target) {
  if (!records_dirty)
    return TRUE;
  if (ledger_unreadable)
    return FALSE;
  wchar_t path[PATH_CAP];
  if ((!target && !recovery_path(path)) ||
      !save_records(target ? target : path, GetCurrentProcessId(), records, &pending_recovery))
    return FALSE;
  records_dirty = FALSE;
  return TRUE;
}

static const wchar_t property[] = L"wwm.placement.owner";
static Record *lookup(HWND h) {
  for (Record *r = records; r; r = r->next)
    if (r->h == h && GetPropW(h, property) == (HANDLE)r)
      return r;
  return NULL;
}
static Record *track(HWND h) {
  Record *r = lookup(h);
  if (r)
    return r;
  r = calloc(1, sizeof *r);
  if (!r)
    return NULL;
  GetWindowThreadProcessId(h, &r->pid);
  if (!r->pid || !SetPropW(h, property, r)) {
    free(r);
    return NULL;
  }
  r->h = h;
  r->original_color = 0xffffffff;
  DwmGetWindowAttribute(h, 34, &r->original_color, sizeof(DWORD));
  DwmGetWindowAttribute(h, 33, &r->original_corner, sizeof(DWORD));
  r->next = records;
  records = r;
  return r;
}
static BOOL elevated(DWORD pid) {
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid),
         token;
  if (!process)
    return TRUE;
  TOKEN_ELEVATION e = {0};
  DWORD len;
  BOOL ok = OpenProcessToken(process, TOKEN_QUERY, &token);
  if (ok) {
    ok = GetTokenInformation(token, TokenElevation, &e, sizeof e, &len);
    CloseHandle(token);
  }
  CloseHandle(process);
  return !ok || e.TokenIsElevated;
}
static RECT frame(HWND h, RECT r) {
  RECT f;
  if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &f,
                                      sizeof f)) &&
      f.right > f.left && f.bottom > f.top)
    return f;
  return r;
}
static BOOL inspect(HWND h, Raw *out) {
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  if (!pid || pid == GetCurrentProcessId() || GetAncestor(h, GA_ROOT) != h)
    return FALSE;
  Record *owned = lookup(h);
  RECT r;
  if (!GetWindowRect(h, &r))
    return FALSE;
  RECT f = frame(h, r);
  if (owned && owned->hidden == 2) {
    r = owned->saved;
    f = r;
  }
  LONG style = GetWindowLongW(h, GWL_STYLE),
       ex = GetWindowLongW(h, GWL_EXSTYLE);
  DWORD cloak = 0;
  DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloak, sizeof cloak);
  unsigned flags = (IsWindowVisible(h) || (owned && owned->hidden) ? 1 : 0) |
                   (cloak && !(owned && owned->hidden == 3) ? 2 : 0) |
                   (IsIconic(h) ? 4 : 0) | (IsZoomed(h) ? 8 : 0) |
                   (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) ? 16 : 0) |
                   (style & WS_POPUP ? 32 : 0) | (ex & WS_EX_TOPMOST ? 64 : 0) |
                   (elevated(pid) ? 128 : 0) |
                   (GetWindow(h, GW_OWNER) ? 256 : 0) |
                   (style & WS_THICKFRAME ? 512 : 0);
  *out = (Raw){(Id)h,
               (Id)MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST),
               f.left,
               f.top,
               f.right - f.left,
               f.bottom - f.top,
               f.left - r.left,
               f.top - r.top,
               r.right - f.right,
               r.bottom - f.bottom,
               flags,
               pid,
               GetDpiForWindow(h)};
  return TRUE;
}
static BOOL CALLBACK window_cb(HWND h, LPARAM param) {
  List *l = (List *)param;
  if (l->n == l->cap)
    return FALSE;
  if ((IsWindowVisible(h) || lookup(h)) && inspect(h, &l->data[l->n]))
    l->n++;
  return TRUE;
}
int wwm_win32_windows(Id id, Raw *out, size_t cap) {
  if (!cap)
    return 0;
  if (id)
    return inspect(hwnd(id), out);
  List l = {out, 0, cap};
  EnumWindows(window_cb, (LPARAM)&l);
  return (int)l.n;
}
int wwm_win32_text(Id id, unsigned field, char *buf, size_t cap) {
  wchar_t tmp[4096] = {0};
  const wchar_t *p = tmp;
  HWND h = hwnd(id);
  if (field == 0 || field == 4) {
    MONITORINFOEXW mi = {.cbSize = sizeof mi};
    if (GetMonitorInfoW((HMONITOR)h, (MONITORINFO *)&mi)) {
      if (field == 0) {
        wcscpy_s(tmp, 4096, mi.szDevice);
      } else {
        const DWORD flags[] = {EDD_GET_DEVICE_INTERFACE_NAME, 0};
        for (size_t i = 0; i < ARRAYSIZE(flags); ++i) {
          DISPLAY_DEVICEW dd = {.cb = sizeof dd};
          if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, flags[i]) && dd.DeviceID[0]) {
            wcscpy_s(tmp, 4096, dd.DeviceID);
            break;
          }
        }
      }
    }
  } else if (field == 1)
    GetWindowTextW(h, tmp, 4096);
  else if (field == 2)
    GetClassNameW(h, tmp, 4096);
  else {
    DWORD pid = 0, n = 4096;
    GetWindowThreadProcessId(h, &pid);
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc) {
      if (QueryFullProcessImageNameW(proc, 0, tmp, &n)) {
        wchar_t *slash = wcsrchr(tmp, L'\\');
        if (slash)
          p = slash + 1;
      }
      CloseHandle(proc);
    }
  }
  return WideCharToMultiByte(CP_UTF8, 0, p, (int)wcslen(p), buf, (int)cap, NULL,
                             NULL);
}

static COLORREF color(unsigned rgb) {
  return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
}
static void decorate(HWND h, BOOL set_color, DWORD rgb, DWORD corner) {
  if (set_color)
    DwmSetWindowAttribute(h, 34, &rgb, sizeof rgb);
  DwmSetWindowAttribute(h, 33, &corner, sizeof corner);
}
int wwm_win32_recovery_should_restore(unsigned method, unsigned is_window,
                                      unsigned live_pid, unsigned entry_pid,
                                      unsigned is_visible, int cur_left,
                                      int cur_top, unsigned on_monitor,
                                      unsigned cloaked, unsigned token_matches) {
  if (!token_matches || !is_window || !live_pid || live_pid != entry_pid)
    return 0;
  switch (method) {
  case 1:
    return !is_visible;
  case 2:
    return !on_monitor || cur_left <= -30000 || cur_top <= -30000;
  case 3:
    return !!cloaked;
  default:
    return 0;
  }
}

static BOOL reveal(const Record *r) {
  HWND h = r->h;
  if (r->hidden == 1) {
    if (!SetWindowPos(h, NULL, 0, 0, 0, 0,
                      SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOZORDER |
                          SWP_NOMOVE | SWP_NOSIZE))
      ShowWindow(h, SW_SHOWNOACTIVATE);
    return IsWindowVisible(h);
  }
  if (r->hidden == 2) {
    RECT saved = r->saved;
    MONITORINFO m = {.cbSize = sizeof m};
    if (!GetMonitorInfoW(MonitorFromRect(&saved, MONITOR_DEFAULTTONEAREST), &m))
      return FALSE;
    saved.left = max(m.rcWork.left, min(saved.left, m.rcWork.right - 1));
    saved.top = max(m.rcWork.top, min(saved.top, m.rcWork.bottom - 1));
    RECT after;
    return SetWindowPos(h, NULL, saved.left, saved.top, 0, 0,
                        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) &&
           GetWindowRect(h, &after) && after.left > -30000 && after.top > -30000 &&
           MonitorFromRect(&after, MONITOR_DEFAULTTONULL) != NULL;
  }
  if (r->hidden == 3) {
    BOOL off = FALSE;
    return SUCCEEDED(DwmSetWindowAttribute(h, DWMWA_CLOAK, &off, sizeof off));
  }
  return FALSE;
}

static void restore(Record *r) {
  if (!r->hidden || GetPropW(r->h, property) != (HANDLE)r)
    return;
  if (reveal(r))
    set_hidden(r, 0);
}

// Reject overflow before narrowing an ID or PID to a Windows handle or DWORD.
static BOOL decimal(const char **p, uint64_t limit, uint64_t *out) {
  if (**p < '0' || **p > '9')
    return FALSE;
  char *end;
  errno = 0;
  *out = strtoull(*p, &end, 10);
  *p = end;
  return !errno && *out <= limit;
}

static BOOL parse_record(const char *s, Record *r) {
  uint64_t id, pid, color, corner;
  if (!decimal(&s, UINT64_MAX, &id) || *s++ != ' ' ||
      !decimal(&s, UINT32_MAX, &pid) || *s++ != ' ' || *s < '1' || *s > '3')
    return FALSE;
  r->h = hwnd(id);
  r->pid = (DWORD)pid;
  r->hidden = *s++ - '0';
  LONG *edges[] = {&r->saved.left, &r->saved.top, &r->saved.right,
                   &r->saved.bottom};
  for (size_t i = 0; i < ARRAYSIZE(edges); ++i) {
    if (*s++ != ' ')
      return FALSE;
    BOOL negative = *s == '-';
    s += negative;
    uint64_t magnitude;
    if (!decimal(&s, (uint64_t)INT_MAX + negative, &magnitude))
      return FALSE;
    *edges[i] = (LONG)(negative ? -(int64_t)magnitude : (int64_t)magnitude);
  }
  int64_t w = (int64_t)r->saved.right - r->saved.left;
  int64_t h = (int64_t)r->saved.bottom - r->saved.top;
  if (w < INT_MIN || w > INT_MAX || h < INT_MIN || h > INT_MAX || *s++ != ' ' ||
      (*s != '0' && *s != '1'))
    return FALSE;
  r->decorated = *s++ == '1';
  if (*s++ != ' ' || !decimal(&s, UINT32_MAX, &color) || *s++ != ' ' ||
      !decimal(&s, UINT32_MAX, &corner) || *s++ != ' ' ||
      !decimal(&s, UINT64_MAX, &r->token) || !r->token || *s)
    return FALSE;
  r->original_color = (DWORD)color;
  r->original_corner = (DWORD)corner;
  return TRUE;
}

static int recover_record(const Record *r, BOOL *failed) {
  *failed = FALSE;
  HWND h = r->h;
  DWORD pid = 0, cloak = 0;
  RECT cur;
  if (!IsWindow(h) || !GetWindowThreadProcessId(h, &pid) || pid != r->pid ||
      !GetWindowRect(h, &cur))
    return 0;
  BOOL monitor = MonitorFromRect(&cur, MONITOR_DEFAULTTONULL) != NULL;
  DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloak, sizeof cloak);
  if (!wwm_win32_recovery_should_restore(r->hidden, TRUE, pid, r->pid,
                                         IsWindowVisible(h), cur.left, cur.top,
                                         monitor, cloak, r->token &&
                                         GetPropW(h, recovery_token_prop) ==
                                             (HANDLE)(uintptr_t)r->token))
    return 0;
  if (!reveal(r)) {
    *failed = TRUE;
    return 0;
  }
  if (r->decorated)
    decorate(h, TRUE, r->original_color, r->original_corner);
  RemovePropW(h, property);
  RemovePropW(h, recovery_token_prop);
  return 1;
}

// Validate the complete ledger before changing any windows.
static BOOL read_records(FILE *file, DWORD *owner, RecoveryList *list) {
  char line[256];
  unsigned stage = 0;
  while (!feof(file)) {
    size_t n = 0;
    int ch;
    while ((ch = fgetc(file)) != EOF && ch != '\n') {
      if (!ch || n == sizeof line - 1)
        return FALSE;
      line[n++] = (char)ch;
    }
    if (ferror(file))
      return FALSE;
    while (n && strchr(" \t\r", line[n - 1]))
      --n;
    line[n] = 0;
    const char *s = line + strspn(line, " \t\r");
    if (!*s)
      continue;
    if (stage == 0) {
      if (strcmp(s, "wwm-recovery-v2"))
        return FALSE;
      stage++;
    } else if (stage == 1) {
      uint64_t pid;
      if (strncmp(s, "owner ", 6))
        return FALSE;
      s += 6;
      if (!decimal(&s, UINT32_MAX, &pid) || *s)
        return FALSE;
      *owner = (DWORD)pid;
      stage++;
    } else {
      Record entry = {0};
      if (!parse_record(s, &entry) || !append_record(list, &entry))
        return FALSE;
    }
  }
  return stage == 2;
}

static int recover_file(const wchar_t *path, RecoveryList *pending) {
  FILE *file;
  if (_wfopen_s(&file, path, L"rb")) {
    if (pending)
      ledger_unreadable = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES ||
                          GetLastError() != ERROR_FILE_NOT_FOUND;
    return 0;
  }
  RecoveryList unresolved = {0};
  DWORD owner;
  BOOL valid = read_records(file, &owner, &unresolved);
  if (pending)
    ledger_unreadable = !valid;
  fclose(file);
  int restored = 0;
  if (valid) {
    size_t count = unresolved.count;
    unresolved.count = 0;
    for (size_t i = 0; i < count; ++i) {
      BOOL failed;
      Record *r = &unresolved.items[i];
      restored += recover_record(r, &failed);
      if (failed)
        unresolved.items[unresolved.count++] = *r;
    }
    save_records(path, owner, NULL, &unresolved);
    if (pending) {
      free(pending->items);
      *pending = unresolved;
      return restored;
    }
  }
  free(unresolved.items);
  return restored;
}

int wwm_win32_recover_path(const char *path, size_t len) {
  wchar_t name[PATH_CAP];
  return wide(path, len, name, PATH_CAP) ? recover_file(name, NULL) : 0;
}

static HWND recovery_test_window(void) {
  return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"",
                         WS_POPUP, -32000, -32000, 1, 1, NULL, NULL, NULL, NULL);
}

static LRESULT CALLBACK veto_move(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_WINDOWPOSCHANGING)
    ((WINDOWPOS *)lp)->flags |= SWP_NOMOVE;
  return DefWindowProcW(h, msg, wp, lp);
}

int wwm_win32_recovery_test_veto(const char *path, size_t len) {
  wchar_t name[PATH_CAP];
  if (!wide(path, len, name, PATH_CAP))
    return 0;
  HWND h = recovery_test_window();
  if (!h)
    return 0;
  ShowWindow(h, SW_SHOWNOACTIVATE);
  Record r = {.h = h, .pid = GetCurrentProcessId(), .hidden = 2,
              .token = 101, .saved = {10, 10, 11, 11}};
  LONG_PTR proc = SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)veto_move);
  BOOL ok = proc && SetPropW(h, recovery_token_prop, (HANDLE)101) &&
            save_records(name, r.pid, &r, &(RecoveryList){0}) &&
            !wwm_win32_recover_path(path, len) &&
            GetPropW(h, recovery_token_prop) == (HANDLE)101;
  if (proc)
    SetWindowLongPtrW(h, GWLP_WNDPROC, proc);
  ok = ok && wwm_win32_recover_path(path, len) == 1 &&
       MonitorFromWindow(h, MONITOR_DEFAULTTONULL) && !GetPropW(h, recovery_token_prop);
  DestroyWindow(h);
  DeleteFileW(name);
  return ok;
}

int wwm_win32_recovery_test_roundtrip(const char *path, size_t len) {
  wchar_t name[PATH_CAP];
  if (!wide(path, len, name, PATH_CAP))
    return 0;
  HWND a = recovery_test_window(), b = recovery_test_window();
  BOOL ok = FALSE;
  FILE *file;
  if (a && b && SetPropW(a, recovery_token_prop, (HANDLE)101) &&
      SetPropW(b, recovery_token_prop, (HANDLE)202) &&
      !_wfopen_s(&file, name, L"wbx")) {
    DWORD pid = GetCurrentProcessId();
    int n = fprintf(file, "wwm-recovery-v2\nowner %lu\n"
                          "%llu %lu 1 0 0 1 1 0 0 0 101\n"
                          "%llu %lu 1 0 0 1 1 0 0 0 999\n",
                    pid, (Id)a, pid, (Id)b, pid);
    ok = !fclose(file) && n > 0 && wwm_win32_recover_path(path, len) == 1 &&
         IsWindowVisible(a) && !GetPropW(a, recovery_token_prop) &&
         !IsWindowVisible(b) && GetPropW(b, recovery_token_prop) == (HANDLE)202 &&
         GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES &&
         GetLastError() == ERROR_FILE_NOT_FOUND;
    if (!ok)
      DeleteFileW(name);
  }
  if (a)
    DestroyWindow(a);
  if (b)
    DestroyWindow(b);
  return ok;
}

// A child cannot become visible while its parent is hidden.
int wwm_win32_recovery_test_retry(const char *path, size_t len) {
  wchar_t name[PATH_CAP];
  if (!wide(path, len, name, PATH_CAP))
    return 0;
  HWND parent = recovery_test_window();
  if (!parent)
    return 0;
  HWND child = CreateWindowW(L"STATIC", L"", WS_CHILD, 0, 0, 1, 1, parent,
                             NULL, NULL, NULL);
  BOOL ok = FALSE;
  FILE *file;
  if (child && SetPropW(child, recovery_token_prop, (HANDLE)101) &&
      !_wfopen_s(&file, name, L"wbx")) {
    DWORD pid = GetCurrentProcessId();
    char expected[256], actual[256];
    int n = snprintf(expected, sizeof expected,
                     "wwm-recovery-v2\nowner %lu\n%llu %lu 1 0 0 1 1 0 0 0 101\n",
                     pid, (Id)child, pid);
    fprintf(file, "%s0 0 1 0 0 1 1 0 0 0 999\n", expected);
    if (!fclose(file) && !wwm_win32_recover_path(path, len) &&
        GetPropW(child, recovery_token_prop) == (HANDLE)101 &&
        !_wfopen_s(&file, name, L"rb")) {
      ok = fread(actual, 1, sizeof actual, file) == (size_t)n &&
           !memcmp(expected, actual, n);
      fclose(file);
      ShowWindow(child, SW_HIDE);
      ShowWindow(parent, SW_SHOWNOACTIVATE);
      ok = ok && wwm_win32_recover_path(path, len) == 1 &&
           IsWindowVisible(child) && !GetPropW(child, recovery_token_prop);
    }
    DeleteFileW(name);
  }
  DestroyWindow(parent);
  return ok;
}

int wwm_win32_recover_default(void) {
  // Serialize an offline repair with daemon startup after the CLI preflight.
  HANDLE guard = NULL;
  if (!daemon_started) {
    guard = CreateMutexW(NULL, FALSE, lock_name);
    if (!guard)
      return -1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
      CloseHandle(guard);
      return -1;
    }
  }
  wchar_t path[PATH_CAP];
  int restored = recovery_path(path) ? recover_file(path, daemon_started ? &pending_recovery : NULL) : 0;
  if (guard)
    CloseHandle(guard);
  return restored;
}

static uint64_t next_recovery_token;

static void conceal(Record *r, unsigned method, const wchar_t *path) {
  if (r->hidden == method)
    return;
  restore(r);
  HWND h = r->h;
  if (r->hidden || !GetWindowRect(h, &r->saved))
    return;
  if (!next_recovery_token)
    next_recovery_token = GetTickCount64() ^ ((uint64_t)GetCurrentProcessId() << 32);
  if (!++next_recovery_token)
    ++next_recovery_token;
  if (!SetPropW(h, recovery_token_prop, (HANDLE)(uintptr_t)next_recovery_token))
    return;
  r->token = next_recovery_token;
  BOOL dirty = records_dirty;
  set_hidden(r, method);
  if (!flush_records(path)) {
    set_hidden(r, 0);
    records_dirty = dirty;
    return;
  }
  if (method == 3) {
    BOOL on = TRUE;
    if (SUCCEEDED(DwmSetWindowAttribute(h, DWMWA_CLOAK, &on, sizeof on)))
      return;
  }
  if (method == 2 && SetWindowPos(h, NULL, -32000, -32000, 0, 0,
                                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE))
    return;
  // Persist a fallback before hiding too, even if the previous write succeeded.
  if (method != 1)
    set_hidden(r, 1);
  if (flush_records(path) &&
      SetWindowPos(h, NULL, 0, 0, 0, 0,
                   SWP_HIDEWINDOW | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE |
                       SWP_NOSIZE))
    return;
  set_hidden(r, 0);
  flush_records(path);
}

int wwm_win32_recovery_test_locked(const char *path, size_t len) {
  wchar_t name[PATH_CAP];
  if (records || pending_recovery.count || !wide(path, len, name, PATH_CAP))
    return 0;
  HWND old = recovery_test_window(), fresh = recovery_test_window();
  Record prior = {.h = old, .pid = GetCurrentProcessId(), .hidden = 1,
                  .token = 101, .saved = {0, 0, 1, 1}};
  Record *r = fresh ? track(fresh) : NULL;
  BOOL ok = FALSE;
  if (old && r && SetPropW(old, recovery_token_prop, (HANDLE)101) &&
      save_records(name, prior.pid, &prior, &(RecoveryList){0})) {
    ShowWindow(fresh, SW_SHOWNOACTIVATE);
    HANDLE lock = CreateFileW(name, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (lock != INVALID_HANDLE_VALUE) {
      recover_file(name, &pending_recovery);
      CloseHandle(lock);
      // The next save can now replace the file, but startup never read it.
      conceal(r, 1, name);
      BOOL refused = IsWindowVisible(fresh) && !GetPropW(fresh, recovery_token_prop);
      ok = recover_file(name, &pending_recovery) == 1 && IsWindowVisible(old) &&
           !GetPropW(old, recovery_token_prop) && refused;
      if (ok) {
        conceal(r, 1, name);
        ok = !IsWindowVisible(fresh) && wwm_win32_recover_path(path, len) == 1;
      }
    }
  }
  if (old)
    DestroyWindow(old);
  if (fresh)
    DestroyWindow(fresh);
  free(r);
  records = NULL;
  records_dirty = FALSE;
  DeleteFileW(name);
  return ok;
}

int wwm_win32_recovery_test_conceal(const char *path, size_t len) {
  wchar_t name[PATH_CAP], blocked[PATH_CAP];
  if (records || !wide(path, len, name, PATH_CAP) ||
      swprintf(blocked, PATH_CAP, L"%ls.tmp", name) < 0 ||
      !CreateDirectoryW(blocked, NULL))
    return 0;
  HWND h = recovery_test_window();
  Record *r = h ? track(h) : NULL;
  BOOL ok = FALSE;
  if (r) {
    ShowWindow(h, SW_SHOWNOACTIVATE);
    conceal(r, 1, name);
    ok = IsWindowVisible(h) && !GetPropW(h, recovery_token_prop);
  }
  RemoveDirectoryW(blocked);
  if (ok) {
    conceal(r, 1, name);
    ok = !IsWindowVisible(h) && GetPropW(h, recovery_token_prop) &&
         wwm_win32_recover_path(path, len) == 1 && IsWindowVisible(h) &&
         !GetPropW(h, recovery_token_prop);
    DeleteFileW(name);
  }
  if (h)
    DestroyWindow(h);
  free(r);
  records = NULL;
  records_dirty = FALSE;
  return ok;
}

static HWND overlay, message_window;
static HWND dragging;
static HWND drag_preview;
static RECT preview_rect;
static unsigned preview_rgb;
static int preview_width;

void wwm_win32_drag_preview_hide(void) {
  if (drag_preview)
    ShowWindow(drag_preview, SW_HIDE);
}

void wwm_win32_drag_preview_show(int x, int y, int w, int h, unsigned rgb,
                                 int border_width) {
  if (!drag_preview || w <= 0 || h <= 0) {
    wwm_win32_drag_preview_hide();
    return;
  }
  RECT rect = {x, y, x + w, y + h};
  if (IsWindowVisible(drag_preview) && EqualRect(&rect, &preview_rect) &&
      rgb == preview_rgb && border_width == preview_width)
    return;

  BITMAPINFO bi = {0};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  DWORD *pixels = NULL;
  HDC dc = CreateCompatibleDC(NULL);
  HBITMAP bitmap =
      CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
  BOOL ok = FALSE;
  if (dc && bitmap) {
    // UpdateLayeredWindow expects premultiplied BGRA. Keep the frame opaque.
    DWORD frame = 0xff000000u | rgb;
    DWORD fill = (96u << 24);
    for (int shift = 0; shift < 24; shift += 8)
      fill |= (((rgb >> shift) & 255) * 96 / 255) << shift;
    int edge = max(1, border_width);
    for (int row = 0; row < h; ++row) {
      DWORD *line = pixels + (size_t)row * w;
      BOOL horizontal_edge = row < edge || row >= h - edge;
      for (int col = 0; col < w; ++col)
        line[col] = (horizontal_edge || col < edge || col >= w - edge)
                        ? frame
                        : fill;
    }
    HGDIOBJ old = SelectObject(dc, bitmap);
    POINT dst = {x, y}, src = {0, 0};
    SIZE size = {w, h};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    ok = UpdateLayeredWindow(drag_preview, NULL, &dst, &size, dc, &src, 0,
                             &blend, ULW_ALPHA);
    SelectObject(dc, old);
  }
  if (bitmap)
    DeleteObject(bitmap);
  if (dc)
    DeleteDC(dc);
  if (!ok) {
    wwm_win32_drag_preview_hide();
    return;
  }
  preview_rect = rect;
  preview_rgb = rgb;
  preview_width = border_width;
  ShowWindow(drag_preview, SW_SHOWNOACTIVATE);
}
typedef struct {
  int outer_left, outer_top, outer_right, outer_bottom;
  int inner_left, inner_top, inner_right, inner_bottom;
} BorderGeometry;

int wwm_win32_border_geometry(int x, int y, int rw, int rh, int width,
                              int clip_x, int clip_y, int clip_w, int clip_h,
                              unsigned clip_mode, BorderGeometry *out) {
  if (rw <= 0 || rh <= 0 || width <= 0)
    return 0;

  int64_t right = (int64_t)x + rw, bottom = (int64_t)y + rh;
  int64_t l = (int64_t)x - width, t = (int64_t)y - width;
  int64_t r = right + width, b = bottom + width;
  if (clip_mode) {
    int64_t cr = (int64_t)clip_x + clip_w, cb = (int64_t)clip_y + clip_h;
    // A floating frame can already span an edge. Keep that edge intact.
    if (clip_mode == 1 || x >= clip_x)
      l = max(l, clip_x);
    if (clip_mode == 1 || y >= clip_y)
      t = max(t, clip_y);
    if (clip_mode == 1 || right <= cr)
      r = min(r, cr);
    if (clip_mode == 1 || bottom <= cb)
      b = min(b, cb);
  }
  if (l >= r || t >= b || l < INT_MIN || t < INT_MIN || r > INT_MAX ||
      b > INT_MAX || r - l > INT_MAX || b - t > INT_MAX)
    return 0;

  // Insetting the clipped outer edge restores the frame edge wherever
  // expansion fit, and moves the stroke inward wherever it did not.
  *out = (BorderGeometry){(int)l, (int)t, (int)r, (int)b,
                          (int)min(l + width, r), (int)min(t + width, b),
                          (int)max(r - width, l), (int)max(b - width, t)};
  return 1;
}

static DWORD border_rgb;
static Id border_id;
static RECT border_outer, border_inner;
static BOOL border_visible;
static LRESULT CALLBACK overlay_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_NCHITTEST)
    return HTTRANSPARENT;
  if (msg == WM_PAINT) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    HBRUSH brush = CreateSolidBrush(color(border_rgb));
    FillRect(dc, &ps.rcPaint, brush);
    DeleteObject(brush);
    EndPaint(h, &ps);
    return 0;
  }
  return DefWindowProcW(h, msg, w, l);
}
static void hide_border(void) {
  if (border_visible)
    ShowWindow(overlay, SW_HIDE);
  border_visible = FALSE;
}

void wwm_win32_border_rect(Id id, int x, int y, int rw, int rh, int width,
                           unsigned rgb, unsigned use_rect, int clip_x,
                           int clip_y, int clip_w, int clip_h) {
  BOOL supplied = use_rect && rw > 0 && rh > 0;
  if (!overlay)
    return;
  HWND h = hwnd(id);
  RECT r;
  if (!id || width <= 0 || !IsWindowVisible(h) || IsIconic(h) ||
      (!supplied && !GetWindowRect(h, &r))) {
    hide_border();
    return;
  }
  r = supplied ? (RECT){x, y, x + rw, y + rh} : frame(h, r);
  unsigned mode;
  if (h != dragging && clip_w > 0 && clip_h > 0) {
    mode = 1;
  } else {
    HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {sizeof(mi)};
    if (!mon || !GetMonitorInfoW(mon, &mi)) {
      hide_border();
      return;
    }
    clip_x = mi.rcMonitor.left;
    clip_y = mi.rcMonitor.top;
    clip_w = mi.rcMonitor.right - clip_x;
    clip_h = mi.rcMonitor.bottom - clip_y;
    mode = 2;
  }

  BorderGeometry g;
  if (!wwm_win32_border_geometry(r.left, r.top, r.right - r.left, r.bottom - r.top,
                                 width, clip_x, clip_y, clip_w, clip_h, mode, &g)) {
    hide_border();
    return;
  }
  RECT bounds = {g.outer_left, g.outer_top, g.outer_right, g.outer_bottom};
  RECT hole = {g.inner_left - g.outer_left, g.inner_top - g.outer_top,
               g.inner_right - g.outer_left, g.inner_bottom - g.outer_top};
  int w = bounds.right - bounds.left, ht = bounds.bottom - bounds.top;
  HWND prev = GetWindow(h, GW_HWNDPREV);
  BOOL topmost = (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
  BOOL was_topmost =
      (GetWindowLongPtrW(overlay, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
  BOOL reshape = !border_visible || w != border_outer.right - border_outer.left ||
                 ht != border_outer.bottom - border_outer.top ||
                 !EqualRect(&hole, &border_inner);
  BOOL changed = reshape || id != border_id || rgb != border_rgb ||
                 !EqualRect(&bounds, &border_outer);
  if (!changed && prev == overlay && topmost == was_topmost)
    return;

  if (reshape) {
    HRGN outer = CreateRectRgn(0, 0, w, ht);
    BOOL ok = outer != NULL;
    if (ok && !IsRectEmpty(&hole)) {
      HRGN inner = CreateRectRgnIndirect(&hole);
      ok = inner && CombineRgn(outer, outer, inner, RGN_DIFF) != ERROR;
      if (inner)
        DeleteObject(inner);
    }
    if (!ok || !SetWindowRgn(overlay, outer, FALSE)) {
      if (outer)
        DeleteObject(outer);
      hide_border();
      return;
    }
  }
  UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER;
  if (was_topmost && !topmost) {
    SetWindowPos(overlay, HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    prev = GetWindow(h, GW_HWNDPREV);
  }
  HWND after = topmost ? HWND_TOPMOST : (prev ? prev : HWND_TOP);
  if (prev == overlay && topmost == was_topmost)
    flags |= SWP_NOZORDER;
  if (after == overlay)
    after = HWND_TOP;
  if (!SetWindowPos(overlay, after, bounds.left, bounds.top, w, ht, flags)) {
    hide_border();
    return;
  }
  border_visible = TRUE;
  border_id = id;
  border_outer = bounds;
  border_inner = hole;
  border_rgb = rgb;
  if (changed) {
    InvalidateRect(overlay, NULL, FALSE);
    UpdateWindow(overlay);
  }
}
void wwm_win32_hide_border(void) { hide_border(); }

static BOOL place(const Placement *p, HDWP *batch, unsigned method, BOOL dwm) {
  HWND h = hwnd(p->id);
  if (!IsWindow(h) || h == dragging || IsIconic(h))
    return TRUE;
  Record *r = track(h);
  if (!r)
    return TRUE;
  if (!p->visible) {
    conceal(r, method, NULL);
    return TRUE;
  }
  if (IsZoomed(h))
    ShowWindow(h, SW_RESTORE);
  RECT outer;
  if (!GetWindowRect(h, &outer))
    return TRUE;
  RECT f = frame(h, outer);
  int x = p->x - (f.left - outer.left), y = p->y - (f.top - outer.top);
  int w = p->w + (outer.right - outer.left) - (f.right - f.left),
      ht = p->h + (outer.bottom - outer.top) - (f.bottom - f.top);
  if (w <= 0 || ht <= 0)
    return TRUE;
  UINT flags =
      SWP_NOACTIVATE | SWP_NOOWNERZORDER | (p->raise ? 0 : SWP_NOZORDER);
  if (r->hidden == 1)
    flags |= SWP_SHOWWINDOW;
  // Default (0) is an explicit corner preference even without DWM borders.
  decorate(h, dwm || r->border_set, dwm ? color(p->color) : r->original_color,
           p->corner);
  r->border_set = dwm;
  r->decorated = TRUE;
  if (!r->hidden && !p->raise && x == outer.left && y == outer.top &&
      w == outer.right - outer.left && ht == outer.bottom - outer.top)
    return TRUE;
  if (batch) {
    *batch = DeferWindowPos(*batch, h, HWND_TOP, x, y, w, ht, flags);
    return *batch != NULL;
  }
  return SetWindowPos(h, HWND_TOP, x, y, w, ht, flags);
}
static BOOL release_record(Record *r);

// Plans are complete snapshots. A minimized, ignored or unmanaged HWND must
// relinquish any hiding and DWM attributes we previously owned.
static void release_missing(const Placement *items, size_t n) {
  Record **link = &records;
  while (*link) {
    Record *r = *link;
    size_t i = 0;
    while (i < n && hwnd(items[i].id) != r->h)
      ++i;
    if (i == n) {
      Record *next = r->next;
      if (release_record(r))
        *link = next;
      else
        link = &r->next;
    } else
      link = &r->next;
  }
}
void wwm_win32_apply(const Placement *items, size_t n, unsigned method,
                     unsigned dwm) {
  release_missing(items, n);
  if (!n) {
    flush_records(NULL);
    return;
  }
  HDWP batch = BeginDeferWindowPos((int)n);
  for (size_t i = 0; batch && i < n; i++)
    if (!place(items + i, &batch, method, dwm))
      break;
  BOOL ok = batch && EndDeferWindowPos(batch);
  for (size_t i = 0; i < n; i++) {
    if (!ok && !place(items + i, NULL, method, dwm))
      continue;
    Record *r = lookup(hwnd(items[i].id));
    if (r && items[i].visible && r->h != dragging && !IsIconic(r->h)) {
      if (r->hidden == 3 || (r->hidden == 1 && !IsWindowVisible(r->h)))
        restore(r);
      else if (r->hidden == 1 || (r->hidden == 2 &&
               MonitorFromWindow(r->h, MONITOR_DEFAULTTONULL)))
        set_hidden(r, 0);
    }
  }
  flush_records(NULL);
}
Id wwm_win32_foreground(void) { return (Id)GetForegroundWindow(); }

typedef struct {
  int x, y;
} FocusPoint;

int wwm_win32_cursor_pos(FocusPoint *out) {
  POINT p;
  if (!out || !GetCursorPos(&p))
    return 0;
  *out = (FocusPoint){p.x, p.y};
  return 1;
}

int wwm_win32_focus_point(int l, int t, int r, int b, int fl, int ft, int fr,
                          int fb, unsigned has_frame, FocusPoint *out) {
  if (has_frame && fr > fl && fb > ft) {
    l = fl;
    t = ft;
    r = fr;
    b = fb;
  }
  if (!out || r <= l || b <= t)
    return 0;
  *out = (FocusPoint){(int)((int64_t)l + ((int64_t)r - l) / 2),
                      (int)((int64_t)t + ((int64_t)b - t) / 2)};
  return 1;
}

int wwm_win32_warp_cursor(Id id) {
  HWND target = hwnd(id);
  RECT r;
  if (GetForegroundWindow() != target || !GetWindowRect(target, &r))
    return 0;
  RECT f = frame(target, r);
  FocusPoint point;
  if (!wwm_win32_focus_point(r.left, r.top, r.right, r.bottom, f.left, f.top,
                             f.right, f.bottom, 1, &point))
    return 0;
  if (GetForegroundWindow() != target)
    return 0;
  return SetCursorPos(point.x, point.y) != FALSE;
}

static void focus_hwnd(HWND target) {
  if (!IsWindow(target))
    return;
  if (IsIconic(target))
    ShowWindow(target, SW_RESTORE);
  if (GetForegroundWindow() != target)
    SetForegroundWindow(target);
  HWND foreground = GetForegroundWindow();
  if (foreground != target) {
    INPUT alt = {0};
    alt.type = INPUT_KEYBOARD;
    alt.ki.wVk = VK_MENU;
    alt.ki.dwFlags = KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
    SendInput(1, &alt, sizeof alt);

    DWORD self = GetCurrentThreadId();
    DWORD fg = GetWindowThreadProcessId(foreground, NULL);
    DWORD dest = GetWindowThreadProcessId(target, NULL);
    BOOL attached_fg = fg && fg != self && AttachThreadInput(self, fg, TRUE);
    BOOL attached_dest = dest && dest != self && dest != fg &&
                         AttachThreadInput(self, dest, TRUE);
    BringWindowToTop(target);
    SetForegroundWindow(target);
    if (attached_dest)
      AttachThreadInput(self, dest, FALSE);
    if (attached_fg)
      AttachThreadInput(self, fg, FALSE);
  }
}

int wwm_win32_focus(Id id, unsigned warp) {
  HWND target = hwnd(id);
  if (!IsWindow(target))
    return 0;
  focus_hwnd(target);
  return warp && wwm_win32_warp_cursor(id);
}

typedef struct {
  uint32_t kind;
  uint32_t pad;
  uint64_t key_offset;
  uint64_t key_len;
  uint64_t desc_offset;
  uint64_t desc_len;
} RawHelpRow;

typedef struct {
  int32_t x, y, w, h;
  uint32_t dpi;
  uint32_t bg, fg, accent, muted, border;
  uint32_t corner;
  uint32_t pad;
  uint64_t title_offset, title_len;
  uint64_t subtitle_offset, subtitle_len;
  uint64_t font_offset, font_len;
} RawHelpHeader;

typedef struct {
  unsigned kind;
  wchar_t *key;
  wchar_t *desc;
  int col;
  int y;
  int key_w;
} HelpRow;

static HWND help_window, help_prev_fg;
static BOOL help_visible_flag, help_activating, help_close_hover, help_tracking;
static RawHelpHeader help_hdr;
static wchar_t *help_title, *help_subtitle;
static HelpRow *help_rows;
static size_t help_count;
static HFONT help_font_title, help_font_sub, help_font_sec, help_font_key,
    help_font_desc;
static int help_dpi = 96;
static int help_win_w, help_win_h, help_header_h, help_pad, help_col_gap;
static int help_col_w, help_col_count, help_content_h, help_scroll,
    help_max_scroll;
static RECT help_close_rect;

static int help_px(int v) { return MulDiv(v, help_dpi, 96); }

static wchar_t *help_dup_utf8(const char *buf, size_t total, uint64_t off,
                              uint64_t len) {
  if (!len || off > total || len > total - off || len > INT_MAX)
    return _wcsdup(L"");
  int need = MultiByteToWideChar(CP_UTF8, 0, buf + off, (int)len, NULL, 0);
  if (need <= 0)
    return _wcsdup(L"");
  wchar_t *out = calloc((size_t)need + 1, sizeof(wchar_t));
  if (!out)
    return NULL;
  MultiByteToWideChar(CP_UTF8, 0, buf + off, (int)len, out, need);
  out[need] = 0;
  return out;
}

static HFONT help_make_font(const wchar_t *family, int pt, int weight) {
  return CreateFontW(-MulDiv(pt, help_dpi, 72), 0, 0, 0, weight, FALSE, FALSE,
                     FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                     DEFAULT_PITCH | FF_SWISS,
                     (family && *family) ? family : L"Segoe UI");
}

static void help_clear_content(void) {
  free(help_title);
  free(help_subtitle);
  help_title = help_subtitle = NULL;
  for (size_t i = 0; i < help_count; ++i) {
    free(help_rows[i].key);
    free(help_rows[i].desc);
  }
  free(help_rows);
  help_rows = NULL;
  help_count = 0;
  if (help_font_title)
    DeleteObject(help_font_title);
  if (help_font_sub)
    DeleteObject(help_font_sub);
  if (help_font_sec)
    DeleteObject(help_font_sec);
  if (help_font_key)
    DeleteObject(help_font_key);
  if (help_font_desc)
    DeleteObject(help_font_desc);
  help_font_title = help_font_sub = help_font_sec = help_font_key =
      help_font_desc = NULL;
}

static void help_hide_internal(BOOL restore_focus) {
  if (!help_window)
    return;
  BOOL was_fg = GetForegroundWindow() == help_window;
  help_visible_flag = FALSE;
  help_close_hover = FALSE;
  ShowWindow(help_window, SW_HIDE);
  if (restore_focus && was_fg && help_prev_fg && IsWindow(help_prev_fg))
    focus_hwnd(help_prev_fg);
  help_prev_fg = NULL;
}

static void help_scroll_by(int delta) {
  int next = help_scroll + delta;
  if (next < 0)
    next = 0;
  if (next > help_max_scroll)
    next = help_max_scroll;
  if (next != help_scroll) {
    help_scroll = next;
    InvalidateRect(help_window, NULL, FALSE);
  }
}

static void help_paint(HWND h) {
  PAINTSTRUCT ps;
  HDC screen = BeginPaint(h, &ps);
  RECT client;
  GetClientRect(h, &client);
  int cw = client.right - client.left, ch = client.bottom - client.top;
  if (cw <= 0 || ch <= 0) {
    EndPaint(h, &ps);
    return;
  }
  HDC dc = CreateCompatibleDC(screen);
  HBITMAP bmp = CreateCompatibleBitmap(screen, cw, ch);
  HGDIOBJ old_bmp = SelectObject(dc, bmp);
  SetBkMode(dc, TRANSPARENT);

  // Background and 1px frame border
  SelectObject(dc, GetStockObject(DC_BRUSH));
  SelectObject(dc, GetStockObject(DC_PEN));
  SetDCBrushColor(dc, color(help_hdr.bg));
  FillRect(dc, &client, (HBRUSH)GetStockObject(DC_BRUSH));

  // Header
  int pad = help_pad;
  RECT title_r = {pad, help_px(12), help_close_rect.left - help_px(12),
                  help_px(36)};
  SelectObject(dc, help_font_title);
  SetTextColor(dc, color(help_hdr.fg));
  if (help_title)
    DrawTextW(dc, help_title, -1, &title_r,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  DT_END_ELLIPSIS);

  RECT sub_r = {pad, help_px(36), help_close_rect.left - help_px(12),
                help_header_h - help_px(6)};
  SelectObject(dc, help_font_sub);
  SetTextColor(dc, color(help_hdr.muted));
  if (help_subtitle)
    DrawTextW(dc, help_subtitle, -1, &sub_r,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  DT_END_ELLIPSIS);

  // Close button
  SetDCBrushColor(dc, color(help_close_hover ? help_hdr.border : help_hdr.bg));
  SetDCPenColor(dc, color(help_close_hover ? help_hdr.accent : help_hdr.border));
  RoundRect(dc, help_close_rect.left, help_close_rect.top,
            help_close_rect.right, help_close_rect.bottom, help_px(6),
            help_px(6));
  SelectObject(dc, help_font_key);
  SetTextColor(dc, color(help_close_hover ? help_hdr.fg : help_hdr.muted));
  DrawTextW(dc, L"\u00D7", -1, &help_close_rect,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  // Header divider
  RECT div = {pad, help_header_h - 1, cw - pad, help_header_h};
  SetDCBrushColor(dc, color(help_hdr.border));
  FillRect(dc, &div, (HBRUSH)GetStockObject(DC_BRUSH));

  // Scrollable body
  int body_top = help_header_h + help_px(10);
  int body_bot = ch - help_px(14);
  int saved = SaveDC(dc);
  IntersectClipRect(dc, pad, body_top, cw - pad, body_bot);

  int row_h = help_px(28);
  int sec_h = help_px(26);
  int pill_vpad = help_px(3);
  int pill_rad = help_px(6);
  int gap_kd = help_px(12);

  for (size_t i = 0; i < help_count; ++i) {
    const HelpRow *r = &help_rows[i];
    int x0 = pad + r->col * (help_col_w + help_col_gap);
    int y0 = body_top + r->y - help_scroll;
    int h_item = (r->kind == 0) ? sec_h : row_h;
    if (y0 + h_item < body_top || y0 > body_bot)
      continue;
    if (r->kind == 0) {
      RECT sr = {x0, y0, x0 + help_col_w, y0 + sec_h - help_px(4)};
      SelectObject(dc, help_font_sec);
      SetTextColor(dc, color(help_hdr.accent));
      if (r->key)
        DrawTextW(dc, r->key, -1, &sr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                      DT_END_ELLIPSIS);
      RECT ul = {x0, y0 + sec_h - help_px(3), x0 + help_col_w,
                 y0 + sec_h - help_px(2)};
      SetDCBrushColor(dc, color(help_hdr.border));
      FillRect(dc, &ul, (HBRUSH)GetStockObject(DC_BRUSH));
    } else {
      int kw = r->key_w;
      int max_kw = help_col_w / 2;
      if (kw > max_kw)
        kw = max_kw;
      RECT pill = {x0, y0 + pill_vpad, x0 + kw, y0 + row_h - pill_vpad};
      SetDCBrushColor(dc, color(help_hdr.border));
      SetDCPenColor(dc, color(help_hdr.muted));
      RoundRect(dc, pill.left, pill.top, pill.right, pill.bottom, pill_rad,
                pill_rad);
      SelectObject(dc, help_font_key);
      SetTextColor(dc, color(help_hdr.fg));
      if (r->key)
        DrawTextW(dc, r->key, -1, &pill,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                      DT_END_ELLIPSIS);

      RECT dr = {pill.right + gap_kd, y0, x0 + help_col_w, y0 + row_h};
      SelectObject(dc, help_font_desc);
      SetTextColor(dc, color(help_hdr.fg));
      if (r->desc)
        DrawTextW(dc, r->desc, -1, &dr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                      DT_END_ELLIPSIS);
    }
  }
  RestoreDC(dc, saved);

  // Subtle scrollbar thumb when scrollable
  if (help_max_scroll > 0 && body_bot > body_top) {
    int track_h = body_bot - body_top;
    int thumb_h = max(help_px(24), (int)((int64_t)track_h * track_h /
                                         max(1, help_content_h)));
    int thumb_y = body_top + (int)((int64_t)(track_h - thumb_h) * help_scroll /
                                   help_max_scroll);
    int sb_w = help_px(4);
    int sb_x = cw - help_px(8);
    SetDCBrushColor(dc, color(help_hdr.muted));
    SetDCPenColor(dc, color(help_hdr.muted));
    RoundRect(dc, sb_x, thumb_y, sb_x + sb_w, thumb_y + thumb_h, sb_w, sb_w);
  }

  // Outer 1px border
  SelectObject(dc, GetStockObject(NULL_BRUSH));
  SetDCPenColor(dc, color(help_hdr.accent));
  Rectangle(dc, 0, 0, cw, ch);

  BitBlt(screen, 0, 0, cw, ch, dc, 0, 0, SRCCOPY);
  SelectObject(dc, old_bmp);
  DeleteObject(bmp);
  DeleteDC(dc);
  EndPaint(h, &ps);
}

static LRESULT CALLBACK help_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_PAINT) {
    help_paint(h);
    return 0;
  }
  if (msg == WM_ERASEBKGND)
    return 1;
  if (msg == WM_KEYDOWN) {
    if (w == VK_ESCAPE) {
      help_hide_internal(TRUE);
      return 0;
    }
    if (w == VK_DOWN || w == 'J') {
      help_scroll_by(help_px(32));
      return 0;
    }
    if (w == VK_UP || w == 'K') {
      help_scroll_by(-help_px(32));
      return 0;
    }
    if (w == VK_NEXT) {
      help_scroll_by(help_px(200));
      return 0;
    }
    if (w == VK_PRIOR) {
      help_scroll_by(-help_px(200));
      return 0;
    }
    if (w == VK_HOME) {
      help_scroll_by(-help_max_scroll);
      return 0;
    }
    if (w == VK_END) {
      help_scroll_by(help_max_scroll);
      return 0;
    }
  }
  if (msg == WM_MOUSEWHEEL) {
    int delta = GET_WHEEL_DELTA_WPARAM(w);
    help_scroll_by(-delta * help_px(48) / WHEEL_DELTA);
    return 0;
  }
  if (msg == WM_MOUSEMOVE) {
    POINT pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    BOOL hover = PtInRect(&help_close_rect, pt);
    if (hover != help_close_hover) {
      help_close_hover = hover;
      InvalidateRect(h, &help_close_rect, FALSE);
    }
    if (!help_tracking) {
      TRACKMOUSEEVENT tme = {.cbSize = sizeof(tme),
                             .dwFlags = TME_LEAVE,
                             .hwndTrack = h};
      TrackMouseEvent(&tme);
      help_tracking = TRUE;
    }
    return 0;
  }
  if (msg == WM_MOUSELEAVE) {
    help_tracking = FALSE;
    if (help_close_hover) {
      help_close_hover = FALSE;
      InvalidateRect(h, &help_close_rect, FALSE);
    }
    return 0;
  }
  if (msg == WM_LBUTTONUP) {
    POINT pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    if (PtInRect(&help_close_rect, pt)) {
      help_hide_internal(TRUE);
      return 0;
    }
  }
  if (msg == WM_ACTIVATE) {
    if (LOWORD(w) == WA_INACTIVE && !help_activating && help_visible_flag) {
      help_hide_internal(FALSE);
      return 0;
    }
  }
  if (msg == WM_CLOSE) {
    help_hide_internal(TRUE);
    return 0;
  }
  return DefWindowProcW(h, msg, w, l);
}

int wwm_win32_help_visible(void) {
  return help_window && help_visible_flag && IsWindowVisible(help_window);
}

void wwm_win32_help_hide(void) { help_hide_internal(TRUE); }

void wwm_win32_help_show(const RawHelpHeader *hdr, const RawHelpRow *rows,
                         size_t count, const char *text, size_t text_len) {
  if (!help_window || !hdr)
    return;
  if (!help_visible_flag) {
    HWND fg = GetForegroundWindow();
    if (fg && fg != help_window)
      help_prev_fg = fg;
  }
  help_clear_content();
  help_hdr = *hdr;
  help_dpi = hdr->dpi >= 48 ? (int)hdr->dpi : 96;
  help_title =
      help_dup_utf8(text, text_len, hdr->title_offset, hdr->title_len);
  help_subtitle =
      help_dup_utf8(text, text_len, hdr->subtitle_offset, hdr->subtitle_len);
  wchar_t *font_name =
      help_dup_utf8(text, text_len, hdr->font_offset, hdr->font_len);
  help_font_title = help_make_font(font_name, 14, FW_SEMIBOLD);
  help_font_sub = help_make_font(font_name, 9, FW_NORMAL);
  help_font_sec = help_make_font(font_name, 9, FW_BOLD);
  help_font_key = help_make_font(font_name, 9, FW_SEMIBOLD);
  help_font_desc = help_make_font(font_name, 9, FW_NORMAL);
  free(font_name);

  if (count > 0 && rows) {
    help_rows = calloc(count, sizeof(HelpRow));
    if (help_rows) {
      help_count = count;
      for (size_t i = 0; i < count; ++i) {
        help_rows[i].kind = rows[i].kind;
        help_rows[i].key = help_dup_utf8(text, text_len, rows[i].key_offset,
                                         rows[i].key_len);
        help_rows[i].desc = help_dup_utf8(text, text_len, rows[i].desc_offset,
                                          rows[i].desc_len);
      }
    }
  }

  // Measure keycap pill widths
  HDC dc = GetDC(help_window);
  if (dc) {
    HGDIOBJ old_f = SelectObject(dc, help_font_key);
    int pad_x = help_px(16);
    int min_kw = help_px(44);
    for (size_t i = 0; i < help_count; ++i) {
      if (help_rows[i].kind == 1 && help_rows[i].key) {
        SIZE sz = {0};
        GetTextExtentPoint32W(dc, help_rows[i].key,
                              (int)wcslen(help_rows[i].key), &sz);
        help_rows[i].key_w = max(min_kw, (int)sz.cx + pad_x);
      }
    }
    SelectObject(dc, old_f);
    ReleaseDC(help_window, dc);
  }

  // Compute balanced 2-column (or 1-column on narrow monitors) layout
  int work_w = hdr->w > 0 ? hdr->w : 1920;
  int work_h = hdr->h > 0 ? hdr->h : 1080;
  help_pad = help_px(22);
  help_col_gap = help_px(28);
  help_header_h = help_px(62);
  int target_w = help_px(820);
  int max_w = (work_w * 90) / 100;
  help_win_w = min(target_w, max_w);
  if (help_win_w < help_px(360))
    help_win_w = min(work_w, help_px(360));
  help_col_count = (help_win_w >= help_px(620)) ? 2 : 1;
  help_col_w = (help_win_w - 2 * help_pad -
                (help_col_count - 1) * help_col_gap) /
               help_col_count;

  int row_h = help_px(28);
  int sec_h = help_px(26);
  int sec_gap = help_px(14);
  int col_y[2] = {0, 0};

  size_t i = 0;
  while (i < help_count) {
    size_t end = i + 1;
    while (end < help_count && help_rows[end].kind != 0)
      ++end;
    int col = (help_col_count == 2 && col_y[1] < col_y[0]) ? 1 : 0;
    if (col_y[col] > 0)
      col_y[col] += sec_gap;
    for (size_t k = i; k < end; ++k) {
      help_rows[k].col = col;
      help_rows[k].y = col_y[col];
      col_y[col] += (help_rows[k].kind == 0) ? sec_h : row_h;
    }
    i = end;
  }

  help_content_h = max(col_y[0], col_y[1]);
  int body_pad_v = help_px(24);
  int ideal_h = help_header_h + body_pad_v + help_content_h;
  int max_h = (work_h * 84) / 100;
  help_win_h = min(ideal_h, max_h);
  if (help_win_h < help_header_h + help_px(80))
    help_win_h = help_header_h + help_px(80);
  int viewport_h = help_win_h - help_header_h - body_pad_v;
  help_max_scroll = max(0, help_content_h - viewport_h);
  if (help_scroll > help_max_scroll)
    help_scroll = help_max_scroll;
  if (!help_visible_flag)
    help_scroll = 0;

  int btn = help_px(26);
  help_close_rect = (RECT){help_win_w - help_pad - btn, help_px(16),
                           help_win_w - help_pad, help_px(16) + btn};

  int wx = hdr->x + (work_w - help_win_w) / 2;
  int wy = hdr->y + (work_h - help_win_h) / 2;

  DWORD corner = hdr->corner;
  DwmSetWindowAttribute(help_window, 33, &corner, sizeof corner);
  DWORD border_col = color(hdr->accent);
  DwmSetWindowAttribute(help_window, 34, &border_col, sizeof border_col);

  help_activating = TRUE;
  help_visible_flag = TRUE;
  SetWindowPos(help_window, HWND_TOPMOST, wx, wy, help_win_w, help_win_h,
               SWP_SHOWWINDOW);
  InvalidateRect(help_window, NULL, FALSE);
  UpdateWindow(help_window);
  focus_hwnd(help_window);
  help_activating = FALSE;
}

void wwm_win32_restore_window(Id id) {
  HWND h = hwnd(id);
  if (IsWindow(h) && IsIconic(h))
    ShowWindow(h, SW_RESTORE);
}

void wwm_win32_minimize_window(Id id) {
  HWND h = hwnd(id);
  if (IsWindow(h) && !IsIconic(h))
    ShowWindowAsync(h, SW_MINIMIZE);
}

void wwm_win32_close_window(Id id) { PostMessageW(hwnd(id), WM_CLOSE, 0, 0); }

#define WM_WWM_LAUNCH_FAILED (WM_APP + 4)
#define MAX_LAUNCH_WORKERS 16
static volatile LONG launch_inflight;

typedef struct {
  uint64_t token;
  HWND notify;
  wchar_t *raw_file, *raw_params, *raw_dir;
  wchar_t *file, *params, *dir;
  wchar_t storage[];
} LaunchJob;

static void free_launch(LaunchJob *job) {
  if (job) {
    free(job->file);
    free(job->params);
    free(job->dir);
    free(job);
  }
  InterlockedDecrement(&launch_inflight);
}

static BOOL launch_text(const char *s, size_t len, wchar_t *out) {
  return !len || (s && wide(s, len, out, (int)len + 1));
}

static wchar_t *trim_launch(wchar_t *s) {
  while (iswspace(*s))
    ++s;
  size_t n = wcslen(s);
  while (n && iswspace(s[n - 1]))
    s[--n] = 0;
  return s;
}

static wchar_t *unquote_launch(wchar_t *s) {
  size_t n = wcslen(s);
  if (n >= 2 && *s == L'"' && s[n - 1] == L'"') {
    s[n - 1] = 0;
    return s + 1;
  }
  return s;
}

static wchar_t *expand_launch(const wchar_t *s) {
  wchar_t expanded[PATH_CAP];
  DWORD n = ExpandEnvironmentStringsW(s, expanded, PATH_CAP);
  return n && n <= PATH_CAP ? _wcsdup(expanded) : NULL;
}

static void normalize_slashes(wchar_t *s) {
  if (!s || wcsstr(s, L"://"))
    return;
  for (; *s; ++s)
    if (*s == L'/')
      *s = L'\\';
}

static wchar_t *expand_launch_path(const wchar_t *path) {
  wchar_t *expanded = expand_launch(path);
  normalize_slashes(expanded);
  return expanded;
}

static wchar_t *launch_target(const wchar_t *file) {
  return wcsstr(file, L"://") ? _wcsdup(file) : expand_launch_path(file);
}

static DWORD launch_path_attrs(const wchar_t *path, const wchar_t *dir) {
  if (!dir || !*dir || *path == L'\\' || *path == L'/' ||
      (iswalpha(path[0]) && path[1] == L':') || wcsstr(path, L"://"))
    return GetFileAttributesW(path);

  wchar_t combined[PATH_CAP];
  size_t n = wcslen(dir), len = wcslen(path);
  BOOL separator = dir[n - 1] != L'\\' && dir[n - 1] != L'/';
  if (n + separator + len >= PATH_CAP)
    return INVALID_FILE_ATTRIBUTES;
  wmemcpy(combined, dir, n);
  if (separator)
    combined[n++] = L'\\';
  wmemcpy(combined + n, path, len + 1);
  return GetFileAttributesW(combined);
}

// Try the full path, then successively shorter file prefixes. Only the
// full path can be a directory. Leave PATH and App Paths lookup to the shell.
static wchar_t *existing_launch_target(wchar_t *file, wchar_t *space,
                                       const wchar_t *dir, wchar_t **params) {
  wchar_t *scheme = wcsstr(file, L"://");
  if (scheme && scheme < space)
    return NULL;

  wchar_t *end = file + wcslen(file);
  for (;;) {
    wchar_t saved = *end;
    *end = 0;
    wchar_t *candidate = saved ? launch_target(file) : expand_launch_path(file);
    *end = saved;
    if (candidate && *candidate) {
      DWORD attrs = launch_path_attrs(candidate, dir);
      if (attrs != INVALID_FILE_ATTRIBUTES &&
          (!saved || !(attrs & FILE_ATTRIBUTE_DIRECTORY))) {
        if (saved)
          *params = trim_launch(end);
        return candidate;
      }
    }
    free(candidate);
    if (end == space)
      return NULL;
    while (end > space && !iswspace(end[-1]))
      --end;
    while (end > space && iswspace(end[-1]))
      --end;
  }
}

static BOOL resolve_launch(LaunchJob *job) {
  wchar_t *dir = unquote_launch(trim_launch(job->raw_dir));
  if (*dir && !(job->dir = expand_launch_path(dir)))
    return FALSE;

  wchar_t *file = job->raw_file, *params = job->raw_params;
  if (*params) {
    file = unquote_launch(file);
  } else if (*file == L'"') {
    wchar_t *end = wcschr(++file, L'"');
    if (!end)
      return FALSE;
    *end = 0;
    params = trim_launch(end + 1);
  } else {
    wchar_t *space = file;
    while (*space && !iswspace(*space))
      ++space;
    if (*space) {
      job->file = existing_launch_target(file, space, job->dir, &params);
      if (!job->file) {
        *space = 0;
        params = trim_launch(space + 1);
      }
    }
  }

  if (!job->file)
    job->file = launch_target(file);
  if (!job->file || !*job->file)
    return FALSE;
  return !*params || (job->params = expand_launch(params)) != NULL;
}

static DWORD WINAPI launch_worker(void *data) {
  LaunchJob *job = data;
  BOOL launched = FALSE;
  if (!resolve_launch(job)) {
    fwprintf(stderr, L"wwm: launch failed (invalid command)\n");
  } else {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) {
      fwprintf(stderr, L"wwm: launch failed (0x%08lx)\n", (unsigned long)hr);
    } else {
      SHELLEXECUTEINFOW sei = {.cbSize = sizeof(sei)};
      sei.fMask = SEE_MASK_FLAG_NO_UI;
      sei.lpFile = job->file;
      sei.lpParameters = job->params;
      sei.lpDirectory = job->dir;
      sei.nShow = SW_SHOWNORMAL;
      launched = ShellExecuteExW(&sei);
      if (!launched)
        fwprintf(stderr, L"wwm: launch failed (%lu)\n", GetLastError());
      CoUninitialize();
    }
  }
  if (!launched && job->token && job->notify)
    PostMessageW(job->notify, WM_WWM_LAUNCH_FAILED, (WPARAM)(uint32_t)job->token,
                 (LPARAM)(uint32_t)(job->token >> 32));
  free_launch(job);
  return 0;
}

int wwm_win32_launch_tracked(const char *cmd, size_t cmd_len, const char *args,
                             size_t args_len, const char *dir, size_t dir_len,
                             uint64_t token) {
  if (!cmd_len || cmd_len >= 32767 || args_len >= 32767 || dir_len >= 32767)
    return 0;

  LONG cur;
  do {
    cur = InterlockedCompareExchange(&launch_inflight, 0, 0);
    if (cur >= MAX_LAUNCH_WORKERS)
      return 0;
  } while (InterlockedCompareExchange(&launch_inflight, cur + 1, cur) != cur);

  // Each UTF-8 byte contributes at most one UTF-16 code unit.
  size_t units = cmd_len + args_len + dir_len + 3;
  LaunchJob *job = calloc(1, sizeof(*job) + units * sizeof(wchar_t));
  if (!job)
    goto fail;
  job->token = token;
  job->notify = message_window;
  job->raw_file = job->storage;
  job->raw_params = job->raw_file + cmd_len + 1;
  job->raw_dir = job->raw_params + args_len + 1;
  if (!launch_text(cmd, cmd_len, job->raw_file) ||
      !launch_text(args, args_len, job->raw_params) ||
      !launch_text(dir, dir_len, job->raw_dir))
    goto fail;

  job->raw_file = trim_launch(job->raw_file);
  job->raw_params = trim_launch(job->raw_params);
  if (!*job->raw_file)
    goto fail;
  if (*job->raw_file == L'"') {
    wchar_t *start = job->raw_file + 1;
    wchar_t *end = *job->raw_params ? job->raw_file + wcslen(job->raw_file) - 1
                                    : wcschr(start, L'"');
    if (!end)
      goto fail;
    if (*end == L'"') {
      while (start < end && iswspace(*start))
        ++start;
      if (start >= end)
        goto fail;
    }
  }

  HANDLE thread = CreateThread(NULL, 0, launch_worker, job, 0, NULL);
  if (!thread)
    goto fail;
  CloseHandle(thread);
  return 1;

fail:
  free_launch(job);
  return 0;
}

int wwm_win32_launch(const char *cmd, size_t cmd_len, const char *args,
                     size_t args_len, const char *dir, size_t dir_len) {
  return wwm_win32_launch_tracked(cmd, cmd_len, args, args_len, dir, dir_len, 0);
}

static Event queue[2048];
static unsigned head, tail;
static BOOL dropped;
static HHOOK keyboard;
static HWINEVENTHOOK hooks[6];
static Key bindings[512];
static size_t key_count;
static BOOL consumed[256];
static volatile LONG stopping;
static HANDLE stopped;
static void enqueue(Event e) {
  unsigned next = (tail + 1) % 2048;
  if (next == head) {
    dropped = TRUE;
    return;
  }
  queue[tail] = e;
  tail = next;
}
static void CALLBACK on_event(HWINEVENTHOOK hook, DWORD event, HWND h,
                              LONG object, LONG child, DWORD thread,
                              DWORD time) {
  (void)hook;
  (void)thread;
  (void)time;
  if (!h || object != OBJID_WINDOW || child != CHILDID_SELF)
    return;
  if (event != EVENT_OBJECT_DESTROY && GetAncestor(h, GA_ROOT) != h)
    return;
  unsigned kind;
  switch (event) {
  case EVENT_OBJECT_SHOW:
  case EVENT_OBJECT_UNCLOAKED:
    kind = 1;
    break;
  case EVENT_OBJECT_HIDE:
  case EVENT_OBJECT_CLOAKED:
    kind = 2;
    break;
  case EVENT_OBJECT_DESTROY:
    kind = 3;
    if (h == dragging)
      dragging = NULL;
    break;
  case EVENT_SYSTEM_FOREGROUND:
    kind = 4;
    break;
  case EVENT_SYSTEM_MOVESIZESTART:
    dragging = h;
    kind = 5;
    break;
  case EVENT_SYSTEM_MOVESIZEEND:
    dragging = NULL;
    kind = 6;
    break;
  case EVENT_OBJECT_LOCATIONCHANGE:
    kind = 7;
    break;
  case EVENT_SYSTEM_MINIMIZESTART:
    kind = 8;
    break;
  case EVENT_SYSTEM_MINIMIZEEND:
    kind = 9;
    break;
  case EVENT_OBJECT_NAMECHANGE:
    kind = 10;
    break;
  default:
    return;
  }
  enqueue((Event){(Id)h, kind, 0, 0});
}
static BOOL down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }
static LRESULT CALLBACK on_key(int code, WPARAM msg, LPARAM data) {
  if (code == HC_ACTION) {
    KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)data;
    unsigned vk = k->vkCode;
    if (vk < 256 && vk != VK_PROCESSKEY && vk != VK_PACKET &&
        vk != VK_HANGUL && vk != VK_HANJA && vk != VK_RMENU &&
        !(k->flags & LLKHF_INJECTED)) {
      if (k->flags & LLKHF_UP) {
        if (consumed[vk]) {
          consumed[vk] = FALSE;
          return 1;
        }
      } else {
        BOOL right_alt = down(VK_RMENU);
        // AltGr synthesizes Ctrl. Leave its text input to the foreground app.
        if (right_alt && down(VK_CONTROL))
          return CallNextHookEx(keyboard, code, msg, data);
        unsigned mods = ((down(VK_LMENU) || right_alt) ? 1 : 0) |
                        (down(VK_CONTROL) ? 2 : 0) |
                        (down(VK_SHIFT) ? 4 : 0) |
                        ((down(VK_LWIN) || down(VK_RWIN)) ? 8 : 0);
        for (size_t i = 0; i < key_count; i++)
          if (bindings[i].vk == vk && bindings[i].mods == mods) {
            enqueue((Event){0, 11, mods, vk});
            // Mask a bare Alt/Win release. Injected events bypass this hook.
            if (!consumed[vk] && (mods & (1 | 8))) {
              INPUT mask[2] = {0};
              mask[0].type = mask[1].type = INPUT_KEYBOARD;
              mask[0].ki.wVk = mask[1].ki.wVk = 0xE8;
              mask[1].ki.dwFlags = KEYEVENTF_KEYUP;
              SendInput(2, mask, sizeof(INPUT));
            }
            consumed[vk] = TRUE;
            return 1;
          }
      }
    }
  }
  return CallNextHookEx(keyboard, code, msg, data);
}
void wwm_win32_keys(const Key *keys, size_t n) {
  key_count = n > 512 ? 512 : n;
  if (key_count)
    memcpy(bindings, keys, key_count * sizeof(Key));
}

#define WM_WWM_TRAY (WM_APP + 1)
#define WM_WWM_TRAY_UPDATE (WM_APP + 2)
#define WM_WWM_TRAY_CMD (WM_APP + 3)
#define TRAY_ICON_UID 1
static HANDLE tray_thread, tray_ready;
static HWND tray_window;
static BOOL tray_stopping;
static UINT msg_taskbar_created;
static HICON tray_icons[2];
static BOOL tray_paused, tray_anim_enabled, tray_square_corners,
    tray_autostart_enabled;
static BOOL tray_cursor_follows_focus;
static wchar_t tray_tip[128];

static HICON create_tray_icon(BOOL paused) {
  BITMAPINFO bi = {0};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = 32;
  bi.bmiHeader.biHeight = -32;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  DWORD *bits;
  HBITMAP image =
      CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
  if (!image)
    return NULL;
  for (int y = 0; y < 32; y++) {
    for (int x = 0; x < 32; x++) {
      int dx = min(x, 31 - x), dy = min(y, 31 - y);
      DWORD pixel = dx + dy < 3 ? 0 : 0xff1a1b26;
      if (dy >= 5 && x >= 5 && x < 16)
        pixel = paused ? 0xffe0af68 : 0xff7aa2f7;
      if (x >= 18 && x < 27 && dy >= 5 && dy < 15)
        pixel = y < 16 ? (paused ? 0xff565f89 : 0xffc0caf5)
                       : (paused ? 0xff414868 : 0xff565f89);
      bits[32 * y + x] = pixel;
    }
  }
  DWORD mask_bits[32] = {0};
  HBITMAP mask = CreateBitmap(32, 32, 1, 1, mask_bits);
  ICONINFO info = {TRUE, 0, 0, mask, image};
  HICON icon = mask ? CreateIconIndirect(&info) : NULL;
  if (mask)
    DeleteObject(mask);
  DeleteObject(image);
  return icon;
}

static void notify_tray(DWORD action) {
  NOTIFYICONDATAW nid = {.cbSize = sizeof(nid)};
  nid.hWnd = tray_window;
  nid.uID = TRAY_ICON_UID;
  if (action != NIM_DELETE) {
    EnterCriticalSection(&tray_lock);
    BOOL paused = tray_paused;
    lstrcpynW(nid.szTip, *tray_tip ? tray_tip : L"wwm", ARRAYSIZE(nid.szTip));
    LeaveCriticalSection(&tray_lock);
    HICON *icon = &tray_icons[paused];
    if (!*icon)
      *icon = create_tray_icon(paused);
    if (!*icon)
      return;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_WWM_TRAY;
    nid.hIcon = *icon;
  }
  // Explorer can stall. Keep shell calls outside the shared lock.
  BOOL added = Shell_NotifyIconW(action, &nid) && action != NIM_DELETE;
  EnterCriticalSection(&tray_lock);
  tray_added = added;
  LeaveCriticalSection(&tray_lock);
}

void wwm_win32_tray_update(unsigned paused, unsigned anim, unsigned square_corners,
                           unsigned cursor_follows_focus, unsigned autostart,
                           const char *tip, size_t len) {
  wchar_t next[128] = {0};
  // At most three UTF-8 bytes per UTF-16 code unit.
  size_t n = min(len, (size_t)381);
  while (n < len && n && (tip[n] & 0xc0) == 0x80)
    n--;
  wchar_t decoded[382];
  if (wide(tip, n, decoded, ARRAYSIZE(decoded)))
    lstrcpynW(next, decoded, 128);
  if (IS_HIGH_SURROGATE(next[126]))
    next[126] = 0;
  EnterCriticalSection(&tray_lock);
  BOOL changed = tray_paused != !!paused || wcscmp(tray_tip, next);
  tray_paused = !!paused;
  tray_anim_enabled = !!anim;
  tray_square_corners = !!square_corners;
  tray_cursor_follows_focus = !!cursor_follows_focus;
  tray_autostart_enabled = !!autostart;
  lstrcpynW(tray_tip, next, ARRAYSIZE(tray_tip));
  if (tray_window && (!tray_added || changed))
    PostMessageW(tray_window, WM_WWM_TRAY_UPDATE, 0, 0);
  LeaveCriticalSection(&tray_lock);
}

static void post_tray_command(UINT command) {
  EnterCriticalSection(&tray_lock);
  if (!tray_stopping)
    PostMessageW(message_window, WM_WWM_TRAY_CMD, command, 0);
  LeaveCriticalSection(&tray_lock);
}

static void tray_menu(HWND h) {
  POINT pt;
  if (!GetCursorPos(&pt))
    return;
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  EnterCriticalSection(&tray_lock);
  AppendMenuW(menu, MF_GRAYED, 0, *tray_tip ? tray_tip : L"wwm");
  AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
  AppendMenuW(menu, tray_paused ? MF_CHECKED : 0, 1001, L"Pause Tiling");
  AppendMenuW(menu, tray_anim_enabled ? MF_CHECKED : 0, 1002, L"Animations");
  AppendMenuW(menu, tray_square_corners ? MF_CHECKED : 0, 1007, L"Square Corners");
  AppendMenuW(menu, tray_cursor_follows_focus ? MF_CHECKED : 0, 1008,
              L"Cursor Follows Focus");
  AppendMenuW(menu, tray_autostart_enabled ? MF_CHECKED : 0, 1003,
              L"Start with Windows");
  LeaveCriticalSection(&tray_lock);
  AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
  AppendMenuW(menu, 0, 1004, L"Reload Config");
  AppendMenuW(menu, 0, 1005, L"Reconcile Windows");
  AppendMenuW(menu, 0, 1009, L"Shortcuts Help");
  AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
  AppendMenuW(menu, 0, 1006, L"Quit wwm");
  SetForegroundWindow(h);
  UINT cmd =
      TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                       pt.x, pt.y, h, NULL);
  PostMessageW(h, WM_NULL, 0, 0);
  DestroyMenu(menu);
  if (cmd >= 1001 && cmd <= 1009)
    post_tray_command(cmd - 1000);
}

static LRESULT CALLBACK tray_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_WWM_TRAY_UPDATE) {
    EnterCriticalSection(&tray_lock);
    BOOL added = tray_added;
    LeaveCriticalSection(&tray_lock);
    notify_tray(added ? NIM_MODIFY : NIM_ADD);
    return 0;
  }
  if (msg_taskbar_created && msg == msg_taskbar_created) {
    notify_tray(NIM_ADD);
    return 0;
  }
  if (msg == WM_WWM_TRAY) {
    UINT evt = (UINT)(l & 0xffff);
    if (evt == WM_LBUTTONDBLCLK)
      post_tray_command(1);
    else if (evt == WM_RBUTTONUP || evt == WM_CONTEXTMENU)
      tray_menu(h);
    return 0;
  }
  if (msg == WM_CLOSE) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(h, msg, w, l);
}

static DWORD WINAPI tray_main(void *unused) {
  (void)unused;
  WNDCLASSW wc = {0};
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpfnWndProc = tray_proc;
  wc.lpszClassName = L"WwmTrayWindow";
  RegisterClassW(&wc);
  msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
  HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP,
                           0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
  EnterCriticalSection(&tray_lock);
  tray_window = h;
  BOOL run = h && !tray_stopping;
  LeaveCriticalSection(&tray_lock);
  if (run)
    notify_tray(NIM_ADD);
  SetEvent(tray_ready);
  if (run) {
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    notify_tray(NIM_DELETE);
  }
  EnterCriticalSection(&tray_lock);
  tray_window = NULL;
  LeaveCriticalSection(&tray_lock);
  if (h)
    DestroyWindow(h);
  for (size_t i = 0; i < ARRAYSIZE(tray_icons); i++) {
    if (tray_icons[i])
      DestroyIcon(tray_icons[i]);
    tray_icons[i] = NULL;
  }
  return 0;
}

static LRESULT CALLBACK message_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_WWM_LAUNCH_FAILED) {
    enqueue((Event){((Id)(uint32_t)l << 32) | (Id)(uint32_t)w, 15, 0, 0});
    return 0;
  }
  if (msg == WM_WWM_TRAY_CMD) {
    enqueue((Event){0, 14, 0, (unsigned)w});
    return 0;
  }
  if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED ||
      msg == WM_SETTINGCHANGE || msg == WM_POWERBROADCAST)
    enqueue((Event){0, 12, 0, 0});
  if (msg == WM_CLOSE || msg == WM_ENDSESSION) {
    InterlockedExchange(&stopping, 1);
    return 0;
  }
  return DefWindowProcW(h, msg, w, l);
}
static BOOL WINAPI control(DWORD event) {
  InterlockedExchange(&stopping, 1);
  if (event == CTRL_CLOSE_EVENT || event == CTRL_SHUTDOWN_EVENT ||
      event == CTRL_LOGOFF_EVENT)
    WaitForSingleObject(stopped, 4000);
  return TRUE;
}
int wwm_win32_launch_test_window(unsigned open) {
  if (!open) {
    DestroyWindow(message_window);
    message_window = NULL;
    return 1;
  }
  if (message_window)
    return 0;
  message_window = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                 NULL, NULL, NULL);
  return message_window && SetWindowLongPtrW(message_window, GWLP_WNDPROC,
                                              (LONG_PTR)message_proc);
}

static BOOL release_record(Record *r) {
  if (GetPropW(r->h, property) == (HANDLE)r) {
    restore(r);
    if (r->hidden)
      return FALSE;
    if (r->decorated)
      decorate(r->h, r->border_set, r->original_color, r->original_corner);
    RemovePropW(r->h, property);
  } else if (r->hidden && r->token && IsWindow(r->h) &&
             GetPropW(r->h, recovery_token_prop) == (HANDLE)(uintptr_t)r->token) {
    // Keep the ledger entry even if placement ownership was lost.
    return FALSE;
  }
  set_hidden(r, 0);
  free(r);
  return TRUE;
}
static void stop_tray(void) {
  if (!tray_ready)
    return;
  EnterCriticalSection(&tray_lock);
  tray_stopping = TRUE;
  if (tray_window) {
    PostMessageW(tray_window, WM_CANCELMODE, 0, 0);
    PostMessageW(tray_window, WM_CLOSE, 0, 0);
  }
  LeaveCriticalSection(&tray_lock);
  // Never free resources still in use by a thread stalled in Explorer.
  if (!tray_thread || WaitForSingleObject(tray_thread, 3000) == WAIT_OBJECT_0) {
    if (tray_thread)
      CloseHandle(tray_thread);
    CloseHandle(tray_ready);
    tray_thread = tray_ready = NULL;
    tray_paused = tray_anim_enabled = tray_autostart_enabled = FALSE;
    tray_square_corners = FALSE;
    tray_cursor_follows_focus = FALSE;
    tray_tip[0] = 0;
    DeleteCriticalSection(&tray_lock);
  }
}

void wwm_win32_shutdown(void) {
  if (keyboard) {
    UnhookWindowsHookEx(keyboard);
    keyboard = NULL;
  }
  for (size_t i = 0; i < ARRAYSIZE(hooks); i++)
    if (hooks[i]) {
      UnhookWinEvent(hooks[i]);
      hooks[i] = NULL;
    }
  wwm_win32_bar_stop();
  release_missing(NULL, 0);
  // Startup failures also unwind here, before recovery has run.
  if (daemon_started) {
    records_dirty = TRUE;
    flush_records(NULL);
    free(pending_recovery.items);
    pending_recovery = (RecoveryList){0};
    daemon_started = FALSE;
  }
  // Failed reveals remain in the ledger with their recovery tokens.
  while (records) {
    Record *r = records;
    records = r->next;
    RemovePropW(r->h, property);
    free(r);
  }
  if (drag_preview) {
    DestroyWindow(drag_preview);
    drag_preview = NULL;
  }
  if (overlay) {
    DestroyWindow(overlay);
    overlay = NULL;
    border_visible = FALSE;
  }
  if (help_window) {
    DestroyWindow(help_window);
    help_window = NULL;
    help_visible_flag = FALSE;
    help_prev_fg = NULL;
  }
  help_clear_content();
  stop_tray();
  if (message_window) {
    DestroyWindow(message_window);
    message_window = NULL;
  }
  SetConsoleCtrlHandler(control, FALSE);
  if (stopped) {
    SetEvent(stopped);
    CloseHandle(stopped);
    stopped = NULL;
  }
  if (instance_mutex) {
    CloseHandle(instance_mutex);
    instance_mutex = NULL;
  }
}
int wwm_win32_start(void) {
  if (tray_thread)
    return 0;
  instance_mutex = CreateMutexW(NULL, FALSE, lock_name);
  if (!instance_mutex || GetLastError() == ERROR_ALREADY_EXISTS)
    goto failed;
  HINSTANCE inst = GetModuleHandleW(NULL);
  WNDCLASSW wc = {0};
  wc.hInstance = inst;
  wc.lpfnWndProc = message_proc;
  wc.lpszClassName = L"WwmMessageWindow";
  RegisterClassW(&wc);
  message_window =
      CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0,
                      0, 0, NULL, NULL, inst, NULL);
  wc.lpfnWndProc = overlay_proc;
  wc.lpszClassName = L"WwmBorderOverlay";
  RegisterClassW(&wc);
  overlay = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
      wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
  SetLayeredWindowAttributes(overlay, 0, 255, LWA_ALPHA);
  wc.lpfnWndProc = DefWindowProcW;
  wc.lpszClassName = L"WwmDragPreview";
  RegisterClassW(&wc);
  drag_preview = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
          WS_EX_TOPMOST,
      wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
  wc.lpfnWndProc = help_proc;
  wc.lpszClassName = L"WwmHelpOverlay";
  wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
  RegisterClassW(&wc);
  help_window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                                wc.lpszClassName, L"wwm Shortcuts", WS_POPUP,
                                0, 0, 0, 0, NULL, NULL, inst, NULL);
  stopped = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!overlay || !drag_preview || !help_window || !message_window || !stopped ||
      (GetConsoleWindow() && !SetConsoleCtrlHandler(control, TRUE)))
    goto failed;
  DWORD ranges[][2] = {{EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},
                       {EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND},
                       {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND},
                       {EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE},
                       {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_NAMECHANGE},
                       {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED}};
  for (size_t i = 0; i < ARRAYSIZE(hooks); i++) {
    hooks[i] = SetWinEventHook(ranges[i][0], ranges[i][1], NULL, on_event, 0, 0,
                               WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!hooks[i])
      goto failed;
  }
  keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, on_key, inst, 0);
  if (!keyboard)
    goto failed;
  tray_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!tray_ready)
    goto failed;
  InitializeCriticalSection(&tray_lock);
  tray_stopping = FALSE;
  tray_thread = CreateThread(NULL, 0, tray_main, NULL, 0, NULL);
  if (!tray_thread)
    goto failed;
  if (WaitForSingleObject(tray_ready, 2000) == WAIT_OBJECT_0) {
    EnterCriticalSection(&tray_lock);
    BOOL created = tray_window != NULL;
    LeaveCriticalSection(&tray_lock);
    if (!created)
      goto failed;
  }
  AllowSetForegroundWindow(ASFW_ANY);
  daemon_started = TRUE;
  return 1;
failed:
  wwm_win32_shutdown();
  return 0;
}
void wwm_win32_pump_messages(unsigned timeout) {
  if (head == tail)
    MsgWaitForMultipleObjectsEx(0, NULL, timeout, QS_ALLINPUT,
                                MWMO_INPUTAVAILABLE);
  MSG msg;
  for (int i = 0; i < 256 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); i++) {
    if (msg.message == WM_QUIT)
      InterlockedExchange(&stopping, 1);
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}
int wwm_win32_poll_events(Event *out, size_t cap) {
  size_t n = 0;
  if (stopping && cap)
    out[n++] = (Event){0, 13, 0, 0};
  if (dropped && n < cap) {
    out[n++] = (Event){0, 12, 0, 0};
    dropped = FALSE;
  }
  while (head != tail && n < cap) {
    out[n++] = queue[head];
    head = (head + 1) % 2048;
  }
  Record **link = &records;
  while (*link) {
    Record *r = *link;
    if (GetPropW(r->h, property) != (HANDLE)r) {
      Record *next = r->next;
      if (release_record(r)) {
        *link = next;
        continue;
      }
    }
    link = &r->next;
  }
  return (int)n;
}
int wwm_win32_recovery_test_owner(const char *path, size_t len) {
  wchar_t name[PATH_CAP];
  if (records || !wide(path, len, name, PATH_CAP))
    return 0;
  HWND h = recovery_test_window();
  Record *r = h ? track(h) : NULL;
  BOOL ok = FALSE;
  if (r) {
    ShowWindow(h, SW_SHOWNOACTIVATE);
    conceal(r, 1, name);
    HANDLE token = GetPropW(h, recovery_token_prop);
    RemovePropW(h, property);
    wwm_win32_poll_events(NULL, 0);
    release_missing(NULL, 0);
    records_dirty = TRUE;
    ok = token && flush_records(name) && !IsWindowVisible(h) &&
         GetPropW(h, recovery_token_prop) == token &&
         wwm_win32_recover_path(path, len) == 1 && IsWindowVisible(h) &&
         !GetPropW(h, recovery_token_prop);
  }
  if (h)
    DestroyWindow(h);
  free(records);
  records = NULL;
  records_dirty = FALSE;
  DeleteFileW(name);
  return ok;
}

Id wwm_win32_hover(void) {
  POINT pt;
  if (!GetCursorPos(&pt))
    return 0;
  return (Id)GetAncestor(WindowFromPoint(pt), GA_ROOT);
}
