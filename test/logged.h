// test/logged.h -- checks that read what qtty logs (project.md 8.817).
//
// A build with NO_LOG=1 compiles every log entry out, so a check that reads
// one has nothing to read there. It says SKIP rather than failing, which the
// count-check counts as a check the environment could not carry. A check
// that also asserts behaviour keeps that half: `!kLogged ||` around only the
// part that reads the log.
#pragma once
#include <cstdio>

#ifdef QTTY_NO_LOG
constexpr bool kLogged = false;
#else
constexpr bool kLogged = true;
#endif

// CHECK is each suite's own macro; this expands where it is used.
#define CHECK_LOGGED(c, m) \
	do { \
		if (kLogged) { CHECK(c, m); } \
		else printf("SKIP: built with NO_LOG, nothing is logged: %s\n", m); \
	} while (0)
