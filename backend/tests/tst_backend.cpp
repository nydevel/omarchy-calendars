// Backend unit tests. No network and no real account: Google responses are
// fixtures, the engine runs against an in-memory provider, and every test
// gets its own XDG directories.
//
// The Secret Service round trip touches the user's real keyring, so it runs
// only with OC_TEST_SECRET_SERVICE=1 (it stores and deletes one test item).

#include "Engine.h"
#include "Model.h"
#include "Notifier.h"
#include "OAuth2.h"
#include "Paths.h"
#include "SecretStore.h"
#include "Store.h"
#include "providers/GoogleClient.h"
#include "providers/GoogleProvider.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <sys/stat.h>

using namespace oc;

namespace {

QJsonObject fixture(const QString& name) {
  QFile file(QStringLiteral(FIXTURES) + "/" + name);
  if (!file.open(QIODevice::ReadOnly)) qFatal("missing fixture %s", qPrintable(name));
  return QJsonDocument::fromJson(file.readAll()).object();
}

// In-memory calendar service with scripted failures.
class FakeProvider : public Provider {
 public:
  struct Shared {
    QList<CalendarInfo> calendars;
    QMap<QString, QList<Event>> events;  // by calendar id
    QList<QString> log;
    QMap<QString, Error> failNext;  // by operation kind
  };

  explicit FakeProvider(Shared& s) : s_(s) {}

  Result<QList<CalendarInfo>> listCalendars() override { return s_.calendars; }

  Result<QList<Event>> listEvents(const CalendarInfo& c, const QDateTime&, const QDateTime&) override {
    s_.log.append("list " + c.id);
    return s_.events.value(c.id);
  }

  Result<Event> createEvent(const CalendarInfo& c, const EventDraft& d) override {
    s_.log.append("create " + d.id);
    if (s_.failNext.contains("create")) return s_.failNext.take("create");
    Event e;
    e.id = d.id;
    d.applyTo(e, true);
    e.etag = "\"1\"";
    s_.events[c.id].append(e);
    return e;
  }

  Result<Event> updateEvent(const CalendarInfo& c, const QString& id, const EventChange& change, const QString& etag) override {
    s_.log.append("update " + id + " " + store::fieldNames(change.fields).join(',') + " " + etag);
    if (s_.failNext.contains("update")) return s_.failNext.take("update");
    for (Event& e : s_.events[c.id]) {
      if (e.id != id) continue;
      change.draft.applyTo(e, change.fields.contains(Field::Times));
      e.etag = "\"2\"";
      return e;
    }
    return Error::make("not_found", "missing");
  }

  Status deleteEvent(const CalendarInfo& c, const QString& id, const QString&) override {
    s_.log.append("delete " + id);
    if (s_.failNext.contains("delete")) return s_.failNext.take("delete");
    s_.events[c.id].removeIf([&](const Event& e) { return e.id == id || e.recurringEventId == id; });
    return Status::success();
  }

 private:
  Shared& s_;
};

Event timedEvent(const QString& id, const QString& title, const QDateTime& start, int minutes) {
  Event e;
  e.id = id;
  e.title = title;
  e.start = start.toUTC();
  e.end = start.addSecs(minutes * 60).toUTC();
  e.etag = "\"0\"";
  return e;
}

QDateTime localAt(const QDate& date, int hour) { return QDateTime(date, QTime(hour, 0), QTimeZone::LocalTime); }

}  // namespace

class BackendTest : public QObject {
  Q_OBJECT

 private:
  std::unique_ptr<QTemporaryDir> home_;
  FakeProvider::Shared shared_;

  Engine engine() {
    return Engine([this](const Account&) -> Result<std::unique_ptr<Provider>> {
      return std::unique_ptr<Provider>(new FakeProvider(shared_));
    });
  }

  QDate day() const { return QDate::currentDate().addDays(3); }

  void seedAccount() {
    CalendarInfo work;
    work.id = "work@example.com";
    work.name = "Work";
    work.color = "#ff0000";
    work.accessRole = "owner";
    work.primary = true;
    work.defaultReminders = {10};
    CalendarInfo holidays;
    holidays.id = "holidays";
    holidays.name = "Holidays";
    holidays.color = "#00ff00";
    holidays.accessRole = "reader";
    holidays.enabled = false;  // as calendarFromJson does for unselected calendars
    shared_.calendars = {work, holidays};
    QVERIFY(store::saveAccounts({Account{"google-test", "google", "work@example.com", shared_.calendars}}));
  }

  QJsonObject draftJson(const QString& title, int hour, int minutes = 60) {
    return {{"account", "google-test"},
            {"calendar", "work@example.com"},
            {"title", title},
            {"start", localAt(day(), hour).toString(Qt::ISODate)},
            {"end", localAt(day(), hour).addSecs(minutes * 60).toString(Qt::ISODate)},
            {"reminders", QJsonObject{{"useDefault", true}}}};
  }

  QJsonArray eventsOnDay() {
    auto r = engine().events(day(), day().addDays(1));
    if (!r) qWarning() << r.error().message;
    return r ? r->value("events").toArray() : QJsonArray();
  }

 private slots:
  void init() {
    home_ = std::make_unique<QTemporaryDir>();
    QVERIFY(home_->isValid());
    qputenv("XDG_CONFIG_HOME", (home_->path() + "/config").toUtf8());
    qputenv("XDG_DATA_HOME", (home_->path() + "/data").toUtf8());
    qputenv("XDG_STATE_HOME", (home_->path() + "/state").toUtf8());
    qunsetenv("OMARCHY_CALENDARS_GOOGLE_CLIENT_ID");
    shared_ = {};
  }

  // ---- OAuth

  void pkceMatchesRfc7636Vector() {
    QCOMPARE(oauth::pkceChallenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"),
             QString("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"));
    const QString verifier = oauth::pkceVerifier();
    QVERIFY(verifier.size() >= 43 && verifier.size() <= 128);
    QVERIFY(verifier != oauth::pkceVerifier());
  }

  void redirectParsing() {
    auto r = oauth::parseRedirectRequest("GET /?state=abc&code=4%2F0Ab_x HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    QVERIFY(r.valid);
    QCOMPARE(r.path, QString("/"));
    QCOMPARE(r.code, QString("4/0Ab_x"));
    QCOMPARE(r.state, QString("abc"));
    QVERIFY(oauth::parseRedirectRequest("POST / HTTP/1.1\r\n\r\n").valid == false);
    QVERIFY(oauth::parseRedirectRequest("GET http://evil.example/ HTTP/1.1\r\n\r\n").valid == false);
    QCOMPARE(oauth::parseRedirectRequest("GET /?error=access_denied&state=s HTTP/1.1\r\n\r\n").error, QString("access_denied"));
  }

  void tokenResponse() {
    HttpResponse ok{200, R"({"access_token":"ya29.a","refresh_token":"1/r","expires_in":3599,"scope":"a b"})", {}, {}};
    auto t = oauth::parseTokenResponse(ok);
    QVERIFY(t);
    QCOMPARE(t->refreshToken, QString("1/r"));
    QCOMPARE(t->grantedScopes, QStringList({"a", "b"}));
    HttpResponse revoked{400, R"({"error":"invalid_grant"})", {}, {}};
    QCOMPARE(oauth::parseTokenResponse(revoked).error().code, QString("reauth"));
    HttpResponse injected{200, "{\"access_token\":\"a\\nb\"}", {}, {}};
    QVERIFY(!oauth::parseTokenResponse(injected));
  }

  void googleClientResolution() {
    QCOMPARE(google::oauthClientSource(), QString(google::kBuiltinClientId[0] ? "builtin" : ""));
    QVERIFY(paths::writePrivateFile(paths::configDir() + "/google-client.json",
                                    R"({"installed":{"client_id":"abc.apps.googleusercontent.com","client_secret":"s"}})"));
    QCOMPARE(google::oauthClientSource(), QString("file"));
    QCOMPARE(google::oauthClient().clientId, QString("abc.apps.googleusercontent.com"));
    qputenv("OMARCHY_CALENDARS_GOOGLE_CLIENT_ID", "env-id");
    QCOMPARE(google::oauthClientSource(), QString("environment"));
    qunsetenv("OMARCHY_CALENDARS_GOOGLE_CLIENT_ID");
  }

  // ---- Google wire format

  void googleEvents() {
    const QJsonArray items = fixture("google-events.json").value("items").toArray();
    QList<Event> events;
    for (const QJsonValue& v : items)
      if (auto e = google::eventFromJson(v.toObject())) events.append(*e);
    QCOMPARE(events.size(), 3);  // the cancelled one is dropped

    const Event& timed = events[0];
    QCOMPARE(timed.title, QString("Standup"));
    QCOMPARE(timed.start, QDateTime(QDate(2026, 11, 24), QTime(4, 0), QTimeZone::UTC));
    QCOMPARE(timed.meetingUrl, QString("https://meet.google.com/abc-defg-hij"));
    QCOMPARE(timed.reminders.useDefault, false);
    QCOMPARE(timed.reminders.minutes, QList<int>({5, 30}));  // email reminder ignored
    QCOMPARE(timed.recurringEventId, QString("series1"));
    QCOMPARE(timed.description, QString("Agenda:\nItem & more <b>"));

    const Event& allDay = events[1];
    QVERIFY(allDay.allDay);
    QCOMPARE(allDay.startDate, QDate(2026, 11, 25));
    QCOMPARE(allDay.endDate, QDate(2026, 11, 26));

    const Event& hostile = events[2];
    QVERIFY(hostile.meetingUrl.isEmpty());  // javascript: link rejected
    QVERIFY(hostile.htmlLink.isEmpty());
    QVERIFY(!hostile.title.contains('\n'));
    QVERIFY(hostile.title.contains("<img"));  // kept as text; the panel renders PlainText
  }

  void googleCalendars() {
    QList<CalendarInfo> list;
    for (const QJsonValue& v : fixture("google-calendars.json").value("items").toArray())
      if (auto c = google::calendarFromJson(v.toObject())) list.append(*c);
    QCOMPARE(list.size(), 2);
    QVERIFY(list[0].primary && list[0].enabled && list[0].writable());
    QCOMPARE(list[0].defaultReminders, QList<int>({10}));
    QCOMPARE(list[1].name, QString("My holidays"));  // summaryOverride wins
    QVERIFY(!list[1].enabled && !list[1].writable());
    QCOMPARE(list[1].color, QString("#4285f4"));  // invalid colour replaced
  }

  void googleBodies() {
    EventDraft d;
    d.id = "abc123";
    d.title = "T";
    d.allDay = true;
    d.startDate = QDate(2026, 1, 2);
    d.endDate = QDate(2026, 1, 3);
    d.reminders.useDefault = false;
    d.reminders.minutes = {15};
    d.recurrence = "RRULE:FREQ=WEEKLY";
    const QSet<Field> all{Field::Title, Field::Description, Field::Location, Field::Times, Field::Reminders, Field::Recurrence};
    const QJsonObject create = google::eventBody(d, all, true);
    QCOMPARE(create.value("id").toString(), QString("abc123"));
    QCOMPARE(create.value("start").toObject(), QJsonObject({{"date", "2026-01-02"}}));
    QCOMPARE(create.value("reminders").toObject().value("overrides").toArray().size(), 1);
    QCOMPARE(create.value("recurrence").toArray().first().toString(), QString("RRULE:FREQ=WEEKLY"));

    const QJsonObject patch = google::eventBody(d, {Field::Title}, false);
    QCOMPARE(patch.keys(), QStringList({"summary"}));
    const QJsonObject times = google::eventBody(d, {Field::Times}, false);
    QVERIFY(times.value("start").toObject().value("dateTime").isNull());  // switches a timed event to all-day
  }

  void htmlToPlain() {
    QCOMPARE(google::htmlToPlain("plain <3 text"), QString("plain <3 text"));
    QCOMPARE(google::htmlToPlain("a<br>b &amp; &#x41;&#66; &lt;img&gt;"), QString("a\nb & AB <img>"));
    QCOMPARE(google::htmlToPlain("<a href=\"https://x\">link</a>&#0;"), QString("link&#0;"));
  }

  // ---- Model

  void drafts() {
    QJsonObject input{{"title", "  Lunch\n "}, {"start", "2026-03-01T12:00:00+05:00"}, {"end", "2026-03-01T13:00:00+05:00"},
                      {"repeat", "weekdays"}, {"reminders", QJsonObject{{"useDefault", false}, {"minutes", QJsonArray{30, 5, 5, -1, 99999, 1.5}}}}};
    auto d = parseDraft(input);
    QVERIFY(d);
    QCOMPARE(d->title, QString("Lunch"));
    QCOMPARE(d->start, QDateTime(QDate(2026, 3, 1), QTime(7, 0), QTimeZone::UTC));
    QCOMPARE(d->reminders.minutes, QList<int>({5, 30}));
    QCOMPARE(d->recurrence, QString("RRULE:FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR"));

    input["end"] = "2026-03-01T11:00:00+05:00";
    QCOMPARE(parseDraft(input).error().code, QString("invalid"));
    input["end"] = "2026-03-20T11:00:00+05:00";
    QVERIFY(!parseDraft(input));  // longer than a week
    input = {{"allDay", true}, {"start", "2026-03-01"}, {"end", "2026-03-01"}};
    QCOMPARE(parseDraft(input)->endDate, QDate(2026, 3, 2));
    input["repeat"] = "hourly";
    QVERIFY(!parseDraft(input));
  }

  void identifiers() {
    const QString id = newEventId();
    QCOMPARE(id.size(), 26);
    QVERIFY(QRegularExpression("^[0-9a-v]+$").match(id).hasMatch());
    QCOMPARE(accountIdFor("google", "A@x.com"), accountIdFor("google", "a@x.com"));
    QVERIFY(accountIdFor("google", "a@x.com").startsWith("google-"));
  }

  void cleanTextStripsControls() {
    QCOMPARE(cleanText(QString("a\u0007b c\td"), 100, false), QString("abc d"));
    QCOMPARE(cleanText("x\ny", 100, true), QString("x\ny"));
    QCOMPARE(cleanText(QString(5000, 'z'), 10, false).size(), 10);
  }

  // ---- Storage

  void privateFiles() {
    const QString path = paths::stateDir() + "/probe.json";
    QVERIFY(paths::writePrivateFile(path, "{}"));
    struct stat st {};
    QCOMPARE(::stat(QFile::encodeName(path).constData(), &st), 0);
    QCOMPARE(st.st_mode & 0777, 0600u);
    QVERIFY(QFile::link(path, paths::stateDir() + "/link.json"));
    QVERIFY(!paths::writePrivateFile(paths::stateDir() + "/link.json", "x"));
    QVERIFY(!paths::readFile(path, 1));
  }

  void fileSecretStore() {
    FileSecretStore store;
    QVERIFY(store.save("google-abc", "label", "secret"));
    QCOMPARE(*store.load("google-abc"), QByteArray("secret"));
    QVERIFY(store.remove("google-abc"));
    QVERIFY(store.load("google-abc")->isEmpty());
    QVERIFY(!store.save("../escape", "label", "x"));
  }

  void secretServiceRoundTrip() {
    if (qEnvironmentVariable("OC_TEST_SECRET_SERVICE") != "1") QSKIP("set OC_TEST_SECRET_SERVICE=1 to use the real keyring");
    QVERIFY(SecretServiceStore::available());
    SecretServiceStore store;
    const QString id = "selftest-" + newEventId().left(8);
    QVERIFY2(store.save(id, "Omarchy Calendars self-test (safe to delete)", "{\"refresh_token\":\"t\"}"), "save");
    auto loaded = store.load(id);
    QVERIFY2(loaded, loaded ? "" : qPrintable(loaded.error().message));
    QCOMPARE(*loaded, QByteArray("{\"refresh_token\":\"t\"}"));
    QVERIFY(store.remove(id));
    QVERIFY(store.load(id)->isEmpty());
  }

  void windowMerging() {
    store::CalendarCache cache;
    const QDate d0(2026, 1, 1);
    cache.events = {timedEvent("old-in", "x", localAt(d0.addDays(5), 9), 30), timedEvent("old-out", "y", localAt(d0.addDays(50), 9), 30)};
    store::mergeWindow(cache, d0, d0.addDays(30), {timedEvent("new", "z", localAt(d0.addDays(6), 9), 30)});
    QCOMPARE(cache.events.size(), 2);
    QCOMPARE(cache.events[0].id, QString("new"));
    store::mergeWindow(cache, d0.addDays(30), d0.addDays(60), {});
    QCOMPARE(cache.ranges.size(), 1);
    QVERIFY(store::covers(cache, d0.addDays(10), d0.addDays(59)));
    QVERIFY(!store::covers(cache, d0.addDays(10), d0.addDays(61)));
  }

  void calendarChoicesSurviveRefresh() {
    CalendarInfo a;
    a.id = "a";
    a.enabled = false;
    CalendarInfo fresh = a;
    fresh.enabled = true;
    fresh.name = "renamed";
    const auto merged = store::mergeCalendars({a}, {fresh});
    QCOMPARE(merged.first().enabled, false);
    QCOMPARE(merged.first().name, QString("renamed"));
  }

  // ---- Engine

  void createShowsPendingThenSends() {
    seedAccount();
    auto created = engine().create(draftJson("Dentist", 9));
    QVERIFY2(created, created ? "" : qPrintable(created.error().message));

    QJsonArray events = eventsOnDay();
    QCOMPARE(events.size(), 1);
    QCOMPARE(events[0].toObject().value("pending").toString(), QString("create"));
    QCOMPARE(events[0].toObject().value("effectiveReminders").toArray(), QJsonArray({10}));

    auto pushed = engine().push();
    QVERIFY(pushed);
    QCOMPARE(pushed->value("sent").toInt(), 1);
    events = eventsOnDay();
    QCOMPARE(events.size(), 1);
    QVERIFY(!events[0].toObject().contains("pending"));
    QCOMPARE(events[0].toObject().value("title").toString(), QString("Dentist"));
  }

  void readOnlyCalendarRejected() {
    seedAccount();
    QJsonObject input = draftJson("Nope", 9);
    input["calendar"] = "holidays";
    QCOMPARE(engine().create(input).error().code, QString("read_only"));
  }

  void editingUnsentCreateRewritesIt() {
    seedAccount();
    auto created = engine().create(draftJson("Draft", 9));
    QVERIFY(created);
    const QString id = eventsOnDay()[0].toObject().value("id").toString();
    QJsonObject edit = draftJson("Final", 10);
    edit["id"] = id;
    QVERIFY(engine().update(edit));
    QCOMPARE(store::loadQueue()->size(), 1);
    QCOMPARE(eventsOnDay()[0].toObject().value("title").toString(), QString("Final"));

    QJsonObject del{{"account", "google-test"}, {"calendar", "work@example.com"}, {"id", id}};
    QCOMPARE(engine().remove(del)->value("cancelled").toBool(), true);
    QVERIFY(store::loadQueue()->isEmpty());
    QVERIFY(eventsOnDay().isEmpty());
    QVERIFY(shared_.log.isEmpty());  // nothing ever reached the service
  }

  void updateSendsOnlyChangedFieldsWithEtag() {
    seedAccount();
    shared_.events["work@example.com"] = {timedEvent("ev1", "Review", localAt(day(), 14), 60)};
    QVERIFY(engine().sync(day().addDays(-1), day().addDays(2)));

    QJsonObject edit = draftJson("Review (moved)", 14);
    edit["id"] = "ev1";
    QVERIFY(engine().update(edit));
    QJsonObject edit2 = draftJson("Review (moved)", 15);
    edit2["id"] = "ev1";
    QVERIFY(engine().update(edit2));
    QCOMPARE(store::loadQueue()->size(), 1);  // coalesced

    QVERIFY(engine().push());
    QVERIFY(shared_.log.contains("update ev1 title,times \"0\""));
    const QJsonObject shown = eventsOnDay()[0].toObject();
    QCOMPARE(shown.value("title").toString(), QString("Review (moved)"));
    QCOMPARE(parseInstant(shown.value("start").toString()), localAt(day(), 15).toUTC());
  }

  void unchangedUpdateIsNoop() {
    seedAccount();
    shared_.events["work@example.com"] = {timedEvent("ev1", "Same", localAt(day(), 14), 60)};
    QVERIFY(engine().sync(day().addDays(-1), day().addDays(2)));
    QJsonObject edit = draftJson("Same", 14);
    edit["id"] = "ev1";
    QCOMPARE(engine().update(edit)->value("unchanged").toBool(), true);
    QVERIFY(store::loadQueue()->isEmpty());
  }

  void transientFailureKeepsOrder() {
    seedAccount();
    QVERIFY(engine().create(draftJson("First", 9)));
    QVERIFY(engine().create(draftJson("Second", 11)));
    shared_.failNext["create"] = Error::make("network", "offline", true);
    auto pushed = engine().push();
    QVERIFY(pushed);
    QCOMPARE(pushed->value("sent").toInt(), 0);
    QCOMPARE(shared_.log.size(), 1);  // second create held back
    QCOMPARE(store::loadQueue()->first().attempts, 1);
    QCOMPARE(store::loadQueue()->first().state, QString("pending"));
    QCOMPARE(engine().push()->value("sent").toInt(), 2);
  }

  void conflictFailsAndCanBeDiscarded() {
    seedAccount();
    shared_.events["work@example.com"] = {timedEvent("ev1", "Mine", localAt(day(), 14), 60)};
    QVERIFY(engine().sync(day().addDays(-1), day().addDays(2)));
    QJsonObject edit = draftJson("Stale edit", 14);
    edit["id"] = "ev1";
    QVERIFY(engine().update(edit));
    shared_.failNext["update"] = Error::make("changed_remotely", "412");
    QCOMPARE(engine().push()->value("failed").toInt(), 1);

    QJsonObject shown = eventsOnDay()[0].toObject();
    QVERIFY(shown.value("failed").toBool());
    QVERIFY(engine().discard(shown.value("operation").toString()));
    QCOMPARE(eventsOnDay()[0].toObject().value("title").toString(), QString("Mine"));
  }

  void seriesDeleteHidesAllOccurrences() {
    seedAccount();
    Event a = timedEvent("s_1", "Weekly", localAt(day(), 9), 30);
    Event b = timedEvent("s_2", "Weekly", localAt(day().addDays(7), 9), 30);
    a.recurringEventId = b.recurringEventId = "s";
    shared_.events["work@example.com"] = {a, b};
    QVERIFY(engine().sync(day().addDays(-1), day().addDays(10)));
    QJsonObject del{{"account", "google-test"}, {"calendar", "work@example.com"}, {"id", "s_1"}, {"scope", "series"}};
    QVERIFY(engine().remove(del));
    QVERIFY(engine().events(day().addDays(-1), day().addDays(10))->value("events").toArray().isEmpty());
    QVERIFY(engine().push());
    QVERIFY(shared_.log.contains("delete s"));
  }

  void seriesEditKeepsTimes() {
    seedAccount();
    Event a = timedEvent("s_1", "Weekly", localAt(day(), 9), 30);
    a.recurringEventId = "s";
    shared_.events["work@example.com"] = {a};
    QVERIFY(engine().sync(day().addDays(-1), day().addDays(2)));
    QJsonObject edit = draftJson("Weekly sync", 16);
    edit["id"] = "s_1";
    edit["scope"] = "series";
    QVERIFY(engine().update(edit));
    const store::Operation op = store::loadQueue()->first();
    QCOMPARE(op.eventId, QString("s"));
    QCOMPARE(op.fields, QSet<Field>({Field::Title}));
    QCOMPARE(parseInstant(eventsOnDay()[0].toObject().value("start").toString()), localAt(day(), 9).toUTC());
  }

  void hiddenCalendarsAreSkipped() {
    seedAccount();
    shared_.events["holidays"] = {timedEvent("h1", "Holiday", localAt(day(), 0), 60)};
    QVERIFY(engine().sync(day().addDays(-1), day().addDays(2)));
    QVERIFY(!shared_.log.contains("list holidays"));  // not selected in Google
    QVERIFY(eventsOnDay().isEmpty());
  }

  // ---- Reminders

  void remindersFallDue() {
    const QDateTime start = QDateTime::currentDateTimeUtc().addSecs(10 * 60);
    QJsonObject e = timedEvent("r1", "Call", start, 30).toJson();
    e.insert("uid", "a:b:r1");
    e.insert("effectiveReminders", QJsonArray{10, 60});
    const auto due = dueReminders({e}, QDateTime::currentDateTimeUtc().addSecs(5), 10);
    QCOMPARE(due.size(), 1);
    QCOMPARE(due[0].minutesBefore, 10);
    QVERIFY(dueReminders({e}, QDateTime::currentDateTimeUtc().addSecs(-60), 10).isEmpty());
    e.insert("pending", "delete");
    QVERIFY(dueReminders({e}, QDateTime::currentDateTimeUtc().addSecs(5), 10).isEmpty());
  }

  void notificationBodyIsEscaped() {
    DueReminder r;
    r.location = "<a href='x'>Room</a>";
    QCOMPARE(notifier::bodyFor(r, "10:00"), QString("10:00\n&lt;a href='x'&gt;Room&lt;/a&gt;"));
  }
};

QTEST_GUILESS_MAIN(BackendTest)
#include "tst_backend.moc"
