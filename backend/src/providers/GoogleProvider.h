// Google Calendar API v3 over HTTPS, signed in with the app's own OAuth
// client. Requests only two scopes:
//   calendar.events                 read and write events
//   calendar.calendarlist.readonly  list the calendars to show
#pragma once

#include "../OAuth2.h"
#include "Provider.h"

#include <QJsonObject>
#include <optional>

namespace oc {

namespace google {

OAuthClient oauthClient();
// Where the configured client came from: "environment", "file", "builtin"
// or "" when none is configured.
QString oauthClientSource();

// The refresh token as stored in the SecretStore.
QByteArray encodeCredentials(const QString& refreshToken, const QStringList& scopes);
QString decodeRefreshToken(const QByteArray& stored);

// Wire-format conversions, exposed for tests.
std::optional<Event> eventFromJson(const QJsonObject& item);
std::optional<CalendarInfo> calendarFromJson(const QJsonObject& item);
QJsonObject eventBody(const EventDraft& draft, const QSet<Field>& fields, bool includeId);
// Strips Google's HTML descriptions down to plain text for display.
QString htmlToPlain(const QString& html);

}  // namespace google

class GoogleProvider : public Provider {
 public:
  GoogleProvider(Http& http, OAuthClient client, QString refreshToken);
  // Starts with a known access token (right after sign-in).
  void setAccessToken(const QString& token, const QDateTime& expiresAt);

  Result<QList<CalendarInfo>> listCalendars() override;
  Result<QList<Event>> listEvents(const CalendarInfo& calendar, const QDateTime& from, const QDateTime& to) override;
  Result<Event> createEvent(const CalendarInfo& calendar, const EventDraft& draft) override;
  Result<Event> updateEvent(const CalendarInfo& calendar, const QString& eventId, const EventChange& change,
                            const QString& etag) override;
  Status deleteEvent(const CalendarInfo& calendar, const QString& eventId, const QString& etag) override;

 private:
  Status ensureToken();
  // Sends with the bearer token; on 401 refreshes once and retries.
  Result<HttpResponse> authorized(HttpRequest request);
  Result<Event> getEvent(const CalendarInfo& calendar, const QString& eventId);

  Http& http_;
  OAuthClient client_;
  QString refreshToken_;
  QString accessToken_;
  QDateTime expiresAt_;
};

}  // namespace oc
