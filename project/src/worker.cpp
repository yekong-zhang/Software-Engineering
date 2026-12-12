#include <string>

#include "evently/application.hpp"

namespace evently {
Json WorkerService::run(const std::string& token) {
  return context_.write(token, "RUN_JOBS", "", [&](const User& actor) {
    context_.requireRole(actor, Role::Administrator);
    const auto now = context_.clock();
    const auto expiring = context_.db.query(
        "SELECT r.id FROM registrations r JOIN sessions s "
        "ON s.id=r.session_id WHERE r.status='WAITING' AND r.active=1 AND s.signup_end<=?",
        {now});
    for (const auto& row : expiring) {
      const auto id = row.at("id").get<std::string>();
      context_.db.execute(
          "UPDATE registrations SET status='WAITLIST_EXPIRED',active=0,"
          "version=version+1 WHERE id=?",
          {id});
      context_.audit("SYSTEM", "EXPIRE_WAITLIST", id, "SUCCESS");
    }
    const auto absent = context_.db.query(
        "SELECT r.id FROM registrations r JOIN sessions s "
        "ON s.id=r.session_id JOIN ticket_types t ON t.id=r.ticket_id JOIN events e ON "
        "e.id=s.event_id "
        "WHERE r.status='REGISTERED' AND s.end<=? AND s.cancelled=0 AND t.cancelled=0 "
        "AND e.status='PUBLISHED'",
        {now});
    for (const auto& row : absent) {
      const auto id = row.at("id").get<std::string>();
      context_.db.execute("UPDATE registrations SET status='ABSENT',version=version+1 WHERE id=?",
                          {id});
      context_.audit("SYSTEM", "MARK_ABSENT", id, "SUCCESS");
    }
    const auto candidates = context_.db.query(
        "SELECT DISTINCT ticket_id FROM registrations "
        "WHERE status='WAITING' AND active=1");
    for (const auto& ticket : candidates) {
      context_.promote(ticket.at("ticket_id"));
    }
    context_.inject("after_jobs");
    return Json{{"expired", expiring.size()}, {"absent", absent.size()}};
  });
}
Json WorkerService::dispatch(const std::string& token) {
  // Each event is its own transaction: a failure cannot undo unrelated deliveries or business.
  const auto actor = context_.authenticate(token);
  context_.requireRole(actor, Role::Administrator);
  const auto rows = context_.db.query(
      "SELECT id FROM outbox_events WHERE delivery_state='PENDING' "
      "ORDER BY created_at,id");
  std::int64_t delivered = 0;
  std::int64_t failed = 0;
  for (const auto& row : rows) {
    const auto id = row.at("id").get<std::string>();
    try {
      context_.write(token, "DELIVER_NOTIFICATION", id, [&](const User& current_actor) {
        context_.requireRole(current_actor, Role::Administrator);
        const auto event = context_.db.one(
            "SELECT * FROM outbox_events WHERE id=? "
            "AND delivery_state='PENDING'",
            {id});
        if (event.is_null()) {
          return;
        }
        const auto recipients = Json::parse(event.at("recipients").get<std::string>());
        for (const auto& user : recipients) {
          context_.db.execute("INSERT OR IGNORE INTO notifications VALUES(?,?,?,?,?)",
                              {randomId(), id, user.get<std::string>(),
                               event.at("content").get<std::string>(), context_.clock()});
        }
        context_.inject("notification_delivery");
        context_.db.execute(
            "UPDATE outbox_events SET delivery_state='DELIVERED',attempts=attempts+1 "
            "WHERE id=?",
            {id});
      });
      ++delivered;
    } catch (const std::exception&) {
      ++failed;
      Transaction transaction(context_.db);
      context_.db.execute(
          "UPDATE outbox_events SET attempts=attempts+1 WHERE id=? "
          "AND delivery_state='PENDING'",
          {id});
      transaction.commit();
    }
  }
  return {{"delivered", delivered}, {"failed", failed}};
}
}  // namespace evently
