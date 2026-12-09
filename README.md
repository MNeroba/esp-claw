<div align="center">

# ESP-Claw

**Персональный AI-агент на ESP32-S3: LLM, Telegram, Lua и встроенный Web UI**

[![Platform](https://img.shields.io/badge/platform-ESP32--S3%20N16R8-E7352C?style=for-the-badge&logo=espressif&logoColor=white)](application/edge_agent/README.md)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-5.5.3-0466C8?style=for-the-badge&logo=espressif&logoColor=white)](application/edge_agent/README.md)
[![License](https://img.shields.io/badge/license-Apache%202.0-2EA043?style=for-the-badge)](LICENSE)
[![Firmware](https://img.shields.io/badge/firmware-3.07%20MB-6E7781?style=for-the-badge)](application/edge_agent/README.md)
[![Web UI](https://img.shields.io/badge/Web%20UI-SolidJS%20%C2%B7%20RU%20%7C%20EN-8957E5?style=for-the-badge)](application/edge_agent/components/http_server/frontend_source)

</div>

> Сборка на основе [Espressif ESP-Claw](https://github.com/espressif/esp-claw) для
> ESP32-S3 N16R8 и русскоязычного использования. Разработка, конфигурация и сборки
> этого форка ведутся отдельно от оригинального проекта.

## Кратко о сборке

| | |
| --- | --- |
| **Плата** | ESP32-S3 N16R8 — 16 МБ Flash, 8 МБ Octal PSRAM @ 80 МГц, Wi-Fi 2,4 ГГц |
| **Прошивка** | 3,26 МБ; OTA-раздел 5 МБ (38 % свободно), system 2,6 МБ (85 % занято), storage 3 МБ |
| **Память** | Internal heap 317 КБ (свободно 170 КБ), PSRAM heap 5,2 МБ (свободно 4,54 МБ) — остальное занимает XIP-код и rodata |
| **LLM** | OpenCode Go, OpenRouter, OpenAI Compatible; стриминг не используется, каждый запрос — полный JSON |
| **Диагностика** | Status API v2, проверки connection/tools/vision, опциональное профилирование, экспорт обезличенного JSON |
| **Интерфейс** | Web UI на SolidJS, RU/EN, тёмная тема ESP-Claw, адаптивная сетка 1/2/3 колонки; Telegram — 46 команд с RU/EN-меню |
| **Проверено** | ESP-IDF 5.5.3, плата ESP32-S3 N16R8 (`boards/community/esp32_s3_n16r8`), 36 проверок на устройстве |

## Скриншоты

| Состояние системы | Настройки LLM |
| --- | --- |
| <img src="docs/development/screenshots/preview-status-ru.png" width="520" alt="System Status"> | <img src="docs/development/screenshots/preview-llm-panel-ru.png" width="520" alt="LLM diagnostics"> |

Полный набор снимков (390/768/1024/1280/1440/1920 px, RU/EN, включая граничные
данные) лежит в [`docs/development/screenshots`](docs/development/screenshots).

## Состояние и стабилизация (декабрь 2026)

Проведена стабилизация диагностики и LLM-runtime после `8d1fc7a1`:

- исправлена утечка `claw_llm_response_t` и жизненный цикл диагностических задач;
- добавлена поддержка inline-изображений в media pipeline (Vision-проверка
  реально читает картинку и сверяет цвета);
- LLM-статусы разделены на `success` / `incomplete` / `cancelled` / `timeout` /
  `error` / `running` / `never`, неполные ответы больше не считаются успехом и не
  выполняют tool calls;
- статистика запросов разделена на production и diagnostics, добавлены
  кэшированные токены и стоимость;
- System Status API переведён на схему v2 (физический объём памяти, состояние
  OTA/system/FATFS, провайдер, сервисы, метаданные снимка);
- Web UI 2.2: Network отделён от System, настройки изображений находятся в AI Models, а срок хранения сессий — в Memory. В Developer собраны группы возможностей и модули Lua. [Руководство по Web UI](docs/src/content/docs/en/tutorial/web-config.mdx).
- Web Chat с
  сессиями, live-progress и остановкой конкретного запроса, честные статусы и
  KPI автоматизаций, реальная ёмкость планировщика, каталог навыков и
  адаптивные рабочие области;
- добавлены регрессии на хосте (ASan/UBSan) и проверки на плате.

Детали и результаты замеров:
[`docs/development/web-ui-2-progress.md`](docs/development/web-ui-2-progress.md),
[`docs/development/web-ui-2.1-polish.md`](docs/development/web-ui-2.1-polish.md),
[`docs/development/memory-optimization-runtime-stability.md`](docs/development/memory-optimization-runtime-stability.md),
[`docs/development/fatfs-corruption-audit.md`](docs/development/fatfs-corruption-audit.md),
[`docs/development/diagnostics-stabilization-progress.md`](docs/development/diagnostics-stabilization-progress.md),
контракт API — [`docs/development/status-api-schema.md`](docs/development/status-api-schema.md),
аудит перед возможной миграцией на Rust —
[`docs/architecture/rust-migration-assessment.md`](docs/architecture/rust-migration-assessment.md).

## Зачем создан форк

Исходный проект поддерживает широкий набор плат, LLM-провайдеров и мессенджеров.
Для этой сборки оставлены только нужная конфигурация платы, три LLM-подключения
и Telegram с проверкой User ID администратора. Остальные изменения уменьшают
размер прошивки и убирают неиспользуемые пользовательские настройки.

## Что добавлено

- Профиль ESP32-S3 N16R8: 16 МБ Flash и 8 МБ Octal PSRAM на 80 МГц.
- Подключения к OpenCode Go, OpenRouter и OpenAI Compatible API; списки моделей
  OpenCode Go и OpenRouter загружаются через API провайдера.
- Диагностическая панель System Status с метриками устройства, heap/PSRAM,
  CPU, Flash/FATFS, Wi-Fi, LLM и агента. Снимок формируется в фоне и доступен
  только после входа администратора; JSON-отчёт не содержит ключей и скрывает
  сетевые идентификаторы.
- Автономные задачи: раздел **Автоматизации** в Web UI и общий Automation
  Manager для Web UI, Telegram и LLM. Напоминания, задачи агенту, мониторинг и
  детерминированные capability-задачи, расписания once/daily/weekly/interval/cron,
  история запусков, политики уведомлений, дедупликация, лимиты выполнения и
  безопасный read-only-набор инструментов для фоновых запусков.
- Telegram как единственный внешний мессенджер: 46 команд с RU/EN-описаниями,
  автоматическим меню Bot API, inline-клавиатурами и единым жизненным циклом
  интерактивных сообщений (одно обновляемое сообщение на процесс). Планировщик
  задач, напоминания, поиск в интернете и памяти, экспорт диалога, закрепление
  контекста и сжатие истории работают без обращения к LLM. Для включения нужны
  bot token и числовой Telegram User ID администратора; сообщения от остальных
  аккаунтов и из групп игнорируются.
- Lua BLE Observer API для сканирования устройств поблизости и Lua-монитор
  присутствия, публикующий события появления/исчезновения для Router.
- Первый вход в WEB-интерфейс с созданием администратора и последующей проверкой
  пароля. В NVS хранится соль и PBKDF2-HMAC-SHA256 проверочная сумма; исходный
  пароль в конфигурацию не записывается.

## Ограничения защиты WEB-интерфейса

WEB-сервер этого образа работает по HTTP без TLS: пароль и cookie передаются по
локальной сети без шифрования канала. Используйте интерфейс только в доверенной
сети. В NVS хранится стойкая проверочная сумма пароля, но сама область NVS в этой
сборке не зашифрована; включение шифрования потребовало бы отдельного
необратимого provisioning ключей, поэтому оно не выполняется.

## Что удалено

- Интеграции WeChat, QQ и Feishu, их настройки, регистрации возможностей и
  WebSocket-зависимость.
- Неиспользуемые настройки и документы провайдеров, ориентированные на Китай.
- Устаревший корневой `CLAUDE.md`, дублировавший инструкции разработки.

## Сборка

Нужен ESP-IDF 5.5 и настроенный `idf.py bmgr`. Экспортируйте ESP-IDF, затем из
каталога приложения выберите плату и соберите прошивку:

    source $IDF_PATH/export.sh
    cd application/edge_agent
    idf.py bmgr -c ./boards -b esp32_s3_n16r8
    idf.py build

Профиль платы находится в
[`application/edge_agent/boards/community/esp32_s3_n16r8`](application/edge_agent/boards/community/esp32_s3_n16r8).
Дополнительные инструкции по сборке находятся в
[`application/edge_agent/README.md`](application/edge_agent/README.md).

## Происхождение и лицензия

Форк основан на исходном коде Espressif ESP-Claw; оригинальные уведомления об
авторских правах сохранены в изменяемых компонентах. Код распространяется на
условиях [Apache License 2.0](LICENSE).
