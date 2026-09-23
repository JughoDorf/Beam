# Beam client

Клиент Beam — ответвление [Moonlight-qt](https://github.com/moonlight-stream/moonlight-qt)
(ветка `beam`, оригинал — remote `upstream`). Лицензия та же: GPL-3.0.

Работает только с сервером Beam (`beam-server`). Отличия от Moonlight:

- **Вход по имени и паролю вместо PIN.** Нажмите на компьютер → введите имя
  и пароль. Пароль не покидает клиент: из него вычисляется ключ
  (PBKDF2), которым проходит сопряжение внутри TLS. Меню компьютера →
  «Выйти» забывает вход на клиенте и на сервере.
- **Экраны вместо игр.** После входа видны экраны, разрешённые
  пользователю. Меню экрана → «Только просмотр» подключает без передачи
  ввода.
- **Горячие клавиши в сеансе:**
  - `Ctrl+Alt+Shift+1…9` — переключиться на экран с этим номером;
  - `Ctrl+Alt+Shift+O` — включить или выключить управление (только просмотр);
  - остальные — как в Moonlight (`Ctrl+Alt+Shift+Q` — выход и т. д.).
- Поиск в сети — служба `_beam._tcp`, порт по умолчанию 49000. Серверы
  Sunshine/GameStream не показываются и не принимаются.
- Название и настройки — «Beam», отдельно от установленного Moonlight;
  проверка обновлений Moonlight выключена.

Командная строка:

```
Moonlight.exe pair <адрес> --user <имя> [--password <пароль>]   (или пароль в BEAM_PASSWORD)
Moonlight.exe stream <адрес> "<название экрана>" [--view-only]
```

## Сборка на Windows

Нужны Visual Studio 2022 Build Tools и Qt 6.11 для MSVC 2022
(`C:\Users\afanasev.ns\Qt\6.11.2\msvc2022_64`). aqtinstall 3.3.0 не
понимает новую раскладку хранилища Qt 6.11, поэтому Qt ставится скриптом
`scripts\beam\fetch-qt.py`: он скачивает официальные архивы и сверяет SHA-1.

```
python scripts\beam\fetch-qt.py --install C:\Users\afanasev.ns\Qt
powershell -ExecutionPolicy Bypass -File setup-deps.ps1
scripts\beam\build.bat
```

Результат: `build\deploy-x64-release\Moonlight.exe` со всеми библиотеками.
Файл `portable.dat` в этой папке включает переносной режим: настройки
хранятся рядом с программой (`Beam\Beam.ini`), а не в реестре.
