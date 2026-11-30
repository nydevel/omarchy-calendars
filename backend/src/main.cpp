// omarchy-calendars — the calendar backend behind the Omarchy bar widget.
//
// Every command prints one JSON object on stdout ({"ok": true, ...} or
// {"ok": false, "error": {"code", "message"}}) and exits 0 on success, 1 on
// failure. `login` additionally prints {"event": "browser", "url": ...} as
// soon as the browser should open. Commands that take an event read one JSON
// line from standard input, so event text never appears in process lists.
//
//   status                          accounts, sync state, unsent changes
//   providers                       calendar services and their availability
//   login google                    sign in through the browser
//   logout <account>                revoke and forget an account
//   calendar <account> <id> on|off  show or hide a calendar
//   sync [--from D --to D] [--account A]   send changes, then download
//   push                            send queued changes
//   events <from> <to>              cached events overlapping [from, to)
//   create|update|delete [--push]   queue a change (JSON on stdin)
//   discard|retry <operation>       resolve a failed change
//   notify [--locale L] [--dry-run] show reminders that are due now

#include "Engine.h"
#include "Http.h"
#include "Notifier.h"
#include "Paths.h"
#include "SecretStore.h"
#include "Store.h"
#include "providers/GoogleProvider.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QProcess>
#include <QTimeZone>
#include <cstdio>

using namespace oc;

namespace {

constexpr auto kVersion = "0.1.0";

void print(const QJsonObject& json) {
  const QByteArray bytes = QJsonDocument(json).toJson(QJsonDocument::Compact) + "\n";
  std::fwrite(bytes.constData(), 1, bytes.size(), stdout);
  std::fflush(stdout);
}

int fail(const Error& e) {
  print({{"ok", false}, {"error", QJsonObject{{"code", e.code}, {"message", e.message}, {"transient", e.transient}}}});
  return 1;
}

int fail(const QString& code, const QString& message) { return fail(Error::make(code, message)); }

int done(const Result<QJsonObject>& result) {
  if (!result) return fail(result.error());
  print(result.value());
  return 0;
}

int done(const Status& status) {
  if (!status) return fail(status.error());
  print({{"ok", true}});
  return 0;
}

Result<QJsonObject> readInput() {
  QFile in;
  if (!in.open(stdin, QIODevice::ReadOnly)) return Error::make("invalid", "Cannot read standard input");
  QByteArray line;
  while (line.size() <= limits::kMaxStdinBytes) {
    const QByteArray chunk = in.readLine(limits::kMaxStdinBytes + 1 - line.size());
    if (chunk.isEmpty()) break;
    line += chunk;
    if (line.endsWith('\n')) break;
  }
  if (line.size() > limits::kMaxStdinBytes) return Error::make("invalid", "The input is too large");
  QJsonParseError error;
  const QJsonDocument doc = QJsonDocument::fromJson(line.trimmed(), &error);
  if (error.error != QJsonParseError::NoError || !doc.isObject()) return Error::make("invalid", "The input is not a JSON object");
  return doc.object();
}

Result<QDate> parseDate(const QString& text) {
  const QDate date = QDate::fromString(text, Qt::ISODate);
  if (!date.isValid() || date.year() < 1971 || date.year() > 2200) return Error::make("invalid", "Invalid date: " + text.left(20));
  return date;
}

QString option(const QStringList& args, const QString& name) {
  const int i = args.indexOf(name);
  return (i >= 0 && i + 1 < args.size()) ? args.at(i + 1) : QString();
}

struct Context {
  NetworkHttp http;
  std::unique_ptr<SecretStore> secrets = openSecretStore();

  Engine engine() {
    return Engine([this](const Account& account) { return makeProvider(account, *secrets, http); });
  }
};

int lockOrFail(paths::Lock& lock, int timeoutMs = 60000) {
  if (Status s = lock.acquire(timeoutMs); !s) return fail(s.error());
  return 0;
}

void openBrowser(const QUrl& url) {
  print({{"event", "browser"}, {"url", url.toString(QUrl::FullyEncoded)}});
  // xdg-open hands the URL to the default browser; no shell is involved.
  QProcess::startDetached("xdg-open", {url.toString(QUrl::FullyEncoded)});
}

int cmdLogin(Context& ctx, const QStringList& args) {
  const QString provider = args.value(0);
  if (provider != "google") return fail("unsupported", "Only Google sign-in is available in this version");

  const OAuthClient client = google::oauthClient();
  if (!client.configured())
    return fail("not_configured", "No Google OAuth client is configured; see docs/google-oauth-client.md");

  auto tokens = oauth::loopbackLogin(ctx.http, client, openBrowser);
  if (!tokens) return fail(tokens.error());

  GoogleProvider session(ctx.http, client, tokens->refreshToken);
  session.setAccessToken(tokens->accessToken, tokens->expiresAt);
  auto calendars = session.listCalendars();
  if (!calendars) return fail(calendars.error());

  QString identity;
  for (const CalendarInfo& c : *calendars)
    if (c.primary) identity = c.id;
  if (identity.isEmpty()) return fail("protocol", "The Google account has no primary calendar");

  paths::Lock lock;
  if (int rc = lockOrFail(lock)) return rc;

  const QString accountId = accountIdFor("google", identity);
  if (Status s = ctx.secrets->save(accountId, "Omarchy Calendars — Google (" + identity + ")",
                                   google::encodeCredentials(tokens->refreshToken, tokens->grantedScopes));
      !s)
    return fail(s.error());

  auto accounts = store::loadAccounts();
  if (!accounts) return fail(accounts.error());
  Account* existing = nullptr;
  for (Account& a : *accounts)
    if (a.id == accountId) existing = &a;
  if (!existing) {
    if (accounts->size() >= limits::kMaxAccounts) return fail("invalid", "Too many accounts");
    accounts->append(Account{accountId, "google", identity, {}});
    existing = &accounts->last();
  }
  existing->identity = identity;
  existing->calendars = store::mergeCalendars(existing->calendars, *calendars);
  if (Status s = store::saveAccounts(*accounts); !s) return fail(s.error());

  // First download right away, so the panel has something to show.
  Engine engine([&](const Account& account) -> Result<std::unique_ptr<Provider>> {
    auto provider = std::make_unique<GoogleProvider>(ctx.http, client, tokens->refreshToken);
    provider->setAccessToken(tokens->accessToken, tokens->expiresAt);
    Q_UNUSED(account);
    return std::unique_ptr<Provider>(std::move(provider));
  });
  auto synced = engine.sync(Engine::defaultFrom(), Engine::defaultTo(), accountId);
  QJsonObject out{{"ok", true}, {"account", accountId}, {"identity", identity}, {"secretStore", ctx.secrets->kind()}};
  if (synced) out.insert("sync", *synced);
  print(out);
  return 0;
}

int cmdLogout(Context& ctx, const QStringList& args) {
  const QString accountId = args.value(0);
  paths::Lock lock;
  if (int rc = lockOrFail(lock)) return rc;
  auto accounts = store::loadAccounts();
  if (!accounts) return fail(accounts.error());
  const qsizetype before = accounts->size();
  QString provider;
  for (const Account& a : *accounts)
    if (a.id == accountId) provider = a.provider;
  accounts->removeIf([&](const Account& a) { return a.id == accountId; });
  if (accounts->size() == before) return fail("not_found", "No such account");

  // Revoke at the provider first; forget locally whatever happens.
  bool revoked = false;
  if (provider == "google") {
    auto stored = ctx.secrets->load(accountId);
    if (stored && !stored->isEmpty())
      revoked = oauth::revoke(ctx.http, google::oauthClient(), google::decodeRefreshToken(*stored)).ok();
  }
  ctx.secrets->remove(accountId);
  store::removeAccountData(accountId);
  auto queue = store::loadQueue();
  if (queue) {
    queue->removeIf([&](const store::Operation& op) { return op.accountId == accountId; });
    store::saveQueue(*queue);
  }
  auto status = store::loadStatus();
  if (status) {
    status->remove(accountId);
    store::saveStatus(*status);
  }
  if (Status s = store::saveAccounts(*accounts); !s) return fail(s.error());
  print({{"ok", true}, {"revoked", revoked}});
  return 0;
}

int cmdCalendar(const QStringList& args) {
  if (args.size() != 3 || (args[2] != "on" && args[2] != "off")) return fail("usage", "calendar <account> <id> on|off");
  paths::Lock lock;
  if (int rc = lockOrFail(lock)) return rc;
  auto accounts = store::loadAccounts();
  if (!accounts) return fail(accounts.error());
  for (Account& a : *accounts) {
    if (a.id != args[0]) continue;
    CalendarInfo* c = a.calendar(args[1]);
    if (!c) break;
    c->enabled = args[2] == "on";
    return done(store::saveAccounts(*accounts));
  }
  return fail("not_found", "No such calendar");
}

int cmdStatus(Context& ctx) {
  auto result = ctx.engine().status();
  if (!result) return fail(result.error());
  QJsonObject out = *result;
  out.insert("version", kVersion);
  out.insert("secretStore", ctx.secrets->kind());
  out.insert("googleClient", google::oauthClientSource());
  out.insert("timeZone", QString::fromUtf8(QTimeZone::systemTimeZoneId()));
  print(out);
  return 0;
}

int cmdProviders() {
  QJsonArray list;
  for (const ProviderInfo& p : providerCatalog())
    list.append(QJsonObject{{"kind", p.kind}, {"name", p.name}, {"writable", p.writable}, {"available", p.available},
                            {"configured", p.kind != "google" || google::oauthClient().configured()}});
  print({{"ok", true}, {"providers", list}});
  return 0;
}

int cmdSync(Context& ctx, const QStringList& args) {
  QDate from = Engine::defaultFrom(), to = Engine::defaultTo();
  if (!option(args, "--from").isEmpty() || !option(args, "--to").isEmpty()) {
    auto f = parseDate(option(args, "--from"));
    auto t = parseDate(option(args, "--to"));
    if (!f) return fail(f.error());
    if (!t) return fail(t.error());
    if (*f >= *t || f->daysTo(*t) > 800) return fail("invalid", "Invalid sync window");
    from = *f;
    to = *t;
  }
  paths::Lock lock;
  if (int rc = lockOrFail(lock, 2000)) return rc;
  return done(ctx.engine().sync(from, to, option(args, "--account")));
}

int cmdEvents(Context& ctx, const QStringList& args) {
  if (args.size() != 2) return fail("usage", "events <from> <to>");
  auto from = parseDate(args[0]);
  auto to = parseDate(args[1]);
  if (!from) return fail(from.error());
  if (!to) return fail(to.error());
  if (*from >= *to || from->daysTo(*to) > 800) return fail("invalid", "Invalid range");
  return done(ctx.engine().events(*from, *to));
}

int cmdMutation(Context& ctx, const QString& command, const QStringList& args) {
  auto input = readInput();
  if (!input) return fail(input.error());
  paths::Lock lock;
  if (int rc = lockOrFail(lock, 30000)) return rc;
  Engine engine = ctx.engine();
  Result<QJsonObject> result = command == "create" ? engine.create(*input)
                               : command == "update" ? engine.update(*input)
                                                     : engine.remove(*input);
  if (!result) return fail(result.error());
  QJsonObject out = *result;
  if (args.contains("--push")) {
    auto pushed = engine.push();
    if (pushed) out.insert("push", *pushed);
    else out.insert("push", QJsonObject{{"ok", false}, {"error", QJsonObject{{"code", pushed.error().code}, {"message", pushed.error().message}}}});
  }
  print(out);
  return 0;
}

int cmdNotify(Context& ctx, const QStringList& args) {
  const QDate today = QDate::currentDate();
  auto events = ctx.engine().events(today.addDays(-1), today.addDays(30));
  if (!events) return fail(events.error());

  const QDateTime now = QDateTime::currentDateTimeUtc();
  const QList<DueReminder> due = dueReminders(events->value("events").toArray(), now, 10);
  if (due.isEmpty()) {
    print({{"ok", true}, {"shown", 0}});
    return 0;
  }

  paths::Lock lock;
  if (int rc = lockOrFail(lock, 10000)) return rc;
  auto marks = notifier::loadMarks();
  if (!marks) return fail(marks.error());

  const QString localeName = option(args, "--locale");
  const QLocale locale = localeName.isEmpty() ? QLocale::system() : QLocale(QString(localeName).replace('-', '_'));
  const bool dryRun = args.contains("--dry-run");
  int shown = 0;
  QJsonArray list;
  for (const DueReminder& r : due) {
    if (marks->contains(r.key)) continue;
    const QDateTime localStart = r.start.toLocalTime();
    QString when;
    if (r.allDay) {
      when = locale.toString(localStart.date(), QLocale::LongFormat);
    } else {
      when = locale.toString(localStart.time(), QLocale::ShortFormat);
      if (r.end > r.start) when += " – " + locale.toString(r.end.toLocalTime().time(), QLocale::ShortFormat);
      if (localStart.date() != QDate::currentDate()) when = locale.toString(localStart.date(), QLocale::ShortFormat) + " " + when;
    }
    if (!dryRun) {
      if (Status s = notifier::send(r.title, notifier::bodyFor(r, when)); !s) return fail(s.error());
      marks->insert(r.key, isoUtc(now));
    }
    list.append(QJsonObject{{"title", r.title}, {"when", when}, {"minutesBefore", r.minutesBefore}});
    shown++;
  }
  if (!dryRun)
    if (Status s = notifier::saveMarks(*marks); !s) return fail(s.error());
  print({{"ok", true}, {"shown", shown}, {"reminders", list}});
  return 0;
}

int run(const QStringList& argv) {
  const QString command = argv.value(1);
  const QStringList args = argv.mid(2);
  Context ctx;

  if (command == "status") return cmdStatus(ctx);
  if (command == "providers") return cmdProviders();
  if (command == "login") return cmdLogin(ctx, args);
  if (command == "logout") return cmdLogout(ctx, args);
  if (command == "calendar") return cmdCalendar(args);
  if (command == "sync") return cmdSync(ctx, args);
  if (command == "events") return cmdEvents(ctx, args);
  if (command == "create" || command == "update" || command == "delete") return cmdMutation(ctx, command, args);
  if (command == "push") {
    paths::Lock lock;
    if (int rc = lockOrFail(lock, 2000)) return rc;
    return done(ctx.engine().push());
  }
  if (command == "discard" || command == "retry") {
    paths::Lock lock;
    if (int rc = lockOrFail(lock, 30000)) return rc;
    Engine engine = ctx.engine();
    return done(command == "discard" ? engine.discard(args.value(0)) : engine.retry(args.value(0)));
  }
  if (command == "notify") return cmdNotify(ctx, args);
  if (command == "version" || command == "--version") {
    print({{"ok", true}, {"version", kVersion}});
    return 0;
  }
  return fail("usage", "Unknown command. See the comment at the top of main.cpp or README.md.");
}

}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  QCoreApplication::setApplicationName("omarchy-calendars");
  QCoreApplication::setApplicationVersion(kVersion);
  return run(app.arguments());
}
