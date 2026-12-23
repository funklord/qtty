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

} // namespace Qtty
