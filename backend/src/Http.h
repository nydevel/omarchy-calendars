// Blocking HTTPS client for a short-lived command-line process.
//
// Only https:// URLs are accepted, redirects are never followed (so a bearer
// token can never be forwarded to another host), every request has a
// timeout, and response bodies are capped. The interface is virtual so tests
// can substitute recorded responses.
#pragma once

#include "Common.h"

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QUrl>

class QNetworkAccessManager;

namespace oc {

struct HttpRequest {
  QByteArray method = "GET";
  QUrl url;
  QList<QPair<QByteArray, QByteArray>> headers;
  QByteArray body;
  int timeoutMs = 30000;

  void setHeader(const QByteArray& name, const QByteArray& value) { headers.append({name, value}); }
};

struct HttpResponse {
  int status = 0;
  QByteArray body;
  QByteArray etag;
  QByteArray retryAfter;
};

class Http {
 public:
  virtual ~Http() = default;
  // Returns a response for every HTTP status; an Error only when no HTTP
  // exchange completed (DNS, TLS, timeout, size limit).
  virtual Result<HttpResponse> send(const HttpRequest& request) = 0;
};

class NetworkHttp : public Http {
 public:
  NetworkHttp();
  ~NetworkHttp() override;
  Result<HttpResponse> send(const HttpRequest& request) override;

 private:
  QNetworkAccessManager* manager_;
};

// Maps a non-2xx response to an Error with a stable code.
Error httpError(const HttpResponse& response, const QString& context);

}  // namespace oc
