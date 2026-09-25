# Beam client — заметки для Claude Code

Клиент Beam (ответвление Moonlight-qt). Общая «память» проекта — цели,
история решений, договорённости с владельцем, сборка и проверка — в
`../beam-server/CLAUDE.md`; прочитай её первой. Функции клиента — в `BEAM.md`.

Коротко о клиенте:

- Экраны сервера — карточки в `app/gui/AppView.qml` (схема мониторов,
  «Все экраны», «Виртуальный экран» с окном «Разрешение и частота»).
- Сеанс Beam: `app/streaming/session.cpp` (панель экранов `beambar.cpp`,
  прокрутка «Все экраны»; смена размера потока без переподключения —
  `beamResize`/`beamResizeFinished`/`beamAcceptFrame`, запасной путь —
  `beamRestream`, поток заново в том же окне), рендереры
  D3D11/DXVA2/SDL/Vulkan со слоями `OverlayBeamBar` / `OverlayBeamScroll`.
- «Только просмотр» закрыт дважды: макросы `LiSend…` в
  `app/streaming/input/input.h` и `LiBeamSetInputBlocked()` в подмодуле
  `moonlight-common-c` (ветка `beam`, свой коммит — не потерять при обновлении).
- Умолчания настроек — `app/settings/streamingpreferences.cpp` (`reload()`).
- Сборка: `scripts\beam\build.bat` → `build\deploy-x64-release\Beam.exe`.
