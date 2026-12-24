#!/usr/bin/env python3
"""Apply each sabotage in tool/sabotage.toml and confirm it reddens the
check it names.

Why this exists rather than a convention that somebody sabotages by hand:
a check is untested until it has been seen to fail, and the moment where
being careful is a choice is the moment it gets skipped. Every entry in
the spec was performed by hand once; this is what stops them having to be
remembered.

Three ways a run of this can lie, and each is refused rather than
reported:

  - The substitution does not apply. A sabotage that did not land and a
    check that cannot fail are indistinguishable from the output -- both
    give a green suite -- so the anchor's occurrence count is asserted
    before anything is written, and again after.
  - The named check was already failing. Then its failure says nothing
    about the sabotage, so the baseline run must have it passing.
  - The tree is dirty. Restoring a file this wrote would be fine; more
    than one session works these trees, and restoring a file SOMEBODY
    ELSE is editing is not. It refuses instead.

Restoration is the part that has to hold under every exit path: the
original bytes are kept in memory, written back in a finally, registered
with atexit, and re-registered against SIGINT and SIGTERM. The tree is
verified byte-identical afterwards and the run fails if it is not.
"""

import atexit
import hashlib
import os
import re
import signal
import difflib
import subprocess
import sys
import time
import tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPEC = os.path.join(ROOT, "tool", "sabotage.toml")
# Held for the length of a run, so that anything else asking this tree a
# question can find out that the answer would be about broken source.
LOCK = os.path.join(ROOT, "build", "sabotage.lock")

# Bounds. The spec is a finite list and each entry costs one build and one
# suite run, so the run terminates when the list is exhausted; these are
# the ceilings for a single step going wrong rather than for the whole.
BUILD_TIMEOUT = int(os.environ.get("BUILD_TIMEOUT") or 600)
TEST_TIMEOUT = int(os.environ.get("TEST_TIMEOUT") or 600)


def say(s):
	sys.stdout.write(s + "\n")
	sys.stdout.flush()


class Restorer:
	"""Holds original bytes and puts them back, once, under any exit."""

	def __init__(self):
		self.saved = {}
		self.done = False

	def keep(self, path, data):
		self.saved.setdefault(path, data)

	def restore(self):
		if self.done:
			return
		self.done = True
		for path, data in self.saved.items():
			try:
				with open(path, "wb") as f:
					f.write(data)
				# And make the file newer than anything built from the
				# broken version of it. The write above already does that
				# in the ordinary case; this is for the interrupted one,
				# where a compile that was in flight may have finished in
				# between. An object newer than its source is a rebuild
				# that will not happen.
				os.utime(path, None)
			except OSError as exc:
				say("sabotage: COULD NOT RESTORE %s: %s" % (path, exc))

	def verify(self):
		bad = []
		for path, data in self.saved.items():
			with open(path, "rb") as f:
				if f.read() != data:
					bad.append(path)
		return bad


# The build or suite this is waiting on, so that a signal can stop it before
# the sources go back. None between steps.
g_child = None


def kill_group(child, sig):
	"""Signal a child and everything it started, falling back to the one.

	The group id is the child's own pid, every child here being started in
	a new session. A group that has already gone leaves nothing to signal,
	which is not an error.
	"""
	try:
		os.killpg(os.getpgid(child.pid), sig)
	except (ProcessLookupError, PermissionError):
		try:
			child.send_signal(sig)
		except ProcessLookupError:
			pass


def stop_child():
	"""Kill whatever is running, and wait for it to actually be gone.

	The wait is the point. Restoring the sources while a compiler is still
	reading them is the race this exists to close, and a kill that is not
	waited for is a kill that has not happened yet.

	THE GROUP, not the process. Killing `make` leaves the compiler it
	started running: cc1 is make's child, not this one's, so it is
	reparented rather than stopped, finishes a second or two later, and
	writes an object compiled from the sabotaged source AFTER the restore
	has put the real source back -- the object newer than the file it came
	from, so the next `make` rebuilds nothing and the next suite run
	reports failures in code nobody has touched. Measured 2026-09-16, and
	the earlier mitigation did not reach it: the restore touches each file
	it puts back, and a compile still in flight simply lands after the
	touch. build/src/input_router.o came out 2.3 seconds newer than its
	source, and two checks failed against a clean tree.

	So every child is started in its own session (`start_new_session`) and
	the signal goes to the whole group.
	"""
	global g_child
	child, g_child = g_child, None
	if child is None or child.poll() is not None:
		return
	kill_group(child, signal.SIGTERM)
	try:
		child.wait(timeout=20)
	except subprocess.TimeoutExpired:
		kill_group(child, signal.SIGKILL)
		try:
			child.wait(timeout=10)
		except subprocess.TimeoutExpired:
			say("sabotage: a build would not die; the tree is restored but")
			say("          the build directory may hold objects from broken")
			say("          source. Run `make` again before believing it.")


def run(cmd, timeout, cwd=ROOT):
	env = dict(os.environ)
	env["QTEST_DISABLE_STACK_DUMP"] = "1"
	try:
		# stderr is captured SEPARATELY, not merged. Qt writes warnings
		# there while the suite writes results to stdout, and merging the
		# two lets a warning land inside a result line:
		#
		#     PASS: a This plugin does not support propagateSizeHints()
		#
		# That is a real line from a real run. A corrupted PASS reads as a
		# check that did not pass, and a corrupted FAIL reads as a check
		# that did not fail -- which this harness reports as "the code was
		# broken and nothing noticed", the one alarm it exists to raise.
		# Parsing a stream nobody else writes to removes the whole class.
		#
		# Popen rather than run(), so that a signal can reach the CHILD.
		# Stopping this harness with SIGTERM used to leave whatever build
		# was in flight running: it finished a few seconds later, wrote an
		# object compiled from the sabotaged source, and did it AFTER the
		# restore had put the real source back. The tree then looked clean,
		# `make` saw an object newer than its source and rebuilt nothing,
		# and the next suite run reported a failure in code nobody had
		# touched. Measured 2026-09-15: a stopped run left
		# build/src/cell_paint.o two seconds newer than the file it was
		# built from, and "a transparent pen draws no rule" failed against
		# a clean tree.
		#
		# The handle is held LOCALLY as well, because the signal handler
		# clears the global one. Reading the global in the `finally` was
		# how stopping a run ended in a traceback rather than in the exit
		# this file designed: SIGTERM inside communicate() runs the
		# handler, stop_child() sets g_child to None, sys.exit(130) then
		# unwinds through a `finally` that asked None for its return code
		# -- and the AttributeError REPLACED the SystemExit, so a clean
		# stop printed like a crash. The sources were restored throughout,
		# atexit not caring how the process ends, but nothing in the
		# output said so, and a stop that looks like a crash is one nobody
		# will trust the tree after.
		global g_child
		child = subprocess.Popen(cmd, cwd=cwd, env=env,
		                         stdout=subprocess.PIPE,
		                         stderr=subprocess.PIPE,
		                         text=True, errors="replace",
		                         start_new_session=True)
		g_child = child
		try:
			out, err = child.communicate(timeout=timeout)
		finally:
			rc = child.returncode
			g_child = None
		return subprocess.CompletedProcess(cmd, rc, out, err)
	except subprocess.TimeoutExpired:
		stop_child()
		return None


# The suites --suite named, or all of them.
g_suites = []


def build_and_test():
	"""Build, then run the suite. Returns (ok, output) or (None, why).

	The build's status is read before the suite is judged: a suite run
	against a binary that did not rebuild reports on the previous code,
	which is this file's whole subject wearing a different hat.
	"""
	b = run(["make"], BUILD_TIMEOUT)
	if b is None:
		return None, "the build timed out"
	if b.returncode != 0:
		return None, "the build failed:\n" + (b.stdout + b.stderr)[-2000:]
	t = run(["make", "test"]
	        + (["TEST_SUITES=" + " ".join(g_suites)] if g_suites else []),
	        TEST_TIMEOUT)
	if t is None:
		return None, "the suite timed out"
	return t.returncode == 0, t.stdout


def suite_finished(output):
	"""Did the suite print its own last line, rather than being stopped?

	The summary is the only thing that says a run ended by choice. A
	truncated run and a completed one are otherwise identical in shape --
	both are a list of PASS lines -- so nothing else in the output can tell
	a killed suite from one that simply never ran a check.
	"""
	return any(ln.startswith(("OK (", "FAILED ("))
	           for ln in output.splitlines())


def failing_checks(output):
	return [ln[len("FAIL: "):].strip()
	        for ln in output.splitlines() if ln.startswith("FAIL: ")]


# The CHECK a FAIL line belongs to, which is not the line itself. A check
# that fails appends its diagnosis -- "a progress bar is as thick as the
# widget on its cross axis -- horizontal bar: line 1 differs from the first
# at 0" -- and two different failures of ONE check are two different lines.
# Counting the lines therefore over-counts the checks, and the figure this
# tool has reported as "distinct check(s)" was a count of distinct failure
# MESSAGES: measured over the whole spec, 1217 messages were 1124 checks.
#
# Resolved against the baseline's own passing set, longest prefix first,
# because that set is what the complement has to be subtracted from and a
# shorter green message can be a prefix of a longer one.
def check_of(fail_line, green):
	if fail_line in green:
		return fail_line
	best = None
	for c in green:
		if fail_line.startswith(c) and (best is None or len(c) > len(best)):
			best = c
	if best:
		return best
	head = fail_line.split(" -- ")[0]
	for c in green:
		if head.startswith(c) or c.startswith(head):
			return c
	return None


def passing_checks(output):
	return [ln[len("PASS: "):].strip()
	        for ln in output.splitlines() if ln.startswith("PASS: ")]


def suites_of(output):
	"""Which suites passed each check, by the headers the program prints."""
	where, suite = {}, None
	for ln in output.splitlines():
		if ln.startswith("== ") and ln.endswith(" =="):
			suite = ln[3:-3]
		elif ln.startswith("PASS: ") and suite:
			names = where.setdefault(ln[len("PASS: "):].strip(), [])
			if suite not in names:
				names.append(suite)
	return where


# What the docstring says, reachable from the program -- and the arguments,
# which were documented only beside the code that parses them. This tool
# already had the defect its own tree records for the four binaries: every
# flag explained in a comment nobody running it could see, and an unknown
# one answered by doing the ordinary work. Here the ordinary work edits the
# sources and takes HOURS, so `sabotage.py --help` was the worst version of
# that trap available.
#
# AND THE FIGURE IS DERIVED, NOT WRITTEN DOWN, because this text spent a
# fortnight saying "an hour" while a comment three hundred lines below it
# carried the measurement -- "of 618 entries ... the first needs the
# six-hour run", 2026-10-13. The help is the copy somebody reads to decide
# whether to start the job, and it was the copy that was wrong, by six-fold
# and growing: the spec is half as long again now. So the per-entry cost is
# stated with the date it was measured, the entry count is read from the
# spec at the moment this prints, and the total is multiplied here rather
# than remembered. project.md 8.684.
PER_ENTRY_SECONDS = 35          # 618 entries in about six hours, 2026-10-13


def spec_entries():
	"""How many entries the spec holds, or None if it cannot be read.

	`--help` must work in a tree whose spec is missing or malformed --
	a tool that cannot say what its arguments are because of a data file
	is a tool nobody can ask what went wrong.
	"""
	try:
		with open(SPEC, "rb") as f:
			return len(tomllib.load(f).get("sabotage", []))
	except Exception:
		return None


def usage():
	n = spec_entries()
	if n is None:
		scale = ("the spec could not be read, so the size of a full run\n"
		         "          cannot be stated here; it is about %d seconds an\n"
		         "          entry." % PER_ENTRY_SECONDS)
	else:
		hours = n * PER_ENTRY_SECONDS / 3600.0
		scale = ("the spec holds %d entries at about %d seconds each,\n"
		         "          so a full run is about %.1f hours."
		         % (n, PER_ENTRY_SECONDS, hours))
	# The resume example is drawn from the spec too, for the same reason
	# the duration is: a worked pair with literal numbers is a fact with a
	# shelf life, and this one had gone stale at 212/233 while the spec
	# held 805. With no spec to read it is stated as a shape instead.
	resume = ("`sabotage %d/%d` means `--from %d`" % (n // 3, n, n // 3)
	          if n else "`sabotage N/TOTAL` means `--from N`")
	return USAGE % {"scale": scale, "resume": resume}


USAGE = """\
sabotage.py -- break the code on purpose and confirm the suite says so.

usage: sabotage.py [--validate] [--only TEXT [--suite NAME]] [--from N] [--to N]
                   [--dirty-ok] [--diff] [--names FILE] [--help]

Runs every entry in tool/sabotage.toml: applies it, builds, runs the
suite, and requires the check the entry names to go red. Restores the
tree under every exit path, including a signal.

HOW LONG: %(scale)s

NOTHING ELSE MAY BUILD IN THIS TREE WHILE THIS RUNS, and that is
stricter than it sounds: a run breaks a file in src/, test/ or include/
on purpose, so any build anywhere -- a different BUILD_DIR, another
session's `make check`, a second verification arm -- compiles the
sabotage and reports a failure that belongs to neither run. A separate
build directory does not help, because what is shared is the tree.
The --dirty-ok refusal below is about the tree's STATE when this
starts; a compiler already reading the tree leaves that state untouched
and so is invisible to it. project.md 8.683.

  --validate     check that every anchor still matches its source, and
                 nothing else. Milliseconds rather than hours, so this
                 is what `make check` runs.
  --only TEXT    run the entries whose name contains TEXT. Refuses when
                 it matches none, rather than reporting a green run over
                 an empty list. Given more than once it takes the entries
                 of each, on one baseline.
  --suite NAME   with --only: run this suite of the test program and not
                 all of them, which is most of an entry's time. An entry
                 whose check is in another is refused, its check not
                 being among those that pass. May be given again.
  --suite auto   run all of them once, unbroken, and for each entry only
                 the suite its check is in. Goes without --only too: it
                 proves every entry in a fraction of the time, and says
                 nothing of what else an entry reddens.
  --from N       start at the Nth entry of the spec, numbered as the
                 per-entry line prints it. For resuming a run that was
                 interrupted: %(resume)s.
  --to N         stop after the Nth entry, so a sweep can be run in
                 affordable pieces rather than in one sitting:
                 `--from 1 --to 120`, then `--from 121 --to 240`, each
                 appending to the same journal. Refuses an --only, which
                 is a sparse selection with no range to bound.
  --names FILE   read a suite run's output and refuse any entry whose
                 check matches more than ONE passing check. Milliseconds,
                 like --validate, and it catches the one class of refusal
                 that --validate's presence test cannot see. An absent
                 file or one with no PASS line is a failure, not a skip.
  --help, -h     print this and do nothing. Listed because tools-check
                 compares the flags this accepts against the flags it
                 documents, in both directions, and an undocumented one
                 is a mode nobody can find.

  --diff         print the lines of the suite's output that the sabotage
                 CHANGED, beside whether the named check went red. For an
                 entry that is already red this says nothing new; its use
                 is an entry that stays GREEN, where it answers the only
                 question worth asking -- did the broken code change any
                 observable at all. No changed line means the suite cannot
                 see the code, and a changed `info:` line names where a
                 check could aim. Best with --only.

  --dirty-ok     run although src/, test/ or include/ has uncommitted
                 changes. The refusal exists because more than one
                 session works these trees.

WHAT IT LEAVES BEHIND, in build/, because a reader asking afterwards
which checks nothing reddens cannot get that from a log:

  sabotage-green[-partial].txt     every check the suite passes, written
                                   the moment the baseline passes
  sabotage-reddened[-partial].txt  every check the entries moved, written
                                   when the run reaches its end
  sabotage-journal.txt             entry, name and reddened check, one
                                   line each, flushed as every entry
                                   finishes -- so a run that is KILLED
                                   still says what it proved, and a
                                   resumed run appends rather than
                                   truncating

A partial run -- an --only, or a --from -- carries the -partial suffix on
the two sets, because the useful half of that pair is the complement and
only a whole sweep has one. The journal has no complement, so a --from
chunk writes into the same file as the rest of the sweep, while an --only
gets a journal of its own: a forty-second probe must not be able to erase
eight hours of record. project.md 8.767, 8.768.
"""


def canonical(line):
	"""A line with every number and address replaced, so two runs of the
	same code produce the same form for a line whose figures move."""
	# A temp path first, and by name rather than by its digits: these carry
	# six random LETTERS, so two runs produce two different canonical forms
	# and neither looks volatile to the control below. Measured: it was the
	# last false positive standing after the control had removed the rest.
	line = re.sub(r"/tmp/[^\s;,]+", "/tmp/#", line)
	line = re.sub(r"0x[0-9a-fA-F]+", "0x#", line)
	return re.sub(r"\d+(?:\.\d+)?", "#", line)


def volatile_forms(first, second):
	"""The canonical forms that move between two runs of the SAME code.

	Without this the diff below is unreadable, and that was measured
	rather than feared: the first version of it reported 24 changed lines
	for one entry and every one was noise -- a temp directory with a
	random suffix, a widget's address, a frame budget off by a
	millisecond, a present time off by 12. A tool whose output is 100 per
	cent false positives is one nobody reads twice.

	It cannot be fixed by filtering what noise is known to look like,
	because that is a guess about the suite's whole output and goes stale
	the moment a check prints something new. So the noise is MEASURED: the
	baseline is run twice, and any line whose figures differ with nothing
	changed is excluded from every entry's diff. That is `evidence.md`'s
	control -- the thing that would move anyway, moved on purpose, before
	anything is concluded from it moving.
	"""
	def forms_of(text):
		d = {}
		for l in text.splitlines():
			if l.startswith("info:"):
				d.setdefault(canonical(l), set()).add(l)
		return d

	a, b = forms_of(first), forms_of(second)
	# NOT IDENTICALLY PRESENT IN BOTH, which is wider than "its figures
	# moved" and had to be, measured: canonical() replaces digits, so a
	# temp directory named qt_temp-mdAELi and one named qt_temp-aiEdfa are
	# two DIFFERENT forms, each seen once, and neither looked volatile. Four
	# of eight surviving lines were that shape. A form missing from either
	# run is not evidence about the entry under test, whatever the reason.
	return {f for f in set(a) | set(b)
	        if f not in a or f not in b or a[f] != b[f]}


def changed_lines(before, after, noise):
	"""The suite's `info:` lines a sabotage moved, noise excluded.

	Asked only of an entry that stayed GREEN, where the interesting answer
	is usually the empty one: broken code that changes no line of the
	suite's output is code the suite cannot see, and no assertion written
	against the existing fixtures can be made to catch it. That is a
	different finding from a check aimed at the wrong value, and until
	this existed the two were told apart by hand, one investigation at a
	time.

	Only `info:` lines. PASS and FAIL are judged above and reported there;
	build output is not the suite's. What is wanted is the figures a check
	could be aimed at.
	"""
	def keep(text):
		return [l for l in text.splitlines()
		        if l.startswith("info:") and canonical(l) not in noise]
	diff = difflib.unified_diff(keep(before), keep(after), lineterm="", n=0)
	return [l for l in diff if l[:1] in "+-" and l[:3] not in ("+++", "---")]


def known_arguments(argv):
	"""Refuse a flag this does not understand, rather than ignoring it.

	Ignoring one means `--halp` runs the whole spec, and so did `--help`
	until this was written. A tool that edits the tree owes its caller a
	refusal it can read instead of an hour of work it did not ask for.
	"""
	takes_value = {"--only", "--suite", "--from", "--to", "--names"}
	flags = takes_value | {"--validate", "--dirty-ok", "--diff", "--help",
	                       "-h"}
	i = 0
	while i < len(argv):
		a = argv[i]
		if a not in flags:
			return a
		i += 2 if a in takes_value else 1
	return None


def lock_holder():
	"""The pid of a sabotage run in flight, or None.

	A run edits the sources under everything else in this tree, so a
	reading taken while one is going describes the sabotage rather than
	the code. `--validate` met this exactly: run during a sabotage of
	compositor.cpp it reported the entry anchored there as unappliable and
	"the check it names is undefended" -- alarming, and false.

	A stale lock is not a lock. The pid is checked rather than trusted,
	because a run that was killed hard leaves the file behind and a lock
	nobody can clear is worse than none.
	"""
	try:
		with open(LOCK) as f:
			pid = int(f.read().split()[0])
	except (OSError, ValueError, IndexError):
		return None
	try:
		os.kill(pid, 0)
	except ProcessLookupError:
		return None
	except PermissionError:
		return pid                      # alive and somebody else's
	return pid


def take_lock():
	"""Claim the tree, and give it back however this process ends."""
	os.makedirs(os.path.dirname(LOCK), exist_ok=True)
	with open(LOCK, "w") as f:
		f.write("%d\n" % os.getpid())
	atexit.register(drop_lock)


def drop_lock():
	if lock_holder() == os.getpid():
		try:
			os.remove(LOCK)
		except OSError:
			pass


def head_commit():
	try:
		out = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"],
		                              cwd=ROOT, stderr=subprocess.DEVNULL)
		return out.decode("utf-8", "replace").strip() or "unknown commit"
	except (OSError, subprocess.SubprocessError):
		return "unknown commit"


# Both halves of the pair are written through here, so that the green set can
# be written the moment it is known and the reddened set at the end without
# two spellings of the same thing.
#
# Reported rather than raised: the sweep's verdict is the product and these
# files are a by-product, so a read-only build directory must not turn a clean
# run into a failure.
def write_checks(name, rows, suffix):
	out = os.path.join(ROOT, "build", "sabotage-%s%s.txt" % (name, suffix))
	try:
		os.makedirs(os.path.dirname(out), exist_ok=True)
		with open(out, "w", encoding="utf-8") as f:
			f.write("\n".join(sorted(rows)) + "\n")
		say("sabotage: wrote %d %s check(s) to %s"
		    % (len(rows), name, os.path.relpath(out, ROOT)))
	except OSError as e:
		say("sabotage: could not write %s (%s)" % (out, e))


# WHAT AN INTERRUPTED SWEEP KEEPS. The canonical pair is written when the run
# reaches its last line, which for a full sweep is eight hours in, and 8.752
# measured what losing that costs: the per-entry lines in the log are
# truncated with "... and N more", and reconstructing the set from one
# recovered 746 of 1498 distinct checks while counting truncation markers as
# checks. So the reddened half is journalled as it is earned -- one line per
# check per entry, flushed, so the bytes are the kernel's and not this
# process's -- and the green half, which is complete the moment the baseline
# passes and cannot change afterwards, is written straight away instead of
# being held hostage to the other eight hours.
#
# The journal is deliberately NOT the canonical file: it is per-entry and
# ordered, which the set is not, and a reader wanting the set of a run that
# did not finish takes column three of it.
class Journal:
	# TWO PATHS, BECAUSE A FORTY-SECOND RUN MUST NOT BE ABLE TO ERASE AN
	# EIGHT-HOUR ONE -- which is 8.752's finding, met again one artifact
	# along. An `--only` probe journals to its own `-only` file and truncates
	# it freely; a sweep, whole or resumed with `--from`, journals to
	# `sabotage-journal.txt` and truncates only when it starts at entry 1.
	#
	# The sets are the other way round -- an `--only` and a `--from` are both
	# "partial" there, because the useful half of that pair is the COMPLEMENT
	# and only a whole sweep has one. A journal has no complement: it is a
	# list of what happened, so a `--from` chunk contributes to it honestly
	# and belongs in the same file as the rest of the sweep.
	#
	# WHICH MAKES THE SWEEP DIVISIBLE, and that is the point rather than a
	# side effect. Several `--from` runs journalling into one file produce
	# the union a single whole run would, without holding this tree's
	# sources for the eight hours one takes. Each run writes a header
	# naming its range, the commit and the time, so a journal spanning
	# several says where its boundaries are and which tree each part was
	# measured against.
	def __init__(self, only, start, total, green, suffix):
		self.handle = None
		self.path = os.path.join(ROOT, "build", "sabotage-journal%s.txt"
		                         % ("-only" if only is not None else ""))
		write_checks("green", green, suffix)
		try:
			os.makedirs(os.path.dirname(self.path), exist_ok=True)
			fresh = (only is not None or start <= 1
			         or not os.path.exists(self.path))
			self.handle = open(self.path, "w" if fresh else "a",
			                   encoding="utf-8")
			if fresh:
				self.handle.write("# entry\tentry name\treddened check --"
				                  " written as each entry ran, so\n")
				self.handle.write("# this file is what survives a run that was"
				                  " stopped. A set beside\n")
				self.handle.write("# it is a finished run's answer; this is"
				                  " every run's, as far as each got.\n")
			where = ("--only, %d entr%s" % (total, "y" if total == 1
			                                       else "ies")
			         if only is not None else "entries %d..%d" % (start, total))
			self.handle.write("# run: %s, %s, %s\n"
			                  % (where, head_commit(),
			                     time.strftime("%Y-%m-%d %H:%M:%S")))
			self.handle.flush()
			say("sabotage: %s each entry's reddened checks %s %s"
			    % ("journalling" if fresh else "appending",
			       "to" if fresh else "onto",
			       os.path.relpath(self.path, ROOT)))
		except OSError as e:
			say("sabotage: could not open the journal (%s)" % e)

	def note(self, index, name, checks):
		if not self.handle:
			return
		try:
			for c in sorted(checks):
				self.handle.write("%d\t%s\t%s\n" % (index, name, c))
			self.handle.flush()
		except OSError as e:
			self.handle = None
			say("sabotage: the journal stopped taking writes (%s)" % e)


def main():
	if "--help" in sys.argv or "-h" in sys.argv:
		sys.stdout.write(usage())
		return 0
	unknown = known_arguments(sys.argv[1:])
	if unknown is not None:
		say("sabotage: unknown argument %r. Nothing was run." % unknown)
		say("          sabotage.py --help says what it takes.")
		return 2

	if not os.path.isfile(SPEC):
		say("sabotage: no spec at %s" % SPEC)
		return 2

	# Read-only, so it runs BEFORE the dirty-tree refusal below rather than
	# after it. Validation writes nothing and restores nothing, and a gate
	# that declines while the tree has uncommitted source is a gate that is
	# off during exactly the work that breaks anchors.
	# ONE CHECK, NOT SEVERAL, counted against the suite's own OUTPUT.
	#
	# WHAT IT COSTS TO GET WRONG, measured before a line of this was kept.
	# The 805-entry sweep of 2026-11-04 spent nine and a half hours to
	# report ONE entry refused for naming a check that matches two passing
	# checks -- detectable in milliseconds, and the comment in --validate
	# already argues the case: a refusal is "a string comparison and
	# belongs in a gate". The first attempt counted occurrences in the
	# SUITE SOURCE and found 95 entries, 40 after folding the PASS:/FAIL:
	# printf pairs that spell one check twice by construction. The
	# authoritative run found 1. Source text is simply not the run-time
	# check count: a message also appears in comments, in `info:` lines, in
	# branches that do not execute and in #if-guarded halves, and no
	# amount of folding makes one into the other.
	#
	# So this counts PASS lines, which is what the run itself matches
	# against, and it agrees with the run exactly: 1 of 805. The cost is a
	# file the gate already produces.
	#
	# ABSENCE IS A FAILURE AND NOT A SKIP, and zero PASS lines likewise: a
	# gate that needs the thing it checks for is weakest where it matters,
	# and a loop over an empty list exits like a pass.
	if "--names" in sys.argv:
		i = sys.argv.index("--names")
		if i + 1 >= len(sys.argv):
			say("sabotage: --names needs the path of a suite run's output")
			return 2
		out = sys.argv[i + 1]
		try:
			with open(out, encoding="utf-8", errors="replace") as f:
				passes = [l[6:].rstrip("\n") for l in f
				          if l.startswith("PASS: ")]
		except OSError as exc:
			say("sabotage: cannot read the suite output at %s (%s)."
			    % (out, exc))
			say("          Nothing was compared, which is a failure and not")
			say("          a skip -- run the suite first.")
			return 2
		if not passes:
			say("sabotage: %s carries no PASS line, so every entry would"
			    % out)
			say("          match nothing and this would exit like a pass.")
			return 2
		with open(SPEC, "rb") as f:
			spec = tomllib.load(f).get("sabotage", [])
		bad = 0
		for e in spec:
			want = e.get("check", "")
			if not want:
				continue
			hits = sum(1 for l in passes if want in l)
			if hits > 1:
				say("sabotage: %s" % e["name"])
				say("          names a check that matches %d passing checks:"
				    % hits)
				say("            %s" % want)
				say("          A run cannot tell which one it is about, so it")
				say("          refuses the entry and the behaviour it was")
				say("          written for is undefended. Make them differ.")
				bad += 1
		if bad:
			say("sabotage: %d of %d entries name an ambiguous check"
			    % (bad, len(spec)))
			return 1
		say("sabotage: %d entries, each naming exactly one of the %d passing"
		    % (len(spec), len(passes)))
		say("          checks in %s" % out)
		return 0

	if "--validate" in sys.argv:
		held = lock_holder()
		if held:
			say("sabotage: a run is in flight (pid %d), so the sources are"
			    " not the" % held)
			say("          tree's own right now and every anchor read here"
			    " would be")
			say("          a fact about a sabotage. Nothing was checked.")
			return 2
		with open(SPEC, "rb") as f:
			spec = tomllib.load(f).get("sabotage", [])
	# It
	# exists because an entry whose `find` has drifted out of the source is
	# a sabotage that cannot be applied, and therefore a behaviour this
	# harness no longer defends -- and it says so only when that entry is
	# RUN, which at one build and one suite run apiece is rarely.
	#
	# Two entries were found dead this way, both broken by edits to the very
	# lines they anchor on: the icon substitution and the stroke ink. Both
	# had been silent for a session's worth of commits, because every run in
	# between was an --only for something else. String matching costs
	# milliseconds where running costs minutes, so this can be a gate and
	# the sweep cannot.
		bad = 0
		for e in spec:
			# A key under a name of its own is read by nothing: one
			# written "replace" and "expect" where these say "into" and
			# "check" passed here and could not have been applied.
			odd = sorted({"name", "file", "find", "into", "count", "check"}
			             .symmetric_difference(set(e) - {"expect"}))
			if odd:
				say("sabotage: %s" % e.get("name", "an entry with no name"))
				say("          lacks, or has and should not: %s"
				    % ", ".join(odd))
				bad += 1
				continue
			path = os.path.join(ROOT, e["file"])
			if not os.path.isfile(path):
				say("sabotage: %s names a missing file %s"
				    % (e["name"], e["file"]))
				bad += 1
				continue
			with open(path, encoding="utf-8") as f:
				got = f.read().count(e["find"])
			if got != e.get("count", 1):
				say("sabotage: %s" % e["name"])
				say("          its anchor matches %d time(s) in %s, and the"
				    % (got, e["file"]))
				say("          spec says %d. The entry cannot be applied, so"
				    % e.get("count", 1))
				say("          the check it names is undefended.")
				bad += 1
		# AND THAT THE CHECK IT NAMES STILL EXISTS, which the anchor half
		# cannot see. An entry whose `check` has been reworded or deleted
		# matches no passing check when it runs and is REFUSED -- so the
		# behaviour it defended is undefended, exactly as a drifted anchor
		# leaves it, and validate said nothing at all about it.
		#
		# Measured by the first sweep of the whole spec, 2026-10-13: of 618
		# entries, 8 applied and failed to redden their check, and 5 were
		# refused for naming a check that is not there. The second class is
		# a string comparison and belongs in a gate; the first needs the
		# six-hour run.
		#
		# Adjacent string literals are JOINED first, because a check
		# message is routinely written as several -- 298 lines of one suite
		# file end mid-string -- so a literal search over the raw text
		# finds almost nothing and would condemn nearly every entry. That
		# is the shape of error this guard would make if it were wrong, and
		# it fails loudly rather than quietly.
		src = ""
		test_dir = os.path.join(ROOT, "test")
		for name in sorted(os.listdir(test_dir)):
			if name.endswith(".cpp"):
				with open(os.path.join(test_dir, name), encoding="utf-8",
				          errors="replace") as f:
					src += f.read()
		joined = re.sub(r'"\s*\n\s*"', "", src)
		for e in spec:
			want = e.get("check", "")
			if want and want not in joined:
				# A check message may be BUILT at run time: the grid audit
				# appends the suite's own name, `"... on the grid (%s)"`, so
				# the tail of the spelling is in no source file and a
				# literal search condemns an entry that is perfectly alive.
				# Measured -- entry 242 reddened 25 checks in the sweep and
				# this guard flagged it, which is one false finding out of
				# 618 and exactly the kind that earns a guard an ignore
				# list. Retry on the part before the last parenthesis.
				head = want.rsplit("(", 1)[0].strip()
				if head and head in joined:
					continue
				say("sabotage: %s" % e["name"])
				say("          names a check no suite source carries:")
				say("            %s" % want)
				say("          so it is refused when run, and the behaviour")
				say("          it was written for is undefended.")
				bad += 1
		if bad:
			say("sabotage: %d of %d entries cannot be applied" % (bad, len(spec)))
			return 1
		if not spec:
			say("sabotage: the spec is empty, so validating it proves nothing")
			return 1
		# Both halves named, because a pass that reports less than it
		# checked is quoted afterwards for the half it mentioned.
		say("sabotage: %d entries, every anchor matches its source and every"
		    % len(spec))
		say("          check it names is still spelled that way in test/")
		return 0

	dirty = subprocess.run(["git", "status", "--porcelain", "--", "src", "test",
	                        "include"], cwd=ROOT, stdout=subprocess.PIPE,
	                       text=True).stdout.strip()
	if dirty and "--dirty-ok" not in sys.argv:
		say("sabotage: refusing to run -- src/, test/ or include/ is dirty.")
		say("          This edits source files and puts them back, and in a")
		say("          tree more than one session works in, the file it")
		say("          would restore may be somebody else's work in")
		say("          progress. Commit or stash first, or pass --dirty-ok")
		say("          if every line below is yours.")
		for ln in dirty.splitlines():
			say("          " + ln)
		return 2

	with open(SPEC, "rb") as f:
		spec = tomllib.load(f).get("sabotage", [])
	# Kept before anything slices the list, because whether this run is a
	# WHOLE sweep is decided against the spec's size and nothing downstream
	# can recover it: `--from 1 --to 121` leaves `start` at 1 and `only`
	# unset, which is what the first version of the partial test read, so a
	# 121-entry run would have written its reddened set to the canonical
	# filename and claimed to be the answer for 847. That is 8.752's
	# finding arriving through the flag added to divide the sweep up --
	# third time, so the test is now "does this run cover the spec" rather
	# than a list of the flags that mean it does not.
	spec_size = len(spec)


	# --only <substring> runs the entries whose name matches. It exists so
	# that the harness's OWN positive control is affordable: proving this
	# can report a failure means breaking a check on purpose and watching
	# it say so, and at one build and one suite run per entry a full sweep
	# is too dear to do for that. It also refuses an --only that selects
	# nothing, which would otherwise report success over an empty list --
	# the vacuous pass, in the tool written to find vacuous passes.
	only = None
	for i, a in enumerate(sys.argv):
		if a == "--only" and i + 1 < len(sys.argv):
			only = (only or []) + [sys.argv[i + 1]]
		if a == "--suite" and i + 1 < len(sys.argv):
			g_suites.append(sys.argv[i + 1])
	# What a sweep leaves behind is a claim about every check there is.
	# With `auto` too, which is why the sets of such a run are "partial".
	by_check = g_suites == ["auto"]
	if by_check:
		if "--diff" in sys.argv:
			say("sabotage: --diff compares whole runs, and --suite auto has"
			    " none")
			return 2
		g_suites.clear()
	if g_suites and only is None:
		say("sabotage: --suite goes with --only")
		return 2
	# Resume, because a long run is interrupted more often than it is
	# finished in one sitting: 90 minutes for 233 entries is an outer
	# `timeout` away from stopping at 212, which is what happened the day
	# this was added. Without it the remaining 21 cost either a whole run
	# again or 21 invocations, each paying for its own baseline.
	#
	# The index is the spec's own order, 1-based, as the per-entry line
	# prints it -- so `--from 213` starts where "sabotage 212/233" left off.
	start = 1
	for i, a in enumerate(sys.argv):
		if a == "--from" and i + 1 < len(sys.argv):
			try:
				start = max(1, int(sys.argv[i + 1]))
			except ValueError:
				say("sabotage: --from wants a number")
				return 2
	if start > 1:
		if start > len(spec):
			say("sabotage: --from %d is past the end of a %d-entry spec"
			    % (start, len(spec)))
			return 2
		say("sabotage: --from %d, so %d of %d entries are being skipped"
		    % (start, start - 1, len(spec)))
		spec = spec[start - 1:]

	# AND A CEILING, which is what makes a sweep DIVISIBLE rather than
	# merely resumable. `--from` runs to the end, so splitting a sweep's
	# eight hours into affordable chunks meant interrupting each one -- which
	# the journal now survives, but an interrupted entry's result is
	# ambiguous and the next chunk's starting point is therefore a guess.
	# `--from 121 --to 240` is an exact chunk, repeatable, and the journal
	# header records the range it covered.
	#
	# It refuses an --only, for the reason the numbering comment below
	# gives: a sparse selection has no range to bound.
	stop = None
	for i, a in enumerate(sys.argv):
		if a == "--to" and i + 1 < len(sys.argv):
			try:
				stop = int(sys.argv[i + 1])
			except ValueError:
				say("sabotage: --to wants a number")
				return 2
	if stop is not None:
		if only is not None:
			say("sabotage: --to bounds the spec's own order, which an"
			    " --only selection does not have")
			return 2
		if stop < start:
			say("sabotage: --to %d is before --from %d" % (stop, start))
			return 2
		if stop - start + 1 < len(spec):
			left = len(spec) - (stop - start + 1)
			say("sabotage: --to %d, so %d entr%s after it %s left for"
			    " another run" % (stop, left, "y" if left == 1 else "ies",
			                      "is" if left == 1 else "are"))
			spec = spec[:stop - start + 1]

	# Number the entries as the WHOLE spec numbers them, so that the line a
	# reader copies into the next --from is the one they just saw. Only
	# where the set has not also been filtered: an --only selects a sparse
	# handful, and numbering those against the full spec would invent an
	# order they do not have.
	first, total = (start, start - 1 + len(spec)) if only is None else (1, 0)

	if only is not None:
		# Each by itself: a mistyped one among several would otherwise go by
		# in a run that looks complete.
		for text in only:
			if not any(text in e["name"] for e in spec):
				say("sabotage: --only %r matched no entry" % text)
				return 2
		spec = [e for e in spec if any(text in e["name"] for text in only)]
		say("sabotage: --only %s selected %d of the spec"
		    % (", ".join(repr(text) for text in only), len(spec)))
		total = len(spec)

	if not spec:
		say("sabotage: the spec is empty, so this run proves nothing")
		return 2

	# One run at a time, and everything else told which tree it is looking
	# at. Two runs in one tree would restore each other's sources from
	# their own copies, and the second's baseline would be built from the
	# first's sabotage -- which reads as a suite that has started failing.
	held = lock_holder()
	if held:
		say("sabotage: another run holds this tree (pid %d). Two at once"
		    " would" % held)
		say("          restore each other's sources, so this one is"
		    " declining.")
		return 2
	take_lock()

	restorer = Restorer()
	atexit.register(restorer.restore)
	def on_signal(*_):
		# The child first, then the sources: see stop_child(). The restore
		# must not race a compiler that is still reading what it is putting
		# back.
		#
		# And it SAYS so, rather than leaving atexit to do it quietly. A
		# stopped run edits this tree and the operator's next question is
		# whether it put the file back; silence answers that exactly as
		# loudly as a failure would. atexit still holds the guarantee --
		# restore() runs once however the process ends -- so this line is
		# the report and not the mechanism.
		stop_child()
		restorer.restore()
		if restorer.saved:
			say("sabotage: stopped -- %d file(s) put back, and touched so a"
			    % len(restorer.saved))
			say("          build in flight cannot leave an object newer"
			    " than its source")
		else:
			say("sabotage: stopped before any source was edited")
		sys.exit(130)

	for sig in (signal.SIGINT, signal.SIGTERM):
		signal.signal(sig, on_signal)

	rc = 0
	# Declared out here, not beside its first use: the summary below runs
	# after the `finally`, and a failure on the way to the baseline would
	# otherwise reach it with the name unbound.
	reddened = set()
	try:
		say("sabotage: baseline -- building and running the suite unbroken")
		ok, out = build_and_test()
		if ok is not True:
			say("sabotage: the baseline is not green, so nothing below would")
			say("          mean anything. %s" % (out if ok is None else
			                                     "the suite failed"))
			if ok is not None:
				for c in failing_checks(out):
					say("          FAIL: " + c)
			return 2
		green = set(passing_checks(out))
		base_out = out
		say("sabotage: baseline green, %d checks passing" % len(green))
		# The suffix the SETS carry, computed here rather than at the end
		# now that one of them is written before any entry runs.
		where = suites_of(out)
		whole = (only is None and not by_check and start == 1
		         and (stop is None or stop >= spec_size))
		suffix = "" if whole else "-partial"
		journal = Journal(only, start, total, green, suffix)

		# THE CONTROL FOR --diff, and it is not optional: see
		# volatile_forms(). The second run rebuilds nothing, the sources
		# being untouched, so it costs one suite run and buys the
		# difference between a readable diff and 24 false positives.
		noise = set()
		if "--diff" in sys.argv:
			ok2, out2 = build_and_test()
			if ok2 is not True:
				say("sabotage: the second baseline run is not green, so"
				    " --diff has no control.")
				return 2
			noise = volatile_forms(base_out, out2)
			say("sabotage: --diff control -- %d output line(s) move between"
			    " two runs of" % len(noise))
			say("          the same code, and are excluded from every diff"
			    " below")

		# Every check any entry reddens, kept so the run can say what the
		# SET defends rather than only that each entry did its own job. An
		# entry names one check and usually takes others down with it, and
		# the count of those is printed per entry and then lost -- so the
		# question a reader actually has, how much of the suite this spec
		# is able to move, had no answer anywhere.

		for i, item in enumerate(spec, first):
			name = item["name"]
			path = os.path.join(ROOT, item["file"])
			find, into = item["find"], item["into"]
			want = item.get("count", 1)
			check = item["check"]

			say("")
			say("sabotage %d/%d: %s" % (i, total, name))

			# The named check has to be passing before, or its failure
			# afterwards is not attributable to anything.
			hit = [c for c in green if check in c]
			if len(hit) != 1:
				say("  REFUSED: the named check matches %d passing checks,"
				    " not 1" % len(hit))
				say("           check: %s" % check)
				rc = 1
				continue

			with open(path, "rb") as f:
				original = f.read()
			restorer.keep(path, original)
			text = original.decode("utf-8")

			got = text.count(find)
			if got != want:
				say("  REFUSED: the anchor appears %d time(s), the spec says"
				    " %d." % (got, want))
				say("           An anchor that has stopped being unique"
				    " applies to the")
				say("           wrong place; one that matches nothing applies"
				    " to none.")
				rc = 1
				continue

			with open(path, "w", encoding="utf-8") as f:
				f.write(text.replace(find, into, want))

			# Confirm it landed. Reading it back is the whole point: the
			# write could have gone to a path that is not what is built.
			with open(path, "r", encoding="utf-8") as f:
				after = f.read()
			if after.count(into) < want or after == text:
				say("  REFUSED: the substitution did not land in the file")
				with open(path, "wb") as f:
					f.write(original)
				rc = 1
				continue

			if by_check:
				g_suites[:] = where.get(hit[0], [])
			ok, out = build_and_test()
			with open(path, "wb") as f:
				f.write(original)

			if ok is None:
				# A sabotage that will not compile is a legitimate outcome
				# only if the spec said so; it is not evidence about a
				# check, because no check ran.
				say("  INCONCLUSIVE: %s" % out.splitlines()[0])
				say("                No check ran, so this says nothing about"
				    " the one named.")
				rc = 1
				continue

			# A sabotage whose honest outcome is a DEAD SUITE rather than a
			# red line, declared per entry. A lifetime guard is the case:
			# remove it and the next event lands on freed memory, so the
			# suite does not report a failure -- it stops. Measured on the
			# first of these: dropping the hover guard took the run out at
			# 250 checks with no summary line, which the default branch
			# below calls INCONCLUSIVE and is right to, because for every
			# other entry that is what a hang looks like.
			#
			# Kept narrow deliberately. It accepts only a run that produced
			# output and no summary; a run that timed out never reaches here
			# (ok is None above), so "expect = crash" cannot quietly pass an
			# entry that hung. And a suite that RUNS TO THE END under this
			# expectation is a failure: the guard was removed and nothing
			# happened, which means the check does not defend what it says.
			if item.get("expect") == "crash":
				if not suite_finished(out):
					say("  ok -- the suite could not finish, which is what"
					    " this entry expects")
					say("     (%d check(s) ran before it stopped)"
					    % len(passing_checks(out)))
				else:
					say("  FAILED: the guard was removed and the suite ran"
					    " to the end.")
					say("          check: %s" % check)
					say("          An entry declaring `expect = \"crash\"`"
					    " says the code cannot")
					say("          survive without it. It survived, so one"
					    " of the two is wrong.")
					rc = 1
				continue

			red = [c for c in failing_checks(out) if check in c]
			if red:
				say("  ok -- reddened: %s" % red[0])
				mine = set()
				for fl in failing_checks(out):
					hit = check_of(fl, green)
					mine.add(hit if hit else fl)
				reddened |= mine
				journal.note(i, name, mine)
				others = [c for c in failing_checks(out) if check not in c]
				if others:
					# NAMED rather than counted. The question a new check
					# asks of this harness is whether IT failed too, and a
					# count cannot answer it -- confirming that 8.404's
					# Escape crossing was one of five took a sabotage applied
					# by hand, because this line said "and 4 other check(s)"
					# and stopped there. Capped at six, because a broad
					# sabotage reddens dozens and a flood is its own way of
					# not answering.
					say("     and %d other check(s) with it:" % len(others))
					for other in others[:6]:
						say("       %s" % other)
					if len(others) > 6:
						say("       ... and %d more" % (len(others) - 6))
			elif check not in " ".join(passing_checks(out)):
				# Neither red nor green: the run never got there. A hang or a
				# crash produces no line of either kind, and reporting that
				# as "nothing noticed" is a different and much more alarming
				# claim than the truth. Measured on the day this was added:
				# a sabotage that stopped a drag from ever ending hung the
				# suite at 212 checks, and this branch said the code was
				# broken and nothing noticed.
				#
				# Two conditions, split because they send a reader to
				# different places. A suite that printed no summary line was
				# CUT OFF -- killed, hung or crashed -- and what to look at
				# is the run. One that finished and still never mentioned the
				# check did not RUN it, and what to look at is the suite: a
				# section returning early, or a check behind a condition that
				# was false. The one message covering both used to say "a
				# hang or a crash" for the second case too.
				#
				# What produced the split: a `make count-check` run in the
				# same tree WHILE this harness was running, which rebuilt and
				# relinked the test binary underneath the suite. The verdict
				# said the check was never reached, which was true, and
				# nothing said the run had been truncated rather than the
				# check skipped -- so the next two builds were spent on a
				# guess about timeouts. The arithmetic is what settled it:
				# count-check reported 1205 passes where the tree has 1209
				# checks and the sabotage reddens 4, so count-check had run
				# the SABOTAGED suite. Anything that builds in this tree
				# while this runs will do the same.
				cut_off = not suite_finished(out)
				say("  INCONCLUSIVE: the suite %s the named check."
				    % ("was cut off before" if cut_off else "finished without"))
				say("          check: %s" % check)
				say("          It reported %d pass(es) and %d failure(s)."
				    % (len(passing_checks(out)), len(failing_checks(out))))
				if cut_off:
					say("          No summary line, so it was killed, hung"
					    " or crashed --")
					say("          not a silent pass. Check the run before"
					    " the check.")
				else:
					say("          It ran to the end, so the check did not"
					    " run at all:")
					say("          a section returning early, or a condition"
					    " that was false.")
					say("          Fix the check so it FAILS rather than"
					    " stops, then re-run.")
				rc = 1
			else:
				say("  FAILED: the named check PASSED against broken code.")
				say("          check: %s" % check)
				say("          The code was broken and nothing noticed, which"
				    " is the")
				say("          one thing this target exists to find.")
				for c in failing_checks(out)[:5]:
					say("          (it did report: %s)" % c)
				if "--diff" not in sys.argv:
					# THE HINT THAT WAS MISSING, and it was missing in the
					# one place a reader needs it. This verdict has at
					# least four causes and only one of them is a weak
					# check: the entry may name a check that does not own
					# the property, the property may have two independent
					# guards so no single break reaches it, or the break
					# may not be a break at all -- which is what
					# QRegion::contains(QRect) turned out to be, meaning
					# "overlaps" rather than "contains". --diff answers the
					# question that separates them, and nothing said so
					# here. project.md 8.772 and 8.776.
					say("          Re-run this entry with --diff: it says"
					    " whether the break")
					say("          changed ANY line the suite prints. An"
					    " entry that is not a")
					say("          break reports exactly like a check that"
					    " is weak.")
				if "--diff" in sys.argv:
					# The next question, asked here because this is the
					# only branch where it has an answer: did the broken
					# code change ANY observable the suite prints? An empty
					# answer and a long one send a reader to different
					# places -- the first says no assertion over the
					# existing fixtures can catch this and the fixture is
					# what must change, the second names the numbers a
					# check could be aimed at.
					moved = changed_lines(base_out, out, noise)
					if not moved:
						say("          --diff: NO line of the suite's"
						    " output changed.")
						say("          The suite cannot see this code at"
						    " all. A re-aimed")
						say("          assertion will not help; the FIXTURE"
						    " has to reach it.")
					else:
						say("          --diff: %d line(s) changed:"
						    % len(moved))
						for l in moved[:12]:
							say("            %s" % l)
						if len(moved) > 12:
							say("            ... and %d more"
							    % (len(moved) - 12))
				rc = 1
	finally:
		restorer.restore()

	bad = restorer.verify()
	if bad:
		say("")
		say("sabotage: THE TREE WAS NOT RESTORED. Check these by hand:")
		for p in bad:
			say("          " + p)
		return 2

	# Rebuild, so that whatever is on disk matches the source again. A
	# session that ran this and then judged a test result from the last
	# sabotage's binary is the staleness trap this file is about.
	#
	# `make tests-build` rather than `make`, and the difference is the whole
	# of the trap rather than a detail. This tree's default target does not
	# build tests -- build-and-commit.md requires that, so a plain build
	# stays fast -- so `make` relinked the library and left
	# build-test/qtty-tests linked against the LAST SABOTAGE's library.
	# Measured 2026-09-16, straight after a run that printed "restored 1
	# file(s); rebuilding to the real source": the binary reported 1395
	# passes and two failures, both of them the checks that entry had just
	# broken, in a tree whose source was whole. The mitigation had been
	# written for a build system where one target covers everything, and
	# this is not one.
	say("")
	say("sabotage: restored %d file(s); rebuilding the library and the suite"
	    % len(restorer.saved))
	b = run(["make", "tests-build"], BUILD_TIMEOUT)
	if b is None or b.returncode != 0:
		say("sabotage: the rebuild after restoring FAILED -- do not trust any"
		    " binary in the tree")
		return 2

	# The set's reach, which is a different fact from every entry passing:
	# 233 entries that all redden the same twenty checks would report the
	# same line as 233 that redden four hundred. Entries declaring
	# `expect = "crash"` contribute nothing here, a stopped suite printing
	# no FAIL line to count.
	#
	# A check, not a message: every FAIL line goes through check_of() above
	# before it is accumulated, without which this line reported distinct
	# failure TEXTS and over-counted -- 1217 of them for 1124 checks.
	if reddened:
		say("sabotage: between them the entries redden %d distinct check(s)"
		    " of the %d the suite runs" % (len(reddened), len(green)))
		# AND WRITTEN OUT, because the per-entry list above is truncated
		# with "... and N more" and the set is therefore NOT recoverable
		# from a log. Asking afterwards which checks no entry reddens is a
		# question this run can answer for nothing and a finished log
		# cannot answer at all: measured, an attempt to reconstruct the set
		# from the 617-entry log recovered 907 of 1216 and silently counted
		# the truncation markers as checks.
		#
		# Both halves, since the complement is the useful one and deriving
		# it needs a clean run's own list to subtract from -- which is why
		# the green set goes beside it rather than being re-measured later
		# against a tree that has moved.
		# AND A PARTIAL RUN WRITES ITS OWN NAMES, because the useful half
		# of this pair is the COMPLEMENT -- which checks nothing reddens --
		# and that is only meaningful when every entry has run. An --only
		# or a --from leaves almost everything green for the trivial
		# reason that almost nothing was tried, so writing that over the
		# canonical files replaces an 8.1-hour answer with a 40-second
		# one, silently and at the same paths.
		#
		# Found by doing it: a one-entry --only reported "wrote 2517 green
		# check(s)" over whatever the last full sweep had left, and the
		# comment above says in as many words that a log cannot
		# reconstruct the set. The reddened half of a partial run is still
		# worth keeping -- it says which checks those entries hit -- so
		# this renames rather than skips.
		if suffix:
			say("sabotage: a partial run, so the canonical lists are left"
			    " alone and")
			say("          these carry -partial: a green set here means"
			    " untried, not unguarded.")
		# The green set went out at the baseline, where it was already
		# complete; this is the half that needed every entry to run.
		write_checks("reddened", reddened, suffix)
	if rc == 0:
		say("sabotage: %d sabotage(s), each reddened the check it names"
		    % len(spec))
	else:
		say("sabotage: FAILED -- see above")
	return rc


if __name__ == "__main__":
	sys.exit(main())
