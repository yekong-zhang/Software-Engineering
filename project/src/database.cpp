#include "evently/database.hpp"

#include <filesystem>
#include <string>
#include <type_traits>

namespace evently {
namespace {
void databaseError(sqlite3* database, int result) {
  if (result == SQLITE_OK || result == SQLITE_ROW || result == SQLITE_DONE) {
    return;
  }
  const int code = sqlite3_extended_errcode(database);
  const std::string message = sqlite3_errmsg(database);
  if ((code & 255) == SQLITE_CONSTRAINT) {
    throw Error("CONSTRAINT", message);
  }
  if ((code & 255) == SQLITE_BUSY || (code & 255) == SQLITE_LOCKED) {
    throw Error("BUSY", "数据库忙，请重试原请求，不要更换幂等键");
  }
  throw Error("DATABASE", message);
}
}  // namespace

Statement::Statement(sqlite3* database, const std::string& sql, const Params& params)
    : database_(database) {
  databaseError(database_, sqlite3_prepare_v2(database_, sql.c_str(), -1, &statement_, nullptr));
  try {
    ensure(sqlite3_bind_parameter_count(statement_) == static_cast<int>(params.size()), "INTERNAL",
           "SQL参数数量不一致");
    for (std::size_t i = 0; i < params.size(); ++i) {
      const int index = static_cast<int>(i + 1);
      const int result = std::visit(
          [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, std::nullptr_t>) {
              return sqlite3_bind_null(statement_, index);
            } else if constexpr (std::is_same_v<T, std::string>) {
              return sqlite3_bind_text(statement_, index, value.data(),
                                       static_cast<int>(value.size()), SQLITE_TRANSIENT);
            } else if constexpr (std::is_same_v<T, double>) {
              return sqlite3_bind_double(statement_, index, value);
            } else {
              return sqlite3_bind_int64(statement_, index, value);
            }
          },
          params[i]);
      databaseError(database_, result);
    }
  } catch (...) {
    sqlite3_finalize(statement_);
    statement_ = nullptr;
    throw;
  }
}
Statement::~Statement() { sqlite3_finalize(statement_); }
bool Statement::next() {
  const int result = sqlite3_step(statement_);
  databaseError(database_, result);
  return result == SQLITE_ROW;
}
Json Statement::row() const {
  Json row = Json::object();
  for (int i = 0; i < sqlite3_column_count(statement_); ++i) {
    const std::string name = sqlite3_column_name(statement_, i);
    switch (sqlite3_column_type(statement_, i)) {
      case SQLITE_INTEGER:
        row[name] = sqlite3_column_int64(statement_, i);
        break;
      case SQLITE_FLOAT:
        row[name] = sqlite3_column_double(statement_, i);
        break;
      case SQLITE_NULL:
        row[name] = nullptr;
        break;
      default: {
        const auto* text = sqlite3_column_text(statement_, i);
        row[name] = std::string(reinterpret_cast<const char*>(text),
                                static_cast<std::size_t>(sqlite3_column_bytes(statement_, i)));
        break;
      }
    }
  }
  return row;
}
Database::Database(const std::string& path) {
  ensure(path != ":memory:", "INVALID_DATABASE", "请使用文件数据库以保证持久性");
  const auto parent = std::filesystem::path(path).parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent);
  }
  const int result =
      sqlite3_open_v2(path.c_str(), &database_,
                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
  if (result != SQLITE_OK) {
    const std::string message = database_ ? sqlite3_errmsg(database_) : "无法打开数据库";
    sqlite3_close(database_);
    database_ = nullptr;
    throw Error("DATABASE", message);
  }
  try {
    sqlite3_busy_timeout(database_, 10000);
    script("PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;");
    initialize();
  } catch (...) {
    sqlite3_close(database_);
    database_ = nullptr;
    throw;
  }
}
Database::~Database() { sqlite3_close(database_); }
Json Database::query(const std::string& sql, const Params& params) {
  Statement statement(database_, sql, params);
  Json rows = Json::array();
  while (statement.next()) {
    rows.push_back(statement.row());
  }
  return rows;
}
Json Database::one(const std::string& sql, const Params& params) {
  Statement statement(database_, sql, params);
  return statement.next() ? statement.row() : Json();
}
std::int64_t Database::scalar(const std::string& sql, const Params& params) {
  const auto row = one(sql, params);
  return row.is_null() || row.empty() || row.begin().value().is_null()
             ? 0
             : row.begin().value().get<std::int64_t>();
}
void Database::execute(const std::string& sql, const Params& params) {
  Statement statement(database_, sql, params);
  while (statement.next()) {
  }
}
void Database::script(const std::string& sql) {
  char* message = nullptr;
  const int result = sqlite3_exec(database_, sql.c_str(), nullptr, nullptr, &message);
  const std::string detail = message ? message : "";
  sqlite3_free(message);
  if (result != SQLITE_OK) {
    throw Error("DATABASE", detail);
  }
}
void Database::initialize() {
  Transaction transaction(*this);
  const auto version = scalar("PRAGMA user_version");
  ensure(version <= 1, "SCHEMA_VERSION", "数据库版本高于程序支持版本");
  if (version == 0) {
    script(R"SQL(
CREATE TABLE users(id TEXT PRIMARY KEY, account TEXT NOT NULL UNIQUE,
 password_hash TEXT NOT NULL, salt TEXT NOT NULL, created_at INTEGER NOT NULL);
CREATE TABLE user_roles(user_id TEXT NOT NULL REFERENCES users(id), role TEXT NOT NULL
 CHECK(role IN ('PARTICIPANT','ORGANIZER','CHECKER','ADMIN')), PRIMARY KEY(user_id,role));
CREATE TABLE auth_sessions(token_hash TEXT PRIMARY KEY, user_id TEXT NOT NULL REFERENCES users(id),
 expires_at INTEGER NOT NULL);
CREATE TABLE events(id TEXT PRIMARY KEY, owner_id TEXT NOT NULL REFERENCES users(id),
 name TEXT NOT NULL, category TEXT NOT NULL, description TEXT NOT NULL,
 status TEXT NOT NULL CHECK(status IN ('DRAFT','PENDING','REJECTED','PUBLISHED','CANCELLED','ENDED')),
 version INTEGER NOT NULL DEFAULT 0, cancel_reason TEXT NOT NULL DEFAULT '');
CREATE TABLE sessions(id TEXT PRIMARY KEY, event_id TEXT NOT NULL REFERENCES events(id),
 name TEXT NOT NULL, city TEXT NOT NULL, location TEXT NOT NULL, start INTEGER NOT NULL,
 end INTEGER NOT NULL, signup_start INTEGER NOT NULL, signup_end INTEGER NOT NULL,
 check_start INTEGER NOT NULL, check_end INTEGER NOT NULL, cancelled INTEGER NOT NULL DEFAULT 0,
 cancel_reason TEXT NOT NULL DEFAULT '', CHECK(start<end), CHECK(signup_start<signup_end),
 CHECK(signup_end<=check_start), CHECK(check_start<check_end), CHECK(check_end<=end));
CREATE TABLE ticket_types(id TEXT PRIMARY KEY, session_id TEXT NOT NULL REFERENCES sessions(id),
 name TEXT NOT NULL, description TEXT NOT NULL, capacity INTEGER NOT NULL CHECK(capacity>0),
 next_queue_no INTEGER NOT NULL DEFAULT 0, cancelled INTEGER NOT NULL DEFAULT 0,
 cancel_reason TEXT NOT NULL DEFAULT '', UNIQUE(id,session_id));
CREATE TABLE registrations(id TEXT PRIMARY KEY, user_id TEXT NOT NULL REFERENCES users(id),
 session_id TEXT NOT NULL REFERENCES sessions(id), ticket_id TEXT NOT NULL,
 name TEXT NOT NULL, contact TEXT NOT NULL, status TEXT NOT NULL CHECK(status IN
 ('REGISTERED','WAITING','CANCELLED','CHECKED_IN','ABSENT','EVENT_CANCELLED','WAITLIST_EXPIRED')),
 active INTEGER NOT NULL CHECK(active IN (0,1)), credential TEXT UNIQUE, queue_no INTEGER,
 withdrawn_at INTEGER, created_at INTEGER NOT NULL, version INTEGER NOT NULL DEFAULT 0,
 FOREIGN KEY(ticket_id,session_id) REFERENCES ticket_types(id,session_id));
CREATE UNIQUE INDEX active_registration ON registrations(user_id,session_id) WHERE active=1;
CREATE INDEX waitlist_order ON registrations(ticket_id,queue_no) WHERE status='WAITING' AND active=1;
CREATE INDEX registration_status ON registrations(ticket_id,status);
CREATE TABLE check_ins(registration_id TEXT PRIMARY KEY REFERENCES registrations(id),
 checker_id TEXT NOT NULL REFERENCES users(id), checked_at INTEGER NOT NULL);
CREATE TABLE check_authorizations(checker_id TEXT NOT NULL REFERENCES users(id),
 session_id TEXT NOT NULL REFERENCES sessions(id), active INTEGER NOT NULL,
 PRIMARY KEY(checker_id,session_id));
CREATE TABLE reviews(id TEXT PRIMARY KEY, event_id TEXT NOT NULL REFERENCES events(id),
 kind TEXT NOT NULL, decision TEXT NOT NULL DEFAULT 'PENDING', reviewer_id TEXT REFERENCES users(id),
 reason TEXT NOT NULL DEFAULT '', created_at INTEGER NOT NULL, decided_at INTEGER);
CREATE TABLE change_requests(id TEXT PRIMARY KEY, event_id TEXT NOT NULL REFERENCES events(id),
 review_id TEXT NOT NULL UNIQUE REFERENCES reviews(id), base_version INTEGER NOT NULL,
 proposed_snapshot TEXT NOT NULL);
CREATE UNIQUE INDEX one_pending_review ON reviews(event_id,kind) WHERE decision='PENDING';
CREATE TABLE idempotency_records(user_id TEXT NOT NULL REFERENCES users(id), operation TEXT NOT NULL,
 key TEXT NOT NULL, request_hash TEXT NOT NULL, registration_id TEXT NOT NULL REFERENCES registrations(id),
 PRIMARY KEY(user_id,operation,key));
CREATE TABLE outbox_events(id TEXT PRIMARY KEY, event_id TEXT NOT NULL REFERENCES events(id),
 kind TEXT NOT NULL, recipients TEXT NOT NULL, content TEXT NOT NULL, delivery_state TEXT NOT NULL,
 attempts INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL);
CREATE TABLE notifications(id TEXT PRIMARY KEY, business_event_id TEXT NOT NULL REFERENCES outbox_events(id),
 recipient_id TEXT NOT NULL REFERENCES users(id), content TEXT NOT NULL, created_at INTEGER NOT NULL,
 UNIQUE(business_event_id,recipient_id));
CREATE TABLE audit_logs(id TEXT PRIMARY KEY, actor TEXT NOT NULL, action TEXT NOT NULL,
 object_id TEXT NOT NULL, event_id TEXT, result TEXT NOT NULL, occurred_at INTEGER NOT NULL);
CREATE INDEX audit_filter ON audit_logs(occurred_at,actor,action);
CREATE INDEX session_search ON sessions(city,start,event_id);
CREATE INDEX event_search ON events(status,category);
PRAGMA user_version=1;
)SQL");
  }
  transaction.commit();
}
Transaction::Transaction(Database& database, bool write) : database_(database) {
  database_.execute(write ? "BEGIN IMMEDIATE" : "BEGIN");
}
Transaction::~Transaction() {
  if (!finished_) {
    try {
      database_.execute("ROLLBACK");
    } catch (const std::exception&) {
    }
  }
}
void Transaction::commit() {
  database_.execute("COMMIT");
  finished_ = true;
}
void Transaction::rollback() {
  if (!finished_) {
    database_.execute("ROLLBACK");
    finished_ = true;
  }
}
}  // namespace evently
