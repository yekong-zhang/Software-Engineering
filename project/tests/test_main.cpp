#include <atomic>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "evently/application.hpp"

namespace evently {
namespace {
std::size_t assertions = 0;
void check(bool condition, const std::string& expression, int line) {
  ++assertions;
  if (!condition) {
    throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
  }
}
#define VERIFY(expression) check((expression), #expression, __LINE__)

template <typename Function>
void rejects(const std::string& code, Function&& function) {
  try {
    function();
  } catch (const Error& error) {
    VERIFY(error.code() == code);
    return;
  }
  throw std::runtime_error("expected error: " + code);
}
std::string id(const Json& row) { return row.at("id").get<std::string>(); }
std::string token(const Json& row) { return row.at("token").get<std::string>(); }

struct Fixture {
  std::filesystem::path directory =
      std::filesystem::temp_directory_path() / ("evently-" + randomId());
  std::string path = (directory / "test.db").string();
  Time now = 2000000000;
  Application app{path, [this] { return now; }, Policy{1000000000, true, false}};
  std::string admin_id;
  std::string organizer_id;
  std::string checker_id;
  std::string alice_id;
  std::string bob_id;
  std::string carol_id;
  std::string admin;
  std::string organizer;
  std::string checker;
  std::string alice;
  std::string bob;
  std::string carol;
  std::string event;
  std::string session;
  std::string ticket;
  std::string ticket2;
  SessionSpec spec{"下午场",  "南京",    "文化中心", now + 200, now + 400,
                   now - 100, now + 100, now + 150,  now + 350};
  Fixture() {
    admin_id = id(app.auth.bootstrap("admin", "StrongPass!1"));
    organizer_id = id(app.auth.registerUser("organizer", "StrongPass!1"));
    checker_id = id(app.auth.registerUser("checker", "StrongPass!1"));
    alice_id = id(app.auth.registerUser("alice", "StrongPass!1"));
    bob_id = id(app.auth.registerUser("bob", "StrongPass!1"));
    carol_id = id(app.auth.registerUser("carol", "StrongPass!1"));
    admin = token(app.auth.login("admin", "StrongPass!1"));
    app.auth.assignRole(admin, organizer_id, Role::Organizer);
    app.auth.assignRole(admin, checker_id, Role::Checker);
    organizer = token(app.auth.login("organizer", "StrongPass!1"));
    checker = token(app.auth.login("checker", "StrongPass!1"));
    alice = token(app.auth.login("alice", "StrongPass!1"));
    bob = token(app.auth.login("bob", "StrongPass!1"));
    carol = token(app.auth.login("carol", "StrongPass!1"));
  }
  ~Fixture() {
    // Linux permits removing open files. Windows cleanup occurs after process exit if locked.
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }
  void publish(std::int64_t capacity = 1) {
    event = id(app.catalog.create(organizer, "城市空间", "讲座", "主题分享"));
    session = id(app.catalog.addSession(organizer, event, spec));
    ticket = id(app.catalog.addTicket(organizer, session, {"普通票", "普通入场", capacity}));
    ticket2 = id(app.catalog.addTicket(organizer, session, {"嘉宾票", "专题交流", 1}));
    const auto review = app.catalog.submit(organizer, event);
    app.catalog.review(admin, id(review), true, "通过");
    app.catalog.authorize(organizer, session, checker_id, true);
  }
  Json signup(const std::string& user, const std::string& key = "signup") {
    return app.booking.signup(user, ticket, "测试姓名", "test@example.invalid", key);
  }
  Json wait(const std::string& user, const std::string& key = "wait") {
    return app.booking.joinWaitlist(user, ticket, "测试候补", "wait@example.invalid", key);
  }
  Json patchCapacity(std::int64_t capacity) {
    return {
        {"sessions",
         Json::array({{{"id", session},
                       {"tickets", Json::array({{{"id", ticket}, {"capacity", capacity}}})}}})}};
  }
  Json change(const Json& patch) { return app.catalog.requestChange(organizer, event, patch); }
  void approve(const Json& change) {
    app.catalog.review(admin, change.at("review_id"), true, "通过");
  }
};

void testRoleRemovalTarget() {
  Fixture f;
  f.app.auth.removeRole(f.admin, f.alice_id, Role::Administrator);

  rejects("LAST_ADMIN", [&] { f.app.auth.removeRole(f.admin, f.admin_id, Role::Administrator); });
}

void testMissingRoleTarget() {
  Fixture f;
  rejects("NOT_FOUND", [&] { f.app.auth.removeRole(f.admin, "missing", Role::Checker); });
}

void testRepeatCancellation() {
  Fixture f;
  f.publish();
  const auto reg = f.signup(f.alice);
  f.now += 150;
  f.app.attendance.check(f.checker, f.session, reg.at("credential"));
  f.app.catalog.cancel(f.organizer, "ticket", f.ticket, "第一次取消");
  f.app.catalog.cancel(f.organizer, "ticket", f.ticket, "重试");
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM outbox_events "
                                "WHERE kind='SCOPE_CANCELLED'") == 1);
  VERIFY(f.app.context.db.one("SELECT cancel_reason FROM ticket_types WHERE id=?", {f.ticket})
             .at("cancel_reason") == "第一次取消");
}

void testPromotionToAttendance() {
  Fixture f;
  f.publish();
  const auto alice = f.signup(f.alice);
  const auto bob = f.wait(f.bob);
  f.app.booking.cancel(f.alice, id(alice), "integration-cancel");
  const auto promoted = f.app.booking.credential(f.bob, id(bob));
  VERIFY(promoted.at("status") == "REGISTERED");
  VERIFY(f.app.worker.dispatch(f.admin).at("delivered") == 1);
  VERIFY(f.app.reporting.notifications(f.bob).size() == 1);
  f.now += 150;
  VERIFY(f.app.attendance.check(f.checker, f.session, promoted.at("credential")).at("result") ==
         "CHECKED_IN");
  for (const auto& row : f.app.reporting.statistics(f.organizer, f.event)) {
    if (row.at("id") == f.ticket) VERIFY(row.at("check_in_rate").is_null());
  }
  f.now = f.spec.end;
  f.app.worker.run(f.admin);
  const auto stats = f.app.reporting.statistics(f.organizer, f.event);
  bool found = false;
  for (const auto& row : stats) {
    if (row.at("id") == f.ticket) {
      VERIFY(row.at("check_in_rate") == 1.0);
      found = true;
    }
  }
  VERIFY(found);
}

void testTimeAndValidation() {
  VERIFY(parseTime("2026-12-01T09:00:00+08:00") == parseTime("2026-12-01T01:00:00Z"));
  VERIFY(formatTime(parseTime("2024-02-29T00:00:00Z")) == "2024-02-29T00:00:00Z");
  rejects("INVALID_TIME", [] { parseTime("2026-02-29T00:00:00Z"); });
  rejects("INVALID_TIME", [] { parseTime("2026-12-01T09:00:00"); });
  rejects("INVALID_TIME", [] { parseTime("2026-12-01T09:00:00+14:30"); });
  rejects("INVALID_CAPACITY", [] { TicketSpec{"票", "说明", 0}.validate(); });
  SessionSpec invalid{"场", "南京", "地点", 100, 300, 0, 200, 150, 250};
  rejects("INVALID_TIME", [&] { invalid.validate(); });
}

void testAuthenticationAndRoles() {
  Fixture f;
  rejects("ACCOUNT_EXISTS", [&] { f.app.auth.registerUser("alice", "StrongPass!1"); });
  rejects("WEAK_PASSWORD", [&] { f.app.auth.registerUser("weak", "123"); });
  rejects("ALREADY_INITIALIZED", [&] { f.app.auth.bootstrap("evil", "StrongPass!1"); });
  rejects("LOGIN_FAILED", [&] { f.app.auth.login("alice", "wrong-pass"); });
  rejects("LOGIN_FAILED", [&] { f.app.auth.login("absent", "StrongPass!1"); });
  rejects("FORBIDDEN", [&] { f.app.auth.assignRole(f.alice, f.alice_id, Role::Administrator); });
  rejects("LAST_ADMIN", [&] { f.app.auth.removeRole(f.admin, f.admin_id, Role::Administrator); });
  VERIFY(f.app.auth.me(f.alice).at("roles") == Json::array({"PARTICIPANT"}));
  f.app.auth.assignRole(f.admin, f.alice_id, Role::Organizer);
  VERIFY(f.app.auth.me(f.alice).at("roles").size() == 2);
  f.app.auth.removeRole(f.admin, f.alice_id, Role::Organizer);
  VERIFY(f.app.auth.me(f.alice).at("roles").size() == 1);
  f.app.auth.logout(f.alice);
  rejects("UNAUTHENTICATED", [&] { f.app.auth.me(f.alice); });
  VERIFY(f.app.auth.users(f.admin).size() == 6);
}

void testDraftReviewAndOwnership() {
  Fixture f;
  const auto draft = f.app.catalog.create(f.organizer, "活动", "展览", "介绍");
  rejects("INCOMPLETE_EVENT", [&] { f.app.catalog.submit(f.organizer, id(draft)); });
  rejects("FORBIDDEN", [&] { f.app.catalog.detail(f.alice, id(draft)); });
  f.app.auth.assignRole(f.admin, f.bob_id, Role::Organizer);
  rejects("FORBIDDEN", [&] { f.app.catalog.editDraft(f.bob, id(draft), {{"name", "盗改"}}); });
  const auto session = f.app.catalog.addSession(f.organizer, id(draft), f.spec);
  rejects("INCOMPLETE_EVENT", [&] { f.app.catalog.submit(f.organizer, id(draft)); });
  const auto ticket = f.app.catalog.addTicket(f.organizer, id(session), {"普通票", "说明", 1});
  const auto first = f.app.catalog.submit(f.organizer, id(draft));
  rejects("SCOPE_CLOSED", [&] { f.app.booking.signup(f.alice, id(ticket), "A", "C", "x"); });
  rejects("INVALID_INPUT", [&] { f.app.catalog.review(f.admin, id(first), false, ""); });
  f.app.catalog.review(f.admin, id(first), false, "补充介绍");
  f.app.catalog.editDraft(f.organizer, id(draft), {{"description", "已补充"}});
  const auto second = f.app.catalog.submit(f.organizer, id(draft));
  f.app.catalog.review(f.admin, id(second), true, "通过");
  VERIFY(f.app.catalog.detail("", id(draft)).at("status") == "PUBLISHED");
  rejects("INVALID_STATE",
          [&] { f.app.catalog.editDraft(f.organizer, id(draft), {{"name", "直接改"}}); });
}

void testSearchCombination() {
  Fixture f;
  f.publish();
  VERIFY(f.app.catalog.search("城市", "南京", "讲座", 0, f.now + 1000).size() == 1);
  VERIFY(f.app.catalog.search("城市", "上海", "讲座", 0, f.now + 1000).empty());
  VERIFY(f.app.catalog.search("不存在", "", "", 0, f.now + 1000).empty());
  VERIFY(f.app.catalog.search("", "", "", f.now + 300, f.now + 1000).empty());
  VERIFY(f.app.catalog.search("%' OR 1=1 --", "", "", 0, f.now + 1000).empty());
  rejects("INVALID_TIME", [&] { f.app.catalog.search("", "", "", 100, 0); });
}

void testSignupIdempotencyAndPrivacy() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  VERIFY(registration.at("status") == "REGISTERED");
  VERIFY(!registration.at("credential").is_null());
  VERIFY(id(f.signup(f.alice)) == id(registration));
  VERIFY(f.app.context.occupied(f.ticket) == 1);
  rejects("IDEMPOTENCY_CONFLICT",
          [&] { f.app.booking.signup(f.alice, f.ticket, "不同姓名", "contact", "signup"); });
  rejects("DUPLICATE_SESSION",
          [&] { f.app.booking.signup(f.alice, f.ticket2, "A", "C", "other"); });
  rejects("SOLD_OUT", [&] { f.signup(f.bob); });
  VERIFY(f.app.booking.mine(f.bob).empty());
  rejects("FORBIDDEN", [&] { f.app.booking.credential(f.bob, id(registration)); });
  rejects("FORBIDDEN", [&] { f.app.booking.cancel(f.bob, id(registration), "cancel"); });
  f.now += 100;
  VERIFY(id(f.signup(f.alice)) == id(registration));
  rejects("DEADLINE_REACHED", [&] { f.signup(f.bob); });
}

void testCancelAndFifoPromotion() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  const auto waiting1 = f.wait(f.bob);
  const auto waiting2 = f.wait(f.carol);
  VERIFY(waiting1.at("queue_no") < waiting2.at("queue_no"));
  VERIFY(f.app.context.occupied(f.ticket) == 1);
  f.app.booking.cancel(f.alice, id(registration), "cancel");
  VERIFY(f.app.booking.credential(f.bob, id(waiting1)).at("status") == "REGISTERED");
  VERIFY(f.app.booking.credential(f.carol, id(waiting2)).at("status") == "WAITING");
  VERIFY(f.app.booking.credential(f.alice, id(registration)).at("credential").is_null());
  f.app.booking.cancel(f.alice, id(registration), "cancel");
  VERIFY(f.app.context.occupied(f.ticket) == 1);
  f.app.booking.cancel(f.bob, id(waiting1), "cancel2");
  VERIFY(f.app.booking.credential(f.carol, id(waiting2)).at("status") == "REGISTERED");
  VERIFY(f.app.context.occupied(f.ticket) == 1);
}

void testWaitlistWithdrawAndRejoin() {
  Fixture f;
  f.publish();
  rejects("NOT_FULL", [&] { f.wait(f.bob); });
  f.signup(f.alice);
  const auto first = f.wait(f.bob);
  const auto second = f.wait(f.carol);
  f.app.booking.withdraw(f.bob, id(first), "withdraw");
  f.app.booking.withdraw(f.bob, id(first), "withdraw");
  VERIFY(f.app.context.occupied(f.ticket) == 1);
  const auto joined = f.wait(f.bob, "rejoin");
  VERIFY(joined.at("queue_no") > second.at("queue_no"));
  VERIFY(f.app.booking.credential(f.bob, id(first)).at("active") == 0);
  VERIFY(!f.app.booking.credential(f.bob, id(first)).at("withdrawn_at").is_null());
  VERIFY(f.app.reporting.roster(f.organizer, f.event, "", "", "WAITING").size() == 2);
  rejects("DUPLICATE_SESSION",
          [&] { f.app.booking.joinWaitlist(f.bob, f.ticket2, "B", "C", "cross"); });
}

void testDeadlineAndExpiry() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  const auto waiting = f.wait(f.bob);
  f.now += 100;
  rejects("DEADLINE_REACHED", [&] { f.app.booking.cancel(f.alice, id(registration), "cancel"); });
  rejects("DEADLINE_REACHED", [&] { f.app.booking.withdraw(f.bob, id(waiting), "exit"); });
  rejects("DEADLINE_REACHED", [&] { f.wait(f.carol); });
  VERIFY(f.app.worker.run(f.admin).at("expired") == 1);
  VERIFY(f.app.worker.run(f.admin).at("expired") == 0);
  VERIFY(f.app.booking.credential(f.bob, id(waiting)).at("status") == "WAITLIST_EXPIRED");
  f.approve(f.change(f.patchCapacity(2)));
  VERIFY(f.app.context.occupied(f.ticket) == 1);
  rejects("DEADLINE_REACHED", [&] { f.signup(f.carol); });
}

void testCheckInAndAbsence() {
  Fixture f;
  f.publish(2);
  const auto first = f.signup(f.alice);
  const auto second = f.signup(f.bob);
  const std::string credential = first.at("credential");
  rejects("FORBIDDEN", [&] { f.app.attendance.check(f.alice, f.session, credential); });
  rejects("OUTSIDE_CHECK_WINDOW",
          [&] { f.app.attendance.check(f.checker, f.session, credential); });
  f.now += 150;
  VERIFY(f.app.attendance.check(f.checker, f.session, credential).at("result") == "CHECKED_IN");
  VERIFY(f.app.attendance.check(f.checker, f.session, credential).at("result") ==
         "ALREADY_CHECKED_IN");
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM check_ins") == 1);
  rejects("INVALID_CREDENTIAL", [&] { f.app.attendance.check(f.checker, f.session, "invalid"); });
  f.now += 250;
  VERIFY(f.app.worker.run(f.admin).at("absent") == 1);
  VERIFY(f.app.worker.run(f.admin).at("absent") == 0);
  VERIFY(f.app.booking.credential(f.bob, id(second)).at("status") == "ABSENT");
  const auto statistics = f.app.reporting.statistics(f.organizer, f.event);
  for (const auto& row : statistics) {
    if (row.at("id") == f.ticket) {
      VERIFY(row.at("check_in_rate") == 0.5);
    }
  }
  VERIFY(f.app.context.occupied(f.ticket) == 2);
}

void testCheckBoundaryAndRevocation() {
  Fixture f;
  f.publish();
  const std::string credential = f.signup(f.alice).at("credential");
  f.now += 350;
  rejects("OUTSIDE_CHECK_WINDOW",
          [&] { f.app.attendance.check(f.checker, f.session, credential); });
  f.now -= 100;
  f.app.catalog.authorize(f.organizer, f.session, f.checker_id, false);
  rejects("FORBIDDEN", [&] { f.app.attendance.check(f.checker, f.session, credential); });
  f.app.catalog.authorize(f.organizer, f.session, f.checker_id, true);
  f.app.auth.removeRole(f.admin, f.checker_id, Role::Checker);
  rejects("FORBIDDEN", [&] { f.app.attendance.check(f.checker, f.session, credential); });
}

void testPublishedChangeIsolation() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  const auto waiting = f.wait(f.bob);
  auto patch = f.patchCapacity(2);
  patch["sessions"][0]["location"] = "新地点";
  const auto change = f.change(patch);
  VERIFY(f.app.catalog.detail("", f.event).at("sessions")[0].at("location") == "文化中心");
  rejects("PENDING_CHANGE", [&] { f.change({{"name", "其他修改"}}); });
  f.approve(change);
  VERIFY(f.app.catalog.detail("", f.event).at("sessions")[0].at("location") == "新地点");
  VERIFY(f.app.booking.credential(f.bob, id(waiting)).at("status") == "REGISTERED");
  VERIFY(f.app.booking.credential(f.alice, id(registration)).at("credential") ==
         registration.at("credential"));
  const auto rejected = f.change({{"name", "不应生效"}});
  f.app.catalog.review(f.admin, rejected.at("review_id"), false, "不通过");
  VERIFY(f.app.catalog.detail("", f.event).at("name") == "城市空间");
}

void testChangeCapacityRevalidation() {
  Fixture f;
  f.publish(2);
  f.signup(f.alice);
  const auto change = f.change(f.patchCapacity(1));
  f.signup(f.bob);
  rejects("CAPACITY_BELOW_OCCUPIED", [&] { f.approve(change); });
  VERIFY(f.app.context.ticketScope(f.ticket).at("capacity") == 2);
  VERIFY(f.app.context.occupied(f.ticket) == 2);
}

void testChangeTimeAndCancelledApproval() {
  Fixture f;
  f.publish();
  f.now += 100;
  rejects("CANNOT_REOPEN", [&] {
    f.change({{"sessions", Json::array({{{"id", f.session}, {"signup_end", f.now + 10}}})}});
  });
  f.now += 100;
  rejects("SESSION_STARTED", [&] {
    f.change({{"sessions", Json::array({{{"id", f.session}, {"location", "新地点"}}})}});
  });
  const auto change = f.change({{"name", "新名称"}});
  f.app.catalog.cancel(f.organizer, "event", f.event, "取消");
  rejects("SCOPE_CLOSED", [&] { f.approve(change); });
  VERIFY(f.app.catalog.detail(f.organizer, f.event).at("status") == "CANCELLED");
}

void testAddPublishedSessionThroughReview() {
  Fixture f;
  f.publish();
  auto new_session = f.spec.json();
  new_session["name"] = "新增场次";
  new_session["tickets"] = Json::array({TicketSpec{"新票", "新说明", 3}.json()});
  const auto change = f.change({{"sessions", Json::array({new_session})}});
  VERIFY(f.app.catalog.detail("", f.event).at("sessions").size() == 1);
  f.approve(change);
  VERIFY(f.app.catalog.detail("", f.event).at("sessions").size() == 2);
}

void testScopeCancellation() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  const auto waiting = f.wait(f.bob);
  const auto other = f.app.booking.signup(f.carol, f.ticket2, "C", "contact", "other");
  f.app.catalog.cancel(f.organizer, "ticket", f.ticket, "票种取消");
  VERIFY(f.app.booking.credential(f.alice, id(registration)).at("status") == "EVENT_CANCELLED");
  VERIFY(f.app.booking.credential(f.bob, id(waiting)).at("status") == "EVENT_CANCELLED");
  VERIFY(f.app.booking.credential(f.carol, id(other)).at("status") == "REGISTERED");
  rejects("SCOPE_CLOSED", [&] { f.signup(f.bob, "new"); });
  f.app.catalog.cancel(f.organizer, "session", f.session, "场次取消");
  VERIFY(f.app.booking.credential(f.carol, id(other)).at("status") == "EVENT_CANCELLED");
  rejects("INVALID_INPUT", [&] { f.app.catalog.cancel(f.organizer, "event", f.event, ""); });
}

void testCancellationPreservesCheckIn() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  f.now += 150;
  f.app.attendance.check(f.checker, f.session, registration.at("credential"));
  f.app.catalog.cancel(f.admin, "event", f.event, "违规活动取消");
  VERIFY(f.app.booking.credential(f.alice, id(registration)).at("status") == "CHECKED_IN");
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM check_ins") == 1);
  rejects("SCOPE_CLOSED",
          [&] { f.app.attendance.check(f.checker, f.session, registration.at("credential")); });
  VERIFY(f.app.reporting.statistics(f.admin, f.event)[0].at("check_in_rate").is_null());
}

void testNotificationFailureAndRetry() {
  Fixture f;
  f.publish();
  const auto first = f.signup(f.alice);
  const auto waiting = f.wait(f.bob);
  f.app.booking.cancel(f.alice, id(first), "cancel");
  f.app.context.fault = [](const std::string& point) {
    if (point == "notification_delivery") {
      throw Error("INJECTED", "模拟通知失败");
    }
  };
  VERIFY(f.app.worker.dispatch(f.admin).at("failed") == 1);
  VERIFY(f.app.reporting.notifications(f.bob).empty());
  VERIFY(f.app.booking.credential(f.bob, id(waiting)).at("status") == "REGISTERED");
  f.app.context.fault = {};
  VERIFY(f.app.worker.dispatch(f.admin).at("delivered") == 1);
  VERIFY(f.app.worker.dispatch(f.admin).at("delivered") == 0);
  VERIFY(f.app.reporting.notifications(f.bob).size() == 1);
  VERIFY(f.app.reporting.notifications(f.alice).empty());
}

void testFaultAtomicity() {
  Fixture f;
  f.publish();
  f.app.context.fault = [](const std::string& point) {
    if (point == "after_registration") {
      throw Error("INJECTED", "模拟写入失败");
    }
  };
  rejects("INJECTED", [&] { f.signup(f.alice); });
  VERIFY(f.app.context.occupied(f.ticket) == 0);
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM idempotency_records") == 0);
  f.app.context.fault = {};
  const auto registration = f.signup(f.alice);
  const auto waiting = f.wait(f.bob);
  f.app.context.fault = [](const std::string& point) {
    if (point == "after_promotion") {
      throw Error("INJECTED", "模拟递补写入失败");
    }
  };
  rejects("INJECTED", [&] { f.app.booking.cancel(f.alice, id(registration), "cancel"); });
  VERIFY(f.app.booking.credential(f.alice, id(registration)).at("status") == "REGISTERED");
  VERIFY(f.app.booking.credential(f.bob, id(waiting)).at("status") == "WAITING");
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM outbox_events") == 0);
  f.app.context.fault = {};
  f.now += 150;
  f.app.context.fault = [](const std::string& point) {
    if (point == "after_check_state") {
      throw Error("INJECTED", "模拟签到写入失败");
    }
  };
  rejects("INJECTED",
          [&] { f.app.attendance.check(f.checker, f.session, registration.at("credential")); });
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM check_ins") == 0);
  VERIFY(f.app.booking.credential(f.alice, id(registration)).at("status") == "REGISTERED");
}

void testExportAndAuditPermissions() {
  Fixture f;
  f.publish();
  f.app.booking.signup(f.alice, f.ticket, "=formula", "a,\"b", "x");
  const auto csv = f.app.reporting.exportCsv(f.organizer, f.event, "", "", "REGISTERED");
  VERIFY(csv.find("'=formula") != std::string::npos);
  VERIFY(csv.find("a,\"\"b") != std::string::npos);
  VERIFY(f.app.reporting.roster(f.organizer, f.event, "", f.ticket2, "").empty());
  rejects("FORBIDDEN", [&] { f.app.reporting.exportCsv(f.checker, f.event, "", "", ""); });
  rejects("FORBIDDEN", [&] { f.app.reporting.exportCsv(f.admin, f.event, "", "", ""); });
  f.app.auth.assignRole(f.admin, f.bob_id, Role::Organizer);
  rejects("FORBIDDEN", [&] { f.app.reporting.roster(f.bob, f.event, "", "", ""); });
  VERIFY(f.app.reporting.logs(f.bob, "", "", 0, std::numeric_limits<Time>::max()).empty());
  VERIFY(!f.app.reporting.logs(f.organizer, "", "EXPORT_CSV", 0, std::numeric_limits<Time>::max())
              .empty());
  f.app.context.fault = [](const std::string& point) {
    if (point == "export_generation") {
      throw Error("INJECTED", "模拟导出失败");
    }
  };
  rejects("INJECTED", [&] { f.app.reporting.exportCsv(f.organizer, f.event, "", "", ""); });
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM audit_logs WHERE action='EXPORT_CSV' "
                                 "AND result='FAILED'") >= 1);
}

void testRestartPersistenceAndHistory() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  Application reopened(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  VERIFY(reopened.booking.credential(f.alice, id(registration)).at("credential") ==
         registration.at("credential"));
  VERIFY(reopened.context.occupied(f.ticket) == 1);
  VERIFY(reopened.catalog.detail("", f.event).at("name") == "城市空间");
  rejects("CONSTRAINT",
          [&] { reopened.context.db.execute("DELETE FROM ticket_types WHERE id=?", {f.ticket}); });
  f.now += 180 * 86400;
  VERIFY(!f.app.reporting.logs(f.admin, "", "SIGNUP", 0, std::numeric_limits<Time>::max()).empty());
}

void testAtomicFileExport() {
  Fixture f;
  f.publish();
  f.signup(f.alice);
  const auto output = (f.directory / "roster.csv").string();
  f.app.context.fault = [](const std::string& point) {
    if (point == "export_file_write") {
      throw Error("INJECTED", "模拟文件写入失败");
    }
  };
  rejects("INJECTED",
          [&] { f.app.reporting.exportFile(f.organizer, f.event, "", "", "", output); });
  VERIFY(!std::filesystem::exists(output));
  f.app.context.fault = {};
  VERIFY(f.app.reporting.exportFile(f.organizer, f.event, "", "", "", output) == output);
  VERIFY(std::filesystem::file_size(output) > 100);
  rejects("FILE_EXISTS",
          [&] { f.app.reporting.exportFile(f.organizer, f.event, "", "", "", output); });
  VERIFY(f.app.context.db.scalar(
             "SELECT COUNT(*) FROM audit_logs WHERE action='EXPORT_FILE' AND result='FAILED'") ==
         1);
  const auto rollback = (f.directory / "rollback.csv").string();
  bool installed_before_failure = false;
  f.app.context.fault = [&](const std::string& point) {
    if (point == "before_commit" && std::filesystem::exists(rollback)) {
      installed_before_failure = true;
      throw Error("INJECTED", "模拟导出文件安装后事务提交失败");
    }
  };
  rejects("INJECTED",
          [&] { f.app.reporting.exportFile(f.organizer, f.event, "", "", "", rollback); });
  VERIFY(installed_before_failure);
  VERIFY(!std::filesystem::exists(rollback));
  f.app.context.fault = {};
  const auto missing_parent = (f.directory / "missing" / "out.csv").string();
  rejects("EXPORT_FAILED",
          [&] { f.app.reporting.exportFile(f.organizer, f.event, "", "", "", missing_parent); });
  VERIFY(!std::filesystem::exists(missing_parent));
}

void testCancellationFaultAndPromotionRace() {
  Fixture f;
  f.publish();
  const auto registration = f.signup(f.alice);
  const auto waiting = f.wait(f.bob);
  f.app.context.fault = [](const std::string& point) {
    if (point == "after_scope_cancel") {
      throw Error("INJECTED", "模拟范围取消保存失败");
    }
  };
  rejects("INJECTED", [&] { f.app.catalog.cancel(f.organizer, "event", f.event, "失败取消"); });
  VERIFY(f.app.catalog.detail("", f.event).at("status") == "PUBLISHED");
  VERIFY(f.app.booking.credential(f.alice, id(registration)).at("status") == "REGISTERED");
  f.app.context.fault = {};
  Application left(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  Application right(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  std::thread cancel([&] { left.catalog.cancel(f.organizer, "event", f.event, "并发取消"); });
  std::thread release([&] {
    try {
      right.booking.cancel(f.alice, id(registration), "race-cancel");
    } catch (const Error& error) {
      if (error.code() != "INVALID_STATE") {
        throw;
      }
    }
  });
  cancel.join();
  release.join();
  VERIFY(f.app.booking.credential(f.bob, id(waiting)).at("status") == "EVENT_CANCELLED");
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM registrations WHERE status='REGISTERED'") ==
         0);
}

void testInputTypesAndScopeAuthorization() {
  rejects("INVALID_CAPACITY",
          [] { TicketSpec::fromJson({{"name", "x"}, {"description", "y"}, {"capacity", 1.5}}); });
  Fixture f;
  f.publish();
  const auto wrong = f.spec.json();
  Json invalid = wrong;
  invalid["start"] = 123.5;
  rejects("INVALID_TIME", [&] { SessionSpec::fromJson(invalid); });
  f.app.auth.assignRole(f.admin, f.bob_id, Role::Organizer);
  rejects("FORBIDDEN", [&] { f.app.catalog.cancel(f.bob, "event", f.event, "越权"); });
  rejects("FORBIDDEN", [&] { f.app.catalog.authorize(f.bob, f.session, f.checker_id, true); });
  rejects("FORBIDDEN", [&] { f.app.worker.run(f.alice); });
  rejects("FORBIDDEN", [&] { f.app.reporting.platform(f.organizer); });
  rejects("INVALID_PATCH", [&] { f.change({{"owner_id", f.bob_id}}); });
  VERIFY(f.app.catalog.detail("", f.event).at("owner_id") == f.organizer_id);
  f.now -= 200;
  rejects("NOT_STARTED", [&] { f.signup(f.alice); });
  f.now += 100;
  VERIFY(f.signup(f.alice).at("status") == "REGISTERED");
}

void testConcurrentLastPlace() {
  Fixture f;
  f.publish();
  Application left(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  Application right(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  std::atomic<int> successes{0};
  std::atomic<int> failures{0};
  auto attempt = [&](Application& app, const std::string& user) {
    try {
      app.booking.signup(user, f.ticket, "并发", "contact", "same");
      ++successes;
    } catch (const Error& error) {
      if (error.code() == "SOLD_OUT") {
        ++failures;
      }
    }
  };
  std::thread a(attempt, std::ref(left), f.alice);
  std::thread b(attempt, std::ref(right), f.bob);
  a.join();
  b.join();
  VERIFY(successes == 1);
  VERIFY(failures == 1);
  VERIFY(f.app.context.occupied(f.ticket) == 1);
}

void testConcurrentCrossTicketAndCheckIn() {
  Fixture f;
  f.publish();
  Application left(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  Application right(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  std::atomic<int> successes{0};
  auto signup = [&](Application& app, const std::string& ticket) {
    try {
      app.booking.signup(f.alice, ticket, "并发", "contact", ticket);
      ++successes;
    } catch (const Error&) {
    }
  };
  std::thread a(signup, std::ref(left), f.ticket);
  std::thread b(signup, std::ref(right), f.ticket2);
  a.join();
  b.join();
  VERIFY(successes == 1);
  VERIFY(f.app.booking.mine(f.alice).size() == 1);
  const auto registration = f.app.booking.mine(f.alice)[0];
  f.now += 150;
  successes = 0;
  auto check_in = [&](Application& app) {
    const auto result = app.attendance.check(f.checker, f.session, registration.at("credential"));
    if (result.at("result") == "CHECKED_IN") {
      ++successes;
    }
  };
  std::thread c(check_in, std::ref(left));
  std::thread d(check_in, std::ref(right));
  c.join();
  d.join();
  VERIFY(successes == 1);
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM check_ins") == 1);
}

void testConcurrentCancellationAndSignup() {
  Fixture f;
  f.publish();
  Application left(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  Application right(f.path, [&f] { return f.now; }, Policy{1000000000, true, false});
  auto cancel = [&] { left.catalog.cancel(f.organizer, "event", f.event, "并发取消"); };
  auto signup = [&] {
    try {
      right.booking.signup(f.alice, f.ticket, "A", "C", "race");
    } catch (const Error& error) {
      if (error.code() != "SCOPE_CLOSED") {
        throw;
      }
    }
  };
  std::thread a(cancel);
  std::thread b(signup);
  a.join();
  b.join();
  VERIFY(f.app.context.db.scalar("SELECT COUNT(*) FROM registrations WHERE status='REGISTERED'") ==
         0);
  VERIFY(f.app.catalog.detail(f.organizer, f.event).at("status") == "CANCELLED");
}
}  // namespace
}  // namespace evently

int main() {
  using namespace evently;  // NOLINT(build/namespaces)
  const std::vector<std::pair<std::string, std::function<void()>>> tests = {
      {"missing_role_target", testMissingRoleTarget},
      {"repeat_cancel", testRepeatCancellation},
      {"role_removal_target", testRoleRemovalTarget},
      {"promotion_to_attendance", testPromotionToAttendance},
      {"time_validation", testTimeAndValidation},
      {"auth_roles", testAuthenticationAndRoles},
      {"draft_review_ownership", testDraftReviewAndOwnership},
      {"search", testSearchCombination},
      {"signup_idempotency_privacy", testSignupIdempotencyAndPrivacy},
      {"cancel_fifo", testCancelAndFifoPromotion},
      {"withdraw_rejoin", testWaitlistWithdrawAndRejoin},
      {"deadline_expiry", testDeadlineAndExpiry},
      {"check_absence", testCheckInAndAbsence},
      {"check_boundary_revocation", testCheckBoundaryAndRevocation},
      {"change_isolation", testPublishedChangeIsolation},
      {"capacity_recheck", testChangeCapacityRevalidation},
      {"change_time_cancel", testChangeTimeAndCancelledApproval},
      {"published_structure_addition", testAddPublishedSessionThroughReview},
      {"scope_cancel", testScopeCancellation},
      {"preserve_checkin", testCancellationPreservesCheckIn},
      {"notification_retry", testNotificationFailureAndRetry},
      {"fault_atomicity", testFaultAtomicity},
      {"export_audit", testExportAndAuditPermissions},
      {"restart_history", testRestartPersistenceAndHistory},
      {"atomic_file_export", testAtomicFileExport},
      {"cancel_fault_promotion_race", testCancellationFaultAndPromotionRace},
      {"input_types_scope_auth", testInputTypesAndScopeAuthorization},
      {"concurrent_last_place", testConcurrentLastPlace},
      {"concurrent_cross_ticket_checkin", testConcurrentCrossTicketAndCheckIn},
      {"concurrent_cancel_signup", testConcurrentCancellationAndSignup}};
  std::size_t failed = 0;
  for (const auto& test : tests) {
    try {
      test.second();
      std::cout << "[PASS] " << test.first << '\n';
    } catch (const std::exception& error) {
      ++failed;
      std::cerr << "[FAIL] " << test.first << ": " << error.what() << '\n';
    }
  }
  std::cout << "Cases: " << tests.size() << ", failed: " << failed << ", assertions: " << assertions
            << '\n';
  return failed == 0 ? 0 : 1;
}
