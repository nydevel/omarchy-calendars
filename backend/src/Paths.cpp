#include "Paths.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QThread>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace oc::paths {
namespace {

constexpr auto kAppDir = "omarchy-calendars";

QString xdg(const char* variable, const QString& fallback) {
  const QString value = qEnvironmentVariable(variable);
  // The spec says relative values are invalid and must be ignored.
  const QString base = (!value.isEmpty() && QDir::isAbsolutePath(value)) ? value : QDir::homePath() + fallback;
  return QDir::cleanPath(base + "/" + kAppDir);
}

}  // namespace

QString configDir() { return xdg("XDG_CONFIG_HOME", "/.config"); }
QString dataDir() { return xdg("XDG_DATA_HOME", "/.local/share"); }
QString stateDir() { return xdg("XDG_STATE_HOME", "/.local/state"); }

Status ensurePrivateDir(const QString& path) {
  const QFileInfo info(path);
  if (info.isSymLink())
    return Error::make("storage", "Refusing a symbolic link: " + path);
  if (!info.exists()) {
    if (!QDir().mkpath(path))
      return Error::make("storage", "Cannot create directory: " + path);
  } else if (!info.isDir()) {
    return Error::make("storage", "Not a directory: " + path);
  }
  if (::chmod(QFile::encodeName(path).constData(), 0700) != 0)
    return Error::make("storage", "Cannot restrict directory permissions: " + path);
  return Status::success();
}

Status writePrivateFile(const QString& path, const QByteArray& bytes) {
  const QFileInfo info(path);
  if (info.isSymLink())
    return Error::make("storage", "Refusing a symbolic link: " + path);
  if (Status dir = ensurePrivateDir(info.absolutePath()); !dir)
    return dir;

  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly))
    return Error::make("storage", "Cannot write " + path + ": " + file.errorString());
  // Restrict before any content lands in the temporary file.
  file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  if (file.write(bytes) != bytes.size() || !file.commit())
    return Error::make("storage", "Cannot write " + path + ": " + file.errorString());
  return Status::success();
}

Result<QByteArray> readFile(const QString& path, qsizetype maxBytes, bool missingOk) {
  const QFileInfo info(path);
  if (!info.exists()) {
    if (missingOk) return QByteArray();
    return Error::make("storage", "Missing file: " + path);
  }
  if (info.isSymLink())
    return Error::make("storage", "Refusing a symbolic link: " + path);
  if (info.size() > maxBytes)
    return Error::make("storage", "File exceeds its size limit: " + path);
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    return Error::make("storage", "Cannot read " + path + ": " + file.errorString());
  QByteArray bytes = file.read(maxBytes + 1);
  if (bytes.size() > maxBytes)
    return Error::make("storage", "File exceeds its size limit: " + path);
  return bytes;
}

Status removeFile(const QString& path) {
  if (!QFileInfo::exists(path) && !QFileInfo(path).isSymLink()) return Status::success();
  if (!QFile::remove(path))
    return Error::make("storage", "Cannot remove " + path);
  return Status::success();
}

Lock::~Lock() {
  if (fd_ >= 0) {
    ::flock(fd_, LOCK_UN);
    ::close(fd_);
  }
}

Status Lock::acquire(int timeoutMs) {
  if (Status dir = ensurePrivateDir(stateDir()); !dir) return dir;
  const QByteArray path = QFile::encodeName(stateDir() + "/lock");
  fd_ = ::open(path.constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd_ < 0)
    return Error::make("storage", "Cannot open the lock file");

  QElapsedTimer timer;
  timer.start();
  while (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
    if (errno != EWOULDBLOCK && errno != EINTR)
      return Error::make("storage", "Cannot take the lock");
    if (timer.elapsed() >= timeoutMs)
      return Error::make("busy", "Another calendar operation is running", true);
    QThread::msleep(50);
  }
  return Status::success();
}

}  // namespace oc::paths
