#include <set>
#include <string>

#include "evently/application.hpp"

namespace evently {
namespace {
void onlyKeys(const Json& object, const std::set<std::string>& allowed) {
  ensure(object.is_object(), "INVALID_PATCH", "修改内容必须为JSON对象");
  for (const auto& item : object.items()) {
    ensure(allowed.count(item.key()) != 0, "INVALID_PATCH", "不支持的修改字段：" + item.key());
  }
}
std::string field(const Json& value, const std::string& name) {
  return value.at(name).get<std::string>();
}
}  // namespace

Json CatalogService::create(const std::string& token, const std::string& name,
                            const std::string& category, const std::string& description) {
  const auto id = randomId();
  return context_.write(token, "CREATE_EVENT", id, [&](const User& actor) {
    context_.requireRole(actor, Role::Organizer);
    requireText(name, "活动名称");
    requireText(category, "活动类别");
    requireText(description, "活动简介", 5000);
    context_.db.execute(
        "INSERT INTO events(id,owner_id,name,category,description,status) "
        "VALUES(?,?,?,?,?,'DRAFT')",
        {id, actor.id, name, category, description});
    return context_.db.one("SELECT * FROM events WHERE id=?", {id});
  });
}
Json CatalogService::editDraft(const std::string& token, const std::string& event_id,
                               const Json& patch) {
  return context_.write(token, "EDIT_DRAFT", event_id, [&](const User& actor) {
    const auto event = context_.ownEvent(actor, event_id);
    ensure(event.at("status") == "DRAFT" || event.at("status") == "REJECTED", "INVALID_STATE",
           "仅草稿和已驳回活动可以直接编辑");
    applyPatch(event, patch);
    context_.db.execute("UPDATE events SET version=version+1 WHERE id=?", {event_id});
    return context_.db.one("SELECT * FROM events WHERE id=?", {event_id});
  });
}
Json CatalogService::insertSession(const std::string& event_id, const SessionSpec& spec) {
  spec.validate();
  const auto id = randomId();
  context_.db.execute(
      "INSERT INTO sessions(id,event_id,name,city,location,start,end,signup_start,"
      "signup_end,check_start,check_end) VALUES(?,?,?,?,?,?,?,?,?,?,?)",
      {id, event_id, spec.name, spec.city, spec.location, spec.start, spec.end, spec.signup_start,
       spec.signup_end, spec.check_start, spec.check_end});
  return context_.db.one("SELECT * FROM sessions WHERE id=?", {id});
}
Json CatalogService::insertTicket(const std::string& session_id, const TicketSpec& spec) {
  spec.validate();
  const auto id = randomId();
  context_.db.execute(
      "INSERT INTO ticket_types(id,session_id,name,description,capacity) "
      "VALUES(?,?,?,?,?)",
      {id, session_id, spec.name, spec.description, spec.capacity});
  return context_.db.one("SELECT * FROM ticket_types WHERE id=?", {id});
}
Json CatalogService::addSession(const std::string& token, const std::string& event_id,
                                const SessionSpec& spec) {
  return context_.write(token, "ADD_SESSION", event_id, [&](const User& actor) {
    const auto event = context_.ownEvent(actor, event_id);
    ensure(event.at("status") == "DRAFT" || event.at("status") == "REJECTED", "INVALID_STATE",
           "已发布活动须提交变更申请");
    const auto session = insertSession(event_id, spec);
    context_.db.execute("UPDATE events SET version=version+1 WHERE id=?", {event_id});
    return session;
  });
}
Json CatalogService::addTicket(const std::string& token, const std::string& session_id,
                               const TicketSpec& spec) {
  return context_.write(token, "ADD_TICKET", session_id, [&](const User& actor) {
    const auto session = context_.db.one("SELECT * FROM sessions WHERE id=?", {session_id});
    ensure(!session.is_null(), "NOT_FOUND", "场次不存在");
    const auto event = context_.ownEvent(actor, field(session, "event_id"));
    ensure(event.at("status") == "DRAFT" || event.at("status") == "REJECTED", "INVALID_STATE",
           "已发布活动须提交变更申请");
    ensure(session.at("cancelled") == 0, "SCOPE_CLOSED", "场次已取消");
    const auto ticket = insertTicket(session_id, spec);
    context_.db.execute("UPDATE events SET version=version+1 WHERE id=?", {field(event, "id")});
    return ticket;
  });
}
void CatalogService::validateComplete(const std::string& event_id) {
  const auto sessions =
      context_.db.query("SELECT * FROM sessions WHERE event_id=? AND cancelled=0", {event_id});
  ensure(!sessions.empty(), "INCOMPLETE_EVENT", "至少配置一个有效场次");
  for (const auto& session : sessions) {
    SessionSpec::fromJson(session).validate();
    const auto tickets = context_.db.query(
        "SELECT * FROM ticket_types WHERE session_id=? "
        "AND cancelled=0",
        {field(session, "id")});
    ensure(!tickets.empty(), "INCOMPLETE_EVENT", "每个有效场次至少配置一个有效票种");
    for (const auto& ticket : tickets) {
      TicketSpec::fromJson(ticket).validate();
    }
  }
}
Json CatalogService::submit(const std::string& token, const std::string& event_id) {
  return context_.write(token, "SUBMIT_EVENT", event_id, [&](const User& actor) {
    const auto event = context_.ownEvent(actor, event_id);
    ensure(event.at("status") == "DRAFT" || event.at("status") == "REJECTED", "INVALID_STATE",
           "只有草稿或已驳回活动可以提交");
    validateComplete(event_id);
    const auto id = randomId();
    context_.db.execute("INSERT INTO reviews(id,event_id,kind,created_at) VALUES(?,?,'INITIAL',?)",
                        {id, event_id, context_.clock()});
    context_.db.execute("UPDATE events SET status='PENDING',version=version+1 WHERE id=?",
                        {event_id});
    return context_.db.one("SELECT * FROM reviews WHERE id=?", {id});
  });
}

void CatalogService::applyPatch(const Json& event, const Json& patch) {
  onlyKeys(patch, {"name", "category", "description", "sessions"});
  ensure(!patch.empty(), "INVALID_PATCH", "变更内容为空");
  const auto event_id = field(event, "id");
  for (const std::string name : {"name", "category", "description"}) {
    if (!patch.contains(name)) {
      continue;
    }
    const auto value = patch.at(name).get<std::string>();
    requireText(value, name, name == "description" ? 5000 : 200);
    context_.db.execute("UPDATE events SET " + name + "=? WHERE id=?", {value, event_id});
  }
  if (!patch.contains("sessions")) {
    return;
  }
  ensure(patch.at("sessions").is_array(), "INVALID_PATCH", "sessions必须为数组");
  std::set<std::string> seen_sessions;
  for (const auto& session_patch : patch.at("sessions")) {
    onlyKeys(session_patch, {"id", "name", "city", "location", "start", "end", "signup_start",
                             "signup_end", "check_start", "check_end", "tickets"});
    std::string session_id;
    Json session;
    if (session_patch.contains("id")) {
      session_id = field(session_patch, "id");
      ensure(seen_sessions.insert(session_id).second, "INVALID_PATCH", "同一场次重复修改");
      session = context_.db.one("SELECT * FROM sessions WHERE id=? AND event_id=?",
                                {session_id, event_id});
      ensure(!session.is_null(), "FORBIDDEN", "场次不属于该活动");
      ensure(session.at("cancelled") == 0, "SCOPE_CLOSED", "已取消场次不可修改");
      Json proposed = session;
      for (const auto& item : session_patch.items()) {
        if (item.key() != "id" && item.key() != "tickets") {
          proposed[item.key()] = item.value();
        }
      }
      const auto spec = SessionSpec::fromJson(proposed);
      spec.validate();
      if (event.at("status") == "PUBLISHED") {
        if (context_.clock() >= session.at("signup_end").get<Time>()) {
          ensure(spec.signup_end <= session.at("signup_end").get<Time>(), "CANNOT_REOPEN",
                 "已截止的场次不能重新开放报名");
        }
        if (context_.clock() >= session.at("start").get<Time>()) {
          for (const std::string name : {"start", "end", "signup_start", "signup_end",
                                         "check_start", "check_end", "location"}) {
            ensure(proposed.at(name) == session.at(name), "SESSION_STARTED",
                   "已开始场次不能修改时间或地点");
          }
        }
      }
      context_.db.execute(
          "UPDATE sessions SET name=?,city=?,location=?,start=?,end=?,"
          "signup_start=?,signup_end=?,check_start=?,check_end=? WHERE id=?",
          {spec.name, spec.city, spec.location, spec.start, spec.end, spec.signup_start,
           spec.signup_end, spec.check_start, spec.check_end, session_id});
    } else {
      session = insertSession(event_id, SessionSpec::fromJson(session_patch));
      session_id = field(session, "id");
    }
    if (!session_patch.contains("tickets")) {
      continue;
    }
    ensure(session_patch.at("tickets").is_array(), "INVALID_PATCH", "tickets必须为数组");
    std::set<std::string> seen_tickets;
    for (const auto& ticket_patch : session_patch.at("tickets")) {
      onlyKeys(ticket_patch, {"id", "name", "description", "capacity"});
      if (!ticket_patch.contains("id")) {
        insertTicket(session_id, TicketSpec::fromJson(ticket_patch));
        continue;
      }
      const auto ticket_id = field(ticket_patch, "id");
      ensure(seen_tickets.insert(ticket_id).second, "INVALID_PATCH", "同一票种重复修改");
      const auto ticket = context_.db.one("SELECT * FROM ticket_types WHERE id=? AND session_id=?",
                                          {ticket_id, session_id});
      ensure(!ticket.is_null(), "FORBIDDEN", "票种不属于该场次");
      ensure(ticket.at("cancelled") == 0, "SCOPE_CLOSED", "已取消票种不可修改");
      Json proposed = ticket;
      proposed.update(ticket_patch);
      const auto spec = TicketSpec::fromJson(proposed);
      spec.validate();
      ensure(spec.capacity >= context_.occupied(ticket_id), "CAPACITY_BELOW_OCCUPIED",
             "容量不能低于当前占用人数");
      context_.db.execute("UPDATE ticket_types SET name=?,description=?,capacity=? WHERE id=?",
                          {spec.name, spec.description, spec.capacity, ticket_id});
    }
  }
}

Json CatalogService::requestChange(const std::string& token, const std::string& event_id,
                                   const Json& patch) {
  return context_.write(token, "REQUEST_CHANGE", event_id, [&](const User& actor) {
    const auto event = context_.ownEvent(actor, event_id);
    ensure(event.at("status") == "PUBLISHED", "INVALID_STATE", "只对已发布活动提交重要修改");
    ensure(context_.db.scalar("SELECT COUNT(*) FROM reviews WHERE event_id=? AND kind='CHANGE' "
                              "AND decision='PENDING'",
                              {event_id}) == 0,
           "PENDING_CHANGE", "原型同一活动只接受一份待审重要修改");
    // Validate against live data without exposing the proposed version to readers.
    context_.db.execute("SAVEPOINT validate_change");
    try {
      applyPatch(event, patch);
      validateComplete(event_id);
    } catch (...) {
      context_.db.execute("ROLLBACK TO validate_change");
      context_.db.execute("RELEASE validate_change");
      throw;
    }
    context_.db.execute("ROLLBACK TO validate_change");
    context_.db.execute("RELEASE validate_change");
    const auto review_id = randomId();
    const auto id = randomId();
    context_.db.execute("INSERT INTO reviews(id,event_id,kind,created_at) VALUES(?,?,'CHANGE',?)",
                        {review_id, event_id, context_.clock()});
    context_.db.execute(
        "INSERT INTO change_requests VALUES(?,?,?,?,?)",
        {id, event_id, review_id, event.at("version").get<std::int64_t>(), patch.dump()});
    return context_.db.one("SELECT * FROM change_requests WHERE id=?", {id});
  });
}
Json CatalogService::review(const std::string& token, const std::string& review_id, bool approved,
                            const std::string& reason) {
  return context_.write(token, "REVIEW", review_id, [&](const User& actor) {
    context_.requireRole(actor, Role::Administrator);
    const auto review = context_.db.one("SELECT * FROM reviews WHERE id=?", {review_id});
    ensure(!review.is_null(), "NOT_FOUND", "审核记录不存在");
    ensure(review.at("decision") == "PENDING", "INVALID_STATE", "审核已处理");
    if (!approved) {
      requireText(reason, "驳回原因", 2000);
    }
    const auto event_id = field(review, "event_id");
    const auto event = context_.db.one("SELECT * FROM events WHERE id=?", {event_id});
    ensure(event.at("status") != "CANCELLED", "SCOPE_CLOSED", "活动已取消，旧审核不能使其恢复");
    if (review.at("kind") == "INITIAL") {
      ensure(event.at("status") == "PENDING", "INVALID_STATE", "活动不处于首次待审状态");
      if (approved) {
        validateComplete(event_id);
      }
      context_.db.execute("UPDATE events SET status=?,version=version+1 WHERE id=?",
                          {std::string(approved ? "PUBLISHED" : "REJECTED"), event_id});
    } else {
      ensure(event.at("status") == "PUBLISHED", "INVALID_STATE", "活动已不处于发布状态");
      const auto change =
          context_.db.one("SELECT * FROM change_requests WHERE review_id=?", {review_id});
      ensure(!change.is_null(), "NOT_FOUND", "变更申请不存在");
      if (approved) {
        ensure(change.at("base_version") == event.at("version"), "VERSION_CONFLICT",
               "有效版本已变化，请重新核对变更");
        applyPatch(event, Json::parse(field(change, "proposed_snapshot")));
        validateComplete(event_id);
        context_.db.execute("UPDATE events SET version=version+1 WHERE id=?", {event_id});
        const auto tickets = context_.db.query(
            "SELECT t.id FROM ticket_types t JOIN sessions s "
            "ON s.id=t.session_id WHERE s.event_id=?",
            {event_id});
        for (const auto& ticket : tickets) {
          context_.promote(field(ticket, "id"));
        }
        Json recipients = Json::array();
        for (const auto& row : context_.db.query(
                 "SELECT DISTINCT r.user_id FROM registrations r "
                 "JOIN sessions s ON s.id=r.session_id WHERE s.event_id=? AND r.active=1",
                 {event_id})) {
          recipients.push_back(row.at("user_id"));
        }
        context_.emit("CHANGE_APPROVED", event_id, recipients,
                      "活动重要修改已审核生效，请查看最新活动信息。");
      }
    }
    context_.db.execute(
        "UPDATE reviews SET decision=?,reviewer_id=?,reason=?,decided_at=? "
        "WHERE id=?",
        {std::string(approved ? "APPROVED" : "REJECTED"), actor.id, reason, context_.clock(),
         review_id});
    return context_.db.one("SELECT * FROM reviews WHERE id=?", {review_id});
  });
}
Json CatalogService::reviews(const std::string& token) {
  const auto actor = context_.authenticate(token);
  context_.requireRole(actor, Role::Administrator);
  return context_.db.query(
      "SELECT r.*,e.name,e.status AS event_status,c.proposed_snapshot "
      "FROM reviews r JOIN events e ON e.id=r.event_id LEFT JOIN change_requests c "
      "ON c.review_id=r.id ORDER BY r.created_at,r.id");
}
Json CatalogService::changes(const std::string& token, const std::string& event_id) {
  const auto actor = context_.authenticate(token);
  context_.ownEvent(actor, event_id);
  return context_.db.query(
      "SELECT c.*,r.decision,r.reason FROM change_requests c JOIN reviews r "
      "ON r.id=c.review_id WHERE c.event_id=?",
      {event_id});
}
Json CatalogService::search(const std::string& keyword, const std::string& city,
                            const std::string& category, Time from, Time until) {
  ensure(from <= until, "INVALID_TIME", "查询起始时间不能晚于截止时间");
  return context_.db.query(
      "SELECT e.* FROM events e WHERE e.status='PUBLISHED' "
      "AND (?='' OR instr(e.name,?)>0 OR instr(e.description,?)>0) "
      "AND (?='' OR e.category=?) AND EXISTS(SELECT 1 FROM sessions s WHERE s.event_id=e.id "
      "AND s.cancelled=0 AND (?='' OR s.city=?) AND s.start>=? AND s.start<?) ORDER BY e.name,e.id",
      {keyword, keyword, keyword, category, category, city, city, from, until});
}
Json CatalogService::mine(const std::string& token) {
  const auto actor = context_.authenticate(token);
  context_.requireRole(actor, Role::Organizer);
  return context_.db.query("SELECT * FROM events WHERE owner_id=? ORDER BY name,id", {actor.id});
}
Json CatalogService::detail(const std::string& token, const std::string& event_id) {
  Transaction snapshot(context_.db, false);
  const auto event = context_.db.one("SELECT * FROM events WHERE id=?", {event_id});
  ensure(!event.is_null(), "NOT_FOUND", "活动不存在");
  if (event.at("status") != "PUBLISHED") {
    const auto actor = context_.authenticate(token);
    ensure(actor.has(Role::Administrator) ||
               (actor.has(Role::Organizer) && actor.id == event.at("owner_id")),
           "FORBIDDEN", "不能查看非公开活动");
  }
  Json result = event;
  result["sessions"] =
      context_.db.query("SELECT * FROM sessions WHERE event_id=? ORDER BY start,id", {event_id});
  for (auto& session : result["sessions"]) {
    session["tickets"] = context_.db.query(
        "SELECT * FROM ticket_types WHERE session_id=? ORDER BY id", {field(session, "id")});
    for (auto& ticket : session["tickets"]) {
      ticket["occupied"] = context_.occupied(field(ticket, "id"));
      ticket["remaining"] =
          ticket.at("capacity").get<std::int64_t>() - ticket.at("occupied").get<std::int64_t>();
    }
  }
  snapshot.commit();
  return result;
}
Json CatalogService::cancel(const std::string& token, const std::string& kind,
                            const std::string& object_id, const std::string& reason) {
  return context_.write(token, "CANCEL_SCOPE", object_id, [&](const User& actor) {
    requireText(reason, "取消原因", 2000);
    ensure(kind == "event" || kind == "session" || kind == "ticket", "INVALID_INPUT",
           "取消范围必须为event/session/ticket");
    const auto event_id = context_.eventForObject(object_id);
    ensure(!event_id.empty(), "NOT_FOUND", "取消对象不存在");
    if (actor.has(Role::Administrator) && kind == "event") {
      // Administrators may cancel a violating event, not arbitrary participant records.
    } else {
      context_.ownEvent(actor, event_id);
    }
    const std::string table = kind == "event"     ? "events"
                              : kind == "session" ? "sessions"
                                                  : "ticket_types";
    ensure(context_.db.scalar("SELECT COUNT(*) FROM " + table + " WHERE id=?", {object_id}) == 1,
           "NOT_FOUND", "对象与取消范围不匹配");
    const std::string state = kind == "event" ? "status='CANCELLED'" : "cancelled=1";
    const Json result = {{"scope", kind}, {"id", object_id}, {"cancelled", true}};
    if (context_.db.scalar("SELECT COUNT(*) FROM " + table + " WHERE id=? AND " + state,
                           {object_id}) != 0) {
      return result;
    }
    Json affected;
    if (kind == "event") {
      affected = context_.db.query(
          "SELECT t.id FROM ticket_types t JOIN sessions s ON s.id=t.session_id "
          "WHERE s.event_id=?",
          {object_id});
      context_.db.execute(
          "UPDATE events SET status='CANCELLED',cancel_reason=?,version=version+1 "
          "WHERE id=?",
          {reason, object_id});
      context_.db.execute("UPDATE sessions SET cancelled=1,cancel_reason=? WHERE event_id=?",
                          {reason, object_id});
    } else if (kind == "session") {
      affected = context_.db.query("SELECT id FROM ticket_types WHERE session_id=?", {object_id});
      context_.db.execute("UPDATE sessions SET cancelled=1,cancel_reason=? WHERE id=?",
                          {reason, object_id});
    } else {
      affected = Json::array({{{"id", object_id}}});
    }
    Json recipients = Json::array();
    for (const auto& ticket : affected) {
      const auto id = field(ticket, "id");
      for (const auto& row : context_.db.query("SELECT DISTINCT user_id FROM registrations "
                                               "WHERE ticket_id=? AND active=1",
                                               {id})) {
        recipients.push_back(row.at("user_id"));
      }
      context_.db.execute("UPDATE ticket_types SET cancelled=1,cancel_reason=? WHERE id=?",
                          {reason, id});
      context_.db.execute(
          "UPDATE registrations SET status='EVENT_CANCELLED',active=0,credential=NULL,"
          "version=version+1 WHERE ticket_id=? AND (status='REGISTERED' OR (status='WAITING' AND "
          "active=1))",
          {id});
    }
    context_.inject("after_scope_cancel");
    context_.emit("SCOPE_CANCELLED", event_id, recipients, "活动范围已取消。原因：" + reason);
    return result;
  });
}
void CatalogService::authorize(const std::string& token, const std::string& session_id,
                               const std::string& checker_id, bool active) {
  context_.write(token, "AUTHORIZE_CHECKER", session_id, [&](const User& actor) {
    const auto session = context_.db.one("SELECT * FROM sessions WHERE id=?", {session_id});
    ensure(!session.is_null(), "NOT_FOUND", "场次不存在");
    context_.ownEvent(actor, field(session, "event_id"));
    ensure(context_.db.scalar("SELECT COUNT(*) FROM user_roles WHERE user_id=? AND role='CHECKER'",
                              {checker_id}) == 1,
           "INVALID_CHECKER", "目标用户没有检票人员角色");
    context_.db.execute(
        "INSERT INTO check_authorizations VALUES(?,?,?) "
        "ON CONFLICT(checker_id,session_id) DO UPDATE SET active=excluded.active",
        {checker_id, session_id, static_cast<std::int64_t>(active ? 1 : 0)});
  });
}
}  // namespace evently
