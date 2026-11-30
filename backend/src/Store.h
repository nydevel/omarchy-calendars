// Local persistence: accounts, the per-calendar event cache, the outgoing
// queue and per-account sync status. All files are JSON with a schema
// number, written atomically with mode 0600.
#pragma once

#include "Common.h"
#include "Model.h"
#include "providers/Provider.h"

#include <QDate>
#include <QJsonObject>
#include <QList>
#include <QPair>

namespace oc::store {

// ---- Accounts ($XDG_CONFIG_HOME/omarchy-calendars/accounts.json)
Result<QList<Account>> loadAccounts();
Status saveAccounts(const QList<Account>& accounts);

// Carries the user's show/hide choices over to a fresh calendar list.
QList<CalendarInfo> mergeCalendars(const QList<CalendarInfo>& known, const QList<CalendarInfo>& fetched);

// ---- Event cache ($XDG_DATA_HOME/omarchy-calendars/events/<account>/<calendar>.json)
struct DateRange {
  QDate from;
  QDate to;  // exclusive
};

struct CalendarCache {
  QString calendarId;
  QList<DateRange> ranges;  // date windows the cache holds complete data for
  QString syncedAt;
  QList<Event> events;
};

Result<CalendarCache> loadCache(const QString& accountId, const QString& calendarId);
Status saveCache(const QString& accountId, const CalendarCache& cache);
Status removeAccountData(const QString& accountId);
Status removeCalendarCache(const QString& accountId, const QString& calendarId);

// Replaces everything that overlaps [from, to) with `fetched` and records
// the window as covered.
void mergeWindow(CalendarCache& cache, const QDate& from, const QDate& to, const QList<Event>& fetched);
bool covers(const CalendarCache& cache, const QDate& from, const QDate& to);

// ---- Outgoing queue ($XDG_STATE_HOME/omarchy-calendars/queue.json)
struct Operation {
  QString id;
  QString kind;  // create, update, delete
  QString accountId;
  QString calendarId;
  QString eventId;  // target occurrence or series
  QString scope;    // instance or series
  EventDraft draft;
  QSet<Field> fields;
  QString etag;
  QString createdAt;
  int attempts = 0;
  QString state = "pending";  // pending, failed
  QString errorCode;
  QString errorMessage;

  QJsonObject toJson() const;
  static Operation fromJson(const QJsonObject& json);
};

Result<QList<Operation>> loadQueue();
Status saveQueue(const QList<Operation>& operations);

QStringList fieldNames(const QSet<Field>& fields);
QSet<Field> fieldsFromNames(const QStringList& names);

// ---- Sync status ($XDG_STATE_HOME/omarchy-calendars/sync.json)
struct AccountStatus {
  QString lastSync;     // last fully successful pull
  QString lastAttempt;
  QString errorCode;    // empty when the last attempt succeeded
  QString errorMessage;
};

Result<QMap<QString, AccountStatus>> loadStatus();
Status saveStatus(const QMap<QString, AccountStatus>& status);

}  // namespace oc::store
