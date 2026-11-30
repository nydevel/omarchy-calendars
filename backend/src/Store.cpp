#include "Store.h"

#include "Paths.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <algorithm>

namespace oc::store {
namespace {

constexpr int kSchema = 1;
constexpr qsizetype kMaxConfigBytes = 2 * 1024 * 1024;
constexpr qsizetype kMaxCacheBytes = 64 * 1024 * 1024;

QString accountsFile() { return paths::configDir() + "/accounts.json"; }
QString queueFile() { return paths::stateDir() + "/queue.json"; }
QString statusFile() { return paths::stateDir() + "/sync.json"; }

bool safeAccountId(const QString& id) {
  static const QRegularExpression pattern("^[A-Za-z0-9_-]{1,64}$");
  return pattern.match(id).hasMatch();
}

QString accountDataDir(const QString& accountId) { return paths::dataDir() + "/events/" + accountId; }

QString cacheFile(const QString& accountId, const QString& calendarId) {
  return accountDataDir(accountId) + "/" + calendarKey(calendarId) + ".json";
}

Result<QJsonObject> readJson(const QString& path, qsizetype maxBytes) {
  auto bytes = paths::readFile(path, maxBytes);
  if (!bytes) return bytes.error();
  if (bytes->isEmpty()) return QJsonObject();
  QJsonParseError error;
  const QJsonDocument doc = QJsonDocument::fromJson(*bytes, &error);
  if (error.error != QJsonParseError::NoError || !doc.isObject())
    return Error::make("storage", "Corrupt file: " + path);
  const int schema = doc.object().value("schema").toInt(kSchema);
  if (schema > kSchema) return Error::make("storage", "File was written by a newer version: " + path);
  return doc.object();
}

Status writeJson(const QString& path, QJsonObject json) {
  json.insert("schema", kSchema);
  return paths::writePrivateFile(path, QJsonDocument(json).toJson(QJsonDocument::Compact));
}

const QList<QPair<Field, QString>>& fieldTable() {
  static const QList<QPair<Field, QString>> table{
      {Field::Title, "title"},         {Field::Description, "description"}, {Field::Location, "location"},
      {Field::Times, "times"},         {Field::Reminders, "reminders"},     {Field::Recurrence, "recurrence"},
  };
  return table;
}

}  // namespace

Result<QList<Account>> loadAccounts() {
  auto json = readJson(accountsFile(), kMaxConfigBytes);
  if (!json) return json.error();
  QList<Account> out;
  for (const QJsonValue& v : json->value("accounts").toArray()) {
    Account a = Account::fromJson(v.toObject());
    if (!safeAccountId(a.id) || a.provider.isEmpty()) continue;
    out.append(a);
    if (out.size() >= limits::kMaxAccounts) break;
  }
  return out;
}

Status saveAccounts(const QList<Account>& accounts) {
  QJsonArray list;
  for (const Account& a : accounts) list.append(a.toJson());
  return writeJson(accountsFile(), {{"accounts", list}});
}

QList<CalendarInfo> mergeCalendars(const QList<CalendarInfo>& known, const QList<CalendarInfo>& fetched) {
  QList<CalendarInfo> out;
  for (CalendarInfo c : fetched) {
    for (const CalendarInfo& k : known)
      if (k.id == c.id) {
        c.enabled = k.enabled;
        break;
      }
    out.append(c);
  }
  // Primary first, then by name, so the panel's list is stable.
  std::stable_sort(out.begin(), out.end(), [](const CalendarInfo& a, const CalendarInfo& b) {
    if (a.primary != b.primary) return a.primary;
    return a.name.localeAwareCompare(b.name) < 0;
  });
  return out;
}

Result<CalendarCache> loadCache(const QString& accountId, const QString& calendarId) {
  CalendarCache cache;
  cache.calendarId = calendarId;
  if (!safeAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  auto json = readJson(cacheFile(accountId, calendarId), kMaxCacheBytes);
  if (!json) return json.error();
  if (json->value("calendar").toString() != calendarId) return cache;  // empty or a hash collision
  cache.syncedAt = json->value("syncedAt").toString().left(64);
  for (const QJsonValue& v : json->value("ranges").toArray()) {
    const QJsonArray pair = v.toArray();
    const QDate from = QDate::fromString(pair.at(0).toString(), Qt::ISODate);
    const QDate to = QDate::fromString(pair.at(1).toString(), Qt::ISODate);
    if (from.isValid() && to.isValid() && from < to) cache.ranges.append({from, to});
  }
  for (const QJsonValue& v : json->value("events").toArray()) {
    Event e = Event::fromJson(v.toObject());
    if (e.id.isEmpty()) continue;
    if (e.allDay ? !e.startDate.isValid() : !e.start.isValid()) continue;
    cache.events.append(e);
    if (cache.events.size() >= limits::kMaxEventsPerCalendar) break;
  }
  return cache;
}

Status saveCache(const QString& accountId, const CalendarCache& cache) {
  if (!safeAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  QJsonArray ranges;
  for (const DateRange& r : cache.ranges)
    ranges.append(QJsonArray{r.from.toString(Qt::ISODate), r.to.toString(Qt::ISODate)});
  QJsonArray events;
  for (const Event& e : cache.events) events.append(e.toJson());
  return writeJson(cacheFile(accountId, cache.calendarId),
                   {{"calendar", cache.calendarId}, {"syncedAt", cache.syncedAt}, {"ranges", ranges}, {"events", events}});
}

Status removeAccountData(const QString& accountId) {
  if (!safeAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  QDir dir(accountDataDir(accountId));
  if (dir.exists() && !dir.removeRecursively()) return Error::make("storage", "Cannot remove cached events");
  return Status::success();
}

Status removeCalendarCache(const QString& accountId, const QString& calendarId) {
  if (!safeAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  return paths::removeFile(cacheFile(accountId, calendarId));
}

void mergeWindow(CalendarCache& cache, const QDate& from, const QDate& to, const QList<Event>& fetched) {
  QList<Event> kept;
  for (const Event& e : cache.events)
    if (!e.overlaps(from, to)) kept.append(e);
  kept.append(fetched);
  std::stable_sort(kept.begin(), kept.end(),
                   [](const Event& a, const Event& b) { return a.startInstant() < b.startInstant(); });
  if (kept.size() > limits::kMaxEventsPerCalendar) kept.resize(limits::kMaxEventsPerCalendar);
  cache.events = kept;

  // Union of covered windows, merging overlapping and adjacent ones.
  QList<DateRange> ranges = cache.ranges;
  ranges.append({from, to});
  std::sort(ranges.begin(), ranges.end(), [](const DateRange& a, const DateRange& b) { return a.from < b.from; });
  QList<DateRange> merged;
  for (const DateRange& r : ranges) {
    if (!merged.isEmpty() && r.from <= merged.last().to) merged.last().to = std::max(merged.last().to, r.to);
    else merged.append(r);
  }
  cache.ranges = merged;
}

bool covers(const CalendarCache& cache, const QDate& from, const QDate& to) {
  for (const DateRange& r : cache.ranges)
    if (r.from <= from && r.to >= to) return true;
  return false;
}

QStringList fieldNames(const QSet<Field>& fields) {
  QStringList out;
  for (const auto& [field, name] : fieldTable())
    if (fields.contains(field)) out.append(name);
  return out;
}

QSet<Field> fieldsFromNames(const QStringList& names) {
  QSet<Field> out;
  for (const auto& [field, name] : fieldTable())
    if (names.contains(name)) out.insert(field);
  return out;
}

QJsonObject Operation::toJson() const {
  return {
      {"id", id},
      {"kind", kind},
      {"account", accountId},
      {"calendar", calendarId},
      {"eventId", eventId},
      {"scope", scope},
      {"draft", draft.toJson()},
      {"fields", QJsonArray::fromStringList(fieldNames(fields))},
      {"etag", etag},
      {"createdAt", createdAt},
      {"attempts", attempts},
      {"state", state},
      {"errorCode", errorCode},
      {"errorMessage", errorMessage},
  };
}

Operation Operation::fromJson(const QJsonObject& json) {
  Operation op;
  op.id = json.value("id").toString().left(64);
  op.kind = json.value("kind").toString().left(16);
  op.accountId = json.value("account").toString().left(80);
  op.calendarId = json.value("calendar").toString().left(limits::kMaxIdentifier);
  op.eventId = json.value("eventId").toString().left(limits::kMaxIdentifier);
  op.scope = json.value("scope").toString("instance").left(16);
  op.draft = EventDraft::fromJson(json.value("draft").toObject());
  QStringList names;
  for (const QJsonValue& v : json.value("fields").toArray()) names.append(v.toString());
  op.fields = fieldsFromNames(names);
  op.etag = json.value("etag").toString().left(256);
  op.createdAt = json.value("createdAt").toString().left(64);
  op.attempts = std::clamp(json.value("attempts").toInt(), 0, 1000000);
  op.state = json.value("state").toString("pending") == "failed" ? "failed" : "pending";
  op.errorCode = json.value("errorCode").toString().left(64);
  op.errorMessage = json.value("errorMessage").toString().left(500);
  return op;
}

Result<QList<Operation>> loadQueue() {
  auto json = readJson(queueFile(), kMaxConfigBytes * 4);
  if (!json) return json.error();
  QList<Operation> out;
  for (const QJsonValue& v : json->value("operations").toArray()) {
    Operation op = Operation::fromJson(v.toObject());
    if (op.id.isEmpty() || !safeAccountId(op.accountId)) continue;
    if (op.kind != "create" && op.kind != "update" && op.kind != "delete") continue;
    out.append(op);
    if (out.size() >= limits::kMaxQueuedOperations) break;
  }
  return out;
}

Status saveQueue(const QList<Operation>& operations) {
  QJsonArray list;
  for (const Operation& op : operations) list.append(op.toJson());
  return writeJson(queueFile(), {{"operations", list}});
}

Result<QMap<QString, AccountStatus>> loadStatus() {
  auto json = readJson(statusFile(), kMaxConfigBytes);
  if (!json) return json.error();
  QMap<QString, AccountStatus> out;
  const QJsonObject accounts = json->value("accounts").toObject();
  for (auto it = accounts.begin(); it != accounts.end(); ++it) {
    if (!safeAccountId(it.key())) continue;
    const QJsonObject o = it.value().toObject();
    out.insert(it.key(), {o.value("lastSync").toString().left(64), o.value("lastAttempt").toString().left(64),
                          o.value("errorCode").toString().left(64), o.value("errorMessage").toString().left(500)});
  }
  return out;
}

Status saveStatus(const QMap<QString, AccountStatus>& status) {
  QJsonObject accounts;
  for (auto it = status.begin(); it != status.end(); ++it)
    accounts.insert(it.key(), QJsonObject{{"lastSync", it->lastSync},
                                          {"lastAttempt", it->lastAttempt},
                                          {"errorCode", it->errorCode},
                                          {"errorMessage", it->errorMessage}});
  return writeJson(statusFile(), {{"accounts", accounts}});
}

}  // namespace oc::store
