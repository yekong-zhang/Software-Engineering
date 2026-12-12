#ifndef EVENTLY_APPLICATION_HPP_
#define EVENTLY_APPLICATION_HPP_

#include <functional>
#include <string>
#include <type_traits>
#include <utility>

#include "evently/database.hpp"
#include "evently/domain.hpp"

namespace evently {
class Context {
 public:
  explicit Context(const std::string& path, Clock clock = systemTime, Policy policy = {});
  Database db;
  Clock clock;
  Policy policy;
  // A test-only injection seam; production CLI never installs a fault hook.
  std::function<void(const std::string&)> fault;
  User authenticate(const std::string& token);
  void requireRole(const User& actor, Role role) const;
  Json ownEvent(const User& actor, const std::string& id);
  Json ticketScope(const std::string& ticket_id);
  std::string eventForObject(const std::string& object_id);
  void audit(const std::string& actor, const std::string& action, const std::string& object,
             const std::string& result);
  void emit(const std::string& kind, const std::string& event_id, const Json& recipients,
            const std::string& content);
  void inject(const std::string& point) const;
  std::int64_t occupied(const std::string& ticket_id);
  void available(const Json& scope, bool signup);
  Json registration(const std::string& id);
  Json cached(const User& actor, const std::string& operation, const std::string& key,
              const std::string& hash);
  void remember(const User& actor, const std::string& operation, const std::string& key,
                const std::string& hash, const std::string& registration_id);
  void promote(const std::string& ticket_id);

  template <typename Function>
  auto write(const std::string& token, const std::string& action, const std::string& object,
             Function&& function) {
    using Result = std::invoke_result_t<Function, User>;
    Transaction transaction(db);
    std::string actor_id = "UNAUTHENTICATED";
    try {
      User actor = authenticate(token);
      actor_id = actor.id;
      if constexpr (std::is_void_v<Result>) {
        function(actor);
        audit(actor.id, action, object, "SUCCESS");
        inject("before_commit");
        transaction.commit();
      } else {
        Result result = function(actor);
        audit(actor.id, action, object, "SUCCESS");
        inject("before_commit");
        transaction.commit();
        return result;
      }
    } catch (...) {
      transaction.rollback();
      // Failure logging must never turn a failed operation into a successful one.
      try {
        Transaction log_transaction(db);
        audit(actor_id, action, object, "FAILED");
        log_transaction.commit();
      } catch (const std::exception&) {
        // The original error remains authoritative if the database is unavailable.
      }
      throw;
    }
  }
};

class AuthService {
 public:
  explicit AuthService(Context& context) : context_(context) {}
  Json registerUser(const std::string& account, const std::string& password);
  Json bootstrap(const std::string& account, const std::string& password);
  Json login(const std::string& account, const std::string& password);
  void logout(const std::string& token);
  Json me(const std::string& token);
  Json users(const std::string& token);
  void assignRole(const std::string& token, const std::string& user_id, Role role);
  void removeRole(const std::string& token, const std::string& user_id, Role role);

 private:
  Json insertUser(const std::string& account, const std::string& password);
  Context& context_;
};

class CatalogService {
 public:
  explicit CatalogService(Context& context) : context_(context) {}
  Json create(const std::string& token, const std::string& name, const std::string& category,
              const std::string& description);
  Json editDraft(const std::string& token, const std::string& event_id, const Json& patch);
  Json addSession(const std::string& token, const std::string& event_id, const SessionSpec& spec);
  Json addTicket(const std::string& token, const std::string& session_id, const TicketSpec& spec);
  Json submit(const std::string& token, const std::string& event_id);
  Json requestChange(const std::string& token, const std::string& event_id, const Json& patch);
  Json review(const std::string& token, const std::string& review_id, bool approved,
              const std::string& reason);
  Json reviews(const std::string& token);
  Json changes(const std::string& token, const std::string& event_id);
  Json search(const std::string& keyword, const std::string& city, const std::string& category,
              Time from, Time until);
  Json mine(const std::string& token);
  Json detail(const std::string& token, const std::string& event_id);
  Json cancel(const std::string& token, const std::string& kind, const std::string& object_id,
              const std::string& reason);
  void authorize(const std::string& token, const std::string& session_id,
                 const std::string& checker_id, bool active);

 private:
  Json insertSession(const std::string& event_id, const SessionSpec& spec);
  Json insertTicket(const std::string& session_id, const TicketSpec& spec);
  void applyPatch(const Json& event, const Json& patch);
  void validateComplete(const std::string& event_id);
  Context& context_;
};

class BookingService {
 public:
  explicit BookingService(Context& context) : context_(context) {}
  Json signup(const std::string& token, const std::string& ticket_id, const std::string& name,
              const std::string& contact, const std::string& key);
  Json joinWaitlist(const std::string& token, const std::string& ticket_id, const std::string& name,
                    const std::string& contact, const std::string& key);
  Json cancel(const std::string& token, const std::string& registration_id, const std::string& key);
  Json withdraw(const std::string& token, const std::string& registration_id,
                const std::string& key);
  Json mine(const std::string& token);
  Json credential(const std::string& token, const std::string& registration_id);

 private:
  Json apply(const std::string& token, const std::string& ticket_id, const std::string& name,
             const std::string& contact, const std::string& key, bool waiting);
  Context& context_;
};

class AttendanceService {
 public:
  explicit AttendanceService(Context& context) : context_(context) {}
  Json check(const std::string& token, const std::string& session_id,
             const std::string& credential);

 private:
  Context& context_;
};

class ReportingService {
 public:
  explicit ReportingService(Context& context) : context_(context) {}
  Json statistics(const std::string& token, const std::string& event_id);
  Json platform(const std::string& token);
  Json roster(const std::string& token, const std::string& event_id, const std::string& session_id,
              const std::string& ticket_id, const std::string& status);
  std::string exportCsv(const std::string& token, const std::string& event_id,
                        const std::string& session_id, const std::string& ticket_id,
                        const std::string& status);
  std::string exportFile(const std::string& token, const std::string& event_id,
                         const std::string& session_id, const std::string& ticket_id,
                         const std::string& status, const std::string& output);
  Json notifications(const std::string& token);
  Json logs(const std::string& token, const std::string& actor, const std::string& action,
            Time from, Time until);

 private:
  Json rosterRows(const User& actor, const std::string& event_id, const std::string& session_id,
                  const std::string& ticket_id, const std::string& status);
  Context& context_;
};

class WorkerService {
 public:
  explicit WorkerService(Context& context) : context_(context) {}
  Json run(const std::string& token);
  Json dispatch(const std::string& token);

 private:
  Context& context_;
};

class Application {
 public:
  explicit Application(const std::string& path, Clock clock = systemTime, Policy policy = {});
  Context context;
  AuthService auth;
  CatalogService catalog;
  BookingService booking;
  AttendanceService attendance;
  ReportingService reporting;
  WorkerService worker;
};
Json seedDemo(Application& app);
int runCli(int argc, char** argv);
}  // namespace evently
#endif  // EVENTLY_APPLICATION_HPP_
