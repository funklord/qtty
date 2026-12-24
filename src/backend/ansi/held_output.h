// src/backend/ansi/held_output.h -- what the program prints while its screen
// is up.
//
// INTERNAL. A printf, a library's line on standard error and a child's output
// went into the frame, and nothing repainted over them, since the cells had
// not changed. While a backend has the terminal, standard output and standard
// error are a store in memory wherever they were that terminal, and what is in
// it is printed when the terminal is given back. Redirected ones are left
// alone.
#pragma once
#include <cstddef>

namespace Qtty {

// `terminal` is the descriptor the frames go out on, which must be one of the
// library's own. Does nothing when held already.
void hold_output(int terminal);
// Standard output and error are the terminal's again, and what was held is on
// it. Does nothing in a child that forked.
void release_output();
// The same from a signal handler.
void release_output_from_signal();
bool output_held();

// All of `size` bytes, or false once the terminal has gone. One that is behind
// is waited for, as a blocking write does: O_NONBLOCK belongs to every program
// that has the terminal open, so any of them may have set it. For at most
// `patience_ms` without a byte taken, or for ever where that is negative. Only
// what a signal handler may call.
bool write_whole(int fd, const char *bytes, size_t size, int patience_ms);

} // namespace Qtty
