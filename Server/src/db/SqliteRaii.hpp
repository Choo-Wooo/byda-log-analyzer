/**
 * @file SqliteRaii.hpp
 * @brief RAII ownership for sqlite3 handles. No manual close/finalize anywhere.
 */
#pragma once
#include <sqlite3.h>

#include <memory>
#include <stdexcept>
#include <string>

namespace byda {

/// @brief Exception type carrying an sqlite result code and message.
class DbError : public std::runtime_error {
public:
    DbError(int rc, const std::string& what)
        : std::runtime_error("sqlite(" + std::to_string(rc) + "): " + what), _rc(rc) {}
    int code() const noexcept { return _rc; }
private:
    int _rc;
};

/// @brief unique_ptr deleter that closes an sqlite connection.
struct sqlite3_deleter {
    void operator()(sqlite3* p) const noexcept { if (p != nullptr) ::sqlite3_close_v2(p); }
};
/// @brief unique_ptr deleter that finalizes a prepared statement.
struct stmt_deleter {
    void operator()(sqlite3_stmt* p) const noexcept { if (p != nullptr) ::sqlite3_finalize(p); }
};

using db_handle_t   = std::unique_ptr<sqlite3, sqlite3_deleter>;
using stmt_handle_t = std::unique_ptr<sqlite3_stmt, stmt_deleter>;

inline void execOrThrow(sqlite3* db, const char* sql) {
    char* rawMsg = nullptr;                       // owned by sqlite, freed via sqlite3_free
    const int rc = ::sqlite3_exec(db, sql, nullptr, nullptr, &rawMsg);
    if (rc != SQLITE_OK) {
        const std::string msg = (rawMsg != nullptr) ? rawMsg : ::sqlite3_errmsg(db);
        if (rawMsg != nullptr) ::sqlite3_free(rawMsg);
        throw DbError(rc, msg);
    }
}

inline db_handle_t openDatabase(const std::string& path) {
    sqlite3* raw = nullptr;
    const int rc = ::sqlite3_open_v2(
        path.c_str(), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    /**
     * @brief sqlite3_open_v2 can hand back a handle even on failure: take ownership first,
     * check the result code second. Reversing this order leaks the handle.
     */
    db_handle_t db(raw);
    if (rc != SQLITE_OK) {
        throw DbError(rc, (db ? ::sqlite3_errmsg(db.get()) : "out of memory"));
    }
    return db;
}

inline stmt_handle_t prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* raw = nullptr;
    const int rc = ::sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    stmt_handle_t st(raw);
    if (rc != SQLITE_OK) throw DbError(rc, ::sqlite3_errmsg(db));
    return st;
}

/// @brief Scope guard: rolls back unless commit() was called.
class Transaction {
public:
    explicit Transaction(sqlite3* db) : _db(db) { execOrThrow(_db, "BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (!_done && _db != nullptr) {
            ::sqlite3_exec(_db, "ROLLBACK", nullptr, nullptr, nullptr);  // must not throw
        }
    }
    Transaction(const Transaction&)            = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit() { execOrThrow(_db, "COMMIT"); _done = true; }

private:
    sqlite3* _db = nullptr;   // non-owning observer
    bool     _done = false;
};

} // namespace byda
