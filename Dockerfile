# syntax=docker/dockerfile:1

# ---------------------------------------------------------------------------
# Backend: C++20 + Drogon + libvirt + librdkafka + Prometheus HTTP client.
# Drogon is built from source because Debian bookworm does not package it.
# ---------------------------------------------------------------------------
FROM debian:bookworm-slim AS backend-build

ARG DROGON_VERSION=master

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake pkg-config git ca-certificates \
        libjsoncpp-dev uuid-dev zlib1g-dev libssl-dev \
        libpq-dev librdkafka-dev nlohmann-json3-dev libvirt-dev libcurl4-openssl-dev \
    && rm -rf /var/lib/apt/lists/*

RUN git clone --depth 1 --branch "${DROGON_VERSION}" \
        --recurse-submodules --shallow-submodules \
        https://github.com/drogonframework/drogon.git /tmp/drogon \
    && cmake -S /tmp/drogon -B /tmp/drogon/build \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_EXAMPLES=OFF \
        -DBUILD_CTL=OFF \
        -DBUILD_TESTING=OFF \
        -DBUILD_POSTGRESQL=OFF \
        -DBUILD_MYSQL=OFF \
        -DBUILD_SQLITE=OFF \
        -DBUILD_REDIS=OFF \
        -DBUILD_YAML_CONFIG=OFF \
    && cmake --build /tmp/drogon/build -j"$(nproc)" \
    && cmake --install /tmp/drogon/build \
    && rm -rf /tmp/drogon

WORKDIR /src
COPY CMakeLists.txt ./
COPY backend ./backend

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
    && cmake --build build -j"$(nproc)" \
    && ctest --test-dir build --output-on-failure

# ---------------------------------------------------------------------------
# Frontend: React + TypeScript SPA, built by Vite.
# ---------------------------------------------------------------------------
FROM node:20-bookworm-slim AS frontend-build

WORKDIR /src/frontend
COPY frontend/package.json frontend/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY frontend ./
RUN npm run build

# ---------------------------------------------------------------------------
# Runtime: one image, four entrypoints (api, worker, metrics, outbox).
# ---------------------------------------------------------------------------
FROM debian:bookworm-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
        libpq5 librdkafka1 libvirt0 libcurl4 libjsoncpp25 libuuid1 zlib1g libssl3 \
        qemu-utils genisoimage openssh-client ca-certificates curl \
    && rm -rf /var/lib/apt/lists/*

COPY --from=backend-build /usr/local/lib/ /usr/local/lib/
RUN ldconfig

COPY --from=backend-build /src/build/vmaas-api /usr/local/bin/vmaas-api
COPY --from=backend-build /src/build/vmaas-worker /usr/local/bin/vmaas-worker
COPY --from=backend-build /src/build/vmaas-metrics /usr/local/bin/vmaas-metrics
COPY --from=backend-build /src/build/vmaas-outbox /usr/local/bin/vmaas-outbox
COPY --from=backend-build /src/build/vmaas-migrate /usr/local/bin/vmaas-migrate

COPY --from=frontend-build /src/frontend/dist /usr/local/share/vmaas/frontend
COPY docs/openapi.yaml /usr/local/share/vmaas/openapi.yaml
COPY db/migrations /usr/local/share/vmaas/migrations
COPY docker/postgres-init/002-seed.sql /usr/local/share/vmaas/seed.sql

ENV FRONTEND_DIR=/usr/local/share/vmaas/frontend \
    OPENAPI_PATH=/usr/local/share/vmaas/openapi.yaml \
    MIGRATIONS_DIR=/usr/local/share/vmaas/migrations \
    SEED_SQL_PATH=/usr/local/share/vmaas/seed.sql

EXPOSE 8080
ENTRYPOINT ["/usr/local/bin/vmaas-api"]
