# Beam client

Клиент Beam — ответвление [Moonlight-qt](https://github.com/moonlight-stream/moonlight-qt)
(ветка `beam`, оригинал — remote `upstream`). Лицензия та же: GPL-3.0.

Цели сверх Moonlight: вход на сервер Beam по имени и паролю вместо PIN,
выбор и переключение экранов сервера, режим «только просмотр».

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
хранятся рядом с программой, а не в реестре.
