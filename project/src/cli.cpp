#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>

#include "evently/application.hpp"

#ifdef _WIN32
#include <conio.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

namespace evently {
namespace {
volatile std::sig_atomic_t interrupted = 0;
void stopWorker(int) { interrupted = 1; }

class Options {
 public:
  explicit Options(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
      std::string key = argv[i];
      if (key.rfind("--", 0) != 0) {
        ensure(command.empty(), "USAGE", "每次只能执行一个命令");
        command = key;
      } else {
        key = key.substr(2);
        ensure(values.count(key) == 0, "USAGE", "参数重复：" + key);
        if (key == "approve" || key == "watch" || key == "revoke" || key == "help") {
          values[key] = "true";
        } else {
          ensure(i + 1 < argc, "USAGE", "参数缺少值：" + key);
          values[key] = argv[++i];
        }
      }
    }
    if (command.empty() || values.count("help") != 0) {
      command = "help";
    }
  }
  std::string get(const std::string& key, const std::string& fallback = "") const {
    const auto found = values.find(key);
    return found == values.end() ? fallback : found->second;
  }
  std::string need(const std::string& key) const {
    const auto value = get(key);
    ensure(!value.empty(), "USAGE", "缺少参数 --" + key);
    return value;
  }
  bool flag(const std::string& key) const { return values.count(key) != 0; }
  void allow(const std::set<std::string>& allowed) const {
    for (const auto& pair : values) {
      ensure(pair.first == "db" || pair.first == "token" || pair.first == "help" ||
                 allowed.count(pair.first) != 0,
             "USAGE", "未知参数 --" + pair.first);
    }
  }
  std::string command;

 private:
  std::map<std::string, std::string> values;
};

void help() {
  std::cout << R"HELP(Evently 活动票务与报名系统（C++17 / SQLite）
用法：evently [--db data/evently.db] <命令> [参数]
认证：登录后用 --token TOKEN 或环境变量 EVENTLY_TOKEN；会话默认8小时。
密码：推荐 EVENTLY_PASSWORD 环境变量或交互输入；--password仅便于本地演示。

首次运行与账号：
  demo                              在空数据库生成六个演示账号及活动
  init-admin --account A             仅无管理员时允许创建管理员
  register --account A               注册参与者；不接受角色参数
  login --account A                 返回登录令牌
  logout | me | users               退出、本人资料、管理员查询账号
  role-add/role-remove --user ID --role PARTICIPANT|ORGANIZER|CHECKER|ADMIN

活动、场次、票种和审核：
  discover [--keyword K --city C --category C --from ISO --until ISO]
  detail --event ID                 公开活动详情，非公开活动需授权
  my-events                         组织者本人的活动
  create-event --name N --category C --description D
  edit-draft --event ID --file patch.json
  add-session --event ID --file session.json
  add-ticket --session ID --name N --description D --capacity N
  submit --event ID                 提交首次审核
  request-change --event ID --file patch.json
  reviews | changes --event ID      管理员审核列表、组织者变更记录
  review --review ID [--approve] [--reason R]  不带approve表示驳回，原因必填
  cancel-scope --kind event|session|ticket --id ID --reason R
  authorize --session ID --user ID [--revoke]

报名、候补与检票：
  signup/waitlist --ticket ID --name N --contact C --key K
  my-registrations | credential --registration ID
  cancel-registration/withdraw --registration ID --key K
  check-in --session ID --credential CODE

统计、通知与日志：
  stats --event ID | platform-stats
  roster/export --event ID [--session ID --ticket ID --status S]（export另需--output FILE）
  notifications
  logs [--actor USER_ID --action ACTION --from ISO --until ISO]
  worker [--watch --interval N]      管理员执行到期任务和通知；watch持续运行
  console                           交互菜单，无需手工管理登录令牌

所有时间采用ISO8601，例如2026-12-12T14:00:00+08:00；输出时间戳为UTC秒。
export先写临时文件，完整保存后再改名；成功返回JSON，拒绝覆盖已有文件。
会话令牌是敏感信息；请勿将真实数据、令牌或密码提交至Git。
)HELP";
}
std::string environment(const char* key) {
  const auto* value = std::getenv(key);
  return value ? value : "";
}
std::string ask(const std::string& label) {
  std::cout << label << ": " << std::flush;
  std::string line;
  ensure(static_cast<bool>(std::getline(std::cin, line)), "INPUT_CLOSED", "输入已结束");
  return line;
}
std::string hiddenPassword() {
  std::cout << "密码: " << std::flush;
  std::string value;
#ifdef _WIN32
  while (true) {
    const int character = _getch();
    if (character == '\r' || character == '\n') {
      break;
    }
    if (character == '\b') {
      if (!value.empty()) {
        value.pop_back();
      }
    } else if (character >= 32 && character < 127) {
      value.push_back(static_cast<char>(character));
    }
  }
#else
  termios original{};
  const bool terminal = isatty(STDIN_FILENO) != 0 && tcgetattr(STDIN_FILENO, &original) == 0;
  if (terminal) {
    auto hidden = original;
    hidden.c_lflag &= static_cast<tcflag_t>(~ECHO);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden);
  }
  const bool read = static_cast<bool>(std::getline(std::cin, value));
  if (terminal) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &original);
  }
  ensure(read, "INPUT_CLOSED", "密码输入已结束");
#endif
  std::cout << '\n';
  return value;
}
std::string password(const Options& options) {
  auto value = options.get("password", environment("EVENTLY_PASSWORD"));
  return value.empty() ? hiddenPassword() : value;
}
Json readJson(const std::string& file) {
  std::ifstream input(file);
  ensure(input.good(), "FILE_ERROR", "无法读取JSON文件");
  return Json::parse(input);
}
Json normalizeTimes(Json value) {
  if (value.is_object()) {
    for (auto& item : value.items()) {
      if (item.value().is_string() && (item.key() == "start" || item.key() == "end" ||
                                       item.key() == "signup_start" || item.key() == "signup_end" ||
                                       item.key() == "check_start" || item.key() == "check_end")) {
        item.value() = parseTime(item.value().get<std::string>());
      } else {
        item.value() = normalizeTimes(item.value());
      }
    }
  } else if (value.is_array()) {
    for (auto& item : value) {
      item = normalizeTimes(item);
    }
  }
  return value;
}
std::int64_t integer(const std::string& text) {
  std::size_t consumed = 0;
  std::int64_t value = 0;
  try {
    value = std::stoll(text, &consumed);
  } catch (const std::exception&) {
    throw Error("USAGE", "需要有效整数");
  }
  ensure(consumed == text.size(), "USAGE", "整数包含其他字符");
  return value;
}
Time boundary(const Options& options, const std::string& key, Time fallback) {
  return options.get(key).empty() ? fallback : parseTime(options.get(key));
}
void print(const Json& value) { std::cout << value.dump(2) << '\n'; }

int console(Application& app) {
  std::string token;
  std::cout << "欢迎使用入场 Evently。输入0退出；操作由当前登录账号的服务端权限决定。\n";
  while (true) {
    std::cout << "\n1 登录  2 注册  3 发现活动  4 活动详情  5 报名  6 主动候补\n"
                 "7 我的报名  8 取消报名  9 退出候补  10 本人凭证  11 站内通知\n"
                 "12 我的活动  13 创建活动  14 从JSON添加场次  15 添加票种\n"
                 "16 提交审核  17 申请重要修改  18 审核列表  19 审核决定\n"
                 "20 取消范围  21 检票授权  22 验票签到  23 活动统计\n"
                 "24 报名名单  25 导出CSV  26 账号列表  27 分配角色\n"
                 "28 审计日志  29 执行后台任务  30 当前账号  31 退出登录  0 结束\n";
    std::string action;
    if (!std::getline(std::cin, action) || action == "0") {
      return 0;
    }
    try {
      if (action == "1") {
        const auto account = ask("账号");
        const auto result = app.auth.login(account, hiddenPassword());
        token = result.at("token");
        print(app.auth.me(token));
      } else if (action == "2") {
        const auto account = ask("账号");
        print(app.auth.registerUser(account, hiddenPassword()));
      } else if (action == "3") {
        const auto keyword = ask("关键词（可空）");
        const auto city = ask("城市（可空）");
        const auto category = ask("类别（可空）");
        print(app.catalog.search(keyword, city, category, 0, std::numeric_limits<Time>::max()));
      } else if (action == "4") {
        print(app.catalog.detail(token, ask("活动ID")));
      } else if (action == "5" || action == "6") {
        const auto ticket = ask("票种ID");
        const auto name = ask("姓名");
        const auto contact = ask("联系方式");
        const auto key = randomId();
        print(action == "5" ? app.booking.signup(token, ticket, name, contact, key)
                            : app.booking.joinWaitlist(token, ticket, name, contact, key));
      } else if (action == "7") {
        print(app.booking.mine(token));
      } else if (action == "8" || action == "9") {
        const auto id = ask("报名ID");
        print(action == "8" ? app.booking.cancel(token, id, randomId())
                            : app.booking.withdraw(token, id, randomId()));
      } else if (action == "10") {
        print(app.booking.credential(token, ask("报名ID")));
      } else if (action == "11") {
        print(app.reporting.notifications(token));
      } else if (action == "12") {
        print(app.catalog.mine(token));
      } else if (action == "13") {
        const auto name = ask("活动名称");
        const auto category = ask("类别");
        print(app.catalog.create(token, name, category, ask("简介")));
      } else if (action == "14") {
        const auto event = ask("活动ID");
        print(app.catalog.addSession(
            token, event, SessionSpec::fromJson(normalizeTimes(readJson(ask("场次JSON路径"))))));
      } else if (action == "15") {
        const auto session = ask("场次ID");
        const auto name = ask("票种名称");
        const auto description = ask("票种说明");
        print(app.catalog.addTicket(token, session, {name, description, integer(ask("容量"))}));
      } else if (action == "16") {
        print(app.catalog.submit(token, ask("活动ID")));
      } else if (action == "17") {
        const auto event = ask("活动ID");
        print(
            app.catalog.requestChange(token, event, normalizeTimes(readJson(ask("变更JSON路径")))));
      } else if (action == "18") {
        print(app.catalog.reviews(token));
      } else if (action == "19") {
        const auto review = ask("审核ID");
        const bool approved = ask("输入yes通过，其他输入驳回") == "yes";
        print(app.catalog.review(token, review, approved, ask("原因")));
      } else if (action == "20") {
        const auto kind = ask("范围event/session/ticket");
        const auto id = ask("对象ID");
        const auto reason = ask("原因");
        if (ask("输入yes确认取消") == "yes") {
          print(app.catalog.cancel(token, kind, id, reason));
        }
      } else if (action == "21") {
        const auto session = ask("场次ID");
        const auto user = ask("检票用户ID");
        app.catalog.authorize(token, session, user, ask("输入yes授权，其他输入撤销") == "yes");
        print({{"ok", true}});
      } else if (action == "22") {
        const auto session = ask("场次ID");
        print(app.attendance.check(token, session, ask("凭证")));
      } else if (action == "23") {
        print(app.reporting.statistics(token, ask("活动ID")));
      } else if (action == "24") {
        print(app.reporting.roster(token, ask("活动ID"), "", "", ""));
      } else if (action == "25") {
        const auto event = ask("活动ID");
        const auto output = ask("导出路径（须不存在）");
        app.reporting.exportFile(token, event, "", "", "", output);
        print({{"exported", output}});
      } else if (action == "26") {
        print(app.auth.users(token));
      } else if (action == "27") {
        const auto user = ask("用户ID");
        app.auth.assignRole(token, user, parseRole(ask("角色代码")));
        print({{"ok", true}});
      } else if (action == "28") {
        print(app.reporting.logs(token, "", "", 0, std::numeric_limits<Time>::max()));
      } else if (action == "29") {
        print(app.worker.run(token));
        print(app.worker.dispatch(token));
      } else if (action == "30") {
        print(app.auth.me(token));
      } else if (action == "31") {
        app.auth.logout(token);
        token.clear();
      } else {
        std::cout << "未知菜单项\n";
      }
    } catch (const Error& error) {
      print({{"error", error.code()}, {"message", error.what()}});
    } catch (const std::exception& error) {
      print({{"error", "INPUT_ERROR"}, {"message", error.what()}});
    }
  }
}
}  // namespace

int runCli(int argc, char** argv) {
  const Options options(argc, argv);
  const auto command = options.command;
  if (command == "help") {
    help();
    return 0;
  }
  const std::map<std::string, std::set<std::string>> allowed = {
      {"demo", {}},
      {"init-admin", {"account", "password"}},
      {"register", {"account", "password"}},
      {"login", {"account", "password"}},
      {"logout", {}},
      {"me", {}},
      {"users", {}},
      {"role-add", {"user", "role"}},
      {"role-remove", {"user", "role"}},
      {"discover", {"keyword", "city", "category", "from", "until"}},
      {"detail", {"event"}},
      {"my-events", {}},
      {"create-event", {"name", "category", "description"}},
      {"edit-draft", {"event", "file"}},
      {"add-session", {"event", "file"}},
      {"add-ticket", {"session", "name", "description", "capacity"}},
      {"submit", {"event"}},
      {"request-change", {"event", "file"}},
      {"reviews", {}},
      {"changes", {"event"}},
      {"review", {"review", "approve", "reason"}},
      {"cancel-scope", {"kind", "id", "reason"}},
      {"authorize", {"session", "user", "revoke"}},
      {"signup", {"ticket", "name", "contact", "key"}},
      {"waitlist", {"ticket", "name", "contact", "key"}},
      {"my-registrations", {}},
      {"credential", {"registration"}},
      {"cancel-registration", {"registration", "key"}},
      {"withdraw", {"registration", "key"}},
      {"check-in", {"session", "credential"}},
      {"stats", {"event"}},
      {"platform-stats", {}},
      {"roster", {"event", "session", "ticket", "status"}},
      {"export", {"event", "session", "ticket", "status", "output"}},
      {"notifications", {}},
      {"logs", {"actor", "action", "from", "until"}},
      {"worker", {"watch", "interval"}},
      {"console", {}}};
  const auto definition = allowed.find(command);
  ensure(definition != allowed.end(), "USAGE", "未知命令，请运行evently help");
  options.allow(definition->second);
  Application app(options.get("db", "data/evently.db"));
  const auto token = options.get("token", environment("EVENTLY_TOKEN"));
  Json result = {{"ok", true}};
  if (command == "demo") {
    result = seedDemo(app);
  } else if (command == "console") {
    return console(app);
  } else if (command == "init-admin") {
    result = app.auth.bootstrap(options.need("account"), password(options));
  } else if (command == "register") {
    result = app.auth.registerUser(options.need("account"), password(options));
  } else if (command == "login") {
    result = app.auth.login(options.need("account"), password(options));
  } else if (command == "logout") {
    app.auth.logout(token);
  } else if (command == "me") {
    result = app.auth.me(token);
  } else if (command == "users") {
    result = app.auth.users(token);
  } else if (command == "role-add") {
    app.auth.assignRole(token, options.need("user"), parseRole(options.need("role")));
  } else if (command == "role-remove") {
    app.auth.removeRole(token, options.need("user"), parseRole(options.need("role")));
  } else if (command == "discover") {
    result = app.catalog.search(options.get("keyword"), options.get("city"),
                                options.get("category"), boundary(options, "from", 0),
                                boundary(options, "until", std::numeric_limits<Time>::max()));
  } else if (command == "detail") {
    result = app.catalog.detail(token, options.need("event"));
  } else if (command == "my-events") {
    result = app.catalog.mine(token);
  } else if (command == "create-event") {
    result = app.catalog.create(token, options.need("name"), options.need("category"),
                                options.need("description"));
  } else if (command == "edit-draft") {
    result = app.catalog.editDraft(token, options.need("event"),
                                   normalizeTimes(readJson(options.need("file"))));
  } else if (command == "add-session") {
    result = app.catalog.addSession(
        token, options.need("event"),
        SessionSpec::fromJson(normalizeTimes(readJson(options.need("file")))));
  } else if (command == "add-ticket") {
    result = app.catalog.addTicket(
        token, options.need("session"),
        {options.need("name"), options.need("description"), integer(options.need("capacity"))});
  } else if (command == "submit") {
    result = app.catalog.submit(token, options.need("event"));
  } else if (command == "request-change") {
    result = app.catalog.requestChange(token, options.need("event"),
                                       normalizeTimes(readJson(options.need("file"))));
  } else if (command == "reviews") {
    result = app.catalog.reviews(token);
  } else if (command == "changes") {
    result = app.catalog.changes(token, options.need("event"));
  } else if (command == "review") {
    result = app.catalog.review(token, options.need("review"), options.flag("approve"),
                                options.get("reason"));
  } else if (command == "cancel-scope") {
    result =
        app.catalog.cancel(token, options.need("kind"), options.need("id"), options.need("reason"));
  } else if (command == "authorize") {
    app.catalog.authorize(token, options.need("session"), options.need("user"),
                          !options.flag("revoke"));
  } else if (command == "signup" || command == "waitlist") {
    const auto id = options.need("ticket");
    const auto name = options.need("name");
    const auto contact = options.need("contact");
    const auto key = options.need("key");
    result = command == "signup" ? app.booking.signup(token, id, name, contact, key)
                                 : app.booking.joinWaitlist(token, id, name, contact, key);
  } else if (command == "my-registrations") {
    result = app.booking.mine(token);
  } else if (command == "credential") {
    result = app.booking.credential(token, options.need("registration"));
  } else if (command == "cancel-registration") {
    result = app.booking.cancel(token, options.need("registration"), options.need("key"));
  } else if (command == "withdraw") {
    result = app.booking.withdraw(token, options.need("registration"), options.need("key"));
  } else if (command == "check-in") {
    result = app.attendance.check(token, options.need("session"), options.need("credential"));
  } else if (command == "stats") {
    result = app.reporting.statistics(token, options.need("event"));
  } else if (command == "platform-stats") {
    result = app.reporting.platform(token);
  } else if (command == "roster" || command == "export") {
    const auto event = options.need("event");
    if (command == "export") {
      print({{"exported",
              app.reporting.exportFile(token, event, options.get("session"), options.get("ticket"),
                                       options.get("status"), options.need("output"))}});
      return 0;
    }
    result = app.reporting.roster(token, event, options.get("session"), options.get("ticket"),
                                  options.get("status"));
  } else if (command == "notifications") {
    result = app.reporting.notifications(token);
  } else if (command == "logs") {
    result = app.reporting.logs(token, options.get("actor"), options.get("action"),
                                boundary(options, "from", 0),
                                boundary(options, "until", std::numeric_limits<Time>::max()));
  } else if (command == "worker") {
    const auto interval = integer(options.get("interval", "30"));
    ensure(interval >= 1 && interval <= 86400, "USAGE", "interval须为1至86400秒");
    std::signal(SIGINT, stopWorker);
    std::signal(SIGTERM, stopWorker);
    do {
      print({{"jobs", app.worker.run(token)}, {"notifications", app.worker.dispatch(token)}});
      if (!options.flag("watch")) {
        break;
      }
      for (std::int64_t second = 0; second < interval && !interrupted; ++second) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
      }
    } while (!interrupted);
    return 0;
  }
  print(result);
  return 0;
}
}  // namespace evently
