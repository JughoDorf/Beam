/**
 * @file src/tray_windows.c
 * @brief System tray implementation for Windows.
 */
// standard includes
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <stdio.h>
// clang-format off
// build fails if shellapi.h is included before windows.h
#include <shellapi.h>
// clang-format on

// local includes
#include "tray.h"

#define WM_TRAY_CALLBACK_MESSAGE (WM_USER + 1)  ///< Tray callback message.
#define WC_TRAY_CLASS_NAME L"TRAY"  ///< Tray window class name.
#define ID_TRAY_FIRST 1000  ///< First tray identifier.

/**
 * @brief Icon information.
 */
struct icon_info {
  const char *path;  ///< Path to the icon
  HICON icon;  ///< Regular icon
  HICON large_icon;  ///< Large icon
  HICON notification_icon;  ///< Notification icon
};

/**
 * @brief Icon type.
 */
enum IconType {
  REGULAR = 1,  ///< Regular icon
  LARGE,  ///< Large icon
  NOTIFICATION  ///< Notification icon
};

static WNDCLASSEXW wc;
static NOTIFYICONDATAW nid;
static HWND hwnd;
static HMENU hmenu = NULL;
static void (*notification_cb)() = 0;
static UINT wm_taskbarcreated;

static struct icon_info *icon_infos;
static int icon_info_count;

static LRESULT CALLBACK _tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  switch (msg) {
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    case WM_TRAY_CALLBACK_MESSAGE:
      if (lparam == WM_LBUTTONUP || lparam == WM_RBUTTONUP) {
        POINT p;
        GetCursorPos(&p);
        SetForegroundWindow(hwnd);
        WORD cmd = TrackPopupMenu(hmenu, TPM_LEFTALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, hwnd, NULL);
        SendMessageW(hwnd, WM_COMMAND, cmd, 0);
        return 0;
      } else if (lparam == NIN_BALLOONUSERCLICK) {
        void (*clicked)() = notification_cb;
        notification_cb = NULL;
        if (clicked != NULL) clicked();
      } else if (lparam == NIN_BALLOONHIDE || lparam == NIN_BALLOONTIMEOUT) {
        notification_cb = NULL;
      }
      break;
    case WM_COMMAND:
      if (wparam >= ID_TRAY_FIRST) {
        MENUITEMINFOW item = {
          .cbSize = sizeof(MENUITEMINFOW),
          .fMask = MIIM_ID | MIIM_DATA,
        };
        if (GetMenuItemInfoW(hmenu, wparam, FALSE, &item)) {
          struct tray_menu *menu = (struct tray_menu *) item.dwItemData;
          if (menu != NULL && menu->cb != NULL) {
            menu->cb(menu);
          }
        }
        return 0;
      }
      break;
  }

  if (msg == wm_taskbarcreated) {
    Shell_NotifyIconW(NIM_ADD, &nid);
    return 0;
  }

  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

/** Convert the public UTF-8 text/path contract to Windows UTF-16. */
static WCHAR *_tray_utf8_to_wide(const char *text) {
  if (text == NULL) text = "";
  const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
  if (length <= 0) return NULL;
  WCHAR *wide = malloc((size_t) length * sizeof(WCHAR));
  if (wide == NULL) return NULL;
  if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, length) == 0) {
    free(wide);
    return NULL;
  }
  return wide;
}

/** Copy to a bounded shell buffer; never split a UTF-16 surrogate pair. */
static void _tray_copy_utf8(WCHAR *dest, size_t capacity, const char *text) {
  if (capacity == 0) return;
  dest[0] = L'\0';
  WCHAR *wide = _tray_utf8_to_wide(text);
  if (wide == NULL) return;
  size_t length = wcslen(wide);
  if (length >= capacity) length = capacity - 1;
  if (length > 0 && wide[length - 1] >= 0xD800 && wide[length - 1] <= 0xDBFF) length--;
  wmemcpy(dest, wide, length);
  dest[length] = L'\0';
  free(wide);
}

static HMENU _tray_menu(struct tray_menu *m, UINT *id) {
  HMENU hmenu = CreatePopupMenu();
  for (; m != NULL && m->text != NULL; m++, (*id)++) {
    if (strcmp(m->text, "-") == 0) {
      InsertMenuW(hmenu, *id, MF_SEPARATOR, TRUE, L"");
    } else {
      MENUITEMINFOW item;
      memset(&item, 0, sizeof(item));
      item.cbSize = sizeof(MENUITEMINFOW);
      item.fMask = MIIM_ID | MIIM_TYPE | MIIM_STATE | MIIM_DATA;
      item.fType = 0;
      item.fState = 0;
      if (m->submenu != NULL) {
        item.fMask = item.fMask | MIIM_SUBMENU;
        item.hSubMenu = _tray_menu(m->submenu, id);
      }
      if (m->disabled) {
        item.fState |= MFS_DISABLED;
      }
      if (m->checked) {
        item.fState |= MFS_CHECKED;
      }
      item.wID = *id;
      WCHAR *label = _tray_utf8_to_wide(m->text);
      item.dwTypeData = label != NULL ? label : L"";
      item.dwItemData = (ULONG_PTR) m;

      InsertMenuItemW(hmenu, *id, TRUE, &item);
      free(label); // Windows copies the menu text during insertion.
    }
  }
  return hmenu;
}

/**
 * @brief Create icon information.
 * @param path Path to the icon.
 * @return Icon information.
 */
struct icon_info _create_icon_info(const char *path) {
  struct icon_info info = {0};
  info.path = strdup(path);
  WCHAR *wide_path = _tray_utf8_to_wide(path);
  if (wide_path == NULL) return info;

  // These must be separate invocations otherwise Windows may opt to only return large or small icons.
  // MSDN does not explicitly state this anywhere, but it has been observed on some machines.
  ExtractIconExW(wide_path, 0, &info.large_icon, NULL, 1);
  ExtractIconExW(wide_path, 0, NULL, &info.icon, 1);

  info.notification_icon = LoadImageW(NULL, wide_path, IMAGE_ICON, GetSystemMetrics(SM_CXICON) * 2, GetSystemMetrics(SM_CYICON) * 2, LR_LOADFROMFILE);
  free(wide_path);
  return info;
}

/**
 * @brief Initialize icon cache.
 * @param paths Paths to the icons.
 * @param count Number of paths.
 */
void _init_icon_cache(const char **paths, int count) {
  icon_info_count = count;
  icon_infos = malloc(sizeof(struct icon_info) * icon_info_count);

  for (int i = 0; i < count; ++i) {
    icon_infos[i] = _create_icon_info(paths[i]);
  }
}

/**
 * @brief Destroy icon cache.
 */
void _destroy_icon_cache() {
  for (int i = 0; i < icon_info_count; ++i) {
    DestroyIcon(icon_infos[i].icon);
    DestroyIcon(icon_infos[i].large_icon);
    DestroyIcon(icon_infos[i].notification_icon);
    free((void *) icon_infos[i].path);
  }

  free(icon_infos);
  icon_infos = NULL;
  icon_info_count = 0;
}

/**
 * @brief Fetch cached icon.
 * @param icon_record Icon record.
 * @param icon_type Icon type.
 * @return Icon.
 */
HICON _fetch_cached_icon(struct icon_info *icon_record, enum IconType icon_type) {
  switch (icon_type) {
    case REGULAR:
      return icon_record->icon;
    case LARGE:
      return icon_record->large_icon;
    case NOTIFICATION:
      return icon_record->notification_icon;
  }
  return NULL;
}

/**
 * @brief Fetch icon.
 * @param path Path to the icon.
 * @param icon_type Icon type.
 * @return Icon.
 */
HICON _fetch_icon(const char *path, enum IconType icon_type) {
  // Find a cached icon by path
  for (int i = 0; i < icon_info_count; ++i) {
    if (strcmp(icon_infos[i].path, path) == 0) {
      return _fetch_cached_icon(&icon_infos[i], icon_type);
    }
  }

  // Expand cache, fetch, and retry
  icon_info_count += 1;
  icon_infos = realloc(icon_infos, sizeof(struct icon_info) * icon_info_count);
  icon_infos[icon_info_count - 1] = _create_icon_info(path);

  return _fetch_cached_icon(&icon_infos[icon_info_count - 1], icon_type);
}

int tray_init(struct tray *tray) {
  wm_taskbarcreated = RegisterWindowMessageW(L"TaskbarCreated");

  _init_icon_cache(tray->allIconPaths, tray->iconPathCount);

  memset(&wc, 0, sizeof(wc));
  wc.cbSize = sizeof(WNDCLASSEXW);
  wc.lpfnWndProc = _tray_wnd_proc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = WC_TRAY_CLASS_NAME;
  if (!RegisterClassExW(&wc)) {
    return -1;
  }

  hwnd = CreateWindowExW(0, WC_TRAY_CLASS_NAME, NULL, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  if (hwnd == NULL) {
    return -1;
  }
  UpdateWindow(hwnd);

  memset(&nid, 0, sizeof(nid));
  nid.cbSize = sizeof(NOTIFYICONDATAW);
  nid.hWnd = hwnd;
  nid.uID = 0;
  nid.uFlags = NIF_ICON | NIF_MESSAGE;
  nid.uCallbackMessage = WM_TRAY_CALLBACK_MESSAGE;
  Shell_NotifyIconW(NIM_ADD, &nid);

  tray_update(tray);
  return 0;
}

int tray_loop(int blocking) {
  MSG msg = {0};
  if (blocking) {
    if (GetMessageW(&msg, hwnd, 0, 0) <= 0) return -1;
  } else {
    if (!PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) return 0;
  }
  if (msg.message == WM_QUIT) {
    return -1;
  }
  TranslateMessage(&msg);
  DispatchMessageW(&msg);
  return 0;
}

void tray_update(struct tray *tray) {
  UINT id = ID_TRAY_FIRST;
  HMENU prevmenu = hmenu;
  hmenu = _tray_menu(tray->menu, &id);
  SendMessageW(hwnd, WM_INITMENUPOPUP, (WPARAM) hmenu, 0);

  HICON icon = _fetch_icon(tray->icon, REGULAR);
  HICON largeIcon = tray->notification_icon != 0 ? _fetch_icon(tray->notification_icon, NOTIFICATION) : _fetch_icon(tray->icon, LARGE);

  if (icon != NULL) {
    nid.hIcon = icon;
  }

  if (largeIcon != 0) {
    nid.hBalloonIcon = largeIcon;
    nid.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON;
  }
  if (tray->tooltip != 0 && strlen(tray->tooltip) > 0) {
    _tray_copy_utf8(nid.szTip, sizeof(nid.szTip) / sizeof(nid.szTip[0]), tray->tooltip);
    nid.uFlags |= NIF_TIP;
  }
  // NIF_INFO with empty szInfo tells Windows to REMOVE the active balloon.
  // Ordinary status/menu refreshes must never carry this notification command.
  nid.uFlags &= ~NIF_INFO;
  nid.szInfoTitle[0] = L'\0';
  nid.szInfo[0] = L'\0';
  if (tray->notification_title != NULL && tray->notification_title[0] != '\0' &&
      tray->notification_text != NULL && tray->notification_text[0] != '\0') {
    _tray_copy_utf8(nid.szInfoTitle, sizeof(nid.szInfoTitle) / sizeof(nid.szInfoTitle[0]), tray->notification_title);
    _tray_copy_utf8(nid.szInfo, sizeof(nid.szInfo) / sizeof(nid.szInfo[0]), tray->notification_text);
    nid.uFlags |= NIF_INFO;
    // Shell_NotifyIcon already applies the logged-in user's notification policy.
    // Do not discard events based on SHQueryUserNotificationState in the server
    // process (which can run as SYSTEM). Let the shell queue/suppress them.
    nid.dwInfoFlags |= NIIF_RESPECT_QUIET_TIME;
    notification_cb = tray->notification_cb;
  }

  if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
    fprintf(stderr, "Beam: Shell_NotifyIconW(NIM_MODIFY) failed: %lu\n", GetLastError());
  }
  // Re-registering the icon after an Explorer restart must not replay old events.
  nid.uFlags &= ~NIF_INFO;

  if (prevmenu != NULL) {
    DestroyMenu(prevmenu);
  }
}

void tray_exit(void) {
  Shell_NotifyIconW(NIM_DELETE, &nid);
  _destroy_icon_cache();
  if (hmenu != 0) {
    DestroyMenu(hmenu);
  }
  PostQuitMessage(0);
  UnregisterClassW(WC_TRAY_CLASS_NAME, GetModuleHandleW(NULL));
}
