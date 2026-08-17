// RAII ownership for sqlite3 handles. No manual close/finalize anywhere.
#ifndef BYDA_SQLITE_RAII_HPP
#define BYDA_SQLITE_RAII_HPP

#include <sqlite3.h>

#include <memory>
#include <stdexcept>
#include <string>

namespace byda {

class DbError : public std::runtime_error {
public:
    DbError(int rc, const std::string& what)
        : std::runtime_error("sqlite(" + std::to_string(rc) + "): " + what), rc_(rc) {}
    int code() const noexcept { return rc_; }
private:
    int rc_;
};

struct Sqlite3Deleter {
    void operator()(sqlite3* p) const noexcept { if (p != nullptr) ::sqlite3_close_v2(p); }
};
struct StmtDeleter {
    void operator()(sqlite3_stmt* p) const noexcept { if (p != nullptr) ::sqlite3_finalize(p); }
};

using DbHandle   = std::unique_ptr<sqlite3, Sqlite3Deleter>;
using StmtHandle = std::unique_ptr<sqlite3_stmt, StmtDeleter>;

inline void execOrThrow(sqlite3* db, const char* sql) {
    char* rawMsg = nullptr;                       // owned by sqlite, freed via sqlite3_free
    const int rc = ::sqlite3_exec(db, sql, nullptr, nullptr, &rawMsg);
    if (rc != SQLITE_OK) {
        const std::string msg = (rawMsg != nullptr) ? rawMsg : ::sqlite3_errmsg(db);
        if (rawMsg != nullptr) ::sqlite3_free(rawMsg);
        throw DbError(rc, msg);
    }
}

inline DbHandle openDatabase(const std::string& path) {
    sqlite3* raw = nullptr;
    const int rc = ::sqlite3_open_v2(
        path.c_str(), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    // sqlite3_open_v2 can hand back a handle even on failure: take ownership first,
    // check the result code second. Reversing this order leaks the handle.
    DbHandle db(raw);
    if (rc != SQLITE_OK) {
        throw DbError(rc, (db ? ::sqlite3_errmsg(db.get()) : "out of memory"));
    }
    return db;
}

inline StmtHandle prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* raw = nullptr;
    const int rc = ::sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    StmtHandle st(raw);
    if (rc != SQLITE_OK) throw DbError(rc, ::sqlite3_errmsg(db));
    return st;
}

// Scope guard: rolls back unless commit() was called.
class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) { execOrThrow(db_, "BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (!done_ && db_ != nullptr) {
            ::sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);  // must not throw
        }
    }
    Transaction(const Transaction&)            = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit() { execOrThrow(db_, "COMMIT"); done_ = true; }

private:
    sqlite3* db_ = nullptr;   // non-owning observer
    bool     done_ = false;
};

} // namespace byda
#endif
