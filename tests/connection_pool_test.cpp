#include "rtc/database/connection_pool.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <pqxx/nontransaction>
#include <string>

#include "rtc/config/config.hpp"
#include "rtc/errors/exceptions.hpp"
#include "rtc/utils/env.hpp"
#include "rtc/utils/random.hpp"

namespace {

using rtc::database::ConnectionPool;

// How the pool copes with a server that hangs up on it. Needs a real PostgreSQL
// and a role that may create other roles, so it is opt-in like the other database
// tests: set RTC_RUN_DB_TESTS=1.
//
// The pool under test logs in as a throwaway role, which the test can disconnect
// or lock out without touching anybody else's sessions.
class ConnectionPoolDbTest : public ::testing::Test {
  protected:
    void SetUp() override {
        if (rtc::utils::get_env_or("RTC_RUN_DB_TESTS", "0") != "1") {
            GTEST_SKIP() << "Set RTC_RUN_DB_TESTS=1 to run database integration tests";
        }
        auto config = rtc::config::Config::load_from_env();
        try {
            admin_ = std::make_unique<pqxx::connection>(config.database_connection_string());
            role_ = "rtc_pool_test_" + rtc::utils::generate_hex_token(4);
            const std::string password = rtc::utils::generate_hex_token(16);
            run("CREATE ROLE " + role_ + " LOGIN PASSWORD '" + password + "'");
            created_ = true;
            config.db_user = role_;
            config.db_password = password;
        } catch (const std::exception& ex) {
            GTEST_SKIP() << "Cannot create a test role: " << ex.what();
        }
        connection_string_ = config.database_connection_string();
    }

    void TearDown() override {
        if (created_) {
            hang_up();
            run("DROP ROLE " + role_);
        }
    }

    void run(const std::string& sql) {
        pqxx::nontransaction txn(*admin_);
        (void) txn.exec(sql);
    }

    // What the pool sees when the server restarts or drops idle clients.
    void hang_up() {
        run("SELECT pg_terminate_backend(pid, 5000) FROM pg_stat_activity WHERE usename = '" +
            role_ + "'");
    }

    static void query(ConnectionPool& pool) {
        auto lease = pool.acquire();
        pqxx::nontransaction txn(lease.get());
        (void) txn.exec("SELECT 1");
    }

    std::unique_ptr<pqxx::connection> admin_;
    std::string role_;
    std::string connection_string_;
    bool created_ = false;
};

TEST_F(ConnectionPoolDbTest, ReplacesIdleConnectionsTheServerClosed) {
    ConnectionPool pool(connection_string_, 3, std::chrono::milliseconds(0));
    hang_up();

    // Once per connection: no caller may be handed a dead one.
    for (int i = 0; i < 3; ++i) {
        EXPECT_NO_THROW(query(pool)) << "request " << i;
    }
}

TEST_F(ConnectionPoolDbTest, FailedReplacementDoesNotShrinkThePool) {
    ConnectionPool pool(connection_string_, 2, std::chrono::milliseconds(0));
    run("ALTER ROLE " + role_ + " NOLOGIN");
    hang_up();

    // One failure per connection. If each one cost a slot, the pool would now be
    // empty and the next acquire() would block forever.
    for (int i = 0; i < 2; ++i) {
        EXPECT_THROW((void) pool.acquire(), rtc::errors::DatabaseException);
        ASSERT_EQ(pool.idle_count(), 2U) << "attempt " << i << " lost a slot";
    }

    run("ALTER ROLE " + role_ + " LOGIN");
    EXPECT_NO_THROW(query(pool));
    EXPECT_NO_THROW(query(pool));
    EXPECT_EQ(pool.idle_count(), 2U);
}

TEST_F(ConnectionPoolDbTest, DoesNotProbeAConnectionThatWasJustUsed) {
    // The probe is a round trip, so a busy pool must not pay for it. Observed
    // through its absence: a fresh connection that dies unprobed fails its query.
    ConnectionPool pool(connection_string_, 1, std::chrono::hours(1));
    hang_up();
    EXPECT_ANY_THROW(query(pool));
    EXPECT_NO_THROW(query(pool)) << "a connection known to be broken is replaced";
}

}  // namespace
