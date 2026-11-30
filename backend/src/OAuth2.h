// OAuth 2.0 for installed applications (RFC 8252): authorization code with
// PKCE (RFC 7636), delivered to a one-shot HTTP listener on 127.0.0.1.
//
// Provider-neutral: Google uses it now, Microsoft can reuse it with its own
// endpoints. Nothing here stores tokens; callers hand the refresh token to a
// SecretStore and keep access tokens in memory only.
#pragma once

#include "Common.h"
#include "Http.h"

#include <QDateTime>
#include <QStringList>
#include <QUrl>
#include <functional>

namespace oc {

struct OAuthClient {
  QString clientId;
  // Installed-app "secrets" are not confidential (RFC 8252 §8.5); Google
  // still requires one at the token endpoint for Desktop clients.
  QString clientSecret;
  QUrl authorizationUrl;
  QUrl tokenUrl;
  QUrl revocationUrl;
  QStringList scopes;
  QList<QPair<QString, QString>> extraAuthorizationParameters;

  bool configured() const { return !clientId.isEmpty(); }
};

struct TokenSet {
  QString accessToken;
  QString refreshToken;
  QDateTime expiresAt;
  QStringList grantedScopes;
};

namespace oauth {

QString pkceVerifier();
QString pkceChallenge(const QString& verifier);

// Called with the authorization URL once the listener is ready. The default
// opens the system browser with xdg-open.
using BrowserOpener = std::function<void(const QUrl&)>;

Result<TokenSet> loopbackLogin(Http& http, const OAuthClient& client, const BrowserOpener& openBrowser,
                               int timeoutMs = 5 * 60 * 1000);

Result<TokenSet> refresh(Http& http, const OAuthClient& client, const QString& refreshToken);

// Best effort; a token that is already invalid counts as revoked.
Status revoke(Http& http, const OAuthClient& client, const QString& token);

// Parses a token endpoint response. Exposed for tests.
Result<TokenSet> parseTokenResponse(const HttpResponse& response);

// Parses "GET /path?query HTTP/1.1" from the redirect. Exposed for tests.
struct Redirect {
  bool valid = false;
  QString path;
  QString code;
  QString state;
  QString error;
};
Redirect parseRedirectRequest(const QByteArray& requestHead);

}  // namespace oauth
}  // namespace oc
