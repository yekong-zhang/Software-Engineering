#include <string>

#include "evently/application.hpp"

namespace evently {
Json seedDemo(Application& app) {
  ensure(app.context.db.scalar("SELECT COUNT(*) FROM users") == 0, "DEMO_NOT_EMPTY",
         "演示数据只允许写入空数据库；请换一个--db文件");
  constexpr char kPassword[] = "DemoPass!2026";
  const auto admin = app.auth.bootstrap("admin_demo", kPassword);
  const auto organizer = app.auth.registerUser("organizer_demo", kPassword);
  const auto checker = app.auth.registerUser("checker_demo", kPassword);
  const auto alice = app.auth.registerUser("alice_demo", kPassword);
  const auto bob = app.auth.registerUser("bob_demo", kPassword);
  const auto carol = app.auth.registerUser("carol_demo", kPassword);
  const std::string admin_token = app.auth.login("admin_demo", kPassword).at("token");
  app.auth.assignRole(admin_token, organizer.at("id"), Role::Organizer);
  app.auth.assignRole(admin_token, checker.at("id"), Role::Checker);
  const std::string organizer_token = app.auth.login("organizer_demo", kPassword).at("token");
  const auto now = app.context.clock();
  const auto event = app.catalog.create(organizer_token, "城市与公共空间", "讲座",
                                        "免费主题交流活动，包含普通票与嘉宾票。");
  const auto session = app.catalog.addSession(
      organizer_token, event.at("id"),
      {"周末下午场", "南京", "城市文化中心", now + 3 * 86400, now + 3 * 86400 + 10800, now - 3600,
       now + 2 * 86400, now + 3 * 86400 - 1800, now + 3 * 86400 + 7200});
  const auto ticket =
      app.catalog.addTicket(organizer_token, session.at("id"), {"普通票", "主题分享与交流", 1});
  app.catalog.addTicket(organizer_token, session.at("id"), {"嘉宾票", "专题交流", 2});
  const auto review = app.catalog.submit(organizer_token, event.at("id"));
  app.catalog.review(admin_token, review.at("id"), true, "演示审核通过");
  app.catalog.authorize(organizer_token, session.at("id"), checker.at("id"), true);
  const std::string alice_token = app.auth.login("alice_demo", kPassword).at("token");
  const std::string bob_token = app.auth.login("bob_demo", kPassword).at("token");
  const auto registration = app.booking.signup(alice_token, ticket.at("id"), "演示用户A",
                                               "alice@example.invalid", "demo-alice-signup");
  const auto waiting = app.booking.joinWaitlist(bob_token, ticket.at("id"), "演示用户B",
                                                "bob@example.invalid", "demo-bob-waitlist");
  return {{"message", "演示数据已生成；仅用于本地实验"},
          {"password", kPassword},
          {"accounts", Json::array({"admin_demo", "organizer_demo", "checker_demo", "alice_demo",
                                    "bob_demo", "carol_demo"})},
          {"event_id", event.at("id")},
          {"session_id", session.at("id")},
          {"ticket_id", ticket.at("id")},
          {"registration_id", registration.at("id")},
          {"waitlist_id", waiting.at("id")},
          {"admin_id", admin.at("id")},
          {"alice_id", alice.at("id")},
          {"bob_id", bob.at("id")},
          {"carol_id", carol.at("id")}};
}
}  // namespace evently
