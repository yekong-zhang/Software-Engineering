#ifndef EVENTLY_DOMAIN_HPP_
#define EVENTLY_DOMAIN_HPP_

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "json.hpp"

namespace evently {
using Json = nlohmann::json;
using Time = std::int64_t;
using Clock = std::function<Time()>;

// Codes, rather than translated labels, are persisted in the database.
enum class Role { Participant, Organizer, Checker, Administrator };
enum class EventStatus { Draft, Pending, Rejected, Published, Cancelled, Ended };
enum class RegistrationStatus {
  Registered,
  Waiting,
  Cancelled,
  CheckedIn,
  Absent,
  EventCancelled,
  WaitlistExpired
};

class Error : public std::runtime_error {
 public:
  Error(std::string code, const std::string& message);
  const std::string& code() const noexcept;

 private:
  std::string code_;
};

struct User {
  std::string id;
  std::string account;
  std::vector<Role> roles;
  bool has(Role role) const;
};

struct Event {
  std::string id;
  std::string owner_id;
  std::string name;
  std::string description;
  std::string category;
  EventStatus status = EventStatus::Draft;
  std::int64_t version = 0;
};

struct SessionSpec {
  std::string name;
  std::string city;
  std::string location;
  Time start = 0;
  Time end = 0;
  Time signup_start = 0;
  Time signup_end = 0;
  Time check_start = 0;
  Time check_end = 0;
  void validate() const;
  Json json() const;
  static SessionSpec fromJson(const Json& data);
};

struct TicketSpec {
  std::string name;
  std::string description;
  std::int64_t capacity = 1;
  void validate() const;
  Json json() const;
  static TicketSpec fromJson(const Json& data);
};

struct Registration {
  std::string id;
  std::string user_id;
  std::string session_id;
  std::string ticket_id;
  RegistrationStatus status = RegistrationStatus::Waiting;
  bool active = true;
  std::string credential;
  std::int64_t queue_no = 0;
};

// These prototype choices are documented separately from confirmed requirements.
struct Policy {
  Time login_lifetime = 8 * 60 * 60;
  bool include_signup_start = true;
  bool include_check_end = false;
};

std::string toString(Role value);
Role parseRole(const std::string& value);
std::string toString(EventStatus value);
std::string toString(RegistrationStatus value);
Time systemTime();
Time parseTime(const std::string& text);
std::string formatTime(Time time);
std::string randomId();
std::string sha256(const std::string& text);
std::string passwordHash(const std::string& password, const std::string& salt);
bool secureEqual(const std::string& left, const std::string& right);
void ensure(bool condition, const std::string& code, const std::string& message);
void requireText(const std::string& text, const std::string& field, std::size_t limit = 200);
std::string requestHash(const std::vector<std::string>& parts);
}  // namespace evently
#endif  // EVENTLY_DOMAIN_HPP_
