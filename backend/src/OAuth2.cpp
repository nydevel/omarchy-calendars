#include "OAuth2.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>

namespace oc::oauth {
namespace {

QString randomUrlSafe(int bytes) {
  QByteArray data(bytes, Qt::Uninitialized);
  QRandomGenerator::system()->fillRange(reinterpret_cast<quint32*>(data.data()), bytes / 4);
  return QString::fromLatin1(data.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QByteArray formEncode(const QList<QPair<QString, QString>>& fields) {
  QUrlQuery query;
  for (const auto& [k, v] : fields) query.addQueryItem(k, v);
  // QUrlQuery leaves '+' unencoded, which form decoding reads as a space.
  return query.toString(QUrl::FullyEncoded).replace("+", "%2B").toUtf8();
}

const char* kPage = R"(<!doctype html><html><head><meta charset="utf-8"><title>Omarchy Calendars</title>
<style>body{font-family:sans-serif;background:#111;color:#eee;display:flex;align-items:center;justify-content:center;height:100vh;margin:0}
main{text-align:center}h1{font-weight:500}</style></head><body><main><h1>%1</h1><p>%2</p></main></body></html>)";

void respond(QTcpSocket* socket, int status, const QString& title, const QString& text) {
  const QByteArray body = QString(kPage).arg(title, text).toUtf8();
  QByteArray head = "HTTP/1.1 " + QByteArray::number(status) + (status == 200 ? " OK" : " Bad Request") + "\r\n";
  head += "Content-Type: text/html; charset=utf-8\r\n";
  head += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
  head += "Cache-Control: no-store\r\nConnection: close\r\nReferrer-Policy: no-referrer\r\n\r\n";
  socket->write(head + body);
  socket->flush();
  socket->disconnectFromHost();
}

}  // namespace

QString pkceVerifier() { return randomUrlSafe(48); }  // 64 characters

QString pkceChallenge(const QString& verifier) {
  const QByteArray digest = QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256);
  return QString::fromLatin1(digest.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

Redirect parseRedirectRequest(const QByteArray& requestHead) {
  Redirect r;
  const int lineEnd = requestHead.indexOf("\r\n");
  const QByteArray line = lineEnd >= 0 ? requestHead.left(lineEnd) : requestHead;
  const QList<QByteArray> parts = line.split(' ');
  if (parts.size() != 3 || parts[0] != "GET" || !parts[2].startsWith("HTTP/1.")) return r;
  const QUrl url(QString::fromLatin1(parts[1]), QUrl::StrictMode);
  if (!url.isValid() || !url.isRelative()) return r;
  const QUrlQuery query(url);
  r.valid = true;
  r.path = url.path();
  r.code = query.queryItemValue("code", QUrl::FullyDecoded).left(4096);
  r.state = query.queryItemValue("state", QUrl::FullyDecoded).left(256);
  r.error = query.queryItemValue("error", QUrl::FullyDecoded).left(128);
  return r;
}

Result<TokenSet> parseTokenResponse(const HttpResponse& response) {
  if (response.status != 200) return httpError(response, "Token request");
  QJsonParseError parseError;
  const QJsonObject json = QJsonDocument::fromJson(response.body, &parseError).object();
  if (parseError.error != QJsonParseError::NoError) return Error::make("protocol", "Invalid token response");

  TokenSet tokens;
  tokens.accessToken = json.value("access_token").toString();
  tokens.refreshToken = json.value("refresh_token").toString();
  const int expiresIn = json.value("expires_in").toInt(3600);
  tokens.expiresAt = QDateTime::currentDateTimeUtc().addSecs(std::clamp(expiresIn, 60, 86400));
  tokens.grantedScopes = json.value("scope").toString().split(' ', Qt::SkipEmptyParts);

  auto sane = [](const QString& t) {
    if (t.size() > 8192) return false;
    for (QChar c : t)
      if (c.unicode() < 0x21 || c.unicode() > 0x7e) return false;
    return true;
  };
  if (tokens.accessToken.isEmpty() || !sane(tokens.accessToken) || !sane(tokens.refreshToken))
    return Error::make("protocol", "The token response is malformed");
  return tokens;
}

Result<TokenSet> loopbackLogin(Http& http, const OAuthClient& client, const BrowserOpener& openBrowser, int timeoutMs) {
  if (!client.configured()) return Error::make("not_configured", "No OAuth client is configured");

  QTcpServer server;
  if (!server.listen(QHostAddress::LocalHost, 0))
    return Error::make("login", "Cannot listen on 127.0.0.1");
  const QString redirectUri = QString("http://127.0.0.1:%1/").arg(server.serverPort());

  const QString verifier = pkceVerifier();
  const QString state = randomUrlSafe(24);

  QUrl auth = client.authorizationUrl;
  QUrlQuery q;
  q.addQueryItem("client_id", client.clientId);
  q.addQueryItem("redirect_uri", redirectUri);
  q.addQueryItem("response_type", "code");
  q.addQueryItem("scope", client.scopes.join(' '));
  q.addQueryItem("state", state);
  q.addQueryItem("code_challenge", pkceChallenge(verifier));
  q.addQueryItem("code_challenge_method", "S256");
  for (const auto& [k, v] : client.extraAuthorizationParameters) q.addQueryItem(k, v);
  auth.setQuery(q);

  QEventLoop loop;
  QTimer timer;
  timer.setSingleShot(true);
  QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);

  QString code;
  QString failure;
  QObject::connect(&server, &QTcpServer::newConnection, &loop, [&] {
    while (QTcpSocket* socket = server.nextPendingConnection()) {
      socket->setParent(&server);
      QObject::connect(socket, &QTcpSocket::readyRead, &loop, [&, socket] {
        if (socket->bytesAvailable() > 16384) {
          socket->abort();
          return;
        }
        const QByteArray head = socket->peek(16384);
        if (!head.contains("\r\n\r\n")) return;  // wait for the full head
        socket->readAll();
        const Redirect r = parseRedirectRequest(head);
        if (!r.valid || r.path != "/") {
          respond(socket, 400, "Not found", "");
          return;
        }
        if (r.state != state) {
          respond(socket, 400, "Sign-in failed", "The response did not match this sign-in. Try again from the calendar.");
          return;
        }
        if (!r.error.isEmpty()) {
          failure = r.error;
          respond(socket, 400, "Sign-in cancelled", "You can close this tab.");
        } else if (r.code.isEmpty()) {
          failure = "missing_code";
          respond(socket, 400, "Sign-in failed", "No authorization code was returned.");
        } else {
          code = r.code;
          respond(socket, 200, "Signed in", "You can close this tab and return to the calendar.");
        }
        // Let the page flush before the loop ends.
        QTimer::singleShot(200, &loop, &QEventLoop::quit);
      });
    }
  });

  openBrowser(auth);
  timer.start(timeoutMs);
  loop.exec();
  server.close();

  if (!failure.isEmpty()) {
    if (failure == "access_denied") return Error::make("login_cancelled", "Access was not granted");
    return Error::make("login", "Sign-in failed: " + failure);
  }
  if (code.isEmpty()) return Error::make("login_timeout", "Sign-in timed out");

  HttpRequest request;
  request.method = "POST";
  request.url = client.tokenUrl;
  request.setHeader("Content-Type", "application/x-www-form-urlencoded");
  request.setHeader("Accept", "application/json");
  QList<QPair<QString, QString>> fields{
      {"grant_type", "authorization_code"},
      {"code", code},
      {"redirect_uri", redirectUri},
      {"client_id", client.clientId},
      {"code_verifier", verifier},
  };
  if (!client.clientSecret.isEmpty()) fields.append({"client_secret", client.clientSecret});
  request.body = formEncode(fields);

  auto response = http.send(request);
  if (!response) return response.error();
  auto tokens = parseTokenResponse(*response);
  if (!tokens) return tokens;
  if (tokens->refreshToken.isEmpty())
    return Error::make("protocol", "The provider did not return a refresh token");
  if (!tokens->grantedScopes.isEmpty()) {
    for (const QString& scope : client.scopes)
      if (!tokens->grantedScopes.contains(scope))
        return Error::make("scope_denied", "Calendar access was not granted on the consent screen");
  }
  return tokens;
}

Result<TokenSet> refresh(Http& http, const OAuthClient& client, const QString& refreshToken) {
  HttpRequest request;
  request.method = "POST";
  request.url = client.tokenUrl;
  request.setHeader("Content-Type", "application/x-www-form-urlencoded");
  request.setHeader("Accept", "application/json");
  QList<QPair<QString, QString>> fields{
      {"grant_type", "refresh_token"},
      {"refresh_token", refreshToken},
      {"client_id", client.clientId},
  };
  if (!client.clientSecret.isEmpty()) fields.append({"client_secret", client.clientSecret});
  request.body = formEncode(fields);
  auto response = http.send(request);
  if (!response) return response.error();
  if (response->status == 400 || response->status == 401) {
    Error e = httpError(*response, "Token refresh");
    e.code = "reauth";
    return e;
  }
  return parseTokenResponse(*response);
}

Status revoke(Http& http, const OAuthClient& client, const QString& token) {
  if (client.revocationUrl.isEmpty() || token.isEmpty()) return Status::success();
  HttpRequest request;
  request.method = "POST";
  request.url = client.revocationUrl;
  request.setHeader("Content-Type", "application/x-www-form-urlencoded");
  request.body = formEncode({{"token", token}});
  auto response = http.send(request);
  if (!response) return response.error();
  if (response->status == 200 || response->status == 400) return Status::success();
  return httpError(*response, "Token revocation");
}

}  // namespace oc::oauth
