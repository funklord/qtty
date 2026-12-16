// src/backend/ansi/shared_pixels.cpp -- see shared_pixels.h.
#include "shared_pixels.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Qtty {
namespace {
Q_LOGGING_CATEGORY(lc_shared, "qtty.graphics.shared", QtInfoMsg)

// The objects there are, as a signal handler can read them: plain storage,
// a slot's flag raised after its path is whole and dropped before it goes.
struct Live {
	volatile std::sig_atomic_t used;
	char path[64];
};
Live s_live[kMostShared];
pid_t s_live_pid = 0;               // a forked child's handler leaves them be
}

// Opened by path rather than by shm_open(): on Linux that is what shm_open()
// does, and it is in librt before glibc 2.34 and absent from Android's libc,
// which would be a link error in a program that shows no picture.
static QByteArray shared_path(const QByteArray &name) {
	return "/dev/shm" + name;
}

QByteArray share_bytes(const void *data, size_t size) {
	static quint32 serial = 0;
	QByteArray name;
	int fd = -1;
	int slot = 0;
	while (slot < kMostShared && s_live[slot].used) ++slot;
	if (slot == kMostShared) return name;
	// A name may be there already, left by a killed program that had this
	// process's number; a few are stepped over.
	for (int i = 0; i < 8 && fd < 0; ++i) {
		name = "/qtty-" + QByteArray::number(QCoreApplication::applicationPid())
		     + "-" + QByteArray::number(++serial);
		fd = ::open(shared_path(name).constData(),
		            O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW,
		            S_IRUSR | S_IWUSR);
		if (fd < 0 && errno != EEXIST) break;
	}
	// Written rather than mapped: a full /dev/shm is then an error here and
	// not a SIGBUS at the first page there is no room for.
	const char *from = static_cast<const char *>(data);
	size_t left = size;
	while (fd >= 0 && left > 0) {
		const ssize_t n = ::write(fd, from, left);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) break;
		from += n;
		left -= size_t(n);
	}
	if (fd >= 0 && left == 0) {
		::close(fd);
		const QByteArray path = shared_path(name);
		qstrncpy(s_live[slot].path, path.constData(), sizeof s_live[slot].path);
		s_live_pid = ::getpid();
		s_live[slot].used = 1;
		return name;
	}
	qCInfo(lc_shared, "%lld bytes of pixels could not be shared as %s: %s",
	       static_cast<long long>(size), name.constData(), std::strerror(errno));
	if (fd >= 0) {
		::close(fd);
		unshare_bytes(name);
	}
	return QByteArray();
}

void unshare_bytes(const QByteArray &name) {
	if (name.isEmpty()) return;
	const QByteArray path = shared_path(name);
	for (Live &l : s_live)
		if (l.used && path == l.path) l.used = 0;
	::unlink(path.constData());
}

void unshare_from_signal() {
	if (::getpid() != s_live_pid) return;
	for (Live &l : s_live)
		if (l.used) ::unlink(l.path);
}

} // namespace Qtty
