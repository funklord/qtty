// src/backend/ansi/shared_pixels.h -- pixels handed to a terminal on this
// machine through shared memory, kitty's t=s (project.md 8.825). Internal.
#pragma once
#include <QByteArray>
#include <cstddef>

namespace Qtty {

// A new POSIX shared memory object holding `size` bytes, only this user's to
// read. Its name, as a terminal is told it, or empty where there could be
// none -- no /dev/shm, or no room in it, or kMostShared there already.
constexpr int kMostShared = 16;
QByteArray share_bytes(const void *data, size_t size);

// Takes the object away if it is still there. The terminal removes one it has
// read, so finding none is the ordinary case.
void unshare_bytes(const QByteArray &name);

// Every one of this process's that is left, from a fatal signal: the program
// is going, and its terminal very likely with it, which is the one case in
// which nobody reads them. Async-signal-safe.
void unshare_from_signal();

} // namespace Qtty
