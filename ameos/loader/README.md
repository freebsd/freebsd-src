# ame-loader

Терминальный загрузчик AmeOS в стиле archinstall с визуальным оформлением и поддержкой ZFS Boot Environments.

## Запуск и параметры

```sh
ame-loader [--timeout <SECS>] [--rc-mode]
ame-loader --help | --version
```

| Параметр | Назначение |
|---|---|
| `--timeout <SECS>` | Через `SECS` секунд без нажатия клавиш продолжить загрузку с текущим ядром (макс. `86400`). Первая нажатая клавиша только отменяет обратный отсчёт. `0` — отсчёт отключён. |
| `--rc-mode` | Режим службы rc.d: если терминала нет или меню не удалось запустить, загрузчик завершается с кодом `0` и не блокирует загрузку системы. |
| `-h`, `--help` | Краткая справка. |
| `-V`, `--version` | Версия. |

Без `--rc-mode` отсутствие интерактивного терминала — ошибка (код `1`), неизвестный параметр — код `2`.

## Управление

- `↑` / `↓` или `k` / `j` — перемещение по пунктам (с переходом по кругу);
- `Home` / `End` — первый / последний пункт;
- `Enter` — выбор пункта;
- `Esc`, `Backspace` или `q` — возврат назад; из главного меню — выход из загрузчика;
- `Ctrl+C` — выход из загрузчика.

Выход из загрузчика (в том числе по `Esc` в главном меню) завершается с кодом `0`: в режиме rc.d загрузка системы продолжается.

## Главное меню

1. **Boot AmeOS** — загрузка с выбранным ядром (см. «Продолжить загрузку и перезагрузка»);
2. **Select kernel** — выбор ядра;
3. **Boot profiles** — Default / Single user mode / Safe mode;
4. **Boot environments (ZFS)** — выбор ZFS Boot Environment;
5. **Boot recovery environment** — монтирование ФС, сеть, shell;
6. **Hardware diagnostics** — память, диски, процессор;
7. **Snapshot info** — информация о сборке;
8. **Reboot** — перезагрузка;
9. **Power off** — выключение.

Под заголовком всегда показано выбранное ядро: `Selected kernel: <имя> (<путь>)`
(по умолчанию выбирается текущее запущенное ядро из `kern.bootfile`, чтобы
автозагрузка по `--timeout` никогда не уводила систему из recovery/vanilla ядра).
На компактных консолях (80×24 / 80×25) ASCII-логотип автоматически скрывается,
длинные строки обрезаются с `…` по ширине терминала, а списки с большим числом
пунктов прокручиваются вокруг выбранного элемента.

Действия «Snapshot info», «Recovery», «Hardware diagnostics» и активация Boot Environment выполняются вне полноэкранного режима, ждут `Enter` и **возвращают в меню** со строкой статуса (успех — зелёная, ошибка — красная). Загрузчик не завершается после них.

## Подтверждения

Перед необратимыми или прерывающими работу действиями показывается экран подтверждения. Первый пункт — `No, cancel` (выбран по умолчанию), второй — `Yes, proceed`:

- Power off и Reboot;
- Single user mode и Safe mode;
- Boot AmeOS, если выбрано ядро, отличное от запущенного (требуется перезагрузка);
- активация ZFS Boot Environment.

## Продолжить загрузку и перезагрузка

Загрузчик запускается из rc.d, когда ядро уже работает, поэтому перезагрузка нужна не всегда:

- **Boot AmeOS / Default** при выбранном **текущем** ядре (`sysctl kern.bootfile`) — просто продолжает загрузку, `reboot` не вызывается (иначе загрузчик запускался бы снова и снова);
- другое ядро или профиль Single user / Safe mode — вызывается `/sbin/reboot` (по [reboot(8)](../../sbin/reboot/reboot.8)):

| Действие | Команда |
|---|---|
| другое ядро | `reboot -k <kname>` |
| Single user mode | `reboot -k <kname> -o -s` |
| Safe mode | `reboot -k <kname> -e kern.smp.disabled=1 -e hw.ata.ata_dma=0 -o -v` |

`<kname>` — имя каталога в `/boot` (`/boot/<kname>/kernel`), например `kernel`, `kernel.freebsd`, `kernel.GENERIC`. Другие пути отклоняются.

## Выбор ядра

Показываются четыре стандартных ядра и дополнительные каталоги `/boot/kernel.*/kernel`, найденные на FreeBSD:

1. **AmeOS** (`/boot/kernel/kernel`);
2. **FreeBSD (vanilla)** (`/boot/kernel.freebsd/kernel`);
3. **FreeBSD (old)** (`/boot/kernel.old/kernel`);
4. **GENERIC (safe)** (`/boot/kernel.GENERIC/kernel`).

Пометки: `(current)` — запущено сейчас, `(selected)` — выбрано в загрузчике, `(unavailable)` — файла нет. После выбора в статусе показывается версия ядра (`what -q <kernel>`). Выбор действует до выхода из загрузчика.

## Boot Environments (ZFS)

Список строится из `/sbin/bectl list -H`: `имя [now, next boot, точка монтирования] — дата создания` (поддерживаются флаги `N`, `R` и `T` — `boot once`). Выбор BE запрашивает подтверждение и выполняет `/sbin/bectl activate -- <имя>`; имя проверяется (только допустимые однокомпонентные имена ZFS: без `/`, `@`, `#`, `.` / `..`, ведущего `-` и пробелов). Новый BE используется при следующей загрузке; список обновляется на месте.

## Recovery и диагностика

- **Mount filesystems** — `mount -u -w /` и `mount -a`;
- **Network configuration** — `ifconfig -l`, затем для каждого подходящего интерфейса `ifconfig <интерфейс> up` и `dhclient -b <интерфейс>` (служебные `lo`, `pflog`, `pfsync`, `enc`, `tun`, `tap`, `gif`, `gre`, `bridge`, `epair`, `wg` пропускаются); при отсутствии интерфейсов или отказе всех запусков `dhclient` возвращается ошибка;
- **Shell** — `/bin/sh`, по `exit` возврат в меню;
- **Memory / Disk / CPU** — `sysctl hw.physmem hw.usermem hw.realmem`, `geom disk list`, `sysctl hw.model hw.ncpu hw.machine hw.machine_arch`;
- **Power off** — `/sbin/halt -p` (в `--rc-mode` после запуска `reboot` / `halt -p` загрузчик ожидает остановки `/etc/rc` от `init`, чтобы не запускались следующие сервисы).

## Архитектура

- **main.rs** — разбор параметров, терминал (raw mode, panic hook), цикл событий с обратным отсчётом, типизированный стек экранов (`ScreenKind`) и подтверждения (`PendingAction`);
- **screen.rs** — трейт `Screen` и перечисление `Action`;
- **menu.rs** — меню: навигация, подзаголовок, статус, отсчёт, рамка по числу символов (не байтов);
- **backend.rs** — трейт `BootBackend`, `FreeBSDBackend` и `StubBackend` для других ОС, чистые функции `build_reboot_args`, `plan_boot`, `select_dhcp_interfaces`;
- **kernel.rs** — список ядер и `kernel_path_to_boot_name`;
- **zfs.rs** — `bectl`, `validate_be_name`, `format_be_menu_item`;
- **snapshot.rs** — информация о сборке;
- **theme.rs** — цветовая схема и ASCII-логотип.

Цвета: **Cyan** — рамки и подзаголовок, **White** — текст, **Yellow** — выбранный пункт, **Green** — статус, **Red** — ошибки, **Dark Grey** — подсказки.

На не-FreeBSD системах команды не выполняются: используется `StubBackend`, который печатает, что было бы сделано.

## Сборка и установка

Из корня клона на FreeBSD:

```sh
sh ameos/scripts/build-loader.sh --plan                 # показать шаги, ничего не менять
sh ameos/scripts/build-loader.sh --destdir /path/to/root # cargo build --release --locked и установка
```

Бинарный файл не хранится в репозитории: скрипт собирает `ame-loader` и атомарно устанавливает его в `<destdir>/usr/local/sbin/ame-loader` (`0755`). Служба rc.d (`overlay/etc/rc.d/ame-loader`) включается в `/etc/rc.conf`:

```sh
ame_loader_enable="YES"
ame_loader_timeout="5"   # секунд до автозагрузки; 0 — ждать выбора
```

Если терминал не подключён (например, serial-консоль без `/dev/console`), служба тихо пропускается.

## Проверка

Из каталога `ameos/`:

```sh
cargo test -p ame-loader
cargo clippy -p ame-loader --all-targets -- -D warnings
cargo run -p ame-loader -- --help
```

Реальная интеграция с FreeBSD loader (выбор ядра до загрузки ядра) остаётся отдельным этапом.

## Snapshot Info

Отображает информацию о текущей сборке системы:

**Build number** — номер сборки ядра (через `uname -K` на FreeBSD):
- На FreeBSD: реальное значение из системы
- На других ОС: stub `16.0-CURRENT-20261113`

**Release date** — дата сборки активного ядра (через `date -r <kern.bootfile>`, с откатом на `/boot/kernel/kernel`):
- На FreeBSD: время модификации файла ядра
- На других ОС: stub `2026-11-13 15:42:08`

**Moscow time** — текущее время в Москве (через `TZ=Europe/Moscow date`):
- На FreeBSD: реальное время с учётом часового пояса MSK (UTC+3)
- На других ОС: вычисленное время на основе system clock + UTC+3

Пример вывода:

```
AmeOS Snapshot Information
===========================

Build number:    16.0-CURRENT-20261113
Release date:    2026-11-13 15:42:08
Moscow time:     2026-11-13 21:34:56 MSK
```
