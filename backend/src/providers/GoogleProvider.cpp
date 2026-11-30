#include "GoogleProvider.h"

#include "../Paths.h"
#include "GoogleClient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>

namespace oc {
namespace google {
namespace {

constexpr auto kApi = "https://www.googleapis.com/calendar/v3";
const QStringList kScopes{
    "https://www.googleapis.com/auth/calendar.events",
    "https://www.googleapis.com/auth/calendar.calendarlist.readonly",
};

QString encodeSegment(const QString& value) {
  return QString::fromLatin1(QUrl::toPercentEncoding(value));
}

bool httpsUrl(const QString& url) {
  const QUrl parsed(url, QUrl::StrictMode);
  return parsed.isValid() && parsed.scheme() == "https" && !parsed.host().isEmpty() && url.size() <= limits::kMaxUrl;
}

QList<int> popupMinutes(const QJsonArray& array) {
  QList<int> out;
  for (const QJsonValue& v : array) {
    const QJsonObject o = v.toObject();
    if (o.value("method").toString() != "popup") continue;
    const int m = o.value("minutes").toInt(-1);
    if (m >= 0 && m <= limits::kMaxReminderMinutes && !out.contains(m)) out.append(m);
    if (out.size() >= limits::kMaxReminders) break;
  }
  std::sort(out.begin(), out.end());
  return out;
}

struct ClientSource {
  QString id;
  QString secret;
  QString source;
};

ClientSource resolveClient() {
  const QString envId = qEnvironmentVariable("OMARCHY_CALENDARS_GOOGLE_CLIENT_ID");
  if (!envId.isEmpty())
    return {envId, qEnvironmentVariable("OMARCHY_CALENDARS_GOOGLE_CLIENT_SECRET"), "environment"};

  auto bytes = paths::readFile(paths::configDir() + "/google-client.json", 16384);
  if (bytes && !bytes->isEmpty()) {
    const QJsonObject json = QJsonDocument::fromJson(*bytes).object();
    // Accept Google's downloaded client file ({"installed": {...}}) as is.
    const QJsonObject inner = json.contains("installed") ? json.value("installed").toObject() : json;
    const QString id = inner.value("client_id").toString();
    if (!id.isEmpty() && id.size() < 512) return {id, inner.value("client_secret").toString().left(512), "file"};
  }

  if (*kBuiltinClientId) return {kBuiltinClientId, kBuiltinClientSecret, "builtin"};
  return {};
}

}  // namespace

OAuthClient oauthClient() {
  const ClientSource source = resolveClient();
  OAuthClient c;
  c.clientId = source.id;
  c.clientSecret = source.secret;
  c.authorizationUrl = QUrl("https://accounts.google.com/o/oauth2/v2/auth");
  c.tokenUrl = QUrl("https://oauth2.googleapis.com/token");
  c.revocationUrl = QUrl("https://oauth2.googleapis.com/revoke");
  c.scopes = kScopes;
  // offline + consent: always return a refresh token, even on a reconnect.
  c.extraAuthorizationParameters = {{"access_type", "offline"}, {"prompt", "consent"}};
  return c;
}

QString oauthClientSource() { return resolveClient().source; }

QByteArray encodeCredentials(const QString& refreshToken, const QStringList& scopes) {
  return QJsonDocument(QJsonObject{{"schema", 1}, {"refresh_token", refreshToken}, {"scopes", QJsonArray::fromStringList(scopes)}})
      .toJson(QJsonDocument::Compact);
}

QString decodeRefreshToken(const QByteArray& stored) {
  return QJsonDocument::fromJson(stored).object().value("refresh_token").toString().left(8192);
}

QString htmlToPlain(const QString& html) {
  static const QRegularExpression tag("<[a-zA-Z/!][^>]*>");
  if (!tag.match(html).hasMatch()) return html;
  QString text = html;
  text.replace(QRegularExpression("<br\\s*/?>", QRegularExpression::CaseInsensitiveOption), "\n");
  text.replace(QRegularExpression("</(p|div|li|h[1-6])>", QRegularExpression::CaseInsensitiveOption), "\n");
  text.remove(tag);

  // Decode the entities Google emits; everything stays plain text.
  static const QRegularExpression entity("&(#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6}|[a-zA-Z]{2,6});");
  QString out;
  qsizetype last = 0;
  for (auto it = entity.globalMatch(text); it.hasNext();) {
    const QRegularExpressionMatch m = it.next();
    out += text.mid(last, m.capturedStart() - last);
    const QString name = m.captured(1);
    QString replacement = m.captured(0);
    if (name.startsWith('#')) {
      bool ok = false;
      const uint code = (name.size() > 1 && (name[1] == 'x' || name[1] == 'X')) ? name.mid(2).toUInt(&ok, 16) : name.mid(1).toUInt(&ok, 10);
      if (ok && code >= 0x20 && code <= 0x10FFFF && (code < 0xD800 || code > 0xDFFF)) {
        const char32_t c = code;
        replacement = QString::fromUcs4(&c, 1);
      }
    } else if (name == "amp") replacement = "&";
    else if (name == "lt") replacement = "<";
    else if (name == "gt") replacement = ">";
    else if (name == "quot") replacement = "\"";
    else if (name == "apos") replacement = "'";
    else if (name == "nbsp") replacement = " ";
    out += replacement;
    last = m.capturedEnd();
  }
  out += text.mid(last);
  return out.trimmed();
}

std::optional<Event> eventFromJson(const QJsonObject& item) {
  Event e;
  e.id = item.value("id").toString();
  if (e.id.isEmpty() || e.id.size() > limits::kMaxIdentifier) return std::nullopt;
  e.status = item.value("status").toString().left(32);
  if (e.status == "cancelled") return std::nullopt;
  e.recurringEventId = item.value("recurringEventId").toString().left(limits::kMaxIdentifier);
  e.title = cleanText(item.value("summary").toString(), limits::kMaxTitle, false);
  e.description = cleanText(htmlToPlain(item.value("description").toString().left(limits::kMaxDescription * 2)),
                            limits::kMaxDescription, true);
  e.location = cleanText(item.value("location").toString(), limits::kMaxLocation, false);
  e.etag = item.value("etag").toString().left(256);

  const QString link = item.value("htmlLink").toString();
  if (httpsUrl(link)) e.htmlLink = link;
  QString meeting = item.value("hangoutLink").toString();
  if (meeting.isEmpty()) {
    for (const QJsonValue& v : item.value("conferenceData").toObject().value("entryPoints").toArray()) {
      const QJsonObject point = v.toObject();
      if (point.value("entryPointType").toString() == "video") {
        meeting = point.value("uri").toString();
        break;
      }
    }
  }
  if (httpsUrl(meeting)) e.meetingUrl = meeting;

  const QJsonObject start = item.value("start").toObject();
  const QJsonObject end = item.value("end").toObject();
  if (start.contains("date")) {
    e.allDay = true;
    e.startDate = QDate::fromString(start.value("date").toString(), Qt::ISODate);
    e.endDate = QDate::fromString(end.value("date").toString(), Qt::ISODate);
    if (!e.startDate.isValid()) return std::nullopt;
    if (!e.endDate.isValid() || e.endDate <= e.startDate) e.endDate = e.startDate.addDays(1);
  } else {
    e.start = parseInstant(start.value("dateTime").toString());
    e.end = parseInstant(end.value("dateTime").toString());
    if (!e.start.isValid()) return std::nullopt;
    if (!e.end.isValid() || e.end < e.start) e.end = e.start;
  }

  const QJsonObject reminders = item.value("reminders").toObject();
  e.reminders.useDefault = reminders.value("useDefault").toBool(true);
  e.reminders.minutes = popupMinutes(reminders.value("overrides").toArray());

  const QJsonArray recurrence = item.value("recurrence").toArray();
  for (const QJsonValue& v : recurrence)
    if (v.toString().startsWith("RRULE:")) e.recurrence = v.toString().left(512);
  return e;
}

std::optional<CalendarInfo> calendarFromJson(const QJsonObject& item) {
  CalendarInfo c;
  c.id = item.value("id").toString();
  if (c.id.isEmpty() || c.id.size() > limits::kMaxIdentifier) return std::nullopt;
  if (item.value("deleted").toBool()) return std::nullopt;
  const QString override = item.value("summaryOverride").toString();
  c.name = cleanText(override.isEmpty() ? item.value("summary").toString() : override, 300, false);
  if (c.name.isEmpty()) c.name = c.id.left(300);
  c.color = item.value("backgroundColor").toString();
  if (!validColor(c.color)) c.color = "#4285f4";
  c.accessRole = item.value("accessRole").toString().left(32);
  c.timeZone = item.value("timeZone").toString().left(64);
  c.primary = item.value("primary").toBool();
  // Calendars hidden in Google's own list start hidden here too.
  c.enabled = c.primary || item.value("selected").toBool();
  c.defaultReminders = popupMinutes(item.value("defaultReminders").toArray());
  return c;
}

QJsonObject eventBody(const EventDraft& draft, const QSet<Field>& fields, bool includeId) {
  QJsonObject body;
  if (includeId) body.insert("id", draft.id);
  if (fields.contains(Field::Title)) body.insert("summary", draft.title);
  if (fields.contains(Field::Description)) body.insert("description", draft.description);
  if (fields.contains(Field::Location)) body.insert("location", draft.location);
  if (fields.contains(Field::Times)) {
    if (draft.allDay) {
      body.insert("start", QJsonObject{{"date", draft.startDate.toString(Qt::ISODate)}, {"dateTime", QJsonValue::Null}});
      body.insert("end", QJsonObject{{"date", draft.endDate.toString(Qt::ISODate)}, {"dateTime", QJsonValue::Null}});
    } else {
      QJsonObject start{{"dateTime", isoUtc(draft.start)}, {"date", QJsonValue::Null}};
      QJsonObject end{{"dateTime", isoUtc(draft.end)}, {"date", QJsonValue::Null}};
      if (!draft.timeZone.isEmpty()) {
        start.insert("timeZone", draft.timeZone);
        end.insert("timeZone", draft.timeZone);
      }
      body.insert("start", start);
      body.insert("end", end);
    }
  }
  if (fields.contains(Field::Reminders)) {
    QJsonObject reminders{{"useDefault", draft.reminders.useDefault}};
    if (!draft.reminders.useDefault) {
      QJsonArray overrides;
      for (int m : draft.reminders.minutes) overrides.append(QJsonObject{{"method", "popup"}, {"minutes", m}});
      reminders.insert("overrides", overrides);
    }
    body.insert("reminders", reminders);
  }
  if (fields.contains(Field::Recurrence)) {
    QJsonArray rules;
    if (!draft.recurrence.isEmpty()) rules.append(draft.recurrence);
    body.insert("recurrence", rules);
  }
  // A create needs bare dates without the explicit nulls a PATCH uses to
  // switch between timed and all-day.
  if (includeId && body.contains("start")) {
    QJsonObject s = body.value("start").toObject();
    QJsonObject e = body.value("end").toObject();
    for (QJsonObject* o : {&s, &e})
      for (const QString& key : o->keys())
        if (o->value(key).isNull()) o->remove(key);
    body.insert("start", s);
    body.insert("end", e);
  }
  return body;
}

}  // namespace google

GoogleProvider::GoogleProvider(Http& http, OAuthClient client, QString refreshToken)
    : http_(http), client_(std::move(client)), refreshToken_(std::move(refreshToken)) {}

void GoogleProvider::setAccessToken(const QString& token, const QDateTime& expiresAt) {
  accessToken_ = token;
  expiresAt_ = expiresAt;
}

Status GoogleProvider::ensureToken() {
  if (!accessToken_.isEmpty() && QDateTime::currentDateTimeUtc().secsTo(expiresAt_) > 60) return Status::success();
  if (refreshToken_.isEmpty()) return Error::make("reauth", "Sign in to Google again");
  if (!client_.configured()) return Error::make("not_configured", "No Google OAuth client is configured");
  auto tokens = oauth::refresh(http_, client_, refreshToken_);
  if (!tokens) return tokens.error();
  accessToken_ = tokens->accessToken;
  expiresAt_ = tokens->expiresAt;
  return Status::success();
}

Result<HttpResponse> GoogleProvider::authorized(HttpRequest request) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (Status s = ensureToken(); !s) return s.error();
    HttpRequest r = request;
    r.setHeader("Authorization", "Bearer " + accessToken_.toLatin1());
    r.setHeader("Accept", "application/json");
    if (!r.body.isEmpty()) r.setHeader("Content-Type", "application/json");
    auto response = http_.send(r);
    if (!response) return response;
    if (response->status == 401 && attempt == 0) {
      accessToken_.clear();
      continue;
    }
    return response;
  }
  return Error::make("reauth", "Sign in to Google again");
}

Result<QList<CalendarInfo>> GoogleProvider::listCalendars() {
  QList<CalendarInfo> out;
  QString pageToken;
  for (int page = 0; page < limits::kMaxPages; ++page) {
    QUrl url(QString(google::kApi) + "/users/me/calendarList");
    QUrlQuery q;
    q.addQueryItem("minAccessRole", "reader");
    q.addQueryItem("maxResults", "250");
    if (!pageToken.isEmpty()) q.addQueryItem("pageToken", pageToken);
    url.setQuery(q);
    HttpRequest request;
    request.url = url;
    auto response = authorized(request);
    if (!response) return response.error();
    if (response->status != 200) return httpError(*response, "Calendar list");
    const QJsonObject json = QJsonDocument::fromJson(response->body).object();
    for (const QJsonValue& v : json.value("items").toArray()) {
      if (auto c = google::calendarFromJson(v.toObject())) out.append(*c);
      if (out.size() >= limits::kMaxCalendarsPerAccount) return out;
    }
    pageToken = json.value("nextPageToken").toString().left(2048);
    if (pageToken.isEmpty()) return out;
  }
  return Error::make("protocol", "The calendar list has too many pages");
}

Result<QList<Event>> GoogleProvider::listEvents(const CalendarInfo& calendar, const QDateTime& from, const QDateTime& to) {
  QList<Event> out;
  QString pageToken;
  for (int page = 0; page < limits::kMaxPages; ++page) {
    QUrl url(QString(google::kApi) + "/calendars/" + google::encodeSegment(calendar.id) + "/events");
    QUrlQuery q;
    q.addQueryItem("singleEvents", "true");
    q.addQueryItem("showDeleted", "false");
    q.addQueryItem("maxResults", "2500");
    q.addQueryItem("timeMin", isoUtc(from));
    q.addQueryItem("timeMax", isoUtc(to));
    q.addQueryItem("fields",
                   "nextPageToken,items(id,status,recurringEventId,summary,description,location,htmlLink,hangoutLink,"
                   "conferenceData/entryPoints,etag,start,end,reminders)");
    if (!pageToken.isEmpty()) q.addQueryItem("pageToken", pageToken);
    url.setQuery(q);
    HttpRequest request;
    request.url = url;
    request.timeoutMs = 60000;
    auto response = authorized(request);
    if (!response) return response.error();
    if (response->status != 200) return httpError(*response, "Events of " + calendar.name);
    const QJsonObject json = QJsonDocument::fromJson(response->body).object();
    for (const QJsonValue& v : json.value("items").toArray()) {
      if (auto e = google::eventFromJson(v.toObject())) out.append(*e);
      if (out.size() >= limits::kMaxEventsPerCalendar) return out;
    }
    pageToken = json.value("nextPageToken").toString().left(2048);
    if (pageToken.isEmpty()) return out;
  }
  return Error::make("protocol", "The event list has too many pages");
}

Result<Event> GoogleProvider::getEvent(const CalendarInfo& calendar, const QString& eventId) {
  HttpRequest request;
  request.url = QUrl(QString(google::kApi) + "/calendars/" + google::encodeSegment(calendar.id) + "/events/" +
                     google::encodeSegment(eventId));
  auto response = authorized(request);
  if (!response) return response.error();
  if (response->status != 200) return httpError(*response, "Event");
  auto event = google::eventFromJson(QJsonDocument::fromJson(response->body).object());
  if (!event) return Error::make("protocol", "The event is malformed or cancelled");
  return *event;
}

Result<Event> GoogleProvider::createEvent(const CalendarInfo& calendar, const EventDraft& draft) {
  const QSet<Field> all{Field::Title, Field::Description, Field::Location, Field::Times, Field::Reminders, Field::Recurrence};
  HttpRequest request;
  request.method = "POST";
  request.url = QUrl(QString(google::kApi) + "/calendars/" + google::encodeSegment(calendar.id) + "/events");
  request.body = QJsonDocument(google::eventBody(draft, all, true)).toJson(QJsonDocument::Compact);
  auto response = authorized(request);
  if (!response) return response.error();
  // The id is ours, so 409 means an earlier attempt already created it.
  if (response->status == 409) return getEvent(calendar, draft.id);
  if (response->status != 200) return httpError(*response, "Create event");
  auto event = google::eventFromJson(QJsonDocument::fromJson(response->body).object());
  if (!event) return Error::make("protocol", "The created event is malformed");
  return *event;
}

Result<Event> GoogleProvider::updateEvent(const CalendarInfo& calendar, const QString& eventId, const EventChange& change,
                                          const QString& etag) {
  HttpRequest request;
  request.method = "PATCH";
  request.url = QUrl(QString(google::kApi) + "/calendars/" + google::encodeSegment(calendar.id) + "/events/" +
                     google::encodeSegment(eventId));
  request.body = QJsonDocument(google::eventBody(change.draft, change.fields, false)).toJson(QJsonDocument::Compact);
  if (!etag.isEmpty()) request.setHeader("If-Match", etag.toLatin1());
  auto response = authorized(request);
  if (!response) return response.error();
  if (response->status != 200) return httpError(*response, "Update event");
  auto event = google::eventFromJson(QJsonDocument::fromJson(response->body).object());
  if (!event) return Error::make("protocol", "The updated event is malformed");
  return *event;
}

Status GoogleProvider::deleteEvent(const CalendarInfo& calendar, const QString& eventId, const QString& etag) {
  HttpRequest request;
  request.method = "DELETE";
  request.url = QUrl(QString(google::kApi) + "/calendars/" + google::encodeSegment(calendar.id) + "/events/" +
                     google::encodeSegment(eventId));
  if (!etag.isEmpty()) request.setHeader("If-Match", etag.toLatin1());
  auto response = authorized(request);
  if (!response) return response.error();
  if (response->status == 204 || response->status == 200 || response->status == 404 || response->status == 410)
    return Status::success();
  return httpError(*response, "Delete event");
}

QList<ProviderInfo> providerCatalog() {
  return {
      {"google", "Google Calendar", true, true},
      {"caldav", "CalDAV", true, false},
      {"microsoft", "Microsoft 365 / Outlook", true, false},
      {"ics", "ICS subscription", false, false},
  };
}

Result<std::unique_ptr<Provider>> makeProvider(const Account& account, SecretStore& secrets, Http& http) {
  if (account.provider == "google") {
    auto stored = secrets.load(account.id);
    if (!stored) return stored.error();
    const QString refreshToken = google::decodeRefreshToken(*stored);
    if (refreshToken.isEmpty()) return Error::make("reauth", "Sign in to Google again");
    return std::unique_ptr<Provider>(new GoogleProvider(http, google::oauthClient(), refreshToken));
  }
  return Error::make("unsupported", "Unsupported calendar provider: " + account.provider);
}

}  // namespace oc
