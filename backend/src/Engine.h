// The calendar engine: pulls remote changes into the cache, sends queued
// local changes, and builds the view the panel reads (cache with pending
// local changes laid over it).
//
// Edits are queued first and sent second, so nothing typed in the panel is
// lost to a dropped connection. The queue coalesces: editing an event that
// has not been sent yet rewrites the pending operation instead of adding a
// second one, and deleting it cancels the create outright.
#pragma once

#include "Common.h"
#include "Http.h"
#include "Model.h"
#include "SecretStore.h"
#include "Store.h"

#include <QJsonObject>
#include <functional>

namespace oc {

// Builds a provider for an account; replaced in tests.
using ProviderFactory = std::function<Result<std::unique_ptr<Provider>>(const Account&)>;

class Engine {
 public:
  explicit Engine(ProviderFactory factory);

  // Default window: a month back, a year ahead.
  static QDate defaultFrom();
  static QDate defaultTo();

  // Sends the queue, then refreshes calendars and events in [from, to).
  // With `accountId` set only that account is pulled.
  Result<QJsonObject> sync(const QDate& from, const QDate& to, const QString& accountId = {});
  // Sends pending operations. Stops for an account at its first transient
  // failure, so later edits never overtake earlier ones.
  Result<QJsonObject> push();

  // Queue a change described by the panel's JSON.
  Result<QJsonObject> create(const QJsonObject& input);
  Result<QJsonObject> update(const QJsonObject& input);
  Result<QJsonObject> remove(const QJsonObject& input);
  Status discard(const QString& operationId);
  Status retry(const QString& operationId);

  // Events overlapping [from, to) across enabled calendars, with pending
  // changes applied, plus calendar metadata for colors and permissions.
  Result<QJsonObject> events(const QDate& from, const QDate& to);

  Result<QJsonObject> status();

 private:
  struct Visible {
    Event event;
    QString accountId;
    QString calendarId;
    QString pending;  // create, update, delete or empty
    QString operationId;
    bool failed = false;
  };

  Result<QList<Visible>> visibleEvents(const QList<Account>& accounts, const QDate& from, const QDate& to);
  Result<Visible> findVisible(const QList<Account>& accounts, const QString& accountId, const QString& calendarId,
                              const QString& eventId);
  Status applyResultToCache(const store::Operation& op, const std::optional<Event>& result);

  ProviderFactory factory_;
};

// Reminders that fall due now, for `notify`.
struct DueReminder {
  QString key;
  QString title;
  QString location;
  QDateTime start;
  QDateTime end;
  bool allDay = false;
  int minutesBefore = 0;
};

QList<DueReminder> dueReminders(const QJsonArray& events, const QDateTime& now, int graceMinutes);

}  // namespace oc
