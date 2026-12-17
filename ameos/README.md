# Компоненты AmeOS

Этот каталог содержит собственный слой проекта поверх дерева FreeBSD.

| Путь | Назначение | Состояние |
| --- | --- | --- |
| `base-revision` | Исходный коммит FreeBSD | Зафиксирован |
| `profiles/` | Состав и параметры сборки | `base-amd64`, `compact-amd64`, `v0.2-b-amd64`, `desktop-amd64` |
| `scripts/` | Сборка образов, overlay, `ame-loader`, проверка пакетов и сессии | Полная сборка `compact-amd64` подтверждена |
| `docs/` | Архитектура, сборка, дорожная карта, валидация | Актуальная документация |
| `graphics/` | Программный графический API (`ame-gfx`) | Буфер XRGB8888, композиция слоёв, SSE2 на amd64 |
| `desktop/` | Компоненты и сессия AmeDE (`amede`) | Оконный прототип с панелью, доком, темами и сохранением темы |
| `loader/` | Интерактивное меню загрузки (`ame-loader`) | TUI-меню: выбор ядра, профили, ZFS BE, recovery и диагностика |
| `compatibility/` | Слой совместимости (`ame-compat`) | Минимальный ABI на C/C++/Rust и x86_64 ASM |
| `themes/` | Общая система оформления | Описаны требования |
| `overlay/` | Системные конфиги и сервисы AmeOS поверх базы | Применяется через `apply-overlay.sh`, упаковывается при сборке |
| `packages/` | Манифесты пакетов FreeBSD `pkg` | `desktop-amd64.pkglist` и скрипт `install-desktop-packages.sh` |
| `ports/` | Будущие собственные пакеты AmeOS | Рецептов пока нет |
| `tests/` | Автотесты скриптов сборки, overlay и сессии | Без компиляции FreeBSD |

Скрипт `build-release.sh` создаёт установочные носители средствами FreeBSD и
подготавливает архив рендеренного overlay (`*-overlay.tar`).
[Прототип AmeDE](desktop/README.md) и [загрузчик `ame-loader`](loader/README.md)
собираются из Rust-workspace `ameos/Cargo.toml`.

Полная сборка `compact-amd64` прошла на FreeBSD 15.0-RELEASE/amd64:
userland, GENERIC и четыре установочных носителя. SHA-256 и SHA-512 проверены.
Подробности: [протокол валидации](docs/validation-2026-11.md).

Shell-скрипты запускаются через `sh`; файлы этого каталога должны сохраняться
с переводами строк LF. Проверки без компиляции FreeBSD:

```sh
node ameos/tests/build-release.test.mjs
node ameos/tests/apply-overlay.test.mjs
node ameos/tests/amede-session.test.mjs
sh ameos/scripts/check-desktop-packages.sh
cargo test --manifest-path ameos/Cargo.toml -p ame-loader
```

Полный маршрут сборки образов описан в [инструкции сборки](docs/build.md).
