/** End-to-end Windows menu Unicode checks. No window/tray is registered. */
#include <stdio.h>
#include <wchar.h>
#include <stdlib.h>
#ifndef BEAM_TRAY_SOURCE
#define BEAM_TRAY_SOURCE "../../third-party/tray/src/tray_windows.c"
#endif
#include BEAM_TRAY_SOURCE

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "FAIL: %s\n", message); exit(1); }
}

int main(void) {
  const char *labels[] = {"Открыть Beam (Компьютер 東京:49001)", "Завершить сеанс",
    "Сбросить настройки экранов", "Перезапустить", "Выход"};
  const WCHAR *expected[] = {L"Открыть Beam (Компьютер 東京:49001)", L"Завершить сеанс",
    L"Сбросить настройки экранов", L"Перезапустить", L"Выход"};
  struct tray_menu items[6] = {0};
  for (int i=0;i<5;i++) items[i].text=labels[i];
  items[2].disabled=1;items[3].checked=1;
  UINT id=ID_TRAY_FIRST;
  HMENU menu=_tray_menu(items,&id);
  require(menu!=NULL && GetMenuItemCount(menu)==5,"real Windows menu contains all entries");
  for (int i=0;i<5;i++) {
    WCHAR label[256]={0};
    require(GetMenuStringW(menu,i,label,256,MF_BYPOSITION)>0,"Windows exposes Unicode menu label");
    require(wcscmp(label,expected[i])==0,"menu UTF-8 reaches Windows as correct Unicode");
    MENUITEMINFOW item={0};item.cbSize=sizeof(item);item.fMask=MIIM_ID|MIIM_DATA|MIIM_STATE;
    require(GetMenuItemInfoW(menu,i,TRUE,&item),"Unicode menu item is readable");
    require(item.wID==ID_TRAY_FIRST+i && item.dwItemData==(ULONG_PTR)&items[i],"callback and IDs are preserved");
    if(i==2) require(item.fState&MFS_DISABLED,"disabled state preserved");
    if(i==3) require(item.fState&MFS_CHECKED,"checked state preserved");
  }
  DestroyMenu(menu);
#ifndef BEAM_TRAY_BASELINE
  WCHAR tip[128],title[64],body[256];
  _tray_copy_utf8(tip,128,"Beam · Компьютер 東京");
  _tray_copy_utf8(title,64,"Подключился пользователь");
  _tray_copy_utf8(body,256,"Пользователь Кирилл подключён к Экрану 1.");
  require(wcscmp(tip,L"Beam · Компьютер 東京")==0,"tooltip remains Unicode");
  require(wcscmp(title,L"Подключился пользователь")==0,"notification title remains Unicode");
  require(wcscmp(body,L"Пользователь Кирилл подключён к Экрану 1.")==0,"notification body remains Unicode");
  WCHAR shortbuf[4];
  _tray_copy_utf8(shortbuf,3,"a😀b");
  require(wcscmp(shortbuf,L"a")==0,"truncation does not leave half a surrogate pair");
  _tray_copy_utf8(shortbuf,4,"a😀b");
  require(wcscmp(shortbuf,L"a😀")==0,"complete emoji survives bounded copy");
  _tray_copy_utf8(shortbuf,1,"Выход");require(shortbuf[0]==0,"one-unit buffer remains terminated");
  _tray_copy_utf8(shortbuf,4,NULL);require(shortbuf[0]==0,"null text clears buffer");
  WCHAR *path=_tray_utf8_to_wide("C:/Тест/Beam/beam.ico");
  require(path!=NULL && wcscmp(path,L"C:/Тест/Beam/beam.ico")==0,"Unicode icon path conversion");
  free(path);
  puts("TRAY UNICODE PASS: real menu labels, callback IDs/states, tooltip, notification buffers, null/limits/surrogates, icon paths");
#else
  puts("BASELINE unexpectedly passed Unicode menu checks");
#endif
  return 0;
}
