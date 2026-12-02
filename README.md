# VMaaS — управление виртуальными машинами

Курсовой проект: самообслуживание заказа виртуальных машин на локальном контуре
QEMU/KVM, учёт вычислительных ресурсов и мониторинг через Prometheus.

Стек соответствует пояснительной записке:

| Слой | Технология |
|---|---|
| HTTP/REST backend | C++20 + Drogon |
| SPA | React 18 + TypeScript + Vite |
| Хранилище | PostgreSQL 15 |
| Асинхронная интеграция | Apache Kafka (librdkafka), transactional outbox |
| Виртуализация | libvirt C API, драйвер QEMU/KVM (локальный хост) |
| Мониторинг | Prometheus HTTP API |
| Развёртывание | Docker Compose |

OpenStack не используется: провайдер виртуализации — локальный libvirt/QEMU-KVM,
для сборки и демонстрации без гипервизора есть явно обозначаемый mock-режим.

## Структура репозитория

```
backend/
  include/vmaas/domain/        доменная модель и переходы состояний заказа
  include/vmaas/ports/         порты ComputeProvider и MetricsProvider
  src/api/                     Drogon-приложение и маршруты по модулям
  src/infra/                   пул соединений PostgreSQL, JWT, outbox
  src/kafka/                   producer/consumer, конверт событий, DLQ
  src/providers/               libvirt/QEMU-KVM, mock, Prometheus HTTP API
  src/worker/                  provisioning, monitoring, outbox relay
  tests/                       unit-тесты (CTest)
db/migrations/                 SQL-миграции V001–V004 (применяет vmaas-migrate)
docker/                        конфигурация Prometheus и seed БД
docs/openapi.yaml              OpenAPI-контракт (доступен в API по /openapi.yaml)
deploy/                        vmaas-storage.sh и systemd-unit для диска данных
tests/integration/             сквозной REST-сценарий (в CI — на libvirt)
frontend/                      React + TypeScript SPA
compose.override.yaml          libvirt-режим: провайдер, сокет libvirtd, libvirt-exporter
```

Чек-лист соответствия спецификации и сама спецификация требований лежат в
родительском каталоге (`../CHECKLIST.md`, `../Спецификация_требований_VMaaS.md`) и
в этот репозиторий не входят.

`backend/mvp` больше нет: это была версия проекта, а не модуль. Код разделён по
ответственности (api / infra / kafka / providers / worker), поэтому расширяется
добавлением модуля, а не правкой единственного файла.

## Быстрый запуск

Требования: Docker 24+, Docker Compose v2. Ничего кроме Docker локально не нужно.

```bash
cd <каталог репозитория>
cp .env.example .env
# JWT_SECRET обязателен: без него compose не запускается, API проверяет длину
openssl rand -hex 32   # вставьте результат в .env как JWT_SECRET=...
docker compose up --build
```

Если рядом с `compose.yaml` лежит `compose.override.yaml`, Compose подключает его
сам и стек стартует в libvirt-режиме; как переключиться на mock, описано в
разделе «Реальная виртуализация (libvirt)».

| Адрес | Назначение |
|---|---|
| http://localhost:3000 | SPA (тот же контейнер, что и API) |
| http://localhost:8080/api/v1 | REST API |
| http://localhost:8080/openapi.yaml | OpenAPI-контракт |
| http://localhost:8080/metrics | Prometheus scrape endpoint |
| http://localhost:9090 | Prometheus |

Демо-доступ: `demo@example.local` / `Demo1234!`.

Сброс базы и повторная инициализация:

```bash
docker compose down -v && docker compose up --build
```

Миграции применяет отдельный одноразовый сервис `migrate`: он выполняет
`db/migrations/V*.sql` по порядку в транзакции и записывает версию с контрольной
суммой в `schema_migrations`. Повторный запуск пропускает уже применённое, поэтому
новая миграция достаточно положить в `db/migrations` и выполнить
`docker compose up` — пересоздавать том не нужно. База, созданная до появления
раннера, при первом запуске распознаётся по отсутствию `schema_migrations` и
помечается как уже применённая (baseline), данные при этом сохраняются.
Seed (`docker/postgres-init/002-seed.sql`) идемпотентен и применяется тем же
сервисом после миграций: он создаёт расширение `pgcrypto`, демо-пользователя с
паролем `Demo1234!` и демо-каталог (образ, пять flavors, проект с квотами). API
эти данные не создаёт, поэтому seed — единственный источник истины.

Топики Kafka создаёт одноразовый сервис `kafka-init` (`docker/kafka-init/create-topics.sh`).
Он ждёт готовности брокера и выполняет `kafka-topics.sh --create --if-not-exists` для
всех топиков из `backend/src/kafka/kafka.hpp`, поэтому воркеры стартуют уже с
существующими топиками и не падают с `Subscribed topic not available`.

## Локальная разработка SPA

```bash
cd frontend
npm install
npm run dev      # http://localhost:5173, /api проксируется на :8080
npm run build    # проверка типов + production-сборка
```

## Переменные окружения

Полный список — в `.env.example`. Ключевые:

| Переменная | Значение |
|---|---|
| `JWT_SECRET` | обязательный ключ подписи, ≥ 32 символов |
| `COMPUTE_PROVIDER` | `mock` (по умолчанию) или `libvirt` |
| `METRICS_SOURCE` | `auto`, `prometheus` или `synthetic` |
| `PROMETHEUS_URL` | адрес Prometheus HTTP API |
| `CORS_ALLOWED_ORIGINS` | список разрешённых origin SPA |
| `PENDING_ORDER_TTL_SECONDS` | сколько секунд заказ может ждать провижининга, по умолчанию 900; `0` отключает отмену |
| `PENDING_ORDER_SWEEP_SECONDS` | период проверки просроченных `PENDING`, по умолчанию 30 с |
| `LIBVIRT_BASE_IMAGES_PATH` | каталог хоста с базовыми qcow2-образами, по умолчанию `./images` |
| `LIBVIRT_VM_DISKS_PATH` | каталог хоста для дисков VM и ключа cloud-init, по умолчанию `./libvirt-disks` |
| `LIBVIRT_SSH_PATH` | каталог хоста с SSH-ключом доступа к `libvirtd`, по умолчанию `./secrets/libvirt-ssh` |

Пути выше задаются на хосте и монтируются в контейнер `worker`. Внутренние
параметры провайдера (`LIBVIRT_URI`, `LIBVIRT_IMAGE_DIR`, `LIBVIRT_DISK_DIR`,
`LIBVIRT_NETWORK`, `LIBVIRT_CLOUD_INIT_USER`) в поставке выставляет
`compose.override.yaml`, поэтому в `.env` их писать не нужно.

## REST API

Контракт: `docs/openapi.yaml`. Базовый префикс `/api/v1`.

| Ресурс | Маршруты |
|---|---|
| Аутентификация | `POST /auth/register`, `/auth/login`, `/auth/refresh`, `/auth/logout`, `GET /auth/me` |
| Каталог | `GET /catalog/images`, `GET /catalog/flavors` |
| Проекты | `GET /projects`, `GET /projects/{id}/quotas` |
| Заказы | `POST/GET /projects/{id}/orders`, `GET /orders`, `GET /orders/{id}`, `GET /orders/{id}/events`, `POST /orders/{id}/retry` |
| VM | `GET /vms`, `GET /vms/{id}`, `POST /vms/{id}/actions`, `GET /vms/{id}/metrics` |
| Администрирование | `GET /admin/audit` (ADMIN/OPERATOR), `GET /admin/users` (ADMIN) |
| Управление (ADMIN) | `/admin/projects`, `/admin/projects/{id}/members`, `/admin/projects/{id}/quotas`, `/admin/users/{id}`, `/admin/roles`, `/admin/catalog/images`, `/admin/catalog/flavors` — чтение, создание, изменение, деактивация; для учётных записей — глобальные роли и статус `ACTIVE`/`DISABLED` |
| Система | `/health/live`, `/health/ready`, `/metrics`, `/runtime` |

`{id}` в маршрутах VM — UUID заказа: одна VM на заказ, поэтому заказ служит
внешним идентификатором ресурса. Ошибки единообразны:
`{"code","message","correlationId","details"}`.

Заголовок `X-Correlation-Id` принимается, только если это UUID; любое другое
значение заменяется сгенерированным идентификатором. Одно и то же значение
возвращается в заголовке ответа, в поле `correlationId` ошибки и попадает в
`audit_log` и в события, поэтому тело ответа и заголовок всегда совпадают.

Создание заказа требует заголовок `Idempotency-Key`; повтор с тем же ключом
возвращает существующий заказ (`idempotentReplay: true`).

## Kafka

Топики:

| Топик | Роль |
|---|---|
| `vm.provision.requested` | команда развертывания (outbox) |
| `vm.provisioned` | результат успешного создания |
| `vm.provision.failed` | окончательная ошибка и признак retryable |
| `vm.lifecycle.requested` | команда start/stop/reboot/delete |
| `vm.state.changed` | факт изменения состояния |
| `vm.metrics.collected` | агрегированные метрики цикла мониторинга |
| `vm.events.dlq` | сообщения, не обработанные после лимита повторов |

Конверт события: `eventId`, `eventType`, `schemaVersion`, `occurredAt`,
`correlationId`, `aggregateId`, `payload`; ключ партиционирования — ID заказа.
Схема гарантий:

- команды пишутся в `outbox_events` в одной транзакции с изменением состояния;
- отдельный процесс `vmaas-outbox` публикует их и помечает `published_at`;
- потребитель подтверждает offset только после фиксации результата;
- `consumed_events` дедуплицирует `eventId`, поэтому повторная доставка не создаёт
  вторую VM и не списывает квоту повторно;
- после исчерпания повторов сообщение уходит в `vm.events.dlq` с причиной.

Посмотреть поток:

```bash
docker compose exec kafka /opt/kafka/bin/kafka-console-consumer.sh \
  --bootstrap-server kafka:9092 --topic vm.state.changed --from-beginning --max-messages 5
```

## Мониторинг

- API отдаёт `/metrics` в формате Prometheus: HTTP-счётчики, заказы по состояниям,
  зарезервированные ресурсы, непубликованные сообщения outbox.
- Prometheus (`docker compose` сервис) скрапит API каждые 15 с и экспортёр
  libvirt (`libvirt-exporter`, джоба `libvirt` в `docker/prometheus/prometheus.yml`).
- Worker мониторинга периодически сверяет состояние VM с провайдером, пишет
  `metric_samples` и публикует `vm.metrics.collected`. Метрики забираются из
  Prometheus HTTP API по шаблонам `PROMETHEUS_*_QUERY` (плейсхолдер `{{vm}}` —
  имя домена libvirt).

Разметка в Prometheus: домен создаётся как `vmaas-<orderId>`, поэтому worker
подставляет в `{{vm}}` именно имя домена (`domain="{{vm}}"`), а не имя VM из UI.
Экспортёр отдаёт `libvirt_domain_info_cpu_time_seconds_total`,
`libvirt_domain_info_memory_usage_bytes` и `libvirt_domain_info_vstate` по метке
`domain`; шаблоны в `.env.example` написаны под них.

Источник сэмпла хранится в `metric_samples.source`: `prometheus` — реальные
значения, `synthetic` — заглушка (в mock-режиме или когда Prometheus не вернул
рядов при `METRICS_SOURCE=auto`, тогда на каждый цикл пишется warning),
`unknown` — строки, записанные до появления колонки.

## Безопасность

- `JWT_SECRET` обязателен, значения по умолчанию нет; сервис не стартует без ключа.
- Пароли — BCrypt (`pgcrypto`, `crypt`/`gen_salt('bf')`), refresh-токены хранятся
  только как SHA-256 хеши и ротируются при обновлении.
- RBAC проверяется на сервере для каждого маршрута; доступ к данным дополнительно
  ограничен членством в проекте. ADMIN и OPERATOR имеют сквозной доступ на чтение
  (оператор наблюдает всю установку), запись в проект требует роли не ниже MEMBER.
- CORS ограничен `CORS_ALLOWED_ORIGINS`, а не `*`.
- SQL параметризован; каждое соединение берётся из пула, поэтому запросы не
  сериализуются глобальным мьютексом.
- Аудит фиксирует создание и повтор заказа, команды VM, административные
  изменения (проекты, участники, квоты, каталог, глобальные роли и статус
  учётных записей) и отклонённые запросы
  (`403`/`404`/`409`, действие `REQUEST_REJECTED`); секретов и токенов в нём нет.

## Реальная виртуализация (libvirt)

1. Linux-хост с QEMU/KVM, `libvirtd` и сетью libvirt (`virsh net-list`).
2. Каталог базовых qcow2-образов; имя файла записывается в `images.provider_image_id`.
3. В `.env` укажите каталоги хоста: `LIBVIRT_BASE_IMAGES_PATH` (базовые образы),
   `LIBVIRT_VM_DISKS_PATH` (диски VM, seed и ключ cloud-init), `LIBVIRT_SSH_PATH`
   (ключ доступа к `libvirtd`). В контейнере они видны как
   `/var/lib/libvirt/images/base`, `/var/lib/libvirt/images/vmaas` и `/root/.ssh`.
4. Worker и гипервизор должны видеть одинаковые абсолютные пути (общее хранилище
   или bind-монтирование). База монтируется только для чтения, на VM создаётся
   отдельный overlay.
5. Каждой VM создаётся cloud-init seed (NoCloud ISO с меткой `cidata`): гость
   получает hostname, адрес по DHCP и `authorized_keys` для
   `LIBVIRT_CLOUD_INIT_USER` (по умолчанию `ubuntu`). Ключ берётся из
   `LIBVIRT_SSH_PUBLIC_KEY` / `LIBVIRT_SSH_PUBLIC_KEY_FILE`, а если они не заданы —
   worker один раз создаёт пару ed25519 в `LIBVIRT_DISK_DIR/cloud-init-key[.pub]`.
   В поставке эти две переменные в контейнер не пробрасываются, поэтому
   используется сгенерированная пара; чтобы задать свой ключ, добавьте их
   в `environment` сервиса `worker` в `compose.yaml` или `compose.override.yaml`.
   Приватный ключ остаётся на гипервизоре: `ssh -i <диск>/cloud-init-key ubuntu@<IP>`.
   IP появляется в API после DHCP-аренды (метрики обновляют `privateIp`).

Режим включает `compose.override.yaml`: он ставит `COMPUTE_PROVIDER=libvirt`,
`LIBVIRT_URI=qemu:///system`, пробрасывает в `worker` и `metrics` сокет
`/var/run/libvirt` и поднимает экспортёр `libvirt-exporter` (порт 9177, джоба
`libvirt` в `docker/prometheus/prometheus.yml`). Compose подхватывает файл
`compose.override.yaml` автоматически, поэтому обычный `docker compose up --build`
уже запускает libvirt-режим. Чтобы остаться в mock-режиме, передайте только
базовый файл:

```bash
docker compose -f compose.yaml up -d --build
```

На хосте с отдельным диском данных (например, D:) монтирования восстанавливает
`vmaas-storage.service` — loop-образ Docker и bind-монтирования пулов libvirt
поднимаются до `docker.service`/`libvirtd.service`, `/etc/fstab` не нужен:

```bash
sudo install -m 0755 deploy/vmaas-storage.sh /usr/local/sbin/vmaas-storage
sudo install -m 0644 deploy/systemd/vmaas-storage.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now vmaas-storage
sudo vmaas-storage status
```

Пути и UUID диска переопределяются переменными `VMAAS_DATA_DISK`, `VMAAS_DATA_MOUNT`,
`VMAAS_DOCKER_IMAGE` и т. п. (см. шапку скрипта).

Без Linux-хоста используйте `COMPUTE_PROVIDER=mock`: контракт провайдера
сохраняется, но реальные VM не создаются — режим отображается в интерфейсе и в
`/health/ready`.

## Сборка и тесты без Docker

Нужны CMake 3.20+, C++20-компилятор, Drogon, libpq, librdkafka, libvirt, libcurl,
nlohmann-json, OpenSSL:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

`docker build` выполняет те же шаги и запускает `ctest` внутри образа.

Сквозной REST-сценарий проверяется против поднятого стека; в CI стек поднимается
в libvirt-режиме и запускается реальная ВМ: регистрация, заказ с `Idempotency-Key`
и повтор, провижининг до `READY`, история
событий, отказ `403` для USER на `/admin/users`, `409 LAST_ADMIN` и
`409 SELF_DISABLE_FORBIDDEN` для администратора:

```bash
docker compose up -d --build
bash tests/integration/order_scenario.sh
```

Скрипт создаёт тестового пользователя и выдаёт ему роль ADMIN через SQL, поэтому
проверку `LAST_ADMIN` нужно запускать на чистом стенде. GitHub Actions
(`.github/workflows/ci.yml`) выполняет те же шаги дважды: сначала быстрый job в
mock-режиме (сигнал за несколько минут), затем job на libvirt, который поднимает
реальную QEMU/KVM-ВМ и дополнительно проверяет запущенный домен через `virsh`.
Typecheck и сборка SPA идут отдельным job'ом параллельно.

## Ограничения текущей версии

- Миграции только вперёд: down-скриптов нет, а изменение уже применённого файла
  обнаруживается по контрольной сумме и останавливает старт `migrate`.
- В CTest входят только модульные тесты домена и криптопримитивов; сквозной
  REST-сценарий (`tests/integration/order_scenario.sh`) покрывает заказ на
  выбранном провайдере (в CI — libvirt), RBAC и защиту последнего ADMIN, но
  Kafka/outbox и UI
  по-прежнему без автоматических тестов.
- В `/metrics` нет лага потребителя Kafka, длительности provisioning и счётчика
  ошибок внешних API.
- Реальные метрики libvirt требуют экспортёра (`libvirt_domain_info_*`); без него
  worker пишет синтетические значения. Grafana в поставку не входит.
- Нет ограничения частоты попыток входа и очистки истёкших refresh-токенов.
- Административный UI покрывает каталог, проекты, участников, квоты, а также
  глобальные роли и статус учётных записей (`AdminCatalog`, `AdminProjects`,
  `AdminUsers`). Отключение учётной записи отзывает её refresh-токены, но уже
  выданный access JWT перестаёт приниматься только на следующем запросе —
  отдельного списка отозванных access-токенов нет.
- Демонстрационный стенд работает без TLS, пароль учебной базы данных задан в
  `compose.yaml`.
