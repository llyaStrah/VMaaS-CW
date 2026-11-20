#include "db.hpp"

#include <chrono>
#include <iostream>
#include <thread>

namespace vmaas::infra {

Result::Result(PGresult* raw) : raw_(raw, Deleter{}) {
    if (raw_) {
        rows_ = PQntuples(raw_.get());
        cols_ = PQnfields(raw_.get());
    }
}

std::string Result::affected_rows() const {
    if (!raw_) return "0";
    const char* tuples = PQcmdTuples(raw_.get());
    return tuples ? std::string(tuples) : "0";
}

std::optional<std::string> Result::at(int row, int column) const {
    if (!raw_ || row < 0 || row >= rows_ || column < 0 || column >= cols_) return std::nullopt;
    if (PQgetisnull(raw_.get(), row, column)) return std::nullopt;
    return std::string(PQgetvalue(raw_.get(), row, column));
}

std::string Result::str(int row, int column, const std::string& fallback) const {
    const auto value = at(row, column);
    return value ? *value : fallback;
}

long long Result::i64(int row, int column, long long fallback) const {
    const auto value = at(row, column);
    if (!value || value->empty()) return fallback;
    try {
        return std::stoll(*value);
    } catch (...) {
        return fallback;
    }
}

double Result::number(int row, int column, double fallback) const {
    const auto value = at(row, column);
    if (!value || value->empty()) return fallback;
    try {
        return std::stod(*value);
    } catch (...) {
        return fallback;
    }
}

bool Result::boolean(int row, int column, bool fallback) const {
    const auto value = at(row, column);
    if (!value) return fallback;
    return *value == "t" || *value == "true" || *value == "1";
}

Connection::Connection(PGconn* raw, Pool* owner) : raw_(raw), owner_(owner) {}

Connection::~Connection() { release(); }

Connection::Connection(Connection&& other) noexcept : raw_(other.raw_), owner_(other.owner_) {
    other.raw_ = nullptr;
    other.owner_ = nullptr;
}

Connection& Connection::operator=(Connection&& other) noexcept {
    if (this != &other) {
        release();
        raw_ = other.raw_;
        owner_ = other.owner_;
        other.raw_ = nullptr;
        other.owner_ = nullptr;
    }
    return *this;
}

void Connection::release() {
    if (raw_ && owner_) owner_->release(raw_);
    raw_ = nullptr;
    owner_ = nullptr;
}

Result Connection::exec(const std::string& sql, const std::vector<std::optional<std::string>>& params) {
    if (!raw_) throw DbError("database connection is not available");
    std::vector<const char*> values;
    values.reserve(params.size());
    for (const auto& param : params) values.push_back(param ? param->c_str() : nullptr);

    PGresult* raw = PQexecParams(raw_, sql.c_str(), static_cast<int>(values.size()), nullptr,
                                 values.data(), nullptr, nullptr, 0);
    if (!raw) throw DbError(std::string("database error: ") + PQerrorMessage(raw_));
    const ExecStatusType status = PQresultStatus(raw);
    if (status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK) {
        const std::string message = PQresultErrorMessage(raw);
        PQclear(raw);
        throw DbError(message.empty() ? "database query failed" : message);
    }
    return Result(raw);
}

Pool::Pool(const std::string& url, int size) : url_(url), size_(size < 1 ? 1 : size) {
    for (int i = 0; i < size_; ++i) {
        PGconn* connection = open_connection();
        if (!connection) throw DbError("could not open " + std::to_string(size_) + " database connections");
        idle_.push_back(connection);
    }
}

PGconn* Pool::open_connection() {
    PGconn* connection = PQconnectdb(url_.c_str());
    if (!connection || PQstatus(connection) != CONNECTION_OK) {
        std::cerr << "database connection failed: "
                  << (connection ? PQerrorMessage(connection) : "out of memory") << std::endl;
        if (connection) PQfinish(connection);
        return nullptr;
    }
    PQexec(connection, "SET statement_timeout = '15s'");
    PQexec(connection, "SET idle_in_transaction_session_timeout = '20s'");
    return connection;
}

Pool::~Pool() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (PGconn* connection : idle_) PQfinish(connection);
    idle_.clear();
}

Connection Pool::acquire() {
    PGconn* connection = nullptr;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!available_.wait_for(lock, std::chrono::seconds(10), [this] { return !idle_.empty(); }))
            throw DbError("timed out waiting for a database connection");
        connection = idle_.front();
        idle_.pop_front();
    }
    if (PQstatus(connection) != CONNECTION_OK) {
        PQfinish(connection);
        connection = open_connection();
        if (!connection) throw DbError("database connection could not be re-established");
    }
    return Connection(connection, this);
}

void Pool::release(PGconn* connection) {
    if (!connection) return;
    std::lock_guard<std::mutex> lock(mutex_);
    idle_.push_back(connection);
    available_.notify_one();
}

bool Pool::healthy() {
    try {
        auto connection = acquire();
        connection.exec("SELECT 1");
        return true;
    } catch (...) {
        return false;
    }
}

Transaction::Transaction(Connection& connection) : connection_(connection) {
    connection_.exec("BEGIN");
}

Transaction::~Transaction() {
    if (!finished_) {
        try {
            connection_.exec("ROLLBACK");
        } catch (...) {
        }
    }
}

void Transaction::commit() {
    connection_.exec("COMMIT");
    finished_ = true;
}

} // namespace vmaas::infra
