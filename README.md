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
db/migrations/                 SQL-миграции V001, V002
docker/                        конфигурация Prometheus и seed БД
docs/openapi.yaml              OpenAPI-контракт (доступен в API по /openapi.yaml)
docs/uml/                      PlantUML-исходники диаграмм
frontend/                      React + TypeScript SPA
CHECKLIST.md                   чек-лист соответствия спецификации
```

`backend/mvp` больше нет: это была версия проекта, а не модуль. Код разделён по
ответственности (api / infra / kafka / providers / worker), поэтому расширяется
добавлением модуля, а не правкой единственного файла.

## Быстрый запуск

Требования: Docker 24+, Docker Compose v2. Ничего кроме Docker локально не нужно.

```bash
cd vmaas
cp .env.example .env
# JWT_SECRET обязателен: API и воркеры не стартуют без него
openssl rand -hex 32   # вставьте результат в .env как JWT_SECRET=...
docker compose up --build
```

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
| `LIBVIRT_URI`, `LIBVIRT_IMAGE_DIR`, `LIBVIRT_DISK_DIR`, `LIBVIRT_NETWORK` | параметры гипервизора |

## REST API

Контракт: `docs/openapi.yaml`. Базовый префикс `/api/v1`.

| Ресурс | Маршруты |
|---|---|
| Аутентификация | `POST /auth/register`, `/auth/login`, `/auth/refresh`, `/auth/logout`, `GET /auth/me` |
| Каталог | `GET /catalog/images`, `GET /catalog/flavors` |
| Проекты | `GET /projects`, `GET /projects/{id}/quotas` |
| Заказы | `POST/GET /projects/{id}/orders`, `GET /orders`, `GET /orders/{id}`, `GET /orders/{id}/events`, `POST /orders/{id}/retry` |
| VM | `GET /vms`, `GET /vms/{id}`, `POST /vms/{id}/actions`, `GET /vms/{id}/metrics` |
| Администрирование | `GET /admin/audit` (ADMIN/OPERATOR) |
| Система | `/health/live`, `/health/ready`, `/metrics`, `/runtime` |

`{id}` в маршрутах VM — UUID заказа: одна VM на заказ, поэтому заказ служит
внешним идентификатором ресурса. Ошибки единообразны:
`{"code","message","correlationId","details"}`.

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
- Prometheus (`docker compose` сервис) скрапит API каждые 15 с.
- Worker мониторинга периодически сверяет состояние VM с провайдером, пишет
  `metric_samples` и публикует `vm.metrics.collected`. Метрики забираются из
  Prometheus HTTP API по шаблонам `PROMETHEUS_*_QUERY` (плейсхолдер `{{vm}}` —
  имя домена libvirt).

Разметка в Prometheus: домен создаётся как `vmaas-<orderId>`, поэтому шаблоны
используют `domain="{{vm}}"`. В демонстрационном mock-режиме (`METRICS_SOURCE=auto`)
адаптер Prometheus не находит рядов, и worker пишет синтетические значения,
явно помеченные источником `synthetic`. Для реальных метрик нужен экспортёр
libvirt (`libvirt_domain_info_*`), подключаемый к тому же Prometheus.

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
- Аудит фиксирует создание заказа, повтор, команды VM и не содержит секретов.

## Реальная виртуализация (libvirt)

1. Linux-хост с QEMU/KVM, `libvirtd` и сетью libvirt (`virsh net-list`).
2. Каталог базовых qcow2-образов; имя файла записывается в `images.provider_image_id`.
3. `COMPUTE_PROVIDER=libvirt`, `LIBVIRT_URI` (например, `qemu+ssh://user@host/system`),
   `LIBVIRT_IMAGE_DIR`, `LIBVIRT_DISK_DIR`, `LIBVIRT_NETWORK`.
4. Worker и гипервизор должны видеть одинаковые абсолютные пути (общее хранилище).
   База монтируется только для чтения, на VM создаётся отдельный overlay.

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

## Ограничения текущей версии

См. `CHECKLIST.md`: не реализованы автоматическая отмена просроченных `PENDING`,
административный UI управления каталогом и участниками, интеграционные тесты с
Testcontainers и графики Grafana. Перечисленное отмечено в чек-листе как
запланированное.
