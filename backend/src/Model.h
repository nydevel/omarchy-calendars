// Provider-neutral calendar data. Providers translate their wire formats to
// and from these types; storage, sync and the panel only ever see these.
#pragma once

#include "Common.h"

#include <QDate>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>

namespace oc {

struct Reminders {
  // Use the calendar's default reminders rather than `minutes`.
  bool useDefault = true;
  // Minutes before the start; empty with useDefault=false means none.
  QList<int> minutes;

  QJsonObject toJson() const;
  static Reminders fromJson(const QJsonObject& json);
  bool operator==(const Reminders&) const = default;
};

struct CalendarInfo {
  QString id;
  QString name;
  QString color;       // #rrggbb
  QString accessRole;  // owner, writer, reader, freeBusyReader
  QString timeZone;
  bool primary = false;
  bool enabled = true;
  QList<int> defaultReminders;

  bool writable() const { return accessRole == "owner" || accessRole == "writer"; }
  QJsonObject toJson() const;
  static CalendarInfo fromJson(const QJsonObject& json);
};

struct Account {
  QString id;        // stable local identifier, e.g. google-3f2a…
  QString provider;  // google (caldav, microsoft later)
  QString identity;  // e-mail or user name shown in the panel
  QList<CalendarInfo> calendars;

  CalendarInfo* calendar(const QString& calendarId);
  const CalendarInfo* calendar(const QString& calendarId) const;
  QJsonObject toJson() const;
  static Account fromJson(const QJsonObject& json);
};

// One occurrence on the calendar. Recurring series arrive expanded into
// instances; `recurringEventId` names the series an instance belongs to.
struct Event {
  QString id;
  QString recurringEventId;
  QString title;
  QString description;
  QString location;
  QString htmlLink;
  QString meetingUrl;
  QString status;  // confirmed, tentative, cancelled
  QString etag;
  bool allDay = false;
  QDateTime start;  // UTC, timed events
  QDateTime end;
  QDate startDate;  // all-day events; endDate is exclusive
  QDate endDate;
  Reminders reminders;
  QString recurrence;  // RRULE of the series, when known

  // Instant the event starts, for sorting and reminders. All-day events
  // start at local midnight.
  QDateTime startInstant() const;
  QDateTime endInstant() const;
  // Whether the event touches the local-date range [from, to).
  bool overlaps(const QDate& from, const QDate& to) const;

  QJsonObject toJson() const;
  static Event fromJson(const QJsonObject& json);
};

// What the panel asks to create, or the new state of an event it edits.
struct EventDraft {
  QString id;  // client-generated, so a retried create cannot duplicate
  QString title;
  QString description;
  QString location;
  bool allDay = false;
  QDateTime start;
  QDateTime end;
  QDate startDate;
  QDate endDate;
  QString timeZone;  // IANA name; recurring events need one
  Reminders reminders;
  QString recurrence;  // empty, or an RRULE line ("RRULE:FREQ=WEEKLY")

  QJsonObject toJson() const;
  static EventDraft fromJson(const QJsonObject& json);
  // Applies the draft's fields to an event (for the local optimistic view).
  // With `timesToo` false only the descriptive fields change, which is what
  // editing a whole recurring series from one occurrence may change.
  void applyTo(Event& event, bool timesToo) const;
};

// Parses and bounds the panel's JSON for a new or edited event.
Result<EventDraft> parseDraft(const QJsonObject& input);

// "none", "daily", "weekly", "monthly", "yearly" → RRULE line or empty.
Result<QString> recurrenceRule(const QString& preset);
// The reverse, for showing an existing rule; "custom" when it has more parts.
QString recurrencePreset(const QString& rule);

// Random 26-character base32hex identifier (Google accepts [a-v0-9]{5,1024};
// CalDAV accepts any UID).
QString newEventId();
QString newOperationId();
// provider + "-" + 16 hex digits of SHA-256(provider/identity).
QString accountIdFor(const QString& provider, const QString& identity);
// Short stable file name for a calendar id.
QString calendarKey(const QString& calendarId);

// Removes control characters (keeping newlines and tabs when allowed) and
// truncates to `maxLength` UTF-16 units.
QString cleanText(const QString& text, qsizetype maxLength, bool multiline);
bool validColor(const QString& color);

QString isoUtc(const QDateTime& time);
QDateTime parseInstant(const QString& text);

}  // namespace oc
