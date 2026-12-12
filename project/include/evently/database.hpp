#ifndef EVENTLY_DATABASE_HPP_
#define EVENTLY_DATABASE_HPP_

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "evently/domain.hpp"
#include "sqlite3.h"

namespace evently {
using Value = std::variant<std::nullptr_t, std::int64_t, std::string, double>;
using Params = std::vector<Value>;

class Statement {
 public:
  Statement(sqlite3* database, const std::string& sql, const Params& params);
  ~Statement();
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;
  bool next();
  Json row() const;

 private:
  sqlite3* database_;
  sqlite3_stmt* statement_ = nullptr;
};

class Database {
 public:
  explicit Database(const std::string& path);
  ~Database();
  Database(const Database&) = delete;
  Database& operator=(const Database&) = delete;
  Json query(const std::string& sql, const Params& params = {});
  Json one(const std::string& sql, const Params& params = {});
  std::int64_t scalar(const std::string& sql, const Params& params = {});
  void execute(const std::string& sql, const Params& params = {});
  void script(const std::string& sql);
  void initialize();

 private:
  sqlite3* database_ = nullptr;
};

class Transaction {
 public:
  explicit Transaction(Database& database, bool write = true);
  ~Transaction();
  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;
  void commit();
  void rollback();

 private:
  Database& database_;
  bool finished_ = false;
};
}  // namespace evently
#endif  // EVENTLY_DATABASE_HPP_
