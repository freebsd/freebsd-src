# AmeDE Session Scripts

Скрипты для запуска и проверки пользовательской Wayland-сессии AmeDE.

## `amede-session`

Лаунчер сессии AmeDE для композитора **Wayfire** (идентичен файлу
[overlay/usr/local/bin/amede-session](../../overlay/usr/local/bin/amede-session);
отсутствие расхождений проверяется скриптом
[check-amede-session.sh](../../scripts/check-amede-session.sh)).

**Требования:**
- `wayfire` в `PATH` (официальный пакет FreeBSD `wayfire`, см.
  [desktop-amd64.pkglist](../../packages/desktop-amd64.pkglist));
- `amede` в `PATH` (запускается через секцию `[autostart]` конфигурации Wayfire);
- `foot` для терминала (либо свой путь в `AMEDE_TERMINAL`).

**Что делает:**
1. Создаёт `XDG_RUNTIME_DIR` с правами `0700`, если каталог ещё не существует,
   и инициализирует `XDG_CONFIG_HOME`, `XDG_CACHE_HOME`, `XDG_DATA_HOME`.
2. Не выставляет заранее `DISPLAY` и `WAYLAND_DISPLAY`: `wlroots` использует
   наличие `WAYLAND_DISPLAY` как признак вложенного Wayland-композитора вместо
   нативного DRM/KMS, поэтому Wayfire сам создаёт сокет и передаёт переменную
   дочерним процессам.
3. Сбрасывает `SSH_ASKPASS` и проверяет наличие `wayfire` в `PATH` (код `127`,
   если отсутствует).
4. Выбирает файл конфигурации Wayfire в порядке приоритета:
   - `$WAYFIRE_CONFIG_FILE` (явный override — если файл отсутствует, завершается
     с ошибкой без молчаливого отката на другой конфиг);
   - `$XDG_CONFIG_HOME/wayfire/wayfire.ini`;
   - `$XDG_CONFIG_HOME/wayfire/wayfire-amede.ini` (совместимость со старым именем);
   - `/etc/xdg/wayfire/wayfire-amede.ini` (системный дефолт из
     [overlay](../../overlay/etc/xdg/wayfire/wayfire-amede.ini)).
5. Запускает `exec wayfire -c "$config_file"`.

**Регистрация XDG-сессии:**

При применении `apply-overlay.sh` для профиля `desktop-amd64` устанавливается
файл [amede.desktop](../../overlay/usr/local/share/wayland-sessions/amede.desktop)
в `/usr/local/share/wayland-sessions/amede.desktop`, позволяющий выбрать сессию
AmeDE в display manager.

**Проверка без GPU:**

```sh
sh ameos/scripts/check-amede-session.sh
node ameos/tests/amede-session.test.mjs
```

## `validate-amede-vps.sh`

Скрипт проверки сборки `ame-gfx` и `amede` на сборочном FreeBSD-хосте
([scripts/validate-amede-vps.sh](../../scripts/validate-amede-vps.sh)).

**Переменные окружения:**
- `AMEOS_WORK_DIR` — рабочая директория (по умолчанию `/home/ameosbuild/ameos-work`);
- `AMEOS_OUTPUT_DIR` — выходная директория для артефактов.

**Запуск из каталога `ameos/`:**

```sh
sh scripts/validate-amede-vps.sh
```

Проверяет `cargo fmt --all -- --check`, тесты `ame-gfx`, сборку `amede`,
экспорт PNG-preview (`$OUTPUT_DIR/sakura.png`) и headless-запуск под `weston`
(если установлен).
