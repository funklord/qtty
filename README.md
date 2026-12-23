# qtty

A program that has a desktop GUI and also needs to run in a terminal is
normally written twice. The model and the logic are shared; the screen is
not. Somebody builds the Qt Widgets window, and then somebody builds a
second view against ncurses or a TUI toolkit -- a second set of layouts, a
second set of key handlers, a second place for every bug to live, and two
things to keep in step for as long as the program exists. Every change to a
dialog becomes two changes, and the terminal one is the one that gets
forgotten.

**qtty renders the Qt Widgets tree you already have onto a character
grid.** The same `QWidget` subclasses, the same layouts, the same signal
connections, the same `QTextDocument` -- compiled once, running as the
desktop GUI and as the TUI. A `QComboBox` opens its popup, a `QTableView`
scrolls to keep the selection visible, `Tab` walks the focus chain Qt
computed, a `QDialog` runs modal through `exec()`. There is no second view
codebase to keep in step because there is no second view codebase.

| On the desktop | In a terminal |
|---|---|
| ![A connection dialog drawn by Qt: three tabs, a form with a name, a type and an MTU, a checked box, a table of three networks with the second selected, a progress bar at 72 per cent, OK and Cancel](doc/screenshot/window.png) | ![The same dialog drawn by qtty in character cells, with every one of those controls in the same place](doc/screenshot/terminal.svg) |

One function builds that dialog and is never told which it is for
(`tool/screenshot.cpp`; `make screenshots` takes both again).

It does that without forking Qt and without a QPA plugin of its own, through
four public seams: `QStyle` metrics resolved on a cell grid, widget
lifecycle through `Qt::WA_DontShowOnScreen`, a `QPaintDevice` and
`QPaintEngine` that write cells instead of pixels, and a terminal-backend
interface an existing TUI codebase can be adapted to.

## How it differs from the alternatives

The terminal toolkits are libraries you write a TUI **against**.
**notcurses**, **Tui Widgets**, **termpaint** and **ncurses** itself each
give you a widget set or a cell-drawing API, and the screen you build with
one of them is a second implementation of a screen you have already built.
**Tui Widgets** is the closest neighbour and the instructive one. This
project's own design evaluated it as the fallback plan -- adopt it as the
terminal view engine behind a thin facade, "sharing at the model/controller
layer instead of the view layer", its terminal connection being pluggable
enough that qtty's backends would still fit. That sentence is the
difference, item by item:

- **qtty shares the view.** With the others a GUI program's terminal mode
  is a second screen implementation; with qtty it is the same binary
  deciding at startup -- the shipped example picks its target from a `--tui`
  flag, from the name it was invoked under, or from the environment, and the
  widgets neither know nor care. That qtty shares the view where the
  fallback plan would have shared the model is this project's own phrasing,
  quoted above.
- **qtty ships no widgets.** There is no widget class of its own to learn,
  because the widgets are Qt's: `QLabel` is the label. What an application
  already knows about Qt is the whole API, and what it already owns is
  already the screen.
- **The GUI stays primary.** qtty is inert when it is not active: no
  `GridStyle` is installed, no paint device is current, and a GUI build
  behaves as though the library were absent. A terminal mode that degrades
  the desktop one is not a trade this makes.
- **A screen is testable without a terminal.** The artifact under test is a
  block of text, which a snapshot compares character by character --
  including after keys have been pressed into it, so a regression in a
  dialog's layout fails a test rather than being noticed. Whether the
  alternatives can be driven this way is not something this project has
  measured, so it claims nothing about them here.
- **The application never names a graphics protocol.** qtty asks the
  terminal what it supports, picks the tier, and leaves ordinary Qt
  painting as the only thing an application writes -- a `drawPixmap` is a
  `drawPixmap` whether it ends up as a kitty upload, a sixel, or half
  blocks.

Where a team has no close neighbour to compare against, the honest
comparison is with what they do instead: keep two view layers by hand, or
give the terminal a cut-down interface that does less than the window does.
qtty exists so that neither is the price of running in a terminal.

**What is not there yet**, said once rather than in every paragraph: the
library is pre-alpha and its API will still move; widget coverage is a
declared support matrix rather than every third-party widget ever written;
the terminal build is supported on Linux, since it rests on a Qt platform
plugin that Qt documents as fully supported only on X11 -- which bounds
where a terminal build runs, never where the GUI does; and qtty serves
programs that link Qt, so a terminal interface that must run where Qt
cannot be linked is outside what it is for. Both are where things stand
today rather than limits for ever.

**What is supported is what is documented.** The API a program may rely
on is every `Qtty::` name this README and `doc/keyboard-first.md` mention,
each described in its header; `make check` compiles every one of them
against the installed headers, so none can disappear without failing the
gate. Anything else the headers declare may still move. A program that
needs something undocumented should say so, and the answer is to document
it rather than to depend on it quietly.

## What an application gets

- Vanilla Qt code is the API: `drawPixmap` in a delegate becomes a
  cell-anchored image placement; `QTextDocument`, item views, menus, and
  popups render through their normal paths.
- Graphics tiers per terminal: kitty protocol (pixels that scroll with text),
  sixel/iTerm2 software composite, half-block/mosaic fallback — declared in
  `Capabilities`, invisible to app code.
- Deterministic snapshot testing with no tty (`NullBackend`, text fixtures).
- Strict hygiene contract (`doc/design.md` §10.1): everything in
  `namespace Qtty`, no public macros, inert in GUI builds.
- Keyboard-first by design: `doc/keyboard-first.md` is the guide for
  making an application usable with no mouse -- what already works, the
  terminal conventions `Qtty::set_keyboard_conventions()` turns on, and
  the practices that decide whether a terminal user can drive it.
  `Qtty::keyboard_conventions_help()` names the keys that answer, so a
  status bar never keeps its own copy; `Qtty::keyboard_reachable()` lists
  what `Tab` reaches, so a test can assert every control is reachable.

## Build

The `Makefile` at the root is the entry point:

    make                # build the library, and nothing else
    make tools          # the four tools; `make example` for the two examples
    make test           # build and run the test suite
    make check          # style + test — what must pass before committing
    make style          # the shared source gate
    make hooks          # install the commit-msg hook

Or with **fmake**, which needs no build file and nothing beyond the Python
standard library:

    fmake                        # the two tools make install ships
    fmake qtty-negotiate         # any other program, by name

`fmake.toml` beside it says what fmake cannot read off the tree, and each
entry is a fact qmake states in a `.pro`: that the tests find their
snapshot fixtures through `QTTY_SOURCE_DIR`, which qmake spells
`$$QTTY_ROOT` and fmake spells `$root`; that `spike/` is the Phase 0
record rather than something to build, the same exemption
`.style-gate.toml` already makes; the tools' names, since fmake calls a
program after its root TU and these ship with a `qtty-` prefix; the
language standard, which qmake takes from `CONFIG += c++17` and fmake
would otherwise leave to whatever the compiler defaults to; and the
include path for the example's header, which the suite includes because
it tests the example's delegate.

`make tools-check` compares the last three against the `.pro` files rather
than trusting either. Two of them were added *after* something broke --
the tray tool built under its bare verb, and `fmake` exited 1 on a clean
checkout while this file said it built the tree -- which is why the
comparison is a gate and not a habit. This paragraph counted them until
2026-09-19, and the count was wrong within an hour of the entry that made
it five.

It writes its objects into `.fmake/` and leaves the programs at the
repository root -- `qtty-inspect` and `qtty-replay`, and whichever others
are named: `qtty-chat`, `qtty-raster`, `qtty-negotiate`, `qtty-tray-check`, `screen-probe`,
`install-probe`, `style-probe`, `screenshot`. All are in `.gitignore`.

`make tools-check` holds this together, because the list had already
rotted once: a tool arrives with a `.pro` and a `TARGET`, and its name has
to be repeated in `fmake.toml` -- which fmake cannot guess -- and in
`.gitignore`, or fmake builds it under the bare verb and leaves an
untracked binary at the root. The gate reads the `.pro` files and checks
both, so the next tool cannot be added quietly.

`make` remains the entry point: fmake builds the programs and not the
library, and none of the gates.
    make help           # every target

`make` drives qmake into `BUILD_DIR` (default `build/`), so a build never
writes into the source tree. `DEBUG=1` gives `-Og`; the default is `-Os`.
`SANITIZE=1` adds ASan/UBSan. `NO_LOG=1` compiles every log entry out, the
build logging's cost is measured against (`make test-nolog` builds and
tests it). Running qmake by hand in a directory of your
own still works, and is what the Makefile does:

    mkdir build && cd build && qmake6 ../qtty.pro && make -j

Requires Qt 5.15 or Qt 6 — built here against 5.15.15 and 6.8.2 — and a
monospace font with integral metrics (DejaVu Sans Mono for now; bundled font planned). Fixture
maintenance: `make record R=render` rewrites the render snapshot after a
reviewed change. `make test-versions` builds and runs the suite under every
Qt version installed and refuses if they disagree about how many checks they
ran; one version at a time is
`make BUILD_DIR=build-qt5 QMAKE=/usr/bin/qmake test`. The suite builds and
runs on Qt 5 too, with 12 checks stepping over where that version cannot be
asked the question: five want `QPalette::Accent`, which Qt 6.6 added and 5.15 has
no equivalent for; five want a screen the Qt 5 offscreen plugin will not
take (project.md 8.466); one wants a colour scheme Qt 5 does not report;
and one is a limitation an **application** should know about rather than
only the suite.

**On Qt 5 a drop target is never told the drag left it.** qtty sends the
`QDragLeaveEvent`, and `QApplication::notify()` there discards it before the
widget or even its event filters see it — measured with no qtty in the
picture, and with no public route around it, `QWidget::event()` being
protected. So a widget that highlights on `dragEnterEvent` and clears on
`dragLeaveEvent` keeps its highlight on Qt 5 after a drag it refused or that
moved away. Clear the highlight on the drop, or on a timer, if you need it
to work on both. Qt 6 delivers the event normally. project.md 8.630.

The example runs with `make run`, or directly as
`build/example/chat/chat --tui`. `build/example/raster/raster --tui` is the
second: an emulator-like screen in a `RasterWidget`, steered by the arrow
keys through `KeyboardState`, with T to step through the picture tiers and
a hum while the square moves, played by a terminal that plays sound
(`qtty/audio.h`; BeerSSH does).

## Using it from another project

    make install PREFIX=/usr/local     # headers, libqtty.a, qtty.pc, tools

Testing without a terminal, which is what `NullBackend` is for:

```cpp
Qtty::NullBackend backend({80, 24});
Qtty::exec(app, win, backend);          // the seam
QCOMPARE(backend.last_frame().contains("Ready"), true);
```

Then, in a qmake project:

    CONFIG += link_pkgconfig
    PKGCONFIG += qtty

or anywhere else:

    g++ myapp.cpp $(pkg-config --cflags --libs qtty)

`qtty.pc` names the include path, the C++ standard and `Qt6Widgets`, so
nothing else has to be repeated. `make test-consume` builds and runs a
program this way against a temporary prefix, so the recipe above is checked
rather than described.

### A program nobody rebuilt

    qtty-run linguist6

`qtty-run` starts an installed Qt Widgets program in the terminal as it is, no
source and no display needed: it puts qtty under the program with `LD_PRELOAD`.
It is the quickest way to see what a program of yours will look like before
changing a line of it. The program has to link Qt dynamically, and a script
says which Qt it uses, `qtty-run --qt 6 ./app.py`. `make install` lays it down
for the Qt it was built with; for a second one,
`make install-run BUILD_DIR=build-qt5 QMAKE=qmake`.

### Looking at a screen you already have

`qtty-inspect` shows what a window becomes in a terminal before any of your
code links qtty: give it the Qt Designer file.

    qtty-inspect --audit --size 80x24 preferences.ui

It prints every widget's place in cells, the rendering, whether the window
needs more room than that terminal has, and with `--audit` what a keyboard
user could not do there. `qtty-replay --ui preferences.ui script` drives the
same window from a script of keys, clicks and resizes and prints the frames,
which is what a bug report about a screen needs to carry. Both need Qt's UI
Tools module when qtty is built, and say so when it was not there.

### Characterising a screen before you change it

`qtty/testing.h` ships for this and is installed with the rest. The
migration plan's advice is to capture what a screen does now, then make the
shared code match it -- so the capture comes first and is not written from
what the new code happens to produce:

```cpp
#include <qtty/testing.h>

Qtty::InputRouter router(&win);
Qtty::set_current_window(&win);

const QString before = Qtty::test::snapshot_of(win, 52, 14);
Qtty::test::press(router, Qt::Key_Tab);        // or Key_Space, an arrow, a chord
Qtty::test::type(router, QStringLiteral("hello"));
Qtty::test::click(router, QPoint(4, 2));
const QString after = Qtty::test::snapshot_of(win, 52, 14);

// 0 when it matches the fixture under <root>/test/snapshot/<name>.txt,
// 1 when it differs, printing both sides. `record` rewrites it instead.
return Qtty::test::check_snapshot(SRC_ROOT, QStringLiteral("prefs"), after,
                                  record);
```

Use `press()` and `type()` rather than building a `KeyEvent` by hand: the
wrong combination is silent. `{Qt::Key_Z, QString()}` types nothing and
`{0, "\t"}` moves no focus, and both return as though delivered -- the
helpers fill the field the router actually reads. `snapshot_of_screen()` is
the same for a window with popups over it, and `mouse_press()`,
`mouse_release()` and `mouse_move()` drive a drag.

Two captures and a comparison are worth more than one capture: assert that
the driven snapshot differs from an undriven one taken with the focus
already where the first key will land, or a fixture that matches while the
keys went nowhere is a characterisation of nothing.

The call sequence, which is the one sharp edge:

```cpp
#include <qtty/qtty.h>

int main(int argc, char **argv) {
    Qtty::prepare_environment();          // BEFORE QApplication
    QApplication app(argc, argv);
    Qtty::setup(app);                     // BEFORE any widget: font + style
    MyWindow win;                         // ordinary Qt widgets
    return Qtty::exec(app, win);
}
```

`prepare_environment()` pins the platform to `offscreen` and turns High-DPI
scaling off; `setup()` installs the font, the style, the theme and the grid
snapper. Both must run in that order and before the widgets exist —
`include/qtty/application.h` says why, and `example/chat/` is a complete
program that does it.

Nothing else is required. A widget tree written against ordinary Qt renders
into the terminal as it is; `example/chat/chat.h` is deliberately free of
qtty types to show that.

What an application may ask for on top, none of it automatic.

For the widgets: `Qtty::set_priority()` for what to drop first on a small
terminal, `Qtty::CellItemDelegate` for item views with check states and
icons, `Qtty::set_icon_glyph()` to name a glyph for an icon and
`Qtty::icon_glyph()` to ask what a name currently maps to (empty when
nothing is registered for it),
`Qtty::Overlay` for a picture over the cells, and the `qtty.cells` widget
property to state a size in cells.

`Qtty::SystemTrayIcon` publishes a tray icon over D-Bus, which a terminal
program otherwise cannot have: Qt asks the platform for a tray
implementation, qtty's offscreen platform supplies none, and
`QSystemTrayIcon::isSystemTrayAvailable()` therefore answers false however
healthy the desktop is. The tray belongs to the desktop the terminal runs
on, not to the terminal.

`Qtty::notify()` (`qtty/notify.h`) puts a notification on the desktop the
terminal is on, which over ssh is the person's: kitty, foot, BeerSSH, WezTerm,
Ghostty and iTerm2 show it, and the first three say when it was clicked. The
tray icon's `show_message()` uses it by itself over ssh, and where the machine
has no notification service.

`Qtty::set_theme()` replaces the process-wide cell palette that `setup()`
installs, and `Qtty::ICellPainted` lets a widget paint cells directly
instead of going through a `QPainter`.

For the keyboard: `Qtty::set_keyboard_conventions()` turns on the habits a
terminal user expects, `Qtty::keyboard_conventions()` reads back whether they
are on -- the setting is process-wide, so code that did not set it has no
other way to know -- and `Qtty::keyboard_conventions_help()` names the keys
that answer, so a status bar keeps no second copy of them.
`Qtty::shortcut_help()` does the same for the keys **you** bound, which move
whenever somebody edits a menu, and the two concatenate into one line.
`Qtty::redraw()` draws the whole screen again, which is the recovery when
something outside the program has written to the terminal -- bind it to
`Ctrl+L`, which qtty deliberately leaves to you.
`Qtty::focusWidget()` says who has focus, which `QWidget::hasFocus()` cannot
here, no window ever being active, and `Qtty::has_focus()` asks it the way
`hasFocus()` would -- walking the focus proxy chain, and answering no while
the terminal itself is unfocused -- which is what a custom widget drawing its
own mark wants.

**And eleven questions a test can put to a window**, none of which an
application has another way to answer:

| call | what it names |
|---|---|
| `Qtty::keyboard_reachable()` | what `Tab` reaches, in the order it reaches it |
| `Qtty::pointer_only()` | the controls no key reaches at all |
| `Qtty::mnemonic_conflicts()` | the `Alt`+letters two controls both claim |
| `Qtty::mnemonic_missing()` | the controls no letter reaches directly |
| `Qtty::shortcut_conflicts()` | the chords two things answer at once |
| `Qtty::conventions_shadowed()` | the convention rows the window took back |
| `Qtty::tab_order_anomalies()` | the tab steps that read backwards |
| `Qtty::hover_only()` | the words only a hover would reveal |
| `Qtty::focus_invisible()` | the controls that look the same focused |
| `Qtty::sheet_styled()` | the widgets a style sheet is drawing |
| `Qtty::ambiguous_chords()` | the chords a terminal cannot deliver |

Ten of the eleven are asserted **empty**, which is the assertion that keeps
working as a window grows. `Qtty::audit()` asks those ten at once and names
the question each row came from, so a test writes one line and cannot fall
behind this table. The collisions are what nothing else can show:
the loser simply never fires, and Qt's own ambiguity report needs an active
window.

The conventions carry one thing that is not a key: **a status tip follows
focus**, which is what Qt does on hover and what a terminal user can never
ask for. Every `setStatusTip()` an application has already written then
explains its control to somebody, and a `QMainWindow` shows it with no code
at all.

For testing without a terminal: `Qtty::test::snapshot_of()` renders a
widget to text in one call -- glyphs, attributes and colours --  and
`Qtty::test::check_snapshot()` holds it against a fixture, rewriting the
fixture on request. Both are in `qtty/testing.h`.

About the session itself: `Qtty::shell_out()` hands the terminal to a
child for the duration -- an editor, a pager -- and takes it back with
the window title, the cell size and the screen put back;
`Qtty::is_tui_active()` is true while a terminal
session is being driven -- by `exec()` or by an application's own frame
loop -- so a widget can branch without being told which frontend built it; `Qtty::capabilities()` reports what the terminal
negotiated; `Qtty::color_scheme()` says whether the terminal is dark,
light, or has not said, which an application picking its own palette
needs and which Qt's own `colorScheme()` cannot answer here; and
`Qtty::flush_deferred_messages()` writes out diagnostics
held back while the screen was in use; and `Qtty::clipboard_limit()` is
the largest copy that reaches the terminal's clipboard -- a larger one is
refused whole, which QClipboard cannot report, so ask before offering it.

Each is documented in its own header, and `doc/keyboard-first.md` is the
guide to the keyboard half.

**A widget that paints itself works, and transparency has rules.** A
`paintEvent` reaches a `QPainter` like any other, and what it draws is
resolved onto cells: a curve or a slanted line is drawn in braille, eight
dots to a cell, rules become box-drawing and join where they meet, a filled
path is scanline-filled, and a pixmap of any size becomes an image placement --
real pixels on a terminal with a graphics protocol, a half-block mosaic on
one without. A picture is shown at the size it was drawn at, so one rendered
at the terminal's own resolution -- the widget's size times
`Qtty::capabilities().cell_px` over `Qtty::GridMetrics::cw()` and `ch()` --
and drawn into `rect()` reaches the screen without being resampled. The one thing
worth reading before writing one is `doc/design.md` §6.1, because a cell has
no alpha channel and the four rules it states — zero alpha draws nothing,
partial alpha blends against what the cell holds, an unknown ground takes
the paint opaque, and a gradient or texture brush is resolved rather than
believed — are not what a pixel canvas does.

**One colour rule is worth knowing before those four.** The palette role
behind a brush is recovered by matching its RGB, so a fill in a colour that
happens to equal a surface role's is read as that role — `Qt::white` is
Fusion's `Base` — and the default theme, which names no colour for any
role, treats a surface it has not coloured as the terminal's own
background. Such a fill erases rather than paints, silently: a white
ellipse tints no cells where the same ellipse in an unthemed green tints
232 of 300. An application that colours its own surfaces, with
`Qtty::set_theme(Qtty::CellTheme::from_palette(palette()))`, does not meet
it.

**Known limits, so they are not a surprise.** The library is a static
`libqtty.a`; there is no shared build and no CMake package file. The font is
resolved by `setup()` and must be monospace with integral metrics — see the
build requirements above. A progress bar cannot be made one cell tall by the
style alone, so an application that wants one calls
`setFixedHeight(GridMetrics::ch())` itself. A click on a slider sets the
value where it landed rather than paging — deliberate, because a cell is a
coarse target and a terminal slider has few of them, but it differs from
desktop Qt, where that is the middle button's job. And the API is pre-alpha: see the
status note at the top.

## Layout

    include/qtty/     public headers (§10)
    src/core|grid|render|runtime|graphics/
    src/backend/      ansi (the backend), null (CI)
    src/widget/       CellItemDelegate
    example/chat/     canonical dual-frontend example (§16.4)
    example/raster/   RasterWidget and KeyboardState, an emulator-like screen
    test/             the suite; text fixtures in test/snapshot/
    tool/             the tools' sources, the style and layout gates,
                      the sabotage harness and its spec, hooks/
    doc/design.md     the design document — read this first
    doc/beerssh.md    integration contract with beerssh (the terminal end)
    spike/            the Phase-0 spikes exactly as run (§16); standalone
    Makefile          the entry point; qtty.pro and qtty.pri are the qmake side
    VERSION           the one place the version number is stated
    project.md        design and intent; code-style.md, .style-gate.toml

**The headers are the API; `doc/design.md` is the design.** Where you want
a signature, read `include/qtty/`; where you want to know why something has
the shape it does, read design.md.

## Naming

The project is **qtty** lowercase in file-system contexts — repo, library,
headers/include path, package and binary names — with the C++ namespace
**`Qtty::`**, matching the Qt-ecosystem mould (`Qt::`, `KIO::`, `QXlsx::`;
the KDE pattern of repo `kio` / namespace `KIO`). Env vars and macros are
`QTTY_*`. In prose, "Qtty" (the Git/git pattern). Never `QTty` or Q-class
styling — that convention belongs to Qt's classes. Descriptively: "qtty —
terminal rendering for Qt applications" (the trademark fair-use form).

qtty is not affiliated with or endorsed by The Qt Company. "Qt" is a
trademark of The Qt Company Ltd.

## Copyright

Copyright (C) 2026 Nabeel Sowan <nabeel@vibes.se>

## License

Not yet chosen (design intends a permissive license; note Qt's own LGPLv3/GPL
terms apply to linking Qt).
