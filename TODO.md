# TODO — ESP-Claw

Актуализация: 10.12.2026, по результатам A1–A4. Цель: стабильная и безопасная прошивка ESP32-S3 N16R8, а не расширение функциональности до устранения рисков.

**Текущее решение: NO-GO для нового стабильного релиза.** 41 ID (2 P0 / 22 P1 / 17 P2), из них 40 конкретных дефектов/ограничений контрактов и 1 отдельный integration gate (MCP-04). Аудит завершён; часть находок исправлена в последующих коммитах и отмечена PARTIAL до независимой интеграционной/аппаратной проверки. Остальные открыты. PARTIAL не означает PASS исправления.

- [Полный аудит, source references и критерии приёмки](docs/development/repository-audit-2026-12-10.md)
- [Единая validation matrix](docs/development/repository-audit-2026-12-10.md#unified-finding-and-validation-matrix)
- [Все 63 исходные задачи и сверка статусов](docs/development/repository-audit-2026-12-10.md#original-todo-reconciliation--63-items)
- [Оценка готовности и release gates](docs/development/repository-audit-2026-12-10.md#final-readiness-assessment)
- [Исходный TODO до переработки](https://github.com/MNeroba/esp-claw/blob/7f16fd0d5d375870b636ee34f1b5994e1a7385c7/TODO.md) — 47 `[x]`, 16 `[ ]`.

Старый TODO не удалён из истории: каждая исходная задача получила стабильный LEG-001…063, исходный текст, новый статус, ссылки на активные задачи/gates и пояснение доказательств в отчёте. Сверка: IMPLEMENTED 30, PARTIAL 13, DONE 6, TODO 2, BLOCKED 12. Это статусы исходных требований, а не число новых дефектов. Реализованные функции повторно не добавляются в очередь.

### Статусы и уровни проверки

- **DONE** — реализовано и проверено в явно указанном scope; не переносить результат на другие сборки.
- **IMPLEMENTED** — исходники/историческое подтверждение есть, необходимая текущая регрессия не выполнена.
- **PARTIAL** — часть требований выполнена, есть открытый дефект либо незакрытая часть.
- **TODO** — требуемое исправление/функция не реализованы.
- **BLOCKED** — конкретное ограничение в последнем столбце/зависимостях.
- **OBSOLETE** — задача потеряла актуальность; не использовать для сокрытия незавершённых требований.

Уровень приёмки: S — source/contract review; H — host test, включая fault injection/ASan/UBSan где применимо; I — integration/mock/реальный SDK по контракту; B — штатный build/артефакты и browser checks где применимо; D — физическая плата. Это требуемые уровни закрытия, не уже полученные результаты. Полные доказательства S/H/A/G находятся в матрице аудита.

### Правила релиза и реализации

Два P0 обязательны. Все P1 для сохраняемых и заявленных функций закрыть до стабильного релиза либо отдельно согласовать документированное ограничение scope; не отключать существующие функции молча. MCP-04 относится к phase 2 и действительному SDK: не выдавать его за доказанный SDK-дефект; phase 2 не заявлять готовой. P2 закрывать по зависимостям и риску, не откладывая обязательные для P0/P1 регрессии. VAL-01/02 и относящиеся к scope HW gates обязательны перед sign-off. Live restore и migration имеют отдельные gates; не требуется реализовывать новые функции ради релиза исправлений.

`main` — единственная рабочая ветка. Ровно одна задача/небольшой связный пакет на коммит; перед коммитом проверить актуальный HEAD, diff, tests и scope. Не форматировать DATA, не сбрасывать NVS, не удалять истории/Skills/настройки; не изменять XIP, Flash layout, GPIO38, BLE/Wi-Fi, провайдеры, RU/EN и существующую архитектуру без согласования. Не менять модель OpenCode Go, не добавлять STT и постоянные workers без обоснования. Измерять ресурсный эффект на сопоставимых сборках, не выводить runtime heap из ELF. Аппаратные тесты только отдельно согласованные и на disposable DATA с verified backup.

## 1. Release blockers

Первый набор критических задач (11 ID). Остальные P1 в тематических разделах также обязательны для релизного scope по правилам выше. Очерёдность ниже учитывает зависимости; UI-01 намеренно последний UI-пакет.

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| STAB-2026-12-11 | PARTIAL | P0/P1 | Стабилизация 10 пунктов на базе 7b743c09 | Пункты 1–9 закрыты отдельными коммитами и host-тестами; 10 подтверждён host-тестами частично. На устройстве подтверждены version, idle heap/PSRAM, memory revision после reboot и старт automation manager; остаются image/PSRAM-замеры под запросом, RGB-визуал и power-loss. Memory health виден в `/api/status`. Найден и обработан нечитаемый FATFS-entry в `/automations/state` (см. stabilization doc). Релиз остаётся NO-GO до hardware-гейтов. | [stabilization-2026-12-11](docs/development/stabilization-2026-12-11.md) | H+B |
| STO-01 | PARTIAL | P0 | Восстанавливаемая публикация файлов без потери прежней версии | Пакеты STO-01.1–01.5 + automation/scheduler/session/memory/Lua-image direct writers converted; memory index+MEMORY.md pair transaction added. Automation definition+instruction pair также добавлен. Остаются append/generation/streaming writers и FATFS power-loss validation. | [STO-01.1](docs/development/repository-audit-2026-12-10.md#sto-011--staged-publication-and-http-upload), [STO-01.2](docs/development/repository-audit-2026-12-10.md#sto-012--file-capability-write-copy-and-move), [STO-01.3](docs/development/repository-audit-2026-12-10.md#sto-013--lua-storage-and-http-save_path), [STO-01.4](docs/development/repository-audit-2026-12-10.md#sto-014--attachment-storage-and-downloads), [STO-01.5](docs/development/repository-audit-2026-12-10.md#sto-015--boot-seed-publication); STO-03; реальный FATFS | H+I+D |
| STO-02 | PARTIAL | P0 | Согласованные поколения history/index при physical compaction | Сбой в каждой точке публикации: согласованная пара, исходная история сохранена; OOM не начинает разрушительную запись. Реализованы staged generation, alternating marker и fail-closed resolve; append transactionality и FATFS power-loss остаются. | STO-01; MEM-01/02 | H+I+D |
| CORE-01 | PARTIAL | P1 | Отмена запрещает последующий dispatch инструментов | Отмена между LLM и tool 1 и во время tool 1: tool 2 не вызывается, уже совершённый эффект не теряется. | CORE-03/02 | H+I |
| CORE-02 | PARTIAL | P1 | Повтор только при доказанно безопасном исходе | Mock failure после эффекта и до dispatch; не повторять выполненное/unknown; подтвердить bounded deadline и идемпотентность. | CORE-01/03; AUTO-01/05 | H+I |
| CORE-03 | PARTIAL | P1 | Корректный outcome и persistence после side effects | Инъекции cJSON/OOM/ошибок записи после dispatch; нет ложного completion/persisted и повторного действия. | STO-01/02; CORE-01/02 | H+I |
| CORE-06 | PARTIAL | P1 | Сохранение владения core при timeout остановки | Close/delete/start/retry с mock timeout: handle сохраняется, второй core не создаётся до подтверждённой остановки. | CORE-04/07; CORE-01 | H+I+D |
| AUTO-03 | PARTIAL | P1 | Единая deny-by-default политика полномочий и подтверждений | Реализованы общая таблица exact-ID/side-effect классов, fail-closed загрузка definition/tools, проверка explicit tool list и group, сохранение trusted callers; Lua provenance: захват caller/channel/session до запуска, bounded token в sync/async job и runtime, bridge с non-overridable контекстом, delegated read-only, trusted только для явных system/console запусков, router run_script понижен до delegated, fail-closed без provenance. Host: 42 policy + 13 tools + 77 ids + 38 effectful/22 read-only provenance + async PASS. Остаются direct/legacy матрица на устройстве и non-Lua router call_cap caller-политика. | SEC-01/02; AUTO-06; CORE-02 | H+I |
| AUTO-04 | PARTIAL | P1 | Безопасный lifetime ID в ответе update | Регрессия реального execute_update с ASan/UBSan, валидные success/error JSON и максимальный ID; нет UAF. | Независимая малая правка | H |
| SEC-03 | PARTIAL | P1 | Восстанавливаемая согласованная публикация конфигурации | Ошибка на каждом NVS key/commit и restart: прежняя/новая целостная конфигурация либо явный recovery state; секреты сохранены. | SEC-02; UI-04; без reset NVS | H+I+D |
| PERF-01 | PARTIAL | P1 | Детерминированный профиль и partition selection | Fresh/reused sdkconfig, stale 8MB filename, LF/CRLF, generated sdkconfig.h и partition binary согласованы с N16R8; mismatch блокирует упаковку. | VAL-02; до release-quality build | H+B |
| UI-01 | PARTIAL | P1 | Актуальный штатный embedded bundle | После остальных UI-изменений: typecheck/build, декодированный gzip совпадает с результатом сборки и фактически включён в firmware; browser regression. | UI-02…05; UI-03/BKP-01; VAL-02 | B+I+D |

## 2. Reliability & Security

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| CORE-04 | PARTIAL | P2 | Ограниченный response deadline и корректная доставка по ID | Параллельные receivers, отсутствующий ID, full queue, OOM, zero poll; чужой ответ не потерян, ожидание укладывается в deadline. | CORE-06/07 | H+I |
| CORE-05 | PARTIAL | P2 | Различение complete и partial ответа для автоматизаций | Incomplete text/tool fixtures: полезный partial явно отмечен, автоматизация не объявлена success, baseline не обновлён. | CORE-03; LLM-01; AUTO-01 | H+I |
| CORE-07 | PARTIAL | P2 | Полное освобождение очередей и pending list при destroy | Mock owned request/response items, drain OOM, partial init, повторный close/create; всё освобождено ровно один раз после quiescence. | CORE-04/06 | H+I+D |
| LLM-01 | PARTIAL | P2 | Единый контракт завершённого Vision-результата | Для всех трёх backends final/partial/empty/tool-bearing/cancelled fixtures; неполный ответ не возвращается как успешное наблюдение. | CORE-05; PERF-02 | H+I |
| SEC-01 | PARTIAL | P2 | Строгий bounded JSON до мутации | Проверить весь документ, root/type, trailing bytes, duplicate keys; невалидный запрос не вызывает запись/queued action. | SEC-02; MCP-03; CORE input | H+I |
| SEC-02 | PARTIAL | P1 | Единая field validation API и runtime | Тип/размер/домен, UTF-8 границы, Admin ID, mixed valid/invalid; атомарный отказ без сохранения некорректных значений. | SEC-01/03; UI-05 | H+I+D |
| SEC-04 | PARTIAL | P2 | Fail-closed представление секретов | Синтетические короткие/длинные/пустые значения, error/capacity paths; нет раскрытия в UI/диагностике/логах/metadata; clear и keep различимы. | SEC-02; сохранить credentials | H+I |
| SEC-05 | PARTIAL | P2 | WebSocket lease привязан к действительной авторизации | Logout/expiry, queued notifications, reconnect и FD reuse; отзыв сессии прекращает доступ/подписку. | SEC-01; SDK WebSocket | H+I |

## 3. Storage & Backup

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| STO-03 | PARTIAL | P1 | Durable ownership и защищённая идентичность вложений | Queued/active/history/retry и same-path replacement: исходные байты либо явный конфликт. Preview/save/TTL только positively owned временных файлов; unknown не удалять. Lua storage mutation paths resolved to DATA и fenced (Round 12 host PASS); durable identity/TTL и non-cooperating writers остаются. | STO-01; writer inventory; LEG-047 | H+I+D |
| STO-04 | PARTIAL | P1 | Recoverable Router rule publication | Fault injection при rename/close/reboot; старые или новые проверенные правила и корректный reload без потери пользовательских правил. | STO-01 | H+I+D |
| BKP-01 | PARTIAL | P1 | Полный или явно ошибочный Web TAR export | 51+ файлов, глубина >3, empty dirs, Unicode/long names, collisions, pagination, short/failed download; post-download re-list/identity change detection + opt-in `/api/files?hash=1` SHA-256 (1 MiB/file, 8 MiB/page) added; `hash_complete=false` makes export fail closed beyond budget, так что silent unverified export отсутствует. | BKP-02; UI-03 | H+B+I |
| BKP-02 | PARTIAL | P1 | Отличать readdir error от EOF | Внедрить ошибки перечисления и stat; экспорт не объявляет неполный inventory полным, корректно сообщает invalid entries. | STO-01; реальные FATFS/VFS | H+I+D |

Дополнительные задачи и gates (не входят в 41 ID находок):

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| RESTORE-01 | BLOCKED | P1 | Live restore stage 2b и согласованная snapshot/maintenance процедура | BKP-G1: доказанный fence всех writers и открытых handles; G2: фактическая FATFS capacity и staging/rollback peak; G3: schema/dependencies/target, verified plan, recovery/reload. Disposable DATA; backup/explicit approval; не обычный upload. | STO-01…04; BKP-01/02; CORE-04/06/07; SEC-03; exhaustive writer inventory, SDK/board. LEG-044. | H+I+B+D |

## 4. Memory & Context

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| MEM-01 | PARTIAL | P2 | Предсказуемый hash ceiling и retention contract | Префикс ниже/на/выше 512 KiB, последовательные полные turns, oversized/incomplete history; измерить lock/read budget; raw history сохранена. | STO-02; MEM-02; MEM-V01 | H+I+D |
| MEM-02 | PARTIAL | P2 | Fallback на другой проверенный checkpoint при slot-local I/O error | Ошибки обоих порядков слотов и shared history; валидный слот сохранён, shared corruption fail-closed. | STO-01/02; MEM-01 | H+I+D |

Дополнительные задачи и gates (не входят в 41 ID находок):

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| MEM-V01 | BLOCKED | P1 | Полный lifecycle Memory 2.2 и modes | Full host worker/history/memory merge, successful/failed turns, cancellation, preemption, stale generation, long history, UI settings и нагрузка; все режимы по согласованному контракту. | MEM-01/02; STO-02; MODE-01; VAL-01/02; HW-03. Нет полной среды/платы. | H+I+B+D |
| MODE-01 | BLOCKED | P2 | Явно определить отличие Manual и Off | Владелец подтверждает semantics (manual tools, injection, summaries, history); затем truth table всех режимов; без удаления памяти и скрытых LLM requests. | Требуется решение владельца; LEG-040/041; MEM-V01 | S+H+I |

## 5. Automation & Integrations

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| AUTO-01 | PARTIAL | P1 | Durable acceptance расписания до advance/counter | Saturate queue, once/misfire/run now, errors и restart в каждой границе; каждая accepted occurrence имеет устойчивый ID и terminal/unknown outcome. | STO-01; CORE-02/03 | H+I+D |
| AUTO-02 | PARTIAL | P1 | Согласованное durable состояние definition/instruction/scheduler | Fault injection CRUD/enable/pause/resume/delete, revision conflicts, reconciliation сохраняет counters и legacy entries. | STO-01; AUTO-01 | H+I+D |
| AUTO-05 | PARTIAL | P1 | Однозначная доставка и раздельный execution/delivery outcome | Explicit rejection, ambiguous send, successful send + save failure/reboot; не повторять unknown, пропущенная on_change доставка видна. | STO-01; CORE-02/03; AUTO-01 | H+I |
| AUTO-06 | PARTIAL | P2 | Полный bounded preview и точное подтверждение draft | Длинная инструкция до 16 KiB, destination/schedule/tools/limits, UTF-8, expired/owner mismatch/discard failure; approval связан с точным draft. | AUTO-03; MIG-01 | H+I |
| MCP-01 | PARTIAL | P1 | Не выдавать incomplete/invalid response за success | Mock envelope и настоящий SDK: отсутствующие/неполные result/error поля дают явный статус. | MCP-04 для SDK validation | H+I |
| MCP-02 | PARTIAL | P2 | Явный статус clipping/pagination | Границы UTF-8, long result/list, truncated/page markers; не терять completeness. | MCP-01; MCP-04 | H+I |
| MCP-03 | PARTIAL | P2 | Единый strict discovery contract | Некорректные типы, пути и дополнительные поля; default-deny policy сохранена. | SEC-01; MCP-04 | H+I |
| MCP-04 | BLOCKED | P1 | Подтвердить реальные SDK/TLS/mDNS и auth до phase 2 | Зафиксировать версию SDK, supported transport/auth, cert/hostname/redirect и bounded ownership/deadline. Отдельный connection test; credentials только после подтверждения SDK. | BLOCKED: resolved SDK/target отсутствуют; отдельная phase 2 | I+B+D |

Дополнительные задачи и gates (не входят в 41 ID находок):

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| MIG-01 | BLOCKED | P2 | Legacy migration и приоритет bundled scheduled_task | Read-only inventory/dry-run, проверенная копия, exact mapping, owner approval, disabled staged migration, rollback; не менять пользовательские Skills и неподдержанные legacy schedules; подтвердить отсутствие двойного выполнения. | AUTO-01/02/03/06; STO-01; RESTORE-01 writer-fence contract (не требуется UI restore); LEG-049; нет live DATA/approval. | H+I+D |

## 6. Web UI / UX

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| UI-02 | DONE | P1 | Подтверждать новый boot lifetime перед restart success | Mock старый boot HTTP 200, late restart, timeout, auth expiry; success только после нового boot_id и свежего usable status. Helper/19 + 7 resume tests PASS; live overlay/auth expiry и auto-resume после re-login проверены на устройстве. Automatic resume выполнен; reload теряет in-memory intent by design. | SEC-03; UI-04 | H+B+I+D |
| UI-03 | PARTIAL | P1 | Идентичность URL и имени файла во всех файловых операциях | Пробелы, Unicode, percent/fragment, missing file и encoded length; read/edit/save и archive round trip совпадают. | STO-03; BKP-01 | H+B+I |
| UI-04 | PARTIAL | P2 | Bounded polling/mutations и unknown outcome | Delayed/hung requests, success без ack; busy flags освобождены, state перечитан, автоматического replay нет. | SEC-03; UI-02 | H+B+I |
| UI-05 | PARTIAL | P2 | Нормализация legacy boolean representations | true/false/1/0/missing; UI показывает effective value и unrelated save не включает extra LLM calls. | SEC-02; MEM-V01 | H+B+I |

Дополнительные задачи и gates (не входят в 41 ID находок):

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| DOC-01 | DONE | P2 | Проверить оставшуюся пользовательскую документацию и RU/EN описания | Список проверенных файлов, исправлены несоответствия, EN docs site не получает удалённые локали; RU/EN README и интерфейс согласованы; docs build PASS. Выполнено 10.12.2026: 41 EN-файл, 25 dev/architecture файлов, 110 внутренних ссылок (0 broken), `pnpm build` PASS с D2 0.11.0. RU docs site не восстанавливался (EN-only by design); browser/device regression остаётся в UI-01/VAL-02. | LEG-007/013; UI-01; VAL-02 | S+B |

## 7. Performance & Hardware

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| PERF-02 | PARTIAL | P2 | Учитывать реальный объём сериализации и одновременно живые allocations | All backends, escaped keys/depth, Vision, multiple tool rounds, OOM; измерить реальные peak heap/PSRAM и largest block, сохранить limits. | CORE-03; LLM-01; VAL-01 | H+B+D |
| RGB-03 | PARTIAL | P1 | Безопасная boot fallback необязательного RGB setting | Invalid/missing NVS field/read failure не блокирует boot; предыдущие settings сохраняются. | SEC-02/03; RGB-01/02 | H+I+D |
| RGB-01 | PARTIAL | P2 | Восстановление драйвера при persistent RMT refresh error | Injected driver errors и recovery на GPIO38; сохраняется корректное владение и bounded retry. | RGB-02; HW-01 | H+I+D |
| RGB-02 | PARTIAL | P2 | Корректное освобождение driver/lease при cleanup error | Fault injection driver/registry release; ownership сохраняется до подтверждённого cleanup; Lua/OFF переходы на плате. | RGB-01; HW-01 | H+I+D |

## 8. Future Features

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| KB-01 | TODO | P3 | Knowledge Base: загрузка документов и извлечение текста в браузере | Поддерживаемые форматы и лимиты согласованы; извлечение/ошибки/отмена, preview и безопасное сохранение; измерить browser/firmware impact. | После reliability/storage gates; LEG-050; без новой постоянной задачи. | H+B+I |
| AUDIO-01 | BLOCKED | P3 | Голос через ту же модель OpenCode Go | Подтверждённый официальный catalog/API contract audio у выбранной deepseek-v4.1-flash, bounded mock и target file test; без отдельного STT/model switch. Исторический каталог 09.12.2026 сообщал text/image; текущий API в A4 не запрашивался. | Внешняя поддержка audio не подтверждена; LEG-055. | I+D |
| USAGE-01 | TODO | P3 | OpenCode Go Usage Manager (последний приоритет) | После подтверждения API/units/quota согласовать scope, проверяемые счётчики и обработку missing usage; без дополнительных запросов без обоснования. | После остальных работ; LEG-056. | H+B+I |

## 9. Hardware Validation

| ID | Статус | P | Ожидаемый результат | Критерий приёмки | Зависимости / блокер | Уровень |
| --- | --- | --- | --- | --- | --- | --- |
| VAL-01 | PARTIAL | P1 | Полный native/host regression matrix и backend mock integration | Все применимые существующие suites и новые fault-injection tests PASS; зафиксировать SHA, dependencies, sanitizer results. Никаких simulated PASS вместо выполненных тестов. Зафиксированы 25 PASS suites, build/docs/frontend, toolchain-blocked список и baseline harness gaps в docs/development/validation-2026-12-10.md; плата offline. | LEG-032/037/041/049/053/057…062. | H+I |
| VAL-02 | PARTIAL | P1 | Воспроизводимые frontend/docs/firmware builds и browser regression | Lockfile, exact board, sdkconfig.h и partition table, pnpm typecheck/build, 13 маршрутов RU/EN (320/390/768/1280/1920) на устройстве PASS (130), auth/setup/drafts mock PASS, docs/build PASS; exact map/geometry snapshot остаётся, contract scripts, docs checks/build, idf.py build/size, ELF/map/gzip hashes и SYSTEM/DATA geometry. | PERF-01; UI-01…05; DOC-01; LEG-008/029/031/032/036/041/052/054. pnpm/ESP-IDF/checkout есть; ограничения — macOS host suites и offline-плата. | B+I |
| HW-01 | PARTIAL | P1 | Boot, конфигурация, Flash, UI, GPIO38/BLE/Wi-Fi | Cold boot и 2 restart, settings и DATA hashes, active/inactive OTA/NVS/SYSTEM/usable DATA на RU/EN, отсутствие повторного скана inactive OTA при polling, GPIO38/RMT ownership/OFF и UI responsive PASS; BLE presence и Wi-Fi reconnect остаются; no unexpected reset. | VAL-02; SEC-03; RGB-01…03; LEG-027/029/033/036/052; плата и согласование отсутствуют. | D |
| HW-02 | BLOCKED | P1 | Web Chat, Telegram, провайдеры и media на целевой плате | Отдельная session, 128/256/512 KiB valid images, multiple rounds, Reply/Retry/Continue/Stop/Resend и смена сессии при download, stale callback rejected, delivery/reconnect и экспорт; без повторного side effect; размеры, latency и heap min/largest. | VAL-01/02; CORE-01…07; LLM-01; STO-03; SEC-01/02; LEG-017/027/033/036/057…063. | I+D |
| HW-03 | BLOCKED | P1 | Нагрузка, Memory, Automation, FATFS и долгий прогон | Изолированные fixtures: scheduler/drafts/confirm/cancel/delivery/misfire, Memory modes/worker/compaction, queue/locks, storage-full/power failure только disposable DATA; после workload освобождены leases/tasks, сохранены данные, замер heap/min/largest, DMA, HWM, fragmentation, latency, no unexpected reset. | VAL-01/02; STO/CORE/AUTO/MEM/PERF gates; LEG-017/027/033/041/049. Платы нет. | I+D |

## Очерёдность исправлений

Продолжить STO-01 (helper/upload, capability write/copy/move, Lua Storage write_file, HTTP save_path, attachment buffer/download и boot seed recovery проверены на host; следующий пакет — оставшиеся прямые writers, затем explicit recovery/валидация; задача остаётся PARTIAL). Это порядок выполнения, а не разрешение на большой рефакторинг. Связанные задачи имеют общие контракты и регрессии; не трактовать двусторонние ссылки как циклическую блокировку. Каждая правка проходит собственную проверку и отдельный коммит.

| Пакет | Порядок | Граница |
| --- | --- | --- |
| 1 | STO-01 → STO-02 | Общий recoverable writer primitive, затем согласованные поколения истории. Не удалять старые DATA и не менять разметку. |
| 2 | PERF-01 | Исправить build-helper и проверить generated partition contract до первого release-quality build. Не менять геометрию. |
| 3 | CORE-01 → CORE-03 → CORE-02 | Сначала остановка нового dispatch, затем честный outcome/persistence, затем безопасная retry eligibility. |
| 4 | CORE-04 → CORE-06 → CORE-07 | Согласованный контракт response/deadline и cooperative close/drain; отдельные коммиты, общий regression. |
| 5 | AUTO-04 → SEC-01 → SEC-02 → AUTO-03 → SEC-03 → SEC-04 → SEC-05 | UAF, валидаторы, transitive policy и конфигурация; сохранить права администратора и настройки. |
| 6 | LLM-01 → CORE-05 → AUTO-01 → AUTO-02 → AUTO-05 | Complete/partial/unknown outcomes и durable acceptance/delivery без слепого replay. |
| 7 | STO-04 → STO-03 → BKP-02 → UI-03 → BKP-01 | Общий writer/attachment contract, затем корректный export. До proof ownership TTL не включать. |
| 8 | MEM-02 → MEM-01 → PERF-02 | Checkpoint fallback/retention, физический memory estimator и worker validation; MODE-01 только после согласования semantics. |
| 9 | RGB-03 → RGB-01 → RGB-02 → MCP-01 → MCP-02 → MCP-03 → AUTO-06 | Optional-setting fallback, driver lifecycle, scoped MCP phase 1, exact draft preview. SDK validation остаётся gate MCP-04. |
| 10 | UI-04 → UI-02 → UI-05 → DOC-01 → UI-01 | После всех UI-изменений штатно пересобрать gzip, затем VAL-01/02 и HW-01…03. |
| Отдельно | RESTORE-01; MIG-01; MCP-04 | Не начинать live restore, migration или MCP phase 2 до закрытия соответствующих gates. Затем future features KB-01/AUDIO-01/USAGE-01. |

После исправления всех release gates — полный validation matrix и решение владельца по тесту на плате. Аудит завершён в доступном объёме; код не готов к стабильному релизу.
