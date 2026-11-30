#include "Http.h"

#include <QBuffer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

namespace oc {

NetworkHttp::NetworkHttp() : manager_(new QNetworkAccessManager()) {
  manager_->setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
  manager_->setStrictTransportSecurityEnabled(true);
}

NetworkHttp::~NetworkHttp() { delete manager_; }

Result<HttpResponse> NetworkHttp::send(const HttpRequest& request) {
  if (request.url.scheme() != QLatin1String("https") || request.url.host().isEmpty())
    return Error::make("network", "Refusing a non-HTTPS request");

  QNetworkRequest req(request.url);
  req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
  req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
  req.setRawHeader("User-Agent", "omarchy-calendars");
  for (const auto& [name, value] : request.headers) req.setRawHeader(name, value);

  QBuffer* body = nullptr;
  if (!request.body.isEmpty()) {
    body = new QBuffer();
    body->setData(request.body);
    body->open(QIODevice::ReadOnly);
  }
  QNetworkReply* reply = manager_->sendCustomRequest(req, request.method, body);
  if (body) body->setParent(reply);

  QEventLoop loop;
  QTimer timer;
  timer.setSingleShot(true);
  bool timedOut = false;
  bool tooLarge = false;
  QByteArray data;

  QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
    timedOut = true;
    reply->abort();
  });
  QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
    data += reply->readAll();
    if (data.size() > limits::kMaxResponseBytes) {
      tooLarge = true;
      reply->abort();
    }
  });
  QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
  timer.start(request.timeoutMs);
  loop.exec();
  if (!tooLarge) data += reply->readAll();

  const QVariant statusAttr = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
  HttpResponse response;
  response.status = statusAttr.isValid() ? statusAttr.toInt() : 0;
  response.body = data;
  response.etag = reply->rawHeader("ETag");
  response.retryAfter = reply->rawHeader("Retry-After");
  const QNetworkReply::NetworkError netError = reply->error();
  const QString errorText = reply->errorString();
  reply->deleteLater();

  if (timedOut) return Error::make("network", "The request timed out", true);
  if (tooLarge) return Error::make("network", "The response exceeds its size limit");
  if (response.status == 0)
    return Error::make("network", "Network error: " + errorText, true);
  Q_UNUSED(netError);
  return response;
}

Error httpError(const HttpResponse& response, const QString& context) {
  QString detail;
  const QJsonObject root = QJsonDocument::fromJson(response.body).object();
  const QJsonValue error = root.value("error");
  if (error.isObject()) {
    detail = error.toObject().value("message").toString().left(300);
  } else if (error.isString()) {
    // OAuth token endpoint: {"error": "invalid_grant", "error_description": ...}
    detail = error.toString().left(100);
    if (detail == QLatin1String("invalid_grant")) {
      Error e = Error::make("reauth", context + ": sign-in expired or was revoked");
      e.httpStatus = response.status;
      return e;
    }
  }

  const int s = response.status;
  QString code = "http";
  bool transient = false;
  if (s == 401) code = "reauth";
  // Google reports quota exhaustion as 403 rateLimitExceeded.
  else if (s == 403 && detail.contains(QLatin1String("rate limit"), Qt::CaseInsensitive)) { code = "rate_limited"; transient = true; }
  else if (s == 403) code = "forbidden";
  else if (s == 404 || s == 410) code = "not_found";
  else if (s == 409) code = "conflict";
  else if (s == 412) code = "changed_remotely";
  else if (s == 429) { code = "rate_limited"; transient = true; }
  else if (s >= 500) { code = "server"; transient = true; }
  else if (s >= 300 && s < 400) code = "redirect";

  Error e = Error::make(code, QString("%1: HTTP %2%3").arg(context).arg(s).arg(detail.isEmpty() ? QString() : " — " + detail), transient);
  e.httpStatus = s;
  return e;
}

}  // namespace oc
