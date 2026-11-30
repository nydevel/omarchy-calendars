// Shared error and result types, and the bounds every input is checked
// against. Everything the backend reads from the network, from disk or from
// the panel is untrusted and goes through these limits.
#pragma once

#include <QString>
#include <optional>
#include <utility>
#include <variant>

namespace oc {

namespace limits {
constexpr qsizetype kMaxResponseBytes = 8 * 1024 * 1024;
constexpr qsizetype kMaxStdinBytes = 256 * 1024;
constexpr qsizetype kMaxTitle = 1024;
constexpr qsizetype kMaxDescription = 16 * 1024;
constexpr qsizetype kMaxLocation = 2048;
constexpr qsizetype kMaxIdentifier = 1024;
constexpr qsizetype kMaxUrl = 2048;
constexpr int kMaxCalendarsPerAccount = 200;
constexpr int kMaxEventsPerCalendar = 20000;
constexpr int kMaxAccounts = 32;
constexpr int kMaxReminders = 5;
constexpr int kMaxReminderMinutes = 40320;  // four weeks, Google's own limit
constexpr int kMaxPages = 40;
constexpr int kMaxQueuedOperations = 500;
}  // namespace limits

// A failure the panel can show. `code` is stable and machine-readable; the
// panel translates it. `message` is English detail for logs.
struct Error {
  QString code;
  QString message;
  int httpStatus = 0;
  // Worth retrying later without user action (network down, 5xx, 429).
  bool transient = false;

  static Error make(QString code, QString message, bool transient = false) {
    Error e;
    e.code = std::move(code);
    e.message = std::move(message);
    e.transient = transient;
    return e;
  }
};

template <typename T>
class Result {
 public:
  Result(T value) : data_(std::move(value)) {}
  Result(Error error) : data_(std::move(error)) {}

  bool ok() const { return std::holds_alternative<T>(data_); }
  explicit operator bool() const { return ok(); }
  T& value() { return std::get<T>(data_); }
  const T& value() const { return std::get<T>(data_); }
  T& operator*() { return value(); }
  T* operator->() { return &value(); }
  const Error& error() const { return std::get<Error>(data_); }

 private:
  std::variant<T, Error> data_;
};

// Result for operations that return nothing on success.
class Status {
 public:
  Status() = default;
  Status(Error error) : error_(std::move(error)) {}
  static Status success() { return {}; }

  bool ok() const { return !error_.has_value(); }
  explicit operator bool() const { return ok(); }
  const Error& error() const { return *error_; }

 private:
  std::optional<Error> error_;
};

}  // namespace oc
