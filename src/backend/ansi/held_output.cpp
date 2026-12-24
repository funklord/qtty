// src/backend/ansi/held_output.cpp -- see held_output.h.
//
// A SEALED FILE IN MEMORY AND NOT A PIPE. A full pipe stops whoever writes to
// it, which may be the thread that was to read it, and a pipe whose reader has
// gone kills a child that outlives the program, as a browser it opened does.
// This one takes writes until it is full, refuses the rest, and stays that
// size whoever still has it open.
//
// One store for both streams, so that their lines keep their order.
//
// Its cost: a child that opens /dev/stderr anew, as `echo x > /dev/stderr` in a
// shell does, truncates the file it reaches and is refused by the seal. Without
// the seals such a child would empty what is held, and a program that never
// stops printing would take all the memory there is.
#include "held_output.h"
#include <QLoggingCategory>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Qtty {

Q_LOGGING_CATEGORY(lc_output, "qtty.output", QtInfoMsg)

namespace {

constexpr off_t kStoreBytes = 1 << 20;
constexpr off_t kPage = 4096;
constexpr int kPatienceMs = 5000;    // the program may be ending
const char kFull[] = "\nqtty: the program printed more than the 1 MB kept while"
                     " its screen was up; the rest is lost\n";

int g_store = -1;
int g_terminal[2] = {-1, -1};        // what standard output and error were
pid_t g_holder = 0;

bool same_file(int a, int b) {
	struct stat one, other;
	return fstat(a, &one) == 0 && fstat(b, &other) == 0
	       && one.st_dev == other.st_dev && one.st_ino == other.st_ino;
}

bool same_terminal(int a, int b) {
	struct stat one, other;
	return isatty(a) && isatty(b) && fstat(a, &one) == 0
	       && fstat(b, &other) == 0 && one.st_rdev == other.st_rdev;
}

// Only what a signal handler may call.
off_t give_back() {
	int to = -1;
	for (int i = 0; i < 2; ++i) {
		if (g_terminal[i] < 0) continue;
		// Unless the program has put something of its own there since.
		if (same_file(STDOUT_FILENO + i, g_store))
			::dup2(g_terminal[i], STDOUT_FILENO + i);
		to = g_terminal[i];
	}
	const off_t size = lseek(g_store, 0, SEEK_CUR);
	char part[kPage];
	for (off_t at = 0; to >= 0 && at < size; ) {
		const ssize_t n = pread(g_store, part, sizeof part, at);
		if (n <= 0) break;
		// Past `size` the store is the zeros it was made of.
		if (!write_whole(to, part, size_t(n < size - at ? n : size - at),
		                 kPatienceMs)) break;
		at += n;
	}
	// A write that does not fit is refused a page at a time, so a full store
	// may end a little short.
	if (to >= 0 && size > kStoreBytes - kPage)
		write_whole(to, kFull, sizeof kFull - 1, kPatienceMs);
	for (int &fd : g_terminal) {
		if (fd >= 0) ::close(fd);
		fd = -1;
	}
	::close(g_store);
	g_store = -1;
	return size;
}

} // namespace

bool write_whole(int fd, const char *bytes, size_t size, int patience_ms) {
	while (size > 0) {
		const ssize_t n = ::write(fd, bytes, size);
		if (n > 0) {
			bytes += n;
			size -= size_t(n);
			continue;
		}
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && errno != EAGAIN) return false;
		struct pollfd room = {fd, POLLOUT, 0};
		const int ready = ::poll(&room, 1, patience_ms);
		if (ready == 0 || (ready < 0 && errno != EINTR)) return false;
	}
	return true;
}

bool output_held() { return g_store >= 0; }

void hold_output(int terminal) {
	if (g_store >= 0) return;
#if defined(MFD_ALLOW_SEALING) && defined(F_SEAL_GROW)
	bool theirs[2];
	for (int i = 0; i < 2; ++i)
		theirs[i] = same_terminal(STDOUT_FILENO + i, terminal);
	if (!theirs[0] && !theirs[1]) return;
	const int store = memfd_create("qtty-output", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (store < 0 || ftruncate(store, kStoreBytes) != 0
	    || fcntl(store, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) != 0) {
		qCWarning(lc_output, "what the program prints cannot be held (%s) and"
		          " will land on its screen", strerror(errno));
		if (store >= 0) ::close(store);
		return;
	}
	fflush(stdout);
	fflush(stderr);
	g_store = store;
	g_holder = ::getpid();
	for (int i = 0; i < 2; ++i) {
		if (!theirs[i]) continue;
		g_terminal[i] = fcntl(STDOUT_FILENO + i, F_DUPFD_CLOEXEC, 10);
		if (g_terminal[i] >= 0) ::dup2(store, STDOUT_FILENO + i);
	}
	qCDebug(lc_output, "standard %s held until the terminal is given back",
	        theirs[0] && theirs[1] ? "output and error are"
	        : theirs[0] ? "output is" : "error is");
#else
	Q_UNUSED(terminal);
#endif
}

void release_output() {
	if (g_store < 0 || g_holder != ::getpid()) return;
	fflush(stdout);
	fflush(stderr);
	const off_t size = give_back();
	if (size > 0)
		qCDebug(lc_output, "%lld byte(s) printed while the screen was up are on"
		        " the terminal now", static_cast<long long>(size));
}

void release_output_from_signal() {
	if (g_store >= 0 && g_holder == ::getpid()) give_back();
}

} // namespace Qtty
