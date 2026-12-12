#include <string>

#include "evently/application.hpp"

namespace evently {
Json AttendanceService::check(const std::string& token, const std::string& session_id,
                              const std::string& credential) {
  return context_.write(token, "CHECK_IN", session_id, [&](const User& actor) {
    context_.requireRole(actor, Role::Checker);
    requireText(credential, "凭证", 200);
    ensure(context_.db.scalar("SELECT COUNT(*) FROM check_authorizations WHERE checker_id=? "
                              "AND session_id=? AND active=1",
                              {actor.id, session_id}) == 1,
           "FORBIDDEN", "没有该场次的检票授权");
    const auto registration = context_.db.one(
        "SELECT * FROM registrations WHERE credential=? "
        "AND session_id=?",
        {credential, session_id});
    ensure(!registration.is_null(), "INVALID_CREDENTIAL", "凭证无效或不属于该场次");
    const auto scope = context_.ticketScope(registration.at("ticket_id"));
    context_.available(scope, false);
    const auto now = context_.clock();
    const auto end = scope.at("check_end").get<Time>();
    ensure(now >= scope.at("check_start").get<Time>() &&
               (context_.policy.include_check_end ? now <= end : now < end),
           "OUTSIDE_CHECK_WINDOW", "当前不在验票时段内");
    if (registration.at("status") == "CHECKED_IN") {
      return Json{{"result", "ALREADY_CHECKED_IN"}, {"registration_id", registration.at("id")}};
    }
    ensure(registration.at("status") == "REGISTERED", "INVALID_STATE", "该报名状态不能验票");
    const auto id = registration.at("id").get<std::string>();
    context_.db.execute("UPDATE registrations SET status='CHECKED_IN',version=version+1 WHERE id=?",
                        {id});
    context_.inject("after_check_state");
    context_.db.execute("INSERT INTO check_ins VALUES(?,?,?)", {id, actor.id, now});
    return Json{{"result", "CHECKED_IN"}, {"registration_id", id}, {"checked_at", now}};
  });
}
}  // namespace evently
