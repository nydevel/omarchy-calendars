#include "Notifier.h"

#include "Paths.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

namespace oc::notifier {

QString escapeBody(const QString& text) {
  QString out = text.toHtmlEscaped();
  return out;
}

QString bodyFor(const DueReminder& reminder, const QString& timeText) {
  QStringList lines{timeText};
  if (!reminder.location.isEmpty()) lines.append(reminder.location);
  return escapeBody(lines.join("\n"));
}

Status send(const QString& summary, const QString& body) {
  QDBusMessage message = QDBusMessage::createMethodCall("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                                        "org.freedesktop.Notifications", "Notify");
  QVariantMap hints;
  hints.insert("category", QString("x-omarchy-calendars.reminder"));
  hints.insert("urgency", QVariant::fromValue<uchar>(1));
  hints.insert("desktop-entry", QString("omarchy-calendars"));
  message.setArguments({
      QString("Calendar"),
      QVariant::fromValue<uint>(0),
      QString("x-office-calendar"),
      summary.isEmpty() ? QString("(untitled)") : summary,
      body,
      QStringList(),
      hints,
      QVariant::fromValue<int>(-1),
  });
  const QDBusMessage reply = QDBusConnection::sessionBus().call(message, QDBus::Block, 10000);
  if (reply.type() != QDBusMessage::ReplyMessage)
    return Error::make("notify", "The notification service is unavailable", true);
  return Status::success();
}

Result<QMap<QString, QString>> loadMarks() {
  auto bytes = paths::readFile(paths::stateDir() + "/reminders.json", 1024 * 1024);
  if (!bytes) return bytes.error();
  QMap<QString, QString> marks;
  const QJsonObject json = QJsonDocument::fromJson(*bytes).object().value("shown").toObject();
  const QDateTime cutoff = QDateTime::currentDateTimeUtc().addDays(-3);
  for (auto it = json.begin(); it != json.end(); ++it) {
    const QString when = it.value().toString();
    if (parseInstant(when) >= cutoff && it.key().size() < 2200) marks.insert(it.key(), when);
  }
  return marks;
}

Status saveMarks(const QMap<QString, QString>& marks) {
  QJsonObject shown;
  for (auto it = marks.begin(); it != marks.end(); ++it) shown.insert(it.key(), it.value());
  return paths::writePrivateFile(paths::stateDir() + "/reminders.json",
                                 QJsonDocument(QJsonObject{{"schema", 1}, {"shown", shown}}).toJson(QJsonDocument::Compact));
}

}  // namespace oc::notifier
