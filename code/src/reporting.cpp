#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "evently/application.hpp"

namespace evently {
namespace {
std::string csvCell(std::string value) {
  // Spreadsheets may interpret leading formula markers even in quoted CSV cells.
  if (!value.empty() && (value[0] == '=' || value[0] == '+' || value[0] == '-' || value[0] == '@' ||
                         value[0] == '\t' || value[0] == '\r')) {
    value.insert(value.begin(), '\'');
  }
  std::string output = "\"";
  for (const auto character : value) {
    if (character == '"') {
      output += '"';
    }
    output += character;
  }
  return output + '"';
}
}  // namespace
Json ReportingService::statistics(const std::string& token, const std::string& event_id) {
  Transaction transaction(context_.db, false);
  const auto actor = context_.authenticate(token);
  if (!actor.has(Role::Administrator)) {
    context_.ownEvent(actor, event_id);
  }
  ensure(context_.db.scalar("SELECT COUNT(*) FROM events WHERE id=?", {event_id}) == 1, "NOT_FOUND",
         "活动不存在");
  auto rows = context_.db.query(
      "SELECT t.id,t.name,t.capacity,t.cancelled,s.cancelled AS session_cancelled,"
      "s.id AS session_id,s.name AS session_name,s.end,e.status AS event_status "
      "FROM ticket_types t JOIN sessions s ON s.id=t.session_id JOIN events e ON e.id=s.event_id "
      "WHERE e.id=? ORDER BY s.start,t.id",
      {event_id});
  for (auto& row : rows) {
    const auto id = row.at("id").get<std::string>();
    row["occupied"] = context_.occupied(id);
    row["remaining"] =
        row.at("capacity").get<std::int64_t>() - row.at("occupied").get<std::int64_t>();
    row["waiting"] = context_.db.scalar(
        "SELECT COUNT(*) FROM registrations "
        "WHERE ticket_id=? AND status='WAITING' AND active=1",
        {id});
    const auto checked = context_.db.scalar(
        "SELECT COUNT(*) FROM registrations "
        "WHERE ticket_id=? AND status='CHECKED_IN'",
        {id});
    const auto absent = context_.db.scalar(
        "SELECT COUNT(*) FROM registrations "
        "WHERE ticket_id=? AND status='ABSENT'",
        {id});
    row["checked_in"] = checked;
    row["absent"] = absent;
    row["check_in_rate"] = nullptr;
    row["rate_note"] = "场次未结束";
    if (row.at("cancelled") != 0 || row.at("session_cancelled") != 0 ||
        row.at("event_status") == "CANCELLED") {
      row["rate_note"] = "取消范围不计算签到率；容量展示为原型口径";
    } else if (context_.clock() >= row.at("end").get<Time>()) {
      const auto unprocessed = context_.db.scalar(
          "SELECT COUNT(*) FROM registrations "
          "WHERE ticket_id=? AND status='REGISTERED'",
          {id});
      if (unprocessed != 0) {
        row["rate_note"] = "缺席任务尚未完成，请运行worker后查询";
      } else if (checked + absent == 0) {
        row["rate_note"] = "暂无数据";
      } else {
        row["check_in_rate"] = static_cast<double>(checked) / static_cast<double>(checked + absent);
        row["rate_note"] = "已签到/(已签到+缺席)";
      }
    }
  }
  transaction.commit();
  return rows;
}
Json ReportingService::platform(const std::string& token) {
  Transaction transaction(context_.db, false);
  const auto actor = context_.authenticate(token);
  context_.requireRole(actor, Role::Administrator);
  const auto result = context_.db.query(
      "SELECT status,COUNT(*) AS event_count FROM events "
      "GROUP BY status ORDER BY status");
  transaction.commit();
  return {{"events_by_status", result}, {"note", "平台维度为原型选择，待确认"}};
}
Json ReportingService::rosterRows(const User& actor, const std::string& event_id,
                                  const std::string& session_id, const std::string& ticket_id,
                                  const std::string& status) {
  context_.ownEvent(actor, event_id);
  return context_.db.query(
      "SELECT r.id,r.name,r.contact,r.session_id,r.ticket_id,r.status,"
      "r.active,r.withdrawn_at,r.created_at FROM registrations r JOIN sessions s ON "
      "s.id=r.session_id "
      "WHERE s.event_id=? AND (?='' OR r.session_id=?) AND (?='' OR r.ticket_id=?) "
      "AND (?='' OR r.status=?) AND (?<>'WAITING' OR r.active=1) ORDER BY r.created_at,r.id",
      {event_id, session_id, session_id, ticket_id, ticket_id, status, status, status});
}
Json ReportingService::roster(const std::string& token, const std::string& event_id,
                              const std::string& session_id, const std::string& ticket_id,
                              const std::string& status) {
  Transaction transaction(context_.db, false);
  const auto rows =
      rosterRows(context_.authenticate(token), event_id, session_id, ticket_id, status);
  transaction.commit();
  return rows;
}
std::string ReportingService::exportCsv(const std::string& token, const std::string& event_id,
                                        const std::string& session_id, const std::string& ticket_id,
                                        const std::string& status) {
  return context_.write(token, "EXPORT_CSV", event_id, [&](const User& actor) {
    const auto rows = rosterRows(actor, event_id, session_id, ticket_id, status);
    std::ostringstream stream;
    stream << "id,name,contact,session_id,ticket_id,status,active,withdrawn_at,created_at\r\n";
    for (const auto& row : rows) {
      bool first = true;
      for (const std::string key : {"id", "name", "contact", "session_id", "ticket_id", "status",
                                    "active", "withdrawn_at", "created_at"}) {
        if (!first) {
          stream << ',';
        }
        first = false;
        const auto& value = row.at(key);
        stream << csvCell(value.is_null()     ? ""
                          : value.is_string() ? value.get<std::string>()
                                              : value.dump());
      }
      stream << "\r\n";
    }
    context_.inject("export_generation");
    return stream.str();
  });
}
std::string ReportingService::exportFile(const std::string& token, const std::string& event_id,
                                         const std::string& session_id,
                                         const std::string& ticket_id, const std::string& status,
                                         const std::string& output) {
  requireText(output, "导出路径", 2000);
  ensure(!std::filesystem::exists(output), "FILE_EXISTS", "导出文件已存在，拒绝覆盖");
  const std::string content = exportCsv(token, event_id, session_id, ticket_id, status);
  const auto temporary = output + "." + randomId() + ".tmp";
  bool installed = false;
  try {
    return context_.write(token, "EXPORT_FILE", event_id, [&](const User& actor) {
      context_.ownEvent(actor, event_id);
      ensure(!std::filesystem::exists(output), "FILE_EXISTS", "导出文件已存在，拒绝覆盖");
      std::ofstream file(temporary, std::ios::binary);
      ensure(file.good(), "EXPORT_FAILED", "无法创建导出临时文件");
      file << content;
      file.close();
      ensure(file.good(), "EXPORT_FAILED", "CSV写入失败");
      context_.inject("export_file_write");
      std::filesystem::rename(temporary, output);
      installed = true;
      return output;
    });
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    if (installed) {
      std::filesystem::remove(output, ignored);
    }
    throw;
  }
}
Json ReportingService::notifications(const std::string& token) {
  const auto actor = context_.authenticate(token);
  return context_.db.query(
      "SELECT id,business_event_id,content,created_at FROM notifications "
      "WHERE recipient_id=? ORDER BY created_at,id",
      {actor.id});
}
Json ReportingService::logs(const std::string& token, const std::string& actor_filter,
                            const std::string& action, Time from, Time until) {
  const auto actor = context_.authenticate(token);
  if (!actor.has(Role::Administrator)) {
    context_.requireRole(actor, Role::Organizer);
  }
  return context_.db.query(
      "SELECT a.* FROM audit_logs a LEFT JOIN events e ON e.id=a.event_id "
      "WHERE (?=1 OR e.owner_id=?) AND (?='' OR a.actor=?) AND (?='' OR a.action=?) "
      "AND a.occurred_at>=? AND a.occurred_at<? ORDER BY a.occurred_at,a.id",
      {static_cast<std::int64_t>(actor.has(Role::Administrator) ? 1 : 0), actor.id, actor_filter,
       actor_filter, action, action, from, until});
}
}  // namespace evently
