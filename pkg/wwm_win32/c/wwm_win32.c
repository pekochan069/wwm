#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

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
  List *l = (List *)arg;
  if (l->n == l->cap)
    return FALSE;
  MONITORINFO info = {sizeof info};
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
  unsigned hidden;
  DWORD original_color, original_corner;
  RECT saved;
  BOOL decorated;
  struct Record *next;
} Record;
static Record *records;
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
  if (!SetPropW(h, property, r)) {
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
  if (field == 0) {
    MONITORINFOEXW mi = {sizeof mi};
    if (GetMonitorInfoW((HMONITOR)h, (MONITORINFO *)&mi))
      wcscpy_s(tmp, 4096, mi.szDevice);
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
static void decorate(HWND h, DWORD rgb, DWORD corner) {
  DwmSetWindowAttribute(h, 34, &rgb, sizeof rgb);
  DwmSetWindowAttribute(h, 33, &corner, sizeof corner);
}
static void restore(Record *r) {
  HWND h = r->h;
  if (!r->hidden || GetPropW(h, property) != (HANDLE)r)
    return;
  if (r->hidden == 1 &&
      !SetWindowPos(h, NULL, 0, 0, 0, 0,
                    SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOZORDER |
                        SWP_NOMOVE | SWP_NOSIZE))
    ShowWindow(h, SW_SHOWNOACTIVATE);
  if (r->hidden == 2) {
    RECT saved = r->saved;
    if (!MonitorFromRect(&saved, MONITOR_DEFAULTTONULL)) {
      MONITORINFO m = {sizeof m};
      if (GetMonitorInfoW(MonitorFromRect(&saved, MONITOR_DEFAULTTONEAREST),
                          &m)) {
        saved.left = m.rcWork.left;
        saved.top = m.rcWork.top;
      }
    }
    SetWindowPos(h, NULL, saved.left, saved.top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  if (r->hidden == 3) {
    BOOL off = FALSE;
    DwmSetWindowAttribute(h, DWMWA_CLOAK, &off, sizeof off);
  }
  r->hidden = 0;
}
static void conceal(Record *r, unsigned method) {
  if (r->hidden == method)
    return;
  restore(r);
  HWND h = r->h;
  if (!GetWindowRect(h, &r->saved))
    return;
  if (method == 3) {
    BOOL on = TRUE;
    if (SUCCEEDED(DwmSetWindowAttribute(h, DWMWA_CLOAK, &on, sizeof on))) {
      r->hidden = 3;
      return;
    }
  }
  if (method == 2 && SetWindowPos(h, NULL, -32000, -32000, 0, 0,
                                  SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)) {
    r->hidden = 2;
    return;
  }
  if (SetWindowPos(h, NULL, 0, 0, 0, 0,
                   SWP_HIDEWINDOW | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE |
                       SWP_NOSIZE))
    r->hidden = 1;
}
static HWND overlay, message_window;
static HWND dragging;
static DWORD border_rgb;
static Id border_id;
static RECT border_rect;
static int border_width;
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
void wwm_win32_border(Id id, int width, unsigned rgb) {
  if (!overlay)
    return;
  HWND h = hwnd(id);
  RECT r;
  if (!id || width <= 0 || !IsWindowVisible(h) || IsIconic(h) ||
      !GetWindowRect(h, &r)) {
    if (border_visible)
      ShowWindow(overlay, SW_HIDE);
    border_visible = FALSE;
    return;
  }
  r = frame(h, r);
  HWND prev = GetWindow(h, GW_HWNDPREV);
  BOOL topmost = (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
  BOOL was_topmost =
      (GetWindowLongPtrW(overlay, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
  BOOL changed = !border_visible || id != border_id || width != border_width ||
                 rgb != border_rgb || !EqualRect(&r, &border_rect);
  if (!changed && prev == overlay && topmost == was_topmost)
    return;

  int w = r.right - r.left + 2 * width, ht = r.bottom - r.top + 2 * width;
  if (!border_visible || width != border_width ||
      r.right - r.left != border_rect.right - border_rect.left ||
      r.bottom - r.top != border_rect.bottom - border_rect.top) {
    HRGN outer = CreateRectRgn(0, 0, w, ht),
         inner = CreateRectRgn(width, width, w - width, ht - width);
    BOOL ok = outer && inner && CombineRgn(outer, outer, inner, RGN_DIFF) != ERROR &&
              SetWindowRgn(overlay, outer, FALSE);
    if (inner)
      DeleteObject(inner);
    if (!ok) {
      if (outer)
        DeleteObject(outer);
      ShowWindow(overlay, SW_HIDE);
      border_visible = FALSE;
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
  if (!SetWindowPos(overlay, after, r.left - width, r.top - width, w, ht, flags)) {
    ShowWindow(overlay, SW_HIDE);
    border_visible = FALSE;
    return;
  }
  border_visible = TRUE;
  border_id = id;
  border_rect = r;
  border_width = width;
  border_rgb = rgb;
  if (changed) {
    InvalidateRect(overlay, NULL, FALSE);
    UpdateWindow(overlay);
  }
}
static BOOL place(const Placement *p, HDWP *batch, unsigned method, BOOL dwm) {
  HWND h = hwnd(p->id);
  if (!IsWindow(h) || h == dragging || IsIconic(h))
    return TRUE;
  Record *r = track(h);
  if (!r)
    return TRUE;
  if (!p->visible) {
    conceal(r, method);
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
  if (dwm || r->decorated || p->corner) {
    decorate(h, dwm ? color(p->color) : 0xffffffff, p->corner);
    r->decorated = TRUE;
  }
  if (!r->hidden && !p->raise && x == outer.left && y == outer.top &&
      w == outer.right - outer.left && ht == outer.bottom - outer.top)
    return TRUE;
  if (batch) {
    *batch = DeferWindowPos(*batch, h, HWND_TOP, x, y, w, ht, flags);
    return *batch != NULL;
  }
  return SetWindowPos(h, HWND_TOP, x, y, w, ht, flags);
}
static void release_record(Record *r);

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
      *link = r->next;
      release_record(r);
    } else
      link = &r->next;
  }
}
void wwm_win32_apply(const Placement *items, size_t n, unsigned method,
                     unsigned dwm) {
  release_missing(items, n);
  if (!n)
    return;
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
      if (r->hidden == 3)
        restore(r);
      else
        r->hidden = 0;
    }
  }
}
Id wwm_win32_foreground(void) { return (Id)GetForegroundWindow(); }
void wwm_win32_focus(Id id, unsigned warp) {
  HWND target = hwnd(id);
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
  RECT r;
  if (warp && GetForegroundWindow() == target && GetWindowRect(target, &r))
    SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
}
void wwm_win32_close_window(Id id) { PostMessageW(hwnd(id), WM_CLOSE, 0, 0); }
int wwm_win32_launch(const char *cmd, size_t n) {
  if (!n || n >= 32767 || memchr(cmd, 0, n))
    return 0;
  wchar_t line[32768];
  int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cmd, (int)n,
                                line, 32767);
  if (!len)
    return 0;
  line[len] = 0;
  STARTUPINFOW si = {sizeof si};
  PROCESS_INFORMATION pi;
  if (!CreateProcessW(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    return 0;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return 1;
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
  enqueue((Event){(Id)h, kind});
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
static LRESULT CALLBACK message_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED ||
      msg == WM_SETTINGCHANGE || msg == WM_POWERBROADCAST)
    enqueue((Event){0, 12});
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
static void release_record(Record *r) {
  if (GetPropW(r->h, property) == (HANDLE)r) {
    restore(r);
    if (r->decorated)
      decorate(r->h, r->original_color, r->original_corner);
    RemovePropW(r->h, property);
  }
  free(r);
}
void wwm_win32_shutdown(void) {
  if (keyboard) {
    UnhookWindowsHookEx(keyboard);
    keyboard = NULL;
  }
  for (int i = 0; i < ARRAYSIZE(hooks); i++)
    if (hooks[i]) {
      UnhookWinEvent(hooks[i]);
      hooks[i] = NULL;
    }
  while (records) {
    Record *r = records;
    records = r->next;
    release_record(r);
  }
  if (overlay) {
    DestroyWindow(overlay);
    overlay = NULL;
    border_visible = FALSE;
  }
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
}
int wwm_win32_start(void) {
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
  stopped = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!overlay || !message_window || !stopped ||
      !SetConsoleCtrlHandler(control, TRUE))
    goto failed;
  DWORD ranges[][2] = {{EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},
                       {EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND},
                       {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND},
                       {EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE},
                       {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_NAMECHANGE},
                       {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED}};
  for (int i = 0; i < ARRAYSIZE(hooks); i++) {
    hooks[i] = SetWinEventHook(ranges[i][0], ranges[i][1], NULL, on_event, 0, 0,
                               WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!hooks[i])
      goto failed;
  }
  keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, on_key, inst, 0);
  if (!keyboard)
    goto failed;
  AllowSetForegroundWindow(ASFW_ANY);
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
    out[n++] = (Event){0, 13};
  if (dropped && n < cap) {
    out[n++] = (Event){0, 12};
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
      *link = r->next;
      free(r);
    } else
      link = &r->next;
  }
  return (int)n;
}
Id wwm_win32_hover(void) {
  POINT pt;
  if (!GetCursorPos(&pt))
    return 0;
  return (Id)GetAncestor(WindowFromPoint(pt), GA_ROOT);
}
