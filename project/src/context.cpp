#include <string>
#include <utility>

#include "evently/application.hpp"

namespace evently {
Context::Context(const std::string& path, Clock clock_value, Policy policy_value)
    : db(path), clock(std::move(clock_value)), policy(policy_value) {}

Application::Application(const std::string& path, Clock clock_value, Policy policy_value)
    : context(path, std::move(clock_value), policy_value),
      auth(context),
      catalog(context),
      booking(context),
      attendance(context),
      reporting(context),
      worker(context) {}  // NOLINT(whitespace/indent_namespace)

User Context::authenticate(const std::string& token) {
  ensure(!token.empty(), "UNAUTHENTICATED", "请先登录并提供会话令牌");
  const auto row = db.one(
      "SELECT u.id,u.account FROM auth_sessions a JOIN users u ON "
      "u.id=a.user_id WHERE a.token_hash=? AND a.expires_at>?",
      {sha256(token), clock()});
  ensure(!row.is_null(), "UNAUTHENTICATED", "会话无效或已过期");
  User actor{row.at("id"), row.at("account"), {}};
  for (const auto& role : db.query("SELECT role FROM user_roles WHERE user_id=?", {actor.id})) {
    actor.roles.push_back(parseRole(role.at("role")));
  }
  return actor;
}

void Context::requireRole(const User& actor, Role role) const {
  ensure(actor.has(role), "FORBIDDEN", "当前账号没有所需角色");
}
Json Context::ownEvent(const User& actor, const std::string& id) {
  requireRole(actor, Role::Organizer);
  const auto event = db.one("SELECT * FROM events WHERE id=? AND owner_id=?", {id, actor.id});
  ensure(!event.is_null(), "FORBIDDEN", "没有该活动的管理权限");
  return event;
}

Json Context::ticketScope(const std::string& ticket_id) {
  const auto scope = db.one(
      "SELECT t.*,s.event_id,s.start,s.end,s.signup_start,s.signup_end,s.check_start,s.check_end,"
      "s.cancelled AS session_cancelled,e.status AS event_status,e.owner_id "
      "FROM ticket_types t JOIN sessions s ON s.id=t.session_id "
      "JOIN events e ON e.id=s.event_id WHERE t.id=?",
      {ticket_id});
  ensure(!scope.is_null(), "NOT_FOUND", "票种不存在");
  return scope;
}

std::string Context::eventForObject(const std::string& object_id) {
  const auto row = db.one(
      "SELECT id AS event_id FROM events WHERE id=? UNION ALL "
      "SELECT event_id FROM sessions WHERE id=? UNION ALL "
      "SELECT s.event_id FROM ticket_types t JOIN sessions s ON s.id=t.session_id WHERE t.id=? "
      "UNION ALL SELECT s.event_id FROM registrations r JOIN sessions s ON s.id=r.session_id "
      "WHERE r.id=? UNION ALL SELECT event_id FROM reviews WHERE id=? LIMIT 1",
      {object_id, object_id, object_id, object_id, object_id});
  return row.is_null() ? "" : row.at("event_id").get<std::string>();
}

void Context::audit(const std::string& actor, const std::string& action, const std::string& object,
                    const std::string& result) {
  db.execute("INSERT INTO audit_logs VALUES(?,?,?,?,?,?,?)",
             {randomId(), actor, action, object, eventForObject(object), result, clock()});
}

void Context::emit(const std::string& kind, const std::string& event_id, const Json& recipients,
                   const std::string& content) {
  if (recipients.empty()) {
    return;
  }
  db.execute(
      "INSERT INTO outbox_events(id,event_id,kind,recipients,content,delivery_state,"
      "created_at) VALUES(?,?,?,?,?,'PENDING',?)",
      {randomId(), event_id, kind, recipients.dump(), content, clock()});
}
void Context::inject(const std::string& point) const {
  if (fault) {
    fault(point);
  }
}
std::int64_t Context::occupied(const std::string& ticket_id) {
  return db.scalar(
      "SELECT COUNT(*) FROM registrations WHERE ticket_id=? "
      "AND status IN ('REGISTERED','CHECKED_IN','ABSENT')",
      {ticket_id});
}

void Context::available(const Json& scope, bool signup) {
  ensure(scope.at("event_status") == "PUBLISHED" && scope.at("session_cancelled") == 0 &&
             scope.at("cancelled") == 0,
         "SCOPE_CLOSED", "活动未发布或对应范围已取消");
  if (signup) {
    const auto now = clock();
    const auto start = scope.at("signup_start").get<Time>();
    ensure(policy.include_signup_start ? now >= start : now > start, "NOT_STARTED", "尚未开始报名");
    ensure(now < scope.at("signup_end").get<Time>(), "DEADLINE_REACHED", "已到报名截止时间");
  }
}
Json Context::registration(const std::string& id) {
  const auto row = db.one("SELECT * FROM registrations WHERE id=?", {id});
  ensure(!row.is_null(), "NOT_FOUND", "报名记录不存在");
  return row;
}
Json Context::cached(const User& actor, const std::string& operation, const std::string& key,
                     const std::string& hash) {
  requireText(key, "幂等键", 200);
  const auto saved = db.one(
      "SELECT * FROM idempotency_records "
      "WHERE user_id=? AND operation=? AND key=?",
      {actor.id, operation, key});
  if (saved.is_null()) {
    return nullptr;
  }
  ensure(saved.at("request_hash") == hash, "IDEMPOTENCY_CONFLICT", "同一幂等键不能用于不同请求");
  return registration(saved.at("registration_id"));
}
void Context::remember(const User& actor, const std::string& operation, const std::string& key,
                       const std::string& hash, const std::string& registration_id) {
  db.execute("INSERT INTO idempotency_records VALUES(?,?,?,?,?)",
             {actor.id, operation, key, hash, registration_id});
}

void Context::promote(const std::string& ticket_id) {
  auto scope = ticketScope(ticket_id);
  if (scope.at("event_status") != "PUBLISHED" || scope.at("session_cancelled") != 0 ||
      scope.at("cancelled") != 0 || clock() >= scope.at("signup_end").get<Time>()) {
    return;
  }
  while (occupied(ticket_id) < scope.at("capacity").get<std::int64_t>()) {
    if (clock() >= scope.at("signup_end").get<Time>()) {
      break;
    }
    const auto next = db.one(
        "SELECT * FROM registrations WHERE ticket_id=? AND status='WAITING' "
        "AND active=1 ORDER BY queue_no,id LIMIT 1",
        {ticket_id});
    if (next.is_null()) {
      break;
    }
    db.execute(
        "UPDATE registrations SET status='REGISTERED',credential=?,version=version+1 "
        "WHERE id=? AND status='WAITING' AND active=1",
        {randomId(), next.at("id").get<std::string>()});
    inject("after_promotion");
    emit("PROMOTED", scope.at("event_id"), Json::array({next.at("user_id")}),
         "候补递补成功，请查询本人报名凭证。报名编号：" + next.at("id").get<std::string>());
    audit("SYSTEM", "PROMOTE", next.at("id"), "SUCCESS");
  }
}
}  // namespace evently
