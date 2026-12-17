// src/backend/ansi/term_caps.h -- what the terminal says about itself when
// asked, rather than what $TERM claims on its behalf (sections 5.1, 5.7).
//
// qtty used to decide its colour depth and graphics tier from $TERM,
// $TERM_PROGRAM, $COLORTERM and $KITTY_WINDOW_ID alone. Every one of those is
// inherited across ssh and su, so they are wrong in both directions: a tmux
// inside kitty exports TERM=screen and loses the protocol, and a TERM that
// says kitty on the far side of something which does not forward APC strings
// makes qtty write escape sequences onto the user's screen.
//
// The two failure directions are NOT equal, and that asymmetry is the rule
// this file is built on: a signal that cannot be verified may only ever say
// YES to a capability, never turn one on that would be emitted blind. A stale
// COLORTERM costs a picture drawn in approximated colour; a wrongly assumed
// kitty costs a screenful of garbage.
//
// The parser is deliberately separate from the I/O. Staging a terminal that
// answers the graphics query but not the colour one, or whose replies arrive
// in the wrong order or split across reads, is a few lines of test here and a
// flaky experiment against a live terminal otherwise.
#ifndef QTTY_TERM_CAPS_H
#define QTTY_TERM_CAPS_H

#include <QByteArray>
#include <QHash>
#include <QRgb>
#include <QVector>
#include <QSize>

namespace Qtty {

// The largest cell a CSI 16t reply may name, above which the report is
// refused rather than stored -- see scan_winop(), which carries the
// measurement and the reason it is refused rather than clamped.
constexpr int kMaxCellPx = 8192;

struct TermCaps {
	bool answered = false;      // the DA1 reply arrived -- see caps_complete()
	bool kitty = false;         // answered the kitty graphics query with OK
	// And the same query with its pixel zlib-compressed (o=z), i=32, with OK
	// -- while i=33, compressed data that does not inflate, is NOT answered
	// OK, since a terminal that says OK to anything has said nothing.
	// Only then are pictures sent compressed: a flat picture -- a window, a
	// graph, a game's frame -- is a fortieth of its raw size, and over ssh
	// that is the frame rate. Asked separately because a terminal may draw
	// kitty images and not inflate them, and one that refused a compressed
	// first query would lose the protocol altogether.
	bool kitty_zlib = false;
	// And the frame edit (a=f into frame 1, the one shown), asked by storing
	// a one-pixel image as i=34 and editing it: kitty answers the edit
	// `i=34,r=1;OK`. Believed only where i=33 was refused, by the argument
	// kitty_zlib makes. With it, a picture that replaces the one before it
	// at the same place and size goes out as the rectangle that changed.
	bool kitty_frames = false;
	bool sixel = false;         // listed attribute 4 in its device attributes
	bool truecolor = false;     // XTGETTCAP confirmed RGB or Tc
	// XTGETTCAP answered `rep`: the terminal repeats the character before it
	// on CSI n b (ECMA-48 REP). Asked, never assumed -- a terminal without it
	// drops the repeated characters, which is a wrong screen, not a slow one.
	bool rep = false;
	bool bg_known = false;
	unsigned char bg[3] = {0, 0, 0};
	// And the foreground, from OSC 10. It is here because the BACKGROUND
	// ALONE CANNOT SAY WHETHER A TERMINAL IS DARK: that answer is a
	// comparison between a background and its own foreground, and a
	// background compared against a fixed midpoint has no contrast floor
	// between its operands to make the comparison safe. A mid-grey
	// terminal -- #636464 is one a real desktop ships -- lands on
	// whichever side of the midpoint the constant was chosen to put it,
	// and the foreground it is actually paired with decides the truth.
	bool fg_known = false;
	unsigned char fg[3] = {0, 0, 0};
	QSize cell_px;              // one cell in pixels, invalid until reported
	QSize text_px;              // the text area in pixels, invalid until reported

	// What DECRQM said about each private mode asked about, keyed by mode
	// number. DECRPM's values: 0 not recognised, 1 set, 2 reset, 3 and 4 the
	// permanent forms. An absent key means the terminal did not answer at
	// all, which is a different thing from answering 0 and must stay so --
	// silence is no information, and 0 is a definite no.
	QHash<int, int> dec_modes;

	// The terminal answered the kitty keyboard protocol's query, CSI ? u,
	// with its current flags -- so it understands the protocol at all. What
	// the flags say is deliberately not kept: they describe the state the
	// terminal is in right now, which is the state qtty is about to change,
	// and the only question here is whether asking is worth anything.
	bool kbd_protocol = false;

	// The terminal answered XTQMODKEYS, CSI ? 4 m, with CSI > 4 ; n m: it
	// has xterm's modifyOtherKeys. The step below the kitty protocol, used
	// only where that was not answered (project.md 8.805).
	bool modify_other_keys = false;

	// The terminal's low sixteen palette entries, from OSC 4, or empty. Only
	// 0..15 are asked for: 16..255 are a formula every terminal shares, so
	// asking would cost 240 round trips to learn what is already known.
	QVector<QRgb> palette16;

	// The media APC's answer (project.md 8.816), ESC _ media;a=q;<k=v,...>:
	// the PCM format it plays ("s16le", or empty where it plays none), the
	// rates and channel counts it takes, and the loopback port and token of
	// the socket it had forwarded, where it named one.
	QByteArray media_pcm;
	int media_rate_lo = 0, media_rate_hi = 0;
	int media_ch_lo = 0, media_ch_hi = 0;
	quint16 media_port = 0;
	QByteArray media_token;

	// The terminal read a pixel out of this machine's shared memory, kitty's
	// t=s (project.md 8.825): it is on this machine, and a picture can be
	// handed to it without being compressed, encoded or written to the
	// terminal at all.
	bool kitty_shared = false;

	// The terminal answered kitty's notification query, OSC 99 with p=?
	// (project.md 8.823), and whether it reports a notification activated,
	// `report` among the actions it names.
	bool notify = false;
	bool notify_report = false;
};

// Tri-state: -1 when the terminal said nothing about this mode, otherwise the
// DECRPM value. Named rather than inlined because the distinction between
// "unknown" and "not recognised" is the whole point and is easy to lose.
int dec_mode(const TermCaps &caps, int mode);

// Whether a mode may be relied on, under this file's asymmetry rule. Silence
// leaves the caller's own belief alone -- it learned nothing -- and only a
// definite 0 turns a capability off.
bool mode_usable(const TermCaps &caps, int mode, bool assumed);

// Inside tmux, everything below is answered by TMUX rather than by the
// terminal, and anything written for the terminal is swallowed. $TMUX is set
// by tmux for its own children and is not inherited across ssh into somewhere
// else. It IS inherited by a desktop terminal started from a pane, so
// collect_caps() asks the terminal its name before believing it, and this
// answers no once another name than tmux's has come back.
bool inside_tmux();

// Wrap a payload so tmux forwards it to the terminal underneath: DCS tmux ;
// <payload, every ESC doubled> ST. Requires `set -g allow-passthrough on`,
// and degrades correctly without it -- tmux eats the wrapper, the terminal
// never sees the query, nothing answers, and the negotiation concludes no
// graphics. Which is the right answer for a tmux that will not pass them.
QByteArray tmux_wrap(const QByteArray &payload);

// The batched query. One write rather than five, because five sequential
// probes cost five round trips before the first frame and over ssh that is
// the whole of a visible startup delay.
//
// Without the ground pair and the sizes where `tmux_answers` is false:
// inside tmux those are sent bare beside the wrapped rest, for the reason at
// collect_caps().
QByteArray caps_query(bool tmux_answers = true);

// The text area and the cell in pixels, CSI 14t and 16t.
QByteArray size_query();

// Whether the terminal reads the shared memory object `name`, which holds one
// RGB pixel: the kitty query again, its pixel named rather than sent.
QByteArray shared_query(const QByteArray &name);

// The two halves of it that a HANDOVER asks again, each named rather than
// spelled a second time at the second caller. A terminal's colours are not
// constant -- a desktop theme toggle or the editor a shell-out ran can move
// them -- and the alternative to naming them here is two copies of one
// query, which is what queried_modes() below exists to prevent one layer
// along: its own comment records a list that had already drifted before it
// was first run.
//
// The ground is a PAIR and asking for one half is not a smaller version of
// asking for both: TerminalGround abstains together, a real background under
// a guessed foreground being the one combination that can come out
// unreadable. So this is one query and not two.
QByteArray ground_query();

// The low sixteen palette entries. Only these: 16 to 255 are a formula every
// terminal shares, so asking would be 240 round trips to learn what is
// already known. Several index/? pairs in one OSC, answered one reply each.
QByteArray palette_query();

// The private modes caps_query() asks DECRQM about, derived from the query
// itself rather than listed a second time. A tool reporting per-probe results
// needs to know what was asked, and the first version of that report carried
// its own list which already disagreed: it named 1002, which is set at
// startup but never queried, so the report said "silent" about a question
// nobody sent -- one edit from being sent to a terminal's author as their
// defect. Two lists of one thing drift; this one drifted before it was run.
QVector<int> queried_modes();

// Additive: fields are only ever set, never cleared, so this may be called
// again as more bytes arrive and again later for a reply that turns up during
// normal input. Feeding it one sequence or a whole buffer is the same thing.
void scan_caps(const QByteArray &buf, TermCaps &out);

// True once the device-attributes reply is present. That reply is the fence:
// every terminal worth the name answers it, so its arrival means a missing
// kitty or colour reply is a real "no" rather than a slow one.
bool caps_complete(const QByteArray &buf);

// Write the query to out_fd and gather what comes back on in_fd, for at most
// timeout_ms. Takes descriptors rather than reaching for 0 and 1 so that a
// test can drive it over a socketpair -- the same reason the parser is split
// from the I/O, one layer out.
//
// Polled in slices and rescanned after each chunk, because the replies are not
// guaranteed to arrive together and over ssh routinely do not: stopping at the
// first readable chunk would report "no graphics" for a terminal whose answer
// merely got split. Returns as soon as the fence arrives.
//
// A timeout is not a failure. Whatever did arrive still counts -- a terminal
// that answered the graphics query and nothing else is one we can draw on.
// `raw`, when given, receives every byte that arrived. The parse deliberately
// forgets whether a capability was DECLINED or merely unanswered -- for most
// of them the two mean the same thing to a caller -- but the difference is
// exactly what a terminal implementer needs when checking that switching a
// feature off silences the ANSWER rather than only the behaviour. A terminal
// that still replies while ignoring the payload is worse than one that never
// claimed the feature, because the reply is then cached as a lie.
//
// `typed`, when given, receives the TYPE-AHEAD: bytes that arrived in the same
// read and are not part of any reply. Until this existed they were read into
// the scan buffer and dropped, so a key pressed before a qtty program had
// drawn was a key nobody ever saw -- measured on a pseudo-terminal, a byte
// written before the child started never reached the widget while the same
// byte written 300 ms later did.
//
// Everything that is not part of an escape sequence is kept, and escapes are
// dropped whether or not they are recognised. Keeping an unrecognised one
// would mean a terminal's reply -- or half of one, split across two reads --
// reaching the application as input, which types garbage into somebody's
// document; dropping it costs a typed arrow or function key in the few
// milliseconds of the query. The smaller loss, and stated rather than hidden.
//
// This started narrower, keeping only the bytes before the first ESC, which
// left the case it exists for: over a slow link the reply window is longest,
// which is exactly when somebody types ahead, and their keys arrive
// interleaved with the answers rather than in front of them.
//
// And a reply the window closed on in the middle: its first half is kept, at
// the end, so that the decoder it is handed to joins it to the rest.
TermCaps collect_caps(int in_fd, int out_fd, int timeout_ms,
                      QByteArray *raw = nullptr, QByteArray *typed = nullptr);
// The rule itself, over bytes read by somebody else.
QByteArray strip_escapes(const QByteArray &buf);

} // namespace Qtty

#endif // QTTY_TERM_CAPS_H
