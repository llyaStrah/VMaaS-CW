cmake_minimum_required(VERSION 3.20)

project(vmaas LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Drogon CONFIG REQUIRED)
find_package(PostgreSQL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(CURL REQUIRED)
find_package(nlohmann_json 3.10 CONFIG REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(RDKAFKA REQUIRED IMPORTED_TARGET rdkafka)
pkg_check_modules(LIBVIRT REQUIRED IMPORTED_TARGET libvirt)

# Shared infrastructure: persistence, tokens, outbox and both external adapters.
# It intentionally does not depend on Drogon, so workers stay lightweight and the
# domain/infrastructure layer can be tested and reused on its own.
add_library(vmaas_core STATIC
    backend/src/infra/db.cpp
    backend/src/infra/security.cpp
    backend/src/infra/outbox.cpp
    backend/src/kafka/kafka.cpp
    backend/src/providers/compute_provider.cpp
    backend/src/providers/prometheus_metrics.cpp
)

target_include_directories(vmaas_core PUBLIC backend/include backend/src)
target_link_libraries(vmaas_core
    PUBLIC
        PostgreSQL::PostgreSQL
        OpenSSL::Crypto
        OpenSSL::SSL
        CURL::libcurl
        PkgConfig::RDKAFKA
        PkgConfig::LIBVIRT
        nlohmann_json::nlohmann_json
)
target_compile_options(vmaas_core PRIVATE -Wall -Wextra -Wpedantic)

add_library(vmaas_api_routes STATIC
    backend/src/api/api_common.cpp
    backend/src/api/routes_auth.cpp
    backend/src/api/routes_catalog.cpp
    backend/src/api/routes_orders.cpp
    backend/src/api/routes_vms.cpp
    backend/src/api/routes_admin.cpp
    backend/src/api/routes_system.cpp
)
target_link_libraries(vmaas_api_routes PUBLIC vmaas_core Drogon::Drogon)
target_compile_options(vmaas_api_routes PRIVATE -Wall -Wextra -Wpedantic)

add_executable(vmaas-api backend/src/api/main.cpp)
target_link_libraries(vmaas-api PRIVATE vmaas_api_routes)
target_compile_options(vmaas-api PRIVATE -Wall -Wextra -Wpedantic)

add_executable(vmaas-worker backend/src/worker/provisioning_worker.cpp)
target_link_libraries(vmaas-worker PRIVATE vmaas_core)

add_executable(vmaas-metrics backend/src/worker/metrics_worker.cpp)
target_link_libraries(vmaas-metrics PRIVATE vmaas_core)

add_executable(vmaas-outbox backend/src/worker/outbox_relay.cpp)
target_link_libraries(vmaas-outbox PRIVATE vmaas_core)

# Applies db/migrations in order and records them in schema_migrations; runs as a
# one-shot compose service before the API and the workers start.
add_executable(vmaas-migrate backend/src/maintenance/migrate.cpp)
target_link_libraries(vmaas-migrate PRIVATE vmaas_core)

include(CTest)
if(BUILD_TESTING)
    add_executable(vmaas_tests
        backend/tests/run_tests.cpp
        backend/tests/order_transitions.cpp
        backend/tests/security_test.cpp
    )
    target_link_libraries(vmaas_tests PRIVATE vmaas_core)
    add_test(NAME vmaas_tests COMMAND vmaas_tests)
endif()
