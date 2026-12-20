// src/backend/ansi/held_terminal.h -- the terminal a program was started on.
//
// INTERNAL. A program may take its own standard output away while it runs: one
// with a window for its messages puts a pipe there and reads it, as qsynth
// does. The screen went down that pipe and the terminal stayed black. So
// setup() keeps a descriptor of its own, where output is a terminal then, and
// the backend draws on that one.
#pragma once

namespace Qtty {

void hold_terminal();
// Forgotten again: the suite, which puts its own pipes on standard output and
// reads what the backend writes to them.
void let_terminal_go();
// Where a backend made now would draw: standard output while that is a
// terminal, else the one held, and whether it is one at all.
int terminal_out();
bool terminal_out_is_tty();

} // namespace Qtty
