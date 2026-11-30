#include "Model.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTimeZone>
#include <algorithm>

namespace oc {
namespace {

QJsonArray intArray(const QList<int>& values) {
  QJsonArray out;
  for (int v : values) out.append(v);
  return out;
}

// Reminder offsets: integers within Google's range, deduplicated, at most
// kMaxReminders, ascending.
QList<int> reminderMinutes(const QJsonValue& value) {
  QList<int> out;
  const QJsonArray array = value.toArray();
  for (const QJsonValue& item : array) {
    if (!item.isDouble()) continue;
    const double d = item.toDouble();
    if (d != static_cast<int>(d)) continue;
    const int minutes = static_cast<int>(d);
    if (minutes < 0 || minutes > limits::kMaxReminderMinutes || out.contains(minutes)) continue;
    out.append(minutes);
    if (out.size() >= limits::kMaxReminders) break;
  }
  std::sort(out.begin(), out.end());
  return out;
}

QString base32hex(const QByteArray& bytes) {
  static const char alphabet[] = "0123456789abcdefghijklmnopqrstuv";
  QString out;
  quint32 buffer = 0;
  int bits = 0;
  for (unsigned char byte : bytes) {
    buffer = (buffer << 8) | byte;
    bits += 8;
    while (bits >= 5) {
      out.append(QChar(alphabet[(buffer >> (bits - 5)) & 31]));
      bits -= 5;
    }
  }
  if (bits > 0) out.append(QChar(alphabet[(buffer << (5 - bits)) & 31]));
  return out;
}

QByteArray randomBytes(int count) {
  QByteArray bytes(count, Qt::Uninitialized);
  QRandomGenerator::system()->fillRange(reinterpret_cast<quint32*>(bytes.data()), count / 4);
  return bytes;
}

}  // namespace

QString isoUtc(const QDateTime& time) {
  return time.toUTC().toString(Qt::ISODate);
}

QDateTime parseInstant(const QString& text) {
  if (text.size() > 64) return {};
  QDateTime time = QDateTime::fromString(text, Qt::ISODateWithMs);
  if (!time.isValid()) return {};
  // A time without an offset is local wall time.
  return time.toUTC();
}

QString cleanText(const QString& text, qsizetype maxLength, bool multiline) {
  QString out;
  out.reserve(std::min(text.size(), maxLength));
  for (QChar c : text) {
    const ushort u = c.unicode();
    if (u == '\n' || u == '\t') {
      out.append(multiline ? c : QChar(' '));
    } else if (u < 0x20 || u == 0x7f || (u >= 0x80 && u < 0xa0) || u == 0x2028 || u == 0x2029) {
      continue;
    } else {
      out.append(c);
    }
    if (out.size() >= maxLength) break;
  }
  return multiline ? out : out.trimmed();
}

bool validColor(const QString& color) {
  static const QRegularExpression pattern("^#[0-9A-Fa-f]{6}$");
  return pattern.match(color).hasMatch();
}

QJsonObject Reminders::toJson() const {
  return {{"useDefault", useDefault}, {"minutes", intArray(minutes)}};
}

Reminders Reminders::fromJson(const QJsonObject& json) {
  Reminders r;
  r.useDefault = json.value("useDefault").toBool(true);
  r.minutes = reminderMinutes(json.value("minutes"));
  return r;
}

QJsonObject CalendarInfo::toJson() const {
  return {
      {"id", id},
      {"name", name},
      {"color", color},
      {"accessRole", accessRole},
      {"timeZone", timeZone},
      {"primary", primary},
      {"enabled", enabled},
      {"writable", writable()},
      {"defaultReminders", intArray(defaultReminders)},
  };
}

CalendarInfo CalendarInfo::fromJson(const QJsonObject& json) {
  CalendarInfo c;
  c.id = json.value("id").toString().left(limits::kMaxIdentifier);
  c.name = cleanText(json.value("name").toString(), 300, false);
  c.color = json.value("color").toString();
  if (!validColor(c.color)) c.color = "#4285f4";
  c.accessRole = json.value("accessRole").toString().left(32);
  c.timeZone = json.value("timeZone").toString().left(64);
  c.primary = json.value("primary").toBool();
  c.enabled = json.value("enabled").toBool(true);
  c.defaultReminders = reminderMinutes(json.value("defaultReminders"));
  return c;
}

CalendarInfo* Account::calendar(const QString& calendarId) {
  for (CalendarInfo& c : calendars)
    if (c.id == calendarId) return &c;
  return nullptr;
}

const CalendarInfo* Account::calendar(const QString& calendarId) const {
  for (const CalendarInfo& c : calendars)
    if (c.id == calendarId) return &c;
  return nullptr;
}

QJsonObject Account::toJson() const {
  QJsonArray list;
  for (const CalendarInfo& c : calendars) list.append(c.toJson());
  return {{"id", id}, {"provider", provider}, {"identity", identity}, {"calendars", list}};
}

Account Account::fromJson(const QJsonObject& json) {
  Account a;
  a.id = json.value("id").toString().left(80);
  a.provider = json.value("provider").toString().left(32);
  a.identity = cleanText(json.value("identity").toString(), 320, false);
  const QJsonArray list = json.value("calendars").toArray();
  for (const QJsonValue& v : list) {
    if (a.calendars.size() >= limits::kMaxCalendarsPerAccount) break;
    CalendarInfo c = CalendarInfo::fromJson(v.toObject());
    if (!c.id.isEmpty()) a.calendars.append(c);
  }
  return a;
}

QDateTime Event::startInstant() const {
  if (allDay) return QDateTime(startDate, QTime(0, 0), QTimeZone::LocalTime);
  return start;
}

QDateTime Event::endInstant() const {
  if (allDay) return QDateTime(endDate, QTime(0, 0), QTimeZone::LocalTime);
  return end;
}

bool Event::overlaps(const QDate& from, const QDate& to) const {
  if (allDay) return startDate < to && endDate > from;
  const QDateTime rangeStart(from, QTime(0, 0), QTimeZone::LocalTime);
  const QDateTime rangeEnd(to, QTime(0, 0), QTimeZone::LocalTime);
  // A zero-length event still belongs to the day it sits on.
  const QDateTime effectiveEnd = end > start ? end : start.addSecs(1);
  return start < rangeEnd && effectiveEnd > rangeStart;
}

QJsonObject Event::toJson() const {
  QJsonObject json{
      {"id", id},
      {"title", title},
      {"allDay", allDay},
      {"reminders", reminders.toJson()},
  };
  auto put = [&json](const char* key, const QString& value) {
    if (!value.isEmpty()) json.insert(key, value);
  };
  put("recurringEventId", recurringEventId);
  put("description", description);
  put("location", location);
  put("htmlLink", htmlLink);
  put("meetingUrl", meetingUrl);
  put("status", status);
  put("etag", etag);
  put("recurrence", recurrence);
  if (allDay) {
    json.insert("startDate", startDate.toString(Qt::ISODate));
    json.insert("endDate", endDate.toString(Qt::ISODate));
  } else {
    json.insert("start", isoUtc(start));
    json.insert("end", isoUtc(end));
  }
  return json;
}

Event Event::fromJson(const QJsonObject& json) {
  Event e;
  e.id = json.value("id").toString().left(limits::kMaxIdentifier);
  e.recurringEventId = json.value("recurringEventId").toString().left(limits::kMaxIdentifier);
  e.title = cleanText(json.value("title").toString(), limits::kMaxTitle, false);
  e.description = cleanText(json.value("description").toString(), limits::kMaxDescription, true);
  e.location = cleanText(json.value("location").toString(), limits::kMaxLocation, false);
  e.htmlLink = json.value("htmlLink").toString().left(limits::kMaxUrl);
  e.meetingUrl = json.value("meetingUrl").toString().left(limits::kMaxUrl);
  e.status = json.value("status").toString().left(32);
  e.etag = json.value("etag").toString().left(256);
  e.recurrence = json.value("recurrence").toString().left(512);
  e.allDay = json.value("allDay").toBool();
  if (e.allDay) {
    e.startDate = QDate::fromString(json.value("startDate").toString(), Qt::ISODate);
    e.endDate = QDate::fromString(json.value("endDate").toString(), Qt::ISODate);
  } else {
    e.start = parseInstant(json.value("start").toString());
    e.end = parseInstant(json.value("end").toString());
  }
  e.reminders = Reminders::fromJson(json.value("reminders").toObject());
  return e;
}

QJsonObject EventDraft::toJson() const {
  QJsonObject json{
      {"id", id},
      {"title", title},
      {"description", description},
      {"location", location},
      {"allDay", allDay},
      {"timeZone", timeZone},
      {"reminders", reminders.toJson()},
      {"recurrence", recurrence},
  };
  if (allDay) {
    json.insert("start", startDate.toString(Qt::ISODate));
    json.insert("end", endDate.toString(Qt::ISODate));
  } else {
    json.insert("start", isoUtc(start));
    json.insert("end", isoUtc(end));
  }
  return json;
}

EventDraft EventDraft::fromJson(const QJsonObject& json) {
  // Stored drafts were validated when queued; parse leniently.
  EventDraft d;
  d.id = json.value("id").toString().left(limits::kMaxIdentifier);
  d.title = json.value("title").toString().left(limits::kMaxTitle);
  d.description = json.value("description").toString().left(limits::kMaxDescription);
  d.location = json.value("location").toString().left(limits::kMaxLocation);
  d.allDay = json.value("allDay").toBool();
  d.timeZone = json.value("timeZone").toString().left(64);
  d.reminders = Reminders::fromJson(json.value("reminders").toObject());
  d.recurrence = json.value("recurrence").toString().left(512);
  if (d.allDay) {
    d.startDate = QDate::fromString(json.value("start").toString(), Qt::ISODate);
    d.endDate = QDate::fromString(json.value("end").toString(), Qt::ISODate);
  } else {
    d.start = parseInstant(json.value("start").toString());
    d.end = parseInstant(json.value("end").toString());
  }
  return d;
}

void EventDraft::applyTo(Event& event, bool timesToo) const {
  event.title = title;
  event.description = description;
  event.location = location;
  event.reminders = reminders;
  if (!timesToo) return;
  event.allDay = allDay;
  event.start = start;
  event.end = end;
  event.startDate = startDate;
  event.endDate = endDate;
  if (!recurrence.isEmpty()) event.recurrence = recurrence;
}

Result<QString> recurrenceRule(const QString& preset) {
  if (preset.isEmpty() || preset == "none") return QString();
  if (preset == "daily") return QString("RRULE:FREQ=DAILY");
  if (preset == "weekly") return QString("RRULE:FREQ=WEEKLY");
  if (preset == "weekdays") return QString("RRULE:FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR");
  if (preset == "monthly") return QString("RRULE:FREQ=MONTHLY");
  if (preset == "yearly") return QString("RRULE:FREQ=YEARLY");
  return Error::make("invalid", "Unknown repeat option");
}

QString recurrencePreset(const QString& rule) {
  if (rule.isEmpty()) return "none";
  const QString r = rule.toUpper();
  if (r == "RRULE:FREQ=DAILY") return "daily";
  if (r == "RRULE:FREQ=WEEKLY") return "weekly";
  if (r == "RRULE:FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR") return "weekdays";
  if (r == "RRULE:FREQ=MONTHLY") return "monthly";
  if (r == "RRULE:FREQ=YEARLY") return "yearly";
  return "custom";
}

Result<EventDraft> parseDraft(const QJsonObject& input) {
  EventDraft d;
  d.title = cleanText(input.value("title").toString(), limits::kMaxTitle, false);
  d.description = cleanText(input.value("description").toString(), limits::kMaxDescription, true);
  d.location = cleanText(input.value("location").toString(), limits::kMaxLocation, false);
  d.allDay = input.value("allDay").toBool();
  d.timeZone = QString::fromUtf8(QTimeZone::systemTimeZoneId());

  const QString start = input.value("start").toString();
  const QString end = input.value("end").toString();
  if (d.allDay) {
    d.startDate = QDate::fromString(start.left(10), Qt::ISODate);
    d.endDate = QDate::fromString(end.left(10), Qt::ISODate);
    if (!d.startDate.isValid() || !d.endDate.isValid())
      return Error::make("invalid", "Invalid event dates");
    if (d.endDate <= d.startDate) d.endDate = d.startDate.addDays(1);
    if (d.startDate.daysTo(d.endDate) > 366)
      return Error::make("invalid", "An all-day event can span at most a year");
  } else {
    d.start = parseInstant(start);
    d.end = parseInstant(end);
    if (!d.start.isValid() || !d.end.isValid())
      return Error::make("invalid", "Invalid event times");
    if (d.end < d.start) return Error::make("invalid", "The event ends before it starts");
    if (d.start.secsTo(d.end) > 7 * 24 * 3600)
      return Error::make("invalid", "A timed event can last at most a week");
  }
  const QDate anchor = d.allDay ? d.startDate : d.start.toLocalTime().date();
  if (anchor.year() < 1971 || anchor.year() > 2200)
    return Error::make("invalid", "The event date is out of range");

  const QJsonObject reminders = input.value("reminders").toObject();
  d.reminders = Reminders::fromJson(reminders);

  auto rule = recurrenceRule(input.value("repeat").toString());
  if (!rule) return rule.error();
  d.recurrence = *rule;
  return d;
}

QString newEventId() { return base32hex(randomBytes(16)); }

QString newOperationId() { return "op-" + base32hex(randomBytes(12)); }

QString accountIdFor(const QString& provider, const QString& identity) {
  const QByteArray digest = QCryptographicHash::hash((provider + "/" + identity.toLower()).toUtf8(), QCryptographicHash::Sha256);
  return provider + "-" + QString::fromLatin1(digest.toHex().left(16));
}

QString calendarKey(const QString& calendarId) {
  return QString::fromLatin1(QCryptographicHash::hash(calendarId.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
}

}  // namespace oc
