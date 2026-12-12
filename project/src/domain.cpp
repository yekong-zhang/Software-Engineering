#include "evently/domain.hpp"
#include "evently/capacity.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace evently {
namespace {
std::string hex(const unsigned char* bytes, std::size_t size) {
  constexpr char kDigits[] = "0123456789abcdef";
  std::string result;
  result.reserve(size * 2);
  for (std::size_t index = 0; index < size; ++index) {
    result.push_back(kDigits[bytes[index] >> 4]);
    result.push_back(kDigits[bytes[index] & 15]);
  }
  return result;
}

bool leap(int year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }

// Days from civil date to the Unix epoch; independent of process timezone.
Time daysFromCivil(int year, unsigned month, unsigned day) {
  year -= month <= 2 ? 1 : 0;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const auto year_of_era = static_cast<unsigned>(year - era * 400);
  const auto shifted_month = month > 2 ? month - 3 : month + 9;
  const unsigned day_of_year = (153 * shifted_month + 2) / 5 + day - 1;
  const unsigned day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return static_cast<Time>(era) * 146097 + day_of_era - 719468;
}
}  // namespace

Error::Error(std::string code, const std::string& message)
    : std::runtime_error(message), code_(std::move(code)) {}
const std::string& Error::code() const noexcept { return code_; }

void ensure(bool condition, const std::string& code, const std::string& message) {
  if (!condition) {
    throw Error(code, message);
  }
}

void requireText(const std::string& text, const std::string& field, std::size_t limit) {
  ensure(!text.empty() && text.size() <= limit, "INVALID_INPUT", field + "长度不合法");
  ensure(text.find('\0') == std::string::npos, "INVALID_INPUT", field + "包含无效字符");
  ensure(text.find_first_not_of(" \t\r\n") != std::string::npos, "INVALID_INPUT",
         field + "不能为空白");
}

bool User::has(Role role) const {
  for (const auto candidate : roles) {
    if (candidate == role) {
      return true;
    }
  }
  return false;
}

std::string toString(Role value) {
  switch (value) {
    case Role::Participant:
      return "PARTICIPANT";
    case Role::Organizer:
      return "ORGANIZER";
    case Role::Checker:
      return "CHECKER";
    case Role::Administrator:
      return "ADMIN";
  }
  throw Error("INVALID_ROLE", "未知角色");
}

Role parseRole(const std::string& value) {
  if (value == "PARTICIPANT") {
    return Role::Participant;
  }
  if (value == "ORGANIZER") {
    return Role::Organizer;
  }
  if (value == "CHECKER") {
    return Role::Checker;
  }
  if (value == "ADMIN") {
    return Role::Administrator;
  }
  throw Error("INVALID_ROLE", "角色须为 PARTICIPANT/ORGANIZER/CHECKER/ADMIN");
}

std::string toString(EventStatus value) {
  switch (value) {
    case EventStatus::Draft:
      return "DRAFT";
    case EventStatus::Pending:
      return "PENDING";
    case EventStatus::Rejected:
      return "REJECTED";
    case EventStatus::Published:
      return "PUBLISHED";
    case EventStatus::Cancelled:
      return "CANCELLED";
    case EventStatus::Ended:
      return "ENDED";
  }
  throw Error("INVALID_STATE", "未知活动状态");
}

std::string toString(RegistrationStatus value) {
  switch (value) {
    case RegistrationStatus::Registered:
      return "REGISTERED";
    case RegistrationStatus::Waiting:
      return "WAITING";
    case RegistrationStatus::Cancelled:
      return "CANCELLED";
    case RegistrationStatus::CheckedIn:
      return "CHECKED_IN";
    case RegistrationStatus::Absent:
      return "ABSENT";
    case RegistrationStatus::EventCancelled:
      return "EVENT_CANCELLED";
    case RegistrationStatus::WaitlistExpired:
      return "WAITLIST_EXPIRED";
  }
  throw Error("INVALID_STATE", "未知报名状态");
}

void SessionSpec::validate() const {
  requireText(name, "场次名称");
  requireText(city, "城市");
  requireText(location, "地点", 500);
  ensure(start >= 0 && start < end, "INVALID_TIME", "场次开始必须早于结束");
  ensure(signup_start >= 0 && signup_start < signup_end, "INVALID_TIME", "报名时段不合法");
  ensure(check_start >= 0 && check_start < check_end, "INVALID_TIME", "验票时段不合法");
  ensure(signup_end <= check_start, "INVALID_TIME", "报名截止不得晚于验票开始");
  ensure(check_end <= end, "INVALID_TIME", "验票截止不得晚于场次结束");
}

Json SessionSpec::json() const {
  return {{"name", name},
          {"city", city},
          {"location", location},
          {"start", start},
          {"end", end},
          {"signup_start", signup_start},
          {"signup_end", signup_end},
          {"check_start", check_start},
          {"check_end", check_end}};
}

SessionSpec SessionSpec::fromJson(const Json& data) {
  for (const std::string key :
       {"start", "end", "signup_start", "signup_end", "check_start", "check_end"}) {
    ensure(data.at(key).is_number_integer(), "INVALID_TIME", "时间必须为整数UTC秒");
  }

  return {data.at("name").get<std::string>(),
          data.at("city").get<std::string>(),
          data.at("location").get<std::string>(),
          data.at("start").get<Time>(),
          data.at("end").get<Time>(),
          data.at("signup_start").get<Time>(),
          data.at("signup_end").get<Time>(),
          data.at("check_start").get<Time>(),
          data.at("check_end").get<Time>()};
}

void TicketSpec::validate() const {
  requireText(name, "票种名称");
  requireText(description, "票种说明", 2000);
  ensure(validCapacity(capacity), "INVALID_CAPACITY", "容量须为1至100000");
}
Json TicketSpec::json() const {
  return {{"name", name}, {"description", description}, {"capacity", capacity}};
}
TicketSpec TicketSpec::fromJson(const Json& data) {
  ensure(data.at("capacity").is_number_integer(), "INVALID_CAPACITY", "容量必须是整数");

  return {data.at("name").get<std::string>(), data.at("description").get<std::string>(),
          data.at("capacity").get<std::int64_t>()};
}

Time systemTime() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Time parseTime(const std::string& text) {
  // Explicit timezone is mandatory; accepting local ambiguous dates breaks deadlines.
  ensure(text.size() == 20 || text.size() == 25, "INVALID_TIME", "请输入带时区的ISO时间");
  ensure(text[4] == '-' && text[7] == '-' && text[10] == 'T' && text[13] == ':' && text[16] == ':',
         "INVALID_TIME", "格式为2026-12-01T09:00:00+08:00");
  auto number = [&](std::size_t offset, std::size_t count) {
    int result = 0;
    for (std::size_t i = offset; i < offset + count; ++i) {
      ensure(text[i] >= '0' && text[i] <= '9', "INVALID_TIME", "时间包含非数字字段");
      result = result * 10 + text[i] - '0';
    }
    return result;
  };
  const int year = number(0, 4);
  const int month = number(5, 2);
  const int day = number(8, 2);
  const int hour = number(11, 2);
  const int minute = number(14, 2);
  const int second = number(17, 2);
  const std::array<int, 12> lengths = {31, leap(year) ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30,
                                       31};
  ensure(year >= 1970 && year <= 9999 && month >= 1 && month <= 12, "INVALID_TIME",
         "日期超出支持范围");
  ensure(day >= 1 && day <= lengths.at(static_cast<std::size_t>(month - 1)) && hour < 24 &&
             minute < 60 && second < 60,
         "INVALID_TIME", "日期或时分秒无效");
  int offset = 0;
  if (text.size() == 20) {
    ensure(text[19] == 'Z', "INVALID_TIME", "时间必须带Z或时区偏移");
  } else {
    ensure((text[19] == '+' || text[19] == '-') && text[22] == ':', "INVALID_TIME", "时区格式无效");
    const int hours = number(20, 2);
    const int minutes = number(23, 2);
    ensure(hours <= 14 && minutes < 60 && (hours != 14 || minutes == 0), "INVALID_TIME",
           "时区偏移无效");
    offset = (hours * 60 + minutes) * 60 * (text[19] == '+' ? 1 : -1);
  }
  return daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day)) * 86400 +
         hour * 3600 + minute * 60 + second - offset;
}

std::string formatTime(Time time) {
  const auto value = static_cast<std::time_t>(time);
  std::tm calendar{};
#ifdef _WIN32
  gmtime_s(&calendar, &value);
#else
  gmtime_r(&value, &calendar);
#endif
  std::ostringstream stream;
  stream << std::put_time(&calendar, "%Y-%m-%dT%H:%M:%SZ");
  return stream.str();
}

std::string randomId() {
  std::array<unsigned char, 16> bytes{};
  ensure(RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) == 1, "CRYPTO_ERROR",
         "安全随机数生成失败");
  return hex(bytes.data(), bytes.size());
}

std::string sha256(const std::string& text) {
  std::array<unsigned char, EVP_MAX_MD_SIZE> output{};
  unsigned int length = 0;
  ensure(EVP_Digest(text.data(), text.size(), output.data(), &length, EVP_sha256(), nullptr) == 1,
         "CRYPTO_ERROR", "摘要计算失败");
  return hex(output.data(), length);
}

std::string passwordHash(const std::string& password, const std::string& salt) {
  std::array<unsigned char, 32> output{};
  ensure(password.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max()),
         "INVALID_INPUT", "密码过长");
  ensure(PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                           reinterpret_cast<const unsigned char*>(salt.data()),
                           static_cast<int>(salt.size()), 210000, EVP_sha256(),
                           static_cast<int>(output.size()), output.data()) == 1,
         "CRYPTO_ERROR", "密码摘要计算失败");
  return hex(output.data(), output.size());
}

bool secureEqual(const std::string& left, const std::string& right) {
  return left.size() == right.size() && CRYPTO_memcmp(left.data(), right.data(), left.size()) == 0;
}
std::string requestHash(const std::vector<std::string>& parts) {
  std::string canonical;
  for (const auto& part : parts) {
    canonical += std::to_string(part.size()) + ":" + part;
  }
  return sha256(canonical);
}
}  // namespace evently
