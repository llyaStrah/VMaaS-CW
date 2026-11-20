#pragma once

#include <libpq-fe.h>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace vmaas::infra {

class DbError : public std::runtime_error {
public:
    explicit DbError(const std::string& message) : std::runtime_error(message) {}
};

// Read-only view over a PGresult. Every value is returned as optional text; the
// callers convert with the typed helpers so that NULL is never confused with "".
class Result {
public:
    Result() = default;
    explicit Result(PGresult* raw);
    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;
    Result(Result&&) noexcept = default;
    Result& operator=(Result&&) noexcept = default;

    int row_count() const { return rows_; }
    int column_count() const { return cols_; }
    bool empty() const { return rows_ == 0; }
    std::string affected_rows() const;

    std::optional<std::string> at(int row, int column) const;
    std::string str(int row, int column, const std::string& fallback = {}) const;
    long long i64(int row, int column, long long fallback = 0) const;
    double number(int row, int column, double fallback = 0) const;
    bool boolean(int row, int column, bool fallback = false) const;

private:
    struct Deleter {
        void operator()(PGresult* result) const { if (result) PQclear(result); }
    };
    std::shared_ptr<PGresult> raw_;
    int rows_{0};
    int cols_{0};
};

class Connection;

// A single connection borrowed from the pool. Returned automatically and never
// shared between threads, which is what makes concurrent request handling safe.
class Connection {
public:
    Connection(PGconn* raw, class Pool* owner);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&& other) noexcept;
    Connection& operator=(Connection&& other) noexcept;

    Result exec(const std::string& sql, const std::vector<std::optional<std::string>>& params = {});
    PGconn* raw() const { return raw_; }
    bool ok() const { return raw_ != nullptr; }

private:
    void release();
    PGconn* raw_{nullptr};
    Pool* owner_{nullptr};
};

class Pool {
public:
    Pool(const std::string& url, int size);
    ~Pool();
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    Connection acquire();
    bool healthy();
    void release(PGconn* connection);

private:
    PGconn* open_connection();

    std::string url_;
    std::mutex mutex_;
    std::condition_variable available_;
    std::deque<PGconn*> idle_;
    int size_;
};

// Runs a unit of work in BEGIN/COMMIT and rolls back on any exception.
class Transaction {
public:
    explicit Transaction(Connection& connection);
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit();

private:
    Connection& connection_;
    bool finished_{false};
};

} // namespace vmaas::infra
