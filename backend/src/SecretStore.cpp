#include "SecretStore.h"

#include "Paths.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusVariant>
#include <QEventLoop>
#include <QRegularExpression>
#include <QTimer>

namespace {

// The Secret struct of the Secret Service API: (oayays).
struct DBusSecret {
  QDBusObjectPath session;
  QByteArray parameters;
  QByteArray value;
  QString contentType;
};

using StringMap = QMap<QString, QString>;
using SecretMap = QMap<QDBusObjectPath, DBusSecret>;

}  // namespace

Q_DECLARE_METATYPE(DBusSecret)
Q_DECLARE_METATYPE(StringMap)
Q_DECLARE_METATYPE(SecretMap)

namespace {

QDBusArgument& operator<<(QDBusArgument& argument, const DBusSecret& secret) {
  argument.beginStructure();
  argument << secret.session << secret.parameters << secret.value << secret.contentType;
  argument.endStructure();
  return argument;
}

const QDBusArgument& operator>>(const QDBusArgument& argument, DBusSecret& secret) {
  argument.beginStructure();
  argument >> secret.session >> secret.parameters >> secret.value >> secret.contentType;
  argument.endStructure();
  return argument;
}

}  // namespace

namespace oc {
namespace {

constexpr auto kService = "org.freedesktop.secrets";
constexpr auto kServicePath = "/org/freedesktop/secrets";
constexpr auto kServiceIface = "org.freedesktop.Secret.Service";
constexpr auto kCollectionIface = "org.freedesktop.Secret.Collection";
constexpr auto kItemIface = "org.freedesktop.Secret.Item";
constexpr auto kPromptIface = "org.freedesktop.Secret.Prompt";
constexpr auto kApplication = "io.github.nydevel.calendars";
constexpr int kCallTimeoutMs = 25000;
constexpr int kPromptTimeoutMs = 120000;
constexpr qsizetype kMaxSecretBytes = 64 * 1024;

bool validAccountId(const QString& id) {
  static const QRegularExpression pattern("^[A-Za-z0-9_-]{1,64}$");
  return pattern.match(id).hasMatch();
}

void registerTypes() {
  static bool done = false;
  if (done) return;
  qDBusRegisterMetaType<DBusSecret>();
  qDBusRegisterMetaType<StringMap>();
  qDBusRegisterMetaType<SecretMap>();
  done = true;
}

StringMap attributesFor(const QString& accountId) {
  return {{"application", kApplication}, {"account", accountId}};
}

Error unavailable(const QString& detail) {
  return Error::make("secret_store", "Secret Service: " + detail);
}

QDBusMessage call(const QString& path, const char* iface, const char* method, const QList<QVariant>& args = {}) {
  QDBusMessage message = QDBusMessage::createMethodCall(kService, path, iface, method);
  message.setArguments(args);
  return QDBusConnection::sessionBus().call(message, QDBus::Block, kCallTimeoutMs);
}

bool failed(const QDBusMessage& reply) { return reply.type() != QDBusMessage::ReplyMessage; }

// Waits for org.freedesktop.Secret.Prompt.Completed after calling Prompt().
// The keyring shows its own unlock or confirmation dialog meanwhile.
Status runPrompt(const QDBusObjectPath& prompt) {
  if (prompt.path().isEmpty() || prompt.path() == "/") return Status::success();

  QEventLoop loop;
  bool completed = false;
  QTimer timer;
  timer.setSingleShot(true);
  QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);

  // QtDBus delivers signals to named slots only. Rather than a moc-generated
  // class, the Completed signal is routed to deleteLater() of a heap object
  // (a slot may take fewer arguments than the signal), and its destruction
  // ends the wait. Whether the user dismissed the prompt shows up in the
  // next call, which then fails on the still-locked item.
  QDBusConnection bus = QDBusConnection::sessionBus();
  auto* receiver = new QObject();
  QObject::connect(receiver, &QObject::destroyed, &loop, [&] {
    completed = true;
    loop.quit();
  });
  if (!bus.connect(kService, prompt.path(), kPromptIface, "Completed", receiver, SLOT(deleteLater()))) {
    delete receiver;
    return unavailable("cannot watch the unlock prompt");
  }

  const QDBusMessage started = call(prompt.path(), kPromptIface, "Prompt", {QString()});
  if (failed(started)) {
    bus.disconnect(kService, prompt.path(), kPromptIface, "Completed", receiver, SLOT(deleteLater()));
    QObject::disconnect(receiver, nullptr, &loop, nullptr);
    delete receiver;
    return unavailable("cannot show the unlock prompt");
  }

  timer.start(kPromptTimeoutMs);
  loop.exec();
  if (!completed) {
    bus.disconnect(kService, prompt.path(), kPromptIface, "Completed", receiver, SLOT(deleteLater()));
    QObject::disconnect(receiver, nullptr, &loop, nullptr);
    delete receiver;
    return unavailable("the unlock prompt timed out");
  }
  return Status::success();
}

Result<QDBusObjectPath> openSession() {
  const QDBusMessage reply = call(kServicePath, kServiceIface, "OpenSession",
                                  {QString("plain"), QVariant::fromValue(QDBusVariant(QString()))});
  if (failed(reply) || reply.arguments().size() < 2) return unavailable("cannot open a session");
  return qvariant_cast<QDBusObjectPath>(reply.arguments().at(1));
}

void closeSession(const QDBusObjectPath& session) {
  call(session.path(), "org.freedesktop.Secret.Session", "Close");
}

Result<QList<QDBusObjectPath>> objectPaths(const QVariant& value) {
  QList<QDBusObjectPath> paths;
  const QDBusArgument argument = qvariant_cast<QDBusArgument>(value);
  argument >> paths;
  return paths;
}

struct Found {
  QList<QDBusObjectPath> unlocked;
  QList<QDBusObjectPath> locked;
};

Result<Found> search(const QString& accountId) {
  const QDBusMessage reply = call(kServicePath, kServiceIface, "SearchItems",
                                  {QVariant::fromValue(attributesFor(accountId))});
  if (failed(reply) || reply.arguments().size() < 2) return unavailable("search failed");
  Found found;
  found.unlocked = objectPaths(reply.arguments().at(0)).value();
  found.locked = objectPaths(reply.arguments().at(1)).value();
  return found;
}

Status unlock(const QList<QDBusObjectPath>& objects) {
  if (objects.isEmpty()) return Status::success();
  const QDBusMessage reply = call(kServicePath, kServiceIface, "Unlock", {QVariant::fromValue(objects)});
  if (failed(reply) || reply.arguments().size() < 2) return unavailable("unlock failed");
  return runPrompt(qvariant_cast<QDBusObjectPath>(reply.arguments().at(1)));
}

}  // namespace

bool SecretServiceStore::available() {
  QDBusConnectionInterface* iface = QDBusConnection::sessionBus().interface();
  if (!iface) return false;
  if (iface->isServiceRegistered(kService)) return true;
  const QDBusReply<QStringList> activatable = iface->activatableServiceNames();
  return activatable.isValid() && activatable.value().contains(kService);
}

Result<QByteArray> SecretServiceStore::load(const QString& accountId) {
  if (!validAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  registerTypes();
  auto found = search(accountId);
  if (!found) return found.error();
  QList<QDBusObjectPath> items = found->unlocked;
  if (items.isEmpty() && !found->locked.isEmpty()) {
    if (Status s = unlock(found->locked); !s) return s.error();
    items = found->locked;
  }
  if (items.isEmpty()) return QByteArray();

  auto session = openSession();
  if (!session) return session.error();
  const QDBusMessage reply = call(kServicePath, kServiceIface, "GetSecrets",
                                  {QVariant::fromValue(QList<QDBusObjectPath>{items.first()}), QVariant::fromValue(*session)});
  closeSession(*session);
  if (failed(reply) || reply.arguments().isEmpty()) return unavailable("cannot read the secret");

  SecretMap secrets;
  qvariant_cast<QDBusArgument>(reply.arguments().at(0)) >> secrets;
  if (secrets.isEmpty()) return QByteArray();
  const QByteArray value = secrets.first().value;
  if (value.size() > kMaxSecretBytes) return unavailable("the stored secret is too large");
  return value;
}

Status SecretServiceStore::save(const QString& accountId, const QString& label, const QByteArray& secret) {
  if (!validAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  registerTypes();

  const QDBusMessage alias = call(kServicePath, kServiceIface, "ReadAlias", {QString("default")});
  if (failed(alias) || alias.arguments().isEmpty()) return unavailable("cannot find the default collection");
  QString collection = qvariant_cast<QDBusObjectPath>(alias.arguments().at(0)).path();
  if (collection.isEmpty() || collection == "/") collection = "/org/freedesktop/secrets/aliases/default";

  if (Status s = unlock({QDBusObjectPath(collection)}); !s) return s;

  auto session = openSession();
  if (!session) return session.error();

  QVariantMap properties;
  properties.insert("org.freedesktop.Secret.Item.Label", label);
  properties.insert("org.freedesktop.Secret.Item.Attributes", QVariant::fromValue(attributesFor(accountId)));

  DBusSecret value{*session, QByteArray(), secret, "application/json"};
  const QDBusMessage reply = call(collection, kCollectionIface, "CreateItem",
                                  {properties, QVariant::fromValue(value), true});
  closeSession(*session);
  if (failed(reply) || reply.arguments().size() < 2)
    return unavailable("cannot store the secret: " + reply.errorMessage());
  return runPrompt(qvariant_cast<QDBusObjectPath>(reply.arguments().at(1)));
}

Status SecretServiceStore::remove(const QString& accountId) {
  if (!validAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  registerTypes();
  auto found = search(accountId);
  if (!found) return found.error();
  for (const QDBusObjectPath& item : found->unlocked + found->locked) {
    const QDBusMessage reply = call(item.path(), kItemIface, "Delete");
    if (failed(reply)) return unavailable("cannot delete the secret");
    if (!reply.arguments().isEmpty())
      if (Status s = runPrompt(qvariant_cast<QDBusObjectPath>(reply.arguments().at(0))); !s) return s;
  }
  return Status::success();
}

namespace {
QString secretFile(const QString& accountId) {
  return paths::stateDir() + "/secrets/" + accountId + ".secret";
}
}  // namespace

Result<QByteArray> FileSecretStore::load(const QString& accountId) {
  if (!validAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  return paths::readFile(secretFile(accountId), kMaxSecretBytes);
}

Status FileSecretStore::save(const QString& accountId, const QString&, const QByteArray& secret) {
  if (!validAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  if (Status s = paths::ensurePrivateDir(paths::stateDir()); !s) return s;
  return paths::writePrivateFile(secretFile(accountId), secret);
}

Status FileSecretStore::remove(const QString& accountId) {
  if (!validAccountId(accountId)) return Error::make("invalid", "Invalid account identifier");
  return paths::removeFile(secretFile(accountId));
}

std::unique_ptr<SecretStore> openSecretStore() {
  const QString forced = qEnvironmentVariable("OMARCHY_CALENDARS_SECRET_STORE");
  if (forced == QLatin1String("file")) return std::make_unique<FileSecretStore>();
  if (forced == QLatin1String("secret-service") || SecretServiceStore::available())
    return std::make_unique<SecretServiceStore>();
  return std::make_unique<FileSecretStore>();
}

}  // namespace oc
