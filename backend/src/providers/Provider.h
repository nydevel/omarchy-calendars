// The seam between the calendar engine and a calendar service.
//
// A provider speaks one service's protocol and translates to the neutral
// types in Model.h. Adding a service (CalDAV for Nextcloud, Fastmail,
// iCloud or Yandex; Microsoft Graph; read-only ICS subscriptions) means a
// new Provider subclass, an entry in providerCatalog() and a sign-in path in
// main.cpp. Storage, sync, the queue and the panel stay as they are.
#pragma once

#include "../Common.h"
#include "../Http.h"
#include "../Model.h"
#include "../SecretStore.h"

#include <QSet>
#include <memory>

namespace oc {

// Which parts of an event an update touches. Sending only what changed
// keeps provider-side formatting (HTML descriptions, attachments,
// conference data) intact and narrows the window for conflicts.
enum class Field { Title, Description, Location, Times, Reminders, Recurrence };

struct EventChange {
  EventDraft draft;
  QSet<Field> fields;
};

class Provider {
 public:
  virtual ~Provider() = default;

  virtual Result<QList<CalendarInfo>> listCalendars() = 0;
  // Every occurrence that overlaps [from, to), recurring series expanded.
  virtual Result<QList<Event>> listEvents(const CalendarInfo& calendar, const QDateTime& from, const QDateTime& to) = 0;
  // Must be idempotent for a given draft.id: a retried create after an
  // uncertain failure returns the existing event instead of a duplicate.
  virtual Result<Event> createEvent(const CalendarInfo& calendar, const EventDraft& draft) = 0;
  // `eventId` names an occurrence or a whole series. `etag`, when known,
  // makes the update fail with changed_remotely instead of overwriting.
  virtual Result<Event> updateEvent(const CalendarInfo& calendar, const QString& eventId, const EventChange& change,
                                    const QString& etag) = 0;
  // A missing event counts as deleted.
  virtual Status deleteEvent(const CalendarInfo& calendar, const QString& eventId, const QString& etag) = 0;
};

struct ProviderInfo {
  QString kind;
  QString name;
  bool writable = true;
  bool available = true;  // false: listed as "coming later" in the panel
};

QList<ProviderInfo> providerCatalog();

Result<std::unique_ptr<Provider>> makeProvider(const Account& account, SecretStore& secrets, Http& http);

}  // namespace oc
