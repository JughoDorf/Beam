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
  `moonlight-common-c` (ветка `beam`, свои коммиты — не потерять при обновлении;
  там же `LiBeamSetDecodeQueueDepth()` для режима VPN).
- Режим «Нестабильная сеть, VPN» (1.4.4): решение — `beamUseUnstableNetworkProfile`
  в `session.cpp` (до `/launch`, серверу уходит `beamnet=1`), пакеты 1200,
  звук `CAPABILITY_DIRECT_SUBMIT` + буфер в `sdlaud.cpp`
  (`beamSubmitWithJitterBuffer`), очередь декодера на 2 с.
- Умолчания настроек — `app/settings/streamingpreferences.cpp` (`reload()`).
- Сборка: `scripts\beam\build.bat` → `build\deploy-x64-release\Beam.exe`.
