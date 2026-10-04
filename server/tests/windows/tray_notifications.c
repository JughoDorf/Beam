/** Windows notification lifecycle regression. No tray icon/window is registered. */
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static NOTIFYICONDATAW delivered;
static int deliveries;
static QUERY_USER_NOTIFICATION_STATE user_state = QUNS_ACCEPTS_NOTIFICATIONS;
static HRESULT state_result = S_OK;

static BOOL WINAPI capture_notification(DWORD message, PNOTIFYICONDATAW data) {
  if (message == NIM_MODIFY) {
    delivered = *data;
    deliveries++;
  }
  return TRUE;
}

static HRESULT WINAPI capture_notification_state(QUERY_USER_NOTIFICATION_STATE *state) {
  *state = user_state;
  return state_result;
}

#define Shell_NotifyIconW capture_notification
#define SHQueryUserNotificationState capture_notification_state
#ifndef BEAM_TRAY_SOURCE
#define BEAM_TRAY_SOURCE "../../third-party/tray/src/tray_windows.c"
#endif
#include BEAM_TRAY_SOURCE

static void require(int ok, const char *message) {
  if (!ok) {
    fprintf(stderr, "FAIL: %s\n", message);
    exit(1);
  }
}

static int clicks;
static void clicked(void) { clicks++; }

int main(void) {
  // Real Windows menu APIs, but intercept Shell_NotifyIcon so the test is invisible.
  struct icon_info icon = {.path = "fixture.ico"};
  icon_infos = &icon;
  icon_info_count = 1;
  nid.cbSize = sizeof(nid);
  nid.uFlags = NIF_ICON | NIF_MESSAGE;
  struct tray_menu menu[] = {{.text = "Подключены: 1", .disabled = 1}, {0}};
  struct tray fixture = {
    .icon = "fixture.ico", .tooltip = "Beam — Кирилл (Pixel)", .menu = menu,
    .notification_title = "Подключение к Beam",
    .notification_text = "Кирилл (Pixel) подключился к сеансу.",
    .notification_cb = clicked,
  };
  tray_update(&fixture);
  require(deliveries == 1 && (delivered.uFlags & NIF_INFO), "connection is submitted to Windows");
  require(wcscmp(delivered.szInfo, L"Кирилл (Pixel) подключился к сеансу.") == 0,
          "notification identifies the account/device in Unicode");

  fixture.notification_title = NULL;
  fixture.notification_text = NULL;
  fixture.notification_cb = NULL;
  for (int i = 0; i < 3; i++) {
    tray_update(&fixture);
    require(!(delivered.uFlags & NIF_INFO), "status updates must not cancel an active notification");
    require(delivered.uFlags & NIF_TIP, "tooltip still updates independently");
  }
  _tray_wnd_proc(NULL, WM_TRAY_CALLBACK_MESSAGE, 0, NIN_BALLOONUSERCLICK);
  require(clicks == 1, "notification click survives status updates");

  // Windows owns full-screen/quiet-time handling; never silently discard in Beam.
  fixture.notification_title = "Подключение к Beam";
  fixture.notification_text = "Второе подключение";
  user_state = QUNS_RUNNING_D3D_FULL_SCREEN;
  tray_update(&fixture);
  require(delivered.uFlags & NIF_INFO, "full-screen notification is handed to the Windows queue");
  require(delivered.dwInfoFlags & NIIF_RESPECT_QUIET_TIME, "Windows notification preferences are respected");
  _tray_wnd_proc(NULL, WM_TRAY_CALLBACK_MESSAGE, 0, NIN_BALLOONUSERCLICK);
  require(clicks == 1, "a new notification with no action must not reuse the previous callback");
  state_result = E_FAIL;
  tray_update(&fixture);
  require(delivered.uFlags & NIF_INFO, "failed notification state query cannot silently drop the event");

  fixture.notification_cb = clicked;
  tray_update(&fixture);
  _tray_wnd_proc(NULL, WM_TRAY_CALLBACK_MESSAGE, 0, NIN_BALLOONTIMEOUT);
  require(notification_cb == NULL, "expired notification releases its callback");
  tray_update(&fixture);
  _tray_wnd_proc(NULL, WM_TRAY_CALLBACK_MESSAGE, 0, NIN_BALLOONHIDE);
  require(notification_cb == NULL, "hidden notification releases its callback");

  DestroyMenu(hmenu);
  hmenu = NULL;
  puts("TRAY NOTIFICATIONS PASS: no cancellation on status refresh, Unicode identity, click lifecycle, OS queue/quiet-time handling");
  return 0;
}
