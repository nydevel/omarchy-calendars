// Long-lived credentials (OAuth refresh tokens now, CalDAV app passwords
// later) live outside the plugin's files.
//
// The primary store speaks the freedesktop Secret Service D-Bus protocol
// (org.freedesktop.secrets) directly through QtDBus. That is a standard,
// not a desktop environment: gnome-keyring-daemon, KeePassXC, KWallet and
// oo7 all implement it. When no implementation is running, an owner-only
// file in the state directory is used instead, and `status` reports which.
#pragma once

#include "Common.h"

#include <QByteArray>
#include <QString>
#include <memory>

namespace oc {

class SecretStore {
 public:
  virtual ~SecretStore() = default;
  virtual QString kind() const = 0;  // "secret-service" or "file"
  virtual Result<QByteArray> load(const QString& accountId) = 0;  // empty when absent
  virtual Status save(const QString& accountId, const QString& label, const QByteArray& secret) = 0;
  virtual Status remove(const QString& accountId) = 0;
};

// Owner-only JSON files under $XDG_STATE_HOME/omarchy-calendars/secrets/.
class FileSecretStore : public SecretStore {
 public:
  QString kind() const override { return "file"; }
  Result<QByteArray> load(const QString& accountId) override;
  Status save(const QString& accountId, const QString& label, const QByteArray& secret) override;
  Status remove(const QString& accountId) override;
};

class SecretServiceStore : public SecretStore {
 public:
  QString kind() const override { return "secret-service"; }
  static bool available();
  Result<QByteArray> load(const QString& accountId) override;
  Status save(const QString& accountId, const QString& label, const QByteArray& secret) override;
  Status remove(const QString& accountId) override;
};

// Secret Service when it is reachable, otherwise the file store. The choice
// can be forced with OMARCHY_CALENDARS_SECRET_STORE=file|secret-service.
std::unique_ptr<SecretStore> openSecretStore();

}  // namespace oc
