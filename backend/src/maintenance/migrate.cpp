#include "../common/config.hpp"
#include "../infra/db.hpp"
#include "../infra/security.hpp"

#include <libpq-fe.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace vmaas;

void log_info(const std::string& message) {
    std::cout << "{\"level\":\"info\",\"service\":\"migrate\",\"message\":\"" << message << "\"}" << std::endl;
}

void log_warn(const std::string& message) {
    std::cout << "{\"level\":\"warn\",\"service\":\"migrate\",\"message\":\"" << message << "\"}" << std::endl;
}

void log_error(const std::string& message, const std::string& error) {
    std::cerr << "{\"level\":\"error\",\"service\":\"migrate\",\"message\":\"" << message << "\",\"error\":\""
              << error << "\"}" << std::endl;
}

struct Migration {
    long long version{0};
    std::string name;
    std::string sql;
    std::string checksum;
};

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read " + path.string());
    std::ostringstream content;
    content << input.rdbuf();
    return content.str();
}

// Only `V<number>__<name>.sql` files are migrations; anything else in the
// directory (READMEs, editor backups) is ignored.
std::vector<Migration> load_migrations(const std::string& directory) {
    namespace fs = std::filesystem;
    if (!fs::is_directory(directory)) throw std::runtime_error("migrations directory not found: " + directory);

    std::vector<Migration> migrations;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".sql") continue;
        const std::string name = entry.path().filename().string();
        if (name.size() < 6 || name.front() != 'V') continue;
        const auto separator = name.find("__");
        if (separator == std::string::npos || separator < 2) continue;
        const std::string digits = name.substr(1, separator - 1);
        const bool numeric =
            std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
        if (!numeric) continue;

        Migration migration;
        migration.version = std::stoll(digits);
        migration.name = name;
        migration.sql = read_file(entry.path());
        migration.checksum = security::sha256_hex(migration.sql);
        migrations.push_back(std::move(migration));
    }

    // Lexical file names do not order V10 after V9, so the numeric version is
    // what decides; the name only breaks ties and keeps the error message clear.
    std::sort(migrations.begin(), migrations.end(), [](const Migration& left, const Migration& right) {
        return left.version != right.version ? left.version < right.version : left.name < right.name;
    });
    for (std::size_t i = 1; i < migrations.size(); ++i)
        if (migrations[i].version == migrations[i - 1].version)
            throw std::runtime_error("duplicate migration version " + std::to_string(migrations[i].version) + " (" +
                                     migrations[i - 1].name + ", " + migrations[i].name + ")");
    return migrations;
}

// Connection::exec uses PQexecParams, which accepts a single statement only. A
// migration file holds many, so the whole script goes through the simple query
// protocol, which runs it as one implicit transaction; the explicit BEGIN/COMMIT
// in main() makes the file plus its history row a single atomic unit.
void exec_script(infra::Connection& db, const std::string& sql) {
    PGresult* result = PQexec(db.raw(), sql.c_str());
    if (!result) throw std::runtime_error(std::string("migration failed: ") + PQerrorMessage(db.raw()));
    const ExecStatusType status = PQresultStatus(result);
    if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
        const std::string message = PQresultErrorMessage(result);
        PQclear(result);
        throw std::runtime_error(message.empty() ? "migration statement failed" : message);
    }
    PQclear(result);
}

struct AppliedMigration {
    std::string name;
    std::string checksum;
};

} // namespace

int main() {
    using namespace vmaas;

    std::vector<Migration> migrations;
    std::string seed_path;
    try {
        const std::string directory = config::env("MIGRATIONS_DIR", "/usr/local/share/vmaas/migrations");
        seed_path = config::env("SEED_SQL_PATH");
        migrations = load_migrations(directory);
        if (migrations.empty()) throw std::runtime_error("no migrations found in " + directory);
    } catch (const std::exception& error) {
        log_error("cannot load migrations", error.what());
        return 1;
    }

    try {
        infra::Pool pool(config::require_database_url(), 1);
        auto db = pool.acquire();
        // Schema changes may legitimately take longer than the 15 s a request
        // connection allows, and the advisory lock below must not time out.
        db.exec("SET statement_timeout = 0");
        db.exec("SELECT pg_advisory_lock($1::bigint)", {"508145535347"});

        const bool has_history = !db.exec("SELECT to_regclass('public.schema_migrations')::text").str(0, 0).empty();
        const bool has_schema = !db.exec("SELECT to_regclass('public.orders')::text").str(0, 0).empty();

        db.exec("CREATE TABLE IF NOT EXISTS schema_migrations("
                "version BIGINT PRIMARY KEY,"
                "name VARCHAR(200) NOT NULL,"
                "checksum VARCHAR(64) NOT NULL,"
                "applied_at TIMESTAMPTZ NOT NULL DEFAULT now())");

        // A volume created before this runner existed already carries the schema
        // but no history. Recording the shipped files as applied adopts it in
        // place instead of forcing `docker compose down -v` (data loss).
        if (!has_history && has_schema) {
            for (const auto& migration : migrations)
                db.exec("INSERT INTO schema_migrations(version,name,checksum) VALUES($1::bigint,$2,$3) "
                        "ON CONFLICT (version) DO NOTHING",
                        {std::to_string(migration.version), migration.name, migration.checksum});
            log_warn("existing schema without migration history: recorded " + std::to_string(migrations.size()) +
                     " migrations as applied (baseline)");
        }

        std::map<long long, AppliedMigration> history;
        auto applied = db.exec("SELECT version::text,name,checksum FROM schema_migrations");
        for (int row = 0; row < applied.row_count(); ++row)
            history[std::stoll(applied.str(row, 0))] = {applied.str(row, 1), applied.str(row, 2)};

        int applied_now = 0;
        for (const auto& migration : migrations) {
            const auto known = history.find(migration.version);
            if (known != history.end()) {
                // An edited migration must not be applied on top of a schema that
                // already ran a different version of it.
                if (known->second.checksum != migration.checksum)
                    throw std::runtime_error("migration " + migration.name +
                                             " was already applied with different content");
                continue;
            }
            try {
                db.exec("BEGIN");
                exec_script(db, migration.sql);
                db.exec("INSERT INTO schema_migrations(version,name,checksum) VALUES($1::bigint,$2,$3)",
                        {std::to_string(migration.version), migration.name, migration.checksum});
                db.exec("COMMIT");
            } catch (...) {
                try {
                    db.exec("ROLLBACK");
                } catch (...) {
                }
                throw;
            }
            ++applied_now;
            log_info("applied " + migration.name);
        }

        if (!seed_path.empty()) {
            exec_script(db, read_file(seed_path));
            log_info("demo seed applied");
        }

        log_info(applied_now == 0 ? "database schema is up to date"
                                  : "applied " + std::to_string(applied_now) + " migration(s)");
    } catch (const std::exception& error) {
        log_error("migration run failed", error.what());
        return 1;
    }
    return 0;
}
