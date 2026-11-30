// Where the backend keeps its files, and the private-file primitives every
// writer goes through: owner-only directories, atomic 0600 writes, bounded
// reads, and one process-wide lock.
//
//   $XDG_CONFIG_HOME/omarchy-calendars/  accounts and preferences
//   $XDG_DATA_HOME/omarchy-calendars/    cached events
//   $XDG_STATE_HOME/omarchy-calendars/   outgoing queue, reminder marks, lock
#pragma once

#include "Common.h"

#include <QByteArray>
#include <QString>

namespace oc::paths {

QString configDir();
QString dataDir();
QString stateDir();

// Creates the directory (and parents) with mode 0700. Refuses symlinks so a
// planted link cannot redirect private files elsewhere.
Status ensurePrivateDir(const QString& path);

// Atomically replaces `path` with `bytes`, mode 0600.
Status writePrivateFile(const QString& path, const QByteArray& bytes);

// Reads at most `maxBytes`; a missing file is an empty result, not an error,
// when `missingOk` is set.
Result<QByteArray> readFile(const QString& path, qsizetype maxBytes, bool missingOk = true);

Status removeFile(const QString& path);

// Exclusive advisory lock on the state directory, held for the lifetime of
// the object. Serializes sync, push and edits between concurrent processes
// (the shell can start one widget per monitor).
class Lock {
 public:
  Lock() = default;
  ~Lock();
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;

  // Waits up to `timeoutMs` for the lock.
  Status acquire(int timeoutMs);

 private:
  int fd_ = -1;
};

}  // namespace oc::paths
