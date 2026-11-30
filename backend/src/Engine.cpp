#include "Engine.h"

#include <QJsonArray>
#include <QMap>
#include <QTimeZone>
#include <map>

namespace oc {
namespace {

QString nowIso() { return isoUtc(QDateTime::currentDateTimeUtc()); }

QDateTime localMidnight(const QDate& date) { return QDateTime(date, QTime(0, 0), QTimeZone::LocalTime).toUTC(); }

QString uidFor(const QString& accountId, const QString& calendarId, const QString& eventId) {
  return accountId + ":" + calendarKey(calendarId) + ":" + eventId;
}

Error errorFrom(const QString& code, const QString& message) { return Error::make(code, message); }

QJsonObject errorJson(const Error& e) { return {{"code", e.code}, {"message", e.message}}; }

Event eventFromDraft(const EventDraft& draft) {
  Event e;
  e.id = draft.id;
  draft.applyTo(e, true);
  e.recurrence = draft.recurrence;
  e.status = "confirmed";
  return e;
}

// Which fields of `current` the draft changes. Times and the repeat rule
// may only change for a single, non-recurring event or one occurrence.
QSet<Field> changedFields(const Event& current, const EventDraft& draft, bool series) {
  QSet<Field> fields;
  if (current.title != draft.title) fields.insert(Field::Title);
  if (current.description != draft.description) fields.insert(Field::Description);
  if (current.location != draft.location) fields.insert(Field::Location);
  if (current.reminders != draft.reminders) fields.insert(Field::Reminders);
  if (!series) {
    const bool timesDiffer = current.allDay != draft.allDay ||
                             (draft.allDay ? (current.startDate != draft.startDate || current.endDate != draft.endDate)
                                           : (current.start != draft.start || current.end != draft.end));
    if (timesDiffer) fields.insert(Field::Times);
    if (current.recurringEventId.isEmpty() && current.recurrence != draft.recurrence) fields.insert(Field::Recurrence);
  }
  return fields;
}

struct Target {
  QString accountId;
  QString calendarId;
  QString eventId;
  QString scope;
};

Result<Target> parseTarget(const QJsonObject& input) {
  Target t;
  t.accountId = input.value("account").toString();
  t.calendarId = input.value("calendar").toString();
  t.eventId = input.value("id").toString();
  t.scope = input.value("scope").toString("instance");
  if (t.accountId.isEmpty() || t.calendarId.isEmpty() || t.eventId.isEmpty() || t.eventId.size() > limits::kMaxIdentifier)
    return errorFrom("invalid", "The event reference is incomplete");
  if (t.scope != "instance" && t.scope != "series") return errorFrom("invalid", "Unknown edit scope");
  return t;
}

Result<const CalendarInfo*> writableCalendar(const QList<Account>& accounts, const QString& accountId,
                                             const QString& calendarId) {
  for (const Account& a : accounts) {
    if (a.id != accountId) continue;
    const CalendarInfo* c = a.calendar(calendarId);
    if (!c) return errorFrom("not_found", "The calendar is not available");
    if (!c->writable()) return errorFrom("read_only", "The calendar is read-only");
    return c;
  }
  return errorFrom("not_found", "The account is not connected");
}

}  // namespace

Engine::Engine(ProviderFactory factory) : factory_(std::move(factory)) {}

QDate Engine::defaultFrom() { return QDate::currentDate().addMonths(-1); }
QDate Engine::defaultTo() { return QDate::currentDate().addYears(1); }

Result<QList<Engine::Visible>> Engine::visibleEvents(const QList<Account>& accounts, const QDate& from, const QDate& to) {
  auto queue = store::loadQueue();
  if (!queue) return queue.error();
  const bool bounded = from.isValid() && to.isValid();

  QList<Visible> out;
  for (const Account& account : accounts) {
    for (const CalendarInfo& calendar : account.calendars) {
      if (!calendar.enabled) continue;
      auto cache = store::loadCache(account.id, calendar.id);
      if (!cache) return cache.error();

      // Ordered by id for the overlay, then filtered by range at the end:
      // an edit can move an event into or out of the window.
      std::map<QString, Visible> byId;
      for (const Event& e : cache->events) byId[e.id] = Visible{e, account.id, calendar.id, {}, {}, false};

      for (const store::Operation& op : *queue) {
        if (op.accountId != account.id || op.calendarId != calendar.id) continue;
        const bool failed = op.state == "failed";
        if (op.kind == "create") {
          byId[op.eventId] = Visible{eventFromDraft(op.draft), account.id, calendar.id, "create", op.id, failed};
        } else if (op.kind == "update") {
          for (auto& [id, v] : byId) {
            const bool hit = op.scope == "series" ? (v.event.recurringEventId == op.eventId || id == op.eventId) : id == op.eventId;
            if (!hit) continue;
            op.draft.applyTo(v.event, op.scope != "series");
            if (v.pending.isEmpty()) v.pending = "update";
            v.operationId = op.id;
            v.failed = v.failed || failed;
          }
        } else if (op.kind == "delete") {
          for (auto it = byId.begin(); it != byId.end();) {
            Visible& v = it->second;
            const bool hit = op.scope == "series" ? (v.event.recurringEventId == op.eventId || it->first == op.eventId)
                                                  : it->first == op.eventId;
            if (!hit) {
              ++it;
              continue;
            }
            if (failed) {
              // Keep it on screen so the failure can be seen and resolved.
              v.pending = "delete";
              v.operationId = op.id;
              v.failed = true;
              ++it;
            } else {
              it = byId.erase(it);
            }
          }
        }
      }

      for (auto& [id, v] : byId)
        if (!bounded || v.event.overlaps(from, to)) out.append(v);
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const Visible& a, const Visible& b) {
    if (a.event.allDay != b.event.allDay) return a.event.allDay;
    return a.event.startInstant() < b.event.startInstant();
  });
  return out;
}

Result<Engine::Visible> Engine::findVisible(const QList<Account>& accounts, const QString& accountId,
                                            const QString& calendarId, const QString& eventId) {
  QList<Account> scoped;
  for (const Account& a : accounts) {
    if (a.id != accountId) continue;
    Account copy = a;
    copy.calendars.clear();
    if (const CalendarInfo* c = a.calendar(calendarId)) {
      CalendarInfo only = *c;
      only.enabled = true;
      copy.calendars.append(only);
    }
    scoped.append(copy);
  }
  auto all = visibleEvents(scoped, {}, {});
  if (!all) return all.error();
  for (const Visible& v : *all)
    if (v.event.id == eventId) return v;
  return errorFrom("not_found", "The event no longer exists");
}

Result<QJsonObject> Engine::events(const QDate& from, const QDate& to) {
  auto accounts = store::loadAccounts();
  if (!accounts) return accounts.error();
  auto visible = visibleEvents(*accounts, from, to);
  if (!visible) return visible.error();

  QJsonArray calendars;
  bool covered = true;
  std::map<QString, const CalendarInfo*> calendarByKey;
  for (const Account& a : *accounts) {
    for (const CalendarInfo& c : a.calendars) {
      QJsonObject json = c.toJson();
      json.insert("account", a.id);
      json.insert("accountIdentity", a.identity);
      json.insert("provider", a.provider);
      calendars.append(json);
      calendarByKey[a.id + "\n" + c.id] = &c;
      if (c.enabled) {
        auto cache = store::loadCache(a.id, c.id);
        if (!cache || !store::covers(*cache, from, to)) covered = false;
      }
    }
  }

  QJsonArray list;
  for (const Visible& v : *visible) {
    QJsonObject json = v.event.toJson();
    const CalendarInfo* c = calendarByKey[v.accountId + "\n" + v.calendarId];
    json.insert("uid", uidFor(v.accountId, v.calendarId, v.event.id));
    json.insert("account", v.accountId);
    json.insert("calendar", v.calendarId);
    json.insert("color", c ? c->color : QString("#4285f4"));
    json.insert("writable", c && c->writable());
    json.insert("recurring", !v.event.recurringEventId.isEmpty() || !v.event.recurrence.isEmpty());
    json.insert("repeat", recurrencePreset(v.event.recurrence));
    if (!v.pending.isEmpty()) json.insert("pending", v.pending);
    if (!v.operationId.isEmpty()) json.insert("operation", v.operationId);
    if (v.failed) json.insert("failed", true);
    QJsonArray effective;
    const QList<int> minutes = v.event.reminders.useDefault && c ? c->defaultReminders : v.event.reminders.minutes;
    for (int m : minutes) effective.append(m);
    json.insert("effectiveReminders", effective);
    list.append(json);
  }

  auto queue = store::loadQueue();
  int pending = 0, failed = 0;
  if (queue)
    for (const store::Operation& op : *queue) (op.state == "failed" ? failed : pending)++;

  return QJsonObject{{"ok", true},
                     {"from", from.toString(Qt::ISODate)},
                     {"to", to.toString(Qt::ISODate)},
                     {"covered", covered},
                     {"calendars", calendars},
                     {"events", list},
                     {"pending", pending},
                     {"failed", failed}};
}

Result<QJsonObject> Engine::create(const QJsonObject& input) {
  auto accounts = store::loadAccounts();
  if (!accounts) return accounts.error();
  const QString accountId = input.value("account").toString();
  const QString calendarId = input.value("calendar").toString();
  auto calendar = writableCalendar(*accounts, accountId, calendarId);
  if (!calendar) return calendar.error();
  auto draft = parseDraft(input);
  if (!draft) return draft.error();
  draft->id = newEventId();

  auto queue = store::loadQueue();
  if (!queue) return queue.error();
  if (queue->size() >= limits::kMaxQueuedOperations) return errorFrom("queue_full", "Too many unsent changes");

  store::Operation op;
  op.id = newOperationId();
  op.kind = "create";
  op.accountId = accountId;
  op.calendarId = calendarId;
  op.eventId = draft->id;
  op.scope = "instance";
  op.draft = *draft;
  op.createdAt = nowIso();
  queue->append(op);
  if (Status s = store::saveQueue(*queue); !s) return s.error();
  return QJsonObject{{"ok", true}, {"operation", op.id}, {"uid", uidFor(accountId, calendarId, draft->id)}};
}

Result<QJsonObject> Engine::update(const QJsonObject& input) {
  auto target = parseTarget(input);
  if (!target) return target.error();
  auto accounts = store::loadAccounts();
  if (!accounts) return accounts.error();
  if (auto c = writableCalendar(*accounts, target->accountId, target->calendarId); !c) return c.error();
  auto draft = parseDraft(input);
  if (!draft) return draft.error();
  auto current = findVisible(*accounts, target->accountId, target->calendarId, target->eventId);
  if (!current) return current.error();
  if (current->pending == "delete") return errorFrom("invalid", "The event is being deleted");

  auto queue = store::loadQueue();
  if (!queue) return queue.error();

  // Not sent yet: rewrite the create itself.
  if (current->pending == "create") {
    for (store::Operation& op : *queue) {
      if (op.kind == "create" && op.eventId == target->eventId && op.accountId == target->accountId) {
        draft->id = op.eventId;
        op.draft = *draft;
        op.state = "pending";
        op.errorCode.clear();
        op.errorMessage.clear();
        if (Status s = store::saveQueue(*queue); !s) return s.error();
        return QJsonObject{{"ok", true}, {"operation", op.id}};
      }
    }
  }

  const bool series = target->scope == "series";
  const QString targetId = series ? current->event.recurringEventId : current->event.id;
  if (series && targetId.isEmpty()) return errorFrom("invalid", "The event is not part of a series");
  const QSet<Field> fields = changedFields(current->event, *draft, series);
  if (fields.isEmpty()) return QJsonObject{{"ok", true}, {"unchanged", true}};
  draft->id = targetId;

  for (store::Operation& op : *queue) {
    if (op.kind == "update" && op.eventId == targetId && op.scope == target->scope && op.accountId == target->accountId &&
        op.calendarId == target->calendarId) {
      op.draft = *draft;
      op.fields.unite(fields);
      op.state = "pending";
      op.errorCode.clear();
      op.errorMessage.clear();
      if (Status s = store::saveQueue(*queue); !s) return s.error();
      return QJsonObject{{"ok", true}, {"operation", op.id}};
    }
  }

  if (queue->size() >= limits::kMaxQueuedOperations) return errorFrom("queue_full", "Too many unsent changes");
  store::Operation op;
  op.id = newOperationId();
  op.kind = "update";
  op.accountId = target->accountId;
  op.calendarId = target->calendarId;
  op.eventId = targetId;
  op.scope = target->scope;
  op.draft = *draft;
  op.fields = fields;
  op.etag = series ? QString() : current->event.etag;
  op.createdAt = nowIso();
  queue->append(op);
  if (Status s = store::saveQueue(*queue); !s) return s.error();
  return QJsonObject{{"ok", true}, {"operation", op.id}};
}

Result<QJsonObject> Engine::remove(const QJsonObject& input) {
  auto target = parseTarget(input);
  if (!target) return target.error();
  auto accounts = store::loadAccounts();
  if (!accounts) return accounts.error();
  if (auto c = writableCalendar(*accounts, target->accountId, target->calendarId); !c) return c.error();
  auto current = findVisible(*accounts, target->accountId, target->calendarId, target->eventId);
  if (!current) return current.error();

  auto queue = store::loadQueue();
  if (!queue) return queue.error();

  if (current->pending == "create") {
    queue->removeIf([&](const store::Operation& op) {
      return op.accountId == target->accountId && op.eventId == target->eventId;
    });
    if (Status s = store::saveQueue(*queue); !s) return s.error();
    return QJsonObject{{"ok", true}, {"cancelled", true}};
  }

  const bool series = target->scope == "series";
  const QString targetId = series ? current->event.recurringEventId : current->event.id;
  if (series && targetId.isEmpty()) return errorFrom("invalid", "The event is not part of a series");

  // Pending edits of what is being deleted are moot.
  queue->removeIf([&](const store::Operation& op) {
    if (op.accountId != target->accountId || op.calendarId != target->calendarId || op.kind != "update") return false;
    return op.eventId == targetId || (series && op.scope == "instance" && op.eventId == current->event.id);
  });
  for (const store::Operation& op : *queue)
    if (op.kind == "delete" && op.eventId == targetId && op.accountId == target->accountId)
      return QJsonObject{{"ok", true}, {"operation", op.id}};

  if (queue->size() >= limits::kMaxQueuedOperations) return errorFrom("queue_full", "Too many unsent changes");
  store::Operation op;
  op.id = newOperationId();
  op.kind = "delete";
  op.accountId = target->accountId;
  op.calendarId = target->calendarId;
  op.eventId = targetId;
  op.scope = target->scope;
  op.etag = series ? QString() : current->event.etag;
  op.createdAt = nowIso();
  queue->append(op);
  if (Status s = store::saveQueue(*queue); !s) return s.error();
  return QJsonObject{{"ok", true}, {"operation", op.id}};
}

Status Engine::discard(const QString& operationId) {
  auto queue = store::loadQueue();
  if (!queue) return queue.error();
  const qsizetype removed = queue->removeIf([&](const store::Operation& op) { return op.id == operationId; });
  if (removed == 0) return errorFrom("not_found", "No such pending change");
  return store::saveQueue(*queue);
}

Status Engine::retry(const QString& operationId) {
  auto queue = store::loadQueue();
  if (!queue) return queue.error();
  for (store::Operation& op : *queue) {
    if (op.id != operationId) continue;
    op.state = "pending";
    op.errorCode.clear();
    op.errorMessage.clear();
    return store::saveQueue(*queue);
  }
  return errorFrom("not_found", "No such pending change");
}

Status Engine::applyResultToCache(const store::Operation& op, const std::optional<Event>& result) {
  auto cache = store::loadCache(op.accountId, op.calendarId);
  if (!cache) return cache.error();
  QList<Event>& events = cache->events;
  if (op.kind == "delete") {
    events.removeIf([&](const Event& e) {
      return e.id == op.eventId || (op.scope == "series" && e.recurringEventId == op.eventId);
    });
  } else if (result && result->recurrence.isEmpty() && op.scope != "series") {
    events.removeIf([&](const Event& e) { return e.id == result->id; });
    events.append(*result);
  }
  return store::saveCache(op.accountId, *cache);
}

Result<QJsonObject> Engine::push() {
  auto accounts = store::loadAccounts();
  if (!accounts) return accounts.error();
  auto queue = store::loadQueue();
  if (!queue) return queue.error();

  std::map<QString, std::unique_ptr<Provider>> providers;
  QSet<QString> blocked;
  QSet<QPair<QString, QString>> needsPull;
  int sent = 0, failedNow = 0;

  for (qsizetype i = 0; i < queue->size();) {
    store::Operation& op = (*queue)[i];
    if (op.state != "pending" || blocked.contains(op.accountId)) {
      ++i;
      continue;
    }

    const Account* account = nullptr;
    for (const Account& a : *accounts)
      if (a.id == op.accountId) account = &a;
    const CalendarInfo* calendar = account ? account->calendar(op.calendarId) : nullptr;

    auto fail = [&](const Error& e) {
      op.errorCode = e.code;
      op.errorMessage = e.message;
      // Transient failures and lost sign-ins keep the change queued and
      // hold back everything after it for the same account.
      if (e.transient || e.code == "reauth" || e.code == "not_configured" || e.code == "secret_store") {
        op.attempts++;
        blocked.insert(op.accountId);
      } else {
        op.state = "failed";
        failedNow++;
      }
    };

    if (!account || !calendar) {
      fail(errorFrom("not_found", "The calendar is no longer available"));
      ++i;
      continue;
    }

    if (!providers.count(op.accountId)) {
      auto provider = factory_(*account);
      if (!provider) {
        fail(provider.error());
        ++i;
        continue;
      }
      providers[op.accountId] = std::move(*provider);
    }
    Provider& provider = *providers[op.accountId];

    std::optional<Event> result;
    Status outcome;
    if (op.kind == "create") {
      auto r = provider.createEvent(*calendar, op.draft);
      if (r) result = *r;
      else outcome = r.error();
    } else if (op.kind == "update") {
      auto r = provider.updateEvent(*calendar, op.eventId, {op.draft, op.fields}, op.etag);
      if (r) result = *r;
      else outcome = r.error();
    } else {
      outcome = provider.deleteEvent(*calendar, op.eventId, op.etag);
    }

    if (!outcome) {
      fail(outcome.error());
      ++i;
      continue;
    }

    const store::Operation done = op;
    queue->removeAt(i);
    sent++;
    // Saved after every success, so a crash never sends a change twice
    // (and a create would be harmless anyway: its id is fixed).
    if (Status s = store::saveQueue(*queue); !s) return s.error();
    if (Status s = applyResultToCache(done, result); !s) return s.error();
    if (done.scope == "series" || !done.draft.recurrence.isEmpty()) needsPull.insert({done.accountId, done.calendarId});
  }
  if (Status s = store::saveQueue(*queue); !s) return s.error();

  // Series changes alter many occurrences; fetch them rather than guess.
  for (const auto& [accountId, calendarId] : needsPull) {
    const Account* account = nullptr;
    for (const Account& a : *accounts)
      if (a.id == accountId) account = &a;
    const CalendarInfo* calendar = account ? account->calendar(calendarId) : nullptr;
    if (!calendar || !providers.count(accountId)) continue;
    auto fetched = providers[accountId]->listEvents(*calendar, localMidnight(defaultFrom()), localMidnight(defaultTo()));
    if (!fetched) continue;
    auto cache = store::loadCache(accountId, calendarId);
    if (!cache) continue;
    store::mergeWindow(*cache, defaultFrom(), defaultTo(), *fetched);
    cache->syncedAt = nowIso();
    store::saveCache(accountId, *cache);
  }

  int pending = 0, failed = 0;
  QJsonArray errors;
  for (const store::Operation& op : *queue) {
    (op.state == "failed" ? failed : pending)++;
    if (!op.errorCode.isEmpty()) errors.append(QJsonObject{{"operation", op.id}, {"code", op.errorCode}, {"message", op.errorMessage}});
  }
  return QJsonObject{{"ok", true}, {"sent", sent}, {"failedNow", failedNow}, {"pending", pending}, {"failed", failed}, {"errors", errors}};
}

Result<QJsonObject> Engine::sync(const QDate& from, const QDate& to, const QString& onlyAccount) {
  auto pushed = push();
  if (!pushed) return pushed.error();

  auto accounts = store::loadAccounts();
  if (!accounts) return accounts.error();
  auto status = store::loadStatus();
  if (!status) return status.error();

  QJsonArray results;
  bool anyFailure = false;
  for (Account& account : *accounts) {
    if (!onlyAccount.isEmpty() && account.id != onlyAccount) continue;
    store::AccountStatus& st = (*status)[account.id];
    st.lastAttempt = nowIso();

    auto outcome = [&]() -> Status {
      auto provider = factory_(account);
      if (!provider) return provider.error();
      auto calendars = (*provider)->listCalendars();
      if (!calendars) return calendars.error();
      const QList<CalendarInfo> previous = account.calendars;
      account.calendars = store::mergeCalendars(previous, *calendars);
      for (const CalendarInfo& old : previous)
        if (!account.calendar(old.id)) store::removeCalendarCache(account.id, old.id);
      if (Status s = store::saveAccounts(*accounts); !s) return s;

      for (const CalendarInfo& calendar : account.calendars) {
        if (!calendar.enabled) continue;
        auto fetched = (*provider)->listEvents(calendar, localMidnight(from), localMidnight(to));
        if (!fetched) return fetched.error();
        auto cache = store::loadCache(account.id, calendar.id);
        if (!cache) return cache.error();
        store::mergeWindow(*cache, from, to, *fetched);
        cache->syncedAt = nowIso();
        if (Status s = store::saveCache(account.id, *cache); !s) return s;
      }
      return Status::success();
    }();

    QJsonObject result{{"account", account.id}, {"ok", outcome.ok()}};
    if (outcome) {
      st.lastSync = st.lastAttempt;
      st.errorCode.clear();
      st.errorMessage.clear();
    } else {
      anyFailure = true;
      st.errorCode = outcome.error().code;
      st.errorMessage = outcome.error().message;
      result.insert("error", errorJson(outcome.error()));
    }
    results.append(result);
  }
  if (Status s = store::saveStatus(*status); !s) return s.error();
  return QJsonObject{{"ok", true}, {"complete", !anyFailure}, {"accounts", results}, {"push", *pushed}};
}

Result<QJsonObject> Engine::status() {
  auto accounts = store::loadAccounts();
  if (!accounts) return accounts.error();
  auto status = store::loadStatus();
  if (!status) return status.error();
  auto queue = store::loadQueue();
  if (!queue) return queue.error();

  QJsonArray list;
  for (const Account& a : *accounts) {
    QJsonObject json = a.toJson();
    const store::AccountStatus st = status->value(a.id);
    json.insert("lastSync", st.lastSync);
    json.insert("lastAttempt", st.lastAttempt);
    if (!st.errorCode.isEmpty()) json.insert("error", QJsonObject{{"code", st.errorCode}, {"message", st.errorMessage}});
    list.append(json);
  }

  QJsonArray operations;
  for (const store::Operation& op : *queue) {
    QJsonObject json{{"id", op.id},       {"kind", op.kind},   {"account", op.accountId}, {"title", op.draft.title},
                     {"state", op.state}, {"attempts", op.attempts}, {"createdAt", op.createdAt}};
    if (!op.errorCode.isEmpty()) json.insert("error", QJsonObject{{"code", op.errorCode}, {"message", op.errorMessage}});
    operations.append(json);
  }
  return QJsonObject{{"ok", true}, {"accounts", list}, {"operations", operations}};
}

QList<DueReminder> dueReminders(const QJsonArray& events, const QDateTime& now, int graceMinutes) {
  QList<DueReminder> out;
  for (const QJsonValue& value : events) {
    const QJsonObject json = value.toObject();
    if (json.value("pending").toString() == "delete") continue;
    const Event e = Event::fromJson(json);
    const QDateTime start = e.startInstant();
    const QDateTime end = e.endInstant();
    if (!start.isValid()) continue;
    for (const QJsonValue& m : json.value("effectiveReminders").toArray()) {
      const int minutes = m.toInt(-1);
      if (minutes < 0 || minutes > limits::kMaxReminderMinutes) continue;
      const QDateTime fire = start.addSecs(-60LL * minutes);
      if (now < fire || now >= fire.addSecs(60LL * graceMinutes)) continue;
      // Nothing for an event that is already over.
      if (now >= (end > start ? end : start.addSecs(60))) continue;
      DueReminder r;
      r.key = json.value("uid").toString() + "|" + isoUtc(start) + "|" + QString::number(minutes);
      r.title = e.title;
      r.location = e.location;
      r.start = start;
      r.end = end;
      r.allDay = e.allDay;
      r.minutesBefore = minutes;
      out.append(r);
    }
  }
  return out;
}

}  // namespace oc
