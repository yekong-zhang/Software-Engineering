#include <string>

#include "evently/application.hpp"

namespace evently {
Json AuthService::insertUser(const std::string& account, const std::string& password) {
  requireText(account, "账号", 80);
  ensure(password.size() >= 8 && password.size() <= 1024, "WEAK_PASSWORD", "密码须为8至1024字节");
  ensure(context_.db.scalar("SELECT COUNT(*) FROM users WHERE account=?", {account}) == 0,
         "ACCOUNT_EXISTS", "账号已存在");
  const auto id = randomId();
  const auto salt = randomId();
  context_.db.execute("INSERT INTO users VALUES(?,?,?,?,?)",
                      {id, account, passwordHash(password, salt), salt, context_.clock()});
  context_.db.execute("INSERT INTO user_roles VALUES(?,'PARTICIPANT')", {id});
  return {{"id", id}, {"account", account}, {"roles", Json::array({"PARTICIPANT"})}};
}
Json AuthService::registerUser(const std::string& account, const std::string& password) {
  Transaction transaction(context_.db);
  const auto result = insertUser(account, password);
  context_.audit(result.at("id"), "REGISTER", result.at("id"), "SUCCESS");
  transaction.commit();
  return result;
}
Json AuthService::bootstrap(const std::string& account, const std::string& password) {
  Transaction transaction(context_.db);
  ensure(context_.db.scalar("SELECT COUNT(*) FROM user_roles WHERE role='ADMIN'") == 0,
         "ALREADY_INITIALIZED", "管理员已存在，禁止再次引导创建");
  auto result = insertUser(account, password);
  context_.db.execute("INSERT INTO user_roles VALUES(?,'ADMIN')",
                      {result.at("id").get<std::string>()});
  result["roles"].push_back("ADMIN");
  context_.audit(result.at("id"), "BOOTSTRAP_ADMIN", result.at("id"), "SUCCESS");
  transaction.commit();
  return result;
}
Json AuthService::login(const std::string& account, const std::string& password) {
  requireText(account, "账号", 80);
  ensure(password.size() <= 1024, "INVALID_INPUT", "密码过长");
  Transaction transaction(context_.db);
  const auto user = context_.db.one("SELECT * FROM users WHERE account=?", {account});
  // Perform a PBKDF2 even for nonexistent users, reducing obvious timing differences.
  const std::string salt =
      user.is_null() ? "unavailable-account-fixed-salt" : user.at("salt").get<std::string>();
  const auto hash = passwordHash(password, salt);
  const bool valid = !user.is_null() && secureEqual(hash, user.at("password_hash"));
  if (!valid) {
    context_.audit("UNAUTHENTICATED", "LOGIN", "", "FAILED");
    transaction.commit();
    throw Error("LOGIN_FAILED", "账号或密码错误");
  }
  const auto token = randomId() + randomId();
  const auto expires = context_.clock() + context_.policy.login_lifetime;
  context_.db.execute("INSERT INTO auth_sessions VALUES(?,?,?)",
                      {sha256(token), user.at("id").get<std::string>(), expires});
  context_.audit(user.at("id"), "LOGIN", user.at("id"), "SUCCESS");
  transaction.commit();
  return {{"token", token},
          {"expires_at", expires},
          {"user_id", user.at("id")},
          {"account", user.at("account")}};
}
void AuthService::logout(const std::string& token) {
  context_.write(token, "LOGOUT", "", [&](const User&) {
    context_.db.execute("DELETE FROM auth_sessions WHERE token_hash=?", {sha256(token)});
  });
}
Json AuthService::me(const std::string& token) {
  const auto actor = context_.authenticate(token);
  Json roles = Json::array();
  for (const auto role : actor.roles) {
    roles.push_back(toString(role));
  }
  return {{"id", actor.id}, {"account", actor.account}, {"roles", roles}};
}
Json AuthService::users(const std::string& token) {
  const auto actor = context_.authenticate(token);
  context_.requireRole(actor, Role::Administrator);
  auto rows = context_.db.query("SELECT id,account,created_at FROM users ORDER BY account");
  for (auto& user : rows) {
    user["roles"] = context_.db.query("SELECT role FROM user_roles WHERE user_id=? ORDER BY role",
                                      {user.at("id").get<std::string>()});
  }
  return rows;
}
void AuthService::assignRole(const std::string& token, const std::string& user_id, Role role) {
  context_.write(token, "ASSIGN_ROLE", user_id, [&](const User& actor) {
    context_.requireRole(actor, Role::Administrator);
    ensure(context_.db.scalar("SELECT COUNT(*) FROM users WHERE id=?", {user_id}) == 1, "NOT_FOUND",
           "用户不存在");
    context_.db.execute("INSERT OR IGNORE INTO user_roles VALUES(?,?)", {user_id, toString(role)});
  });
}
void AuthService::removeRole(const std::string& token, const std::string& user_id, Role role) {
  context_.write(token, "REMOVE_ROLE", user_id, [&](const User& actor) {
    context_.requireRole(actor, Role::Administrator);
    ensure(role != Role::Participant, "INVALID_ROLE", "原型保留注册用户的参与者基础角色");
    ensure(context_.db.scalar("SELECT COUNT(*) FROM users WHERE id=?", {user_id}) == 1, "NOT_FOUND",
           "用户不存在");
    if (role == Role::Administrator &&
        context_.db.scalar("SELECT COUNT(*) FROM user_roles WHERE user_id=? AND role='ADMIN'",
                           {user_id}) != 0) {
      ensure(context_.db.scalar("SELECT COUNT(*) FROM user_roles WHERE role='ADMIN'") > 1,
             "LAST_ADMIN", "不能撤销最后一位管理员");
    }
    context_.db.execute("DELETE FROM user_roles WHERE user_id=? AND role=?",
                        {user_id, toString(role)});
    // Roles are queried for every request, so revocation affects existing login sessions.
  });
}
}  // namespace evently
