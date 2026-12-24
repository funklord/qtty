# =============================================================================
# Top-level Makefile -- qtty
#
# PURPOSE
#   The single entry point for the tree, and the same one every sibling
#   project presents. qtty is built by qmake, because moc does not fit
#   hand-written pattern rules; everything else here is plain make. This file
#   is the wrapper that makes the two look like one interface -- the split
#   beerssh, hydra and bbq-predictor already use.
#
#   It also exists to keep the build out of the source tree. Before it, every
#   .pro file said DESTDIR = $$PWD/../lib, so the static library was written
#   into a tracked path whatever qmake was told; lib/libqtty.a was committed
#   and each build rewrote it. qtty.pri derives the library directory with
#   $$shadowed(), and this file gives qmake somewhere to shadow into.
#
# TARGETS
#   make              -- build the library, and nothing else
#   make tools        -- the four tools; make example -- the chat example
#   make test         -- build and run the test suite
#   make test-platforms -- the suite under each QPA in TEST_PLATFORMS
#   make test-versions -- the suite under every Qt version installed
#   make test-compilers -- the suite under every C++ front end installed
#   make test-sanitize -- the suite under ASan, UBSan and the leak detector
#   make test-valgrind -- the suite under valgrind memcheck
#   make test-consume  -- build a program against the installed library
#   make test-negotiate -- ask a second terminal what qtty concludes
#   make test-screen  -- what a real terminal DRAWS, captured and counted
#   make test-tools   -- the shipped tools and the example, RUN not just built
#   make test-install -- install into a scratch root and check what landed
#   make count-check  -- project.md's stated check count against the real one
#   make tools-check  -- each tool's name in its .pro, fmake.toml, .gitignore
#   make sabotage-check -- every sabotage anchor still matches its source
#   make fuzz-check   -- the fuzz harnesses still compile (syntax only)
#   make header-check -- every public header compiles on its own
#   make arms         -- when each arm outside `check` last passed, and on what
#   make arms-check   -- every arm in ARMS records a receipt, and vice versa
#   make profiles-check -- every tracked .pro and .pri is named in the Makefile
#   make private-check -- no source reaches a Qt private header (G5)
#   make sabotage     -- break the code on purpose; every check must go red
#   make fuzz         -- libFuzzer over the capability-reply parser (clang)
#   make fuzz-input   -- libFuzzer over the live-input decoder (clang)
#   make test-tray    -- publish a real tray icon on a private D-Bus session
#   make test-preload -- qtty-run on a program that links Qt alone
#   make test-overlay-z -- the GUI twin stacks its windows by z (needs Xvfb)
#   make test-pty     -- the suite on a real pseudo-terminal
#   make coverage F=x -- line coverage for src/**/x.cpp
#   make check        -- style + test; what must pass before committing
#   make style        -- the shared source gate and the project.md checks
#   make hooks        -- install tool/hooks/commit-msg into .git/hooks
#   make version-check -- VERSION, qtty.pri and version.h still agree
#   make run          -- build and run the chat example in TUI mode
#   make screenshots  -- the README's two pictures, from this build
#   make install      -- headers, the library, qtty-inspect, -replay and -run
#   make install-run  -- qtty-run alone, for this build's Qt
#   make uninstall    -- remove what install put there
#   make clean        -- remove build intermediates, leaving the tree alone
#   make veryclean    -- clean, plus the build directories
#   make distclean    -- veryclean, plus qmake's own droppings
#   make help         -- print this list
#
# BUILD FLAGS
#   DEBUG=1      -- a debug build (-Og), instead of the -Os release default
#   SANITIZE=1   -- address and undefined-behaviour sanitizers
#   NO_LOG=1     -- every log entry compiled out, to profile against
#   BUILD_DIR=x  -- where the build lands (default `build`)
#   CXX=x QMAKE=x -- toolchain override
#
#   DEBUG, SANITIZE and NO_LOG are deliberately NOT given `?=` defaults: they are
#   tested with ifdef, and `DEBUG ?= 0` would make them permanently set.
#   Everything else is `?=` so that the command line and the environment win.
# =============================================================================

CXX   ?= g++
QMAKE ?= $(shell command -v qmake6 2>/dev/null || command -v qmake 2>/dev/null || echo qmake6)

TARGET  = qtty
VERSION ?= $(shell cat VERSION)

BUILD_DIR      ?= build
TEST_BUILD_DIR ?= $(BUILD_DIR)-test
DEB_DIR        ?= $(BUILD_DIR)/deb

PREFIX  ?= /usr/local
DESTDIR ?=

# THE VERIFICATION ARMS, and this list is load-bearing in three directions.
# `make arms` reports against it, `arms-check` asserts that every name here
# wires a receipt and that nothing wires one without being here, and the two
# together are what stop the set being PARTLY wired -- which is worse than
# not wiring it at all, because a missing receipt would read as "never run"
# rather than "not wired" (project.md 8.671 named that trap before this
# existed).
#
# `coverage` is deliberately absent: it is a measurement, not a pass or a
# fail, so it has no verdict to record. Everything else outside CHECK_PARTS
# that can pass or fail is here.
ARMS = test-screen test-pty test-tray test-preload test-negotiate sabotage test-consume \
       test-overlay-z test-compilers test-versions test-platforms \
       test-sanitize fuzz fuzz-input test-valgrind test-nolog

SOURCES = $(wildcard src/*.cpp src/*/*.cpp src/*/*/*.cpp)
# src/*.h too: an internal header at the top of src/ was invisible to this
# list, which is how the gap below was found.
HEADERS = $(wildcard include/qtty/*.h src/*.h src/*/*.h src/*/*/*.h)
# The suites' own headers, separate because they are not the library's and
# must not reach its qmake rule. They do reach the test build's, which is
# the gap measured on 2026-09-28 -- see that rule.
TEST_HEADERS = $(wildcard test/*.h)
# And the SUBDIRS' own, which $(HEADERS) does not reach either. Found by
# pointing that day's lens at the rest of the tree rather than stopping at the
# instance: of the thirty tracked headers, twenty-seven are inside the
# wildcard, and the three outside it were test/page_table.h, the example's,
# and spike/qtty_core.h -- which is correctly outside, spike/ having its own
# CMakeLists and no part in either qmake build.
#
# The example is a SUBDIR of qtty.pro AND is compiled into the suite, so its
# header reaches both rules. No tool has a header today; the wildcard is
# there so that the first one does not have to rediscover this.
TOOL_HEADERS = $(wildcard tool/*/*.h)
EXAMPLE_HEADERS = $(wildcard example/*/*.h)
# EVERY TRACKED .pro AND .pri IS NAMED HERE, and `profiles-check` asserts
# it. The list is load-bearing twice over: $(BUILD_DIR)/Makefile depends on
# it, so a profile missing from it never re-runs qmake when edited; and
# SUBDIR_MAKEFILES is derived from it, so the `rm -f` on the configure step
# never clears that subdir's generated Makefile either. tool/tray/tray.pro
# arrived in 6260374 and was not added here, and the second half is what
# made it visible: on 2026-11-03 build/tool/tray/Makefile was dated
# 2026-10-22 and build-qt6/tool/tray/Makefile 2026-10-29, while every
# sibling in both trees had been regenerated the same day as its top-level
# configure. The tray tool had been built from a qmake run twelve days old
# in one tree and five in the other.
PROFILES = qtty.pro qtty.pri src/src.pro \
           tool/inspect/inspect.pro tool/replay/replay.pro \
           tool/negotiate/negotiate.pro tool/tray/tray.pro \
           example/chat/chat.pro example/raster/raster.pro
TEST_PROFILES = test/test.pro qtty.pri

ifdef DEBUG
    QMAKE_CONFIG = CONFIG+=debug CONFIG-=release
else
    QMAKE_CONFIG = CONFIG+=release CONFIG-=debug
endif
# Every log entry out of the program, arguments, strings and calls: the
# build a profile of logging's cost is measured against (project.md 8.817).
# qCritical is not among them -- nothing here logs at it, and Qt has no
# switch that removes it.
ifdef NO_LOG
    QMAKE_CONFIG += DEFINES+=QT_NO_DEBUG_OUTPUT DEFINES+=QT_NO_INFO_OUTPUT \
                    DEFINES+=QT_NO_WARNING_OUTPUT DEFINES+=QTTY_NO_LOG
endif
ifdef SANITIZE
    QMAKE_CONFIG += QMAKE_CXXFLAGS+=-fsanitize=address,undefined \
                    QMAKE_CXXFLAGS+=-fno-omit-frame-pointer \
                    QMAKE_LFLAGS+=-fsanitize=address,undefined
endif

# The library, the four tools and the example, at the paths qmake's subdirs
# template puts them under a shadow build.
LIB      = $(BUILD_DIR)/lib/libqtty.a
INSPECT  = $(BUILD_DIR)/tool/inspect/qtty-inspect
REPLAY   = $(BUILD_DIR)/tool/replay/qtty-replay
NEGOTIATE = $(BUILD_DIR)/tool/negotiate/qtty-negotiate
TRAY_CHECK = $(BUILD_DIR)/tool/tray/qtty-tray-check
EXAMPLE  = $(BUILD_DIR)/example/chat/chat
RASTER_EXAMPLE = $(BUILD_DIR)/example/raster/raster
TEST_BIN = $(TEST_BUILD_DIR)/qtty-tests

.DEFAULT_GOAL := all

# -----------------------------------------------------------------------------
# Build
# -----------------------------------------------------------------------------

all: $(LIB)

# The header list is a prerequisite, and that is not belt-and-braces.
#
# qmake does NOT emit -MMD dependency files. It writes a STATIC dependency
# list into the generated Makefile, scanned once when qmake ran:
#
#     cell_buffer.o: ../../src/core/cell_buffer.cpp ../../include/qtty/cell.h
#
# That tracks headers correctly and goes stale the moment one is ADDED, since
# a header that did not exist at qmake time is in nobody's list. Measured: a
# new internal header was edited, `make` reported success, no object was
# recompiled, and the test binary that ran was the previous one -- which
# reports the previous answer, and a sabotage that changes nothing looks
# exactly like a check that cannot fail.
#
# Depending on $(HEADERS) re-runs qmake when any header changes, which costs a
# second and regenerates the snapshot. The alternative -- trusting a list
# captured at configure time -- is the class of fault build-and-commit.md
# calls load-bearing precisely because it produces a wrong answer rather than
# an error.
# The generated Makefile in each SUBDIR, named rather than found: every one of
# these paths is derived from a .pro file already listed in PROFILES, so the
# list cannot drift from the one qmake recurses into and no wildcard decides
# what gets removed.
#
# They are removed because qmake's subdirs template recurses with
#
#     cd src/ && ( test -e Makefile || qmake -o Makefile ... ) && make -f Makefile
#
# and that guard means a sub-Makefile is generated ONCE. Re-running the
# top-level qmake regenerates the top-level Makefile and leaves every
# sub-Makefile exactly as it was -- carrying the dependency scan taken the
# first time it was configured.
#
# So the mitigation one rule down, depending on $(HEADERS) so that qmake
# re-runs, does not reach the objects. Measured here, 2026-08-31: an #include
# of src/cell_geometry.h was added to src/render/cell_paint.cpp, `make test`
# reported success, and cell_paint.o was not rebuilt -- its dependency list had
# been written before the include existed. A sabotage of the header then failed
# to change the binary, 27 checks in other files went red and the one aimed at
# the sabotaged code passed, which reads exactly like a test that does not
# discriminate. It took `touch`ing the .cpp to find out otherwise.
#
# That is section 9.5's fault reached by a second door: not a header that is
# new, but an include that is. Removing them costs one qmake run per subdir on
# the configure step and nothing per build.
SUBDIR_MAKEFILES = $(addsuffix Makefile, \
                     $(addprefix $(BUILD_DIR)/, \
                       $(dir $(filter-out qtty.pro qtty.pri,$(PROFILES)))))

$(BUILD_DIR)/Makefile: $(PROFILES) VERSION $(HEADERS) $(TOOL_HEADERS) \
                       $(EXAMPLE_HEADERS)
	mkdir -p $(BUILD_DIR)
	rm -f $(SUBDIR_MAKEFILES)
	@# AND THE OBJECTS, WHEN A PROFILE OR THE VERSION MOVED, because nothing
	@# else makes them stale. Measured 2026-11-09: adding
	@# -ffunction-sections and -Wl,--gc-sections to qtty.pri re-ran qmake --
	@# this recipe fired, and both generated Makefiles carried the new flags
	@# -- and every binary came out BYTE-IDENTICAL, because no object
	@# depends on a compiler flag and no binary on a link flag. A warm tree
	@# gets the flags configured and absent from the artifact, and identical
	@# sizes are the only tell. project.md 8.698.
	@#
	@# ONLY when a profile or VERSION moved, which is what `$$?` is for: a
	@# changed HEADER fires this recipe too, and qmake's generated depend
	@# rules already rebuild exactly the objects that include it. Clearing
	@# on a header would turn every header edit into a full rebuild.
	@# `$$?` is every prerequisite when the target does not exist, so a
	@# first configure takes this branch and removes nothing.
	@moved='$(filter $(PROFILES) VERSION,$?)'; \
	if [ -n "$$moved" ]; then \
		case "$(BUILD_DIR)" in \
		""|/*|*..*) echo "configure: refusing to clear objects in" \
		            "'$(BUILD_DIR)'" >&2; exit 1 ;; \
		esac; \
		n=0; for d in $(dir $(SUBDIR_MAKEFILES)); do \
			for o in "$$d"*.o; do \
				[ -f "$$o" ] || continue; \
				rm -f "$$o"; n=$$((n + 1)); \
			done; \
		done; \
		[ "$$n" -eq 0 ] || echo "configure: $$moved moved, so $$n object(s)" \
			"built with the old settings were removed"; \
	fi
	cd $(BUILD_DIR) && $(QMAKE) $(CURDIR)/qtty.pro $(QMAKE_CONFIG) QMAKE_CXX=$(CXX)

# FORCE, and it is load-bearing rather than belt-and-braces. A rule listing
# $(SOURCES) as its prerequisites is a claim that this file knows what the
# sub-make depends on, and it does not: only the generated Makefile knows,
# and it tracks headers through -MMD that no wildcard here can see. The first
# version of this rule was keyed on $(SOURCES) alone, which is src/ only --
# so editing a test file left $(LIB) up to date, make printed "Nothing to be
# done for 'all'", the sub-make never ran, and the test binary that got run
# was the previous one. A stale binary reports the previous answer, which is
# indistinguishable from the new code being correct. Recursing every time
# costs a no-op sub-make and does not force a relink.
.PHONY: FORCE
FORCE:

# ONE SUBDIR, NOT ALL OF THEM. `make` builds the library and stops, which
# is build-and-commit.md's rule and names this tree in it: the default
# builds the main program binaries with the libraries they link, and **not
# the helpers around them** -- "an inspection tool, an example application
# ... qtty's tools and example chat". qtty is purely a library, so the
# library is the whole of it.
#
# Until 2026-11-02 this recipe was a bare `$(MAKE) -C $(BUILD_DIR)`, which
# is qmake's subdirs build and made all six: the library, four tools and
# the chat example. Nothing asked for the other five, and every target that
# wanted one got it by leaning on a default broad enough to include it.
#
# `sub-src` rather than a path, because that is the name qmake's subdirs
# template generates -- and it carries the dependency the .pro file
# declares, so a named subdir still builds what it depends on. Measured in
# the generated Makefile: `sub-tool-inspect: sub-src FORCE`.
$(LIB): $(BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(BUILD_DIR) sub-src

# THE HELPERS, each on demand. A target per artifact rather than one
# `helpers` phony, because the targets that need them name the one they
# need -- `test-negotiate` wants the negotiator and nothing else -- and a
# rule per path is what lets them say so.
#
# AFTER THE LIBRARY, each of them. Every one of these sub-makes builds it as
# its own first step, so under -j from a clean tree four of them wrote the same
# objects at once and one found `cell_buffer.o` gone.
$(INSPECT): $(LIB) $(BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(BUILD_DIR) sub-tool-inspect

$(REPLAY): $(LIB) $(BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(BUILD_DIR) sub-tool-replay

$(NEGOTIATE): $(LIB) $(BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(BUILD_DIR) sub-tool-negotiate

$(TRAY_CHECK): $(LIB) $(BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(BUILD_DIR) sub-tool-tray

$(EXAMPLE): $(LIB) $(BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(BUILD_DIR) sub-example-chat

$(RASTER_EXAMPLE): $(LIB) $(BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(BUILD_DIR) sub-example-raster

# qtty-run's preload library, for the Qt that $(QMAKE) is of and named after
# it, so that one for Qt 5 and one for Qt 6 lie side by side. Not one of
# qmake's subdirs: it links the archive into a shared object, which nothing
# else here does. --exclude-libs keeps the library's own names inside it, a
# program that links qtty having its own.
QT_MAJOR := $(or $(shell $(QMAKE) -query QT_VERSION 2>/dev/null | cut -d. -f1),6)
QT_HEADERS = $(shell $(QMAKE) -query QT_INSTALL_HEADERS)
QT_LIBRARIES = $(shell $(QMAKE) -query QT_INSTALL_LIBS)
QT_PLAIN = $(patsubst %,-I$(QT_HEADERS)/%,. QtWidgets QtGui QtCore QtDBus) \
           -L$(QT_LIBRARIES) $(patsubst %,-lQt$(QT_MAJOR)%,Widgets Gui DBus Core)
PRELOAD = $(BUILD_DIR)/run/qtty-preload-qt$(QT_MAJOR).so
PLAIN   = $(BUILD_DIR)/run/plain
$(PRELOAD): tool/run/preload.cpp $(LIB)
	@mkdir -p $(BUILD_DIR)/run
	$(CXX) -std=gnu++17 -Os -Wall -Wextra -fPIC -shared -I include -o $@ $^ \
		$(QT_PLAIN) -lz -lutil -ldl -Wl,--exclude-libs,ALL

$(PLAIN): tool/run/plain.cpp $(BUILD_DIR)/Makefile
	@mkdir -p $(BUILD_DIR)/run
	$(CXX) -std=gnu++17 -Os -Wall -Wextra -fPIC -o $@ $< $(QT_PLAIN)

# And two names for the groups, for a person who wants them all.
tools: $(INSPECT) $(REPLAY) $(NEGOTIATE) $(TRAY_CHECK)
example: $(EXAMPLE) $(RASTER_EXAMPLE)

# -----------------------------------------------------------------------------
# Test
#
# `make check` is style plus test, which is GNU's meaning of the name and what
# the sibling projects do. Note qmake's generated Makefile also offers a
# `check` inside BUILD_DIR (CONFIG testcase); this one is the tree's.
# -----------------------------------------------------------------------------

# Precautionary, and inert today -- said plainly because an inert guard with a
# dramatic comment is worse than none. QtTest runs `gdb --batch --pid <self>`
# on a fatal signal, and a traced process that stops is neither reaped nor
# killable with SIGTERM; five of them held 15 GB resident in a sibling project.
# This suite links no QtTest and uses none, so the variables currently guard
# nothing. They are set anyway because the cost is zero and the guard becomes
# load-bearing the day a suite adds QtTest -- which is the day nobody would
# think to add them.
ifdef QTTY_TEST_STACK_DUMP
    TEST_CRASH_ENV =
else
    TEST_CRASH_ENV = QTEST_DISABLE_STACK_DUMP=1 QTEST_DISABLE_CORE_DUMP=1
endif

# The suite renders widgets, so it needs a platform plugin; offscreen is the
# one the library itself runs under and needs no display. Overridable, because
# a single platform is a single configuration: several faults in this tree hid
# in offscreen's particulars rather than in the code -- activePopupWidget() is
# permanently null there, no window ever activates, and a caret paints only
# under a selection. `make test-platforms` runs the suite under a second one.
TEST_PLATFORM ?= offscreen
TEST_ENV = QTTY_QPA_PLATFORM=$(TEST_PLATFORM) $(TEST_CRASH_ENV)

# Platforms the suite is expected to pass under, and the honest answer today
# is one. `minimal` was tried and cannot host the suite: it ships no font
# database, so DejaVu Sans Mono resolves to '' and grid_font_problem() refuses
# at startup -- correctly, since a grid needs integral metrics and there is no
# font to measure. `vnc` would open a listening socket and `linuxfb` writes to
# the console framebuffer, neither of which a test target should do by itself.
#
# That leaves `xcb` as the real second configuration. The whole suite passes
# under it, and getting there took one fix: the platform theme sets
# SH_DialogButtonBox_ButtonsHaveIcons, which a QProxyStyle passes through, so
# a dialog reserved width for an icon no cell renderer can draw and its button
# row moved two cells. GridStyle pins that hint now.
#
# It stays out of TEST_PLATFORMS because that list is platforms run directly,
# and xcb needs a display. It is no longer a configuration nobody runs: the
# recipe below runs it under Xvfb when Xvfb is installed, which is the whole
# of what "needs a display and puts windows on it" was an objection to. Run it
# against a real one when there is somebody to watch:
#
#     make test-platforms TEST_PLATFORMS="offscreen xcb"
TEST_PLATFORMS ?= offscreen

# This timeout is convenience, not the bound. The suite carries its own
# wall-clock limit in test/main.cpp, because a limit that lives only here
# protects `make test` and protects nobody debugging -- and running the binary
# directly is what debugging means. That is not hypothetical here: a suite
# waiting on an event loop that never started hung until it was killed from
# another terminal, and it was being run by hand at the time to find out why.
TEST_TIMEOUT ?= 300
# By name, `make test TEST_SUITES="render router"`; empty is all of them.
TEST_SUITES =

# test/ is not a SUBDIR of qtty.pro, so the default build cannot produce a
# test binary at all -- which is the rule in build-and-commit.md, and also
# removes the whole class of "did that get rebuilt?" from the default path.
# It gets its own qmake run and its own build directory, and is told where
# the library is because $$shadowed() cannot work it out from over here.
# Same reason as the library's rule above: qmake's dependency snapshot is
# taken once, and a header added afterwards is in no object's list.
#
# AND test/ HAS HEADERS OF ITS OWN, which $(HEADERS) does not reach: that
# wildcard covers include/ and src/ because those are the library's. So the
# hazard the paragraph above describes was still open through one directory,
# and it was measured rather than reasoned about on 2026-09-28.
#
# page_table.h -- the one reader for the guide's markdown tables -- gained
# two more includers in suite_render.cpp and suite_backend.cpp. Nothing in
# this rule's prerequisites changed, so qmake did not re-run, so neither
# object listed the header, so neither was rebuilt when it changed. A
# deliberately blinded reader went on returning the right answer from both,
# and the audit that blinded it reported two good checks as vacuous. One
# finding in that run was real and two were the stale objects talking, which
# is build-and-commit.md's own rule met from the measuring end: never
# conclude anything from a binary the build step did not rebuild.
$(TEST_BUILD_DIR)/Makefile: $(TEST_PROFILES) VERSION $(HEADERS) \
                            $(TEST_HEADERS) $(EXAMPLE_HEADERS)
	mkdir -p $(TEST_BUILD_DIR)
	cd $(TEST_BUILD_DIR) && $(QMAKE) $(CURDIR)/test/test.pro $(QMAKE_CONFIG) \
	        QMAKE_CXX=$(CXX) QTTY_LIB_DIR=$(CURDIR)/$(BUILD_DIR)/lib

tests-build: $(LIB) $(TEST_BUILD_DIR)/Makefile FORCE
	$(MAKE) -C $(TEST_BUILD_DIR)

# THE EXIT CODE IS NAMED, because it is the one datum that distinguishes
# the ways this can fail and the target used to throw it away. 8.530 is an
# unexplained non-zero exit with the output stopping mid-suite, no FAIL line
# and no watchdog message -- and its record says only "non-zero", because
# `|| failed=...` counts a failure without keeping the code. 2 is the
# watchdog (which prints first, to stderr), 124 is the outer timeout
# (silent, not the suite), and 128+n is a signal (silent, mid-suite). Each
# names a different cause and the next sighting should not have to guess.
test: tests-build
	@ran=0; failed=0; \
	for binary in $(TEST_BIN); do \
		[ -x "$$binary" ] && [ -f "$$binary" ] || continue; \
		ran=$$((ran + 1)); \
		echo "--- $$binary"; \
		if $(TEST_ENV) timeout $(TEST_TIMEOUT) "$$binary" $(TEST_SUITES); then :; else \
			rc=$$?; failed=$$((failed + 1)); \
			echo "test: $$binary exited $$rc" >&2; \
			case "$$rc" in \
			2)   echo "test:   2 is the suite's own watchdog, which prints" >&2; \
			     echo "        to stderr before it goes -- look for it" >&2;; \
			124) echo "test:   124 is the outer timeout at $(TEST_TIMEOUT)s," >&2; \
			     echo "        which kills silently and is not the suite" >&2;; \
			13[2-9]|14[0-3]) \
			     echo "test:   128+n is a signal: $$((rc - 128)). A crash" >&2; \
			     echo "        stops the output mid-suite and says nothing" >&2;; \
			esac; \
		fi; \
	done; \
	if [ "$$ran" -eq 0 ]; then \
		echo "test: no test binary was found at $(TEST_BIN)." >&2; \
		echo "test: a run over zero binaries exits 0 and reads exactly" >&2; \
		echo "      like a pass, so this is a failure." >&2; \
		exit 1; \
	fi; \
	echo "test: $$ran binary(ies), $$failed failed"; \
	[ "$$failed" -eq 0 ]

# A platform theme this suite must be IMMUNE to. prepare_environment() pins
# QT_QPA_PLATFORMTHEME for the same reason it pins the platform, and that pin
# is one line somebody can delete; this is the only thing that would notice.
# Without it a desktop supplied per-class fonts that are not fixed pitch, and
# every column a widget computed was wrong.
#
# The plugin must exist or the run proves nothing -- an unknown theme name is
# ignored silently, which looks exactly like a pin that works.
TEST_HOSTILE_THEME ?= gtk3
QT_PLUGIN_PATH_FOR_CHECK = $(shell $(QMAKE) -query QT_INSTALL_PLUGINS 2>/dev/null)

# The same suite under each platform in TEST_PLATFORMS, then under xcb on a
# virtual display, then once more with a hostile theme in the environment. A
# pass under one platform says the code is right for that platform's
# assumptions and nothing more; this is what makes an assumption visible
# instead of load-bearing.
#
# The xcb arm is here rather than in TEST_PLATFORMS because it needs a display
# and Xvfb supplies one -- no watcher, nobody's screen. It earned its place the
# first time it ran: a check that forks had a child creating widgets on the
# parent's X connection, which broke the connection and took the two suites
# after it with it, and offscreen could not see any of that.
#
# QTEST_DISABLE_STACK_DUMP because QtTest forks gdb on a fatal signal, and a
# crash handler that attaches a debugger is how this workspace once lost 15 GB
# of resident memory to a test run nobody was watching.
#
# `minimal` is here as the one configuration where PASSING means the program
# stopped. It ships no font database, so the grid font resolves to nothing and
# there is no cell to derive from it -- and the library's job there is to say
# so and stop, not to draw a screen it cannot get right. This file has
# described that in a comment since the platform was first tried; the arm
# below asserts it.
#
# Both halves, because either alone passes for the wrong reason: the run must
# FAIL, and its message must name what was actually tested. A crash with no
# explanation satisfies the first; a clean start that happens to print the
# sentence satisfies the second.
#
# The pattern anchors on the REFUSAL's own words rather than on the sentence
# alone, and that is not fussiness -- it is what makes the arm discriminate.
# The same sentence is printed twice, once as setup()'s warning and once
# inside the refusal, so a pattern matching either passed a build where the
# refusal had been broken and only the warning survived. Measured: sabotaging
# grid_font_problem()'s empty-family branch left the arm green.
#
# Each arm also COUNTS what it ran, and the first configuration sets the
# number the rest must match. Reading only the exit status is right -- that is
# the status channel, and grepping a log for success words is how a check goes
# quiet -- but a status alone cannot tell a configuration that ran the whole
# suite from one where a fixture bailed early and took a block of checks with
# it. Both print `ok`. `count-check` holds the number for the offscreen run
# and nothing held it for the other configurations, so this is that gate
# arriving where the suite is actually re-run under something different.
#
# Counted from stdout with stderr dropped, because offscreen's stderr
# interleaves and cuts those lines in half -- a counter over the merged streams
# undercounts, which is the failure this rule exists to catch, manufactured by
# the rule itself. The `minimal` arm is deliberately outside it: that one must
# refuse before running anything, so its check count is zero by design and it
# carries its own assertion.
#
# PASS, FAIL and SKIP together, not PASS alone, and the difference decides
# whether this gate is usable. Six checks in the suite stand down rather than
# assert -- no temporary directory, no proportional font resolved, a user who
# can read a mode-000 file -- and font resolution in particular can differ
# between one QPA plugin and another, so a PASS-only count would go red for a
# check that correctly declined. The question here is "was this check site
# reached", and a SKIP answers it as well as a PASS does. A block that bailed
# early loses both, which is the thing being caught.
# What a terminal DRAWS, rather than what qtty emitted. Every graphics tier
# here is exercised by its encoder, which leaves the question a user actually
# has -- is the picture right -- answered by nobody. project.md said several
# times that it could not be answered on this machine; it can, and the note
# was about what the suite reaches for rather than about the machine.
#
# Kept out of `check` deliberately. It starts a GUI process under a virtual
# display and takes seconds rather than milliseconds, and `check` is the thing
# run before every commit. It skips rather than fails where kitty, Xvfb,
# ImageMagick or PIL are missing, for the reason test-platforms skips without
# xvfb-run: a machine without a terminal emulator is not a machine with a
# broken renderer.
# Depends on the library, for the reason build-and-commit.md gives about
# never judging a test from a binary the build did not rebuild: this one
# compiles a probe AGAINST that library, so a stale one is a screen check of
# code nobody is running. Measured -- with an out-of-date build/ it reported
# left=220 against a prediction of 198, which is the old font-sized path,
# correctly and confusingly.
test-screen: $(LIB)
	@./tool/screen-check $(BUILD_DIR)

# The suite on a PSEUDO-TERMINAL, which nothing ran it on until now.
#
# `make check` runs it under the offscreen platform with stdout redirected,
# and a great deal of this library only does anything when stdout IS a
# terminal -- query_geometry() returns early otherwise, the suspend and
# job-control paths are about a terminal being handed back, and the escape
# writers are all gated on tty_out_. So the arm that exercises them was the
# one nobody ran.
#
# It found two failures that had been true for an unknown time. One was a
# real premise error in a check -- the suite's own long-lived backend still
# owned the terminal, so nothing had been "handed back" -- and the other was
# the kernel discarding a stop sent to an orphaned process group, which
# running under `script` creates by making the suite a session leader.
#
# Out of `check` because it needs `script` and takes as long as the suite
# does twice over. Skipped with a note where `script` is absent, the way the
# tray and negotiation gates are.
#
# The report is matched UNANCHORED, and that is not a loosening. A backend
# that owns the terminal writes its setup sequence with no trailing newline,
# so the next check's result lands after it on the same line:
#
#     ESC[?1049hESC[?25l...PASS: CSI A decodes as Up
#
# `^(FAIL|SKIP)` cannot see those, and measured on a real pty run it hid 13
# of 1042 results -- every one of them a terminal-ownership check, which is
# the entire reason this arm exists. A failure there would have turned the
# gate red while the report printed nothing about it. The status was never
# in doubt (script -e propagates the child's, and the second run supplies
# it); what was blind is the half a person reads.
# script(1) READS /dev/null, not the terminal test-pty was typed in. It
# puts its stdin in raw mode, and under timeout(1) -- a process group of
# its own -- that is a background write to the typed-in terminal: SIGTTOU
# stopped it and the arm failed with 124 and no report (2026-11-23, from
# tmux). The suite still gets a pty: the one script makes for it.
test-pty: tests-build
	@command -v script >/dev/null 2>&1 || { 		echo "    pty: SKIPPED -- util-linux script is not installed"; 		./tool/arm-receipt skip test-pty; exit 0; }
	@QTTY_QPA_PLATFORM=$(TEST_PLATFORM) $(TEST_CRASH_ENV) 		timeout $(TEST_TIMEOUT) script -qec "$(TEST_BIN)" /dev/null < /dev/null 		| grep -aoE "(FAIL|SKIP): .*|(OK|FAILED) \([0-9]+ failures?\)" | tail -6; 	QTTY_QPA_PLATFORM=$(TEST_PLATFORM) $(TEST_CRASH_ENV) 		timeout $(TEST_TIMEOUT) script -qec "$(TEST_BIN)" /dev/null < /dev/null >/dev/null 2>&1
	@./tool/arm-receipt pass test-pty

# The system tray, which needs a SESSION BUS and therefore cannot live in the
# suite: `make check` has to pass on a machine that has none -- a build
# server, a container, and this project's own sanitizer and valgrind arms all
# run without one. dbus-run-session supplies a private bus for the length of
# the run, so the gate depends on nothing that is already there and leaves
# nothing behind.
#
# It is a real end-to-end exercise rather than a unit check: the program
# stands in for the desktop's StatusNotifierWatcher, publishes an icon
# against it, reads the properties back over the bus the way a panel would,
# calls Activate the way a click does, and hides it again.
#
# A bus with a configuration of its own, as the session's would start whatever
# notification daemon the machine has installed -- a real bubble, and a check of
# having none that failed there. The tool puts services of its own in the folder.
# Named rather than spelled inline so the "absent" arm of the tray gate can
# be exercised: `make test-tools DBUS_RUN_SESSION=no-such-tool` takes the
# skip. A gate arm that can only be reached by shadowing a system binary is
# one nobody checks.
DBUS_RUN_SESSION = dbus-run-session
test-tray: $(TRAY_CHECK)
	@command -v $(DBUS_RUN_SESSION) >/dev/null 2>&1 || { 		echo "    tray: SKIPPED -- $(DBUS_RUN_SESSION) is not installed"; 		./tool/arm-receipt skip test-tray; exit 0; }
	@DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent-qtty-tray \
		$(TRAY_CHECK) --require-bus >/dev/null 2>&1; \
	if [ $$? -eq 0 ]; then \
		echo "    tray: the no-bus control PASSED, so this gate cannot"; \
		echo "          refuse a run that measured nothing"; exit 1; fi
	@mkdir -p $(BUILD_DIR)/tray-bus
	@printf '%s\n' '<busconfig><type>session</type>' \
		'<listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth>' \
		'<servicedir>$(abspath $(BUILD_DIR))/tray-bus</servicedir>' \
		'<policy context="default"><allow send_destination="*"/>' \
		'<allow receive_sender="*"/><allow own="*"/></policy></busconfig>' \
		> $(BUILD_DIR)/tray-bus/session.conf
	@QTTY_TRAY_SERVICES=$(abspath $(BUILD_DIR))/tray-bus \
		$(DBUS_RUN_SESSION) --config-file=$(BUILD_DIR)/tray-bus/session.conf \
		-- $(TRAY_CHECK) --require-bus
	@./tool/arm-receipt pass test-tray

# A program that links Qt and nothing of qtty's, on a terminal by qtty-run.
# Out of `check` as the others that build a program of their own are.
test-preload: $(PRELOAD) $(PLAIN)
	@timeout 250 ./tool/run/check tool/run/qtty-run $(PRELOAD) $(PLAIN)
	@./tool/arm-receipt pass test-preload

# The negotiation the screen check depends on, asked of a second terminal.
# Out of `check` for the same reason test-screen is: it starts terminals
# under a virtual display and takes a minute, where `check` takes
# milliseconds and runs before every commit.
test-negotiate: $(NEGOTIATE)
	@./tool/negotiate-check $(BUILD_DIR)

# Every check in the suite, put to the question it cannot answer about
# itself: would it have SPOKEN if the code had been wrong. tool/sabotage.toml
# names deliberate breakages and, for each, the check that must go red.
#
# It is a target rather than a convention because a convention is obeyed
# when somebody remembers. Every entry in that spec was performed by hand
# once, watched failing, and then would have been forgotten -- and a check
# that quietly stops discriminating looks exactly like a clean tree, which
# is the one thing no green run can tell you.
#
# Out of `check` for the plainest reason: it rebuilds and re-runs the suite
# once per entry, so it costs minutes where `check` costs milliseconds, and
# `check` runs before every commit. Run it after touching a check, after
# touching the code a check defends, and before believing a green suite that
# has been green for a long time.
#
# It refuses on a dirty src/, test/ or include/, and that is not tidiness:
# it edits source files and puts them back, and in a tree more than one
# session works in, the file it would restore may be somebody else's work in
# progress. --dirty-ok is there for the case where every line is yours.
sabotage:
	@python3 tool/sabotage.py $(SABOTAGE_ARGS)
	@./tool/arm-receipt pass sabotage

# The adoption path: a program built against the INSTALLED library, with
# nothing from this tree. Out of `check` because it installs into a temporary
# prefix and compiles a Qt program, which takes seconds where `check` takes
# milliseconds -- and `check` is what runs before every commit.
test-consume:
	@./tool/consume-check

# OUT OF `make check` DELIBERATELY, and for the reason the script opens with:
# the gate's platform cannot raise a window, so this check would pass there
# whatever the code did. It needs Xvfb and xwininfo and skips saying so when
# either is absent, like `test-consume` and `test-tray` do.
test-overlay-z:
	@./tool/overlay-z-check

# The suite under every C++ front end installed. Of the four instruments
# tried beyond the gate's own `g++ -Wall -Wextra`, clang is the one that paid
# out -- see tool/compiler-matrix for what it asserts, what it deliberately
# does not, and why it is a script rather than a recipe. Out of the gate: it
# builds the library, the tools and the suite once per front end.
test-compilers:
	@./tool/compiler-matrix
	@./tool/arm-receipt pass test-compilers

# The suite under every Qt version installed, which is risk R2b's "CI
# matrix" in the only form this workspace buys one -- see tool/version-matrix
# for why it is a script rather than a recipe, and why the second version had
# no target until now. Out of the gate, like every other configuration here:
# it builds the library and the suite once per version, which is minutes, and
# `make check` is what runs before every commit.
test-versions:
	@./tool/version-matrix
	@./tool/arm-receipt pass test-versions

# WHAT A FAILING ARM LEAVES BEHIND is the reason `keep` exists, and it was
# paid for. Every arm below ran with `2>/dev/null` and its stdout in one
# scratch file the recipe deleted on the way out, so a configuration that
# failed reported the word FAILED and nothing else -- no assertion, no
# message, no exit status. Measured 2026-09-18: the xcb arm failed here and
# left NOTHING to diagnose, while the same binary under the same command by
# hand reported rc=0 and a full count. Whether that was a real fault or a
# collision with another session's Xvfb is now unknowable, which is the
# whole cost.
#
# That is `evidence.md`'s rule -- never reduce a check's output before you
# know it passed -- broken in the one target whose entire job is to catch
# what the default run cannot see. The arms that pass are quiet as before;
# a failing one writes both streams to a file named after it, says where,
# and prints the FAIL lines it did manage.
test-platforms: tests-build
	@failed=0; ran=0; expect=; \
	out=$(dir $(TEST_BIN))platform.out; \
	err=$(dir $(TEST_BIN))platform.err; \
	cnt() { grep -cE '^(PASS|FAIL|SKIP):' "$$1" || true; }; \
	keep() { \
		k="$(dir $(TEST_BIN))platform-$$1.failed"; \
		{ echo "=== $$1 exited $$2"; echo "--- stdout"; cat "$$out"; \
		  echo "--- stderr"; cat "$$err"; } > "$$k" 2>/dev/null; \
		grep -E '^FAIL:' "$$out" 2>/dev/null | head -20 | sed 's/^/    /'; \
		echo "    what it printed is kept in $$k"; \
	}; \
	agree() { \
		n=$$(cnt "$$1"); \
		if [ -z "$$expect" ]; then \
			if [ "$$n" -eq 0 ]; then \
				echo "    FAILED: no checks ran at all" >&2; \
				echo; return 1; \
			fi; \
			echo "$$n"; return 0; \
		fi; \
		if [ "$$n" != "$$expect" ]; then \
			echo "    FAILED: $$n checks, where the first configuration" >&2; \
			echo "            ran $$expect. A configuration that silently" >&2; \
			echo "            runs fewer is green on the exit status alone." >&2; \
			echo "$$expect"; return 1; \
		fi; \
		echo "$$expect"; \
	}; \
	for platform in $(TEST_PLATFORMS); do \
		ran=$$((ran + 1)); \
		echo "--- $(TEST_BIN) on $$platform"; \
		if QTTY_QPA_PLATFORM=$$platform $(TEST_CRASH_ENV) \
		     timeout $(TEST_TIMEOUT) $(TEST_BIN) > "$$out" 2>"$$err"; then \
			if expect=$$(agree "$$out"); \
			then echo "    ok ($$(cnt "$$out") checks)"; \
			else failed=$$((failed + 1)); fi; \
		else rc=$$?; echo "    FAILED"; keep "$$platform" "$$rc"; \
		     failed=$$((failed + 1)); fi; \
	done; \
	if command -v xvfb-run >/dev/null 2>&1; then \
		echo "--- $(TEST_BIN) on xcb, under Xvfb"; \
		ran=$$((ran + 1)); \
		if xvfb-run -a -s "-screen 0 1280x1024x24" \
		     env QTTY_QPA_PLATFORM=xcb QTEST_DISABLE_STACK_DUMP=1 \
		     timeout $(TEST_TIMEOUT) $(TEST_BIN) > "$$out" 2>"$$err"; then \
			if expect=$$(agree "$$out"); \
			then echo "    ok ($$(cnt "$$out") checks)"; \
			else failed=$$((failed + 1)); fi; \
		else rc=$$?; echo "    FAILED"; keep xcb "$$rc"; \
		     failed=$$((failed + 1)); fi; \
	else \
		echo "    note: xvfb-run is absent, so the xcb configuration is not" >&2; \
		echo "          run and only $(TEST_PLATFORMS) was tested." >&2; \
	fi; \
	minimal="$(QT_PLUGIN_PATH_FOR_CHECK)/platforms/libqminimal.so"; \
	if [ -f "$$minimal" ]; then \
		echo "--- $(TEST_BIN) on minimal, which must REFUSE (the abort below is the point)"; \
		err="$(dir $(TEST_BIN))minimal.err"; \
		( QTTY_QPA_PLATFORM=minimal $(TEST_CRASH_ENV) \
			timeout $(TEST_TIMEOUT) $(TEST_BIN) >/dev/null 2>"$$err" \
		) 2>/dev/null; \
		minrc=$$?; \
		minout=$$(cat "$$err"); rm -f "$$err"; \
		case "$$minrc:$$minout" in \
		0:*) echo "    FAILED: it started, with no font database to start on"; \
		     failed=$$((failed + 1));; \
		*"the grid needs a font"*"resolved to no font at all"*) \
		     echo "    ok (refused, and said why)";; \
		*)   echo "    FAILED: it refused without naming the cause"; \
		     echo "    got: $$minout" >&2; failed=$$((failed + 1));; \
		esac; \
	else \
		echo "    note: $$minimal is absent, so the refusal is not tested." >&2; \
	fi; \
	plugin="$(QT_PLUGIN_PATH_FOR_CHECK)/platformthemes/libq$(TEST_HOSTILE_THEME).so"; \
	hostile="QT_SCALE_FACTOR=2 QT_SCREEN_SCALE_FACTORS=2"; \
	if [ -f "$$plugin" ]; then \
		hostile="$$hostile QT_QPA_PLATFORMTHEME=$(TEST_HOSTILE_THEME)"; \
	else \
		echo "    note: $$plugin is absent, so the theme half of the hostile" >&2; \
		echo "          environment is not applied and only scaling is tested." >&2; \
	fi; \
	echo "--- $(TEST_BIN) with a hostile environment: $$hostile"; \
	if env $$hostile $(TEST_CRASH_ENV) \
	     timeout $(TEST_TIMEOUT) $(TEST_BIN) > "$$out" 2>"$$err"; then \
		if expect=$$(agree "$$out"); \
		then echo "    ok, the pins absorbed it ($$(cnt "$$out") checks)"; \
		else failed=$$((failed + 1)); fi; \
	else rc=$$?; echo "    FAILED"; keep hostile "$$rc"; \
	     failed=$$((failed + 1)); fi; \
	rm -f "$$out" "$$err"; \
	echo "test-platforms: $$ran platform(s), 1 refusal and 1 hostile environment, $$failed failed"; \
	if [ "$$ran" -eq 0 ]; then \
		echo "test-platforms: TEST_PLATFORMS is empty, so the suite ran under" >&2; \
		echo "                no platform at all. The hostile-environment run" >&2; \
		echo "                above still happened, which is what makes this" >&2; \
		echo "                worth refusing: it prints a green summary for a" >&2; \
		echo "                target whose whole subject was skipped." >&2; \
		exit 1; \
	fi; \
	[ "$$failed" -eq 0 ]
	@./tool/arm-receipt pass test-platforms

# The suite under AddressSanitizer, UndefinedBehaviorSanitizer and the leak
# detector, in its own build directory so the ordinary one is not disturbed.
#
# Leaks are ON. The first run of this axis reported none at all -- not even
# Qt's usual noise -- and a detector left switched off is one nobody notices
# going quiet.
#
# The instrument was verified rather than trusted, because a clean sanitizer
# run over a binary that was never instrumented looks exactly like a real one:
# -fsanitize=address,undefined appears in the build log, the binary carries
# __asan symbols and links libasan, and a deliberate heap-buffer-overflow and
# a signed overflow were both caught by the same flags.
#
# The suite carries its own watchdog, and a sanitized run is about twice as
# slow -- 3.6 s against 1.8 s here -- so the raised limit is generous rather
# than necessary. BOTH limits, the suite's own and the one `test` puts round
# it: with the outer left at 300 s the raised one could not be reached, and a
# busy machine killed a run that had passed all but its last twenty checks.
SAN_BUILD_DIR ?= build-san
DBG_BUILD_DIR ?= build-dbg
NOLOG_BUILD_DIR ?= build-nolog

# The soak, which section 0c carried as prose for seven weeks because the
# program that produced it was never kept. It is minutes long and prints a
# measurement rather than checks, so it stays out of `check` and out of the
# suite tally -- see the --soak arm in test/main.cpp.
soak: tests-build
	@$(TEST_ENV) $(TEST_BIN) --soak

test-sanitize:
	@QTTY_TEST_TIMEOUT=900 ASAN_OPTIONS=detect_leaks=1 \
		$(MAKE) test BUILD_DIR=$(SAN_BUILD_DIR) SANITIZE=1 TEST_TIMEOUT=930
	@./tool/arm-receipt pass test-sanitize

# The library and the suite with every log entry compiled out (NO_LOG=1),
# which has to build and pass or the day somebody profiles it is the day it
# is found not to (the rule of 2026-12-15). A check that reads a warning
# says SKIP there rather than failing.
test-nolog:
	@$(MAKE) test BUILD_DIR=$(NOLOG_BUILD_DIR) NO_LOG=1
	@./tool/arm-receipt pass test-nolog

# THE ONE PARSER OF BYTES SOMEBODY ELSE CHOSE, fuzzed. scan_caps() reads
# whatever the terminal answered, and a terminal may answer anything;
# everything else this library parses is its own widget tree. section 8.605.
#
# OUT OF `check`, for two reasons that are both disqualifying on their own.
# It needs CLANG -- libFuzzer is a clang runtime and the gate builds with
# g++ -- and it is time-bounded rather than finite, so it has no pass to
# report. FUZZ_SECONDS is the bound and it is the whole termination
# condition: libFuzzer stops itself, and -rss_limit_mb stops it sooner if
# it grows. Nothing here loops or spawns.
#
# -fno-sanitize-recover=undefined, WITHOUT WHICH THIS TARGET REPORTS
# SUCCESS OVER A FINDING. UBSan recovers by default: it prints the
# diagnostic and the program carries on, so libFuzzer never sees a crash,
# never minimises the input, never writes an artifact, and exits 0. The
# finding becomes a line of text in the middle of a log nobody reads.
# Measured on a deliberately broken decoder: the recovering build exits 0
# on an input that overflows an int, and the aborting build exits 1 and
# saves the input. ASan already aborts; this is the UBSan half. 8.607.
#
# The corpus is COPIED into the build directory first, because libFuzzer
# writes every input it discovers back into the directory it is given and a
# run adds hundreds. The tree's copy stays the 19 named seeds.
FUZZ_CXX      ?= clang++
FUZZ_SECONDS  ?= 60
FUZZ_BUILD_DIR ?= build-fuzz
FUZZ_BIN       = $(FUZZ_BUILD_DIR)/caps_fuzz
# What the parser's harness is linked with. Named once, because fuzz-check
# links the same list: shared_pixels.cpp was missing from it for a day after
# term_caps.cpp came to need it, and a check that only compiled said nothing.
FUZZ_CAPS_LINKS = src/backend/ansi/term_caps.cpp src/backend/ansi/shared_pixels.cpp
fuzz:
	@command -v $(FUZZ_CXX) >/dev/null 2>&1 || \
		{ echo "fuzz: $(FUZZ_CXX) is not installed; this target needs clang" >&2; exit 1; }
	@mkdir -p $(FUZZ_BUILD_DIR)/corpus $(FUZZ_BUILD_DIR)/artifacts
	@cp tool/fuzz/corpus/* $(FUZZ_BUILD_DIR)/corpus/
	@$(FUZZ_CXX) -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=undefined \
		-fno-omit-frame-pointer -std=gnu++17 -fPIC \
		-I src/backend/ansi -I include \
		$(shell pkg-config --cflags Qt6Core Qt6Gui) \
		-o $(FUZZ_BIN) tool/fuzz/caps_fuzz.cpp $(FUZZ_CAPS_LINKS) \
		$(shell pkg-config --libs Qt6Core Qt6Gui)
	@echo "fuzz: $(FUZZ_SECONDS)s over $$(ls tool/fuzz/corpus | wc -l) seed(s)"
	@ASAN_OPTIONS=detect_leaks=1 QT_QPA_PLATFORM=offscreen $(FUZZ_BIN) \
		$(FUZZ_BUILD_DIR)/corpus -max_total_time=$(FUZZ_SECONDS) \
		-rss_limit_mb=2048 -max_len=4096 -print_final_stats=1 \
		-artifact_prefix=$(FUZZ_BUILD_DIR)/artifacts/
	@./tool/arm-receipt pass fuzz

# THE OTHER TRUST BOUNDARY, and the larger one: everything a terminal sends
# while the program runs rather than the probe replies it sends at startup.
# section 8.606.
#
# TWO DIFFERENCES FROM `fuzz` ABOVE, both forced by the target rather than
# chosen. The decoder has no pure slice -- parse_csi() is a const member
# reading pending_ -- so the harness drives a real AnsiBackend over a pipe
# on fd 0, which is the suite's own Feeder arrangement and costs nothing at
# construction because the capability probe is gated on `raw_ok_ &&
# tty_out_` and a pipe is neither. And ansi_backend.cpp is compiled INTO
# the harness rather than linked from the archive, because libFuzzer steers
# by coverage and an archive built by g++ carries none: linked that way the
# same harness reported 23 instrumented edges instead of 10072, and was
# running an undirected random walk while looking identical from outside.
#
# detect_leaks=0, which is a real limitation and not a convenience. Qt's
# own singletons are not torn down between libFuzzer iterations, so the
# leak checker reports them rather than the decoder's; ASan's other checks
# and all of UBSan are unaffected. A leak in this path would have to be
# found another way.
FUZZ_INPUT_BIN = $(FUZZ_BUILD_DIR)/input_fuzz
fuzz-input:
	@command -v $(FUZZ_CXX) >/dev/null 2>&1 || \
		{ echo "fuzz-input: $(FUZZ_CXX) is not installed; this target needs clang" >&2; exit 1; }
	@mkdir -p $(FUZZ_BUILD_DIR)/corpus-input $(FUZZ_BUILD_DIR)/artifacts
	@cp tool/fuzz/corpus-input/* $(FUZZ_BUILD_DIR)/corpus-input/
	@$(FUZZ_CXX) -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=undefined \
		-fno-omit-frame-pointer -std=gnu++17 -fPIC \
		-I src/backend/ansi -I src -I include \
		-DQT_NO_DEBUG -DQTTY_VERSION_STRING='"$(VERSION)"' \
		$(shell pkg-config --cflags Qt6Widgets Qt6Gui Qt6Core Qt6DBus) \
		-o $(FUZZ_INPUT_BIN) tool/fuzz/input_fuzz.cpp \
		src/backend/ansi/ansi_backend.cpp src/backend/ansi/term_caps.cpp \
		-L$(CURDIR)/$(BUILD_DIR)/lib -lqtty \
		$(shell pkg-config --libs Qt6Widgets Qt6Gui Qt6Core Qt6DBus) -lutil
	@echo "fuzz-input: $(FUZZ_SECONDS)s over $$(ls tool/fuzz/corpus-input | wc -l) seed(s)"
	@ASAN_OPTIONS=detect_leaks=0 QT_QPA_PLATFORM=offscreen $(FUZZ_INPUT_BIN) \
		$(FUZZ_BUILD_DIR)/corpus-input -max_total_time=$(FUZZ_SECONDS) \
		-rss_limit_mb=2048 -max_len=4096 -print_final_stats=1 \
		-artifact_prefix=$(FUZZ_BUILD_DIR)/artifacts/
	@./tool/arm-receipt pass fuzz-input

# What `make install` actually lays down, and what `make uninstall` takes back.
# Neither had ever been run by anything: a packaging target is exactly the kind
# that is exercised once by hand and then not again until it matters.
#
# The expected list is NAMED while the install rule GLOBS, and that polarity is
# deliberate. `install` copies `include/qtty/*.h`, so a new public header ships
# the moment it exists; naming them here means that becomes a failure to be
# waved through deliberately rather than a thing that happened.
#
# Everything happens under $(BUILD_DIR)/stage, which this target creates and
# removes -- a DESTDIR is the one variable in a packaging rule that must never
# be allowed to be empty, and the guard below is why.
INSTALLED_HEADERS = application.h \
	                  audio.h \
	                  backend.h \
	                  cell.h \
	                  color.h \
	                  delegate.h \
	                  drag.h \
	                  graphics.h \
	                  grid.h \
	                  keyboard.h \
	                  notify.h \
	                  null_backend.h \
	                  overlay.h \
	                  paint.h \
	                  qapplication_beep.h \
	                  qapplication_state.h \
	                  qscreen_geometry.h \
	                  qt_caller.h \
	                  qwidget_setstyle.h \
	                  qpainter_drawglyphrun.h \
	                  qdrag_exec.h \
	                  qfontdatabase_systemfont.h \
	                  qsystemtrayicon_show.h \
	                  qtty.h \
	                  raster_widget.h \
	                  runtime.h \
	                  testing.h \
	                  tray.h \
	                  theme.h \
	                  unmodified.h \
	                  version.h \
	                  windows.h

INSTALLED_FILES = usr/bin/qtty-inspect usr/bin/qtty-replay usr/lib/libqtty.a \
                  usr/lib/pkgconfig/qtty.pc \
                  usr/bin/qtty-run usr/lib/qtty/qtty-preload-qt$(QT_MAJOR).so \
                  $(patsubst %,usr/include/qtty/%,$(INSTALLED_HEADERS))

# All that `install` builds is built before it: under `check -j` the make in
# here and the one around it wrote tool/tray's main.o at the same time.
test-install: $(LIB) tools example $(PRELOAD)
	@test -n "$(strip $(BUILD_DIR))" || { \
		echo "test-install: BUILD_DIR is empty, refusing to stage" >&2; exit 1; \
	}
	@# A DRY RUN OF THIS PRINTED A FALSE VERDICT, which is why the guard
	@# below exists. make executes a recipe line holding $(MAKE) even under
	@# -n, and the SUB-make inherits -n as well -- so the install produced
	@# nothing, the verification loop on this same continued line measured
	@# the absence, and `make -n test-install` announced that the packaging
	@# rules do not agree with the file list. They do. It removed the
	@# staging tree on the way, too.
	@# project.md 8.705.
	@case "$(firstword $(MAKEFLAGS))" in -*) ;; *[ntq]*) \
		echo "test-install: -n, -t and -q cannot run this -- the sub-make"; \
		echo "              below would dry-run too, produce nothing, and the"; \
		echo "              check after it would report a failure that is not"; \
		echo "              there. project.md 8.705."; \
		exit 0 ;; esac; \
	stage="$(BUILD_DIR)/stage"; \
	rm -rf "$$stage"; \
	$(MAKE) --no-print-directory install DESTDIR="$$PWD/$$stage" PREFIX=/usr \
		> /dev/null || exit 1; \
	missing=0; \
	for f in $(INSTALLED_FILES); do \
		[ -s "$$stage/$$f" ] || { echo "    missing or empty: $$f"; missing=1; }; \
	done; \
	for f in usr/bin/qtty-inspect usr/bin/qtty-replay usr/bin/qtty-run; do \
		[ -x "$$stage/$$f" ] || { echo "    not executable: $$f"; missing=1; }; \
	done; \
	for f in $$(cd "$$stage" && find . -type f | sed 's|^\./||'); do \
		case " $(INSTALLED_FILES) " in \
		*" $$f "*) ;; \
		*) echo "    installed but not named in the list: $$f"; missing=1;; \
		esac; \
	done; \
	$(MAKE) --no-print-directory probe-install || missing=1; \
	$(MAKE) --no-print-directory uninstall DESTDIR="$$PWD/$$stage" PREFIX=/usr \
		> /dev/null || exit 1; \
	left=$$(cd "$$stage" && find . -type f | wc -l); \
	[ "$$left" -eq 0 ] || { \
		echo "    uninstall left $$left file(s) behind:"; \
		(cd "$$stage" && find . -type f) ; missing=1; \
	}; \
	rm -rf "$$stage"; \
	[ "$$missing" -eq 0 ] || { \
		echo "test-install: the packaging rules do not agree with the list" >&2; \
		exit 1; \
	}; \
	echo "test-install: $(words $(INSTALLED_FILES)) file(s) installed and removed"

# AN ADOPTER COMPILED AGAINST AN INSTALL, which test-install did not do for
# its whole life. It pinned the installed file SET from both sides and never
# compiled a line against it, and those are different claims: a correct set of
# files is not a working library. A wrong `Libs:`, a missing `Requires:`, a
# header needing one of its siblings included first -- each blocks every
# adopter and none of them moves a file, so every one was invisible here.
#
# project.md 0e records a consumer built against the library by hand on
# 2026-09-05. This is that act with a status nobody has to remember to read.
#
# ITS OWN PREFIX INSTALL rather than the staged one above, and the reason is
# measured rather than stylistic. test-install stages with PREFIX=/usr because
# that is the path it is checking, so the .pc inside it says prefix=/usr and
# cannot be compiled against where it lies. Both of pkg-config's ways to
# relocate one are wrong for a chain that has `Requires:`:
#
#   --define-variable=prefix=DIR   sets prefix for EVERY package in the
#                                  chain, so Qt6Widgets loses its own and
#                                  <QColor> stops being findable
#   --define-prefix                guesses per package from the .pc's path by
#                                  stripping /lib/pkgconfig -- right for
#                                  qtty, and for Qt's .pc in
#                                  /usr/lib/<triplet>/pkgconfig it guesses
#                                  prefix=/usr/lib and hands out
#                                  -I/usr/lib/include/...
#
# So this installs with PREFIX set to a directory of its own, which is what a
# `--prefix=$$HOME/opt` build does and needs no override at all.
#
# SKIPPED rather than failed where the compiler or pkg-config is absent, the
# way the tray and screen gates are -- and the skip is PRINTED, because an
# optional step that vanishes silently is indistinguishable from one that ran.
# Does setup() keep the application's own style as GridStyle's proxy base?
#
# design.md section 12 promises it does, 8.380 fixed it where a hardwired
# Fusion had been, and NOTHING IN THE SUITE CAN HOLD IT: setup() runs once per
# process and test/main.cpp has already called it, so a style chosen BEFORE
# setup is out of reach in process. That is why this is a binary of its own,
# as tool/install-probe.cpp and tool/screen-probe.cpp are.
#
# The probe carries its own control and it is about DISCRIMINATION rather than
# about firing: a style key equal to the fallback would read correct however
# the code behaved, so it takes a key that is not, and SKIPS rather than
# passing when the Qt it was built against offers none. Seen to fail with the
# fix reverted -- "windows was replaced by fusion", exit 1 -- and the revert
# had to be RELINKED to show it, the probe taking libqtty.a statically.
probe-style: $(LIB)
	@if ! command -v pkg-config >/dev/null 2>&1 \
	   || ! command -v $(CXX) >/dev/null 2>&1 \
	   || ! pkg-config --exists Qt6Widgets; then \
		echo "probe-style: SKIPPED -- pkg-config, $(CXX) or Qt6Widgets is absent,"; \
		echo "             so the proxy base was not measured"; \
		exit 0; \
	fi; \
	out=$(BUILD_DIR)/style-probe; \
	$(CXX) -Os -std=c++17 -o "$$out" tool/style-probe.cpp -I include \
		$$(pkg-config --cflags Qt6Widgets) -L $(BUILD_DIR)/lib -lqtty \
		$$(pkg-config --libs Qt6Widgets) -lutil \
		2> $(BUILD_DIR)/style-probe.cc || { \
		echo "probe-style: the probe did not compile:" >&2; \
		head -20 $(BUILD_DIR)/style-probe.cc >&2; exit 1; \
	}; \
	said=$$(QT_QPA_PLATFORM=offscreen timeout 60 "$$out" 2>&1); rc=$$?; \
	echo "$$said" | sed 's/^/    /'; \
	rm -f "$$out" $(BUILD_DIR)/style-probe.cc; \
	[ "$$rc" -eq 0 ] || { \
		echo "probe-style: setup() did not keep the application's own style" >&2; \
		exit 1; \
	}; \
	echo "probe-style: setup() keeps the application's style as the proxy base"

# The same false verdict, guarded the same way: under -n the sub-make
# installs nothing into the temporary prefix and the probe then reports
# "pkg-config could not answer for the install", which it can.
# project.md 8.705.
probe-install:
	@case "$(firstword $(MAKEFLAGS))" in -*) ;; *[ntq]*) \
		echo "probe-install: -n, -t and -q cannot run this -- the sub-make"; \
		echo "               below would dry-run too, produce nothing, and the"; \
		echo "               check after it would report a failure that is not"; \
		echo "               there. project.md 8.705."; \
		exit 0 ;; esac; \
	test -n "$(strip $(BUILD_DIR))" || { \
		echo "probe-install: BUILD_DIR is empty, refusing to install" >&2; \
		exit 1; \
	}; \
	if ! command -v pkg-config >/dev/null 2>&1 \
	   || ! command -v $(CXX) >/dev/null 2>&1; then \
		echo "    probe: SKIPPED -- pkg-config or $(CXX) is absent, so"; \
		echo "           nothing was compiled against an install"; \
		exit 0; \
	fi; \
	pre="$(BUILD_DIR)/probe-prefix"; \
	rm -rf "$$pre"; \
	$(MAKE) --no-print-directory install PREFIX="$$PWD/$$pre" > /dev/null \
		|| { echo "    probe: the install into a prefix of its own failed" >&2; \
		     exit 1; }; \
	flags=$$(PKG_CONFIG_PATH="$$pre/lib/pkgconfig" pkg-config \
		--cflags --libs qtty) || { \
		echo "    probe: pkg-config could not answer for the install" >&2; \
		rm -rf "$$pre"; exit 1; \
	}; \
	rc=0; \
	$(CXX) -Os -std=c++17 -o "$$pre/install-probe" tool/install-probe.cpp \
		$$flags 2> "$(BUILD_DIR)/install-probe.cc" || { \
		echo "    probe: an adopter cannot COMPILE against the install:" >&2; \
		head -20 "$(BUILD_DIR)/install-probe.cc" >&2; rc=1; \
	}; \
	if [ "$$rc" -eq 0 ]; then \
		said=$$(QT_QPA_PLATFORM=offscreen timeout 60 "$$pre/install-probe" \
			2> "$(BUILD_DIR)/install-probe.err") || { \
			echo "    probe: an adopter cannot RUN against the install:" >&2; \
			echo "$$said" >&2; \
			cat "$(BUILD_DIR)/install-probe.err" >&2; rc=1; \
		}; \
		case "$$said" in \
		*"rendered ["*"INSTALLED"*) [ "$$rc" -ne 0 ] || echo "    probe: $$said";; \
		*) echo "    probe: it ran and drew nothing recognisable:" >&2; \
		   echo "$$said" >&2; rc=1;; \
		esac; \
	fi; \
	rm -rf "$$pre" "$(BUILD_DIR)/install-probe.cc" \
		"$(BUILD_DIR)/install-probe.err"; \
	exit $$rc

# The four tools and the example, run rather than merely built. Until this
# target the only thing holding them to anything was the compiler: a tool that
# aborted at startup would have shipped, and the example -- which exists to
# show one view codebase serving both targets -- was never once seen to draw.
#
# `make install` puts TWO of them in $$(PREFIX)/bin, qtty-inspect and
# qtty-replay, which `INSTALLED_FILES` names and `test-install` pins from both
# sides: every named file must arrive, and nothing unnamed may. So the set is
# deliberate rather than an omission -- qtty-negotiate and the example are
# built and exercised here without shipping. This comment said "all four" for
# a long time, which was wrong about a fact the gate two targets down was
# already enforcing.
#
# Each assertion is on what the thing is FOR rather than on its exit status: a
# program that prints nothing and exits 0 satisfies a status check, which is
# this document's oldest complaint about gates.
#
# `--version` is checked against the VERSION file, which `version-check` cannot
# do: that target holds VERSION, qtty.pri and version.h to each other, and this
# is the only thing that asks the SHIPPED BINARY what it thinks it is.
#
# `--probes` down a pipe must not send the query. AnsiBackend states the rule --
# "down a pipe there is nobody to answer, and the query would be written into
# whatever is reading" -- and this tool was breaking it, so `--probes >
# report.txt` filled the report with control bytes and then waited 200 ms for
# an answer that cannot come.
#
# The replay snapshot arm asserts BOTH halves of why that command exists: a
# selection must change the snapshot, and must NOT change the text frame.
# `frame` prints glyphs, so `ctrl a` -- and `click`, and `key Tab` -- leave it
# byte-identical, which is a bug report missing the very state it was made to
# show. The suite hit the same thing and answered it the same way.
#
# The example needs a terminal, so it gets a pseudo-terminal from `script` and
# a Ctrl-D to leave by. Skipped with a note where `script` is absent, the way
# the hostile theme and the xcb arm are.
#
# The Ctrl-D is sent SIX TIMES, and that is not superstition. The first
# version of this hung `make check`, which turned out to be a real defect --
# collect_caps() read the terminal's replies and dropped everything else in the
# buffer, so a keystroke arriving before the program had drawn was one nobody
# saw. That is fixed.
#
# The repetition was then tried at ONE, on the theory that the fix made it
# unnecessary, and the theory was wrong: the fix keeps the bytes that arrive
# BEFORE the first ESC, and a byte `script` forwards midway through the reply
# window still falls in the gap the fix deliberately does not close. Sabotaging
# the retention left this arm green, which is what said so -- three passing
# runs at one Ctrl-D were luck, not evidence.
#
# So six, and the comment says which of the two reasons each is for: one lands
# before the window and one after it, and the arm no longer depends on which.
#
# The timeout is the part that is not optional. A gate that can hang is worse
# than no gate: it does not fail, it stops, and `make check` waits for it.
#
# The escape-sequence count in the stdout-only case is pinned rather than
# bounded, so a sequence ARRIVING is caught as well as one going somewhere it
# should not -- which is what it caught. It went 13 -> 15 when the title
# emitter added the XTWINOPS push and pop to the enter and leave strings
# (section 8.42), and both are correct and balanced: `22;2t` in, `23;2t` out.
# The number is updated with the change rather than loosened to stop noticing.
#
# 15 -> 16 when the caret gained a shape (section 8.241): kLeave ends with
# DECSCUSR's `0 q`, which puts the user's configured cursor back the way
# `23;2t` puts their title back. This one is deliberately NOT balanced -- the
# reset is on the way out with nothing on the way in, because qtty asks for a
# shape per frame through set_cursor() rather than once at startup, and there
# is no shape to establish on entry. Measured rather than reasoned: the
# sixteen are kEnter's seven and kLeave's nine, and the sixteenth is the
# `0 q`, read off the capture with `sed 's/\x1b/\n<ESC>/g'`.
#
# 16 -> 17 when kLeave gained `?2026l` (section 8.513): synchronised output
# is opened at the head of a frame and closed at its tail, and nothing closed
# it if the process stopped between the two halves reaching the terminal.
# Unbalanced in the same way and for the same reason as `0 q` -- the mode is
# asked for per frame rather than once at startup, so there is nothing to
# establish on entry and only a reset owed on the way out. Seventeen is
# kEnter's seven and kLeave's ten.
#
# THE GATE CAUGHT IT, which is what a pinned number is for: the fix was
# correct and the count moved, and a bounded check would have said nothing.
# Updated here rather than loosened, which is this comment's own rule.
#
# And a comment cannot go INSIDE the recipe below, which is why this one is
# here. The whole recipe is one shell command joined by backslashes, so a
# `#` line in the middle comments out the join: everything after it became a
# SECOND shell, `fail` was unset in it, and the target failed with
# "[: Illegal number:" while every check it prints said ok.
# The tray gate runs HERE as well as in test-tray, which is why it is not
# grouped with test-screen and test-negotiate. Those two sit outside `check`
# because they start terminals under a virtual display and take a minute;
# the tray check was outside for a different reason -- it needs a session bus
# -- and dbus-run-session supplies one hermetically. Measured at 0.25 s wall
# for the bus and the check together, which is `check`'s own order of
# magnitude rather than a minute, so the cost argument does not reach it.
#
# The no-bus control comes first and is the point: a gate that cannot refuse
# a run which measured nothing is not a gate. It asserts the check FAILS
# against a nonexistent bus address before believing the run that passes.
#
# dbus-run-session tears its bus down when the command exits, and a run of
# this target was checked afterwards for a young orphan and left none. What
# it cannot survive is being KILLED rather than signalled -- see
# running-code.md on that class -- so a leaked `dbus-daemon --session` after
# an interrupted gate is this line's doing and worth sweeping for.
#
# The tally is derived rather than written: it said "3 of 4" as a literal,
# which cannot be wrong about a tool set that has changed and cannot be
# right about one that has.
test-tools: tools example
	@: 'STDIN IS /dev/null FOR THE WHOLE RECIPE, not the terminal it was' ; \
	: 'typed in. timeout(1) puts each tool in a process group of its own,' ; \
	: 'so a tool or a script(1) that takes a terminal on stdin is stopped' ; \
	: 'by SIGTTOU and sits there until the timeout: run from tmux,' ; \
	: 'qtty-negotiate "no longer ran with no arguments" and script recorded' ; \
	: 'nothing. Every check here was written in, and passes in, a session' ; \
	: 'whose stdin is not a terminal; this makes every run that session.' ; \
	exec < /dev/null; \
	fail=0; \
	out=$$(timeout $(TEST_TIMEOUT) $(INSPECT) < /dev/null 2>/dev/null); \
	case "$$out" in \
	*"widget tree"*aligned*"Enable telemetry"*) echo "    inspect: ok";; \
	*) echo "    inspect: FAILED -- it did not dump a tree"; fail=1;; \
	esac; \
	btn_row=$$(printf '%s\n' "$$out" | awk '/^  QPushButton/ { \
		split($$0, f, ","); split(f[2], g, " "); print g[1]; exit }'); \
	ok_row=$$(printf '%s\n' "$$out" | awk '/^rendering:/ { r = NR + 1; next } \
		r && /<OK>/ { print NR - r; exit }'); \
	if [ -n "$$btn_row" ] && [ "$$btn_row" = "$$ok_row" ]; then \
		echo "    inspect: the reported row is the row it draws on ($$btn_row)"; \
	else \
		echo "    inspect: FAILED -- a button reports row '$$btn_row' and" \
		     "<OK> is drawn on row '$$ok_row'"; fail=1; \
	fi; \
	out=$$(printf 'text hi\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	case "$$out" in \
	*"--- frame 0 ---"*hi*) echo "    replay: ok";; \
	*) echo "    replay: FAILED -- a script produced no frame"; fail=1;; \
	esac; \
	plain=$$(printf 'text hi\nsnapshot\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	picked=$$(printf 'text hi\nctrl a\nsnapshot\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	flat=$$(printf 'text hi\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	flatpicked=$$(printf 'text hi\nctrl a\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	if [ "$$plain" != "$$picked" ] && [ "$$flat" = "$$flatpicked" ]; then \
		echo "    replay snapshot: ok"; \
	else \
		echo "    replay snapshot: FAILED -- a selection must change the"; \
		echo "                     snapshot and must not change the frame"; \
		fail=1; \
	fi; \
	out=$$(timeout $(TEST_TIMEOUT) $(NEGOTIATE) < /dev/null 2>/dev/null); \
	case "$$out" in \
	*graphics*Halfblocks*"bracketed paste"*no*) echo "    negotiate: ok";; \
	*) echo "    negotiate: FAILED -- a pipe was not reported as a pipe"; fail=1;; \
	esac; \
	out=$$(timeout $(TEST_TIMEOUT) $(NEGOTIATE) --version 2>/dev/null); \
	case "$$out" in \
	*"$(VERSION)"*) echo "    negotiate --version: ok";; \
	*) echo "    negotiate --version: FAILED -- the binary does not say $(VERSION)"; \
	   fail=1;; \
	esac; \
	hv=0; \
	: 'FOUR, not three. qtty-tray-check had no option check at all -- it' ; \
	: 'scanned for --require-bus and ignored everything else, so the typo' ; \
	: '`--requre-bus` left the guard off and the run reported SKIP and' ; \
	: 'exited 0. That is the vacuous pass the flag exists to prevent,' ; \
	: 'reachable by misspelling the flag. It answers --help and --version' ; \
	: 'now and refuses the rest, so it belongs in this loop with its' ; \
	: 'siblings -- and all three checks below work without a session bus,' ; \
	: 'which is why they are here and not in test-tray.' ; \
	for prog in $(INSPECT) $(REPLAY) $(NEGOTIATE) $(TRAY_CHECK); do \
		out=$$(timeout $(TEST_TIMEOUT) $$prog --help 2>/dev/null); \
		case "$$out" in \
		*usage:*) ;; \
		*) echo "    $$(basename $$prog) --help: FAILED -- it printed no"; \
		   echo "             usage, so the flag was ignored and the tool"; \
		   echo "             did its ordinary work instead"; \
		   fail=1; hv=1;; \
		esac; \
		out=$$(timeout $(TEST_TIMEOUT) $$prog --version 2>/dev/null); \
		case "$$out" in \
		*"$(VERSION)"*) ;; \
		*) echo "    $$(basename $$prog) --version: FAILED -- it does not"; \
		   echo "             say $(VERSION)"; fail=1; hv=1;; \
		esac; \
		out=$$(timeout $(TEST_TIMEOUT) $$prog --not-an-option 2>&1); \
		rc=$$?; \
		case "$$rc:$$out" in \
		0:*) echo "    $$(basename $$prog): FAILED -- an unknown option was"; \
		     echo "             ignored and it worked anyway, so a typo for a"; \
		     echo "             real flag reads as the flag being off"; \
		     fail=1; hv=1;; \
		*--not-an-option*) ;; \
		*) echo "    $$(basename $$prog): FAILED -- it refused an unknown"; \
		   echo "             option without naming it"; fail=1; hv=1;; \
		esac; \
	done; \
	[ "$$hv" -eq 0 ] && \
		echo "    --help, --version and unknown options: ok on all four"; \
	out=$$(timeout $(TEST_TIMEOUT) $(REPLAY) --help 2>/dev/null); \
	miss=""; \
	for k in escape menu f6 f10; do \
		case "$$out" in *" $$k "*|*" $$k") ;; *) miss="$$miss $$k";; esac; \
	done; \
	case "$$out" in *ctrl+pagedown*) ;; *) miss="$$miss modifiers";; esac; \
	if [ -n "$$miss" ]; then \
		echo "    replay --help: FAILED -- the script cannot send:$$miss,"; \
		echo "             so a bug report about those keys cannot be"; \
		echo "             reproduced with it"; fail=1; \
	else \
		echo "    replay key vocabulary: ok (modifiers and the named keys)"; \
	fi; \
	\
	: '-- A SCRIPT IT COULD NOT CARRY OUT MUST NOT EXIT 0. This tool exists' ; \
	: 'so that a bug report is reproducible, and every one of the cases' ; \
	: 'below used to print a note at most and report success: an unreadable' ; \
	: 'file printed NOTHING at all, an unknown command printed a line and' ; \
	: 'exited 0, and `key zzzznotakey` drove an empty event -- no key, no' ; \
	: 'text, nothing at all -- so the frames were not the script that was' ; \
	: 'meant. The tool already refused an unknown OPTION with exit 2; this' ; \
	: 'carries that argument to the script it is given.' ; \
	bad=0; \
	for case in 'missing-file' 'a-directory' 'unknown-command' \
	            'unknown-key' 'ctrl-a-digit' 'empty'; do \
		case "$$case" in \
		missing-file)    timeout $(TEST_TIMEOUT) $(REPLAY) \
		                   $(BUILD_DIR)/no-such-replay-script >/dev/null 2>&1;; \
		a-directory)     timeout $(TEST_TIMEOUT) $(REPLAY) $(BUILD_DIR) \
		                   >/dev/null 2>&1;; \
		unknown-command) printf 'frobnicate 3\n' | timeout $(TEST_TIMEOUT) \
		                   $(REPLAY) >/dev/null 2>&1;; \
		unknown-key)     printf 'key zzzznotakey\n' | timeout $(TEST_TIMEOUT) \
		                   $(REPLAY) >/dev/null 2>&1;; \
		ctrl-a-digit)    printf 'ctrl 9\n' | timeout $(TEST_TIMEOUT) \
		                   $(REPLAY) >/dev/null 2>&1;; \
		empty)           printf '# only a comment\n' | timeout \
		                   $(TEST_TIMEOUT) $(REPLAY) >/dev/null 2>&1;; \
		esac; \
		if [ $$? -eq 0 ]; then \
			echo "    replay: FAILED -- $$case exited 0, so a script it"; \
			echo "             could not carry out reads as one it did"; \
			bad=1; fail=1; \
		fi; \
	done; \
	: 'And the control: a script it CAN carry out still exits 0, or the' ; \
	: 'six above are satisfied by a tool that refuses everything.' ; \
	printf 'key tab\nframe\n' | timeout $(TEST_TIMEOUT) $(REPLAY) \
		>/dev/null 2>&1 || { \
		echo "    replay: FAILED -- a script it CAN carry out did not exit 0"; \
		bad=1; fail=1; \
	}; \
	[ "$$bad" -eq 0 ] && \
		echo "    replay refuses what it cannot do: ok (6 cases and a control)"; \
	: 'A LINE IT KNOWS WITH SOMETHING IN IT IT DOES NOT, which did something' ; \
	: 'else and exited 0: `resize abc 5` was a terminal of one column, `focus' ; \
	: 'maybe` took the focus away, `key foo+a` typed an a.' ; \
	taken=""; \
	for line in 'key foo+a' 'click x y' 'click 3' 'wheel 5 5 abc' \
	            'drag 1 1 2 b' 'focus maybe' 'conventions maybe' \
	            'resize abc 5' 'resize 0 5' 'ctrl ab' 'frame 3'; do \
		printf '%s\nframe\n' "$$line" | timeout $(TEST_TIMEOUT) $(REPLAY) \
			>/dev/null 2>&1; \
		[ $$? -eq 2 ] || taken="$$taken '$$line'"; \
	done; \
	timeout $(TEST_TIMEOUT) $(REPLAY) VERSION VERSION 2>&1 >/dev/null \
		| grep -q 'one script' || taken="$$taken 'two scripts'"; \
	if [ -n "$$taken" ]; then \
		echo "    replay: FAILED -- it took$$taken for something else"; fail=1; \
	else \
		echo "    replay refuses a word it does not know: ok (11 lines and a" \
		     "second script)"; \
	fi; \
	out=$$(printf 'key shift+a\nkey space\nkey b\n  text   c\nclick  3 4\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	rc=$$?; \
	case "$$rc:$$out" in \
	0:*'[A b  c '*) echo "    replay types what a terminal would send: ok";; \
	*) echo "    replay: FAILED -- Shift, the space bar or the spaces of a"; \
	   echo "             line were lost (exit $$rc)"; fail=1;; \
	esac; \
	\
	: '-- A SCREEN OF SOMEBODY ELSE, which is what both installed tools' ; \
	: 'are for and neither could be shown: the window a Designer file' ; \
	: 'describes, laid out, audited, and driven -- into a menu that runs' ; \
	: 'a loop of its own, which a script used to stop in for good.' ; \
	form=$$(timeout $(TEST_TIMEOUT) $(INSPECT) --audit --size 40x8 \
		test/form.ui 2>&1); \
	menu=$$(printf 'key tab\nkey tab\nkey menu\nframe\nkey up\nkey return\nframe\n' \
		| timeout 30 $(REPLAY) --ui test/form.ui 2>&1); \
	case "$$form" in \
	*"built without Qt UI Tools"*) \
		echo "    a .ui file: SKIPPED -- this build has no Qt UI Tools";; \
	*"Keep me signed in"*"audit: "*) \
		echo "    inspect shows and audits a .ui file: ok"; \
		case "$$menu" in \
		*"Step down"*"frame 1"*8079*) \
			echo "    replay drives one, through a menu run with exec(): ok";; \
		*) echo "    replay: FAILED -- it did not step the spin box of"; \
		   echo "            test/form.ui through its context menu"; fail=1;; \
		esac;; \
	*) echo "    inspect: FAILED -- it did not show test/form.ui"; fail=1;; \
	esac; \
	\
	: '-- AND A FILE THAT CANNOT BE LOADED IS REFUSED. These share' ; \
	: 'the idiom `if (argv[i][0] != -) continue;`, which is right in' ; \
	: 'qtty-replay where a positional IS the script and a silent ignore in' ; \
	: 'the other two, whose usage lines show no positional at all: they did' ; \
	: 'their ordinary work on their built-in subject and exited 0.' ; \
	pos=0; \
	for prog in $(INSPECT) $(NEGOTIATE); do \
		timeout $(TEST_TIMEOUT) $$prog a-file-it-cannot-take >/dev/null 2>&1; \
		if [ $$? -eq 0 ]; then \
			echo "    $$(basename $$prog): FAILED -- a positional argument was"; \
			echo "             ignored and it worked anyway, so asking it for a"; \
			echo "             file reads as having been given one"; \
			pos=1; fail=1; \
		fi; \
		: 'The control: with no positional it must still work, or the' ; \
		: 'refusal above is satisfied by a program that refuses always.' ; \
		timeout $(TEST_TIMEOUT) $$prog >/dev/null 2>&1 || { \
			echo "    $$(basename $$prog): FAILED -- it no longer runs with no"; \
			echo "             arguments at all"; pos=1; fail=1; \
		}; \
	done; \
	[ "$$pos" -eq 0 ] && \
		echo "    inspect and negotiate refuse a file they cannot take: ok"; \
	\
	: '-- AND THE TYPO THAT MATTERS MOST. --require-bus is what stops the' ; \
	: 'tray gate reporting success having measured nothing, so a' ; \
	: 'misspelling of it must not read as the flag being absent.' ; \
	timeout $(TEST_TIMEOUT) $(TRAY_CHECK) --requre-bus >/dev/null 2>&1; \
	if [ $$? -eq 0 ]; then \
		echo "    qtty-tray-check: FAILED -- a misspelled --require-bus was"; \
		echo "             ignored, so the flag that prevents a vacuous pass"; \
		echo "             can be switched off by a typo"; fail=1; \
	else \
		: 'The control: the flag SPELLED RIGHT must still do its job, which' ; \
		: 'without a bus is to fail rather than skip. Without this, the' ; \
		: 'refusal above is satisfied by a tool that refuses the real flag' ; \
		: 'too.' ; \
		timeout $(TEST_TIMEOUT) $(TRAY_CHECK) --require-bus >/dev/null 2>&1; \
		case $$? in \
		0) echo "    qtty-tray-check: FAILED -- --require-bus spelled right"; \
		   echo "             reported success with no bus supplied"; \
		   fail=1;; \
		2) echo "    qtty-tray-check: FAILED -- --require-bus spelled right"; \
		   echo "             was refused as an unknown argument"; fail=1;; \
		*) echo "    tray-check tells a typo from the flag: ok (and a control)";; \
		esac; \
	fi; \
	on=$$(printf 'conventions on\nkey down\nsnapshot\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	off=$$(printf 'key down\nsnapshot\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	if [ "$$on" = "$$off" ]; then \
		echo "    replay conventions: FAILED -- turning them on changed"; \
		echo "             nothing, so a report about the opt-in keys"; \
		echo "             still cannot be reproduced with this tool"; \
		fail=1; \
	else \
		echo "    replay conventions: ok (on and off differ)"; \
	fi; \
	miss=""; \
	out=$$(printf 'key alt+f\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	case "$$out" in *"Clear the field"*) ;; *) miss="$$miss alt+letter";; esac; \
	out=$$(printf 'conventions on\ntext zz\nkey tab\nkey return\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	case "$$out" in *zz*) ;; *) miss="$$miss enter-on-button";; esac; \
	out=$$(printf 'conventions on\nkey ctrl+pagedown\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	case "$$out" in *"second page"*) ;; *) miss="$$miss ctrl+pagedown";; esac; \
	out=$$(printf 'conventions on\nwindow\nkey f6\nframe\n' \
		| timeout $(TEST_TIMEOUT) $(REPLAY) 2>/dev/null); \
	case "$$out" in *"in the second"*) ;; *) miss="$$miss f6";; esac; \
	if [ -n "$$miss" ]; then \
		echo "    replay sample: FAILED -- the sample gives nothing to aim"; \
		echo "             these at:$$miss, so a report about them cannot"; \
		echo "             be reproduced"; fail=1; \
	else \
		echo "    replay sample: ok (menu, button, tabs and a second window)"; \
	fi; \
	out=$$(timeout $(TEST_TIMEOUT) $(INSPECT) --attrs 2>/dev/null); \
	case "$$out" in \
	*legend*attrs:*) echo "    inspect --attrs: ok (it shows attributes)";; \
	*) echo "    inspect --attrs: FAILED -- it printed no legend, so the"; \
	   echo "             one way to see focus in this tool is gone"; \
	   fail=1;; \
	esac; \
	esc=$$(printf '\033'); \
	out=$$(timeout $(TEST_TIMEOUT) $(NEGOTIATE) --probes < /dev/null 2>/dev/null); \
	case "$$out" in \
	*"$$esc"*) echo "    negotiate --probes: FAILED -- it wrote the query into"; \
	           echo "                        a pipe nothing can answer from"; \
	           fail=1;; \
	*graphics*) echo "    negotiate --probes: ok";; \
	*) echo "    negotiate --probes: FAILED -- no report"; fail=1;; \
	esac; \
	if command -v script >/dev/null 2>&1; then \
		: '20 escapes: the screen taken and given back, 17 until BDSM' ; \
		: 'explicit and implicit (8l, 8h) joined them on 2026-11-24,' ; \
		: 'and 1003l, the moves of the pointer, on 2026-12-21.' ; \
		timeout $(TEST_TIMEOUT) script -qec "$(NEGOTIATE) --probes \
			< /dev/null" $(BUILD_DIR)/neg.out > /dev/null 2>&1; \
		n=$$(tr -cd '\033' < $(BUILD_DIR)/neg.out | wc -c); \
		case "$$n:$$(cat $(BUILD_DIR)/neg.out)" in \
		20:*"stdin is not a terminal"*) \
			echo "    negotiate --probes, stdout only: ok";; \
		*) echo "    negotiate --probes, stdout only: FAILED -- $$n escape"; \
		   echo "                        sequence(s) on a terminal nothing"; \
		   echo "                        can answer from"; fail=1;; \
		esac; \
		rm -f $(BUILD_DIR)/neg.out; \
		: 'The example is told --tui, not left to guess. It autodetects' ; \
		: 'a GUI wherever DISPLAY or WAYLAND_DISPLAY is set, which is any' ; \
		: 'terminal on a desktop, so the gate run from one opened an X' ; \
		: 'window, drew nothing on the pty and failed all three checks.' ; \
		( i=0; while [ $$i -lt 6 ]; do sleep 0.4; printf '\004'; \
		  i=$$((i + 1)); done ) \
		| timeout $(TEST_TIMEOUT) script -qec "$(EXAMPLE) --tui" \
			$(BUILD_DIR)/chat.out > /dev/null 2>&1; \
		out="$$(tr -d '\000' < $(BUILD_DIR)/chat.out)"; \
		case "$$out" in \
		*"did the release build pass"*) echo "    example: ok";; \
		*) echo "    example: FAILED -- it drew no frame"; fail=1;; \
		esac; \
		case "$$out" in \
		*"context menu"*) echo "    example: ok (it shows its keys)";; \
		*) echo "    example: FAILED -- it drew no key hints, so the"; \
		   echo "             guide's practice 8 is advice the canonical"; \
		   echo "             example does not take"; fail=1;; \
		esac; \
		rm -f $(BUILD_DIR)/chat.out; \
		( i=0; while [ $$i -lt 6 ]; do sleep 0.4; printf '\004'; \
		  i=$$((i + 1)); done ) \
		| timeout $(TEST_TIMEOUT) script -qec \
			"stty rows 10 cols 40; $(EXAMPLE) --tui" \
			$(BUILD_DIR)/chat40.out > /dev/null 2>&1; \
		narrow="$$(tr -d '\000' < $(BUILD_DIR)/chat40.out)"; \
		case "$$narrow" in \
		*"Menu/Shift+F10 context menu"*) \
			echo "    example: ok (its key hints fit a 40-column terminal)";; \
		*) echo "    example: FAILED -- at 40 columns its key hint line is"; \
		   echo "             CUT rather than shortened, which says the keys"; \
		   echo "             wrongly rather than saying fewer of them"; \
		   fail=1;; \
		esac; \
		rm -f $(BUILD_DIR)/chat40.out; \
	else \
		echo "    note: script(1) is absent, so the example is not run" >&2; \
	fi; \
	tools=3; \
	if command -v $(DBUS_RUN_SESSION) >/dev/null 2>&1; then \
		DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent-qtty-tray \
			$(TRAY_CHECK) --require-bus >/dev/null 2>&1; \
		if [ $$? -eq 0 ]; then \
			echo "    tray: the no-bus control PASSED, so this gate cannot" >&2; \
			echo "          refuse a run that measured nothing" >&2; \
			fail=1; \
		elif $(DBUS_RUN_SESSION) -- $(TRAY_CHECK) --require-bus >/dev/null 2>&1; then \
			tools=4; echo "    tray: ok (under a private session bus)"; \
		else \
			echo "    tray: FAILED under a private session bus" >&2; fail=1; \
		fi; \
	fi; \
	[ "$$fail" -eq 0 ] || { \
		echo "test-tools: a shipped program did not do its job" >&2; exit 1; \
	}; \
	echo "test-tools: $$tools of 4 tool(s) and the example, 0 failed"; \
	[ "$$tools" -eq 4 ] || \
		echo "            (qtty-tray-check needs $(DBUS_RUN_SESSION): make test-tray)"

# The suite under valgrind's memcheck, which catches what the sanitizers do not:
# a READ of memory that was never written. That is not a hypothetical gap --
# it found three fixtures in this tree handing QImage(w, h, fmt), whose pixels
# are undefined, to code that encodes them.
#
# The debug build, because valgrind reports addresses without it and a stack
# trace of hexadecimal is a finding nobody can act on. QTTY_UNDER_VALGRIND
# tells the suite to skip the one wall-clock assertion, which under a
# twenty-times-slower instrument measures the instrument.
#
# --error-exitcode makes an error a failure rather than a paragraph scrolling
# past. It is slow -- minutes rather than seconds -- which is why it is its own
# target and not part of `check`.
#
# The log is removed before the run and its absence afterwards is a failure,
# both because of the same incident: a stale log from an earlier run, owned by
# another user, could not be overwritten -- valgrind refused with "Permission
# denied" and the target reported a failure while the four-hour-old log sat
# there reading "0 errors from 0 contexts". An artefact from a previous run is
# not this run's result, and a target that cannot tell them apart invites
# exactly that reading.
test-valgrind:
	@command -v valgrind >/dev/null 2>&1 || { \
		echo "test-valgrind: valgrind is not installed" >&2; exit 1; \
	}
	$(MAKE) tests-build BUILD_DIR=$(DBG_BUILD_DIR) DEBUG=1
	@log="$(DBG_BUILD_DIR)-test/valgrind.log"; \
	rm -f "$$log" || { \
		echo "test-valgrind: cannot replace $$log" >&2; exit 1; \
	}; \
	QTTY_UNDER_VALGRIND=1 QTTY_TEST_TIMEOUT=3000 \
		valgrind --tool=memcheck --track-origins=yes --num-callers=25 \
		--suppressions=tool/valgrind.supp \
		--error-exitcode=99 --log-file="$$log" \
		$(DBG_BUILD_DIR)-test/qtty-tests; \
	rc=$$?; \
	if [ ! -s "$$log" ]; then \
		echo "test-valgrind: valgrind wrote no log, so it did not run --" >&2; \
		echo "               this is not a clean result" >&2; exit 1; \
	fi; \
	[ "$$rc" -eq 0 ] || { \
		echo "test-valgrind: exit $$rc; see $$log" >&2; exit 1; \
	}; \
	echo "test-valgrind: clean"
	@./tool/arm-receipt pass test-valgrind

# Line coverage for one source, measured rather than asserted -- and measured
# for THAT SOURCE, which is not what gcov's summary reports.
#
# `gcov -n <file>.cpp` prints a percentage for the translation unit, and a
# translation unit includes every header inlined into it. Adding one
# QHash<int,int> dropped term_caps.cpp from "100.00% of 150" to "99.44% of
# 177" without a line of its own going uncovered: the shortfall was Qt's
# hash internals, instantiated into the object and attributed to the file.
# A number that moves when a header is included is not a number about the
# file, and chasing it would have meant writing tests for QHashPrivate.
#
# The per-file .gcov listing carries only the file's own lines, so that is
# what is counted here, and every uncovered line is printed rather than
# summarised -- a percentage says how much and never which. Built into its
# own tree so an instrumented object never reaches a normal build, and named
# explicitly so `make coverage` cannot be the thing that quietly slows
# everything else down.
#
#     make coverage F=term_caps
#
# It exists because "fully covered" is a claim with a short shelf life: the
# capability parser was written to be at 100% and the only thing that will
# notice a new uncovered branch is a command somebody can run.
#
# WHAT IT CANNOT SEE, which matters more here than the number does. Counters
# are written when a process EXITS, and this suite forks a great deal --
# forking onto a pseudo-terminal is how a terminal library watches a process
# die. Every one of those children ends by _exit() or by a signal, and
# neither writes a counter, so everything they exercise reads as uncovered.
#
# Measured 2026-09-05, because "it would read as uncovered" is a guess until
# somebody looks. ansi_backend.cpp reports 29 uncovered lines, and they are
# leave_terminal(), qtty_fatal_handler(), qtty_stop_handler() and the
# re-raise -- the terminal-restore path, which is the code in this library
# whose failure costs a user the most: a shell left in raw mode on the
# alternate screen. Every one of them IS tested. suite_backend forks onto a
# pty, raises the real signal, and reads the escape bytes that come back.
#
# Calling __gcov_dump() in the child before its _exit() was tried, and
# RECOVERED NOTHING: the number did not move, because no child that returns
# normally reaches any of those lines -- they all die. A child killed by a
# signal cannot report, since it reaches no code of ours after the raise. So
# the plumbing was reverted and this paragraph kept, which is the whole of
# what the experiment bought.
#
# The consequence for a reader: pointing this target at ansi_backend.cpp and
# concluding the crash path is untested is being misled by the instrument,
# and "improving" the number there would mean deleting the checks that are
# doing the work.
# And a file the SUITE never reaches reports 0.00%, which means the
# instrument was pointed at the wrong binary rather than that the code is
# untested. tray.cpp is the case here: it is exercised by `make test-tray`,
# a separate program under dbus-run-session, so `make coverage F=tray` says
# 0 of 99 while thirteen checks pass over there. Read a zero as "not in this
# binary" and go and find out which one it is in.
COV_DIR = build-cov
# A dry run of this dry-runs its sub-make and so builds nothing, but prints
# no false verdict: the checks after it are SEPARATE recipe lines with no
# $(MAKE), so -n only prints them. That is the distinction -- the hazard
# needs the write and the claim on one logical line with the recursion --
# and it is why this target is left unguarded. project.md 8.705.
# WITH NO `F`, THE WHOLE LIBRARY, which it refused to do until 8.736 and
# which is the form that answers a question rather than confirming one. Per
# file it tells you what you already suspected about the file you named;
# over the tree it ranks, and the first ranking taken said tray.cpp is 0 of
# 139 lines while nothing else is below 95 per cent.
#
# `F=<name>` is unchanged and still prints the uncovered lines, which the
# whole-tree form deliberately does not: sixteen files' worth of line
# numbers is not a ranking.
#
# ONE CAVEAT, and it is the instrument's rather than the code's. gcov
# counters are flushed at exit, so anything exercised only in a forked
# child that dies by a SIGNAL is reported as never executed -- which is
# exactly what `fatal_child()` does to leave_terminal() and the fatal and
# stop handlers. Read a zero there as "not visible to gcov", not as "not
# tested".
coverage:
	$(MAKE) test BUILD_DIR=$(COV_DIR) \
		QMAKE_CONFIG='CONFIG+=release CONFIG-=debug \
		              QMAKE_CXXFLAGS+=--coverage QMAKE_LFLAGS+=--coverage' >/dev/null
# ONE SHELL, IF/ELSE, because `exit 0` ends a recipe LINE and not the
# recipe. The whole-tree branch above was added by 8.736 ending in
# `exit 0; fi`, which reads as "stop here" and is not: make runs the next
# line regardless, so `gcov .cpp` ran with an empty name and the `test -f`
# after it failed. `make coverage` therefore printed a correct ranking and
# exited 1, every time, for two days -- the inverse of a vacuous pass, and
# as misleading. Found by reading the exit code of a run whose output was
# right. 8.758.
	@if [ -z "$(F)" ]; then \
		cd $(COV_DIR)/src && for g in *.gcno; do \
			[ -f "$$g" ] || continue; gcov "$${g%.gcno}" >/dev/null 2>&1; \
		done; \
		for f in *.cpp.gcov; do \
			[ -f "$$f" ] || continue; \
			awk -F: -v n="$${f%.gcov}" \
			    '$$1 ~ /^ *[0-9]+$$/ { ex++ } $$1 ~ /^ *#####/ { un++ } \
			     END { t = ex + un; if (t > 0) \
			         printf "%6d uncovered of %6d  %6.2f%%  %s\n", \
			                un, t, 100.0 * ex / t, n }' "$$f"; \
		done | sort -rn; \
	else \
		( cd $(COV_DIR)/src && gcov $(F).cpp >/dev/null 2>&1 ); \
		test -f $(COV_DIR)/src/$(F).cpp.gcov \
			|| { echo "coverage: no data for $(F)" >&2; exit 1; }; \
		awk -F: '$$1 ~ /^ *[0-9]+$$/ { ex++ } $$1 ~ /^ *#####/ { un++; print "  uncovered: " $$2 ": " $$3 } \
		     END { t = ex + un; \
		           printf "%s: %d of %d lines, %.2f%%\n", "$(F).cpp", ex, t, t ? 100.0 * ex / t : 0 } ' \
		    $(COV_DIR)/src/$(F).cpp.gcov; \
	fi

# Rewrite a snapshot fixture after a reviewed change: make record R=render
record: tests-build
	@test -n "$(R)" || { echo "record: name the fixture, e.g. make record R=render" >&2; exit 1; }
	$(TEST_ENV) $(TEST_BIN) --record $(R)

# version-check joins these because a gate nobody runs is not a gate: it was
# reachable only by typing its name, so the version consistency it enforces
# and the copyright line it now checks were both unguarded in practice. It is
# pure sed and grep and costs nothing.
# test-tools is in here rather than left as a target somebody remembers,
# because it is seconds and because the whole lesson of this Makefile's other
# arms is that a configuration nobody runs is not a configuration that passed.
# The shipped tools and the example were built by every one of these runs and
# executed by none of them.
# The parts, and then `check` runs them through a sub-make so that it can
# record the verdict either way. A prerequisite list cannot: when a
# prerequisite fails the recipe never runs, so there is nowhere to write down
# that it failed -- and the whole point of the stamp is the FAILING case.
#
# tool/hooks/pre-commit reads it and refuses a commit whose content is known
# to fail. That hook exists because the same mistake happened three times in
# one day: run this target, print its exit status, commit in the same command
# without reading it. Writing the rule down twice did not stop it.
#
# The identity is HEAD plus every uncommitted change to tracked files, which
# is what `git diff HEAD` gives and is unchanged by staging.
# EVERY `-check` TARGET IN THIS FILE MUST BE IN THIS LIST, and the recipe
# below asserts it before dispatching. The list is kept by hand, which is
# the shape 8.678 is about: adding a gate part is not adding it to the list,
# and a part outside the list is a check nobody runs -- which reads exactly
# like one that passes. It was written straight after adding
# `profiles-check` by hand and remembering; the guard is for the time
# somebody does not. Drift writes FAIL to the stamp rather than merely
# exiting, so the commit hook refuses the content: the gate did not run, and
# "did not run" must not be indistinguishable from "passed".
#
# It covers the `-check` naming convention and not the other parts (style,
# layout, test, test-tools, test-install, probe-style), because a convention
# is what a new part will follow.
CHECK_PARTS = style layout version-check count-check guide-check tools-check \
              arms-check profiles-check private-check hygiene-check fuzz-check header-check sabotage-check test test-tools \
              test-install probe-style
CHECK_STAMP = $(shell git rev-parse --git-common-dir 2>/dev/null)/qtty-check-stamp

check:
	@rm -f "$(CHECK_STAMP)" 2>/dev/null || true
	@case "$(firstword $(MAKEFLAGS))" in \
	-*) ;; \
	*[ntq]*) \
		echo "check: -n, -t and -q cannot run the gate, and this line writes" >&2; \
		echo "       the receipt the commit hook reads -- so it stopped before" >&2; \
		echo "       touching it. Run \`make check\` for real, or read the" >&2; \
		echo "       recipe." >&2; \
		exit 0 ;; \
	esac; \
	id=$$( { git rev-parse HEAD 2>/dev/null; git diff HEAD --binary 2>/dev/null; \
	         git ls-files -z --others --exclude-standard 2>/dev/null \
	           | xargs -0 -r sha1sum 2>/dev/null; } \
	       | sha1sum | cut -d' ' -f1 ); \
	echo "RUNNING $$id" > "$(CHECK_STAMP)" 2>/dev/null || true; \
	left=; for t in $$(grep -oE '^[a-z0-9-]+-check:' $(firstword $(MAKEFILE_LIST)) \
	                   | tr -d ':'); do \
		case " $(CHECK_PARTS) " in *" $$t "*) ;; *) left="$$left $$t";; esac; \
	done; \
	if [ -n "$$left" ]; then \
		echo "FAIL $$id" > "$(CHECK_STAMP)" 2>/dev/null || true; \
		echo "check: a \`-check\` target exists that the gate does not" >&2; \
		echo "       run:$$left" >&2; \
		echo "       A gate part outside CHECK_PARTS is a check nobody" >&2; \
		echo "       runs, and it reads exactly like one that passes." >&2; \
		exit 1; \
	fi; \
	: 'Its parts read /dev/null, not the terminal check was typed in: a' ; \
	: 'part under timeout(1) that touches that terminal is stopped by' ; \
	: 'SIGTTOU and fails by timing out (2026-11-23, run from tmux).' ; \
	if $(MAKE) --no-print-directory $(CHECK_PARTS) < /dev/null; then \
		echo "PASS $$id" > "$(CHECK_STAMP)" 2>/dev/null || true; \
	else \
		echo "FAIL $$id" > "$(CHECK_STAMP)" 2>/dev/null || true; \
		echo "check: FAILED -- and the stamp says so, so a commit of this" >&2; \
		echo "       content is refused until it is fixed." >&2; \
		exit 1; \
	fi

# -----------------------------------------------------------------------------
# Gates
# -----------------------------------------------------------------------------

style: style-tool style-source style-docs

# The style gate's own suite, run ahead of the gate's verdict. A checker
# that has stopped inspecting anything passes exactly as loudly as one
# that works, so its pass is worth reading only once its suite has.
# tool/test_style_gate.py arrives beside tool/style_gate.py and was
# carried here unrun until 2026-11-12, on the holder's word.
style-tool:
	python3 tool/test_style_gate.py

style-source:
	python3 tool/style_gate.py check

# design.md section 7's enforcement rule: shared view code must not hardcode
# margins, spacing or pixel sizes. The document scopes it to an application's
# src/ui/shared/, which is a directory this repository does not have -- qtty is
# the library. What it does have is the UI it ships: the example, which exists
# to show one view codebase serving both targets, and the tools' own windows.
# Those are the shared view code here, so those are what the gate reads.
#
# NOT test/. A fixture is built at an exact size on purpose, so that the cell
# arithmetic a check asserts is arithmetic and not a layout's opinion.
LAYOUT_SRC = $(wildcard example/*/*.h example/*/*.cpp tool/*/*.h tool/*/*.cpp)

#
# The wildcard is the exposure, not the gate: a moved directory or a renamed
# file makes it match nothing, `layout_gate.py` with no paths prints its usage,
# and a `make style` that checked nothing looks exactly like one that passed.
# So the list is required to be non-empty here, and the gate reports how many
# files and call sites it actually judged.
# WHEN EACH ARM LAST PASSED, AND AGAINST WHAT CODE. The arms are out of
# `make check` on purpose -- each for a reason written at its own target --
# so this does not run them and does not fail when one is stale. It answers
# the question that used to need archaeology through project.md: which arms
# are owed a run against the tree as it stands.
arms:
	@./tool/arm-receipt report $(ARMS)

# AND THE LIST IS HELD TO THE WIRING, BOTH WAYS, which is what makes the set
# impossible to wire PARTLY. An arm named in ARMS whose recipe records
# nothing would be reported "never run" for ever, which reads as a finding
# about the tree rather than about the Makefile; a recipe that records under
# a name ARMS does not carry would write a receipt nothing ever reports.
# Neither is detectable by reading, and both are one grep.
arms-check:
	@miss=; for a in $(ARMS); do \
		grep -qr "arm-receipt.\{0,1\} pass $$a\b" Makefile tool/ \
			|| miss="$$miss $$a"; \
	done; \
	if [ -n "$$miss" ]; then \
		echo "arms-check: in ARMS but recording nothing:$$miss" >&2; \
		echo "            each would report \"never run\" for ever, which" >&2; \
		echo "            reads as a finding about the tree." >&2; \
		exit 1; \
	fi; \
	extra=; for a in $$(grep -hro 'arm-receipt.\{0,1\} pass [a-z0-9-]*' Makefile \
	                    tool/ | awk '{print $$3}' | sort -u); do \
		case " $(ARMS) " in *" $$a "*) ;; *) extra="$$extra $$a";; esac; \
	done; \
	if [ -n "$$extra" ]; then \
		echo "arms-check: recording but not in ARMS:$$extra" >&2; \
		echo "            each writes a receipt nothing reports." >&2; \
		exit 1; \
	fi; \
	bad=; for f in tool/screen-check tool/negotiate-check \
	               tool/consume-check tool/overlay-z-check; do \
		e=$$(grep -c '^[[:space:]]*exit 0$$' $$f); \
		k=$$(grep -c 'arm-receipt. skip' $$f); \
		[ "$$e" = "$$k" ] || bad="$$bad $$f($$e/$$k)"; \
	done; \
	if [ -n "$$bad" ]; then \
		echo "arms-check: an arm script has a skip path that records" >&2; \
		echo "            nothing, so a run that checked NOTHING would" >&2; \
		echo "            write a PASS receipt:$$bad" >&2; \
		echo "            (counts are explicit-\`exit 0\`/skip-receipts;" >&2; \
		echo "            these scripts use set -e and fall off the end on" >&2; \
		echo "            success, so an explicit exit 0 in them is a skip.)" >&2; \
		exit 1; \
	fi; \
	echo "arms-check: $(words $(ARMS)) arm(s) listed, each records a receipt, and every arm script's skip path records a skip"

# EVERY QMAKE PROFILE IS NAMED IN THE MAKEFILE, which nothing checked until
# one was not. A profile absent from $(PROFILES) is absent from the
# $(BUILD_DIR)/Makefile prerequisites AND from $(SUBDIR_MAKEFILES), so its
# generated Makefile is neither refreshed when the profile changes nor
# removed when anything reconfigures -- and the build keeps working, from a
# configuration nobody has looked at since. That is the stale-artifact shape
# this tree keeps meeting: no error, a wrong answer.
#
# IT ASKS git, NOT A WILDCARD. A wildcard over tool/*/*.pro would find the
# same file today and would also find an untracked scratch profile, which is
# not this list's business; and the wildcard that MISSES is the failure mode
# the other direction already cost us. A count of zero is a failure rather
# than a pass, for the usual reason.
# G5 HELD BY SOMETHING OTHER THAN HABIT. Section 0.2's fifth goal is "no Qt
# private headers and no patched Qt", with one documented exception that is
# public API rather than a private header -- and until this existed NOTHING
# asserted it. Measured 2026-11-09: zero private includes among 570, so the
# goal holds; a session could have added one the next day and every gate
# would have passed.
#
# IT MATTERS MORE THAN TIDINESS. A private header is the thing that makes
# "without forking Qt" false: it is not covered by Qt's compatibility
# promise, so a point release may move it, and a build that reaches for one
# has quietly taken on Qt's internals as an interface.
#
# THE PATTERN CARRIES ITS OWN POSITIVE CONTROL, because a gate whose regex
# has rotted reports a clean tree exactly as loudly as a clean tree does --
# this tree's vacuous pass, met often enough to be the default suspicion. So
# the three shapes a private include takes are fed to the same expression
# and it must match all three before the tree's own count is believed.
# THE OTHER TWO THIRDS OF THE SAME SENTENCE. design.md 10.1 and the README
# state one hygiene contract -- everything in namespace Qtty, no public
# macros, inert in GUI builds -- and private-check below covers the Qt
# private-header half of G5 while the suite covers inertness. These two had
# no instrument at all: 8.724.
#
# It matters more here than for a library people link against, because qtty
# is VENDORED by its consumers, so a macro or a global that escapes these
# headers lands in somebody else's translation units.
hygiene-check:
	@python3 tool/hygiene_check.py

private-check:
	@pat='^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"][^>"]*(private/|_p\.h)'; \
	ctl=0; for probe in '#include <private/qwidget_p.h>' \
	                    '#include "foo_p.h"' \
	                    '#include <QtGui/private/qfont_p.h>'; do \
		printf '%s\n' "$$probe" | grep -qE "$$pat" \
			&& ctl=$$((ctl + 1)); \
	done; \
	if [ "$$ctl" != 3 ]; then \
		echo "private-check: the pattern matched $$ctl of 3 known private" >&2; \
		echo "               includes, so it cannot be trusted about this" >&2; \
		echo "               tree. Nothing was concluded." >&2; \
		exit 1; \
	fi; \
	n=$$(grep -rhcE '^[[:space:]]*#[[:space:]]*include' src include test tool \
	     example 2>/dev/null | paste -sd+ | bc); \
	[ "$${n:-0}" -gt 0 ] || { \
		echo "private-check: found no #include at all, so nothing was" >&2; \
		echo "               searched -- a pass over an empty tree." >&2; \
		exit 1; }; \
	bad=$$(grep -rlE "$$pat" src include test tool example 2>/dev/null); \
	if [ -n "$$bad" ]; then \
		echo "private-check: a Qt private header is included here:" >&2; \
		for f in $$bad; do echo "               $$f" >&2; done; \
		echo "               G5 is no private headers and no patched Qt: a" >&2; \
		echo "               private header is outside Qt's compatibility" >&2; \
		echo "               promise, so a point release may move it." >&2; \
		exit 1; \
	fi; \
	echo "private-check: $$n include(s) and none reaches a Qt private header, which is G5"

profiles-check:
	@all=" $(PROFILES) $(TEST_PROFILES) "; \
	tracked=$$(git ls-files '*.pro' '*.pri'); \
	n=0; miss=; for f in $$tracked; do \
		n=$$((n + 1)); \
		case "$$all" in *" $$f "*) ;; *) miss="$$miss $$f";; esac; \
	done; \
	if [ -n "$$miss" ]; then \
		echo "profiles-check: tracked but not in PROFILES or" >&2; \
		echo "                TEST_PROFILES:$$miss" >&2; \
		echo "                qmake is never re-run when it changes, and the" >&2; \
		echo "                generated Makefile beside it is never cleared." >&2; \
		exit 1; \
	fi; \
	gone=; for f in $(PROFILES) $(TEST_PROFILES); do \
		[ -f "$$f" ] || gone="$$gone $$f"; \
	done; \
	if [ -n "$$gone" ]; then \
		echo "profiles-check: named but not on disk:$$gone" >&2; \
		echo "                a prerequisite that cannot exist makes its" >&2; \
		echo "                rule run every time." >&2; \
		exit 1; \
	fi; \
	[ "$$n" -gt 0 ] || { \
		echo "profiles-check: git listed no .pro or .pri at all, so nothing" >&2; \
		echo "                was compared -- that is not a pass." >&2; \
		exit 1; }; \
	echo "profiles-check: $$n qmake profile(s), each named in PROFILES or TEST_PROFILES"

layout:
	@test -n "$(strip $(LAYOUT_SRC))" || { \
		echo "layout: LAYOUT_SRC matched no files, so the gate would read" >&2; \
		echo "        nothing and exit 0 -- that reads like a pass and is" >&2; \
		echo "        not one. Check the wildcard against the tree." >&2; \
		exit 1; \
	}
	python3 tool/layout_gate.py $(LAYOUT_SRC)

# project.md is authoritative, so it is held to the tree: a heading that
# appears twice means whichever one you find, the other is the one with the
# answer.
style-docs:
	python3 tool/style_gate.py docs

# project.md opens with "N checks, 0 failures", and that number is cited all
# through the document and in nearly every commit message. It is the most
# quoted claim the project makes and nothing was holding it to anything.
#
# This is the shape a peer sweep turned up as the one that goes stale: a claim
# that names something COUNTABLE. Four of those in project.md had outlived
# their subject -- a class said not to exist, a widget said never to be
# exercised -- and each was one grep from being caught, with nothing pointing
# at it. A limit or a judgement cannot go stale the same way; a count can, and
# so a count should carry its proof.
#
# 2>/dev/null is not tidiness, and section 0c says why: the offscreen platform
# writes to stderr, and in a merged stream it lands mid-line and cuts a PASS
# line in half. Two runs of one binary counted 744 and 745 for that reason.
# Each tool's name is stated in its .pro and REPEATED in fmake.toml, which
# cannot derive it, and in .gitignore, which cannot either. Two copies of a
# fact that nothing compared, and they had already drifted: the tray gate
# arrived with neither, so `python3 fmake` built a program called `tray` and
# left it untracked at the repository root -- the exact state the .gitignore
# comment above its program list exists to record from the previous time.
tools-check:
	@./tool/tools-check

# THE ONLY C++ IN THIS TREE THAT NOTHING BUILT. The two fuzz harnesses are
# compiled by `fuzz` and `fuzz-input`, both out of the gate because they need
# clang -- so a change to any signature they reach would leave them broken and
# nothing would say so until somebody ran a target that might not be run for
# weeks. `layout` reads them for indentation, which is not the same as asking
# whether they still compile. 8.611.
#
# SYNTAX ONLY, AND WITH $(CXX) RATHER THAN CLANG, which is what lets this sit
# in `check` at all: LLVMFuzzerTestOneInput is an ordinary function and the
# fuzzer runtime is needed to LINK, not to typecheck. So the gate gains no
# dependency it did not already have.
#
# THE FILES ARE NAMED, not globbed, and their absence is a failure rather than
# a skip -- a glob over a renamed harness passes while checking nothing, which
# is this project's vacuous-pass rule in the one shape a build file invites.
# EVERY PUBLIC HEADER MUST COMPILE ON ITS OWN, because a consumer includes
# them one at a time. `raidcfgd/src/main.cpp` includes <qtty/application.h>,
# <qtty/grid.h> and <qtty/windows.h> directly rather than the umbrella, so a
# header that quietly comes to depend on something another header included
# first breaks that build and not this one. 8.615.
#
# NOTHING ELSE ASKS THIS. The gate compiles .cpp translation units, and each
# of those gets its dependencies in whatever order its own includes
# established -- a header is never seen alone. `tool/consume-check` builds
# against the INSTALLED library, which is the other half of the adoption
# path and the valuable half, but it includes <qtty/qtty.h>: the umbrella
# pulls everything in, so it cannot see an individual header's gaps either.
#
# Syntax only and with $(CXX), for 8.611's reason: no dependency the gate
# did not already have. The list comes from the headers themselves rather
# than from INSTALLED_HEADERS, deliberately -- a new public header is
# checked the moment it exists, where a hand-kept list would check it when
# somebody remembered. An empty list is a failure, not a pass.
#
# AND THE HAND-KEPT LIST IS COMPARED AGAINST IT, because the sentence above
# is an argument against hand-kept lists written two lines from one.
# INSTALLED_HEADERS is what `make install` copies, and nothing compared the
# two sets: a new public header would be compiled here and not shipped, so a
# consumer of the installed library could not include it and this target
# would report it cleared. Both directions are named -- a header in
# include/qtty and not in the list, and a list entry with no file. 8.678 is
# the same shape in $(PROFILES) and is what sent the lens here.
#
# WITH QT_NO_KEYWORDS, which a consumer may set (qmake's `no_keywords`) and
# under which `signals`, `slots` and `emit` are not words: a header that
# spelled them so stopped such a program at its first include. What compiles
# with it compiles without.
PUBLIC_HEADERS = $(wildcard include/qtty/*.h)
header-check:
	@n=0; \
	for h in $(PUBLIC_HEADERS); do \
		b=$$(basename "$$h"); \
		printf '#include <qtty/%s>\nint main(){return 0;}\n' "$$b" \
			> $(BUILD_DIR)/header-check.cpp; \
		$(CXX) -fsyntax-only -Wall -Wextra -std=gnu++17 -fPIC \
			-DQT_NO_KEYWORDS -DQT_NO_DEBUG -DQTTY_VERSION_STRING='"$(VERSION)"' \
			-I include \
			$(shell pkg-config --cflags Qt6Widgets Qt6Gui Qt6Core Qt6DBus) \
			$(BUILD_DIR)/header-check.cpp \
			|| { echo "header-check: <qtty/$$b> does not compile on its own --" >&2; \
			     echo "              a consumer including it alone cannot build" >&2; \
			     exit 1; }; \
		n=$$((n + 1)); \
	done; \
	rm -f $(BUILD_DIR)/header-check.cpp; \
	[ "$$n" -gt 0 ] || { \
		echo "header-check: no public headers found -- include/qtty/*.h" >&2; \
		echo "              matched nothing, which is not a pass" >&2; exit 1; }; \
	echo "header-check: $$n public header(s) compile standalone"; \
	miss=; for h in $(notdir $(PUBLIC_HEADERS)); do \
		case " $(INSTALLED_HEADERS) " in *" $$h "*) ;; *) miss="$$miss $$h";; esac; \
	done; \
	gone=; for h in $(INSTALLED_HEADERS); do \
		[ -f include/qtty/$$h ] || gone="$$gone $$h"; \
	done; \
	if [ -n "$$miss" ] || [ -n "$$gone" ]; then \
		[ -z "$$miss" ] || { \
			echo "header-check: public but NOT INSTALLED:$$miss" >&2; \
			echo "              this target compiles it, because the list" >&2; \
			echo "              above it is a wildcard; \`make install\`" >&2; \
			echo "              copies INSTALLED_HEADERS, which is kept by" >&2; \
			echo "              hand. A consumer of the installed library" >&2; \
			echo "              cannot include what is not copied." >&2; }; \
		[ -z "$$gone" ] || \
			echo "header-check: installed but not in include/qtty:$$gone" >&2; \
		exit 1; \
	fi; \
	echo "header-check: and all $$n are in INSTALLED_HEADERS, so \`make install\` ships what this target cleared"

FUZZ_SOURCES = tool/fuzz/caps_fuzz.cpp tool/fuzz/input_fuzz.cpp
fuzz-check:
	@n=0; \
	for f in $(FUZZ_SOURCES); do \
		[ -f "$$f" ] || { \
			echo "fuzz-check: $$f is missing -- a harness that has been" >&2; \
			echo "            renamed or removed is not a harness that" >&2; \
			echo "            still compiles" >&2; exit 1; }; \
		$(CXX) -fsyntax-only -Wall -Wextra -std=gnu++17 -fPIC \
			-DQT_NO_DEBUG -DQTTY_VERSION_STRING='"$(VERSION)"' \
			-I src/backend/ansi -I src -I include \
			$(shell pkg-config --cflags Qt6Widgets Qt6Gui Qt6Core Qt6DBus) \
			"$$f" || exit 1; \
		n=$$((n + 1)); \
	done; \
	echo "fuzz-check: $$n fuzz harness(es) still compile against the library"; \
	$(CXX) -shared -Wl,-z,defs -o /dev/null -std=gnu++17 -fPIC \
		-DQT_NO_DEBUG -DQTTY_VERSION_STRING='"$(VERSION)"' \
		-I src/backend/ansi -I src -I include \
		$(shell pkg-config --cflags Qt6Core Qt6Gui) \
		tool/fuzz/caps_fuzz.cpp $(FUZZ_CAPS_LINKS) \
		$(shell pkg-config --libs Qt6Core Qt6Gui) || { \
		echo "fuzz-check: the capability harness does not link with" >&2; \
		echo "            FUZZ_CAPS_LINKS, so make fuzz cannot run" >&2; exit 1; }; \
	extra=; for f in $(wildcard tool/fuzz/*.cpp); do \
		case " $(FUZZ_SOURCES) " in *" $$f "*) ;; *) extra="$$extra $$f";; esac; \
	done; \
	[ -z "$$extra" ] || { \
		echo "fuzz-check: a harness under tool/fuzz that FUZZ_SOURCES does" >&2; \
		echo "            not name:$$extra" >&2; \
		echo "            The loop above reads the list, so an unlisted" >&2; \
		echo "            harness is never compiled and never run -- and" >&2; \
		echo "            this target reports a pass over the others." >&2; \
		exit 1; }; \
	echo "fuzz-check: and tool/fuzz holds no harness the list does not name"

# Every sabotage entry anchors on a literal line of source, and an entry whose
# anchor has drifted cannot be applied -- so the check it names is undefended
# while the spec still lists it. It announces that only when that entry is RUN,
# which at one build and one suite run apiece is rare: a session doing --only
# for the entry it just wrote never touches the other forty-nine.
#
# Two were found dead this way, both broken by edits to the very lines they
# anchor on, both silent for a session's worth of commits. String matching
# costs milliseconds where running costs minutes, which is what lets this be a
# gate when the sweep itself cannot be.
# AND THE AMBIGUITY HALF, which --validate structurally cannot see. It
# counts an entry's check in the suite SOURCE, so it catches a check that
# has been reworded away; a check that matches TWO passing checks is
# spelled fine and is refused at run time just the same, leaving the
# behaviour undefended. The 805-entry sweep of 2026-11-04 spent nine and a
# half hours to report exactly one of those, which is the argument for
# moving it here. project.md 8.693.
#
# IT DEPENDS ON count-check, for the suite output and for the freshness of
# it. count-check builds the suite and runs it into $(dir $(TEST_BIN))count.out,
# so naming it as a prerequisite is what stops this reading a file an
# earlier run left -- the stale-artifact trap this tree keeps meeting. A
# missing file or one with no PASS line is a failure in the tool and not a
# skip, for the usual reason.
sabotage-check: count-check
	@python3 tool/sabotage.py --validate
	@python3 tool/sabotage.py --names $(dir $(TEST_BIN))count.out

# Does the documentation name anything an application cannot reach? The
# documentation is read by people who cannot test what it says, so a guide
# naming a function that has been renamed, moved into src/, or was never
# public sends the reader looking for something that is not there.
#
# Compiles a translation unit against the PUBLIC headers only -- exactly what
# install copies -- and refuses when a name in the docs will not resolve, or
# when qtty.h does not reach a public header at all. Carries its own control:
# a name that does not exist is compiled first and must fail, or the compile
# line proves nothing and the tool says so instead of reporting a clean sweep.
guide-check:
	python3 tool/guide_check.py

# The population is PASS plus SKIP, not PASS. A skip is a check the
# environment cannot carry -- no temporary directory, no font file, a user
# who can read a mode-000 file, an instrument that multiplies durations --
# and counting only what passed reports those as checks that have vanished.
#
# Measured before this was changed: QTTY_UNDER_VALGRIND=1 make count-check
# said "the suite runs 2052. One of them is out of date" when nothing was
# out of date and four skips accounted for the four exactly. Both things
# the message told a reader to do were wrong, and the environments where
# it misfires -- a container with no fonts, a build as root -- are the ones
# where nobody has the tree in front of them to argue with it.
#
# The output goes to a file rather than through a pipe, because the skip
# lines have to be read after the count is taken and a pipe's exit status
# belongs to the last process in it.
count-check: tests-build
	@stated=$$(sed -n 's/^\([0-9][0-9]*\) checks, 0 failures.*/\1/p' \
		project.md | head -1); \
	out=$(dir $(TEST_BIN))count.out; \
	err=$(dir $(TEST_BIN))count.err; \
	$(TEST_ENV) timeout $(TEST_TIMEOUT) $(TEST_BIN) > $$out 2> $$err; rc=$$?; \
	if [ "$$rc" -ne 0 ] && ! grep -q '^FAILED (' $$out; then \
		echo "count-check: the suite did not finish: exit $$rc, where 2 is" >&2; \
		echo "             its own watchdog, 124 the outer timeout and 128+n" >&2; \
		echo "             a signal. No count was taken. It stopped after:" >&2; \
		tail -n 2 $$out | cut -c1-200 | sed 's/^/               /' >&2; \
		tail -n 5 $$err | cut -c1-200 | sed 's/^/               /' >&2; \
		exit 1; \
	fi; \
	ran=$$(grep -c '^PASS:' $$out); \
	skipped=$$(grep -c '^SKIP:' $$out); \
	actual=$$((ran + skipped)); \
	if [ -z "$$stated" ]; then \
		echo "count-check: project.md states no check count" >&2; exit 1; \
	fi; \
	if [ "$$stated" != "$$actual" ]; then \
		echo "count-check: project.md says $$stated checks; the suite ran" >&2; \
		echo "             $$ran and stepped over $$skipped, which accounts" >&2; \
		echo "             for $$actual." >&2; \
		if [ "$$skipped" -gt 0 ]; then \
			echo "             A skip is not a missing check. Read these" >&2; \
			echo "             before changing the number:" >&2; \
			grep '^SKIP:' $$out | sed 's/^/               /' >&2; \
		else \
			echo "             Nothing was stepped over, so no environment" >&2; \
			echo "             explains this: a check has gone or arrived." >&2; \
		fi; \
		exit 1; \
	fi; \
	if [ "$$skipped" -gt 0 ]; then \
		echo "count-check: project.md and the suite agree at $$actual checks" \
		     "($$ran ran, $$skipped stepped over in this environment)"; \
	else \
		echo "count-check: project.md and the suite agree at $$actual checks"; \
	fi

# The commit-msg hook lives in the tree so it is reviewable, survives a clone,
# and can be kept in sync. .git/hooks is untracked, so a hook that exists only
# there enforces a rule nobody can see and vanishes silently on a fresh clone.
#
# `git rev-parse --git-common-dir` rather than `test -d .git`, and the
# difference is not pedantry: in a LINKED WORKTREE -- which this tree has two
# of, used for isolated agent work -- `.git` is a regular FILE holding a
# pointer, so the directory test is false and this target refused in exactly
# the trees the work is being done in.
#
# Repairing only the guard would be worse than the refusal. `[ -e .git ]` and
# `rev-parse --is-inside-work-tree` both pass in a worktree, and `.git/hooks`
# there is not a directory -- measured in
# .claude/worktrees/agent-a28b25cb0976d1f79 -- so a guard fixed that way
# installs into a path that does not exist and says it succeeded.
# `--git-common-dir` answers with where hooks actually live: they are shared
# across a repository's worktrees and belong to the main `.git`.
hooks:
	@command -v git >/dev/null 2>&1 || { \
		echo "hooks: git is not installed, so there is nowhere to" >&2; \
		echo "       install to." >&2; \
		exit 1; \
	}
	@dir=$$(git rev-parse --git-common-dir 2>/dev/null); \
	if [ -z "$$dir" ]; then \
		echo "hooks: not a git repository, so there is nowhere to" >&2; \
		echo "       install to." >&2; \
		exit 1; \
	fi; \
	set -e; \
	mkdir -p "$$dir/hooks"; \
	install -m 0755 tool/hooks/commit-msg "$$dir/hooks/commit-msg"; \
	install -m 0755 tool/hooks/pre-commit "$$dir/hooks/pre-commit"; \
	echo "hooks: commit-msg and pre-commit installed into $$dir/hooks/"

# One version, in one file. qtty.pri must still read VERSION rather than state
# a number, and include/qtty/version.h -- which is a public header and cannot
# read a file at compile time -- must agree with it.
version-check:
	@file=$$(cat VERSION); \
	if ! grep -q 'VERSION = \$$\$$cat(\$$\$$PWD/VERSION' qtty.pri; then \
		echo "version-check: qtty.pri states a version instead of reading" >&2; \
		echo "               VERSION; the two will drift" >&2; \
		exit 1; \
	fi; \
	header=$$(sed -n 's/.*version_string = "\([^"]*\)".*/\1/p' include/qtty/version.h); \
	if [ "$$file" != "$$header" ]; then \
		echo "version-check: VERSION says $$file but" >&2; \
		echo "               include/qtty/version.h says $$header" >&2; \
		exit 1; \
	fi; \
	major=$$(sed -n 's/.*version_major = \([0-9]*\).*/\1/p' include/qtty/version.h); \
	minor=$$(sed -n 's/.*version_minor = \([0-9]*\).*/\1/p' include/qtty/version.h); \
	patch=$$(sed -n 's/.*version_patch = \([0-9]*\).*/\1/p' include/qtty/version.h); \
	if [ "$$major.$$minor.$$patch" != "$$file" ]; then \
		echo "version-check: VERSION says $$file but version.h's" >&2; \
		echo "               components are $$major.$$minor.$$patch" >&2; \
		exit 1; \
	fi; \
	holder=$$(sed -n 's/^    "\(Copyright (C).*\)";$$/\1/p' include/qtty/version.h); \
	if [ -z "$$holder" ]; then \
		echo "version-check: include/qtty/version.h states no copyright line" >&2; \
		exit 1; \
	fi; \
	if ! grep -qF "$$holder" README.md; then \
		echo "version-check: README.md does not carry the copyright line" >&2; \
		echo "               version.h states: $$holder" >&2; \
		exit 1; \
	fi; \
	echo "version-check: $$file, in step, attributed to $$holder"

# -----------------------------------------------------------------------------
# Run and install
# -----------------------------------------------------------------------------

# The README's two pictures, doc/screenshot/: one dialog as the desktop shows
# it and as a terminal does, from this build. Overwrites the last ones; run it
# when what they show has changed. Qt 6, as the probes above are.
screenshots: $(LIB)
	@mkdir -p doc/screenshot
	$(CXX) -Os -std=c++17 -fPIC -o $(BUILD_DIR)/screenshot tool/screenshot.cpp \
		-I include $$(pkg-config --cflags Qt6Widgets) -L $(BUILD_DIR)/lib \
		-lqtty $$(pkg-config --libs Qt6Widgets Qt6DBus) -lutil
	QT_QPA_PLATFORM=offscreen timeout 60 $(BUILD_DIR)/screenshot \
		window doc/screenshot/window.png
	timeout 60 $(BUILD_DIR)/screenshot terminal doc/screenshot/terminal.svg

run: $(EXAMPLE)
	$(EXAMPLE) --tui

# What this lays down is asserted by `make test-install`, which names every
# file and then checks that `uninstall` takes all of them back.
#
# TWO PROGRAMS ARE NOT HERE, and this comment is the flag rather than the fix.
# `qtty-negotiate` is built, shipped in the source tree, and documented in
# doc/beerssh.md as a thing to run against a terminal -- and it is not
# installed. The chat example is not either, which is ordinary for an example.
# The help line above said "tools and the example" until 2026-09-03 and was
# wrong about both. Whether the negotiator belongs in $(PREFIX)/bin is the
# copyright holder's call, and project.md section 8.0 carries it.
# The pkg-config file is GENERATED rather than tracked, because everything in
# it is already stated somewhere else and a second copy is a second thing to
# be wrong: the version comes from VERSION, the prefix from PREFIX, and the
# flags from what the library actually needs. Written into BUILD_DIR so a
# `make clean` takes it and the source tree stays free of build output.
#
# Cflags carries -std=c++17 because qtty.pri is not installed and a consumer
# has nowhere else to learn the standard. Libs.private is empty on purpose:
# the static library needs nothing beyond Qt, `openpty` being a TEST
# dependency only -- grep says so, and test/test.pro is where -lutil is
# added.
# FORCE, not just VERSION and Makefile: PREFIX is a variable rather than a
# file, so a build that made this once for one prefix would hand the next
# install a file naming the old one. Measured -- staged with PREFIX=/usr by
# `test-install`, then installed elsewhere, and the installed .pc still said
# prefix=/usr, so pkg-config dropped the include path as a system one and a
# consumer got a compile line with no qtty headers in it. Regenerating costs
# a printf.
$(BUILD_DIR)/qtty.pc: VERSION Makefile FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' \
	    'prefix=$(PREFIX)' \
	    'exec_prefix=$${prefix}' \
	    'libdir=$${prefix}/lib' \
	    'includedir=$${prefix}/include' \
	    '' \
	    'Name: qtty' \
	    'Description: Qt Widgets rendered into a terminal' \
	    'Version: $(VERSION)' \
	    'Requires: Qt6Widgets Qt6DBus' \
	    'Cflags: -I$${includedir} -std=c++17' \
	    'Libs: -L$${libdir} -lqtty' \
	    > $@

# By itself for the second Qt of a machine, whose library would otherwise take
# the first one's place:
#     make install-run BUILD_DIR=build-qt5 QMAKE=qmake
install-run: $(PRELOAD)
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/lib/qtty
	install -m 0755 tool/run/qtty-run $(DESTDIR)$(PREFIX)/bin/
	install -m 0644 $(PRELOAD) $(DESTDIR)$(PREFIX)/lib/qtty/

install: $(LIB) tools example $(BUILD_DIR)/qtty.pc install-run
	install -d $(DESTDIR)$(PREFIX)/include/qtty
	install -m 0644 include/qtty/*.h $(DESTDIR)$(PREFIX)/include/qtty/
	install -d $(DESTDIR)$(PREFIX)/lib
	install -m 0644 $(LIB) $(DESTDIR)$(PREFIX)/lib/
	install -d $(DESTDIR)$(PREFIX)/lib/pkgconfig
	install -m 0644 $(BUILD_DIR)/qtty.pc $(DESTDIR)$(PREFIX)/lib/pkgconfig/
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 0755 $(INSPECT) $(REPLAY) $(DESTDIR)$(PREFIX)/bin/

# Named, not globbed: a clean or an uninstall is the one target everybody runs
# without reading it.
uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/qtty-inspect
	rm -f $(DESTDIR)$(PREFIX)/bin/qtty-replay
	rm -f $(DESTDIR)$(PREFIX)/bin/qtty-run
	rm -f $(DESTDIR)$(PREFIX)/lib/qtty/qtty-preload-qt5.so
	rm -f $(DESTDIR)$(PREFIX)/lib/qtty/qtty-preload-qt6.so
	[ ! -d $(DESTDIR)$(PREFIX)/lib/qtty ] || rmdir $(DESTDIR)$(PREFIX)/lib/qtty
	rm -f $(DESTDIR)$(PREFIX)/lib/libqtty.a
	rm -f $(DESTDIR)$(PREFIX)/lib/pkgconfig/qtty.pc
	rm -rf $(DESTDIR)$(PREFIX)/include/qtty

# -----------------------------------------------------------------------------
# Clean
# -----------------------------------------------------------------------------

clean:
	@if [ -f $(BUILD_DIR)/Makefile ]; then $(MAKE) -C $(BUILD_DIR) clean; fi
	@if [ -f $(TEST_BUILD_DIR)/Makefile ]; then $(MAKE) -C $(TEST_BUILD_DIR) clean; fi

# A wildcard is legitimate only where the names are not knowable, and then the
# directory has to be vouched for instead: it must be non-empty, relative, and
# incapable of resolving to a source tree, a home directory or /. An unset
# BUILD_DIR in `rm -rf $(BUILD_DIR)` is exactly how a clean target eats
# something it should not.
define qtty_remove_tree
	@for dir in $(1); do \
		test -n "$$dir" || { echo "veryclean: refusing to remove an empty path" >&2; exit 1; }; \
		case "$$dir" in \
			/*) echo "veryclean: refusing the absolute path $$dir" >&2; exit 1 ;; \
			*..*) echo "veryclean: refusing $$dir -- it escapes the tree" >&2; exit 1 ;; \
			.|./) echo "veryclean: refusing the working directory" >&2; exit 1 ;; \
		esac; \
		if [ -d "$$dir" ]; then echo "veryclean: removing $$dir"; rm -rf "$$dir"; fi; \
	done
endef

veryclean: clean
	$(call qtty_remove_tree,$(BUILD_DIR) $(TEST_BUILD_DIR))

# What this project's own tooling wrote, each named. It deliberately does NOT
# sweep the tree for *~, *.swp or *.orig: a swap file belongs to an editor that
# may still have the file open, a .orig to a merge somebody may be part-way
# through, and `find .` from here walks .git as well. `git clean -xdn` lists
# that class, and removing it is a person's call, not the build system's.
distclean: veryclean
	@for f in .qmake.stash tool/__pycache__; do \
		if [ -e "$$f" ]; then echo "distclean: removing $$f"; rm -rf "$$f"; fi; \
	done

help:
	@sed -n '/^# TARGETS/,/^#$$/p' $(firstword $(MAKEFILE_LIST)) | sed 's/^# \{0,1\}//'

.PHONY: all screenshots test test-platforms test-sanitize test-valgrind test-tools test-install count-check tests-build coverage record check style style-source style-tool style-docs layout hooks fuzz fuzz-input fuzz-check profiles-check private-check header-check \
        version-check run install uninstall clean veryclean distclean help \
        install-run test-preload test-screen test-negotiate test-consume test-tray test-pty sabotage \
        test-overlay-z test-versions test-compilers \
        tools example tools-check sabotage-check FORCE
