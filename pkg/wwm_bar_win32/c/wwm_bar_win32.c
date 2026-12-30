#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#define UNICODE
#include <limits.h>
#include <shellscalingapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <windowsx.h>

#define PATH_CAP 32768
#define MAX_BARS 16
#define MAX_EVENTS 128

typedef struct {
  int32_t x;
  int32_t y;
  int32_t w;
  int32_t h;
  uint32_t dpi;
  uint32_t visible;
  uint64_t first;
  uint64_t count;
} RawBar;

typedef struct {
  uint32_t zone;
  uint32_t kind;
  uint32_t clickable;
  uint64_t text_offset;
  uint64_t text_len;
} RawSegment;

typedef struct {
  uint32_t bg;
  uint32_t fg;
  uint32_t accent;
  uint32_t muted;
  uint32_t border;
  uint32_t urgent;
  uint32_t bottom;
  int32_t font_size;
  uint64_t font_len;
} RawTheme;

typedef struct {
  uint64_t id;
  int32_t x;
  int32_t y;
  int32_t w;
  int32_t h;
  int32_t wx;
  int32_t wy;
  int32_t ww;
  int32_t wh;
  uint32_t dpi;
  uint32_t primary;
} RawMonitor;

typedef struct {
  uint32_t cpu;
  uint32_t mem;
  uint32_t battery;
  uint32_t has_battery;
  uint32_t charging;
  uint32_t month;
  uint32_t day;
  uint32_t hour;
  uint32_t minute;
} RawMetrics;

typedef struct {
  uint32_t kind;
  uint32_t a;
  uint32_t b;
} BarEvent;

enum Zone { Left, Center, Right };
enum Kind {
  WorkspaceActive,
  WorkspaceOccupied,
  WorkspaceEmpty,
  Layout,
  Mode,
  Paused,
  Title,
  Cpu,
  Memory,
  Battery,
  Clock,
  Disconnected
};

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

static int path_bytes(const wchar_t *path, char *buf, size_t cap) {
  if (!cap || cap > INT_MAX)
    return 0;
  return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path,
                             (int)wcslen(path), buf, (int)cap, NULL, NULL);
}

int wwm_bar_win32_exe_dir(char *buf, size_t cap) {
  wchar_t exe[PATH_CAP];
  if (!module_path(exe))
    return 0;
  wchar_t *sep = wcsrchr(exe, L'\\');
  if (!sep)
    return 0;
  *sep = 0;
  return path_bytes(exe, buf, cap);
}

int wwm_bar_win32_init_dpi(void) {
  return SetProcessDpiAwarenessContext(
      DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

void wwm_bar_win32_hide_console(void) {
  DWORD pid;
  HWND console = GetConsoleWindow();
  if (console && GetConsoleProcessList(&pid, 1) == 1)
    ShowWindow(console, SW_HIDE);
  FreeConsole();
}

typedef struct {
  RawMonitor *out;
  size_t count, cap;
} MonitorList;

static BOOL CALLBACK monitor_cb(HMONITOR m, HDC dc, LPRECT area, LPARAM param) {
  (void)dc;
  (void)area;
  MonitorList *list = (MonitorList *)param;
  if (list->count >= list->cap)
    return FALSE;
  MONITORINFO info = {.cbSize = sizeof info};
  if (!GetMonitorInfoW(m, &info))
    return TRUE;
  RECT r = info.rcMonitor, w = info.rcWork;
  UINT dpi = 96, y = 96;
  if (FAILED(GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &dpi, &y)))
    dpi = 96;
  list->out[list->count++] = (RawMonitor){(uintptr_t)m,
                                          r.left,
                                          r.top,
                                          r.right - r.left,
                                          r.bottom - r.top,
                                          w.left,
                                          w.top,
                                          w.right - w.left,
                                          w.bottom - w.top,
                                          dpi,
                                          info.dwFlags & MONITORINFOF_PRIMARY};
  return TRUE;
}

int wwm_bar_win32_monitors(RawMonitor *out, size_t cap) {
  MonitorList list = {out, 0, cap};
  EnumDisplayMonitors(NULL, NULL, monitor_cb, (LPARAM)&list);
  return (int)list.count;
}

static uint64_t ticks(FILETIME t) {
  return ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
}

void wwm_bar_win32_metrics(RawMetrics *out, size_t cap) {
  if (!cap)
    return;
  *out = (RawMetrics){0};
  static uint64_t last_idle, last_total;
  FILETIME idle, kernel, user;
  if (GetSystemTimes(&idle, &kernel, &user)) {
    uint64_t total = ticks(kernel) + ticks(user);
    if (last_total && total > last_total && ticks(idle) >= last_idle) {
      uint64_t elapsed = total - last_total;
      uint64_t rest = ticks(idle) - last_idle;
      if (rest < elapsed)
        out->cpu = (uint32_t)(100.0 * (elapsed - rest) / elapsed);
    }
    last_idle = ticks(idle);
    last_total = total;
  }
  MEMORYSTATUSEX status = {.dwLength = sizeof status};
  if (GlobalMemoryStatusEx(&status))
    out->mem = status.dwMemoryLoad;
  SYSTEM_POWER_STATUS power;
  if (GetSystemPowerStatus(&power) && power.BatteryFlag != 128 &&
      power.BatteryFlag != 255 && power.BatteryLifePercent <= 100) {
    out->has_battery = 1;
    out->battery = power.BatteryLifePercent;
    out->charging = (power.BatteryFlag & 8) != 0;
  }
  SYSTEMTIME t;
  GetLocalTime(&t);
  out->month = t.wMonth;
  out->day = t.wDay;
  out->hour = t.wHour;
  out->minute = t.wMinute;
}

typedef struct {
  RECT rect;
  wchar_t *text;
  unsigned zone, kind, clickable;
} Segment;

typedef struct {
  HWND hwnd;
  HFONT normal, bold;
  RawTheme theme;
  Segment *segments;
  int count, hover, dpi;
} Bar;

static Bar bars[MAX_BARS];
static HANDLE instance, parent;
static volatile LONG quitting;
static BOOL display_changed;
static BarEvent events[MAX_EVENTS];
static size_t pending;
static const wchar_t class_name[] = L"WwmStatusBar";

static int px(const Bar *bar, int value) { return MulDiv(value, bar->dpi, 96); }

static BOOL semibold(unsigned kind) {
  return kind == WorkspaceActive || kind == Layout || kind == Mode ||
         kind == Paused || kind == Clock;
}

static void clear_content(Bar *bar) {
  for (int i = 0; i < bar->count; ++i)
    free(bar->segments[i].text);
  free(bar->segments);
  bar->segments = NULL;
  bar->count = 0;
  if (bar->normal)
    DeleteObject(bar->normal);
  if (bar->bold)
    DeleteObject(bar->bold);
  bar->normal = bar->bold = NULL;
}

static int hit(const Bar *bar, POINT p) {
  for (int i = 0; i < bar->count; ++i) {
    const Segment *s = &bar->segments[i];
    if (s->clickable && PtInRect(&s->rect, p))
      return i;
  }
  return -1;
}

typedef struct {
  uint32_t zone;
  int32_t width;
} RawLayoutItem;

typedef struct {
  int32_t left, top, right, bottom;
} RawRect;

void wwm_bar_win32_layout_rects(int32_t bar_w, int32_t bar_h, uint32_t dpi,
                                uint32_t bottom, const RawLayoutItem *items,
                                size_t count, RawRect *out, size_t out_cap) {
  size_t n = min(count, out_cap);
  if (!n)
    return;
  memset(out, 0, n * sizeof(*out));
  if (bar_w <= 0 || bar_h <= 0)
    return;

  int eff_dpi = dpi ? (int)dpi : 96;
  int gap = MulDiv(5, eff_dpi, 96);
  int pad = MulDiv(9, eff_dpi, 96);
  int inset = MulDiv(3, eff_dpi, 96);
  int content_top = bottom ? 1 : 0;
  int content_bottom = bar_h - (bottom ? 0 : 1);
  if (content_bottom <= content_top) {
    content_top = 0;
    content_bottom = bar_h;
  }
  int top = content_top + inset, bot = content_bottom - inset;
  if (bot <= top) {
    top = content_top;
    bot = content_bottom;
  }

  int left = pad, right = bar_w - pad;
  // Allocate trailing widgets first so the clock stays visible on narrow
  // displays.
  for (size_t i = n; i-- > 0 && right > left;) {
    const RawLayoutItem *s = &items[i];
    if (s->zone != Right || s->width <= 0)
      continue;
    int start = max(left, right - s->width);
    out[i] = (RawRect){start, top, right, bot};
    right = start - gap;
  }
  for (size_t i = 0; i < n && left < right; ++i) {
    const RawLayoutItem *s = &items[i];
    if (s->zone != Left || s->width <= 0)
      continue;
    int end = left + min(right - left, s->width);
    out[i] = (RawRect){left, top, end, bot};
    left = end + min(gap, right - end);
  }

  int64_t center_total = 0;
  for (size_t i = 0; i < n; ++i) {
    if (items[i].zone == Center && items[i].width > 0) {
      if (center_total)
        center_total += gap;
      center_total += items[i].width;
    }
  }
  if (!center_total || left >= right)
    return;
  int64_t cx = ((int64_t)bar_w - center_total) / 2;
  if (cx + center_total > right)
    cx = right - center_total;
  if (cx < left)
    cx = left;
  for (size_t i = 0; i < n && cx < right; ++i) {
    if (items[i].zone != Center || items[i].width <= 0)
      continue;
    int64_t end = min((int64_t)right, cx + items[i].width);
    out[i] = (RawRect){(int32_t)cx, top, (int32_t)end, bot};
    cx = end + gap;
  }
}

static void layout(Bar *bar, const RawBar *raw) {
  if (bar->count <= 0)
    return;
  size_t n = bar->count;
  RawLayoutItem *items = calloc(n, sizeof(*items));
  RawRect *rects = calloc(n, sizeof(*rects));
  if (!items || !rects)
    goto cleanup;
  HDC dc = GetDC(bar->hwnd);
  if (!dc)
    goto cleanup;
  int saved = SaveDC(dc);
  for (int i = 0; i < bar->count; ++i) {
    Segment *s = &bar->segments[i];
    if (!s->text)
      continue;
    SelectObject(dc, semibold(s->kind) ? bar->bold : bar->normal);
    SIZE size = {0};
    GetTextExtentPoint32W(dc, s->text, (int)wcslen(s->text), &size);
    items[i].zone = s->zone;
    items[i].width = size.cx + px(bar, s->zone == Right ? 10 : 16);
  }
  RestoreDC(dc, saved);
  ReleaseDC(bar->hwnd, dc);

  wwm_bar_win32_layout_rects(raw->w, raw->h, raw->dpi, bar->theme.bottom,
                             items, n, rects, n);
  for (size_t i = 0; i < n; ++i) {
    RawRect r = rects[i];
    bar->segments[i].rect = (RECT){r.left, r.top, r.right, r.bottom};
  }
cleanup:
  free(rects);
  free(items);
}

static COLORREF color(uint32_t rgb) { return RGB(rgb >> 16, rgb >> 8, rgb); }
static uint32_t brighten(uint32_t rgb) {
  return rgb + (((0xffffff - rgb) >> 3) & 0x1f1f1f);
}

static void fill(HDC dc, RECT r, uint32_t rgb) {
  SetDCBrushColor(dc, color(rgb));
  FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

static void draw_segment(HDC dc, const Bar *bar, const Segment *s, BOOL hover) {
  RECT r = s->rect;
  if (IsRectEmpty(&r) || !s->text)
    return;
  int saved = SaveDC(dc);
  if (!saved)
    return;
  IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
  RawTheme t = bar->theme;
  uint32_t bg = t.bg, fg = t.fg;
  switch (s->kind) {
  case WorkspaceActive:
    bg = t.accent;
    fg = t.bg;
    break;
  case WorkspaceOccupied:
    bg = t.border;
    break;
  case WorkspaceEmpty:
    fg = t.muted;
    break;
  case Mode:
  case Paused:
    bg = t.urgent;
    fg = t.bg;
    break;
  case Clock:
  case Layout:
    fg = t.accent;
    break;
  case Disconnected:
    fg = t.urgent;
    break;
  }
  if (hover)
    bg = brighten(bg);
  SelectObject(dc, GetStockObject(DC_BRUSH));
  SelectObject(dc, GetStockObject(DC_PEN));
  SetDCBrushColor(dc, color(bg));
  SetDCPenColor(dc, color(s->kind == Layout ? t.accent : bg));
  if (bg != t.bg || s->kind == Layout)
    RoundRect(dc, r.left, r.top, r.right, r.bottom, px(bar, 10), px(bar, 10));
  if (s->kind == WorkspaceOccupied)
    fill(dc,
         (RECT){r.left + px(bar, 5), r.bottom - 2, r.right - px(bar, 5),
                r.bottom},
         t.accent);
  SelectObject(dc, semibold(s->kind) ? bar->bold : bar->normal);
  SetTextColor(dc, color(fg));
  InflateRect(&r, -px(bar, 3), 0);
  if (!IsRectEmpty(&r))
    DrawTextW(dc, s->text, -1, &r,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  DT_END_ELLIPSIS);
  RestoreDC(dc, saved);
}

static void paint(HWND hwnd, const Bar *bar) {
  PAINTSTRUCT ps;
  HDC target = BeginPaint(hwnd, &ps);
  RECT r;
  GetClientRect(hwnd, &r);
  HDC dc = CreateCompatibleDC(target);
  HBITMAP bmp = CreateCompatibleBitmap(target, r.right, r.bottom);
  if (dc && bmp) {
    HGDIOBJ prev = SelectObject(dc, bmp);
    fill(dc, r, bar->theme.bg);
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < bar->count; ++i)
      draw_segment(dc, bar, &bar->segments[i], bar->hover == i);
    int y = bar->theme.bottom ? 0 : r.bottom - 1;
    fill(dc, (RECT){0, y, r.right, y + 1}, bar->theme.border);
    BitBlt(target, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, prev);
  }
  if (bmp)
    DeleteObject(bmp);
  if (dc)
    DeleteDC(dc);
  EndPaint(hwnd, &ps);
}

static int cursor_hit(const Bar *bar) {
  POINT p;
  if (!GetCursorPos(&p) || !ScreenToClient(bar->hwnd, &p))
    return -1;
  return hit(bar, p);
}

static LRESULT CALLBACK bar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Bar *bar = (Bar *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  if (msg == WM_NCCREATE) {
    bar = (Bar *)((CREATESTRUCTW *)lp)->lpCreateParams;
    bar->hwnd = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)bar);
  }
  if (!bar)
    return DefWindowProcW(hwnd, msg, wp, lp);
  switch (msg) {
  case WM_MOUSEACTIVATE:
    return MA_NOACTIVATE;
  case WM_ERASEBKGND:
    return 1;
  case WM_PAINT:
    paint(hwnd, bar);
    return 0;
  case WM_SETCURSOR:
    if (LOWORD(lp) == HTCLIENT) {
      SetCursor(LoadCursorW(NULL, cursor_hit(bar) >= 0 ? IDC_HAND : IDC_ARROW));
      return TRUE;
    }
    break;
  case WM_MOUSEMOVE:
  case WM_MOUSELEAVE: {
    int hover = -1;
    if (msg == WM_MOUSEMOVE) {
      TRACKMOUSEEVENT track = {sizeof track, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&track);
      hover = hit(bar, (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
    }
    if (hover != bar->hover) {
      bar->hover = hover;
      InvalidateRect(hwnd, NULL, FALSE);
    }
    return 0;
  }
  case WM_LBUTTONUP: {
    int index = hit(bar, (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
    if (index >= 0 && pending < MAX_EVENTS)
      events[pending++] =
          (BarEvent){1, (uint32_t)(bar - bars), (uint32_t)index};
    return 0;
  }
  case WM_DISPLAYCHANGE:
  case WM_DPICHANGED:
  case WM_SETTINGCHANGE:
    display_changed = TRUE;
    return 0;
  case WM_ENDSESSION:
    if (!wp)
      return 0;
    InterlockedExchange(&quitting, 1);
    return 0;
  case WM_CLOSE:
    InterlockedExchange(&quitting, 1);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

static BOOL WINAPI control(DWORD event) {
  (void)event;
  InterlockedExchange(&quitting, 1);
  return TRUE;
}

static void destroy(Bar *bar) {
  if (bar->hwnd)
    DestroyWindow(bar->hwnd);
  clear_content(bar);
  *bar = (Bar){0};
}

void wwm_bar_win32_shutdown(void) {
  SetConsoleCtrlHandler(control, FALSE);
  for (int i = 0; i < MAX_BARS; ++i)
    destroy(&bars[i]);
  UnregisterClassW(class_name, GetModuleHandleW(NULL));
  if (parent)
    CloseHandle(parent);
  if (instance)
    CloseHandle(instance);
  parent = instance = NULL;
}

int wwm_bar_win32_start(uint32_t parent_pid) {
  instance = CreateMutexW(NULL, FALSE, L"Local\\wwm.bar.lock");
  if (!instance || GetLastError() == ERROR_ALREADY_EXISTS) {
    if (instance)
      CloseHandle(instance);
    instance = NULL;
    return 0;
  }
  WNDCLASSW cls = {.lpfnWndProc = bar_proc,
                   .hInstance = GetModuleHandleW(NULL),
                   .hCursor = LoadCursorW(NULL, IDC_ARROW),
                   .lpszClassName = class_name};
  if (parent_pid)
    parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
  if ((parent_pid && !parent) || !RegisterClassW(&cls)) {
    wwm_bar_win32_shutdown();
    return 0;
  }
  pending = 0;
  display_changed = FALSE;
  InterlockedExchange(&quitting, 0);
  SetConsoleCtrlHandler(control, TRUE);
  return 1;
}

int wwm_bar_win32_parent_alive(void) {
  return !parent || WaitForSingleObject(parent, 0) == WAIT_TIMEOUT;
}

static HFONT make_font(int height, int weight, const wchar_t *family) {
  return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, family);
}

static void update(Bar *bar, const RawBar *raw, const RawSegment *segs,
                   const char *text, size_t len, const RawTheme *theme,
                   const wchar_t *family) {
  if (!bar->hwnd &&
      !CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                       class_name, L"wwm", WS_POPUP, raw->x, raw->y, raw->w,
                       raw->h, NULL, NULL, GetModuleHandleW(NULL), bar)) {
    bar->hwnd = NULL;
    return;
  }
  clear_content(bar);
  if (!raw->visible || raw->w <= 0 || raw->h <= 0) {
    ShowWindow(bar->hwnd, SW_HIDE);
    return;
  }
  bar->theme = *theme;
  bar->dpi = raw->dpi ? (int)raw->dpi : 96;
  int height = -MulDiv(theme->font_size, bar->dpi, 72);
  bar->normal = make_font(height, FW_NORMAL, family);
  bar->bold = make_font(height, FW_SEMIBOLD, family);
  bar->segments = calloc(raw->count, sizeof(Segment));
  if (bar->segments)
    bar->count = (int)raw->count;
  for (int i = 0; i < bar->count; ++i) {
    Segment *s = &bar->segments[i];
    const RawSegment *src = &segs[raw->first + i];
    if (src->text_offset > len || src->text_len > len - src->text_offset ||
        src->text_len >= INT_MAX)
      continue;
    s->zone = src->zone;
    s->kind = src->kind;
    s->clickable = src->clickable;
    s->text = calloc(src->text_len + 1, sizeof(wchar_t));
    if (s->text)
      wide(text + src->text_offset, src->text_len, s->text,
           (int)src->text_len + 1);
  }
  layout(bar, raw);
  SetWindowPos(bar->hwnd, HWND_TOPMOST, raw->x, raw->y, raw->w, raw->h,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
  bar->hover = cursor_hit(bar);
  InvalidateRect(bar->hwnd, NULL, FALSE);
}

void wwm_bar_win32_sync(const RawBar *raw, size_t count, const RawSegment *segs,
                        size_t n, const char *text, size_t len,
                        const RawTheme *theme, size_t themes) {
  if (!themes || theme->font_len > len)
    return;
  wchar_t family[LF_FACESIZE] = {0};
  if (!wide(text, theme->font_len, family, LF_FACESIZE))
    wcscpy_s(family, LF_FACESIZE, L"Segoe UI");
  for (size_t i = 0; i < MAX_BARS; ++i) {
    if (i >= count || raw[i].first > n || raw[i].count > n - raw[i].first ||
        raw[i].count > INT_MAX) {
      if (bars[i].hwnd)
        destroy(&bars[i]);
      continue;
    }
    update(&bars[i], &raw[i], segs, text, len, theme, family);
  }
}

void wwm_bar_win32_pump_messages(uint32_t timeout_ms) {
  if (!pending && !display_changed && !InterlockedCompareExchange(&quitting, 0, 0))
    MsgWaitForMultipleObjectsEx(0, NULL, timeout_ms, QS_ALLINPUT,
                                MWMO_INPUTAVAILABLE);
  MSG msg;
  while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
    if (msg.message == WM_QUIT)
      InterlockedExchange(&quitting, 1);
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

int wwm_bar_win32_poll_events(BarEvent *out, size_t cap) {
  size_t n = 0;
  if (n < cap && InterlockedCompareExchange(&quitting, 0, 0))
    out[n++] = (BarEvent){3, 0, 0};
  if (n < cap && display_changed) {
    out[n++] = (BarEvent){2, 0, 0};
    display_changed = FALSE;
  }
  size_t copied = min(pending, cap - n);
  if (copied) {
    memcpy(out + n, events, copied * sizeof(*out));
    pending -= copied;
    memmove(events, events + copied, pending * sizeof(*out));
  }
  return (int)(n + copied);
}
