#include <string>

#include "evently/application.hpp"

namespace evently {
Json BookingService::apply(const std::string& token, const std::string& ticket_id,
                           const std::string& name, const std::string& contact,
                           const std::string& key, bool waiting) {
  const std::string operation = waiting ? "JOIN_WAITLIST" : "SIGNUP";
  const auto hash = requestHash({ticket_id, name, contact});
  return context_.write(token, operation, ticket_id, [&](const User& actor) {
    context_.requireRole(actor, Role::Participant);
    const auto saved = context_.cached(actor, operation, key, hash);
    if (!saved.is_null()) {
      return saved;
    }
    requireText(name, "姓名", 100);
    requireText(contact, "联系方式", 200);
    const auto scope = context_.ticketScope(ticket_id);
    context_.available(scope, true);
    const auto session_id = scope.at("session_id").get<std::string>();
    ensure(context_.db.scalar("SELECT COUNT(*) FROM registrations WHERE user_id=? "
                              "AND session_id=? AND active=1",
                              {actor.id, session_id}) == 0,
           "DUPLICATE_SESSION", "同一场次已有有效报名或候补");
    context_.promote(ticket_id);
    const bool full = context_.occupied(ticket_id) >= scope.at("capacity").get<std::int64_t>();
    if (waiting) {
      ensure(full, "NOT_FULL", "票种未满额，请直接报名");
    } else {
      ensure(!full, "SOLD_OUT", "名额已满，可主动选择候补");
      ensure(context_.db.scalar("SELECT COUNT(*) FROM registrations WHERE ticket_id=? "
                                "AND status='WAITING' AND active=1",
                                {ticket_id}) == 0,
             "WAITLIST_PRIORITY", "名额须优先分配给候补队列");
    }
    // Promotion may have spent time waiting on work; use the current clock again.
    context_.available(scope, true);
    const auto id = randomId();
    std::int64_t queue_no = 0;
    if (waiting) {
      context_.db.execute("UPDATE ticket_types SET next_queue_no=next_queue_no+1 WHERE id=?",
                          {ticket_id});
      queue_no =
          context_.db.scalar("SELECT next_queue_no FROM ticket_types WHERE id=?", {ticket_id});
    }
    const Value credential = waiting ? Value(nullptr) : Value(randomId());
    const Value queue = waiting ? Value(queue_no) : Value(nullptr);
    context_.db.execute(
        "INSERT INTO registrations(id,user_id,session_id,ticket_id,name,contact,status,"
        "active,credential,queue_no,created_at) VALUES(?,?,?,?,?,?,?,1,?,?,?)",
        {id, actor.id, session_id, ticket_id, name, contact,
         std::string(waiting ? "WAITING" : "REGISTERED"), credential, queue, context_.clock()});
    context_.inject("after_registration");
    context_.remember(actor, operation, key, hash, id);
    return context_.registration(id);
  });
}
Json BookingService::signup(const std::string& token, const std::string& ticket_id,
                            const std::string& name, const std::string& contact,
                            const std::string& key) {
  return apply(token, ticket_id, name, contact, key, false);
}
Json BookingService::joinWaitlist(const std::string& token, const std::string& ticket_id,
                                  const std::string& name, const std::string& contact,
                                  const std::string& key) {
  return apply(token, ticket_id, name, contact, key, true);
}
Json BookingService::cancel(const std::string& token, const std::string& registration_id,
                            const std::string& key) {
  const auto hash = requestHash({registration_id});
  return context_.write(token, "CANCEL_REGISTRATION", registration_id, [&](const User& actor) {
    context_.requireRole(actor, Role::Participant);
    const auto saved = context_.cached(actor, "CANCEL_REGISTRATION", key, hash);
    if (!saved.is_null()) {
      return saved;
    }
    const auto registration = context_.registration(registration_id);
    ensure(registration.at("user_id") == actor.id, "FORBIDDEN", "只能取消本人报名");
    const auto ticket_id = registration.at("ticket_id").get<std::string>();
    const auto scope = context_.ticketScope(ticket_id);
    // The signup-start boundary is irrelevant to cancellation of an existing record.
    ensure(context_.clock() < scope.at("signup_end").get<Time>(), "DEADLINE_REACHED",
           "报名已截止，不能取消");
    ensure(registration.at("status") == "REGISTERED", "INVALID_STATE", "只能取消已报名记录");
    context_.db.execute(
        "UPDATE registrations SET status='CANCELLED',active=0,credential=NULL,"
        "version=version+1 WHERE id=?",
        {registration_id});
    context_.inject("after_cancel");
    context_.promote(ticket_id);
    context_.remember(actor, "CANCEL_REGISTRATION", key, hash, registration_id);
    return context_.registration(registration_id);
  });
}
Json BookingService::withdraw(const std::string& token, const std::string& registration_id,
                              const std::string& key) {
  const auto hash = requestHash({registration_id});
  return context_.write(token, "WITHDRAW_WAITLIST", registration_id, [&](const User& actor) {
    context_.requireRole(actor, Role::Participant);
    const auto saved = context_.cached(actor, "WITHDRAW_WAITLIST", key, hash);
    if (!saved.is_null()) {
      return saved;
    }
    const auto registration = context_.registration(registration_id);
    ensure(registration.at("user_id") == actor.id, "FORBIDDEN", "只能退出本人的候补");
    const auto scope = context_.ticketScope(registration.at("ticket_id"));
    ensure(context_.clock() < scope.at("signup_end").get<Time>(), "DEADLINE_REACHED",
           "报名已截止，不能退出候补");
    ensure(registration.at("status") == "WAITING" && registration.at("active") == 1,
           "INVALID_STATE", "记录已退出、失效或已经递补，请查询当前结果");
    context_.db.execute(
        "UPDATE registrations SET active=0,withdrawn_at=?,version=version+1 "
        "WHERE id=?",
        {context_.clock(), registration_id});
    context_.remember(actor, "WITHDRAW_WAITLIST", key, hash, registration_id);
    // Preserve the historical WAITING state; no unconfirmed terminal enum is invented.
    return context_.registration(registration_id);
  });
}
Json BookingService::mine(const std::string& token) {
  const auto actor = context_.authenticate(token);
  context_.requireRole(actor, Role::Participant);
  return context_.db.query(
      "SELECT r.*,e.name AS event_name,s.name AS session_name,t.name AS ticket_name,"
      "s.signup_end,s.cancelled AS session_cancelled,t.cancelled AS ticket_cancelled "
      "FROM registrations r JOIN sessions s ON s.id=r.session_id JOIN events e ON e.id=s.event_id "
      "JOIN ticket_types t ON t.id=r.ticket_id WHERE r.user_id=? ORDER BY r.created_at,r.id",
      {actor.id});
}
Json BookingService::credential(const std::string& token, const std::string& registration_id) {
  const auto actor = context_.authenticate(token);
  const auto registration = context_.registration(registration_id);
  ensure(registration.at("user_id") == actor.id, "FORBIDDEN", "只能查看本人的报名和凭证");
  return registration;
}
}  // namespace evently
