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
  там же `LiBeamSetDecodeQueueDepth()` для режима VPN, и с 1.6.3 — нумерованный
  запрос IDR с копией без гарантии доставки, копия RFI, ENet без throttle).
- Режим «Нестабильная сеть, VPN» (1.4.4): решение — `beamUseUnstableNetworkProfile`
  в `session.cpp` (до `/launch`, серверу уходит `beamnet=1`), пакеты 1200,
  очередь декодера на 2 с. Звук с 1.6.3 во всех режимах —
  `CAPABILITY_DIRECT_SUBMIT` + адаптивный буфер в `sdlaud.cpp`
  (`beamSubmitWithJitterBuffer`/`beamAdaptJitterTarget`: VPN от 40 мс, LAN от
  20 мс, растёт на 20 мс после опустошения, которое больший буфер бы закрыл,
  до 120 мс, через 30 с без опустошений — вниз на 10 мс); в LAN очередь
  декодера на 1 с.
- Общий буфер обмена (1.6.5): `Session::beamClipboardToHost/FromHost` в
  `session.cpp` — по `SDL_WINDOWEVENT_FOCUS_GAINED/LOST`, запросы
  `NvHTTP::beamSetClipboard` (POST — `openConnection` с телом) и
  `beamGetClipboard` в `BeamControlTask`, ответ — событие
  `SDL_CODE_BEAM_CLIPBOARD`. Настройка `beamclipboard` (по умолчанию вкл.),
  флажок в «Расширенных настройках». `BEAM_TEST_CLIPBOARD=1` — обмен и в
  «только просмотр» (для тестов по петле). Ошибки тихих запросов
  `BeamControlTask` теперь пишутся в журнал.
- Главный экран (1.6.6): `app/gui/PcView.qml` — карточка со снимком экрана
  сервера, «Подключиться» и кнопками экранов (`quickLaunch`), плашка
  «Продолжить» (`header` сетки). Данные — `PcMonitorThread` в
  `computermanager.cpp` (`probeLink`, `fetchSnapshot`), поля `NvComputer`
  `beamStreaming/beamPingMs/beamLink/beamSnapshot`, роли и
  `createBeamSession`/`beamRecent` в `computermodel.cpp`, последний экран —
  `backend/beamrecent.h`. Внутри `component BeamButton` (inline) id страницы
  не видны — у кнопки свой `BeamStyle`.
- Умолчания настроек — `app/settings/streamingpreferences.cpp` (`reload()`).
- Сборка: `scripts\beam\build.bat` → `build\deploy-x64-release\Beam.exe`.
