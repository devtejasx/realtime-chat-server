#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <pqxx/connection>
#include <queue>
#include <string>

#include "rtc/reliability/circuit_breaker.hpp"

namespace rtc::database {

class ConnectionPool;

// RAII lease over a pooled libpqxx connection.
//
// Acquired from ConnectionPool::acquire(), it returns the underlying
// connection to the pool on destruction. Move-only: ownership of the lease is
// unique. Access the connection through operator-> / get().
class PooledConnection {
  public:
    PooledConnection(ConnectionPool* pool, std::unique_ptr<pqxx::connection> conn) noexcept
        : pool_(pool), conn_(std::move(conn)) {}

    ~PooledConnection();

    PooledConnection(const PooledConnection&) = delete;
    PooledConnection& operator=(const PooledConnection&) = delete;

    PooledConnection(PooledConnection&& other) noexcept
        : pool_(other.pool_), conn_(std::move(other.conn_)) {
        other.pool_ = nullptr;
    }
    PooledConnection& operator=(PooledConnection&& other) noexcept;

    [[nodiscard]] pqxx::connection& get() const noexcept { return *conn_; }
    [[nodiscard]] pqxx::connection* operator->() const noexcept { return conn_.get(); }
    [[nodiscard]] pqxx::connection& operator*() const noexcept { return *conn_; }
    [[nodiscard]] bool valid() const noexcept { return conn_ != nullptr; }

  private:
    void return_to_pool() noexcept;

    ConnectionPool* pool_;
    std::unique_ptr<pqxx::connection> conn_;
};

// A fixed-size, thread-safe pool of PostgreSQL connections.
//
// Connections are created eagerly at construction. acquire() blocks until a
// connection is available (or the timeout elapses). Broken connections are
// transparently replaced when leased, so callers always receive an open
// connection. The pool is non-copyable and outlives every lease it hands out.
//
// libpq only notices that the server hung up when a query fails, so a connection
// that has been idle for a while is probed before it is leased. Servers do hang
// up on idle clients: a restart, a proxy timeout, or a serverless database going
// to sleep. Without the probe each dead connection costs one request, and a
// pool of them is enough consecutive failures to trip the circuit breaker.
class ConnectionPool {
  public:
    static constexpr std::chrono::milliseconds kDefaultProbeAfterIdle{30'000};

    // Builds `size` open connections from `connection_string`. Throws
    // rtc::errors::DatabaseException if the initial connections cannot be made.
    ConnectionPool(std::string connection_string,
                   std::size_t size,
                   std::chrono::milliseconds probe_after_idle = kDefaultProbeAfterIdle);
    ~ConnectionPool();

    ConnectionPool(const ConnectionPool&) = delete;
    ConnectionPool& operator=(const ConnectionPool&) = delete;

    // Leases a connection, blocking until one is free. The returned lease
    // guarantees an open connection. Throws rtc::errors::DatabaseException if a
    // broken connection cannot be replaced; the next call tries again.
    [[nodiscard]] PooledConnection acquire();

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t idle_count();

    // Optional circuit breaker guarding every database operation.
    //
    // Lives on the pool because the pool is the one object every repository
    // already shares, so a single breaker covers the whole database dependency
    // without threading one through ~11 repository constructors.
    //
    // A breaker rather than a retry, deliberately. A breaker never re-executes
    // anything — it only declines to call — so it is safe over reads and writes
    // alike. Blanket-retrying at this seam would silently re-run
    // non-idempotent writes, which is how one INSERT becomes two.
    void set_circuit_breaker(reliability::CircuitBreaker& breaker) noexcept { breaker_ = &breaker; }
    [[nodiscard]] reliability::CircuitBreaker* circuit_breaker() const noexcept { return breaker_; }

  private:
    friend class PooledConnection;

    struct IdleConnection {
        // Null when the last attempt to replace a broken connection failed.
        std::unique_ptr<pqxx::connection> connection;
        std::chrono::steady_clock::time_point since;
    };

    [[nodiscard]] std::unique_ptr<pqxx::connection> make_connection() const;
    void release(std::unique_ptr<pqxx::connection> conn) noexcept;

    std::string connection_string_;
    std::size_t size_;
    std::chrono::milliseconds probe_after_idle_;
    std::mutex mutex_;
    std::condition_variable available_;
    std::queue<IdleConnection> idle_;
    bool shutting_down_ = false;
    reliability::CircuitBreaker* breaker_ = nullptr;
};

}  // namespace rtc::database
